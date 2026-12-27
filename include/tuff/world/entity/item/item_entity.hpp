#pragma once
/// @file item_entity.hpp
/// @brief 定义掉落物实体 `ItemEntity`（`minecraft:item`）及存储恢复标签 `RestoreFromStorageTag`。

namespace tuff {

/// 标记"从存档/托管存储恢复"的构造路径：不消耗 World 随机源。
struct RestoreFromStorageTag {};

/// 掉落物实体（`minecraft:item`），实现物品物理、合并堆叠、拾取冷却与熔岩/虚空销毁语义。
class ItemEntity : public Entity {
public:
  static constexpr std::uint8_t kDataItemId = 8;

  ItemEntity(World &world, Vec3 pos, ItemStack stack);
  ItemEntity(World &world, Vec3 pos, ItemStack stack, Vec3 motion);
  // 恢复路径：yaw/pitch 随后由记录覆盖、bobOffs 仅客户端视觉，因此不掷随机数，
  // 与 PrimedTnt 的恢复构造保持同一契约——区块加载不得扰动 World 随机序列。
  ItemEntity(World &world, Vec3 pos, ItemStack stack, Vec3 motion,
             RestoreFromStorageTag restore);
  void tick(World &world) override;
  bool fireImmune() const override;
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  bool ignoreExplosion(World &world, ExplosionInteraction interaction,
                       const Entity *indirectSource) const override;
  void playerTouch(World &world, ServerPlayer &player) override;
  void setThrower(const Entity *e) {
    thrower = e ? std::optional<EntityUuid>{e->uuid} : std::nullopt;
  }
  void setTarget(std::optional<EntityUuid> target) { owner = target; }
  bool isItemEntity() const override { return true; }
  void afterTeleport(World &world) { mergeWithNeighbours(world); }
  void notifyPickup(World &world, LivingEntity &collector) const;
  bool canSerialize() const override { return true; }
  MovementEmission getMovementEmission() const override {
    return MovementEmission::None;
  }
  bool dampensVibrations() const override;
  double getBlockPosBelowOffset() const override { return 0.999999; }
  Pos getBlockPosBelowThatAffectsMyMovement(World &world) const override {
    return getOnPos(world, 0.999999f);
  }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

  ItemStack item;
  int age = 0;
  int pickupDelay = 0;
  int health = 5;
  float bobOffs = 0;
  std::optional<EntityUuid> thrower;
  std::optional<EntityUuid> owner;

private:
  void setFluidMovement(double multiplier);
  bool isMergable() const;
  void mergeWithNeighbours(World &world);
  void tryToMerge(World &world, ItemEntity &other);
};

} // namespace tuff
