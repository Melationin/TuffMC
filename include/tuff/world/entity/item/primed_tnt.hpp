#pragma once
/// @file primed_tnt.hpp
/// @brief 定义已点燃的 TNT 实体 `PrimedTnt`（`minecraft:tnt`）。

namespace tuff {

/// 已点燃的 TNT 实体（`minecraft:tnt`），维护引信倒计时与爆炸触发。
class PrimedTnt : public Entity {
public:
  static constexpr std::uint8_t kDataFuseId = 8;
  static constexpr std::uint8_t kDataBlockStateId = 9;

  explicit PrimedTnt(World &world, Vec3 pos);
  // 存档/托管恢复路径专用构造：直接传入保存的速度向量，因而不会消耗 `World::random` 的点燃随机扰动序列。
  PrimedTnt(World &world, Vec3 pos, Vec3 motion);
  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  bool fireImmune() const override { return true; }
  bool isPickable() const override { return !isRemoved(); }
  bool canSerialize() const override { return true; }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;
  void setOwner(const LivingEntity *owner);
  void setOwnerUuid(std::optional<EntityUuid> id) {
    ownerId_ = 0;
    ownerUuid_ = id;
  }
  const std::optional<EntityUuid> &ownerUuid() const noexcept {
    return ownerUuid_;
  }
  LivingEntity *getOwner(World &world) const;

  static constexpr int defaultFuse = 80;
  int fuse = defaultFuse;
  float explosionPower = 4.0f;
  BlockState blockState = defaultState("tnt");
  bool usedPortal = false;
#ifdef TUFF_CARPET
  int mergedTnt = 1;
  bool mergeReady = false;
#endif

private:
  int ownerId_ = 0;
  std::optional<EntityUuid> ownerUuid_;
};

} // namespace tuff
