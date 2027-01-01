#pragma once
#include "tuff/world/entity/living_entity.hpp"
/// @file armor_stand.hpp
/// @brief 定义盔甲架实体 `ArmorStand`（`minecraft:armor_stand`）。

namespace tuff {

/// 盔甲架实体（`minecraft:armor_stand`），严格复刻原版 26.1 `ArmorStand` 的受击、标记模式与姿态语义。
class ArmorStand : public LivingEntity {
public:
  static constexpr std::uint8_t kDataClientFlagsId = 15;
  static constexpr std::uint8_t kDataHeadPoseId = 16;
  static constexpr std::uint8_t kDataBodyPoseId = 17;
  static constexpr std::uint8_t kDataLeftArmPoseId = 18;
  static constexpr std::uint8_t kDataRightArmPoseId = 19;
  static constexpr std::uint8_t kDataLeftLegPoseId = 20;
  static constexpr std::uint8_t kDataRightLegPoseId = 21;

  static constexpr std::int8_t kClientFlagSmall = 1;
  static constexpr std::int8_t kClientFlagShowArms = 4;
  static constexpr std::int8_t kClientFlagNoBasePlate = 8;
  static constexpr std::int8_t kClientFlagMarker = 16;

  ArmorStand(World &world, Vec3 pos);

  bool isPushable() const override { return false; }
  bool isIgnoringBlockTriggers() const override { return isMarker(); }
  bool ignoreExplosion(World &world) const override {
    (void)world;
    return isInvisible();
  }
  bool hasPhysics() const { return !isNoGravity() && !isMarker(); }

  bool isSmall() const {
    return (entityData_.get<std::int8_t>(kDataClientFlagsId) &
            kClientFlagSmall) != 0;
  }
  void setSmall(bool value);
  bool showArms() const {
    return (entityData_.get<std::int8_t>(kDataClientFlagsId) &
            kClientFlagShowArms) != 0;
  }
  void setShowArms(bool value);
  bool showBasePlate() const {
    return (entityData_.get<std::int8_t>(kDataClientFlagsId) &
            kClientFlagNoBasePlate) == 0;
  }
  void setNoBasePlate(bool value);
  bool isMarker() const {
    return (entityData_.get<std::int8_t>(kDataClientFlagsId) &
            kClientFlagMarker) != 0;
  }
  void setMarker(bool value);

  void setHeadPose(Rotations3f rot) {
    headPose_ = rot;
    entityData_.set(kDataHeadPoseId, rot);
  }
  void setBodyPose(Rotations3f rot) {
    bodyPose_ = rot;
    entityData_.set(kDataBodyPoseId, rot);
  }
  void setLeftArmPose(Rotations3f rot) {
    leftArmPose_ = rot;
    entityData_.set(kDataLeftArmPoseId, rot);
  }
  void setRightArmPose(Rotations3f rot) {
    rightArmPose_ = rot;
    entityData_.set(kDataRightArmPoseId, rot);
  }
  void setLeftLegPose(Rotations3f rot) {
    leftLegPose_ = rot;
    entityData_.set(kDataLeftLegPoseId, rot);
  }
  void setRightLegPose(Rotations3f rot) {
    rightLegPose_ = rot;
    entityData_.set(kDataRightLegPoseId, rot);
  }
  const Rotations3f &headPose() const noexcept { return headPose_; }
  const Rotations3f &bodyPose() const noexcept { return bodyPose_; }
  const Rotations3f &leftArmPose() const noexcept { return leftArmPose_; }
  const Rotations3f &rightArmPose() const noexcept { return rightArmPose_; }
  const Rotations3f &leftLegPose() const noexcept { return leftLegPose_; }
  const Rotations3f &rightLegPose() const noexcept { return rightLegPose_; }

  EntityDimensions getDimensions(Pose pose) const override;
  bool interact(World &world, ServerPlayer &player) override;
  bool interactAt(World &world, ServerPlayer &player, Vec3 localHitPos,
                  bool offhand = false);
  void kill(World &world) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  void travel(World &world, Vec3 input) override;
  void pushEntities(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  /// 记录上次被玩家击打的 `gameTime`，用于原版“5 刻内连击两次才会破坏盔甲架”的判定。
  std::int64_t lastHit = 0;
  /// 装备槽位禁用掩码（对应 NBT `DisabledSlots`），控制玩家可交互/替换的槽位。
  int disabledSlots = 0;
  /// 逻辑隐身标志（对应 NBT `Invisible`），用于区分标记模式与显式隐身并在 `syncDataFields` 中同步到实体共享标志位。
  bool standInvisible = false;

private:
  static bool isHandSlot(EquipmentSlot slot) noexcept;
  static int filterBitId(EquipmentSlot slot) noexcept;
  bool isDisabled(EquipmentSlot slot) const noexcept;
  EquipmentSlot getEquipmentSlotForItem(const ItemStack &stack) const;
  EquipmentSlot getClickedSlot(Vec3 localHitPos) const;
  bool swapItem(World &world, ServerPlayer &player, EquipmentSlot slot,
                const ItemStack &playerItemStack, EquipmentSlot handSlot);
  void setClientFlagBit(std::int8_t bit, bool value);
  void causeDamage(World &world, const DamageSource &source, float dmg);
  void brokenByPlayer(World &world);
  void brokenByAnything(World &world);

  static constexpr Rotations3f kDefaultHeadPose{0.0f, 0.0f, 0.0f};
  static constexpr Rotations3f kDefaultBodyPose{0.0f, 0.0f, 0.0f};
  static constexpr Rotations3f kDefaultLeftArmPose{-10.0f, 0.0f, -10.0f};
  static constexpr Rotations3f kDefaultRightArmPose{-15.0f, 0.0f, 10.0f};
  static constexpr Rotations3f kDefaultLeftLegPose{-1.0f, 0.0f, -1.0f};
  static constexpr Rotations3f kDefaultRightLegPose{1.0f, 0.0f, 1.0f};

  Rotations3f headPose_ = kDefaultHeadPose;
  Rotations3f bodyPose_ = kDefaultBodyPose;
  Rotations3f leftArmPose_ = kDefaultLeftArmPose;
  Rotations3f rightArmPose_ = kDefaultRightArmPose;
  Rotations3f leftLegPose_ = kDefaultLeftLegPose;
  Rotations3f rightLegPose_ = kDefaultRightLegPose;
};

} // namespace tuff
