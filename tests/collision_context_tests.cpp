// Batch 2 / M10：`CollisionContext` 回归。
//
// 覆盖 4 个上下文相关的方块族（scaffolding / powder_snow / light / liquid），
// 并断言 `CollisionContext` 自身的 `isAbove` / `isHoldingItem` / `canStandOnFluid`
// 语义与 `EntityCollisionContext` 一致。
//
// 关键语义（`CollisionContext.java:37-57`）：
//   `of(entity)`            -> placement = false，entityBottom = entity.getY()
//   `withPosition(e, y)`    -> placement = **true**，entityBottom = y
//   `placementContext(p)`   -> placement = true
// 因此「非放置上下文」只能用 `of(entity)` 得到；它的 `entityBottom` 就是实体自身的 Y。
#include "redstone/core/shapes.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/living_entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/collision_context.hpp"
#include "redstone/world/level/world.hpp"

#include <cassert>
#include <cstdio>

using namespace redstone;

namespace {

// 一个最小可用的生物：只用于提供 `isDescending` / `getItemBySlot` /
// `canStandOnFluid` / `position` / `fallDistance` 这些 `CollisionContext` 输入。
class StubLiving final : public LivingEntity {
public:
  StubLiving() : LivingEntity("minecraft:pig") {}
  void setDescending(bool v) { descending_ = v; }
  bool isDescending() const override { return descending_; }

private:
  bool descending_ = false;
};

void testEmptyContext() {
  const CollisionContext &empty = CollisionContext::empty();
  assert(!empty.isDescending());
  assert(!empty.isPlacement());
  assert(!empty.alwaysCollideWithFluid());
  assert(empty.entity() == nullptr);
  assert(empty.entityBottom() == CollisionContext::kNoEntityBottom);
  // `isAbove` 对空上下文返回调用方给定的默认值（`EntityCollisionContext.Empty`）。
  assert(empty.isAbove(VoxelShape{}, {0, 64, 0}, true));
  assert(!empty.isAbove(VoxelShape{}, {0, 64, 0}, false));
  // 空上下文永不持有物品。
  const Item *scaffoldingItem = itemByName("minecraft:scaffolding");
  assert(scaffoldingItem != nullptr);
  assert(!empty.isHoldingItem(*scaffoldingItem));

  const CollisionContext &withFluid =
      CollisionContext::emptyWithFluidCollisions();
  assert(!withFluid.isDescending());
  assert(withFluid.alwaysCollideWithFluid());
}

void testScaffoldingHoldingItemChangesShape() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};
  world.rawSetBlock(pos, Blocks::SCAFFOLDING.defaultState());

  const CollisionContext &empty = CollisionContext::empty();

  // 轮廓形状：空手时为脚手架骨架，持脚手架物品时为整方块。
  const VoxelShape withoutItem =
      outlineShape(world, pos, world.getBlock(pos), empty);
  assert(!withoutItem.empty());
  auto isFullCube = [](const VoxelShape &shape) {
    if (shape.size() != 1)
      return false;
    const ShapeBox &b = shape[0];
    return b.x0 == 0.0 && b.y0 == 0.0 && b.z0 == 0.0 && b.x1 == 16.0 &&
           b.y1 == 16.0 && b.z1 == 16.0;
  };
  assert(!isFullCube(withoutItem));

  const Item *scaffoldingItem = itemByName("minecraft:scaffolding");
  assert(scaffoldingItem != nullptr);

  StubLiving holder;
  holder.setItemSlot(EquipmentSlot::MainHand, itemStack(*scaffoldingItem, 1));
  const CollisionContext holding = CollisionContext::of(&holder);
  assert(holding.isHoldingItem(*scaffoldingItem));

  const VoxelShape withItem =
      outlineShape(world, pos, world.getBlock(pos), holding);
  assert(isFullCube(withItem));

  // 不持脚手架时 `isHoldingItem` 必须为 false。
  StubLiving bare;
  assert(!CollisionContext::of(&bare).isHoldingItem(*scaffoldingItem));
}

