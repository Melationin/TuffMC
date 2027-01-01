#pragma once
#include <tuff_plugin/abi.h>
#include <array>
#include <functional>
#include <list>
#include <map>
#include <string>

namespace tuff::plugin {
// Engine thread only. The host authenticates generations and leases the
// provider through dispatch. lost queues notifications, never calls plugins.
class Services {
public:
  using Dispatch = std::function<TpStatus(uint64_t, TpServiceFn, void *, TpString,
                                          char *, uint32_t *)>;
  using Lost = std::function<void(uint64_t, uint64_t)>;
  Services(Dispatch dispatch, Lost lost);
  Services(const Services &) = delete;
  Services &operator=(const Services &) = delete;

  // One serial publication at a time. Without begin, add publishes directly.
  // During preparation add reserves keys; any failed add poisons the batch.
  // Commit last at the management boundary, or revoke(candidate) to abort.
  TpStatus begin(uint64_t candidate, uint64_t replacing = 0);
  TpStatus commit(uint64_t candidate);
  TpStatus add(uint64_t owner, TpString name, uint32_t version, TpServiceFn fn, void *user);
  TpStatus find(uint64_t consumer, TpString name, uint32_t version, uint64_t *proxy);
  TpStatus call(uint64_t consumer, uint64_t proxy, TpString in, char *out, uint32_t *size);
  void revoke(uint64_t owner);
  size_t count(uint64_t owner) const; // includes staged registrations

private:
  struct Service {
    uint64_t owner;
    std::string name;
    uint32_t version;
    TpServiceFn fn;
    void *user;
    std::map<uint64_t, uint64_t> consumers; // generation -> proxy
  };
  struct Proxy {
    uint64_t consumer;
    Service *service; // stable across list splices, removed before notification
  };
  Dispatch dispatch_;
  Lost lost_;
  std::list<Service> active_, staged_;
  std::map<uint64_t, Proxy> proxies_;
  uint64_t next_ = 0, candidate_ = 0, replacing_ = 0;
  TpStatus failure_ = TP_OK;
  std::array<uint64_t, 16> providers_{};
  size_t depth_ = 0;
  uint64_t root_ = 0;
};
} // namespace tuff::plugin
