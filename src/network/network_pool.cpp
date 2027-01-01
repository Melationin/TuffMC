#include "network_pool.hpp"

#include <asio.hpp>
#include <asio/experimental/concurrent_channel.hpp>
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <thread>
#include <unordered_set>
#ifdef __linux__
#include <pthread.h>
#endif

namespace tuff::net {
namespace {
using Tcp = asio::ip::tcp;
using Batch = ConnectionTransport::Batch;
using asio::use_awaitable;
using namespace std::chrono_literals;

struct Worker {
  // Exactly one run() thread per context, including all continuations.
  asio::io_context io{1};
  asio::executor_work_guard<asio::io_context::executor_type> guard{io.get_executor()};
  std::thread thread;
  std::atomic<std::size_t> load{0};
  std::unordered_set<std::shared_ptr<NetworkPeer>> active;
  // The world thread fills staged. Only the owning I/O thread touches ready.
  // Keep a single posted task per worker, even across adjacent world batches.
  using Peers = std::vector<std::shared_ptr<NetworkPeer>>;
  Peers staged, ready;
  std::mutex writeMutex;
  Peers pending;
  bool scheduled = false;

  void publish();
};

bool full(const ConnectionTransport &t) {
  return t.inbox.queue.size() >= 16 || t.inbox.bytes >= 4 * 1024 * 1024;
}

// Bounded event, never a packet queue. A wake racing the suspension is
// retained in the single slot. Repeated notifications can be coalesced.
using Gate = asio::experimental::concurrent_channel<void(asio::error_code, int)>;
void signal(Gate &gate) {
  (void)gate.try_send(asio::error_code{}, 0);
}
} // namespace

struct NetworkPool::Impl {
  const ProtocolData &data;
  const bool unlimited;
  std::vector<std::unique_ptr<Worker>> workers;
  Tcp::acceptor listener;
  asio::steady_timer retry;
  int port;
  std::atomic<bool> stopping{false};
  std::atomic<std::size_t> dropped{0};
  std::vector<Worker *> dirtyWriters; // world thread only
  std::size_t stagedCount = 0;
  std::mutex mutex;
  std::condition_variable received;
  std::atomic<bool> signalled{false};
  std::deque<std::shared_ptr<NetworkPeer>> accepted;
  std::exception_ptr acceptFailure;
  std::vector<Transport> inbound;

  void scheduleRead(const Transport &t) {
    std::lock_guard lock(mutex);
    inbound.push_back(t);
    if (!signalled.exchange(true, std::memory_order_acq_rel))
      received.notify_one();
  }

  Impl(const ProtocolData &, bool, int, const std::string &, int);
  asio::awaitable<void> listen();
  void stop();

  void notifyMain() {
    // A single wake covers all pending connections. Synchronize the first
    // notifier with wait_until so a signal cannot slip between test and sleep.
    if (!signalled.exchange(true, std::memory_order_acq_rel)) {
      std::lock_guard lock(mutex);
      received.notify_one();
    }
  }
  void backpressure(ConnectionTransport &t) {
    t.dead.store(true, std::memory_order_release);
    if (!t.backpressureCounted.exchange(true))
      dropped.fetch_add(1, std::memory_order_relaxed);
  }
};

struct NetworkPeer : std::enable_shared_from_this<NetworkPeer> {
  NetworkPool::Impl &pool;
  Worker &worker;
  Tcp::socket socket;
  Gate readGate, writeGate;
  NetworkPool::Transport transport = std::make_shared<ConnectionTransport>();
  std::atomic<bool> writeWaiting{false}, diagnosticPending{false};
  bool stopped = false;

  NetworkPeer(NetworkPool::Impl &pool, Worker &worker, Tcp::socket socket)
      : pool(pool), worker(worker), socket(std::move(socket)),
        readGate(worker.io, 1), writeGate(worker.io, 1) {}

