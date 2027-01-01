#include "../runtime/scheduler.hpp"
#include <cassert>
#include <vector>

int main() {
  tuff::plugin::Scheduler q;
  std::vector<int> calls;
  uint64_t token = 0;
  token = q.add(1, 0, 1, [&] {
    calls.push_back(1);
    assert(q.cancel(1, token));
    q.add(2, 0, 0, [&] { calls.push_back(3); });
  });
  q.add(1, 1, 0, [&] { calls.push_back(2); });
  assert(!q.cancel(2, token) && calls.empty());
  q.step(1);
  assert(calls == std::vector<int>{1});
  q.step();
  assert((calls == std::vector<int>{1,2,3}) && !q.size());
  q.add(1, 2, 2, [&] { calls.push_back(4); });
  q.add(2, 3, 0, [&] { calls.push_back(5); });
  for (int i = 0; i < 4; ++i)
    q.step();
  assert((calls == std::vector<int>{1,2,3,4,5,4}));
  q.revoke(1);
  q.step();
  q.step();
  assert(calls.size() == 6 && !q.size());
}