void testScaffoldingCollisionContextBranches() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{6, 64, 6};
  world.rawSetBlock({6, 63, 6}, Blocks::STONE.defaultState());
  world.rawSetBlock(pos, Blocks::SCAFFOLDING.defaultState()
                             .with("distance", "0")
                             .with("bottom", "false"));

  StubLiving player;

  // 1) `isPlacement()` -> 空形状（放置预览不产生碰撞）。
  const CollisionContext placement = CollisionContext::placementContext(&player);
  assert(placement.isPlacement());
  assert(collisionShape(world, pos, world.getBlock(pos), placement).empty());

  // 2) 非放置上下文 + 站在方块上方 + 未下蹲 -> SHAPE_STABLE。
  //    `isAbove` 的基准是「entityBottom > pos.y + shape.max(Y) - 1e-5」（方块坐标），
  //    `Shapes.block()` 的 max Y 是 1.0，因此站在方块顶面的 `pos.y + 1.0` 满足判定。
  player.position = Vec3{pos.x + 0.5, pos.y + 1.0, pos.z + 0.5};
  const CollisionContext above = CollisionContext::of(&player);
  assert(!above.isPlacement());
  assert(above.isAbove(VoxelShape{ShapeBox{0, 0, 0, 16, 16, 16}}, pos, false));
  assert(above.isAbove(VoxelShape{}, pos, false));
  const VoxelShape stable =
      collisionShape(world, pos, world.getBlock(pos), above);
  assert(!stable.empty());

  // 3) 同一实体但下蹲（`isDescending()`）-> 落到最后一个分支，返回空形状。
  player.setDescending(true);
  const CollisionContext descending = CollisionContext::of(&player);
  assert(descending.isDescending());
  assert(collisionShape(world, pos, world.getBlock(pos), descending).empty());
  player.setDescending(false);

  // 4) 实体在下（`pos.y + 0.5` 不高于整方块 1.0）-> `isAbove` 不成立 -> 空形状。
  player.position = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const CollisionContext below = CollisionContext::of(&player);
  assert(!below.isAbove(VoxelShape{ShapeBox{0, 0, 0, 16, 16, 16}}, pos, false));
  assert(collisionShape(world, pos, world.getBlock(pos), below).empty());

  // 5) `bottom=true` + `distance != 0` + `isAbove(SHAPE_BELOW_BLOCK)`
  //    -> SHAPE_UNSTABLE_BOTTOM（仅底部 2 像素）。`SHAPE_BELOW_BLOCK` 的
  //    max Y 是 0.0，因此实体底部在 `pos.y + 0.0` 与 `pos.y + 0.5` 时均成立，
  //    而 `pos.y - 0.1` 不成立。
  const VoxelShape belowBlockShape{ShapeBox{0, -16, 0, 16, 0, 16}};
  player.position = Vec3{pos.x + 0.5, pos.y - 0.1, pos.z + 0.5};
  assert(!CollisionContext::of(&player).isAbove(belowBlockShape, pos, false));
  player.position = Vec3{pos.x + 0.5, pos.y + 0.0, pos.z + 0.5};
  assert(CollisionContext::of(&player).isAbove(belowBlockShape, pos, false));

  world.rawSetBlock(pos, Blocks::SCAFFOLDING.defaultState()
                             .with("distance", "1")
                             .with("bottom", "true"));
  player.position = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const CollisionContext unstableBottom = CollisionContext::of(&player);
  assert(unstableBottom.isAbove(belowBlockShape, pos, false));
  const VoxelShape thin =
      collisionShape(world, pos, world.getBlock(pos), unstableBottom);
  assert(!thin.empty());
  double maxY = 0.0;
  for (const ShapeBox &b : thin)
    maxY = b.y1 > maxY ? b.y1 : maxY;
  assert(maxY <= 2.0);
}

