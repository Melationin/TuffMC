#pragma once
#include "tuff/world/entity/mob/villager.hpp"
/// @file npc.hpp
/// @brief 定义 NPC 生物体系（`WanderingTrader`）。

#include <optional>
#include <string_view>

namespace tuff {

/// 流浪商人实体（`minecraft:wandering_trader`），继承 `AbstractVillager` 并管理交易报价、漫游目标与 `despawnDelay` 倒计时。
class WanderingTrader final : public AbstractVillager {
public:
  explicit WanderingTrader(std::string_view typeId = "minecraft:wandering_trader");

  void tick(World &world) override;
  void completeUsingItem(World &world) override;
  bool removeWhenFarAway(double distSqr) const override;
  bool interact(World &world, ServerPlayer &player) override;
  void updateTrades(World &world) override;

  std::optional<Pos> wanderTarget() const noexcept { return wanderTarget_; }
  void setWanderTarget(std::optional<Pos> pos) noexcept {
    wanderTarget_ = pos;
  }

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  void rewardTradeXp(World &world, const MerchantOffer &offer,
                     ServerPlayer *player) override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  std::optional<Pos> wanderTarget_;
};

} // namespace tuff
