#pragma once
#include "tuff/world/entity/mob/monster.hpp"
/// @file end_mobs.hpp
/// @brief 26.1 末地波次 E-1 生物：`Shulker` 与 `Endermite`。
///
/// 源码对照：`net.minecraft.world.entity.monster.Shulker` 与
/// `net.minecraft.world.entity.monster.Endermite`。

#include "tuff/world/entity/mob_base.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

/// 潜影贝实体（`minecraft:shulker`），对应原版 26.1 `Shulker.java`。
/// 附着方块表面、闭壳高护甲并弹反箭矢、探头扩展碰撞箱并推挤上方实体、
/// 受伤低血或悬空瞬移，以及被潜影贝导弹击中时概率繁殖并瞬移。
class Shulker final : public PathfinderMob {
public:
  static constexpr std::uint8_t kDataAttachFaceId = 16;
  static constexpr std::uint8_t kDataPeekId = 17;
  static constexpr std::uint8_t kDataColorId = 18;

  static constexpr std::string_view kCoveredArmorModifierId =
      "minecraft:covered";
  static constexpr std::uint8_t kNoColor = 16;
  static constexpr int kMaxTeleportDistance = 8;
  static constexpr int kOtherShulkerScanRadius = 8;
  static constexpr int kOtherShulkerLimit = 5;
  static constexpr float kPeekPerTick = 0.05f;

  explicit Shulker(std::string_view typeId = "minecraft:shulker");

  using PathfinderMob::move;
  void move(World &world, MoverType type, Vec3 movement) override;
  Direction getAttachFace() const;
  void setAttachFace(Direction face);
  int getRawPeekAmount() const;
  void setRawPeekAmount(int amount);
  void setPeekAmount(World &world, int amount);
  bool isClosed() const { return getRawPeekAmount() == 0; }
  float getClientPeekAmount(float partialTick = 1.0f) const noexcept;
  std::uint8_t getColor() const;
  void setColor(std::uint8_t color);

  bool canBeCollidedWith() const override { return isAlive(); }
  bool isPushable() const override { return false; }
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  int getMaxHeadXRot() const override { return 180; }
  int getMaxHeadYRot() const override { return 180; }

  Aabb boundingBox() const override;
  Aabb makeBoundingBox(Vec3 pos) const;
  Aabb getPhysicalAabb() const { return boundingBox(); }
  static float getPhysicalPeek(float amount) noexcept;
  static Aabb getProgressAabb(float size, Direction direction, float progressTo,
                              Vec3 position);
  static Aabb getProgressDeltaAabb(float size, Direction direction,
                                   float progressFrom, float progressTo,
                                   Vec3 position);

  bool canStayAt(World &world, Pos pos, Direction face) const;
  std::optional<Direction> findAttachableSurface(World &world, Pos target) const;
  bool teleportSomewhere(World &world);
  void hitByShulkerBullet(World &world);

  void setPos(double x, double y, double z);
  void setPos(const Vec3 &pos) { setPos(pos.x, pos.y, pos.z); }
  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  void travel(World &world, Vec3 input) override;
  void push(Entity &other) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;

  using PathfinderMob::finalizeSpawn;
  SpawnGroupData finalizeSpawn(World &world, SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  std::unique_ptr<LookControl> createLookControl() override;
  std::unique_ptr<BodyRotationControl> createBodyControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;
  void onSyncedDataUpdated(std::uint8_t id) override;

private:
  void updateCoveredArmorModifier(int peekAmount);
  bool isPositionBlocked(World &world, Pos target) const;
  void findNewAttachment(World &world);
  bool updatePeekAmount();
  void onPeekAmountChange(World &world);

  float currentPeekAmountO_ = 0.0f;
  float currentPeekAmount_ = 0.0f;
  Pos lastAttachBlockPos_{};
  bool hasLastAttachBlockPos_ = false;
};

/// 末影螨实体（`minecraft:endermite`），对应原版 26.1 `Endermite.java`。
/// 拥有 2400 刻自然生命倒计时（未设置持久化时每刻递增并在到期后消失）。
class Endermite final : public Monster {
public:
  static constexpr int kMaxLife = 2400;

  explicit Endermite(std::string_view typeId = "minecraft:endermite");

  int life() const noexcept { return life_; }
  void setLife(int life) noexcept { life_ = life; }

  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void aiStep(World &world) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  int life_ = 0;
};

} // namespace tuff
