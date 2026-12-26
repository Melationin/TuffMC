#pragma once
/// @file neutral_mob.hpp
/// @brief 26.1 中立生物持久仇恨状态辅助组件 `NeutralMobState`。
///
/// 源码对照：`net.minecraft.world.entity.NeutralMob`。

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace tuff {

class LivingEntity;
class Mob;
class Random;
class World;

namespace nbt {
class Tag;
}

/// 中立生物持久仇恨状态与更新/序列化辅助组件，对应原版 26.1 `NeutralMob`。
struct NeutralMobState {
  // Legacy callers can supply relative ticks until the world clock is known.
  int remainingPersistentAngerTime = 0;
  std::optional<std::array<std::int32_t, 4>> persistentAngerTarget;
  std::weak_ptr<LivingEntity> cachedAngerTarget_;
  bool restoreTargetOnLoad_ = false;

  void addPersistentAngerSaveData(nbt::Tag &compound) const;
  void readPersistentAngerSaveData(World *world, const nbt::Tag &compound);

  void updatePersistentAnger(Mob &mob, World &world,
                             bool stayAngryIfTargetInRange, int minTicks = 400,
                             int maxTicks = 780);
  bool isAngryAt(const LivingEntity &entity, const World &world) const;
  bool isAngry(const World &world) const noexcept;
  bool isAngry() const noexcept { return remainingTime() > 0; }
  int remainingTime() const noexcept;
  std::int64_t angerEndTime() const noexcept { return angerEndTime_; }
  void setRemainingTime(const World *world, int ticks);
  void resolveClock(const World &world);
  void stopBeingAngry(Mob &mob);
  void startPersistentAngerTimer(World &world, int minTicks, int maxTicks);
  void startPersistentAngerTimer(Random &random, int minTicks, int maxTicks);

private:
  std::int64_t angerEndTime_ = -1;
  std::int64_t lastGameTime_ = 0;
  std::optional<int> pendingLegacyTicks_;
  int lastPublishedRemaining_ = 0;
  bool legacyTimerCaller_ = false;

  bool hasRelativeOverride() const noexcept {
    return remainingPersistentAngerTime != lastPublishedRemaining_;
  }
  void publishRemaining() noexcept;
};

} // namespace tuff
