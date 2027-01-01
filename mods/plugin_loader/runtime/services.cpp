#include "services.hpp"
#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace tuff::plugin {
namespace {
bool validName(TpString name) {
  if (!name.data || !name.size || name.size > 128)
    return false;
  for (unsigned char c : std::string_view(name.data, name.size))
    if (c <= ' ' || c >= 127)
      return false;
  return true;
}
} // namespace

Services::Services(Dispatch dispatch, Lost lost)
    : dispatch_(std::move(dispatch)), lost_(std::move(lost)) {}

TpStatus Services::begin(uint64_t candidate, uint64_t replacing) {
  if (!candidate || candidate == replacing)
    return TP_INVALID;
  if (candidate_ || depth_)
    return TP_BUSY;
  if (count(candidate))
    return TP_CONFLICT;
  candidate_ = candidate;
  replacing_ = replacing;
  failure_ = TP_OK;
  return TP_OK;
}

TpStatus Services::commit(uint64_t candidate) {
  if (!candidate || candidate != candidate_)
    return TP_WRONG_PHASE;
  if (depth_)
    return TP_BUSY;
  if (failure_ != TP_OK)
    return failure_;
  const auto old = std::exchange(replacing_, 0);
  candidate_ = 0;
  active_.splice(active_.end(), staged_);
  if (old)
    revoke(old);
  return TP_OK;
}

TpStatus Services::add(uint64_t owner, TpString name, uint32_t version,
                       TpServiceFn fn, void *user) {
  const bool staging = candidate_ && owner == candidate_;
  if (staging && failure_ != TP_OK)
    return failure_;
  // Fail closed even if copying the borrowed name throws.
  auto insert = [&]() -> TpStatus {
    if (!owner || !validName(name) || !version || !fn)
      return TP_INVALID;
    const std::string_view key(name.data, name.size);
    auto matches = [&](const Service &s) { return s.version == version && s.name == key; };
    if (std::any_of(staged_.begin(), staged_.end(), matches))
      return TP_CONFLICT;
    for (const auto &s : active_)
      if (matches(s) && !(staging && s.owner == replacing_))
        return TP_CONFLICT;
    (staging ? staged_ : active_).push_back({owner, std::string(key), version, fn, user, {}});
    return TP_OK;
  };
  if (!staging)
    return insert();
  failure_ = TP_FAULT;
  failure_ = insert();
  return failure_;
}

TpStatus Services::find(uint64_t consumer, TpString name, uint32_t version, uint64_t *proxy) {
  if (!proxy)
    return TP_INVALID;
  *proxy = 0;
  if (!consumer || !validName(name) || !version)
    return TP_INVALID;
  bool known = false;
  for (auto &s : active_) {
    if (s.name != std::string_view(name.data, name.size))
      continue;
    known = true;
    if (s.version != version)
      continue;
    if (const auto it = s.consumers.find(consumer); it != s.consumers.end()) {
      *proxy = it->second;
      return TP_OK;
    }
    if (next_ == UINT64_MAX || proxies_.size() >= 65536)
      return TP_BUSY;
    const auto token = ++next_;
    proxies_.emplace(token, Proxy{consumer, &s});
    try {
      s.consumers.emplace(consumer, token);
    } catch (...) {
      proxies_.erase(token);
      throw;
    }
    *proxy = token;
    return TP_OK;
  }
  return known ? TP_UNSUPPORTED : TP_NOT_LOADED;
}

TpStatus Services::call(uint64_t consumer, uint64_t proxy, TpString in, char *out,
                        uint32_t *size) {
  if (!consumer || !size || (!in.data && in.size))
    return TP_INVALID;
  const auto it = proxies_.find(proxy);
  if (it == proxies_.end())
    return TP_STALE;
  if (it->second.consumer != consumer)
    return TP_DENIED;
  // A callback can revoke its own registration. Copy only the invocation
  // fields and never dereference the proxy or service after entering dispatch.
  const auto *s = it->second.service;
  const auto owner = s->owner;
  if (!depth_)
    root_ = consumer;
  const auto end = providers_.begin() + depth_;
  if (depth_ == providers_.size() || (depth_ && owner == root_) ||
      std::find(providers_.begin(), end, owner) != end)
    return TP_BUSY;
  providers_[depth_++] = owner;
  struct Pop {
    size_t &depth;
    ~Pop() { --depth; }
  } pop{depth_};
  const uint32_t capacity = out ? *size : 0;
  *size = capacity;
  try {
    const auto result = dispatch_(owner, s->fn, s->user, in, out, size);
    return result == TP_OK && *size > capacity ? TP_FAULT : result;
  } catch (...) {
    return TP_FAULT;
  }
}

void Services::revoke(uint64_t owner) {
  if (!owner)
    return;
  if (owner == candidate_) {
    staged_.clear();
    candidate_ = replacing_ = 0;
  } else if (owner == replacing_) {
    failure_ = TP_STALE;
  }
  // Detach everything first. No allocation or retained iterator into active_
  // during notification, including when multiple versions retire together.
  std::list<Service> retired;
  for (auto it = active_.begin(); it != active_.end();) {
    auto current = it++;
    if (current->owner == owner)
      retired.splice(retired.end(), active_, current);
    else if (auto found = current->consumers.find(owner); found != current->consumers.end()) {
      proxies_.erase(found->second);
      current->consumers.erase(found);
    }
  }
  for (const auto &s : retired)
    for (const auto &[consumer, token] : s.consumers)
      proxies_.erase(token);
  if (lost_)
    for (const auto &s : retired)
      for (const auto &[consumer, token] : s.consumers)
        if (consumer != owner) {
          try {
            lost_(consumer, token);
          } catch (...) {
            // Publication is already final. Continue notifying other consumers.
            std::fprintf(stderr, "PLUGIN FAULT service lost queue consumer=%llu proxy=%llu\n",
                         static_cast<unsigned long long>(consumer),
                         static_cast<unsigned long long>(token));
          }
        }
}

size_t Services::count(uint64_t owner) const {
  if (owner && owner == candidate_)
    return staged_.size();
  return std::count_if(active_.begin(), active_.end(),
                       [&](const Service &s) { return s.owner == owner; });
}
} // namespace tuff::plugin
