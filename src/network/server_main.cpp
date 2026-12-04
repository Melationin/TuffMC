#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "parallel_hashmap/phmap.h"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/chunk/litematic.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/outbox.hpp"
#include "tuff/network/tick_timing.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <tuple>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;
using namespace tuff::net;
namespace {
volatile std::sig_atomic_t stopRequested = 0;
void stop(int) { stopRequested = 1; }

// 命令方块执行器（对应 ServerLevel.getServer().getCommands()）。
// World 只持有无状态函数指针，绑定寿命严格由 ScopedCommandBlockBinding 与
// NetworkTeardownGuard 共同托管，避免悬空全局裸指针。
struct CommandBlockRuntimeBinding {
  const command::Dispatcher *dispatcher = nullptr;
  command::Context *context = nullptr;
};

CommandBlockRuntimeBinding &commandBlockBindingStorage() noexcept {
  thread_local CommandBlockRuntimeBinding binding;
  return binding;
}

class ScopedCommandBlockBinding {
public:
  ScopedCommandBlockBinding(const command::Dispatcher &dispatcher,
                            command::Context &context) noexcept
      : previous_(commandBlockBindingStorage()) {
    commandBlockBindingStorage() = {&dispatcher, &context};
  }
  ~ScopedCommandBlockBinding() { clear(); }
  ScopedCommandBlockBinding(const ScopedCommandBlockBinding &) = delete;
  ScopedCommandBlockBinding &
  operator=(const ScopedCommandBlockBinding &) = delete;
  void clear() noexcept {
    if (active_) {
      commandBlockBindingStorage() = previous_;
      active_ = false;
    }
  }

private:
  CommandBlockRuntimeBinding previous_;
  bool active_ = true;
};

bool executeCommandBlockCommand(World &world, Vec3 position, float yaw,
                                std::string_view line, int permissionLevel,
                                CommandBlockExecution &out) {
  const auto binding = commandBlockBindingStorage();
  if (!binding.dispatcher || !binding.context)
    return false;
  command::Source source;
  source.permissionLevel = permissionLevel;
  source.name = "@";
  source.world = &world;
  source.position = position;
  source.yaw = yaw;
  source.pitch = 0.0f;
  command::Context context = *binding.context;
  context.world = &world;
  // BaseCommandBlock.performCommand 走 performPrefixedCommand，允许命令文本带
  // 前导斜杠；Dispatcher 只接受不带斜杠的行。
  const std::string_view body =
      !line.empty() && line.front() == '/' ? line.substr(1) : line;
  const int result = binding.dispatcher->run(body, source, context);
  if (result < 0)
    return false;
  out.successCount = result;
  // 对应 CloseableCommandBlockSource.sendSystemMessage：最后一条反馈写入 LastOutput。
  for (const auto &message : source.messages) {
    std::string text = message.key;
    for (const auto &arg : message.args) {
      text += ' ';
      text += arg;
    }
    out.lastOutput = std::move(text);
    out.hasLastOutput = true;
  }
  return true;
}

// English strings for the keys /tick emits, copied from the 26.1.2 client's
// assets/minecraft/lang/en_us.json. A connected client resolves the same keys
// itself; this table is only for the server console, which has no language
// files.
const char *consoleText(std::string_view key) {
  static const phmap::flat_hash_map<std::string_view, const char *> table{
      {"commands.tick.query.percentiles",
       "Percentiles: P50: %sms P95: %sms P99: %sms. Sample: %s"},
      {"commands.tick.query.rate.running",
       "Target tick rate: %s per second.\nAverage time per tick: %sms "
       "(Target: %sms)"},
      {"commands.tick.query.rate.sprinting",
       "Target tick rate: %s per second (ignored, reference only).\nAverage "
       "time per tick: %sms"},
      {"commands.tick.rate.success", "Set the target tick rate to %s per second"},
      {"commands.tick.sprint.report",
       "Sprint completed with %s ticks per second, or %s ms per tick"},
      {"commands.tick.sprint.stop.fail", "No tick sprint in progress"},
      {"commands.tick.sprint.stop.success",
       "Interrupted the current tick sprint"},
      {"commands.tick.status.frozen", "The game is frozen"},
      {"commands.tick.status.lagging",
       "The game is running, but can't keep up with the target tick rate"},
      {"commands.tick.status.running", "The game is running normally"},
      {"commands.tick.status.sprinting", "The game is sprinting"},
      {"commands.tick.step.fail",
       "Unable to step the game - the game must be frozen first"},
      {"commands.tick.step.stop.fail", "No tick step in progress"},
      {"commands.tick.step.stop.success",
       "Interrupted the current tick step"},
      {"commands.tick.step.success", "Stepping %s tick(s)"},
      {"commands.time.pause", "Paused clock %s"},
      {"commands.time.query.absolute", "Clock %s is at %s tick(s)"},
      {"commands.time.query.gametime", "The game time is %s tick(s)"},
      {"commands.time.query.timeline", "Timeline %s is at %s tick(s)"},
      {"commands.time.query.timeline.repetitions",
       "Timeline %s has passed %s repetition(s)"},
      {"commands.time.rate", "Clock %s will now advance at %sx normal rate"},
      {"commands.time.resume", "Resumed clock %s"},
      {"commands.time.set.absolute", "Set %s to %s tick(s)"},
      {"commands.time.set.time_marker", "Set %s to time marker %s"},
      {"commands.time.no_time_marker_found",
       "Time marker %s does not exist for clock %s"},
      {"commands.time.wrong_timeline_for_clock",
       "Timeline %s is not valid for clock %s"},
  };
  const auto it = table.find(key);
  return it == table.end() ? nullptr : it->second;
}
// Component.translatable rendering for the console: substitute the arguments for
// "%s" in order, like the client's formatter does.
std::string formatConsole(const command::Message &message) {
  const char *format = consoleText(message.key);
  if (!format)
    return message.key + (message.args.empty() ? "" : " " + message.args.front());
  std::string out = format;
  for (const auto &argument : message.args) {
    const auto at = out.find("%s");
    if (at == std::string::npos)
      break;
    out.replace(at, 2, argument);
  }
  return out;
}

// Reads complete lines off the server stdin. The reader runs on its own thread
// so a blocking read never stalls the tick loop; the loop drains the queue.
class ConsoleInput {
public:
  explicit ConsoleInput(bool enabled = true) {
#ifndef _WIN32
    if (enabled) {
      if (::pipe(wakePipe_) != 0)
        wakePipe_[0] = wakePipe_[1] = -1;
    }
#endif
    if (enabled)
      worker_ = std::thread([this] { run(); });
  }
  ~ConsoleInput() {
    done_ = true;
#ifndef _WIN32
    if (wakePipe_[1] >= 0) {
      const char wake = 1;
      while (::write(wakePipe_[1], &wake, 1) < 0 && errno == EINTR) {
      }
    }
#endif
    if (worker_.joinable())
      worker_.join();
#ifndef _WIN32
    if (wakePipe_[0] >= 0)
      ::close(wakePipe_[0]);
    if (wakePipe_[1] >= 0)
      ::close(wakePipe_[1]);
#endif
  }
  // Returns false when no complete line is pending.
  bool next(std::string &line) {
    std::lock_guard lock(mutex_);
    if (pending_.empty())
      return false;
    line = std::move(pending_.front());
    pending_.pop_front();
    return true;
  }

private:
  void pushLine(std::string &buffer) {
    if (buffer.empty())
      return;
    {
      std::lock_guard lock(mutex_);
      pending_.push_back(std::move(buffer));
    }
    buffer.clear();
  }
  void run() {
    std::string buffer;
#ifndef _WIN32
    if (wakePipe_[0] >= 0) {
      while (!done_) {
        struct pollfd fds[2]{
            {STDIN_FILENO, POLLIN, 0},
            {wakePipe_[0], POLLIN, 0},
        };
        const int ready = ::poll(fds, 2, -1);
        if (ready < 0) {
          if (errno == EINTR)
            continue;
          break;
        }
        if (done_ || (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))
          break;
        if (fds[0].revents & (POLLIN | POLLHUP)) {
          char ch = 0;
          const ssize_t n = ::read(STDIN_FILENO, &ch, 1);
          if (n == 0)
            break;
          if (n < 0) {
            if (errno == EINTR)
              continue;
            break;
          }
          if (ch != '\n' && ch != '\r') {
            buffer.push_back(ch);
            continue;
          }
          pushLine(buffer);
          continue;
        }
        if (fds[0].revents & (POLLERR | POLLNVAL))
          break;
      }
      pushLine(buffer);
      return;
    }
#endif
    for (int c; !done_ && (c = std::fgetc(stdin)) != EOF;) {
      if (c != 10 && c != 13) {
        buffer.push_back(static_cast<char>(c));
        continue;
      }
      pushLine(buffer);
    }
    pushLine(buffer);
    // stdin hit EOF (a piped script or a closed console): the server keeps
    // running instead of treating it as a stop request.
  }
  std::mutex mutex_;
  std::deque<std::string> pending_;
  std::atomic<bool> done_{false};
#ifndef _WIN32
  int wakePipe_[2]{-1, -1};
#endif
  std::thread worker_;
};


#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle invalidSocket = INVALID_SOCKET;
void closeSocket(SocketHandle s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
void nonblocking(SocketHandle s) {
  u_long one = 1;
  if (ioctlsocket(s, FIONBIO, &one))
    throw ProtocolError("nonblocking socket failed");
}
void setTcpNoDelay(SocketHandle s) {
  int one = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char *>(&one), sizeof(one));
}
struct SocketSystem {
  SocketSystem() {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data))
      throw ProtocolError("WSAStartup failed");
  }
  ~SocketSystem() { WSACleanup(); }
};
#else
using SocketHandle = int;
constexpr SocketHandle invalidSocket = -1;
void closeSocket(SocketHandle s) { close(s); }
bool wouldBlock() {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
void nonblocking(SocketHandle s) {
  if (fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == -1)
    throw ProtocolError("nonblocking socket failed");
}
void setTcpNoDelay(SocketHandle s) {
  int one = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}
struct SocketSystem {};
#endif
class Socket {
public:
  explicit Socket(SocketHandle value = invalidSocket) : handle_(value) {}
  ~Socket() {
    if (handle_ != invalidSocket)
      closeSocket(handle_);
  }
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;
  Socket(Socket &&other) noexcept
      : handle_(std::exchange(other.handle_, invalidSocket)) {}
  SocketHandle get() const { return handle_; }

private:
  SocketHandle handle_;
};
// Transport/IO half of a connection shared between the world/main thread (socket
// reads, OutboundQueue producer) and NetworkWriter (OutboundQueue consumer,
// packet framing/deferred encoding, socket writes). Holds NO Session or World
// references, so it is structurally impossible for ~Session() to run off-thread.
struct ConnectionTransport {
  Socket socket;
  // One main-thread producer, one network-thread consumer. Session hands owned
  // payloads/snapshots over through NetworkWriter::submit; only the writer
  // touches encoding/pending buffers or compacts already-sent bytes.
  OutboundQueue<> outbox;
  OutboundQueue<>::Batch encoding;
  std::size_t nextPacket = 0;
  Bytes pending;
  std::size_t sent = 0;
  std::optional<crypto::Aes128Cfb8> txCipher;
  std::atomic<bool> dead{false};
  std::atomic<bool> closing{false};
  std::atomic<bool> backpressureCounted{false};
  // Set by the writer once a closing connection's last byte was sent.
  std::atomic<bool> flushed{false};
  std::array<char, 256> diagnosticMessage{};
  std::atomic<bool> diagnosticReady{false};
  explicit ConnectionTransport(Socket accepted) : socket(std::move(accepted)) {}
};

// Main/world-thread connection state: Session is owned exclusively on the
// main/world thread and detached/reset there before dropping the connection.
struct Connection {
  std::shared_ptr<ConnectionTransport> transport;
  std::unique_ptr<Session> session;
  bool detached = false;
  Connection(Socket accepted, World &world, const ProtocolData &data,
             ServerOptions options)
      : transport(std::make_shared<ConnectionTransport>(std::move(accepted))),
        session(std::make_unique<Session>(world, data, std::move(options))) {
    std::weak_ptr<ConnectionTransport> weakTransport = transport;
    session->diagnostic = [weakTransport](std::string_view message) {
      auto t = weakTransport.lock();
      if (!t)
        return;
      // One bounded message slot: diagnostic IO must not stall a world callback.
      if (t->diagnosticReady.load(std::memory_order_acquire)) return;
      const auto length = std::min(message.size(), t->diagnosticMessage.size() - 1);
      std::copy_n(message.data(), length, t->diagnosticMessage.data());
      t->diagnosticMessage[length] = '\0';
      t->diagnosticReady.store(true, std::memory_order_release);
    };
  }
};

// Matches Connection.sendPacket's event-loop handoff: immutable work is queued
// in order without a producer mutex. Socket readiness/encoding never run on the
// world thread. A slow connection owns its own bounded queue.
class NetworkWriter {
public:
  explicit NetworkWriter(bool unlimitedNetwork = false)
      : unlimitedNetwork_(unlimitedNetwork),
        producerThreadId_(std::this_thread::get_id()) {}
  ~NetworkWriter() { stop(); }
  void start() {
    assertProducerThread("NetworkWriter::start");
    thread_ = std::thread([this] { run(); });
  }
  void stop() {
    stopping_.store(true, std::memory_order_release);
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }
  // Only connection acceptance uses this lock, outside the simulation tick.
  void add(const std::shared_ptr<ConnectionTransport> &transport) {
    assertProducerThread("NetworkWriter::add");
    {
      std::lock_guard lock(mutex_);
      added_.push_back(transport);
    }
    wake_.notify_one();
  }
  void submit(const std::shared_ptr<ConnectionTransport> &transport,
              std::vector<OutPacket> packets) noexcept {
    assertProducerThread("NetworkWriter::submit");
    if (packets.empty() || transport->dead.load(std::memory_order_acquire)) return;
    if (!transport->outbox.tryPush(packets, !unlimitedNetwork_)) {
      recordBackpressureDisconnect(*transport);
      return;
    }
    wake_.notify_one();
  }
  void recordBackpressureDisconnect(ConnectionTransport &transport) noexcept {
    transport.dead.store(true, std::memory_order_release);
    if (!transport.backpressureCounted.exchange(true, std::memory_order_acq_rel))
      backpressureDisconnects_.fetch_add(1, std::memory_order_relaxed);
  }
  std::size_t backpressureDisconnects() const noexcept {
    return backpressureDisconnects_.load(std::memory_order_acquire);
  }
private:
  void assertProducerThread(const char *op) const noexcept {
    if (std::this_thread::get_id() != producerThreadId_) {
      std::fprintf(stderr, "FATAL: %s invoked off producer thread\n", op);
      std::abort();
    }
  }
  void assertWriterThread(const char *op) const noexcept {
    if (std::this_thread::get_id() != writerThreadId_) {
      std::fprintf(stderr, "FATAL: %s invoked off writer thread\n", op);
      std::abort();
    }
  }
  static void discard(ConnectionTransport &transport) {
    if (!transport.encoding.packets.empty())
      transport.outbox.complete(transport.encoding);
    while (transport.outbox.tryPop(transport.encoding))
      transport.outbox.complete(transport.encoding);
    transport.nextPacket = 0;
  }
  void run() {
    writerThreadId_ = std::this_thread::get_id();
    std::vector<std::shared_ptr<ConnectionTransport>> active, added;
    for (;;) {
      assertWriterThread("NetworkWriter::run");
      {
        std::lock_guard lock(mutex_);
        added.swap(added_);
      }
      for (auto &transport : added) active.push_back(std::move(transport));
      added.clear();
      if (stopping_.load(std::memory_order_acquire)) {
        for (auto &transport : active) discard(*transport);
        break;
      }
      for (auto &ptr : active) {
        auto &transport = *ptr;
        if (transport.diagnosticReady.load(std::memory_order_acquire)) {
          std::fprintf(stderr, "connection: %s\n", transport.diagnosticMessage.data());
          transport.diagnosticReady.store(false, std::memory_order_release);
        }
        if (transport.dead.load(std::memory_order_acquire)) {
          discard(transport);
          continue;
        }
        if (transport.sent == transport.pending.size()) {
          transport.pending.clear();
          transport.sent = 0;
        } else if (transport.sent >= 65536 &&
                   transport.sent >= transport.pending.size() / 2) {
          transport.pending.erase(transport.pending.begin(),
                                  transport.pending.begin() + transport.sent);
          transport.sent = 0;
        }
        // Netty-style writable watermark: retain ordered work rather than
        // repeatedly encoding more data for a socket that cannot drain.
        if (!unlimitedNetwork_ &&
            transport.pending.size() - transport.sent >= 1024 * 1024)
          continue;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (int count = 0; unlimitedNetwork_ || count < 64; ++count) {
          if (transport.encoding.packets.empty()) {
            if (!transport.outbox.tryPop(transport.encoding)) break;
            transport.nextPacket = 0;
          }
          auto &packet = transport.encoding.packets[transport.nextPacket];
          try {
            if (packet.stillValid && !packet.stillValid()) {
              if (++transport.nextPacket == transport.encoding.packets.size())
                transport.outbox.complete(transport.encoding);
              continue;
            }
            if (transport.pending.size() == transport.sent) {
              transport.pending.clear();
              transport.sent = 0;
            }
            if (!unlimitedNetwork_ && !packet.deferred && packet.packetId >= 0) {
              const std::size_t estSize = packet.bytes.size() + 10;
              if (estSize > maxQueuedOutputBytes ||
                  transport.pending.size() - transport.sent >
                      maxQueuedOutputBytes - estSize) {
                recordBackpressureDisconnect(transport);
                break;
              }
            }
            const std::size_t prevSize = transport.pending.size();
            appendEncodedOutPacket(transport.pending, packet,
                                   transport.txCipher);
            if (!unlimitedNetwork_ &&
                transport.pending.size() - transport.sent >
                    maxQueuedOutputBytes) {
              transport.pending.resize(prevSize);
              recordBackpressureDisconnect(transport);
              break;
            }
          } catch (...) {
            transport.dead.store(true, std::memory_order_release);
            break;
          }
          if (++transport.nextPacket == transport.encoding.packets.size())
            transport.outbox.complete(transport.encoding);
          if (!unlimitedNetwork_ &&
              (transport.pending.size() - transport.sent >= 1024 * 1024 ||
               std::chrono::steady_clock::now() >= deadline))
            break;
        }
      }
      std::vector<pollfd> pollFds;
      std::vector<std::shared_ptr<ConnectionTransport>> pollTransports;
      pollFds.reserve(active.size());
      pollTransports.reserve(active.size());
      for (const auto &transport : active) {
        if (transport->dead.load() || transport->sent == transport->pending.size())
          continue;
        pollfd pfd{};
        pfd.fd = transport->socket.get();
        pfd.events = POLLOUT;
        pollFds.push_back(pfd);
        pollTransports.push_back(transport);
      }
      if (!pollFds.empty()) {
#ifdef _WIN32
        (void)WSAPoll(pollFds.data(), static_cast<ULONG>(pollFds.size()), 2);
#else
        (void)::poll(pollFds.data(), static_cast<nfds_t>(pollFds.size()), 2);
#endif
      }
      for (std::size_t i = 0; i < pollFds.size(); ++i) {
        const short revents = pollFds[i].revents;
        auto &transport = pollTransports[i];
        if ((revents & POLLNVAL) != 0) {
          transport->dead.store(true, std::memory_order_release);
          continue;
        }
        if ((revents & (POLLOUT | POLLERR | POLLHUP)) == 0)
          continue;
        const int count = static_cast<int>(::send(
            transport->socket.get(),
            reinterpret_cast<const char *>(transport->pending.data() +
                                           transport->sent),
            static_cast<int>(transport->pending.size() - transport->sent), 0));
        if (count > 0)
          transport->sent += static_cast<std::size_t>(count);
        else if (!wouldBlock())
          transport->dead.store(true, std::memory_order_release);
      }
      std::erase_if(active, [](const auto &transport) {
        if (transport->dead.load()) {
          discard(*transport);
          return true;
        }
        if (transport->closing.load(std::memory_order_acquire) &&
            transport->sent == transport->pending.size() &&
            transport->encoding.packets.empty() && transport->outbox.empty()) {
          transport->flushed.store(true, std::memory_order_release);
          return true;
        }
        return false;
      });
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(2), [&] {
        if (stopping_.load(std::memory_order_acquire) || !added_.empty()) return true;
        return std::any_of(active.begin(), active.end(), [this](const auto &transport) {
          return transport->dead.load() || transport->closing.load() ||
                 ((!transport->outbox.empty() || !transport->encoding.packets.empty()) &&
                  (unlimitedNetwork_ ||
                   transport->pending.size() - transport->sent < 1024 * 1024));
        });
      });
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::shared_ptr<ConnectionTransport>> added_;
  std::atomic<bool> stopping_{false};
  bool unlimitedNetwork_ = false;
  std::thread::id producerThreadId_;
  std::thread::id writerThreadId_{};
  std::atomic<std::size_t> backpressureDisconnects_{0};
  std::thread thread_;
};

int integer(const std::string &value, int lo, int hi) {
  std::size_t consumed;
  int n = std::stoi(value, &consumed);
  if (consumed != value.size() || n < lo || n > hi)
    throw ProtocolError("invalid numeric argument");
  return n;
}
std::filesystem::path utf8Path(const std::string &value) {
  return std::filesystem::path(std::u8string(value.begin(), value.end()));
}
class TicketedWorldLock {
public:
  explicit TicketedWorldLock(const std::filesystem::path &directory) {
#if defined(__linux__)
    const auto path = directory / "session.lock";
    fd_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0666);
    if (fd_ < 0)
      throw ProtocolError("cannot open session.lock: " + path.string());
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = 0;
    lock.l_len = 0;
    if (::fcntl(fd_, F_SETLK, &lock) != 0) {
      ::close(fd_);
      fd_ = -1;
      throw ProtocolError("world is already locked: " + path.string());
    }
#else
    (void)directory;
    throw ProtocolError(
        "--ticketed-world write mode is currently supported only on Linux");
#endif
  }
  ~TicketedWorldLock() {
#if defined(__linux__)
    if (fd_ >= 0)
      ::close(fd_);
#endif
  }
  TicketedWorldLock(const TicketedWorldLock &) = delete;
  TicketedWorldLock &operator=(const TicketedWorldLock &) = delete;
private:
#if defined(__linux__)
  int fd_ = -1;
#endif
};

// These callbacks capture the NetworkWriter and connection list. Detach them
// before either dependency leaves scope on normal shutdown or exception unwind.
class NetworkTeardownGuard {
public:
  NetworkTeardownGuard() = default;
  void trackWorldSet(ServerWorldSet *worldSet) { worldSet_ = worldSet; }
  void track(World *world, WorldChunkManager *manager) {
    if (world)
      worlds_.push_back(world);
    if (manager)
      managers_.push_back(manager);
  }
  ~NetworkTeardownGuard() { detach(); }
  NetworkTeardownGuard(const NetworkTeardownGuard &) = delete;
  NetworkTeardownGuard &operator=(const NetworkTeardownGuard &) = delete;
  void detach() noexcept {
    if (worldSet_) {
      worldSet_->setPlayerPortalTransferHandler({});
      worldSet_->setWorldClockChangedHandler({});
      worldSet_ = nullptr;
    }
    commandBlockBindingStorage() = {};
    for (World *world : worlds_) {
      world->commandBlockExecutor = nullptr;
      world->observers().functionExecutor = {};
      world->observers().lightPublicationObserver = {};
      world->observers().lightChunkLifecycleObserver = {};
      world->observers().blockUpdateObserver = {};
      world->observers().blockEventObserver = {};
      world->observers().blockEntitySyncObserver = {};
      world->observers().blockUpdatesBroadcastObserver = {};
      world->observers().entityTrackingBroadcastObserver = {};
      world->observers().entityAddedObserver = {};
      world->observers().entityRemovedObserver = {};
      world->observers().entityTakenObserver = {};
      world->observers().entityEventObserver = {};
      world->observers().entityEventTrackingOnlyObserver = {};
      world->observers().entityEventSelfOnlyObserver = {};
      world->observers().hurtAnimationObserver = {};
      world->observers().entityAnimateObserver = {};
      world->observers().blockDestructionObserver = {};
      world->observers().explosionObserver = {};
      world->observers().levelEventObserver = {};
      world->observers().soundObserver = {};
      world->observers().soundEntityObserver = {};
      world->observers().particleObserver = {};
      world->observers().titleObserver = {};
      world->observers().systemChatObserver = {};
      world->observers().fallingBlockLandObserver = {};
      world->observers().weatherEventObserver = {};
      world->observers().nightSkippedObserver = {};
    }
    for (WorldChunkManager *manager : managers_) {
      manager->managedChunkInstalled = {};
      manager->managedChunkRemoved = {};
    }
  }
private:
  ServerWorldSet *worldSet_ = nullptr;
  std::vector<World *> worlds_;
  std::vector<WorldChunkManager *> managers_;
};

class FixtureCreeper final : public LivingEntity {
public:
  FixtureCreeper() : LivingEntity("minecraft:creeper") {}
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override {
    if (source.kind == DamageKind::Cramming)
      return false;
    return LivingEntity::hurtServer(world, source, amount);
  }
};

} // namespace
int runServer(int argc, char **argv) {
  try {
    std::filesystem::path assets = TUFF_PROTOCOL_DIR, worldPath,
                          schematicPath, ticketedWorldPath, worldgenDirectory;
    std::optional<std::int64_t> requestedSeed;
    std::string bindHost = "127.0.0.1";
    bool worldgenDisabled = false;
    bool lightingDisabled = false;
    // S-3b：默认异步投递光照，SPAWN 使用零开销天空柱亮度估算；
    // --sync-worldgen-light 改为生成期同步内联算光，--async-worldgen-light 显式确认异步。
    bool asyncWorldGenLight = true;
    bool saveOnlyOnUnload = true;
    std::string requestedDimension;
    std::vector<std::filesystem::path> blockTagPacks;
    int port = 25565, maxTicks = 0, forceMargin = 2;
    int simulationDistance = 10;
    int worldgenThreads = 0;
    int entityCramCount = 100;
    bool explicitSpawn = false, explicitOffset = false;
    bool explicitViewDistance = false, explicitTicketViewDistance = false;
    bool tickReportEnabled = true;
    bool consoleEnabled = true, fluidFixture = false, entityFixture = false,
         singlePlatform = false;
    LitematicOptions schematicOptions;
    AnvilLoadOptions anvilOptions;
    ServerOptions options;
    options.spawnPlayerEntity = true;
    LightWorkerOptions lightOptions;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--help") {
        std::cout
            << "tuff_server [--port 25565] [--bind 127.0.0.1] [--assets directory] "
               "[--world directory | --schematic file | "
               "--ticketed-world directory]\n"
               "  [--seed N] [--dimension namespace:path] [--chunk x,z ...] [--ticks N] "
               "[--spawn x,y,z] [--offset x,y,z] [--view-distance 3] "
               "[--force-margin 2]\n"
               "  [--allow-unsupported] [--skip-non-full-chunks]\n"
               "  [--fluid-basin] [--single-platform] [--no-console] "
               "[--no-network-limit] "
               "[--light-workers 1] [--ticket-view-distance 3] "
               "[--simulation-distance 10] [--command-permission-level 0] "
               "[--data-pack path ...] [--worldgen directory | --no-worldgen] "
               "[--worldgen-threads N] "
               "[--no-light] [--sync-worldgen-light|--async-worldgen-light] [--eager-autosave] "
               "[--wait-light-before-send] [--online-mode] [--compression-threshold N] [--region-compression deflate|lz4|none]\n"
               "Offline --world/--schematic modes do not save. "
               "--ticketed-world opens the overworld region and session.lock "
               "for writes; missing chunks are generated only when a "
               "26.1 worldgen asset directory is available.\n";
        return 0;
      }
      if (arg == "--no-console") {
        consoleEnabled = false;
        continue;
      }
      if (arg == "--no-tick-report") {
        tickReportEnabled = false;
        continue;
      }
      if (arg == "--no-network-limit") {
        options.unlimitedNetwork = true;
        continue;
      }
      if (arg == "--no-worldgen") {
        worldgenDisabled = true;
        continue;
      }
      if (arg == "--no-light") {
        lightingDisabled = true;
        continue;
      }
      if (arg == "--sync-worldgen-light") {
        asyncWorldGenLight = false;
        continue;
      }
      if (arg == "--async-worldgen-light") {
        // 默认已是异步模式，这里显式确认。
        asyncWorldGenLight = true;
        continue;
      }
      if (arg == "--eager-autosave") {
        saveOnlyOnUnload = false;
        continue;
      }
      if (arg == "--wait-light-before-send") {
        options.sendChunksBeforeLightReady = false;
        continue;
      }
      if (arg == "--online-mode") {
        options.onlineMode = true;
        continue;
      }
      if (arg == "--debug-redstone-kit") {
        options.grantDebugRedstoneKit = true;
        continue;
      }
      if (arg == "--allow-unsupported") {
        // Preview only: unimplemented schematic blocks become smooth_stone and
        // are reported on stdout as SUBSTITUTED lines.
        schematicOptions.substituteUnsupported = true;
        continue;
      }
      if (arg == "--skip-non-full-chunks") {
        anvilOptions.skipNonFullChunks = true;
        continue;
      }
      if (arg == "--fluid-basin") {
        // Validation fixture for validation/protocol775/backpressure_test.py:
        // a set of sealed 1x1 shafts whose falling water touches several Y
        // sections. It is not a world generator and does not run in normal use.
        fluidFixture = true;
        continue;
      }
      if (arg == "--entity-fixture") {
        entityFixture = true;
        continue;
      }
      if (arg == "--entity-cram-count") {
        if (i + 1 >= argc)
          throw ProtocolError("argument needs a value");
        entityCramCount = integer(argv[++i], 1, 5000);
        entityFixture = true;
        continue;
      }
      if (arg == "--single-platform") {
        singlePlatform = true;
        continue;
      }
      if (i + 1 >= argc)
        throw ProtocolError("argument needs a value");
      const std::string value = argv[++i];
      if (arg == "--port")
        port = integer(value, 0, 65535);
      else if (arg == "--ticks")
        maxTicks = integer(value, 1, 10000000);
      else if (arg == "--assets")
        assets = utf8Path(value);
      else if (arg == "--data-pack")
        blockTagPacks.push_back(utf8Path(value));
      else if (arg == "--worldgen")
        worldgenDirectory = utf8Path(value);
      else if (arg == "--worldgen-threads")
        worldgenThreads = integer(value, 1, std::numeric_limits<int>::max());
      else if (arg == "--dimension")
        requestedDimension = normalizeDimensionId(value);
      else if (arg == "--world")
        worldPath = utf8Path(value);
      else if (arg == "--ticketed-world")
        ticketedWorldPath = utf8Path(value);
      else if (arg == "--seed") {
        std::size_t idx = 0;
        const long long parsed = std::stoll(value, &idx, 10);
        if (idx != value.size())
          throw ProtocolError("seed must be a 64-bit signed integer");
        requestedSeed = static_cast<std::int64_t>(parsed);
      } else if (arg == "--bind")
        bindHost = value;
      else if (arg == "--schematic")
        schematicPath = utf8Path(value);
      else if (arg == "--view-distance") {
        options.viewDistance = integer(value, 2, maxViewDistance);
        explicitViewDistance = true;
      } else if (arg == "--ticket-view-distance") {
        options.ticketViewDistance = integer(value, 2, 32);
        explicitTicketViewDistance = true;
      } else if (arg == "--simulation-distance")
        simulationDistance = integer(value, 2, 32);
      else if (arg == "--force-margin")
        forceMargin = integer(value, 0, 16);
      else if (arg == "--light-workers") {
        if (integer(value, 1, 2) != 1)
          throw ProtocolError("--light-workers only supports one worker");
      } else if (arg == "--command-permission-level")
        options.commandPermissionLevel = integer(value, 0, 4);
      else if (arg == "--offset") {
        std::istringstream in(value);
        char a, b;
        if (!(in >> schematicOptions.offset.x >> a >>
              schematicOptions.offset.y >> b >> schematicOptions.offset.z) ||
            a != ',' || b != ',' || !in.eof() ||
            std::abs(static_cast<long long>(schematicOptions.offset.x)) >
                29999984 ||
            std::abs(static_cast<long long>(schematicOptions.offset.z)) >
                29999984)
          throw ProtocolError(
              "offset must be integer x,y,z within world bounds");
        explicitOffset = true;
      } else if (arg == "--chunk") {
        const auto comma = value.find(',');
        if (comma == std::string::npos)
          throw ProtocolError("chunk must be x,z");
        options.chunks.emplace_back(
            integer(value.substr(0, comma), -1874999, 1874999),
            integer(value.substr(comma + 1), -1874999, 1874999));
      } else if (arg == "--spawn") {
        explicitSpawn = true;
        std::istringstream in(value);
        char a, b;
        if (!(in >> options.spawn.x >> a >> options.spawn.y >> b >>
              options.spawn.z) ||
            a != ',' || b != ',' || !in.eof() ||
            !std::isfinite(options.spawn.x) ||
            !std::isfinite(options.spawn.y) ||
            !std::isfinite(options.spawn.z) ||
            std::abs(options.spawn.x) > 29999984 ||
            std::abs(options.spawn.z) > 29999984 ||
            std::abs(options.spawn.y) > 20000000)
          throw ProtocolError("spawn must be finite x,y,z");
      } else if (arg == "--compression-threshold") {
        options.compressionThreshold =
            integer(value, -1, static_cast<int>(maxUncompressedFrameSize));
      } else if (arg == "--region-compression") {
        if (!tuff::region::configureCompression(value))
          throw ProtocolError(
              "region-compression must be deflate, lz4, or none");
      } else
        throw ProtocolError("unknown argument " + arg);
    }
    const int sourceModes = int(!worldPath.empty()) +
                            int(!schematicPath.empty()) +
                            int(!ticketedWorldPath.empty());
    if (sourceModes > 1)
      throw ProtocolError(
          "choose exactly one of --world, --schematic, --ticketed-world");
    if (!ticketedWorldPath.empty()) {
      if (fluidFixture || explicitOffset || !options.chunks.empty())
        throw ProtocolError(
            "--ticketed-world is incompatible with --chunk, --offset and "
            "--fluid-basin");
    } else if (requestedSeed.has_value()) {
      throw ProtocolError("--seed requires --ticketed-world");
    }
    if (requestedSeed.has_value()) {
      if (!explicitViewDistance)
        options.viewDistance = maxViewDistance;
      if (!explicitTicketViewDistance)
        options.ticketViewDistance = maxViewDistance;
    }
    if (schematicPath.empty() && explicitOffset)
      throw ProtocolError("--offset requires --schematic");
    if (anvilOptions.skipNonFullChunks && worldPath.empty())
      throw ProtocolError("--skip-non-full-chunks requires --world");
    if (worldgenDisabled)
      worldgenDirectory.clear();
    else if (worldgenDirectory.empty()) {
      const std::filesystem::path candidate =
          std::filesystem::path(assets).parent_path() / "worldgen26_1";
      if (std::filesystem::is_directory(candidate))
        worldgenDirectory = candidate;
    }
    if (options.onlineMode && !options.rsaKeyPair) {
      options.rsaKeyPair = std::make_shared<const crypto::RsaKeyPair>(
          crypto::generateRsa1024KeyPair());
    }
    ProtocolData data(assets);
    std::unique_ptr<World> standaloneWorld;
    std::optional<ServerWorldSet> worldSet;
    const auto explicitBlockTagPacks = blockTagPacks;
    auto selectPacks = [&](const std::filesystem::path &path,
                           const nbt::RootTag &root) {
      auto selection = selectWorldDataPacks(path, root);
      for (const auto &message : selection.diagnostics)
        std::cerr << "BLOCK_TAGS: " << message << std::endl;
      blockTagPacks = std::move(selection.paths);
      blockTagPacks.insert(blockTagPacks.end(), explicitBlockTagPacks.begin(),
                           explicitBlockTagPacks.end());
    };
    auto configureDimensionOptions =
        [&](const DimensionStem &stem, const std::vector<DimensionStem> &all,
            const worldgen::ChunkGenerator *generator = nullptr) {
      options.dimensionId = stem.id;
      options.dimensionTypeId =
          stem.type.id.empty() ? stem.typeId : stem.type.id;
      options.seaLevel =
          generator ? generator->seaLevel() : stem.type.defaultSeaLevel;
      options.availableDimensions.clear();
      for (const auto &entry : all)
        options.availableDimensions.push_back(entry.id);
    };
    auto createStandaloneWorld = [&](const DimensionTypeSpec &spec,
                                     std::string_view dimId) {
      standaloneWorld =
          std::make_unique<World>(spec, 1000000, dimId);
    };
    auto loadBlockTagsInto = [&](World &targetWorld) {
      if (blockTagPacks.empty())
        return;
      const auto reload = targetWorld.reloadBlockTags(blockTagPacks);
      for (const auto &message : reload.diagnostics)
        std::cerr << "BLOCK_TAGS: " << message << std::endl;
      if (!reload.applied)
        throw ProtocolError("cannot load block tag packs");
      std::cout << "BLOCK_TAGS loaded packs=" << blockTagPacks.size()
                << std::endl;
    };
    const auto ticketRecordLess = [](const PersistentTicketRecord &a,
                                     const PersistentTicketRecord &b) {
      return std::tie(a.x, a.z, a.type, a.level, a.ticksLeft) <
             std::tie(b.x, b.z, b.type, b.level, b.ticksLeft);
    };
    // The lock outlives the world set so exception unwinding still protects the
    // managers' best-effort final save.
    std::unique_ptr<TicketedWorldLock> ticketedLock;
    DimensionLevel *primaryTicketedLevel = nullptr;
    if (!ticketedWorldPath.empty()) {
      if (requestedSeed.has_value()) {
        if (ensureWorldDirectory(ticketedWorldPath, *requestedSeed)) {
          std::cout << "TICKETED_WORLD_CREATED seed=" << *requestedSeed
                    << " path=" << ticketedWorldPath.string() << std::endl;
        }
      }
      ticketedLock = std::make_unique<TicketedWorldLock>(ticketedWorldPath);
      const std::string targetDim = requestedDimension.empty()
                                        ? std::string("minecraft:overworld")
                                        : requestedDimension;
      ServerWorldOptions worldOpts;
      worldOpts.withChunkManagers = true;
      worldOpts.viewDistance = options.ticketViewDistance;
      worldOpts.simulationDistance = simulationDistance;
      worldOpts.extraBlockTagPacks = explicitBlockTagPacks;
      worldOpts.worldgenDirectory = worldgenDirectory;
      worldOpts.worldgenThreads = worldgenThreads;
      worldOpts.asyncWorldGenLight = asyncWorldGenLight;
      worldOpts.saveOnlyOnUnload = saveOnlyOnUnload;
      worldSet = ServerWorldSet::open(ticketedWorldPath, worldOpts);
      if (requestedSeed.has_value() &&
          worldSet->metadata().seed != *requestedSeed) {
        throw ProtocolError(
            "--seed (" + std::to_string(*requestedSeed) +
            ") does not match existing world seed (" +
            std::to_string(worldSet->metadata().seed) + ")");
      }
      if (!worldgenDirectory.empty()) {
        options.isFlat = false;
        options.hashedSeed = obfuscateSeed(worldSet->metadata().seed);
      }
      std::cout << "TICKETED_WORLDGEN "
                << (worldgenDirectory.empty()
                        ? std::string("disabled")
                        : worldgenDirectory.string())
                << " worldgen_threads="
                << (worldgenThreads > 0 ? std::to_string(worldgenThreads)
                                        : std::string("auto"))
                << std::endl;
      for (const auto &message : worldSet->dataPackSelection().diagnostics)
        std::cerr << "BLOCK_TAGS: " << message << std::endl;
      blockTagPacks = worldSet->blockTagPacks();
      if (!blockTagPacks.empty())
        std::cout << "BLOCK_TAGS loaded packs=" << blockTagPacks.size()
                  << std::endl;
      primaryTicketedLevel = worldSet->find(targetDim);
      if (!primaryTicketedLevel || !primaryTicketedLevel->chunkManager) {
        throw ProtocolError("--ticketed-world has no region for " + targetDim);
      }
      configureDimensionOptions(primaryTicketedLevel->stem,
                                worldSet->metadata().dimensions,
                                primaryTicketedLevel->generator.get());
      World &pw = *primaryTicketedLevel->world;
      std::cout << "TICKETED_GAME_RULES advanceTime="
                << worldSet->metadata().gameRules.advanceTime
                << " tntExplodes=" << pw.rules.tntExplodes
                << " waterSourceConversion=" << pw.rules.waterSourceConversion
                << " lavaSourceConversion=" << pw.rules.lavaSourceConversion
                << " randomTickSpeed=" << pw.rules.randomTickSpeed
                << std::endl;
      for (const BuiltinWorldClock clock :
           {BuiltinWorldClock::Overworld, BuiltinWorldClock::TheEnd}) {
        const WorldClockState &state =
            worldSet->metadata().worldClocks.state(clock);
        std::cout << "TICKETED_WORLD_CLOCK "
                  << (clock == BuiltinWorldClock::Overworld
                          ? "minecraft:overworld"
                          : "minecraft:the_end")
                  << " total_ticks=" << state.totalTicks
                  << " partial_tick=" << state.partialTick
                  << " rate=" << state.rate
                  << " paused=" << (state.paused ? 1 : 0) << std::endl;
      }
      std::sort(primaryTicketedLevel->initialTickets.begin(),
                primaryTicketedLevel->initialTickets.end(), ticketRecordLess);
      if (!primaryTicketedLevel->initialTickets.empty()) {
        std::cout << "TICKETED_TICKETS_LOADED "
                  << primaryTicketedLevel->initialTickets.size() << std::endl;
      }
      std::cout << "TICKETED_DIMENSIONS count=" << worldSet->levels().size()
                << " initial=" << primaryTicketedLevel->stem.id << std::endl;
    } else if (!worldPath.empty()) {
      const WorldMetadata meta = loadWorldMetadata(worldPath);
      const std::string targetDim = requestedDimension.empty()
                                        ? std::string("minecraft:overworld")
                                        : requestedDimension;
      const DimensionStem *stem = meta.findDimension(targetDim);
      if (!stem)
        throw ProtocolError("--world does not contain dimension " + targetDim);
      createStandaloneWorld(stem->type, stem->id);
      configureDimensionOptions(*stem, meta.dimensions);
      selectPacks(worldPath, meta.levelRoot);
      loadBlockTagsInto(*standaloneWorld);
    } else {
      DimensionStem stem{"minecraft:overworld", "minecraft:overworld",
                         overworldDimensionType()};
      if (!requestedDimension.empty()) {
        const auto builtin = findBuiltinDimensionType(requestedDimension);
        if (!builtin)
          throw ProtocolError("unknown builtin dimension for standalone mode: " +
                              requestedDimension);
        stem.id = requestedDimension;
        stem.typeId = requestedDimension;
        stem.type = *builtin;
      }
      createStandaloneWorld(stem.type, stem.id);
      configureDimensionOptions(stem, {stem});
      loadBlockTagsInto(*standaloneWorld);
    }
    World &world = worldSet ? *primaryTicketedLevel->world : *standaloneWorld;
    if (!schematicPath.empty()) {
      if (!options.chunks.empty())
        throw ProtocolError(
            "--schematic loads its complete simulation region; omit --chunk");
      // A schematic generator's DataVersion is not trusted. Check every used
      // state against the actual 26.1 registry before mutating the world.
      schematicOptions.validateState = [&](const BlockState &state) {
        data.registry.stateId(state);
      };
      auto imported = loadLitematic(schematicPath, schematicOptions);
      importWorld(imported.world, world);
      const int minChunkX =
          static_cast<int>(std::floor(imported.min.x / 16.0)) - forceMargin;
      const int minChunkZ =
          static_cast<int>(std::floor(imported.min.z / 16.0)) - forceMargin;
      const int maxChunkX =
          static_cast<int>(std::floor((imported.maxExclusive.x - 1) / 16.0)) +
          forceMargin;
      const int maxChunkZ =
          static_cast<int>(std::floor((imported.maxExclusive.z - 1) / 16.0)) +
          forceMargin;
      // Explicit empty forced chunks allow movement across the schematic edge;
      // this does not generate terrain or add loading tickets.
      for (int x = minChunkX; x <= maxChunkX; ++x)
        for (int z = minChunkZ; z <= maxChunkZ; ++z) {
          world.loadChunk(x, z);
          options.chunks.emplace_back(x, z);
        }
      if (!explicitSpawn) {
        options.spawn = {
            imported.min.x +
                std::min(8.5, imported.maxExclusive.x - imported.min.x - 0.5),
            std::min(double(world.maxY() - 1), imported.maxExclusive.y + 4.0),
            imported.min.z +
                std::min(8.5, imported.maxExclusive.z - imported.min.z - 0.5)};
      }
      std::cout << "SCHEMATIC regions=" << imported.regionCount
                << " blocks=" << imported.world.blocks.size()
                << " anvils_replaced=" << imported.replacedAnvils
                << " signs_skipped=" << imported.skippedSigns
                << " sign_block_entities_skipped="
                << imported.skippedSignBlockEntities
                << " entities=" << world.entities.size()
                << " independent_entity_uuids="
                << imported.regeneratedEntityUuids
                << " source_data_version=" << imported.sourceDataVersion
                << " forced_chunks=" << options.chunks.size()
                << " offset=" << schematicOptions.offset.x << ','
                << schematicOptions.offset.y << ',' << schematicOptions.offset.z
                << " spawn=" << options.spawn.x << ',' << options.spawn.y << ','
                << options.spawn.z << std::endl;
      for (const auto &[name, count] : imported.substitutedBlocks)
        std::cout << "SUBSTITUTED " << name << " x" << count
                  << " -> minecraft:smooth_stone" << std::endl;
      for (const auto &[name, count] : imported.skippedUnsupportedBlockTicks)
        std::cout << "SKIPPED unsupported_block_tick=" << name
                  << " count=" << count << std::endl;
      for (const auto &[name, count] : imported.skippedUnsupportedFluidTicks)
        std::cout << "SKIPPED unsupported_fluid_tick=" << name
                  << " count=" << count << std::endl;
      if (imported.skippedUnsupportedBlockEntities ||
          imported.skippedUnsupportedEntities)
        std::cout << "SKIPPED unsupported_block_entities="
                  << imported.skippedUnsupportedBlockEntities
                  << " unsupported_entities="
                  << imported.skippedUnsupportedEntities << std::endl;
    } else if (!worldPath.empty()) {
      phmap::flat_hash_set<std::uint64_t> requestedChunks;
      requestedChunks.reserve(options.chunks.size());
      for (const auto &[cx, cz] : options.chunks)
        requestedChunks.insert(packChunkPosKey(cx, cz));
      if (!requestedChunks.empty()) {
        anvilOptions.chunkFilter = [&requestedChunks](int cx, int cz) {
          return requestedChunks.contains(packChunkPosKey(cx, cz));
        };
      }
      const std::filesystem::path regionDir =
          dimensionRegionDirectory(worldPath, world.dimensionId());
      if (!std::filesystem::is_directory(regionDir)) {
        throw ProtocolError("--world has no region directory for " +
                            world.dimensionId() + ": " + regionDir.string());
      }
      const AnvilWorldImportSummary summary =
          loadAnvilWorldInto(worldPath, regionDir, world, anvilOptions);
      if (options.chunks.empty()) {
        options.chunks = summary.loadedChunks;
      } else {
        for (auto [x, z] : options.chunks)
          if (!world.isChunkLoaded(x, z))
            throw ProtocolError("requested chunk absent from save");
      }
      std::cout << "WORLD loaded_chunks=" << summary.loadedChunks.size()
                << " skipped_non_full_chunks=" << summary.skippedNonFullChunks
                << " block_ticks=" << summary.loadedBlockTicks
                << " fluid_ticks=" << summary.loadedFluidTicks
                << " block_entities=" << summary.loadedBlockEntities
                << " entities=" << summary.loadedEntities << std::endl;
    } else if (worldSet) {
      // Opt-in async managed world. startup read only metadata; region reads
      // happen on each dimension's lifecycle worker.
    } else {
      if (options.chunks.empty()) {
        const int radius = singlePlatform ? options.viewDistance : 1;
        for (int x = -radius; x <= radius; ++x)
          for (int z = -radius; z <= radius; ++z)
            options.chunks.emplace_back(x, z);
      }
      // Explicit in-memory demonstration fixture, not a world generator.
      for (auto [cx, cz] : options.chunks) {
        world.loadChunk(cx, cz);
        if (!singlePlatform || (cx == 0 && cz == 0)) {
          for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z)
              world.rawSetBlock({cx * 16 + x, 64, cz * 16 + z},
                                defaultState("smooth_stone"));
        }
      }
      if (fluidFixture) {
        std::size_t columns = 0;
        for (auto [cx, cz] : options.chunks) {
          const int bx = cx * 16 + 8, bz = cz * 16 + 8;
          // A sealed vertical shaft: floor at y=48, air from y=49..63, and a
          // stone ring around each shaft cell. Falling water therefore writes
          // into the lower section (y=48..63) as well as the source section.
          world.rawSetBlock({bx, 48, bz}, defaultState("smooth_stone"));
          for (int y = 49; y <= 63; ++y) {
            world.rawSetBlock({bx, y, bz}, Blocks::AIR.defaultState());
            for (int dx = -1; dx <= 1; ++dx)
              for (int dz = -1; dz <= 1; ++dz)
                if (dx || dz)
                  world.rawSetBlock({bx + dx, y, bz + dz},
                                    defaultState("smooth_stone"));
          }
          for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz)
              if (dx || dz)
                world.rawSetBlock({bx + dx, 64, bz + dz},
                                  defaultState("smooth_stone"));
          world.rawSetBlock({bx, 64, bz}, Blocks::AIR.defaultState());
          // A small surface pool in the same chunk writes within the source
          // section (y=64..79), while the shaft writes into y=48..63.
          for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) {
              world.rawSetBlock({bx + 4 + dx, 63, bz + 4 + dz},
                                defaultState("smooth_stone"));
              world.rawSetBlock({bx + 4 + dx, 64, bz + 4 + dz},
                                Blocks::AIR.defaultState());
            }
          // Normal placement path: onPlace queues the first fluid tick.
          world.setBlock({bx, 64, bz},
                         defaultState("water").with("level", "0"));
          world.setBlock({bx + 4, 64, bz + 4},
                         defaultState("water").with("level", "0"));
          ++columns;
        }
        std::cout << "FLUID_FIXTURE columns=" << columns
                  << " y=48..64 source_section=4 lower_section=3"
                  << std::endl;
      }
      if (entityFixture) {
        auto buildGlassCage = [&](int cx, int cz) {
          for (int y = 65; y <= 67; ++y) {
            world.setBlock({cx - 1, y, cz}, defaultState("glass"), 0);
            world.setBlock({cx + 1, y, cz}, defaultState("glass"), 0);
            world.setBlock({cx, y, cz - 1}, defaultState("glass"), 0);
            world.setBlock({cx, y, cz + 1}, defaultState("glass"), 0);
          }
          world.setBlock({cx, 68, cz}, defaultState("glass"), 0);
        };
        // Cage 1 at (4, 65, 8): N creepers ignoring cramming damage.
        buildGlassCage(4, 8);
        for (int i = 0; i < entityCramCount; ++i) {
          auto creeper = std::make_shared<FixtureCreeper>();
          const double ox = 4.5 + ((i % 5) - 2) * 0.04;
          const double oz = 8.5 + (((i / 5) % 5) - 2) * 0.04;
          creeper->setPos(ox, 65.0, oz);
          world.addEntity(creeper);
        }
        // Cage 2 at (12, 65, 8): 200 non-pushable items + 20 armor stands + 2 creepers.
        buildGlassCage(12, 8);
        for (int i = 0; i < 200; ++i) {
          auto item = std::make_shared<ItemEntity>(
              world, Vec3{12.5, 65.0, 8.5}, itemStack(Items::COBBLESTONE, 64));
          item->setDeltaMovement(0.0, 0.0, 0.0);
          item->pickupDelay = 32767;
          item->age = -32768;
          world.addEntity(item);
        }
        for (int i = 0; i < 20; ++i) {
          auto stand = std::make_shared<ArmorStand>(world, Vec3{12.5, 65.0, 8.5});
          world.addEntity(stand);
        }
        for (int i = 0; i < 2; ++i) {
          auto c = std::make_shared<FixtureCreeper>();
          c->setPos(12.4 + i * 0.2, 65.0, 8.5);
          world.addEntity(c);
        }
        // Track + Minecarts + Boat + Step-up slabs around z=12..14.
        for (int x = 6; x <= 10; ++x)
          world.setBlock({x, 65, 12}, defaultState("rail"), 0);
        world.spawnMinecart({7.5, 65.0625, 12.5});
        world.spawnMinecart({9.5, 65.0625, 12.5});
        auto boat = std::make_shared<Boat>(world, Vec3{12.5, 65.0, 12.5},
                                           "minecraft:oak_boat",
                                           "minecraft:oak_boat");
        world.addEntity(boat);
        world.setBlock({7, 65, 14}, defaultState("stone_slab").with("type", "bottom"), 0);
        world.setBlock({8, 65, 14}, defaultState("smooth_stone"), 0);
        std::cout << "ENTITY_FIXTURE creepers=" << entityCramCount
                  << " cage1=(4.5,65,8.5) cage2=(12.5,65,8.5) "
                  << "total_entities=" << world.entities.size() << std::endl;
      }
    }
    std::sort(options.chunks.begin(), options.chunks.end());
    options.chunks.erase(
        std::unique(options.chunks.begin(), options.chunks.end()),
        options.chunks.end());
    // The native protocol path uses published light rather than placeholder
    // brightness. Initial chunk sends wait asynchronously for the first complete
    // worker snapshot; no connection callback waits on the light worker.
    if (lightingDisabled) {
      // 无光世界：不创建 LightService，生成/存档/刻循环仍按无光照路径工作。
      std::cout << "LIGHTING disabled" << std::endl;
    } else if (worldSet) {
      worldSet->enableLighting(lightOptions);
    } else {
      world.enableLighting(lightOptions);
    }
    std::vector<ChunkTicketPos> prewarmTickets;
    if (worldSet && primaryTicketedLevel && primaryTicketedLevel->chunkManager &&
        primaryTicketedLevel->generator != nullptr &&
        (requestedSeed.has_value() ||
         !std::filesystem::exists(primaryTicketedLevel->regionDirectory) ||
         std::filesystem::is_empty(primaryTicketedLevel->regionDirectory))) {
      auto &mgr = *primaryTicketedLevel->chunkManager;
      World &pw = *primaryTicketedLevel->world;
      const int scx = static_cast<int>(std::floor(options.spawn.x)) >> 4;
      const int scz = static_cast<int>(std::floor(options.spawn.z)) >> 4;
      for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
          const ChunkTicketPos cp{scx + dx, scz + dz};
          if (!mgr.ticketSources().tickets().storage().hasForcedTicket(cp)) {
            (void)mgr.setForced(cp, true);
            prewarmTickets.push_back(cp);
          }
        }
      }
      const auto prewarmDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (std::chrono::steady_clock::now() < prewarmDeadline) {
        worldSet->pumpAll();
        pw.drainLightPublications();
        bool allLoaded = true;
        for (int dx = -1; dx <= 1 && allLoaded; ++dx)
          for (int dz = -1; dz <= 1 && allLoaded; ++dz)
            if (!pw.isChunkLoaded(scx + dx, scz + dz))
              allLoaded = false;
        if (allLoaded) {
          if (pw.lightService())
            pw.lightService()->flushAndWait();
          pw.drainLightPublications();
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      if (!explicitSpawn) {
        const int originX = (scx << 4) + 8;
        const int originZ = (scz << 4) + 8;
        int bestX = originX, bestZ = originZ;
        int bestY = 64;
        bool foundDry = false;
        for (int r = 0; r <= 7 && !foundDry; ++r) {
          for (int ox = -r; ox <= r && !foundDry; ++ox) {
            for (int oz = -r; oz <= r && !foundDry; ++oz) {
              if (std::max(std::abs(ox), std::abs(oz)) != r)
                continue;
              const int tx = originX + ox;
              const int tz = originZ + oz;
              auto *wc = pw.chunkMap().findWorldChunk(tx >> 4, tz >> 4);
              if (!wc)
                continue;
              const int topY =
                  wc->getHeight(HeightmapType::MotionBlocking, tx & 15, tz & 15);
              if (topY < pw.minY())
                continue;
              const BlockState ground = pw.getBlock({tx, topY, tz});
              if (fluidStateOf(ground).isEmpty() && !ground.isAir()) {
                int standY = topY + 1;
                while (standY + 1 < pw.maxY() &&
                       (!pw.getBlock({tx, standY, tz}).isAir() ||
                        !pw.getBlock({tx, standY + 1, tz}).isAir())) {
                  ++standY;
                }
                bestX = tx;
                bestZ = tz;
                bestY = standY;
                foundDry = true;
              }
            }
          }
        }
        if (foundDry) {
          options.spawn = {bestX + 0.5, static_cast<double>(bestY),
                           bestZ + 0.5};
        } else if (auto *wc = pw.chunkMap().findWorldChunk(scx, scz)) {
          const int topY = wc->getHeight(HeightmapType::WorldSurface, 8, 8);
          options.spawn = {originX + 0.5,
                           static_cast<double>(std::max(topY + 1, 64)),
                           originZ + 0.5};
        }
      }
      worldSet->setWorldSpawn(
          Pos{static_cast<int>(std::floor(options.spawn.x)),
              static_cast<int>(std::floor(options.spawn.y)),
              static_cast<int>(std::floor(options.spawn.z))},
          "minecraft:overworld");
      std::cout << "TICKETED_SPAWN x=" << options.spawn.x
                << " y=" << options.spawn.y << " z=" << options.spawn.z
                << " view_distance=" << options.viewDistance << std::endl;
    }
    SocketSystem socketSystem;
    Socket listener(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener.get() == invalidSocket)
      throw ProtocolError("socket failed");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, bindHost.c_str(), &address.sin_addr) != 1)
      throw ProtocolError("invalid --bind IPv4 address: " + bindHost);
    if (bind(listener.get(), reinterpret_cast<sockaddr *>(&address),
             sizeof(address)))
      throw ProtocolError("bind failed (port in use?)");
    if (listen(listener.get(), 8))
      throw ProtocolError("listen failed");
    nonblocking(listener.get());
    int addressSize = sizeof(address);
