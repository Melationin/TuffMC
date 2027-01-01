#pragma once
#include "action.hpp"

namespace tuff::plugin {
// A compound action owns its internal writes, including synchronous shape
// cascades. Keep block-change observations, but never veto a partial commit.
class PhysicsCommit {
  inline static thread_local World *current{};
  World *previous = current;

public:
  explicit PhysicsCommit(World &w) { current = &w; }
  ~PhysicsCommit() { current = previous; }
  PhysicsCommit(const PhysicsCommit &) = delete;
  static bool active(World &w) { return current == &w; }
};
} // namespace tuff::plugin
