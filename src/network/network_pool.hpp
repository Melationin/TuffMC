#pragma once

#include "inbound.hpp"
#include "tuff/network/outbox.hpp"
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>

namespace tuff::net {

struct NetworkPeer;

// The world thread owns the Session. Neither coroutine can access it.
struct ConnectionTransport {
  struct Batch {
    std::vector<InboundPacket> packets;
    std::size_t bytes = 0;
    enum End { Open, PeerClosed, Invalid } end = Open;
  };
  struct {
    std::mutex mutex;
    std::deque<Batch> queue;
    std::size_t bytes = 0;
    std::optional<Session::ReceiveSettings> reply;
    bool paused = false;
    bool replyPending = false; // World thread only.
  } inbox;
  std::size_t slot = 0; // Index into the world thread's ordered connection list.
  OutboundQueue<> outbox;
  std::string peerIp;
  std::weak_ptr<NetworkPeer> peer;
  std::atomic<bool> dead{false}, closing{false}, flushed{false};
  std::atomic<bool> backpressureCounted{false};
};

class NetworkPool {
public:
  using Transport = std::shared_ptr<ConnectionTransport>;
  NetworkPool(const ProtocolData &, bool unlimited, int threads,
              const std::string &bindHost, int port);
  ~NetworkPool();
  void stop();
  int port() const;
  std::size_t threadCount() const;
  void notifyMain();
  void waitUntil(std::chrono::steady_clock::time_point deadline);
  void flushWriters();
  Transport accept(bool allow);
  void takeReady(std::vector<Transport> &);
  void drain(const Transport &, Session &);
  void resumeAfterLogin(ConnectionTransport &, Session &);
  void submit(const Transport &, std::vector<OutPacket>);
  void finish(const Transport &);
  void recordBackpressureDisconnect(ConnectionTransport &);
  std::size_t backpressureDisconnects() const;
  static void diagnostic(ConnectionTransport &, std::string_view);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  friend struct NetworkPeer;
};

} // namespace tuff::net
