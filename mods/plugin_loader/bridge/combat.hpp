#pragma once
#include "action.hpp"
#include <cmath>
#include <memory>
#include <utility>

namespace tuff::plugin {
// Raw damage is edited before shields, armor, absorption and i-frames.
// Keep vanilla inputs (including kill damage) intact when nobody edits.
inline bool allowDamage(Action &hit, float &damage) {
  hit.value = damage;
  hit.mutableFields = TP_EDIT_VALUE;
  hit.minValue = 0;
  hit.maxValue = 1000000;
  if (!hit.allow())
    return false;
  if (hit.value != damage) {
    if (!std::isfinite(hit.value) || hit.value < 0 || hit.value > 1000000) {
      hit.finish(false);
      return false;
    }
    damage = static_cast<float>(hit.value);
  }
  return true;
}

// Only active during synchronous loot production. Suspend while registering
// a drop so plugin/observer side effects cannot inherit its victim.
struct DeathLoot {
  World &world;
  Entity &victim;
  inline static thread_local DeathLoot *current = nullptr;
  struct Scope {
    DeathLoot *previous;
    explicit Scope(DeathLoot *next) : previous(std::exchange(current, next)) {}
    ~Scope() { current = previous; }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
  };
};

// Opt in only where the caller owns a fresh entity and handles cancellation.
bool spawnFresh(World &, const std::shared_ptr<Entity> &, const char *reason);
} // namespace tuff::plugin