  void start() {
    if (pool.stopping.load()) {
      close();
      return;
    }
    auto self = shared_from_this();
    worker.active.insert(self);
    auto done = [self](std::exception_ptr failure) {
      if (failure)
        self->close();
    };
    asio::co_spawn(worker.io, readLoop(), done);
    asio::co_spawn(worker.io, writeLoop(), done);
  }

  // Only run on the owning context. Both coroutine frames retain the peer
  // until all outstanding operations (including cancellations) have returned.
  void close(bool flushed = false) {
    if (stopped)
      return;
    stopped = true;
    if (flushed)
      transport->flushed.store(true, std::memory_order_release);
    else
      transport->dead.store(true, std::memory_order_release);
    asio::error_code ignored;
    socket.close(ignored);
    signal(readGate);
    signal(writeGate);
    worker.load.fetch_sub(1, std::memory_order_relaxed);
    worker.active.erase(shared_from_this());
    pool.notifyMain();
  }

  void stageWriter() {
    // Do the same acquire/release handshake as the writer's arm-and-recheck.
    // An active coroutine will observe the queue on its next iteration.
    if (!writeWaiting.exchange(false, std::memory_order_acq_rel))
      return;
    if (worker.staged.empty())
      pool.dirtyWriters.push_back(&worker);
    worker.staged.push_back(shared_from_this());
    ++pool.stagedCount;
  }

  asio::awaitable<void> readLoop() {
    auto &t = *transport;
    auto &box = t.inbox;
    InboundStream stream;
    bool waiting = false, resume = false;
    std::array<std::uint8_t, 65536> buffer;
    while (!t.dead.load() && !t.closing.load()) {
      std::optional<Session::ReceiveSettings> reply;
      bool pause;
      {
        std::lock_guard lock(box.mutex);
        pause = full(t) || (waiting && !box.reply);
        box.paused = pause;
        if (!pause && waiting)
          reply = std::exchange(box.reply, std::nullopt);
      }
      if (pause) {
        co_await readGate.async_receive(use_awaitable);
        continue;
      }
      Batch batch;
      try {
        if (reply) {
          stream.configure(std::move(*reply));
          waiting = false;
          resume = stream.buffered();
        }
        if (!resume) {
          asio::error_code ec;
          auto n = co_await socket.async_read_some(
              asio::buffer(buffer), asio::redirect_error(use_awaitable, ec));
          if (stopped || t.closing.load() || t.dead.load())
            co_return;
          if (ec || !n)
            batch.end = Batch::PeerClosed;
          else
            stream.append({buffer.data(), n});
        }
        resume = false;
        while (batch.end == Batch::Open && stream.buffered()) {
          auto packet = stream.next(pool.data);
          if (!packet)
            break;
          batch.bytes += packet->decodedBytes;
          waiting = packet->needsReply();
          batch.packets.push_back(std::move(*packet));
          if (waiting)
            break;
          if (batch.packets.size() >= 256 || batch.bytes >= 1024 * 1024) {
            resume = stream.buffered();
            break;
          }
        }
      } catch (const std::exception &) {
        batch.end = Batch::Invalid;
      }
      // EOF and parse failures must follow previously decoded packets.
      const bool ended = batch.end != Batch::Open;
      if (!batch.packets.empty() || ended) {
        bool first;
        {
          std::lock_guard lock(box.mutex);
          first = box.queue.empty();
          box.bytes += batch.bytes;
          box.queue.push_back(std::move(batch));
        }
        if (first)
          pool.scheduleRead(transport);
      }
      if (ended)
        co_return;
      if (resume)
        co_await asio::post(worker.io, use_awaitable);
    }
  }

