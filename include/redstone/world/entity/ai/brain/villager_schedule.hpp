#pragma once
/// @file villager_schedule.hpp
/// @brief 26.1 村民日程表求值器（`Timelines.VILLAGER_SCHEDULE`）与村民专属 Brain 传感器。
///
/// 源码对照：`net.minecraft.world.timeline.Timelines`（`VILLAGER_SCHEDULE`）、
/// `net.minecraft.world.entity.ai.sensing.{VillagerHostilesSensor,GolemSensor,VillagerBabiesSensor,SecondaryPoiSensor}`。

#include "redstone/world/entity/ai/brain/brain.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace redstone {

/// 按 26.1 `Timelines.VILLAGER_SCHEDULE` 计算给定昼夜刻与幼年标志对应的村民活动。
Activity villagerActivityAtDayTime(std::int64_t dayTime, bool isBaby) noexcept;

/// 村民敌对生物感知器，对应原版 26.1 `VillagerHostilesSensor`。
/// 每 20 刻扫描 16 格内最近可见且在安全距离阈值内的敌对生物，写入 `MemoryModuleType::NearestHostile`。
class VillagerHostilesSensor final : public Sensor {
public:
  explicit VillagerHostilesSensor(int scanRate = kDefaultScanRate);

  std::vector<MemoryModuleType> requiredMemories() const override;
  void doTick(World &world, LivingEntity &body) override;

  /// 返回 26.1 `ACCEPTABLE_DISTANCE_FROM_HOSTILES` 表中对应实体 ID 的警戒距离；非敌对实体返回 `std::nullopt`。
  static std::optional<float>
  acceptableDistanceFromHostile(std::string_view entityTypeId) noexcept;
};

/// 铁傀儡感知器，对应原版 26.1 `GolemSensor`。
/// 每 200 刻扫描 16 格内是否存在存活的 `minecraft:iron_golem`，命中后刷新 599 刻的 `GolemDetectedRecently`。
class GolemSensor final : public Sensor {
public:
  static constexpr int kGolemScanRate = 200;
  static constexpr int kGolemDetectedTtl = 599;

  explicit GolemSensor(int scanRate = kGolemScanRate);

  std::vector<MemoryModuleType> requiredMemories() const override;
  void doTick(World &world, LivingEntity &body) override;

  static void golemDetected(Brain &brain);
  static void checkForNearbyGolem(World &world, LivingEntity &body,
                                  Brain &brain);
};

/// 幼年村民感知器，对应原版 26.1 `VillagerBabiesSensor`。
/// 每 20 刻扫描 16 格内可见的幼年村民，写入 `MemoryModuleType::VisibleVillagerBabies`。
class VillagerBabiesSensor final : public Sensor {
public:
  explicit VillagerBabiesSensor(int scanRate = kDefaultScanRate);

  std::vector<MemoryModuleType> requiredMemories() const override;
  void doTick(World &world, LivingEntity &body) override;
};

/// 次要职业工作站感知器，对应原版 26.1 `SecondaryPoiSensor`。
/// 每 40 刻扫描以实体为中心的 `[-4..4] x [-2..2] x [-4..4]` 区域（默认匹配 `Blocks::FARMLAND`），
/// 将最近匹配方块位置写入 `MemoryModuleType::SecondaryJobSite`（无匹配或前置谓词未通过时清除）。
class SecondaryPoiSensor final : public Sensor {
public:
  static constexpr int kSecondaryPoiScanRate = 40;
  static constexpr int kHorizontalRange = 4;
  static constexpr int kVerticalRange = 2;

  using EntityPredicate = std::function<bool(const LivingEntity &)>;
  using BlockPredicate = std::function<bool(const BlockState &)>;

  explicit SecondaryPoiSensor(int scanRate = kSecondaryPoiScanRate);
  explicit SecondaryPoiSensor(EntityPredicate shouldScan,
                              BlockPredicate isSecondaryPoi = {},
                              int scanRate = kSecondaryPoiScanRate);
  explicit SecondaryPoiSensor(BlockPredicate isSecondaryPoi,
                              int scanRate = kSecondaryPoiScanRate);

  std::vector<MemoryModuleType> requiredMemories() const override;
  void doTick(World &world, LivingEntity &body) override;

private:
  EntityPredicate shouldScan_;
  BlockPredicate isSecondaryPoi_;
};

} // namespace redstone
