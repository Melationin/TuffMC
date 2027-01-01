#include "../runtime/events.hpp"

#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
using tuff::plugin::Events;
#define CHECK(expr) do { if (!(expr)) { \
  std::cerr << __FILE__ << ':' << __LINE__ << ": " #expr "\n"; std::abort(); \
} } while (false)

TpEvent makeEvent(uint32_t kind) {
  TpEvent event{};
  event.kind = kind;
  event.version = 1;
  return event;
}

using Callback = std::function<TpStatus(const TpEvent &)>;
TpStatus TP_CALL invoke(void *user, const TpEvent *event) {
  return (*static_cast<Callback *>(user))(*event);
}

TpStatus dispatch(uint64_t owner, TpEventFn fn, void *user, const TpEvent &event) {
  CHECK(owner != 0 && fn == invoke);
  return fn(user, &event);
}

uint64_t listen(Events &events, uint64_t owner, uint32_t kind, Callback &callback,
                uint32_t priority = TP_NORMAL, uint32_t flags = 0) {
  uint64_t token = 0;
  CHECK(events.add(owner, kind, 1, priority, flags, invoke, &callback, &token) == TP_OK);
  CHECK(token != 0);
  return token;
}

void validation() {
  Events events(dispatch);
  uint64_t token = 0;
  for (const auto kind : {0u, uint32_t(TP_EVENT_LAST + 1), UINT32_MAX}) {
    CHECK(!events.has(kind) && !events.emit(makeEvent(kind)));
    CHECK(events.add(1, kind, 1, 0, 0, invoke, nullptr, &token) == TP_UNSUPPORTED);
  }
  auto event = makeEvent(TP_BREAK_BEFORE);
  CHECK(events.emit(event));
  event.cancelled = 1;
  CHECK(!events.emit(event));
  for (const auto version : {0u, 2u}) {
    event.version = version;
    CHECK(!events.emit(event));
    CHECK(events.add(1, TP_JOIN, version, 0, 0, invoke, nullptr, &token) == TP_UNSUPPORTED);
  }
  CHECK(events.add(1, TP_JOIN, 1, 6, 0, invoke, nullptr, &token) == TP_INVALID);
  CHECK(events.add(1, TP_JOIN, 1, 0, 2, invoke, nullptr, &token) == TP_INVALID);
  CHECK(events.add(1, TP_JOIN, 1, 0, 0, nullptr, nullptr, &token) == TP_INVALID);
  CHECK(events.add(1, TP_JOIN, 1, 0, 0, invoke, nullptr, nullptr) == TP_INVALID);
  CHECK(!token && !events.has(TP_JOIN) && !events.count(1));
}

void decisions() {
  Events events(dispatch);
  std::vector<int> calls;
  Callback veto = [&](const TpEvent &e) {
    CHECK(!e.cancelled && !e.readonly && e.action == 51);
    calls.push_back(1);
    return TP_DENIED;
  };
  Callback skipped = [](const TpEvent &) { std::abort(); return TP_OK; };
  Callback observe = [&](const TpEvent &e) {
    CHECK(e.cancelled && !e.readonly);
    calls.push_back(2);
    return TP_OK;
  };
  Callback fault = [&](const TpEvent &e) {
    CHECK(e.cancelled);
    calls.push_back(3);
    return TP_FAULT;
  };
  Callback monitor = [&](const TpEvent &e) {
    CHECK(e.readonly && e.cancelled == !calls.empty());
    calls.push_back(4);
    return TP_DENIED;
  };
  auto event = makeEvent(TP_BREAK_BEFORE);
  event.action = 51;
  listen(events, 1, event.kind, monitor, TP_MONITOR);
  CHECK(events.emit(event));
  calls.clear();
  listen(events, 2, event.kind, fault, TP_HIGHEST);
  listen(events, 3, event.kind, skipped, TP_HIGH, TP_SKIP_CANCELLED);
  listen(events, 4, event.kind, observe, TP_LOW);
  listen(events, 5, event.kind, veto, TP_LOWEST);
  CHECK(!events.emit(event));
  CHECK((calls == std::vector<int>{1, 2, 3, 4}));
  CHECK(!event.cancelled && !event.readonly);
}

