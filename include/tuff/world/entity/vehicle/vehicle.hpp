#pragma once
/// @file vehicle.hpp
/// @brief 定义载具共同基类 `VehicleEntity` 与容器载具接口 `ContainerEntity`。

namespace tuff {

// 为箱子矿车（`MinecartChest`）、漏斗矿车（`MinecartHopper`）和运输船（`ChestBoat`）提供统一的容器混入接口，
// 使漏斗方块与探测铁轨比较器能够以统一方式读写所有容器载具；将其独立为无 `Entity` 基类的纯接口，
// 是为了同时被 `Minecart` 分支与 `AbstractBoat` 分支安全多继承而避免菱形继承问题。
class ContainerEntity {
public:
  virtual ~ContainerEntity() = default;
  virtual int containerSize() const = 0;
  virtual const ItemStack &getContainerItem(int slot) const = 0;
  virtual void setContainerItem(int slot, ItemStack stack) = 0;
  virtual ItemStack removeContainerItem(int slot, int count) = 0;
  virtual void setContainerChanged(World &world) = 0;
  virtual int comparatorSignal() const;
  virtual bool isContainerEmpty() const;
  virtual bool isContainerFull() const;
  virtual ItemStack addItemToContainer(World &world, ItemStack stack);
};

/// 矿车与船只的共同载具基类，统一处理受击摇晃计时、累计伤害衰减以及破坏时的物品掉落（`dropItemId`）。
class VehicleEntity : public Entity {
public:
  static constexpr std::uint8_t kDataHurtId = 8;
  static constexpr std::uint8_t kDataHurtDirId = 9;
  static constexpr std::uint8_t kDataDamageId = 10;

  explicit VehicleEntity(std::string typeName);
  bool isVehicleEntity() const noexcept override { return true; }
  void syncDataFields() override;
  bool hurt(World &world, DamageKind kind, float amount) override;
  bool ignoreExplosion(World &world, ExplosionInteraction interaction,
                       const Entity *indirectSource) const override;
  std::string vehicleItemId() const { return dropItemId(); }

  int hurtTime = 0;
  int hurtDir = 1;
  float damage = 0.0f;

protected:
  void tickHurtDecay();
  virtual std::string dropItemId() const = 0;
  virtual void onDestroyDrop(World &world);
};

} // namespace tuff