  asio::awaitable<void> writeLoop() {
    auto &t = *transport;
    OutboundQueue<>::Batch encoding;
    std::size_t next = 0;
    Bytes pending;
    std::optional<crypto::Aes128Cfb8> cipher;
    while (!t.dead.load() && !stopped) {
      if (encoding.packets.empty() && t.outbox.empty()) {
        // Arm before checking the queue again. A racing producer either
        // published work before this exchange or posted a wake to our context.
        writeWaiting.exchange(true, std::memory_order_acq_rel);
        if (t.closing.load() && t.outbox.empty()) {
          close(true);
          co_return;
        }
        if (t.outbox.empty() && !t.dead.load())
          co_await writeGate.async_receive(use_awaitable);
        writeWaiting.store(false, std::memory_order_release);
        continue;
      }
      pending.clear();
      const auto deadline = std::chrono::steady_clock::now() + 2ms;
      for (int count = 0; count < 64; ++count) {
        if (encoding.packets.empty()) {
          if (!t.outbox.tryPop(encoding))
            break;
          next = 0;
        }
        auto &packet = encoding.packets[next++];
        if (!packet.stillValid || packet.stillValid()) {
          if (!pool.unlimited && !packet.deferred && packet.packetId >= 0 &&
              packet.payload().size() + 10 > maxQueuedOutputBytes - pending.size()) {
            pool.backpressure(t);
            break;
          }
          appendEncodedOutPacket(pending, packet, cipher);
          if (!pool.unlimited && pending.size() > maxQueuedOutputBytes) {
            pool.backpressure(t);
            break;
          }
        }
        if (next == encoding.packets.size())
          t.outbox.complete(encoding);
        if (pending.size() >= 1024 * 1024 || std::chrono::steady_clock::now() >= deadline)
          break;
      }
      if (t.dead.load())
        break;
      if (!pending.empty())
        co_await asio::async_write(socket, asio::buffer(pending), use_awaitable);
      else
        co_await asio::post(worker.io, use_awaitable);
    }
    close();
  }
};

void Worker::publish() {
  {
    std::lock_guard lock(writeMutex);
    if (pending.empty())
      pending.swap(staged);
    else {
      pending.insert(pending.end(), std::make_move_iterator(staged.begin()),
                     std::make_move_iterator(staged.end()));
      staged.clear();
    }
    if (std::exchange(scheduled, true))
      return;
  }
  asio::post(io, [this] {
    {
      std::lock_guard lock(writeMutex);
      ready.swap(pending);
      scheduled = false;
    }
    for (auto &peer : ready)
      if (!peer->stopped)
        signal(peer->writeGate);
    ready.clear();
  });
}

void NetworkPool::flushWriters() {
  for (auto *worker : impl_->dirtyWriters)
    worker->publish();
  impl_->dirtyWriters.clear();
  impl_->stagedCount = 0;
}

NetworkPool::Impl::Impl(const ProtocolData &data, bool unlimited, int count,
                        const std::string &host, int requestedPort)
    : data(data), unlimited(unlimited),
      listener(workers.emplace_back(std::make_unique<Worker>())->io),
      retry(workers.front()->io) {
  if (count == 0)
    count = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 8u));
  if (count < 1 || count > 64)
    throw ProtocolError("network thread count must be 0..64");
  while (workers.size() < static_cast<std::size_t>(count))
    workers.push_back(std::make_unique<Worker>());
  asio::error_code ec;
  const auto address = asio::ip::make_address_v4(host, ec);
  if (ec)
    throw ProtocolError("invalid --bind IPv4 address: " + host);
  listener.open(Tcp::v4());
#ifndef _WIN32
  listener.set_option(Tcp::acceptor::reuse_address(true));
#endif
  listener.bind({address, static_cast<unsigned short>(requestedPort)}, ec);
  if (ec)
    throw ProtocolError("bind failed (port in use?)");
  listener.listen(128);
  port = listener.local_endpoint().port();
  try {
    for (std::size_t i = 0; i < workers.size(); ++i) {
      auto &w = *workers[i];
      w.thread = std::thread([&w, i] {
#ifdef __linux__
        const auto name = "tuff-io-" + std::to_string(i);
        pthread_setname_np(pthread_self(), name.c_str());
#endif
        w.io.run();
      });
    }
    asio::co_spawn(workers.front()->io, listen(), [this](std::exception_ptr error) {
      if (error) {
        {
          std::lock_guard lock(mutex);
          acceptFailure = error;
        }
        notifyMain();
      }
    });
  } catch (...) {
    stop();
    throw;
  }
}

