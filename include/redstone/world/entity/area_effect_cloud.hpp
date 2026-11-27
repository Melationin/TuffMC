#pragma once
/// @file area_effect_cloud.hpp
/// @brief 定义滞留药水与区域效果云实体 `AreaEffectCloud`（`minecraft:area_effect_cloud`）。
///
/// 源码对照：`net.minecraft.world.entity.AreaEffectCloud`。

#include "redstone/world/entity/entity.hpp"
#include "redstone/world/item/item.hpp"

#include <ankerl/unordered_dense.h>
#include <optional>
#include <vector>

namespace redstone {

/// 区域效果云实体（`minecraft:area_effect_cloud`），承载半径缩减、等待期与每 5 刻周期施效。
class AreaEffectCloud final : public Entity {
public:
  static constexpr std::uint8_t kDataRadiusId = 8;
  static constexpr std::uint8_t kDataWaitingId = 9;
  static constexpr std::uint8_t kDataParticleId = 10;

  static constexpr int kDefaultLingeringDuration = 600;
  static constexpr int kDefaultWaitTime = 20;
  static constexpr int kDefaultReapplicationDelay = 20;

  AreaEffectCloud();
  explicit AreaEffectCloud(Vec3 pos);

  void tick(World &world) override;
  void syncDataFields() override;
  void onSyncedDataUpdated(std::uint8_t id) override;
  bool hurtServer(World &world, const DamageSource &source, float damage) override {
    (void)world;
    (void)source;
    (void)damage;
    return false;
  }
  EntityDimensions getDimensions(Pose pose) const override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  float radius() const noexcept { return radius_; }
  void setRadius(float radius);
  bool isWaiting() const noexcept { return waiting_; }
  void setWaiting(bool waiting);

  int duration() const noexcept { return duration_; }
  void setDuration(int duration) noexcept { duration_ = duration; }
  int waitTime() const noexcept { return waitTime_; }
  void setWaitTime(int waitTime) noexcept { waitTime_ = waitTime; }
  int reapplicationDelay() const noexcept { return reapplicationDelay_; }
  void setReapplicationDelay(int delay) noexcept { reapplicationDelay_ = delay; }
  int durationOnUse() const noexcept { return durationOnUse_; }
  void setDurationOnUse(int delta) noexcept { durationOnUse_ = delta; }
  float radiusOnUse() const noexcept { return radiusOnUse_; }
  void setRadiusOnUse(float delta) noexcept { radiusOnUse_ = delta; }
  float radiusPerTick() const noexcept { return radiusPerTick_; }
  void setRadiusPerTick(float delta) noexcept { radiusPerTick_ = delta; }
  float potionDurationScale() const noexcept { return potionDurationScale_; }
  void setPotionDurationScale(float scale) noexcept {
    potionDurationScale_ = scale;
  }

  void setPotionContents(const ItemStack &stack);
  void setPotionContentsData(ItemComponentData data);
  const ItemComponentData &potionContentsData() const noexcept {
    return potionContents_;
  }
  void addEffect(MobEffectInstance effect);
  void setCustomParticle(std::optional<ParticleOptionValue> particle);
  ParticleOptionValue particle() const noexcept { return particle_; }

  void setOwner(const Entity *owner);
  Entity *owner(World &world) const;

private:
  void updateParticle();
  std::vector<MobEffectInstance> collectScaledEffects() const;

  ItemComponentData potionContents_{};
  std::optional<ParticleOptionValue> customParticle_;
  ParticleOptionValue particle_{21, -1};
  float radius_ = 3.0f;
  bool waiting_ = false;
  float potionDurationScale_ = 1.0f;
  int duration_ = -1;
  int waitTime_ = kDefaultWaitTime;
  int reapplicationDelay_ = kDefaultReapplicationDelay;
  int durationOnUse_ = 0;
  float radiusOnUse_ = 0.0f;
  float radiusPerTick_ = 0.0f;
  std::optional<EntityUuid> ownerUuid_;
  phmap::flat_hash_map<int, int> victims_;
};

} // namespace redstone
