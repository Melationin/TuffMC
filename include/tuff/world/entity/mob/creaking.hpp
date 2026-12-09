#pragma once
/// @file creaking.hpp
/// @brief 26.1 嘎枝实体（`minecraft:creaking`），对应原版 `net.minecraft.world.entity.monster.creaking.Creaking` 及 `CreakingAi`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob/monster.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff {

/// 26.1 嘎枝实体（`minecraft:creaking`），对应 `Creaking.java` 与 `CreakingAi.java`。
/// 支持：1 HP / 0.4 移速 / 32 格追踪 / 3.0 攻击 / 1.0625 步高；
/// 玩家视线凝视冻结（`CAN_MOVE` / `IS_ACTIVE` / 凋灵南瓜头盔豁免）；
/// 绑定 `home_pos` 嘎枝之心时免疫常规致死伤害并触发受击脉冲，心木移除/休眠/崩解时执行 45 刻崩塌销毁；
/// 非心木绑定个体按常规 1 HP 受伤死亡。
class Creaking final : public Monster {
public:
  static constexpr std::uint8_t kDataCanMoveId = 16;
  static constexpr std::uint8_t kDataIsActiveId = 17;
  static constexpr std::uint8_t kDataIsTearingDownId = 18;
  static constexpr std::uint8_t kDataHomePosId = 19;

  static constexpr int kAttackAnimationDuration = 15;
  static constexpr int kAttackInterval = 40;
  static constexpr int kInvulnerabilityAnimationDuration = 8;
  static constexpr int kTwitchDeathDuration = 45;
  static constexpr double kActivationRangeSqr = 144.0;
  static constexpr double kHeartMaxDistanceSqr = 34.0 * 34.0;

  explicit Creaking(std::string_view typeId = "minecraft:creaking");
  ~Creaking() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  bool canMove() const;
  bool isActive() const;
  void setIsActive(bool active);
  bool isTearingDown() const;
  void setTearingDown();

  std::optional<Pos> getHomePos() const;
  void setHomePos(std::optional<Pos> pos);
  bool isHeartBound() const { return getHomePos().has_value(); }
  void setTransient(Pos homePos);

  bool checkCanMove(World &world);
  void activate(World &world, ServerPlayer &player);
  void deactivate(World &world);
  void tearDown(World &world);
  bool playerIsStuckInYou() const;

  int invulnerabilityAnimationRemainingTicks() const noexcept {
    return invulnerabilityAnimationRemainingTicks_;
  }
  int attackAnimationRemainingTicks() const noexcept {
    return attackAnimationRemainingTicks_;
  }

  bool isPushable() const override {
    return canMove() && Monster::isPushable();
  }
  bool hasDynamicPushability() const noexcept override { return true; }
  void push(Entity &entity) override {
    if (canMove())
      Monster::push(entity);
  }
  void knockback(World &world, double power, double xd, double zd) override {
    if (canMove())
      Monster::knockback(world, power, xd, zd);
  }
  bool fireImmune() const override {
    return isHeartBound() || Monster::fireImmune();
  }
  bool canUsePortal(bool allowVehicles = false) const override {
    return !isHeartBound() && Monster::canUsePortal(allowVehicles);
  }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return !isHeartBound();
  }
  float getWalkTargetValue(World &world, Pos pos) const override {
    (void)world;
    (void)pos;
    return 0.0f;
  }

  void tick(World &world) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  bool doHurtTarget(World &world, Entity &target) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  void tickDeath(World &world) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override {}
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void initBrain();
  bool isLookingAtMe(World &world, const ServerPlayer &player) const;

  Brain brain_;
  int attackAnimationRemainingTicks_ = 0;
  int invulnerabilityAnimationRemainingTicks_ = 0;
  mutable int playerStuckCounter_ = 0;
};

} // namespace tuff