#ifdef _WIN32
    getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address),
                &addressSize);
#else
    socklen_t addressLength = addressSize;
    getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address),
                &addressLength);
#endif
    std::cout << "LISTENING " << bindHost << ":" << ntohs(address.sin_port)
              << " protocol=775 allocator=" << TUFF_ALLOCATOR_NAME
              << " workers=1" << std::endl;
    const std::thread::id mainThreadId = std::this_thread::get_id();
    const auto assertMainThread = [&](const char *context) {
      if (std::this_thread::get_id() != mainThreadId) {
        std::fprintf(stderr, "FATAL: %s invoked off main/world thread\n", context);
        std::abort();
      }
    };
    std::vector<std::shared_ptr<Connection>> connections;
    TicketSourceManager ticketSources(
        std::clamp(options.ticketViewDistance,
                   TicketSourceManager::MinViewDistance,
                   TicketSourceManager::MaxViewDistance),
        simulationDistance);
    // Payloads/snapshots are collected on the main thread; framing, chunk
    // encoding and socket writes happen on the writer thread.
    NetworkWriter writer(options.unlimitedNetwork);
    writer.start();
    const auto isConnectionActive = [](const Connection &c) noexcept {
      return !c.detached && c.session &&
             !c.transport->dead.load(std::memory_order_acquire);
    };
    const auto detachConnection = [&](Connection &c) {
      assertMainThread("detachConnection");
      if (c.detached)
        return;
      c.detached = true;
      if (c.session) {
        if (c.session->closedByBackpressure() && c.transport)
          writer.recordBackpressureDisconnect(*c.transport);
        const auto pid = static_cast<std::uint64_t>(c.session->playerId());
        if (worldSet) {
          for (const auto &level : worldSet->levels())
            if (level->chunkManager)
              (void)level->chunkManager->removePlayer(pid);
        } else {
          (void)ticketSources.removePlayer(pid);
        }
        c.session->detachFromWorld();
        c.session.reset();
      }
    };
    struct ConnectionsDetachGuard {
      std::vector<std::shared_ptr<Connection>> &list;
      decltype(detachConnection) &detach;
      ~ConnectionsDetachGuard() {
        for (auto &c : list)
          if (c)
            detach(*c);
        list.clear();
      }
    } connectionsGuard{connections, detachConnection};
    const auto flushConnection = [&](const std::shared_ptr<Connection> &c) {
      if (!c->session)
        return;
      if (c->session->closedByBackpressure()) {
        writer.recordBackpressureDisconnect(*c->transport);
        return;
      }
      if (c->session->hasPendingOutput())
        writer.submit(c->transport, c->session->takeOutputItems());
      if (c->session->closed())
        c->transport->closing.store(true, std::memory_order_release);
    };
    const auto flushIfBurst = [&](const std::shared_ptr<Connection> &c) {
      if (!c->session)
        return;
      if (c->session->closedByBackpressure()) {
        writer.recordBackpressureDisconnect(*c->transport);
        return;
      }
      if (c->session->pendingOutputCount() >= 64 || c->session->closed()) {
        if (c->session->hasPendingOutput())
          writer.submit(c->transport, c->session->takeOutputItems());
        if (c->session->closed())
          c->transport->closing.store(true, std::memory_order_release);
      }
    };
    NetworkTeardownGuard teardown;
    std::size_t ticketedInstalls = 0;
    const auto bindDimensionObservers = [&](World &targetWorld,
                                            WorldChunkManager *manager) {
      teardown.track(&targetWorld, manager);
      World *wp = &targetWorld;
      if (manager) {
        manager->managedChunkInstalled = [&, wp](const ChunkTicketPos &p) {
          assertMainThread("managedChunkInstalled");
          ++ticketedInstalls;
          for (auto &c : connections)
            if (isConnectionActive(*c) && &c->session->world() == wp) {
              c->session->managedChunkResidency(p.x, p.z, true);
              flushIfBurst(c);
            }
        };
        manager->managedChunkRemoved = [&, wp](const ChunkTicketPos &p) {
          assertMainThread("managedChunkRemoved");
          for (auto &c : connections)
            if (isConnectionActive(*c) && &c->session->world() == wp)
              c->session->managedChunkResidency(p.x, p.z, false);
        };
      }
      targetWorld.observers().lightPublicationObserver =
          [&, wp](std::shared_ptr<const LightChunkSnapshot> snapshot) {
            assertMainThread("lightPublicationObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->lightPublished(snapshot);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().lightChunkLifecycleObserver = [&, wp](int x, int z,
                                                        bool loaded) {
        assertMainThread("lightChunkLifecycleObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->lightChunkLifecycle(x, z, loaded);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockUpdateObserver = [&, wp](Pos p, const BlockState &s,
                                                int) {
        assertMainThread("blockUpdateObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp)
            c->session->blockUpdate(p, s);
      };
      targetWorld.observers().blockEventObserver = [&, wp](const BlockEvent &e) {
        assertMainThread("blockEventObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->blockEvent(e);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockEntitySyncObserver = [&, wp](const BlockEntity &be) {
        assertMainThread("blockEntitySyncObserver");
        if (be.removed)
          return;
        const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
        if (!desc.buildUpdateTag || desc.id.empty())
          return;
        const int typeId = data.registry.blockEntityTypeId(desc.id);
        if (typeId < 0)
          return;
        nbt::Tag tag = nbt::Tag::makeCompound();
        if (!desc.buildUpdateTag(be, tag))
          return;
        const Bytes networkNbt = encodeNetworkNbt(tag);
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->sendBlockEntityData(be.pos, typeId, networkNbt);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockUpdatesBroadcastObserver = [&, wp] {
        assertMainThread("blockUpdatesBroadcastObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->flushBlockUpdates();
            flushConnection(c);
          }
      };
      targetWorld.observers().entityTrackingBroadcastObserver = [&, wp] {
        assertMainThread("entityTrackingBroadcastObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->broadcastEntities();
            flushConnection(c);
          }
      };
      targetWorld.observers().entityAddedObserver = [&, wp](const Entity &entity) {
        assertMainThread("entityAddedObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->entityAdded(entity);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().entityRemovedObserver = [&, wp](int id) {
        assertMainThread("entityRemovedObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->entityRemoved(id);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().weatherEventObserver =
          [&, wp](std::uint8_t event, float param, bool dimensionOnly) {
            assertMainThread("weatherEventObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && (!dimensionOnly || &c->session->world() == wp)) {
                c->session->sendGameEvent(event, param);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().explosionObserver = [&, wp](Vec3 center, float radius,
                                              int blockCount) {
        assertMainThread("explosionObserver");
        const auto &hitPlayers = wp->lastExplosionResult().hitPlayers;
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            std::optional<Vec3> kb;
            if (auto sp = c->session->playerEntity()) {
              for (const auto &hp : hitPlayers) {
                if (hp.entityId == sp->id) {
                  kb = hp.knockback;
                  break;
                }
              }
            }
            c->session->explosion(center, radius, blockCount, kb);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockDestructionObserver =
          [&, wp](int breakerEntityId, Pos pos, int progress) {
            assertMainThread("blockDestructionObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendBlockDestruction(breakerEntityId, pos,
                                                 progress);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().levelEventObserver =
          [&, wp](const LevelEventBroadcast &event) {
            assertMainThread("levelEventObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              const bool sameDimension = (&c->session->world() == wp);
              if (!event.globalEvent && !sameDimension)
                continue;
              c->session->levelEvent(event, sameDimension);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().soundObserver =
          [&, wp](const SoundBroadcast &event) {
            assertMainThread("soundObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->playSound(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().soundEntityObserver =
          [&, wp](const EntitySoundBroadcast &event) {
            assertMainThread("soundEntityObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->playEntitySound(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().particleObserver =
          [&, wp](const ParticleBroadcast &event) {
            assertMainThread("particleObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendParticles(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().titleObserver =
          [&, wp](const TitleBroadcast &event) {
            assertMainThread("titleObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              if (event.targetEntityId >= 0 &&
                  c->session->playerId() != event.targetEntityId)
                continue;
              if (event.targetEntityId < 0 && &c->session->world() != wp)
                continue;
              c->session->sendTitle(event);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().systemChatObserver =
          [&, wp](const SystemChatBroadcast &event) {
            assertMainThread("systemChatObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              if (event.targetEntityId >= 0 &&
                  c->session->playerId() != event.targetEntityId)
                continue;
              if (event.targetEntityId < 0 && &c->session->world() != wp)
                continue;
              c->session->sendSystemComponent(event.component, event.overlay);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().fallingBlockLandObserver =
          [&, wp](int entityId, Pos pos, const BlockState &state) {
            assertMainThread("fallingBlockLandObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->fallingBlockLanded(entityId, pos, state);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityTakenObserver =
          [&, wp](int collectorId, int targetId, int amount) {
            assertMainThread("entityTakenObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendTakeItemEntity(collectorId, targetId, amount);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::TrackingAndSelf);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventTrackingOnlyObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventTrackingOnlyObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::TrackingOnly);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventSelfOnlyObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventSelfOnlyObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::SelfOnly);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().hurtAnimationObserver =
          [&, wp](int entityId, float hurtDir) {
            assertMainThread("hurtAnimationObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendHurtAnimation(entityId, hurtDir);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityAnimateObserver =
          [&, wp](int entityId, std::uint8_t action) {
            assertMainThread("entityAnimateObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendAnimate(entityId, action);
                flushIfBurst(c);
              }
          };
      if (!worldSet) {
        targetWorld.observers().nightSkippedObserver = [&, wp]() {
          assertMainThread("nightSkippedObserver");
          const DimensionTypeSpec &dim = wp->dimension();
          if (!dim.hasSkyLight || dim.hasFixedTime)
            return;
          if (wp->rules.advanceTime) {
            const std::int64_t current = wp->dayTime();
            const std::int64_t from = ((current % 24000) + 24000) % 24000;
            const std::int64_t nextMorning = static_cast<std::int64_t>(
                static_cast<std::uint64_t>(current) +
                static_cast<std::uint64_t>(24000 - from));
            wp->setDayTime(nextMorning);
            wp->updateSkyBrightness();
            for (auto &c : connections) {
              if (isConnectionActive(*c) && !c->session->closed()) {
                c->session->sendSetTime();
                flushConnection(c);
              }
            }
          }
          if (wp->rules.advanceWeather &&
              (wp->isRaining() || wp->weather().raining ||
               wp->weather().thundering)) {
            wp->resetWeatherCycle();
          }
        };
      }
    };
    if (worldSet) {
      teardown.trackWorldSet(&*worldSet);
      for (const auto &level : worldSet->levels())
        bindDimensionObservers(*level->world, level->chunkManager.get());
      worldSet->setWorldClockChangedHandler([&](BuiltinWorldClock clock) {
        assertMainThread("worldClockChangedHandler");
        for (auto &c : connections) {
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->sendWorldClockUpdate(clock);
            flushConnection(c);
          }
        }
      });
      worldSet->setPlayerPortalTransferHandler(
          [&](const PlayerPortalTransferRequest &req) -> bool {
            if (!req.playerEntity)
              return false;
            std::shared_ptr<Connection> owner;
            for (auto &c : connections) {
              if (isConnectionActive(*c) && !c->session->closed() &&
                  c->session->playerEntity().get() == req.playerEntity.get()) {
                owner = c;
                break;
              }
            }
            if (!owner)
              return false;
            DimensionLevel *targetLevel =
                worldSet->find(req.transition.targetDimensionId);
            if (!targetLevel || !targetLevel->world)
              return false;

            const float rawYaw = req.transition.absoluteYaw.value_or(
                req.playerEntity->yaw + req.transition.yawDelta);
            const float newYaw = std::fmod(rawYaw, 360.0f);
            const float clampedPitch = std::clamp(
                req.transition.absolutePitch.value_or(req.playerEntity->pitch),
                -90.0f, 90.0f);

            const auto pid =
                static_cast<std::uint64_t>(owner->session->playerId());
            if (&req.sourceWorld == &req.targetWorld) {
              if (req.targetChunkManager) {
                const Pos ticketBlockPos = req.transition.exitPortalPos;
                req.targetChunkManager->addPortalTicket(
                    ChunkTicketPos{ticketBlockPos.x >> 4, ticketBlockPos.z >> 4},
                    PortalForcer::kTicketRadius);
                const ChunkTicketPos targetCenter{
                    static_cast<int>(std::floor(req.transition.position.x)) >> 4,
                    static_cast<int>(std::floor(req.transition.position.z)) >> 4};
                (void)req.targetChunkManager->setPlayer(pid, true, targetCenter);
                (void)req.targetChunkManager->pump();
              }
              owner->session->teleportPlayer(req.transition.position, newYaw,
                                             clampedPitch);
              if (auto pe = owner->session->playerEntity()) {
                pe->setDeltaMovement(req.transition.deltaMovement);
                ++pe->motionRevision;
              }
              flushConnection(owner);
              return true;
            }

            if (req.sourceChunkManager)
              (void)req.sourceChunkManager->removePlayer(pid);
            if (req.targetChunkManager) {
              const Pos ticketBlockPos =
                  req.transition.createdPortal
                      ? Pos{static_cast<int>(
                                std::floor(req.transition.position.x)),
                            static_cast<int>(
                                std::floor(req.transition.position.y)),
                            static_cast<int>(
                                std::floor(req.transition.position.z))}
                      : req.transition.exitPortalPos;
              req.targetChunkManager->addPortalTicket(
                  ChunkTicketPos{ticketBlockPos.x >> 4, ticketBlockPos.z >> 4},
                  PortalForcer::kTicketRadius);
              const ChunkTicketPos targetCenter{
                  static_cast<int>(std::floor(req.transition.position.x)) >> 4,
                  static_cast<int>(std::floor(req.transition.position.z)) >> 4};
              (void)req.targetChunkManager->setPlayer(pid, true, targetCenter);
              (void)req.targetChunkManager->pump();
              auto *targetMgr = req.targetChunkManager;
              owner->session->setManagedResidencyProvider(
                  [targetMgr](int x, int z) {
                    return targetMgr->isManaged({x, z});
                  },
                  [targetMgr]() { return targetMgr->managedChunks(); },
                  /*syncImmediately=*/false);
            } else {
              owner->session->setManagedResidencyProvider(
                  {}, {}, /*syncImmediately=*/false);
            }

            owner->session->switchDimension(
                *targetLevel->world, targetLevel->stem, req.transition.position,
                newYaw, clampedPitch, req.transition.deltaMovement);
            if (req.transition.showEndCredits)
              owner->session->sendGameEvent(4, 0.0f); // WIN_GAME
            flushConnection(owner);
            return true;
          });
    } else {
      bindDimensionObservers(world, nullptr);
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // MinecraftServer's Brigadier-style command dispatcher and tick rate manager.
    command::Dispatcher commands;
    command::registerVanillaCommands(commands);
    TickRateManager tickRate;
    int defaultGameMode = 1;
    command::Context commandContext;
    commandContext.ticks = &tickRate;
    commandContext.world = &world;
    commandContext.worlds = worldSet ? &*worldSet : nullptr;
    commandContext.worldSeed = worldSet ? worldSet->metadata().seed : 0;
    commandContext.chunkManagerForWorld = [&](World *w) -> WorldChunkManager * {
      if (!worldSet || !w)
        return nullptr;
      for (const auto &level : worldSet->levels()) {
        if (level && level->world.get() == w)
          return level->chunkManager.get();
      }
      return nullptr;
    };
    ScopedCommandBlockBinding commandBlockBinding(commands, commandContext);
    bool metadataDirty = false;
    bool gameRulesDirty = false;
    bool initialRain = false;
    bool initialThunder = false;
    int initialClearWeatherTime = 0;
    int initialRainTime = 0;
    int initialThunderTime = 0;
    Difficulty initialDifficulty = Difficulty::Normal;
    if (worldSet) {
      initialDifficulty = worldSet->metadata().difficulty;
      if (const auto *ow = worldSet->overworld(); ow && ow->world) {
        const auto &w = ow->world->weather();
        initialClearWeatherTime = w.clearWeatherTime;
        initialRainTime = w.rainTime;
        initialThunderTime = w.thunderTime;
        initialRain = w.raining;
        initialThunder = w.thundering;
      }
    }
    world.commandBlockExecutor = &executeCommandBlockCommand;
    if (worldSet) {
      for (const auto &level : worldSet->levels()) {
        if (level && level->world)
          level->world->commandBlockExecutor = &executeCommandBlockCommand;
      }
    }
    commandContext.teleportEntity = [&](Entity &entity, World &targetWorld,
                                        Vec3 pos, float yaw, float pitch) {
      std::shared_ptr<Connection> owner;
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->playerEntity().get() == &entity) {
          owner = c;
          break;
        }
      }
      if (owner) {
        if (&owner->session->world() != &targetWorld && worldSet) {
          DimensionLevel *targetLevel = nullptr;
          DimensionLevel *sourceLevel = nullptr;
          for (const auto &level : worldSet->levels()) {
            if (!level || !level->world)
              continue;
            if (level->world.get() == &targetWorld)
              targetLevel = level.get();
            if (level->world.get() == &owner->session->world())
              sourceLevel = level.get();
          }
          if (targetLevel) {
            const auto pid =
                static_cast<std::uint64_t>(owner->session->playerId());
            if (sourceLevel && sourceLevel->chunkManager)
              (void)sourceLevel->chunkManager->removePlayer(pid);
            if (targetLevel->chunkManager) {
              const ChunkTicketPos targetCenter{
                  static_cast<int>(std::floor(pos.x)) >> 4,
                  static_cast<int>(std::floor(pos.z)) >> 4};
              (void)targetLevel->chunkManager->setPlayer(pid, true,
                                                         targetCenter);
              (void)targetLevel->chunkManager->pump();
              auto *targetMgr = targetLevel->chunkManager.get();
              owner->session->setManagedResidencyProvider(
                  [targetMgr](int x, int z) {
                    return targetMgr->isManaged({x, z});
                  },
                  [targetMgr]() { return targetMgr->managedChunks(); },
                  /*syncImmediately=*/false);
            } else {
              owner->session->setManagedResidencyProvider(
                  {}, {}, /*syncImmediately=*/false);
            }
            owner->session->switchDimension(*targetLevel->world,
                                            targetLevel->stem, pos, yaw, pitch,
                                            {});
            flushConnection(owner);
            return;
          }
        }
        owner->session->teleportPlayer(pos, yaw, pitch);
        flushConnection(owner);
        return;
      }
      World *sourceWorld = nullptr;
      std::shared_ptr<Entity> owned;
      auto findOwnedIn = [&](World &candidate) -> bool {
        for (const auto &ent : candidate.entities) {
          if (ent && ent.get() == &entity) {
            sourceWorld = &candidate;
            owned = ent;
            return true;
          }
        }
        return false;
      };
      if (worldSet) {
        for (const auto &level : worldSet->levels()) {
          if (level && level->world && findOwnedIn(*level->world))
            break;
        }
      } else {
        (void)findOwnedIn(world);
      }
      if (sourceWorld && sourceWorld != &targetWorld && owned) {
        if (sourceWorld->detachEntityForDimensionTransfer(owned))
          targetWorld.addEntity(std::move(owned));
      }
      const Vec3 previousPosition = entity.position;
      entity.setPos(pos);
      entity.yaw = yaw;
      entity.pitch = pitch;
      entity.setYHeadRot(yaw);
      entity.setOldPosAndRot();
      targetWorld.synchronizeEntityAfterMove(entity, previousPosition);
    };
    commandContext.broadcastChat = [&](std::string_view message) {
      if (consoleEnabled)
        std::cout << message << std::endl;
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->phase() == Phase::Play) {
          c->session->sendSystemChat(message);
          flushConnection(c);
        }
      }
    };
    commandContext.setDefaultGameMode = [&](int mode) {
      if (mode >= 0 && mode <= 3)
        defaultGameMode = mode;
    };
    commandContext.getDefaultGameMode = [&]() { return defaultGameMode; };
    commandContext.setWorldSpawn = [&](Pos pos, float /*angle*/) {
      options.spawn = {static_cast<double>(pos.x) + 0.5,
                       static_cast<double>(pos.y),
                       static_cast<double>(pos.z) + 0.5};
      if (worldSet) {
        worldSet->setWorldSpawn(pos, "minecraft:overworld");
        metadataDirty = true;
      } else {
        world.setWorldSpawn(pos);
      }
    };
    commandContext.weatherChanged = [&](int clearTime, int rainTime,
                                        bool isRaining, bool isThundering) {
      if (worldSet) {
        if (auto *ow = worldSet->overworld(); ow && ow->world) {
          ow->world->setWeatherParameters(clearTime, rainTime, isRaining,
                                          isThundering);
          setWorldMetadataWeather(worldSet->metadata(),
                                  ow->world->weather().clearWeatherTime,
                                  ow->world->weather().rainTime, ow->world->weather().thunderTime,
                                  ow->world->weather().raining, ow->world->weather().thundering);
          metadataDirty = true;
        }
      } else {
        world.setWeatherParameters(clearTime, rainTime, isRaining,
                                   isThundering);
      }
    };
    commandContext.difficultyChanged = [&](Difficulty d) {
      if (worldSet) {
        worldSet->setDifficulty(d);
        metadataDirty = true;
      } else {
        world.setDifficulty(d);
      }
      const bool locked = worldSet ? worldSet->metadata().difficultyLocked : false;
      for (auto &c : connections)
        if (isConnectionActive(*c) && !c->session->closed()) {
          c->session->sendDifficulty(d, locked);
          flushConnection(c);
        }
    };
    commandContext.setPlayerGameMode = [&](std::string_view target,
                                           int mode) -> int {
      int updated = 0;
      for (auto &c : connections) {
        if (!isConnectionActive(*c) || c->session->closed() ||
            c->session->phase() != Phase::Play)
          continue;
        if (c->session->username() == target) {
          c->session->setGameMode(mode);
          flushConnection(c);
          ++updated;
        }
      }
      return updated;
    };
    bool lastReducedDebugInfo =
        worldSet ? worldSet->metadata().gameRules.reducedDebugInfo
                 : world.rules.reducedDebugInfo;
    const auto broadcastReducedDebugInfoIfChanged = [&](bool current) {
      if (current == lastReducedDebugInfo)
        return;
      lastReducedDebugInfo = current;
      for (auto &c : connections)
        if (isConnectionActive(*c) && !c->session->closed()) {
          c->session->sendReducedDebugInfo(current);
          flushConnection(c);
        }
    };
    if (worldSet) {
      commandContext.worldClocks = &worldSet->metadata().worldClocks;
      commandContext.gameRules = &worldSet->metadata().gameRules;
      commandContext.worldClockChanged = [&](BuiltinWorldClock clock) {
        worldSet->syncSkyDarken();
        for (auto &c : connections)
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->sendWorldClockUpdate(clock);
            flushConnection(c);
          }
      };
      commandContext.gameRulesChanged = [&]() {
        gameRulesDirty = true;
        const auto &rules = worldSet->metadata().gameRules;
        for (const auto &level : worldSet->levels()) {
          if (!level || !level->world)
            continue;
          level->world->applyGameRules(rules);
          if (level->generator) {
            auto ctx = level->generator->spawnContext();
            ctx.spawnMobs = rules.spawnMobs;
            level->generator->setSpawnContext(ctx);
          }
        }
        for (auto &c : connections)
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->setWorldClockSource(worldSet->metadata().worldClocks,
                                            rules.advanceTime);
            flushConnection(c);
          }
        broadcastReducedDebugInfoIfChanged(rules.reducedDebugInfo);
      };
    } else {
      commandContext.gameRules = &world.rules;
      commandContext.gameRulesChanged = [&]() {
        broadcastReducedDebugInfoIfChanged(world.rules.reducedDebugInfo);
      };
    }
    DataPackState serverDataPacks;
    std::map<std::string, std::filesystem::path> packPathsById;
    const std::filesystem::path datapacksDir =
        !ticketedWorldPath.empty()
            ? (ticketedWorldPath / "datapacks")
            : (!worldPath.empty() ? (worldPath / "datapacks")
                                  : std::filesystem::path{});
    {
      for (const auto &p : blockTagPacks) {
        const std::string packId = "file/" + p.filename().string();
        packPathsById[packId] = p;
        if (!serverDataPacks.isEnabled(packId))
          serverDataPacks.enabledPacks.push_back(packId);
      }
      if (worldSet) {
        const nbt::Tag *dataTag = worldSet->metadata().levelRoot.value.get("Data");
        const nbt::Tag *dpTag =
            (dataTag && dataTag->isCompound()) ? dataTag->get("DataPacks") : nullptr;
        const nbt::Tag *disTag =
            (dpTag && dpTag->isCompound()) ? dpTag->get("Disabled") : nullptr;
        if (disTag && disTag->isList()) {
          for (const nbt::Tag &entry : disTag->asList()) {
            if (!entry.isString())
              continue;
            const std::string id(entry.asStringView());
            if (!serverDataPacks.isEnabled(id) &&
                !serverDataPacks.isDisabled(id)) {
              serverDataPacks.disabledPacks.push_back(id);
            }
          }
        }
      }
      if (!datapacksDir.empty() && std::filesystem::is_directory(datapacksDir)) {
        std::error_code ec;
        for (const auto &entry :
             std::filesystem::directory_iterator(datapacksDir, ec)) {
          if (ec)
            break;
          const std::string id =
              "file/" + entry.path().filename().string();
          packPathsById[id] = entry.path();
          if (!serverDataPacks.isEnabled(id) &&
              !serverDataPacks.isDisabled(id)) {
            serverDataPacks.disabledPacks.push_back(id);
          }
        }
      }
      serverDataPacks.discoverPacks = [&, datapacksDir]() {
        std::vector<std::string> found;
        if (datapacksDir.empty() ||
            !std::filesystem::is_directory(datapacksDir)) {
          return found;
        }
        std::error_code ec;
        for (const auto &entry :
             std::filesystem::directory_iterator(datapacksDir, ec)) {
          if (ec)
            break;
          const std::string id =
              "file/" + entry.path().filename().string();
          packPathsById[id] = entry.path();
          found.push_back(id);
        }
        std::sort(found.begin(), found.end());
        return found;
      };
    }
    auto reloadDataPacksFn = [&](const std::vector<std::string> &enabledIds,
                                 std::string *outError) -> bool {
      std::vector<std::filesystem::path> activePaths;
      for (const std::string &id : enabledIds) {
        if (id == "vanilla")
          continue;
        if (const auto it = packPathsById.find(id); it != packPathsById.end()) {
          activePaths.push_back(it->second);
        } else if (id.starts_with("file/") && !datapacksDir.empty()) {
          const std::string suffix = id.substr(5);
          const auto candidate =
              datapacksDir /
              std::filesystem::path(std::u8string_view(
                  reinterpret_cast<const char8_t *>(suffix.data()),
                  suffix.size()));
          if (std::filesystem::exists(candidate))
            activePaths.push_back(candidate);
        }
      }
      bool allApplied = true;
      if (worldSet) {
        for (const auto &level : worldSet->levels()) {
          const auto reload = level->world->reloadBlockTags(activePaths);
          for (const auto &message : reload.diagnostics)
            std::cerr << "BLOCK_TAGS: " << message << std::endl;
          if (!reload.applied) {
            if (outError && !reload.diagnostics.empty())
              *outError = reload.diagnostics.front();
            allApplied = false;
            break;
          }
        }
      } else {
        const auto reload = world.reloadBlockTags(activePaths);
        for (const auto &message : reload.diagnostics)
          std::cerr << "BLOCK_TAGS: " << message << std::endl;
        if (!reload.applied && outError && !reload.diagnostics.empty())
          *outError = reload.diagnostics.front();
        allApplied = reload.applied;
      }
      if (!allApplied)
        return false;
      blockTagPacks = std::move(activePaths);
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed()) {
          c->session->sendBlockTagUpdate();
          flushConnection(c);
        }
      }
      return true;
    };
    serverDataPacks.reloadCallback = reloadDataPacksFn;
    commandContext.dataPacks = &serverDataPacks;
    commandContext.reloadCallback = reloadDataPacksFn;
    world.dataPacks() = serverDataPacks;
    if (worldSet) {
      for (const auto &level : worldSet->levels()) {
        if (level && level->world)
          level->world->dataPacks() = serverDataPacks;
      }
    }
    commandContext.scoreboard = &world.scoreboard();
    const auto installFunctionExecutor = [&](World &targetWorld) {
      targetWorld.observers().functionExecutor =
          [&](World &execWorld, std::string_view id, bool isTag) -> int {
        command::Source src;
        src.permissionLevel = 2;
        src.silent = true;
        src.world = &execWorld;
        src.name = "Server";
        if (isTag) {
          std::string_view tagId = id.starts_with('#') ? id.substr(1) : id;
          const auto *entries = execWorld.findFunctionTag(tagId);
          if (!entries)
            return 0;
          int ran = 0;
          for (const std::string &fnId : *entries) {
            if (fnId.starts_with('#')) {
              ran += execWorld.observers().functionExecutor(
                  execWorld, fnId.substr(1), true);
            } else if (const auto *cmds = execWorld.findFunction(fnId)) {
              for (const std::string &cmd : *cmds)
                ran += std::max(0, commands.run(cmd, src, commandContext));
            }
          }
          return ran;
        }
        const auto *cmds = execWorld.findFunction(id);
        if (!cmds)
          return 0;
        int ran = 0;
        for (const std::string &cmd : *cmds)
          ran += std::max(0, commands.run(cmd, src, commandContext));
        return ran;
      };
    };
    if (worldSet) {
      for (const auto &level : worldSet->levels())
        if (level && level->world)
          installFunctionExecutor(*level->world);
    } else {
      installFunctionExecutor(world);
    }
    std::array<std::int64_t, 100> tickTimes{};
    std::int64_t aggregatedTickNanos = 0;
    std::int64_t tickCount = 0;
    std::uint64_t tickStateRevision = tickRate.stateRevision();
    std::uint64_t tickStepRevision = tickRate.stepRevision();
    auto nextTick =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    int ticks = 0;
    TickTimingWindow timingWindow;
    double totalTickMilliseconds = 0, maxTickMilliseconds = 0;
    // Console front end: the same dispatcher the client uses, with a source at
    // owner level so the local operator can drive /tick without an op list.
    ConsoleInput console(consoleEnabled);
    if (consoleEnabled)
      std::cout << "CONSOLE ready: type /tick ... (stop to shut down)"
                << std::endl;
    while (!stopRequested && (!maxTicks || ticks < maxTicks)) {
      if (worldSet) {
        worldSet->pumpAll();
        for (auto &c : connections)
          if (isConnectionActive(*c))
            flushConnection(c);
      }
      // Console commands run on the server thread between ticks, so they can
      // never interleave with a running simulation.
      if (consoleEnabled)
        for (std::string line; console.next(line);) {
          while (!line.empty() && line.front() == '/')
            line.erase(line.begin());
          if (line == "stop" || line == "quit" || line == "exit") {
            stopRequested = 1;
            break;
          }
          if (line == "reload") {
            serverDataPacks.discoverNewPacks();
            if (!reloadDataPacksFn(serverDataPacks.enabledPacks, nullptr)) {
              std::cout << "BLOCK_TAGS reload failed; previous snapshot retained" << std::endl;
            } else {
              std::cout << "BLOCK_TAGS reload complete" << std::endl;
            }
            continue;
          }
          if (line.empty())
            continue;
          if (line == "?")
            line = "help";
          command::Source source;
          source.permissionLevel = 4;
          source.name = "Server";
          source.world = &world;
          source.position = options.spawn;
          if (commands.run(line, source, commandContext) < 0) {
            std::cout << "Unknown or incomplete command: " << line << std::endl;
            continue;
          }
          for (const auto &message : source.messages) {
            std::cout << (message.failure ? "[FAIL] " : "")
                      << formatConsole(message) << std::endl;
            // A broadcast line reaches connected players, like a vanilla server.
            if (message.broadcast)
              for (auto &c : connections)
                if (isConnectionActive(*c)) {
                  c->session->sendCommandMessage(message);
                  flushConnection(c);
                }
          }
        }
      if (stopRequested)
        break;
      // The main thread only waits for readable sockets; the write side lives
      // on NetworkWriter.
      std::vector<pollfd> pollFds;
      std::vector<std::shared_ptr<Connection>> pollConns;
      pollFds.reserve(1 + connections.size());
      pollConns.reserve(connections.size());
      pollFds.push_back(pollfd{listener.get(), POLLIN, 0});
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed()) {
          pollFds.push_back(pollfd{c->transport->socket.get(), POLLIN, 0});
          pollConns.push_back(c);
        }
      }
      int timeoutMs = 0;
      // A sprinting server polls without waiting, like MinecraftServer.run:
      // the loop must spin as fast as it can instead of pacing to the tick rate.
      // When not sprinting, sleep at most until nextTick (capped at 5 ms for
      // console/accept responsiveness) so /tick rate > 200 TPS is not throttled.
      if (!tickRate.isSprinting()) {
        const auto remainingMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                nextTick - std::chrono::steady_clock::now())
                .count();
        timeoutMs =
            static_cast<int>(std::clamp<std::int64_t>(remainingMs, 0, 5));
      }
#ifdef _WIN32
      int pollResult = WSAPoll(pollFds.data(),
                               static_cast<ULONG>(pollFds.size()), timeoutMs);
#else
      int pollResult = ::poll(pollFds.data(),
                              static_cast<nfds_t>(pollFds.size()), timeoutMs);
#endif
      if (pollResult < 0) {
        if (stopRequested)
          break;
#ifndef _WIN32
        if (errno == EINTR)
          pollResult = 0;
        else
          throw ProtocolError("poll failed");
#else
        throw ProtocolError("WSAPoll failed");
#endif
      }
      if (pollResult > 0 && (pollFds[0].revents & POLLIN) != 0) {
        Socket socket(accept(listener.get(), nullptr, nullptr));
        if (socket.get() != invalidSocket && connections.size() < 8) {
          nonblocking(socket.get());
          setTcpNoDelay(socket.get());
          auto sessionOptions = options;
          if (worldSet) {
            int allocId = 1;
            for (const auto &level : worldSet->levels())
              if (level && level->world)
                allocId = std::max(allocId, level->world->nextEntityId);
            for (const auto &level : worldSet->levels())
              if (level && level->world)
                level->world->nextEntityId = allocId + 1;
            sessionOptions.playerId = allocId;
          } else {
            sessionOptions.playerId = world.allocateEntityId();
          }
          connections.push_back(std::make_shared<Connection>(
              std::move(socket), world, data, std::move(sessionOptions)));
          connections.back()->session->setGameMode(defaultGameMode);
          writer.add(connections.back()->transport);
          connections.back()->session->attachCommands(&commands, &commandContext);
          if (worldSet) {
            connections.back()->session->setWorldClockSource(
                worldSet->metadata().worldClocks,
                worldSet->metadata().gameRules.advanceTime);
            auto *session = connections.back()->session.get();
            session->setRespawnDimensionResolver(
                [&, session](std::string_view dimId)
                    -> std::optional<net::Session::RespawnDimensionTarget> {
                  DimensionLevel *targetLevel = worldSet->find(dimId);
                  if (!targetLevel || !targetLevel->world)
                    targetLevel = worldSet->overworld();
                  if (!targetLevel || !targetLevel->world)
                    return std::nullopt;
                  World *srcWorld = &session->world();
                  WorldChunkManager *srcMgr = nullptr;
                  for (const auto &lvl : worldSet->levels()) {
                    if (lvl && lvl->world.get() == srcWorld) {
                      srcMgr = lvl->chunkManager.get();
                      break;
                    }
                  }
                  WorldChunkManager *dstMgr = targetLevel->chunkManager.get();
                  return net::Session::RespawnDimensionTarget{
                      targetLevel->world.get(),
                      &targetLevel->stem,
                      [srcMgr, dstMgr, session](Vec3 targetPos) {
                        const auto pid =
                            static_cast<std::uint64_t>(session->playerId());
                        if (srcMgr)
                          (void)srcMgr->removePlayer(pid);
                        if (dstMgr) {
                          const ChunkTicketPos center{
                              static_cast<int>(std::floor(targetPos.x)) >> 4,
                              static_cast<int>(std::floor(targetPos.z)) >> 4};
                          (void)dstMgr->setPlayer(pid, true, center);
                          (void)dstMgr->pump();
                          session->setManagedResidencyProvider(
                              [dstMgr](int x, int z) {
                                return dstMgr->isManaged({x, z});
                              },
                              [dstMgr]() { return dstMgr->managedChunks(); },
                              /*syncImmediately=*/false);
                        } else {
                          session->setManagedResidencyProvider(
                              {}, {}, /*syncImmediately=*/false);
                        }
                      }};
                });
          }
          if (primaryTicketedLevel && primaryTicketedLevel->chunkManager) {
            auto *manager = primaryTicketedLevel->chunkManager.get();
            auto *session = connections.back()->session.get();
            session->setManagedResidencyProvider(
                [manager](int x, int z) {
                  return manager->isManaged({x, z});
                },
                [manager]() {
                  return manager->managedChunks();
                });
          }
        }
      }
      if (pollResult > 0) {
        for (std::size_t i = 0; i < pollConns.size(); ++i) {
          const short revents = pollFds[1 + i].revents;
          auto &c = pollConns[i];
          if ((revents & POLLNVAL) != 0) {
            c->transport->dead.store(true, std::memory_order_release);
          } else if ((revents & (POLLIN | POLLERR | POLLHUP)) != 0 &&
                     isConnectionActive(*c) && !c->session->closed()) {
            std::uint8_t buffer[65536];
            int count = recv(c->transport->socket.get(),
                             reinterpret_cast<char *>(buffer),
                             sizeof(buffer), 0);
            if (count > 0)
              c->session->receive({buffer, static_cast<std::size_t>(count)});
            else if (!count || !wouldBlock())
              c->transport->dead.store(true, std::memory_order_release);
          }
        }
      }
      for (auto &c : connections)
        flushConnection(c);
      for (const auto &connection : connections) {
        if (!connection->session)
          continue;
        const bool present = ticketPlayerDemandActive(
            connection->session->phase() == Phase::Play,
            connection->transport->dead.load(std::memory_order_acquire),
            connection->transport->closing.load(std::memory_order_acquire),
            connection->session->closed());
        const auto position = connection->session->playerPosition();
        const ChunkTicketPos center{
            static_cast<int>(std::floor(position.x)) >> 4,
            static_cast<int>(std::floor(position.z)) >> 4};
        const auto pid = static_cast<std::uint64_t>(connection->session->playerId());
        if (worldSet) {
          for (const auto &level : worldSet->levels()) {
            if (!level->chunkManager)
              continue;
            if (level->world.get() == &connection->session->world())
              (void)level->chunkManager->setPlayer(pid, present, center);
            else
              (void)level->chunkManager->removePlayer(pid);
          }
          if (present && !prewarmTickets.empty() && primaryTicketedLevel &&
              primaryTicketedLevel->chunkManager) {
            for (const ChunkTicketPos &cp : prewarmTickets)
              (void)primaryTicketedLevel->chunkManager->setForced(cp, false);
            prewarmTickets.clear();
          }
        } else {
          (void)ticketSources.setPlayer(pid, present, center);
        }
      }
      // One bounded pump per socket iteration keeps completed I/O and
      // a large frozen-world ticket-removal queue moving without doing work
      // once per connection. Held autosave remains server-tick-only.
      if (worldSet) {
        worldSet->pumpAll();
        for (auto &c : connections)
          if (isConnectionActive(*c))
            flushConnection(c);
      }
      std::erase_if(connections, [&](const auto &c) {
        const bool remove =
            c->transport->dead.load(std::memory_order_acquire) ||
            (c->transport->closing.load(std::memory_order_acquire) &&
             c->transport->flushed.load(std::memory_order_acquire));
        if (remove)
          detachConnection(*c);
        return remove;
      });
      auto now = std::chrono::steady_clock::now();
      const auto syncTickState = [&]() {
        const bool stateChanged = tickRate.stateRevision() != tickStateRevision;
        const bool stepChanged = tickRate.stepRevision() != tickStepRevision;
        if (!stateChanged && !stepChanged)
          return;
        tickStateRevision = tickRate.stateRevision();
        tickStepRevision = tickRate.stepRevision();
        const auto targetInterval =
            std::chrono::nanoseconds(tickRate.nanosecondsPerTick());
        if (stateChanged && !tickRate.isSprinting() &&
            nextTick - now > targetInterval)
          nextTick = now + targetInterval;
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            if (stateChanged)
              c->session->sendTickingState(tickRate);
            if (stepChanged)
              c->session->sendTickingStep(tickRate);
            flushConnection(c);
          }
      };
      // Sync command-driven /tick rate|freeze|step updates before tickRate.tick()
      // decrements the step budget, matching vanilla ServerTickRateManager.
      syncTickState();
      // MinecraftServer.run: a sprinting iteration ticks immediately and
      // restarts the scheduler clock; otherwise the loop waits for the current
      // tick rate.
      bool sprintingThisIteration = false;
      if (tickRate.isSprinting() && tickRate.checkShouldSprintThisTick(now)) {
        sprintingThisIteration = true;
        nextTick = now;
      }
      if (now >= nextTick) {
        const auto tickStart = now;
        tickRate.tick();
        if (worldSet) {
          worldSet->tick(tickRate.runsNormally(), true);
        } else {
          world.tick(tickRate.runsNormally());
        }
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            c->session->tick();
            flushIfBurst(c);
          }
        if (tickRate.runsNormally()) {
          if (worldSet) {
            for (const auto &level : worldSet->levels())
              level->world->log.clear();
          } else {
            world.log.clear();
          }
        }
        const auto tickEnd = std::chrono::steady_clock::now();
        if (sprintingThisIteration)
          tickRate.endTickWork(tickEnd);
        const auto tickNanos =
            std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd -
                                                                 tickStart)
                .count();
        const double milliseconds =
            std::chrono::duration<double, std::milli>(tickEnd - tickStart)
                .count();
        totalTickMilliseconds += milliseconds;
        maxTickMilliseconds = std::max(maxTickMilliseconds, milliseconds);
        const auto timingReport = timingWindow.record(tickEnd, milliseconds);
        // MinecraftServer.tickServer "tallying": 100-sample ring plus the average
        // over min(100, tickCount) samples used by /tick query.
        ++tickCount;
        const auto index = static_cast<std::size_t>(tickCount % 100);
        aggregatedTickNanos -= tickTimes[index];
        aggregatedTickNanos += tickNanos;
        tickTimes[index] = tickNanos;
        commandContext.averageTickTimeNanos =
            aggregatedTickNanos /
            std::min<std::int64_t>(100, std::max<std::int64_t>(tickCount, 1));
        commandContext.tickTimes = tickTimes;
        if (worldSet && worldSet->cleanupManager()) {
          worldSet->cleanupManager()->recordExternalTickTimeMs(milliseconds);
        } else if (world.cleanupManager()) {
          world.cleanupManager()->recordExternalTickTimeMs(milliseconds);
        }
        // Sent after this tick's simulation and connection synchronization.
        // Idle waiting, socket IO outside the tick and this display are
        // excluded.
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            if (timingReport && tickReportEnabled)
              c->session->sendTickTime(timingReport->milliseconds, world.gameTime(), timingReport->ticks);
            flushConnection(c);
          }
        ++ticks;
        if (ticks == 1 || ticks % 100 == 0)
          std::cout << "TICK tick=" << world.gameTime() << " ms=" << std::fixed
                    << std::setprecision(3) << milliseconds
                    << " entities=" << world.entities.size()
                    << " scheduled=" << world.scheduledTickCount()
                    << " moving_pistons=" << world.pistonEntityCount()
                    << " tick_rate=" << std::setprecision(1)
                    << tickRate.tickrate()
                    << (tickRate.isFrozen() ? " frozen" : "")
                    << std::endl;
        nextTick += std::chrono::nanoseconds(tickRate.nanosecondsPerTick());
        if (tickEnd - nextTick > std::chrono::seconds(1))
          nextTick =
              tickEnd + std::chrono::nanoseconds(tickRate.nanosecondsPerTick());
      }
      // ServerTickRateManager.updateStateToClients / updateStepTicks: also flush
      // state changes triggered at sprint completion (e.g. restoring frozen).
      syncTickState();
      // ServerTickRateManager.finishTickSprint reporting.
      if (const auto report = tickRate.takeSprintReport()) {
        std::ostringstream text;
        text.imbue(std::locale::classic());
        text << std::fixed << std::setprecision(2)
             << report->millisecondsPerTick;
        std::cout << "SPRINT ticks_per_second=" << report->ticksPerSecond
                  << " ms_per_tick=" << text.str()
                  << std::endl;
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            c->session->sendCommandMessage(
                command::Message{"commands.tick.sprint.report",
                                 {std::to_string(report->ticksPerSecond),
                                  text.str()},
                                 false, true});
            flushConnection(c);
          }
      }
    }
    // Detach and destroy all Sessions on the main/world thread while World and
    // observers are still intact, before closing chunk managers or stopping
    // NetworkWriter (which holds only ConnectionTransport).
    for (auto &c : connections)
      if (c)
        detachConnection(*c);
    connections.clear();
    if (worldSet) {
      if (!prewarmTickets.empty() && primaryTicketedLevel &&
          primaryTicketedLevel->chunkManager) {
        for (const ChunkTicketPos &cp : prewarmTickets)
          (void)primaryTicketedLevel->chunkManager->setForced(cp, false);
        prewarmTickets.clear();
      }
      bool allComplete = true;
      bool allWorkersStopped = true;
      std::size_t totalSaved = 0;
      std::size_t totalUnsaved = 0;
      ChunkGenerationStats totalGeneration;
      for (const auto &level : worldSet->levels()) {
        if (!level->chunkManager)
          continue;
        ChunkShutdownResult shutdown = level->chunkManager->close();
        const ChunkGenerationStats generation =
            level->chunkManager->generationStats();
        totalGeneration.requested += generation.requested;
        totalGeneration.completed += generation.completed;
        totalGeneration.failed += generation.failed;
        totalGeneration.bufferRequests += generation.bufferRequests;
        totalGeneration.bufferCompleted += generation.bufferCompleted;
        totalGeneration.evicted += generation.evicted;
        allComplete = allComplete && shutdown.complete;
        allWorkersStopped = allWorkersStopped && shutdown.workerStopped;
        totalSaved += shutdown.savedChunks.size();
        totalUnsaved += shutdown.unsavedChunks.size();
        if (!shutdown.fatalError.empty())
          std::cerr << "TICKETED_WORLD_FATAL [" << level->stem.id << "] "
                    << shutdown.fatalError << std::endl;
        for (const ChunkShutdownIssue &issue : shutdown.unsavedChunks)
          std::cerr << "UNSAVED_CHUNK [" << level->stem.id << "] "
                    << issue.position.x << " " << issue.position.z
                    << " dirty=" << issue.dirtyVersion
                    << " saved=" << issue.savedDirtyVersion
                    << " error=" << issue.error << std::endl;
      }
      std::cout << "TICKETED_WORLD_CLOSED complete=" << (allComplete ? 1 : 0)
                << " saved=" << totalSaved << " unsaved=" << totalUnsaved
                << " worker_stopped=" << (allWorkersStopped ? 1 : 0)
                << " resident_installs=" << ticketedInstalls << std::endl;
      std::cout << "TICKETED_WORLDGEN_STATS requested="
                << totalGeneration.requested
                << " generated=" << totalGeneration.completed
                << " failed=" << totalGeneration.failed
                << " buffer_requests=" << totalGeneration.bufferRequests
                << " buffer_generated=" << totalGeneration.bufferCompleted
                << " evicted=" << totalGeneration.evicted << std::endl;
      if (!allComplete)
        return 1;
      // Terrain has settled under the same world lock. Metadata and tickets
      // follow as separate observable files; no cross-file crash transaction
      // is claimed.
      WorldMetadata &meta = worldSet->metadata();
      std::optional<std::int64_t> initialTime;
      if (const nbt::Tag *dataTag = meta.levelRoot.value.get("Data");
          dataTag && dataTag->isCompound()) {
        if (const nbt::Tag *timeTag = dataTag->get("Time");
            timeTag && timeTag->isInteger()) {
          initialTime = timeTag->asNumber();
        }
      }
      if (!initialTime.has_value() || meta.gameTime != *initialTime) {
        setWorldMetadataTime(meta, meta.gameTime);
        metadataDirty = true;
      }
      if (const auto *ow = worldSet->overworld(); ow && ow->world) {
        const auto &w = ow->world->weather();
        if (w.clearWeatherTime != initialClearWeatherTime ||
            w.rainTime != initialRainTime ||
            w.thunderTime != initialThunderTime ||
            w.raining != initialRain ||
            w.thundering != initialThunder) {
          setWorldMetadataWeather(meta, w.clearWeatherTime, w.rainTime,
                                  w.thunderTime, w.raining, w.thundering);
          metadataDirty = true;
        }
      }
      if (meta.difficulty != initialDifficulty) {
        setWorldMetadataDifficulty(meta, meta.difficulty);
        metadataDirty = true;
      }
      bool metadataSaved = false;
      if (metadataDirty) {
        saveWorldMetadata(ticketedWorldPath, meta);
        metadataSaved = true;
      }
      bool gameRulesSaved = false;
      if (gameRulesDirty) {
        saveWorldGameRules(ticketedWorldPath, meta.gameRules);
        gameRulesSaved = true;
      }
      const bool clocksSaved = meta.worldClocks.saveIfDirty(
          ticketedWorldPath / "data" / "minecraft" / "world_clocks.dat");
      const auto sameTickets = [](const auto &left, const auto &right) {
        if (left.size() != right.size())
          return false;
        for (std::size_t i = 0; i < left.size(); ++i) {
          const auto &a = left[i];
          const auto &b = right[i];
          if (a.x != b.x || a.z != b.z || a.type != b.type ||
              a.level != b.level || a.ticksLeft != b.ticksLeft)
            return false;
        }
        return true;
      };
      bool ticketsChanged = false;
      for (const auto &level : worldSet->levels()) {
        if (!level->chunkManager)
          continue;
        const auto tickets = level->chunkManager->ticketSources()
                                 .tickets()
                                 .storage()
                                 .persistentTickets();
        std::vector<PersistentTicketRecord> ticketRecords;
        ticketRecords.reserve(tickets.size());
        for (const auto &[position, ticket] : tickets)
          if (ticket.type().persist())
            ticketRecords.push_back({position.x, position.z,
                                     std::string(ticket.type().name),
                                     ticket.level(), ticket.ticksLeft()});
        std::sort(ticketRecords.begin(), ticketRecords.end(), ticketRecordLess);
        const auto ticketPath = ticketDataPath(level->regionDirectory);
        const bool noTicketFile = !std::filesystem::exists(ticketPath);
        const bool levelChanged =
            !(noTicketFile && ticketRecords.empty()) &&
            !sameTickets(level->initialTickets, ticketRecords);
        if (levelChanged &&
            (!ticketRecords.empty() || std::filesystem::exists(ticketPath))) {
          savePersistentTickets(ticketPath, ticketRecords);
        }
        ticketsChanged = ticketsChanged || levelChanged;
      }
      std::cout << "TICKETED_METADATA_SAVED metadata="
                << (metadataSaved ? 1 : 0)
                << " tickets=" << (ticketsChanged ? 1 : 0)
                << " clocks=" << (clocksSaved ? 1 : 0)
                << " gamerules=" << (gameRulesSaved ? 1 : 0) << std::endl;
    }
    commandBlockBinding.clear();
    teardown.detach();
    writer.stop();
    std::cout << "STOPPED ticks=" << ticks
              << " mean_ms=" << (ticks ? totalTickMilliseconds / ticks : 0)
              << " max_ms=" << maxTickMilliseconds
              << " backpressure_disconnects=" << writer.backpressureDisconnects() << '\n';
    // NetworkWriter holds only ConnectionTransport handles until its final join;
    // all Sessions were already detached and cleared on the main/world thread.
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

#ifdef _WIN32
// Preserve Chinese schematic paths regardless of the active ANSI code page.
int wmain(int argc, wchar_t **argv) {
  std::vector<std::string> utf8Args;
  utf8Args.reserve(argc);
  for (int i = 0; i < argc; ++i) {
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
                                   nullptr, 0, nullptr, nullptr);
    if (!size)
      return 1;
    std::string value(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
                        value.data(), size, nullptr, nullptr);
    value.pop_back();
    utf8Args.push_back(std::move(value));
  }
  std::vector<char *> pointers;
  for (auto &value : utf8Args)
    pointers.push_back(value.data());
  return runServer(argc, pointers.data());
}
#else
int main(int argc, char **argv) { return runServer(argc, argv); }
#endif
