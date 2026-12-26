#pragma once
/// @file falling_block.hpp
/// @brief 定义下落方块实体 `FallingBlockEntity`（`minecraft:falling_block`）。

namespace tuff {

/// 下落方块实体（`minecraft:falling_block`），用于沙子、砾石、混凝土粉末、铁砧等方块的重力下落与落地放置/掉落。
class FallingBlockEntity : public Entity {
public:
  static constexpr std::uint8_t kDataStartPosId = 8;

  FallingBlockEntity(World &world, Vec3 pos, BlockState state);
  static FallingBlockEntity *fall(World &world, Pos pos,
                                  const BlockState &state);
  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  bool isPickable() const override { return !isRemoved(); }
  bool canSerialize() const override { return true; }
  int addEntityPacketData(BlockStateIdFn stateIdOf,
                          const void *ctx) const override;
  bool causeFallDamage(World &world, double fallDistance,
                       float damageMultiplier, DamageKind kind) override;
  void setHurtsEntities(float damagePerDistance, int damageMax) {
    hurtEntities = true;
    fallDamagePerDistance = damagePerDistance;
    fallDamageMax = damageMax;
  }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

  BlockState blockState;
  // Transient: only the old entity finishes the landing step after an End transfer.
  bool forceTickAfterTeleportToDuplicate = false;
  int time = 0;
  bool dropItem = true;
  bool cancelDrop = false;
  bool hurtEntities = false;
  int fallDamageMax = 40;
  float fallDamagePerDistance = 0;
  std::optional<nbt::Tag> blockData;
  Pos startPos;
};

} // namespace tuff