void notifications() {
  Events events(dispatch);
  int n = 0;
  for (auto kind : {TP_JOIN, TP_LEAVE, TP_BREAK_AFTER, TP_REWARD_RESULT, TP_SERVICE_LOST}) {
    Callback read = [&](const TpEvent &e) {
      CHECK(e.kind == uint32_t(kind) && e.readonly && !e.cancelled);
      CHECK(e.source == TP_FAKE && e.actor.slot == 12 && e.x == -100);
      CHECK(e.inserted == 32 && e.overflow == 5 && e.result == TP_STALE);
      ++n;
      return TP_DENIED;
    };
    auto event = makeEvent(kind);
    event.source = TP_FAKE;
    event.actor.slot = 12;
    event.x = -100;
    event.inserted = 32;
    event.overflow = 5;
    event.result = TP_STALE;
    listen(events, 1, kind, read);
    CHECK(events.emit(event));
    events.revoke(1);
    CHECK(!events.has(kind));
  }
  CHECK(n == 5);
}

void snapshot() {
  Events events(dispatch);
  std::vector<int> calls;
  uint64_t token = 0;
  Callback late = [&](const TpEvent &) { calls.push_back(3); return TP_OK; };
  Callback second = [&](const TpEvent &) { calls.push_back(2); return TP_OK; };
  Callback first = [&](const TpEvent &) {
    calls.push_back(1);
    CHECK(events.remove(1, token) == TP_STALE);
    CHECK(events.remove(2, token) == TP_OK);
    CHECK(events.remove(2, token) == TP_STALE);
    events.revoke(1);
    listen(events, 3, TP_JOIN, late);
    return TP_OK;
  };
  listen(events, 1, TP_JOIN, first);
  listen(events, 1, TP_LEAVE, first);
  token = listen(events, 2, TP_JOIN, second);
  CHECK(events.count(1) == 2 && events.count(2) == 1);
  CHECK(events.emit(makeEvent(TP_JOIN)));
  CHECK((calls == std::vector<int>{1, 2}));
  CHECK(!events.has(TP_LEAVE) && !events.count(1) && !events.count(2));
  CHECK(events.emit(makeEvent(TP_JOIN)));
  CHECK((calls == std::vector<int>{1, 2, 3}));
}

void replacement() {
  std::vector<uint64_t> owners;
  Events events([&](uint64_t owner, TpEventFn fn, void *user, const TpEvent &e) {
    owners.push_back(owner);
    return dispatch(owner, fn, user, e);
  });
  Callback a = [](const TpEvent &) { return TP_OK; };
  Callback b = [&](const TpEvent &) { CHECK(owners.size() == 2); return TP_OK; };
  listen(events, 99, TP_JOIN, a);
  listen(events, 2, TP_JOIN, a);
  listen(events, 99, TP_JOIN, b);
  CHECK(events.emit(makeEvent(TP_JOIN)));
  CHECK((owners == std::vector<uint64_t>{99, 99, 2}));
  owners.clear();
  listen(events, 3, TP_JOIN, a);
  events.replaceOrder(99, 3);
  events.revoke(99);
  listen(events, 3, TP_JOIN, b);
  CHECK(events.emit(makeEvent(TP_JOIN)));
  CHECK((owners == std::vector<uint64_t>{3, 3, 2}));
}

void recursion() {
  Events events(dispatch);
  int calls = 0;
  Callback recurse = [&](const TpEvent &e) {
    CHECK(++calls <= 8);
    CHECK(!events.emit(e));
    auto child = e;
    ++child.action;
    CHECK(!events.emit(child));
    return TP_DENIED;
  };
  auto event = makeEvent(TP_BREAK_BEFORE);
  event.action = 1;
  listen(events, 1, event.kind, recurse);
  CHECK(!events.emit(event) && calls == 8);
  calls = 0;
  CHECK(!events.emit(event) && calls == 8);
}
} // namespace

int main() {
  validation();
  decisions();
  notifications();
  snapshot();
  replacement();
  recursion();
}
