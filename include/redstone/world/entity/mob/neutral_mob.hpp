#pragma once
/// @file neutral_mob.hpp
/// @brief 26.1 中立生物持久仇恨状态辅助组件 `NeutralMobState`。
///
/// 源码对照：`net.minecraft.world.entity.NeutralMob`。

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace redstone {

class LivingEntity;
class Mob;
class Random;
class World;

namespace nbt {
struct Tag;
}

/// 中立生物持久仇恨状态与更新/序列化辅助组件，对应原版 26.1 `NeutralMob`。
struct NeutralMobState {
  int remainingPersistentAngerTime = 0;
  std::optional<std::array<std::int32_t, 4>> persistentAngerTarget;
  std::weak_ptr<LivingEntity> cachedAngerTarget_;

  void addPersistentAngerSaveData(nbt::Tag &compound) const;
  void readPersistentAngerSaveData(World *world, const nbt::Tag &compound);

  void updatePersistentAnger(Mob &mob, World &world,
                             bool stayAngryIfTargetInRange);
  bool isAngryAt(const LivingEntity &entity, const World &world) const;
  bool isAngry() const noexcept { return remainingPersistentAngerTime > 0; }
  void stopBeingAngry(Mob &mob);
  void startPersistentAngerTimer(Random &random, int minTicks, int maxTicks);
};

} // namespace redstone
