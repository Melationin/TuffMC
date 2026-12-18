#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file happy_ghast.hpp
/// @brief 26.1 快乐恶魂实体（`minecraft:happy_ghast`），对应原版 `net.minecraft.world.entity.animal.happyghast.HappyGhast`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob_base.hpp"

#include <cstdint>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 26.1 快乐恶魂实体（`minecraft:happy_ghast`），对应 `HappyGhast.java` 与 `HappyGhastAi.java`。
/// 支持：20 HP / 0.05 移速与飞行速度 / `kAge`（幼体 `Ghastling` 可喂食雪球加速成长）；
/// 成年可穿戴挽具（`EquipmentSlot::Body`）、最多搭载 4 名乘客共同飞行、玩家站立顶部时保持静止平台（`still_timeout` / `DATA_STAYS_STILL`）；
/// 幼体跟随手持雪球或挽具的玩家、云层/雨雪中每 20 刻回血 +1 HP（平时每 600 刻回血 +1 HP）。
class HappyGhast final : public Animal {
public:
  static constexpr std::uint8_t kDataIsLeashHolderId = 18;
  static constexpr std::uint8_t kDataStaysStillId = 19;
  static constexpr int kMaxPassengers = 4;
  static constexpr int kMaxStillTimeout = 10;
  static constexpr int kFastHealingTicks = 20;
  static constexpr int kSlowHealingTicks = 600;
  static constexpr float kBabyScale = 0.2375f;

  explicit HappyGhast(std::string_view typeId = "minecraft:happy_ghast");
  ~HappyGhast() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  bool isHarnessed() const {
    return !getItemBySlot(EquipmentSlot::Body).empty();
  }
  bool staysStill() const;
  bool isOnStillTimeout() const;
  int serverStillTimeout() const noexcept { return serverStillTimeout_; }
  void setServerStillTimeout(int ticks);
  bool isLeashHolder() const;
  void setLeashHolder(bool holder);

  bool canBreatheUnderwater() const override {
    return isBaby() || Animal::canBreatheUnderwater();
  }
  bool causeFallDamage(World &world, double distance, float damageMultiplier,
                       DamageKind kind) override {
    (void)world;
    (void)distance;
    (void)damageMultiplier;
    (void)kind;
    return false;
  }
  bool canAddPassenger(const Entity &passenger) const override;
  std::shared_ptr<Entity> getControllingPassenger() const override;
  EntityDimensions getDimensions(Pose pose) const override;

  bool isFood(const ItemStack &stack) const override;
  bool canFallInLove() const noexcept override { return false; }
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  bool interact(World &world, ServerPlayer &player) override;
  float getWalkTargetValue(World &world, Pos pos) const override;

  void tick(World &world) override;
  void aiStep(World &world) override;
  void customServerAiStep(World &world) override;
  void travel(World &world, Vec3 input) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void initBrain();
  bool scanPlayerAboveGhast(const World &world) const;
  void continuousHeal(const World &world);

  Brain brain_;
  int serverStillTimeout_ = 0;
  int leashHolderTime_ = 0;
};

} // namespace tuff
