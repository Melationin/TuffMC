#include "../runtime/services.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstring>
#include <vector>

using tuff::plugin::Services;

namespace {
constexpr TpString echo{"demo.echo", 9}, other{"demo.other", 10};

TpStatus TP_CALL copy(void *user, TpString in, char *out, uint32_t *size) {
  if (user)
    ++*static_cast<int *>(user);
  const auto capacity = *size;
  *size = in.size;
  if (!out || capacity < in.size)
    return TP_SHORT;
  if (in.size)
    std::memcpy(out, in.data, in.size);
  return TP_OK;
}

TpStatus dispatch(uint64_t, TpServiceFn fn, void *user, TpString in, char *out, uint32_t *size) {
  return fn(user, in, out, size);
}

uint64_t lookup(Services &bus, uint64_t consumer, TpString name = echo, uint32_t version = 1) {
  uint64_t token = 0;
  assert(bus.find(consumer, name, version, &token) == TP_OK && token);
  return token;
}

void discovery() {
  Services bus(dispatch, {});
  uint64_t token = 42;
  assert(bus.find(2, echo, 1, &token) == TP_NOT_LOADED && !token);
  assert(bus.add(0, echo, 1, copy, nullptr) == TP_INVALID);
  assert(bus.add(1, echo, 0, copy, nullptr) == TP_INVALID);
  assert(bus.add(1, echo, 1, nullptr, nullptr) == TP_INVALID);
  assert(bus.add(1, {"a\0b", 3}, 1, copy, nullptr) == TP_INVALID);
  assert(bus.find(2, {nullptr, 3}, 1, &token) == TP_INVALID);
  assert(bus.find(2, echo, 1, nullptr) == TP_INVALID);
  int calls = 0;
  char name[] = "demo.echo";
  assert(bus.add(1, {name, 9}, 1, copy, &calls) == TP_OK);
  name[0] = 'x';
  assert(bus.find(2, echo, 2, &token) == TP_UNSUPPORTED);
  assert(bus.add(3, echo, 1, copy, nullptr) == TP_CONFLICT);
  assert(bus.add(3, echo, 2, copy, nullptr) == TP_OK);
  token = lookup(bus, 2);
  assert(lookup(bus, 2, echo, 2) != token && lookup(bus, 2) == token);
  uint32_t size = 0;
  char out[3]{};
  TpString in{"a\0b", 3};
  assert(bus.call(3, token, in, out, &size) == TP_DENIED);
  assert(bus.call(2, token, {nullptr, 1}, out, &size) == TP_INVALID);
  assert(bus.call(2, token, in, out, nullptr) == TP_INVALID && !calls);
  assert(bus.call(2, token, in, nullptr, &size) == TP_SHORT && size == 3);
  assert(bus.call(2, token, in, out, &size) == TP_OK && size == 3);
  assert(calls == 2 && !std::memcmp(out, in.data, 3));
  bus.revoke(2);
  assert(bus.call(2, token, in, out, &size) == TP_STALE);
  assert(bus.count(1) == 1 && bus.count(3) == 1);
}

void replacement() {
  int before = 0, after = 0;
  uint32_t size = 0;
  std::vector<uint64_t> lost;
  Services bus(dispatch, [&](uint64_t consumer, uint64_t token) {
    assert(consumer == 3);
    assert(bus.call(consumer, token, {}, nullptr, &size) == TP_STALE);
    assert(!bus.count(1) && bus.count(4) == 1);
    lost.push_back(token);
  });
  assert(bus.add(1, echo, 1, copy, &before) == TP_OK);
  assert(bus.add(1, echo, 2, copy, nullptr) == TP_OK);
  assert(bus.add(2, other, 1, copy, nullptr) == TP_OK);
  const auto first = lookup(bus, 3), second = lookup(bus, 3, echo, 2);
  lookup(bus, 1);
  lookup(bus, 5);
  bus.revoke(5);
  assert(bus.begin(4, 1) == TP_OK);
  assert(bus.begin(6) == TP_BUSY);
  assert(bus.add(4, echo, 1, copy, &after) == TP_OK);
  assert(bus.add(4, other, 1, copy, nullptr) == TP_CONFLICT);
  assert(bus.commit(4) == TP_CONFLICT);
  bus.revoke(4);
  assert(!bus.count(4) && bus.count(1) == 2 && lost.empty());
  assert(bus.begin(4, 1) == TP_OK);
  assert(bus.add(4, echo, 1, copy, &after) == TP_OK);
  assert(lookup(bus, 3) == first);
  assert(bus.call(3, first, {}, nullptr, &size) == TP_SHORT && before == 1 && !after);
  assert(bus.commit(4) == TP_OK);
  bus.revoke(1);
  assert((lost == std::vector<uint64_t>{first, second}));
  assert(bus.call(3, first, {}, nullptr, &size) == TP_STALE);
  const auto current = lookup(bus, 3);
  assert(current != first && bus.call(3, current, {}, nullptr, &size) == TP_SHORT);
  assert(after == 1 && before == 1);
  assert(bus.begin(6) == TP_OK);
  assert(bus.add(6, other, 2, copy, nullptr) == TP_OK);
  uint64_t token = 0;
  assert(bus.find(3, other, 2, &token) == TP_UNSUPPORTED);
  assert(bus.add(7, other, 2, copy, nullptr) == TP_CONFLICT);
  assert(bus.commit(6) == TP_OK && lookup(bus, 3, other, 2));
  assert(bus.begin(7, 6) == TP_OK);
  bus.revoke(3);
  bus.revoke(6);
  assert(bus.commit(7) == TP_STALE);
  bus.revoke(7);
}

void depthLimit() {
  uint32_t size = 0;
  uint64_t limit = 18;
  Services bus([&](uint64_t owner, TpServiceFn, void *, TpString, char *, uint32_t *) -> TpStatus {
    if (owner == limit)
      return TP_OK;
    return bus.call(owner, lookup(bus, owner, echo, owner + 1), {}, nullptr, &size);
  }, {});
  for (uint32_t id = 2; id <= limit; ++id)
    assert(bus.add(id, echo, id, copy, nullptr) == TP_OK);
  const auto first = lookup(bus, 1, echo, 2);
  assert(bus.call(1, first, {}, nullptr, &size) == TP_BUSY);
  limit = 17;
  assert(bus.call(1, first, {}, nullptr, &size) == TP_OK);
}

void notificationFailure() {
  int delivered = 0;
  Services bus(dispatch, [&](uint64_t consumer, uint64_t) {
    if (consumer == 2)
      throw 42;
    ++delivered;
  });
  assert(bus.add(1, echo, 1, copy, nullptr) == TP_OK);
  lookup(bus, 2);
  lookup(bus, 3);
  assert(bus.begin(4, 1) == TP_OK);
  assert(bus.commit(4) == TP_OK);
  assert(delivered == 1 && !bus.count(1));
}

void nesting() {
  int mode = 0, lost = 0;
  uint32_t size = 0;
  uint64_t ab = 0, bc = 0, cb = 0, ca = 0;
  Services bus([&](uint64_t owner, TpServiceFn, void *, TpString, char *, uint32_t *) -> TpStatus {
    if (owner == 2)
      return bus.call(2, bc, {}, nullptr, &size);
    assert(owner == 3);
    if (mode == 0)
      return bus.call(3, cb, {}, nullptr, &size);
    if (mode == 1)
      return bus.call(3, ca, {}, nullptr, &size);
    if (mode == 2)
      throw 42;
    bus.revoke(3);
    assert(bus.call(2, bc, {}, nullptr, &size) == TP_STALE);
    return TP_OK;
  }, [&](uint64_t consumer, uint64_t token) {
    assert(consumer == 2 && token == bc);
    ++lost;
  });
  for (uint32_t id = 1; id <= 3; ++id)
    assert(bus.add(id, echo, id, copy, nullptr) == TP_OK);
  ab = lookup(bus, 1, echo, 2);
  bc = lookup(bus, 2, echo, 3);
  cb = lookup(bus, 3, echo, 2);
  ca = lookup(bus, 3, echo, 1);
  for (TpStatus expected : {TP_BUSY, TP_BUSY, TP_FAULT, TP_OK, TP_STALE}) {
    assert(bus.call(1, ab, {}, nullptr, &size) == expected);
    ++mode;
  }
  assert(lost == 1 && !bus.count(3));
}
} // namespace

int main() {
  discovery();
  replacement();
  nesting();
  depthLimit();
  notificationFailure();
}
