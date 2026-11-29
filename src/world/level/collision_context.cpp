// `CollisionContext` / `EntityCollisionContext` 的实现。
//
// 对照源码：`net/minecraft/world/phys/shapes/CollisionContext.java` 与
// `EntityCollisionContext.java`（26.1）。
#include "redstone/world/level/collision_context.hpp"

#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/living_entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_stack.hpp"

#include <algorithm>
#include <limits>

namespace redstone {
namespace {

// 对应原版 `LivingEntity.getMainHandItem()`；非生物实体持空栈，对应
// `entity instanceof LivingEntity ? livingEntity.getMainHandItem() : ItemStack.EMPTY`。
const Item *mainHandItemOf(const Entity *entity) {
  const auto *living = dynamic_cast<const LivingEntity *>(entity);
  if (living == nullptr)
    return nullptr;
  return living->getItemBySlot(EquipmentSlot::MainHand).item();
}

// 对应 `VoxelShape.max(Axis.Y)`：取形状在 Y 轴上的最大值（转换为方块单位 0..1）。
// 空形状在原版里返回 `-Infinity`。
double shapeMaxY(const VoxelShape &shape) {
  if (shape.empty())
    return -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  for (const ShapeBox &box : shape)
    maxY = std::max(maxY, box.y1);
  return maxY / 16.0;
}

} // namespace

const CollisionContext &CollisionContext::empty() {
  // 对应 `EntityCollisionContext.Empty.WITHOUT_FLUID_COLLISIONS`。
  static const CollisionContext context(false, false, kNoEntityBottom, nullptr,
                                        false, nullptr);
  return context;
}

const CollisionContext &CollisionContext::emptyWithFluidCollisions() {
  // 对应 `EntityCollisionContext.Empty.WITH_FLUID_COLLISIONS`。
  static const CollisionContext context(false, false, kNoEntityBottom, nullptr,
                                        true, nullptr);
  return context;
}

CollisionContext CollisionContext::of(const Entity *entity) {
  // `CollisionContext.java:24-31`：矿车的 `MinecartCollisionContext` 分支尚未建模，
  // 当前统一走 `EntityCollisionContext(entity, false, false)`。
  // TODO(Batch 8+)：`AbstractMinecart.useExperimentalMovement(level)` 成立时
  // 需要 `MinecartCollisionContext`（`MinecartCollisionContext.java`）。
  return of(entity, false);
}

CollisionContext CollisionContext::of(const Entity *entity,
                                      bool alwaysCollideWithFluid) {
  // 对应 `EntityCollisionContext(Entity, boolean, boolean)` 这个 @Deprecated 构造器
  //（`EntityCollisionContext.java:39-49`）。
  if (entity == nullptr)
    return alwaysCollideWithFluid ? emptyWithFluidCollisions() : empty();
  return CollisionContext(entity->isDescending(), false, entity->position.y,
                          mainHandItemOf(entity), alwaysCollideWithFluid,
                          entity);
}

CollisionContext CollisionContext::withPosition(const Entity *entity,
                                                double position) {
  // 对应 `CollisionContext.withPosition(Entity, double)`
  //（`CollisionContext.java:48-57`）：`entityBottom = position`。
  const bool descending = entity != nullptr && entity->isDescending();
  return CollisionContext(descending, true, position, mainHandItemOf(entity),
                          false, entity);
}

CollisionContext CollisionContext::placementContext(const Entity *player) {
  // 对应 `CollisionContext.placementContext(Player)`
  //（`CollisionContext.java:37-46`）：`placement = true`、`descending = isDescending()`、
  // `entityBottom = player.getY()`、持主手物品。
  return CollisionContext(player != nullptr && player->isDescending(), true,
                          player != nullptr ? player->position.y
                                            : kNoEntityBottom,
                          mainHandItemOf(player), false, player);
}

bool CollisionContext::isHoldingItem(const Item &item) const {
  // 对应 `EntityCollisionContext.isHoldingItem`：`heldItem.is(item)`。
  // 空上下文与空手都返回 false。
  return heldItem_ != nullptr && heldItem_ == &item;
}

bool CollisionContext::canStandOnFluid(const FluidState &fluidStateAbove,
                                       const FluidState &fluid) const {
  // 对应 `EntityCollisionContext.java:61-66`。
  //
  // `LivingEntity.canStandOnFluid` 在 26.1 定义在 `LivingEntity` 上
  //（`LivingEntity.java:2370`，默认 false；`Strider.java:174` 覆写为「岩浆可站」）。
  // 本引擎把它放在 `Mob` 上（`mob.hpp:411`）；所有可立足的 `LivingEntity`
  // 都是 `Mob`，因此这里按 `Mob` 查询，并在 `canSurviveStandOnFluid` 注释里
  // 记录了这处宿主类差异。
  const auto *mob = dynamic_cast<const Mob *>(entity_);
  if (mob == nullptr)
    return false;
  return mob->canStandOnFluid(fluid) &&
         !fluidStateAbove.getType().isSame(fluid.getType());
}

bool CollisionContext::isAbove(const VoxelShape &shape, Pos pos,
                               bool defaultValue) const {
  // 对应 `EntityCollisionContext.Empty.isAbove`：空上下文返回 `defaultValue`
  //（`EntityCollisionContext.java:101-104`）。
  if (entity_ == nullptr)
    return defaultValue;
  // `entityBottom > pos.getY() + shape.max(Axis.Y) - 1.0E-5F`
  // `ShapeBox` 内部以像素（0..16）存储，而 `shapeMaxY` 已将其换算为方块坐标（0..1），
  // 与原版 `VoxelShape.max(Axis.Y)` 语义一致。
  return entityBottom_ >
         static_cast<double>(pos.y) + shapeMaxY(shape) - 1.0e-5;
}

} // namespace redstone
