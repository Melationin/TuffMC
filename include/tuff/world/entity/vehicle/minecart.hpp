#pragma once
/// @file minecart.hpp
/// @brief 定义矿车实体体系（`Minecart`、`AbstractMinecartContainer`、`MinecartChest`、`MinecartHopper`、`MinecartTNT`、`MinecartFurnace`）。

#include "tuff/world/entity/vehicle/vehicle.hpp"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tuff {

/// 矿车基类（`minecraft:minecart`），实现原版铁轨吸附、沿轨分段步进（含新/旧矿车行为）及对生物的拾取/碰撞。
class Minecart : public VehicleEntity {
public:
  static constexpr std::uint8_t kDataCustomDisplayBlockId = 11;
  static constexpr std::uint8_t kDataDisplayOffsetId = 12;

  explicit Minecart(World &world, Vec3 pos,
                    std::string typeName = "minecraft:minecart");
  void tick(World &world) override;
  using Entity::move;
  void move(World &world, MoverType moverType, Vec3 movement) override;
  using Entity::applyEffectsFromBlocks;
  void applyEffectsFromBlocks(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  bool isOnRails() const override { return onRails; }
  bool isPushable() const override { return true; }
  bool isPickable() const override { return !isRemoved(); }
  bool canBeCollidedWith() const override { return true; }
  bool isMinecart() const override { return true; }
  bool canSerialize() const override { return true; }
  bool interact(World &world, ServerPlayer &player) override;
  // 矿车不仅碰撞硬碰撞体，还能碰撞 `isPushable()` 生物；返回 `true` 以告知 `World` 空间查询额外并入 `Pushable` 位平面。
  bool hasCustomEntityCollision() const override { return true; }
  bool canCollideWith(const Entity &other) const override {
    return (other.canBeCollidedWith() || other.isPushable()) &&
           !isPassengerOfSameVehicle(other);
  }
  using Entity::push;
  void push(Entity &entity) override;
  virtual bool isRideable() const { return true; }
  virtual bool isFurnace() const { return false; }
  float getBlockSpeedFactor(World &world) const override;
  Vec3 getPassengerAttachmentPoint(const Entity &passenger,
                                   EntityDimensions dims,
                                   float scale) const override;
  Vec3 getDismountLocationForPassenger(World &world,
                                       LivingEntity &passenger) const override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

  bool onRails = false;
  bool flipped = false;
  bool isFirstTick() const noexcept { return firstTick_; }
  void restoreFirstTick(bool value) noexcept { firstTick_ = value; }
  double rotationOffset = 0;
  Vec3 pendingRiderInput{};
  std::optional<BlockState> customDisplayBlock;
  int displayOffset = 6;

protected:
  virtual double maxSpeed(World &world) const;
  virtual Vec3 naturalSlowdown(World &world, Vec3 movement);
  virtual void activateMinecart(World &world, Pos pos, bool powered);
  virtual void makeStepAlongTrack(World &world, Pos pos, RailShape shape,
                                  double &movementLeft);
  virtual BlockState defaultDisplayBlock() const { return airState(); }
  std::string dropItemId() const override { return "minecraft:minecart"; }

private:
  void applyMinecartGravity(World &world);
  void tickOldBehavior(World &world);
  void tickNewBehavior(World &world);
  void adjustToRails(World &world, Pos targetBlockPos,
                     const BlockState &currentState);
  void setNewBehaviorRotation(float yRot, float xRot);
  double stepAlongTrackNew(World &world, Pos pos, RailShape shape,
                           double movementLeft);
  bool pushAndPickupEntitiesNew(World &world);
  bool pickupEntitiesNew(World &world, const Aabb &hitbox);
  bool pushEntitiesNew(World &world, const Aabb &hitbox);
  void comeOffTrack(World &world);
  void pushAndPickupEntities(World &world);
  Pos currentBlockPosOrRailBelow(World &world) const;
};

/// 带物品栏的矿车抽象基类，负责根据容器填充度计算阻力并实现破坏时清空掉落物。
class AbstractMinecartContainer : public Minecart, public ContainerEntity {
public:
  AbstractMinecartContainer(World &world, Vec3 pos, std::string typeName,
                            int size);
  int containerSize() const override { return static_cast<int>(items_.size()); }
  const ItemStack &getContainerItem(int slot) const override;
  void setContainerItem(int slot, ItemStack stack) override;
  ItemStack removeContainerItem(int slot, int count) override;
  void setContainerChanged(World &world) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

