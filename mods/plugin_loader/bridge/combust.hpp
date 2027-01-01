#pragma once
#include "action.hpp"

namespace tuff::plugin {
// Carry the native player contact increment through the virtual burning-time
// calculation. The timer itself must remain unchanged until the decision.
struct FireContact {
  inline static thread_local FireContact *current = nullptr;
  Entity &player;
  int increment;
  FireContact *previous = current;
  FireContact(Entity &p, int n) : player(p), increment(n) { current = this; }
  ~FireContact() { current = previous; }
  FireContact(const FireContact &) = delete;
};
} // namespace tuff::plugin