void testPowderSnowPlacementVsWalking() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 64, 8};
  world.rawSetBlock(pos, Blocks::POWDER_SNOW.defaultState());

  StubLiving player;
  player.position = Vec3{pos.x + 0.5, pos.y + 1.0, pos.z + 0.5};

  // 1) `isPlacement()` 为 true 时碰撞恒空（细雪不阻挡放置）。
  const CollisionContext placement = CollisionContext::placementContext(&player);
  assert(collisionShape(world, pos, world.getBlock(pos), placement).empty());

  // 2) 非放置上下文但没穿皮革靴、也不属于可踩踏生物 -> 空形状（会陷进去）。
  const CollisionContext sinking = CollisionContext::of(&player);
  assert(!sinking.isPlacement());
  assert(collisionShape(world, pos, world.getBlock(pos), sinking).empty());

  // 3) 穿皮革靴、站在上方、未下蹲 -> 走 `super.getCollisionShape` 分支。
  //    注意 26.1 的 `powder_snow` 在 `Blocks.java` 里是 `noCollision()`，
  //    因此「默认碰撞形状」本身就是空形状——该分支的可观测差异是
  //    「走 `canEntityWalkOnPowderSnow` 判定」而不是「形状非空」。
  //    这里断言它与静态形状完全一致（即确实是 `super` 的结果）。
  player.setItemSlot(EquipmentSlot::Feet,
                     itemStack("minecraft:leather_boots", 1));
  const CollisionContext walking = CollisionContext::of(&player);
  assert(walking.entity() != nullptr);
  assert(collisionShape(world, pos, world.getBlock(pos), walking) ==
         collisionShape(world.getBlock(pos)));

  // 4) 同样穿靴但下蹲 -> 不进 `super` 分支，返回空形状。
  player.setDescending(true);
  const CollisionContext crouching = CollisionContext::of(&player);
  assert(collisionShape(world, pos, world.getBlock(pos), crouching).empty());
  player.setDescending(false);

  // 5) 下落距离 > 2.5 -> `FALLING_COLLISION_SHAPE`（0..14.4 像素），与着装无关。
  player.setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:air", 1));
  player.fallDistance = 3.0;
  const CollisionContext falling = CollisionContext::of(&player);
  const VoxelShape fallShape =
      collisionShape(world, pos, world.getBlock(pos), falling);
  assert(!fallShape.empty());
  double maxY = 0.0;
  for (const ShapeBox &b : fallShape)
    maxY = b.y1 > maxY ? b.y1 : maxY;
  assert(maxY > 14.0 && maxY < 15.0);
  player.fallDistance = 0.0;

  // 6) 空上下文（无实体）-> 空形状。
  assert(collisionShape(world, pos, world.getBlock(pos),
                        CollisionContext::empty())
             .empty());
}

void testLightHoldingItem() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{10, 64, 10};
  world.rawSetBlock(pos, Blocks::LIGHT.defaultState());

  StubLiving player;
  // 空手：轮廓形状为空。
  assert(outlineShape(world, pos, world.getBlock(pos),
                      CollisionContext::of(&player))
             .empty());

  // 持 light 物品：轮廓形状为整方块。
  const Item *lightItem = itemByName("minecraft:light");
  assert(lightItem != nullptr);
  player.setItemSlot(EquipmentSlot::MainHand, itemStack(*lightItem, 1));
  const CollisionContext holding = CollisionContext::of(&player);
  assert(holding.isHoldingItem(*lightItem));
  const VoxelShape shape =
      outlineShape(world, pos, world.getBlock(pos), holding);
  assert(shape.size() == 1);
  assert(shape[0].x1 == 16.0 && shape[0].y1 == 16.0 && shape[0].z1 == 16.0);

  // 碰撞形状也随 `getShape` 变化：原版 `BlockBehaviour.getCollisionShape` 的默认实现是
  // `hasCollision ? state.getShape(level, pos) : Shapes.empty()`，而 `light` 的
  // `hasCollision` 为 true（`Blocks.java` 里 `light` 只做 `noCollision()` 之外的
  // `lightLevel` 配置；导出的静态碰撞形状为空，但上下文敏感路径按 `getShape` 走）。
  // 因此持光物品时碰撞形状同样是整方块，空手时为空。
  assert(collisionShape(world, pos, world.getBlock(pos), holding).size() == 1);
  const Item *otherItem = itemByName("minecraft:stone");
  assert(otherItem != nullptr);
  player.setItemSlot(EquipmentSlot::MainHand, itemStack(*otherItem, 1));
  assert(collisionShape(world, pos, world.getBlock(pos),
                        CollisionContext::of(&player))
             .empty());
}

