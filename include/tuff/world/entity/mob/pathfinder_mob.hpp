#pragma once
#include "tuff/world/entity/mob_base.hpp"
/// @file pathfinder_mob.hpp
/// @brief 定义可寻路生物基类 `PathfinderMob`（对应原版 26.1 `PathfinderMob`）。

namespace tuff {

/// 可寻路生物基类，作为 `AgeableMob`、`Monster`、`WaterAnimal` 的共同父类。
class PathfinderMob : public Mob {
public:
  explicit PathfinderMob(std::string_view typeId);

  virtual float getWalkTargetValue(World &world, Pos pos) const {
    (void)world;
    (void)pos;
    return 0.0f;
  }

  bool isPanicking() const;

protected:
  void registerGoals() override;
};

} // namespace tuff