asio::awaitable<void> NetworkPool::Impl::listen() {
  while (!stopping.load()) {
    auto &owner = **std::min_element(workers.begin(), workers.end(),
        [](const auto &a, const auto &b) {
          return a->load.load(std::memory_order_relaxed) <
                 b->load.load(std::memory_order_relaxed);
        });
    Tcp::socket socket(owner.io);
    asio::error_code ec;
    co_await listener.async_accept(socket, asio::redirect_error(use_awaitable, ec));
    if (stopping.load())
      co_return;
    if (ec) {
      retry.expires_after(25ms);
      co_await retry.async_wait(asio::redirect_error(use_awaitable, ec));
      continue;
    }
    auto endpoint = socket.remote_endpoint(ec);
    if (ec)
      continue;
    socket.set_option(Tcp::no_delay(true), ec);
    {
      std::lock_guard lock(mutex);
      if (accepted.size() >= 64)
        continue;
    }
    auto peer = std::make_shared<NetworkPeer>(*this, owner, std::move(socket));
    peer->transport->peerIp = endpoint.address().to_string();
    peer->transport->peer = peer;
    owner.load.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard lock(mutex);
      accepted.push_back(std::move(peer));
    }
    notifyMain();
  }
}

void NetworkPool::Impl::stop() {
  if (stopping.exchange(true))
    return;
  // Cancel the accept operation before destroying any of the contexts whose
  // socket it may be filling. Drain cancellation completions before joining.
  for (auto &owner : workers) {
    auto &w = *owner;
    if (!w.thread.joinable())
      continue;
    asio::post(w.io, [this, &w] {
      if (&w == workers.front().get()) {
        asio::error_code ignored;
        listener.close(ignored);
        retry.cancel();
      }
      while (!w.active.empty()) {
        auto peer = *w.active.begin();
        peer->close();
      }
      w.guard.reset();
    });
    w.thread.join();
  }
  accepted.clear();
}

NetworkPool::NetworkPool(const ProtocolData &data, bool unlimited, int threads,
                         const std::string &host, int port)
    : impl_(std::make_unique<Impl>(data, unlimited, threads, host, port)) {}
NetworkPool::~NetworkPool() { stop(); }
void NetworkPool::stop() {
  flushWriters();
  impl_->stop();
}
int NetworkPool::port() const { return impl_->port; }
std::size_t NetworkPool::threadCount() const { return impl_->workers.size(); }

void NetworkPool::notifyMain() { impl_->notifyMain(); }

void NetworkPool::waitUntil(std::chrono::steady_clock::time_point deadline) {
  flushWriters();
  if (impl_->signalled.exchange(false, std::memory_order_acq_rel) ||
      deadline <= std::chrono::steady_clock::now())
    return;
  std::unique_lock lock(impl_->mutex);
  impl_->received.wait_until(lock, deadline,
                           [&] { return impl_->signalled.load() || !impl_->accepted.empty(); });
  impl_->signalled.exchange(false, std::memory_order_acq_rel);
}

NetworkPool::Transport NetworkPool::accept(bool allow) {
  std::shared_ptr<NetworkPeer> peer;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->acceptFailure)
      std::rethrow_exception(impl_->acceptFailure);
    if (impl_->accepted.empty())
      return {};
    peer = std::move(impl_->accepted.front());
    impl_->accepted.pop_front();
  }
  if (!allow) {
    peer->worker.load.fetch_sub(1, std::memory_order_relaxed);
    return {};
  }
  asio::post(peer->worker.io, [peer] { peer->start(); });
  return peer->transport;
}

