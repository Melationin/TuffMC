#pragma once
/// @file sensing.hpp
/// @brief 26.1 生物单刻视线缓存 `Sensing`。
///
/// 源码对照：`net.minecraft.world.entity.ai.sensing.Sensing` 与
/// `LivingEntity.hasLineOfSight`。

#include "redstone/core/hash.hpp"

namespace redstone {

class Entity;
class Mob;
class World;

/// 单刻视线（LOS）缓存器，对应原版 26.1 `net.minecraft.world.entity.ai.sensing.Sensing`。
class Sensing {
public:
  explicit Sensing(Mob &mob);

  void tick();
  bool hasLineOfSight(World &world, const Entity &target);

  std::size_t seenCount() const noexcept { return seen_.size(); }
  std::size_t unseenCount() const noexcept { return unseen_.size(); }

private:
  Mob &mob_;
  phmap::flat_hash_set<int> seen_;
  phmap::flat_hash_set<int> unseen_;
};

} // namespace redstone
