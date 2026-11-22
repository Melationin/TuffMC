#pragma once
/// @file npc.hpp
/// @brief 定义 NPC 生物体系（`WanderingTrader`）。

namespace redstone {

/// 流浪商人实体（`minecraft:wandering_trader`），独立推进 `despawnDelay` 倒计时并持久化 `DespawnDelay`。
// TODO: Villager Brain schedules/gossips/golem summoning and WanderingTrader trade/drink goals
class WanderingTrader final : public AgeableMob {
public:
  explicit WanderingTrader(std::string_view typeId = "minecraft:wandering_trader");

  void tick(World &world) override;
  bool removeWhenFarAway(double distSqr) const override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
};

} // namespace redstone