  bool isRideable() const override { return false; }
  bool hasPendingLootTable() const;
  void kill(World &world) override;

protected:
  Vec3 naturalSlowdown(World &world, Vec3 movement) override;
  void onDestroyDrop(World &world) override;
  void dropCargo(World &world);
  std::vector<ItemStack> items_;
};

/// 箱子矿车（`minecraft:chest_minecart`），提供 27 格存储空间并可触发探测铁轨比较器输出。
class MinecartChest final : public AbstractMinecartContainer {
public:
  MinecartChest(World &world, Vec3 pos);

protected:
  BlockState defaultDisplayBlock() const override {
    return defaultState("chest");
  }
  std::string dropItemId() const override { return "minecraft:chest_minecart"; }
};

/// 漏斗矿车（`minecraft:hopper_minecart`），受激活铁轨开关控制（`enabled`），
/// 在沿铁轨推进子步与每刻结束时均会尝试从上方容器或附近掉落物吸取物品。
class MinecartHopper final : public AbstractMinecartContainer {
public:
  MinecartHopper(World &world, Vec3 pos);
  void tick(World &world) override;
  bool isRideable() const override { return false; }
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

  bool enabled = true;

protected:
  void activateMinecart(World &world, Pos pos, bool powered) override;
  void makeStepAlongTrack(World &world, Pos pos, RailShape shape,
                          double &movementLeft) override;
  BlockState defaultDisplayBlock() const override {
    return defaultState("hopper");
  }
  std::string dropItemId() const override {
    return "minecraft:hopper_minecart";
  }

private:
  void tryConsumeItems(World &world);
  bool suckInItems(World &world);
  /// 本刻内是否已成功吸入过物品：由于 `makeStepAlongTrack` 每次铁轨子步与 `tick` 末尾都会调用
  /// `tryConsumeItems`，该标志确保漏斗矿车在同一游戏刻内最多完成一次吸取，防止高速多子步重复吞物。
  bool consumedItemThisFrame_ = false;
};

/// TNT 矿车（`minecraft:tnt_minecart`），支持激活铁轨引爆（`fuse` 80 刻）以及高速撞击/摔落瞬爆。
class MinecartTNT final : public Minecart {
public:
  MinecartTNT(World &world, Vec3 pos);
  ~MinecartTNT() override;
  void tick(World &world) override;
  bool isRideable() const override { return false; }
  bool hurt(World &world, DamageKind kind, float amount) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override;
  bool causeFallDamage(World &world, double fallDistance,
                       float damageMultiplier, DamageKind kind) override;
  float getBlockExplosionResistance(const World &world, Pos pos,
                                    const BlockState &state,
                                    const FluidState &fluid,
                                    float resistance) const override;
  bool shouldBlockExplode(const World &world, Pos pos, const BlockState &state,
                          float power) const override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;
  void primeFuse();
  void primeFuse(World &world);
  void primeFuse(World &world, const DamageSource *source);
  bool isPrimed() const noexcept { return fuse > -1; }
  const DamageSource *ignitionSource() const noexcept {
    return ignitionSource_.get();
  }

  int fuse = -1;
  float explosionPowerBase = 4.0f;
  float explosionSpeedFactor = 1.0f;

protected:
  void activateMinecart(World &world, Pos pos, bool powered) override;
  BlockState defaultDisplayBlock() const override {
    return defaultState("tnt");
  }
  std::string dropItemId() const override { return "minecraft:tnt_minecart"; }

private:
  void explode(World &world, double speedSqr,
               const DamageSource *overrideSource = nullptr);
  // Owns the causing entity referenced by ignitionSource_.
  std::shared_ptr<Entity> ignitionCausingEntity_;
  std::unique_ptr<DamageSource> ignitionSource_;
};

/// 动力矿车（`minecraft:furnace_minecart`），消耗燃料（`fuel`）并沿 `pushForce` 方向持续推动列车。
class MinecartFurnace final : public Minecart {
public:
  static constexpr std::uint8_t kDataFuelId = 13;

