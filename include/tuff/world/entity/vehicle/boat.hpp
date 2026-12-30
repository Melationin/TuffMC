#pragma once
/// @file boat.hpp
/// @brief 定义船只与竹筏实体体系（`AbstractBoat`、`Boat`、`ChestBoat`、`Raft`、`ChestRaft`）。

#include "tuff/world/entity/vehicle/vehicle.hpp"
#include <optional>
#include <string>
#include <vector>

namespace tuff {

/// 船只抽象基类，管理水上漂浮、水下进水驱离乘客（`bubbleTime` / `outOfControlTicks_`）、冰面滑行与双桨状态。
class AbstractBoat : public VehicleEntity {
public:
  enum class Status {
    InWater,
    UnderWater,
    UnderFlowingWater,
    OnLand,
    InAir
  };

  static constexpr std::uint8_t kDataPaddleLeftId = 11;
  static constexpr std::uint8_t kDataPaddleRightId = 12;
  static constexpr std::uint8_t kDataBubbleTimeId = 13;

  AbstractBoat(World &world, Vec3 pos, std::string typeName,
               std::string dropItem);

  void tick(World &world) override;
  MovementEmission getMovementEmission() const override {
    return MovementEmission::Events;
  }
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool interact(World &world, ServerPlayer &player) override;
  bool isPickable() const override { return !isRemoved(); }
  bool isPushable() const override { return true; }
  bool canBeCollidedWith() const override { return true; }
  using Entity::push;
  void push(Entity &entity) override;
  void checkFallDamage(World &world, double ya, bool onGroundNow) override;
  void onAboveBubbleColumn(World &world, bool dragDown, Pos pos) override;
  void onInsideBubbleColumn(World &world, bool dragDown) override;
  bool canAddPassenger(const Entity &) const override {
    return passengers_.size() < static_cast<std::size_t>(maxPassengers()) &&
           !isEyeInWater();
  }
  bool hasEnoughSpaceFor(const Entity &entity) const {
    return entity.dimensions().width < dimensions().width;
  }
  std::optional<Aabb>
  getFluidInteractionBoxForPassenger(const Entity &passenger) const override;
  std::shared_ptr<Entity> getControllingPassenger() const override;
  void positionRider(Entity &passenger) override;
  void onPassengerTurned(Entity &passenger) override;
  Vec3 getPassengerAttachmentPoint(const Entity &passenger,
                                   EntityDimensions dims,
                                   float scale) const override;
  Vec3 getDismountLocationForPassenger(World &world,
                                       LivingEntity &passenger) const override;
  void setPaddleState(bool left, bool right);
  Status status() const noexcept { return status_; }

  bool inputLeft = false;
  bool inputRight = false;
  bool inputUp = false;
  bool inputDown = false;
  bool paddleLeft = false;
  bool paddleRight = false;
  int bubbleTime = 0;

protected:
  virtual int maxPassengers() const { return 2; }
  /// 单名乘客时的前向偏移：普通船为 `0.0f`，运输船（`ChestBoat` / `ChestRaft`）覆写为 `0.15f`（`AbstractChestBoat.java:43-46`）。
  virtual float singlePassengerXOffset() const { return 0.0f; }
  /// 乘客乘坐高度：木船为 `dims.height / 3.0f`（`Boat.java:14-17` / `ChestBoat.java:14-17`），
  /// 竹筏（`Raft` / `ChestRaft`）覆写为 `dims.height * 0.8888889f`（`Raft.java:14-17` / `ChestRaft.java:14-17`）。
  virtual double rideHeight(EntityDimensions dims) const {
    return static_cast<double>(dims.height / 3.0f);
  }
  std::string dropItemId() const override { return dropItemId_; }
  void clampRotation(Entity &passenger) const;

private:
  Status computeStatus(World &world);
  std::optional<Status> isUnderwater(World &world) const;
  bool checkInWater(World &world);
  double getWaterLevelAbove(World &world) const;
  float getGroundFriction(World &world) const;
  void floatBoat(World &world);
  void controlBoat();
  void tickBubbleColumn();

  std::string dropItemId_;
  Status status_ = Status::InAir;
  Status oldStatus_ = Status::InAir;
  double waterLevel_ = 0.0;
  float landFriction_ = 0.0f;
  float deltaRotation_ = 0.0f;
  float outOfControlTicks_ = 0.0f;
  double lastYd_ = 0.0;
  bool isAboveBubbleColumn_ = false;
  bool bubbleColumnDirectionIsDown_ = false;
};

/// 普通木船（`minecraft:oak_boat` 等木质变体），最多容纳 2 名乘客。
class Boat : public AbstractBoat {
public:
  Boat(World &world, Vec3 pos, std::string typeName = "minecraft:oak_boat",
       std::string dropItem = "minecraft:oak_boat");
};

/// 运输船（`minecraft:oak_chest_boat` 等），兼具 27 格容器与载人能力，因此最大乘客数限制为 1。
class ChestBoat : public AbstractBoat, public ContainerEntity {
public:
  ChestBoat(World &world, Vec3 pos,
            std::string typeName = "minecraft:oak_chest_boat",
            std::string dropItem = "minecraft:oak_chest_boat");
  int containerSize() const override { return 27; }
  const ItemStack &getContainerItem(int slot) const override;
  void setContainerItem(int slot, ItemStack stack) override;
  ItemStack removeContainerItem(int slot, int count) override;
  void setContainerChanged(World &world) override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;
  bool readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                     bool &unsupported,
                                     std::string &error) override;

protected:
  float singlePassengerXOffset() const override { return 0.15f; }
  int maxPassengers() const override { return 1; }
  void onDestroyDrop(World &world) override;

private:
  std::vector<ItemStack> items_;
};

/// 竹筏（`minecraft:bamboo_raft`），通过虚分发覆写乘客乘坐高度（`height * 0.8888889f`）。
class Raft final : public Boat {
public:
  Raft(World &world, Vec3 pos,
       std::string typeName = "minecraft:bamboo_raft",
       std::string dropItem = "minecraft:bamboo_raft");

protected:
  double rideHeight(EntityDimensions dims) const override {
    return static_cast<double>(dims.height * 0.8888889f);
  }
};

/// 运输竹筏（`minecraft:bamboo_chest_raft`），通过虚分发覆写乘客乘坐高度（`height * 0.8888889f`）。
class ChestRaft final : public ChestBoat {
public:
  ChestRaft(World &world, Vec3 pos,
            std::string typeName = "minecraft:bamboo_chest_raft",
            std::string dropItem = "minecraft:bamboo_chest_raft");

protected:
  double rideHeight(EntityDimensions dims) const override {
    return static_cast<double>(dims.height * 0.8888889f);
  }
};

} // namespace tuff
