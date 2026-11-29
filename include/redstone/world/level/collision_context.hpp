#pragma once
// 对应 26.1 `net/minecraft/world/phys/shapes/CollisionContext` 与
// `EntityCollisionContext`：把「谁在查询碰撞形状」这一上下文从方块回调里显式带出来。
//
// 原版 `BlockBehaviour.BlockStateBase.getCollisionShape(BlockGetter, BlockPos,
// CollisionContext)` 依赖该上下文区分四种方块族（见 `docs/batch2-bonemeal-collision.md`）：
//   `ScaffoldingBlock`   —— `isPlacement` / `isAbove` / `isDescending`
//   `PowderSnowBlock`    —— `isPlacement` / `isAbove` / `isDescending`
//   `LightBlock`         —— `isHoldingItem`（仅影响 `getShape`，碰撞恒空）
//   `LiquidBlock`        —— `alwaysCollideWithFluid` / `isAbove` / `canStandOnFluid`
#include "redstone/world/level/engine_types.hpp"

namespace redstone {
class Entity;
class Item;
class LivingEntity;

// 对应 `CollisionContext.empty()` / `emptyWithFluidCollisions()` 的两种空上下文：
// 无实体、不持物、`isAbove` 返回调用方给定的默认值。
//
// 与 `EntityCollisionContext` 同构：记录 `descending` / `placement` /
// `entityBottom` / `heldItem` / `alwaysCollideWithFluid` / `entity`。
class CollisionContext {
public:
  // 对应 `CollisionContext.empty()`：`EntityCollisionContext.Empty.WITHOUT_FLUID_COLLISIONS`。
  static const CollisionContext &empty();
  // 对应 `CollisionContext.emptyWithFluidCollisions()`：
  // `EntityCollisionContext.Empty.WITH_FLUID_COLLISIONS`。
  static const CollisionContext &emptyWithFluidCollisions();
  // 对应 `CollisionContext.of(Entity)`（`CollisionContext.java:24-31`）。
  // 矿车的 `MinecartCollisionContext` 分支尚未建模（见 docs 的 TODO）。
  static CollisionContext of(const Entity *entity);
  // 对应 `CollisionContext.of(Entity, boolean alwaysCollideWithFluid)`。
  static CollisionContext of(const Entity *entity, bool alwaysCollideWithFluid);
  // 对应 `CollisionContext.withPosition(Entity, double)`：
  // 使用调用方给定的实体底部 Y（`Player.getY()` 或预测落点）。
  static CollisionContext withPosition(const Entity *entity, double position);
  // 对应 `CollisionContext.placementContext(Player)`
  //（`CollisionContext.java:37-46`）：`isPlacement() == true`，持主手物品。
  static CollisionContext placementContext(const Entity *player);

  // 对应 `isDescending()`：`entity.isDescending()`，即 `isShiftKeyDown()`
  //（`Entity.java:2641-2643`）。
  bool isDescending() const { return descending_; }
  // 对应 `isPlacement()`（`CollisionContext.java:71-73` 的默认 false +
  // `EntityCollisionContext.isPlacement`）。
  bool isPlacement() const { return placement_; }
  // 对应 `alwaysCollideWithFluid()`。
  bool alwaysCollideWithFluid() const { return alwaysCollideWithFluid_; }
  // 对应 `isHoldingItem(Item)`：主手物品精确匹配（`ItemStack.is(Item)`）。
  bool isHoldingItem(const Item &item) const;
  // 对应 `canStandOnFluid(FluidState fluidStateAbove, FluidState fluid)`
  //（`EntityCollisionContext.java:61-66`）：
  //   `!entity instanceof LivingEntity ? false
  //    : livingEntity.canStandOnFluid(fluid) && !fluidStateAbove.getType().isSame(fluid.getType())`
  bool canStandOnFluid(const FluidState &fluidStateAbove,
                       const FluidState &fluid) const;
  // 对应 `isAbove(VoxelShape shape, BlockPos pos, boolean defaultValue)`
  //（`EntityCollisionContext.java:78-81`）：
  //   `entityBottom > pos.getY() + shape.max(Axis.Y) - 1.0E-5F`
  // 空上下文返回 `defaultValue`（`EntityCollisionContext.Empty` 的覆写）。
  bool isAbove(const VoxelShape &shape, Pos pos, bool defaultValue) const;

  // 返回承载的实体（可能为 nullptr）；供 `LiquidBlock` 取 `LivingEntity` 分支使用
  // （对应 `EntityCollisionContext.getEntity()`）。
  const Entity *entity() const { return entity_; }
  // 实体底部 Y；空上下文为 `-Double.MAX_VALUE`。
  double entityBottom() const { return entityBottom_; }

private:
  CollisionContext(bool descending, bool placement, double entityBottom,
                   const Item *heldItem, bool alwaysCollideWithFluid,
                   const Entity *entity)
      : descending_(descending), placement_(placement),
        entityBottom_(entityBottom), heldItem_(heldItem),
        alwaysCollideWithFluid_(alwaysCollideWithFluid), entity_(entity) {}

  bool descending_ = false;
  bool placement_ = false;
  double entityBottom_ = kNoEntityBottom;
  const Item *heldItem_ = nullptr;
  bool alwaysCollideWithFluid_ = false;
  const Entity *entity_ = nullptr;

public:
  // 对应原版空上下文的 `-Double.MAX_VALUE`（`EntityCollisionContext.Empty`）。
  static constexpr double kNoEntityBottom = -1.7976931348623157e308;
};

} // namespace redstone