  MinecartFurnace(World &world, Vec3 pos);
  bool isRideable() const override { return false; }
  bool isFurnace() const override { return true; }
  void tick(World &world) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;
  bool addFuel(Vec3 interactingPos, const std::string &itemId);

  int fuel = 0;
  Vec3 pushForce{};

protected:
  double maxSpeed(World &world) const override;
  Vec3 naturalSlowdown(World &world, Vec3 movement) override;
  BlockState defaultDisplayBlock() const override {
    return defaultState("furnace");
  }
  std::string dropItemId() const override {
    return "minecraft:furnace_minecart";
  }
};

/// 命令方块矿车（`minecraft:command_block_minecart`），对应原版 26.1 `MinecartCommandBlock.java`。
/// 支持 `BaseCommandBlock` 持久状态、激活铁轨 4 刻冷却触发与探测铁轨比较器 `SuccessCount` 输出。
class MinecartCommandBlock final : public Minecart {
public:
  static constexpr std::uint8_t kDataCommandNameId = 13;
  static constexpr std::uint8_t kDataLastOutputId = 14;
  static constexpr int kActivationDelay = 4;

  MinecartCommandBlock(World &world, Vec3 pos);

  std::string command;
  int successCount = 0;
  std::optional<nbt::Tag> customName;
  bool trackOutput = true;
  std::optional<nbt::Tag> lastOutput;
  bool updateLastExecution = true;
  std::int64_t lastExecution = -1;

  bool performCommand(World &world);
  bool isRideable() const override { return false; }
  bool interact(World &, ServerPlayer &) override { return false; }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

protected:
  void onSyncedDataUpdated(std::uint8_t id) override;
  void activateMinecart(World &world, Pos pos, bool powered) override;
  BlockState defaultDisplayBlock() const override {
    return Blocks::COMMAND_BLOCK.defaultState();
  }
  std::string dropItemId() const override { return "minecraft:minecart"; }

private:
  int lastActivated_ = 0;
};

/// 刷怪笼矿车（`minecraft:spawner_minecart`），对应原版 26.1 `MinecartSpawner.java` 与 `BaseSpawner.java`。
class MinecartSpawnerEntity final : public Minecart {
public:
  static constexpr std::int16_t kDefaultSpawnDelay = 20;
  static constexpr std::int16_t kDefaultMinSpawnDelay = 200;
  static constexpr std::int16_t kDefaultMaxSpawnDelay = 800;
  static constexpr std::int16_t kDefaultSpawnCount = 4;
  static constexpr std::int16_t kDefaultMaxNearbyEntities = 6;
  static constexpr std::int16_t kDefaultRequiredPlayerRange = 16;
  static constexpr std::int16_t kDefaultSpawnRange = 4;

  MinecartSpawnerEntity(World &world, Vec3 pos);

  std::int16_t spawnDelay = kDefaultSpawnDelay;
  std::int16_t minSpawnDelay = kDefaultMinSpawnDelay;
  std::int16_t maxSpawnDelay = kDefaultMaxSpawnDelay;
  std::int16_t spawnCount = kDefaultSpawnCount;
  std::int16_t maxNearbyEntities = kDefaultMaxNearbyEntities;
  std::int16_t requiredPlayerRange = kDefaultRequiredPlayerRange;
  std::int16_t spawnRange = kDefaultSpawnRange;
  std::optional<nbt::Tag> spawnData;
  std::optional<nbt::Tag> spawnPotentials;

  void setEntityId(std::string_view entityId);
  std::string entityId() const;

  void tick(World &world) override;
  bool isRideable() const override { return false; }
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

protected:
  BlockState defaultDisplayBlock() const override {
    return defaultState("spawner");
  }
  std::string dropItemId() const override { return "minecraft:minecart"; }

private:
  void tickSpawner(World &world);
  void resetDelay(World &world);
};

} // namespace tuff
