#pragma once
#include "tuff/world/entity/ai/goal/goal.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff {
// Target selector goal without a TARGET lock, like
// ResetUniversalAngerTargetGoal.
template <class T> class ResetUniversalAngerGoal final : public Goal {
public:
  ResetUniversalAngerGoal(T &mob, bool broadcast)
      : mob_(mob), broadcast_(broadcast) {}
  bool canUse(World &world) override {
    if (!world.rules.universalAnger ||
        mob_.lastHurtByMobTimestamp() <= timestamp_)
      return false;
    const auto attacker = mob_.lastHurtByMob();
    return attacker && attacker->typeName() == "minecraft:player";
  }
  void start(World &world) override {
    timestamp_ = mob_.lastHurtByMobTimestamp();
    refresh(mob_, world);
    if (!broadcast_)
      return;
    const Vec3 p = mob_.position;
    const double range = mob_.attributeValue(AttributeId::FollowRange);
    const auto box = Aabb{p.x, p.y, p.z, p.x + 1, p.y + 1, p.z + 1}.inflate(
        range, 10, range);
    for (auto *entity : world.entitiesIn(box)) {
      auto *other = dynamic_cast<T *>(entity);
      if (other && other != &mob_ && !other->isSpectator())
        refresh(*other, world);
    }
  }

private:
  static void refresh(T &mob, World &world) {
    auto &state = mob.angerState();
    state.stopBeingAngry(mob);
    state.setRemainingTime(&world, 400 + mob.getRandom().nextInt(381));
  }
  T &mob_;
  bool broadcast_;
  int timestamp_ = 0;
};
} // namespace tuff