static void abortPeer(ConnectionTransport &transport) {
  transport.dead.store(true, std::memory_order_release);
  if (auto peer = transport.peer.lock())
    asio::post(peer->worker.io, [peer] { peer->close(); });
}

void NetworkPool::takeReady(std::vector<Transport> &out) {
  out.clear();
  {
    std::lock_guard lock(impl_->mutex);
    impl_->inbound.swap(out);
  }
  // A single entry per nonempty inbox, regardless of how many batches
  // arrived. Preserve the original player order across different workers.
  std::sort(out.begin(), out.end(), [](const Transport &a, const Transport &b) {
    return a->slot < b->slot;
  });
}

static void wakeReader(ConnectionTransport &t) {
  if (auto peer = t.peer.lock())
    signal(peer->readGate);
}

void NetworkPool::drain(const Transport &transport, Session &session) {
  auto &t = *transport;
  auto &box = t.inbox;
  Batch batch;
  bool more, wake = false;
  {
    std::lock_guard lock(box.mutex);
    batch = std::move(box.queue.front());
    box.queue.pop_front();
    box.bytes -= batch.bytes;
    more = !box.queue.empty();
    if (!full(t))
      wake = std::exchange(box.paused, false);
  }
  // If the queue became empty, the next producer owns the notification.
  // Otherwise we are responsible for scheduling the next bounded batch.
  if (more)
    impl_->scheduleRead(transport);
  for (auto &packet : batch.packets) {
    session.dispatch(packet);
    if (session.closed())
      return;
    box.replyPending = packet.needsReply();
  }
  if (batch.end == Batch::Invalid)
    session.disconnect("Invalid or unsupported protocol packet");
  else if (batch.end == Batch::PeerClosed)
    return abortPeer(t);
  if (box.replyPending)
    resumeAfterLogin(t, session);
  if (wake)
    wakeReader(t);
}

// Negotiation normally completes during dispatch. Online verification can
// also finish in Session::tick without another inbound packet to wake us.
void NetworkPool::resumeAfterLogin(ConnectionTransport &t, Session &session) {
  auto &box = t.inbox;
  if (!box.replyPending || session.closed())
    return;
  auto settings = session.takeReceiveSettings();
  if (!settings)
    return;
  bool wake;
  {
    std::lock_guard lock(box.mutex);
    box.reply = std::move(settings);
    box.replyPending = false;
    wake = std::exchange(box.paused, false);
  }
  if (wake)
    wakeReader(t);
}

void NetworkPool::submit(const Transport &t, std::vector<OutPacket> packets) {
  if (packets.empty() || t->dead.load() || t->closing.load())
    return;
  if (!t->outbox.tryPush(packets, !impl_->unlimited))
    return recordBackpressureDisconnect(*t);
  if (auto peer = t->peer.lock())
    peer->stageWriter();
  if (impl_->stagedCount >= 64)
    flushWriters();
}

void NetworkPool::finish(const Transport &t) {
  if (!t->closing.exchange(true))
    if (auto peer = t->peer.lock())
      peer->stageWriter();
  flushWriters();
}

void NetworkPool::recordBackpressureDisconnect(ConnectionTransport &t) {
  impl_->backpressure(t);
  abortPeer(t);
}

std::size_t NetworkPool::backpressureDisconnects() const {
  return impl_->dropped.load(std::memory_order_relaxed);
}

void NetworkPool::diagnostic(ConnectionTransport &t, std::string_view message) {
  if (auto peer = t.peer.lock(); peer && !peer->diagnosticPending.exchange(true)) {
    asio::post(peer->worker.io, [peer, text = std::string(message.substr(0, 255))] {
      std::fprintf(stderr, "connection: %s\n", text.c_str());
      peer->diagnosticPending.store(false);
    });
  }
}

} // namespace tuff::net