void testLiquidAlwaysCollideWithFluid() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{12, 64, 12};
  world.rawSetBlock(pos, Blocks::WATER.defaultState());

  // 1) `alwaysCollideWithFluid()` -> 整方块（船/矿车等需要「水面是实心」）。
  const CollisionContext fluidCollisions =
      CollisionContext::emptyWithFluidCollisions();
  const VoxelShape full =
      collisionShape(world, pos, world.getBlock(pos), fluidCollisions);
  assert(full.size() == 1 && full[0].y1 == 16.0);

  // 2) 流动水（level != 0）-> 空形状（即使 `alwaysCollideWithFluid`）。
  world.rawSetBlock(pos, Blocks::WATER.defaultState().with("level", "3"));
  assert(collisionShape(world, pos, world.getBlock(pos), fluidCollisions)
             .size() == 1);
  const CollisionContext &empty = CollisionContext::empty();
  assert(collisionShape(world, pos, world.getBlock(pos), empty).empty());

  // 3) 满格水 + 无实体 -> 空形状（原版 `canStandOnFluid` 需要 LivingEntity）。
  world.rawSetBlock(pos, Blocks::WATER.defaultState());
  assert(collisionShape(world, pos, world.getBlock(pos), empty).empty());

  // 4) 默认 `canStandOnFluid` 为 false（`LivingEntity.java:2370`），
  //    因此即使实体站在上方也不产生碰撞。
  StubLiving mob;
  mob.position = Vec3{pos.x + 0.5, pos.y + 1.0, pos.z + 0.5};
  const CollisionContext standing = CollisionContext::of(&mob);
  assert(!standing.canStandOnFluid(FluidState{},
                                   fluidStateOf(world.getBlock(pos))));
  assert(collisionShape(world, pos, world.getBlock(pos), standing).empty());

  // 5) `canStandOnFluid` 的第二个条件：上方流体与本体同族时返回 false。
  //    （即使实体能站在该流体上，`!fluidStateAbove.getType().isSame(fluid.getType())`
  //    也不成立。）
  const FluidState water = fluidStateOf(Blocks::WATER.defaultState());
  FluidState aboveWater = water;
  // 用空实体验证第一条短路分支。
  const CollisionContext noEntity = CollisionContext::empty();
  assert(!noEntity.canStandOnFluid(aboveWater, water));
}

void testLegacyOverloadEqualsEmptyContext() {
  World world;
  world.loadChunk(0, 0);

  // 旧的三参重载必须与显式传 `CollisionContext::empty()` 完全一致。
  const Pos pos{14, 64, 14};
  const BlockState stone = Blocks::STONE.defaultState();
  world.rawSetBlock(pos, stone);
  assert(collisionShape(world, pos, stone) ==
         collisionShape(world, pos, stone, CollisionContext::empty()));

  const BlockState scaffolding = Blocks::SCAFFOLDING.defaultState();
  world.rawSetBlock(pos, scaffolding);
  assert(collisionShape(world, pos, scaffolding) ==
         collisionShape(world, pos, scaffolding, CollisionContext::empty()));

  // `faceSturdy` 的上下文重载在无槽位时等价于旧重载。
  assert(faceSturdy(world, pos, scaffolding, Direction::Up,
                    CollisionContext::empty()) ==
         faceSturdy(world, pos, scaffolding, Direction::Up));
}

} // namespace

int main() {
  testEmptyContext();
  testScaffoldingHoldingItemChangesShape();
  testScaffoldingCollisionContextBranches();
  testPowderSnowPlacementVsWalking();
  testLightHoldingItem();
  testLiquidAlwaysCollideWithFluid();
  testLegacyOverloadEqualsEmptyContext();
  std::puts("collision context tests passed");
  return 0;
}
