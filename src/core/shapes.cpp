#include "tuff/core/shapes.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "world/block/block_state_info.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
// ---------------------------------------------------------------------------
// `CollisionContext` 依赖的 26.1 形状常量
// ---------------------------------------------------------------------------
//
// `ScaffoldingBlock.java:31-39` 的四张形状表，逐条照抄（像素单位 0..16）：
//   SHAPE_STABLE          = `Block.column(16, 14, 16)` 并上四个角柱
//                           `rotateHorizontal(Block.box(0,0,0,2,16,2))`
//   SHAPE_UNSTABLE_BOTTOM = `Block.column(16, 0, 2)`
//   SHAPE_UNSTABLE        = SHAPE_STABLE 并上 SHAPE_UNSTABLE_BOTTOM 与
//                           `rotateHorizontal(Block.boxZ(16, 0, 2, 0, 2))`
//   SHAPE_BELOW_BLOCK     = `Shapes.block().move(0, -1, 0)`
const VoxelShape kScaffoldingStable = [] {
  VoxelShape shape;
  shape.emplace_back(0.0, 14.0, 0.0, 16.0, 16.0, 16.0); // column(16, 14, 16)
  shape.emplace_back(0.0, 0.0, 0.0, 2.0, 16.0, 2.0);
  shape.emplace_back(14.0, 0.0, 0.0, 16.0, 16.0, 2.0);
  shape.emplace_back(0.0, 0.0, 14.0, 2.0, 16.0, 16.0);
  shape.emplace_back(14.0, 0.0, 14.0, 16.0, 16.0, 16.0);
  return shape;
}();
const VoxelShape kScaffoldingUnstableBottom = [] {
  VoxelShape shape;
  shape.emplace_back(0.0, 0.0, 0.0, 16.0, 2.0, 16.0); // column(16, 0, 2)
  return shape;
}();
const VoxelShape kScaffoldingUnstable = [] {
  VoxelShape shape = kScaffoldingStable;
  shape.emplace_back(0.0, 0.0, 0.0, 16.0, 2.0, 16.0);
  return shape;
}();
const VoxelShape kScaffoldingBelowBlock = [] {
  VoxelShape shape;
  shape.emplace_back(0.0, -16.0, 0.0, 16.0, 0.0, 16.0);
  return shape;
}();
// `PowderSnowBlock.java:50`：`Shapes.box(0, 0, 0, 1, 0.9F, 1)`。
const VoxelShape kPowderSnowFallingCollision = [] {
  VoxelShape shape;
  shape.emplace_back(0.0, 0.0, 0.0, 16.0, 14.4, 16.0);
  return shape;
}();

// 整方块形状（1x1x1）。本文件后段的 `fullCubeShape()` 在此之前尚不可见，
// 因此这里另立一个同值引用，供 `CollisionContext` 的 `isAbove` 基准使用。
const VoxelShape &unitCubeShape() {
  static const VoxelShape shape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
  return shape;
}

int parseIntStateProp(const BlockState &state, std::string_view key,
                      int fallback) {
  const std::string_view v = state.getView(key);
  if (v.empty())
    return fallback;
  int out = 0;
  for (char c : v) {
    if (c < '0' || c > '9')
      return fallback;
    out = out * 10 + (c - '0');
  }
  return out;
}

// 对应 `PowderSnowBlock.canEntityWalkOnPowderSnow(Entity)`
//（`PowderSnowBlock.java:133-141`）。
bool canEntityWalkOnPowderSnow(const Entity &entity) {
  if (entity.tagBundle().hasTag(entity.typeName(),
                                EntityTypeTag::PowderSnowWalkableMobs)) {
    return true;
  }
  const auto *living = dynamic_cast<const LivingEntity *>(&entity);
  if (living == nullptr)
    return false;
  return living->getItemBySlot(EquipmentSlot::Feet).is(
      "minecraft:leather_boots");
}

// 形状覆写表按方块索引寻址（方块身份等同于 `Block::index()`）。
// `detail::bindBlockShapeBehaviours` 逐方块写入，此后只读。
// A binder in another translation unit may run before this file's initializers.
std::vector<BlockShapeBehaviours> &shapeBindings() {
  static std::vector<BlockShapeBehaviours> bindings;
  return bindings;
}
BlockShapeBehaviours gEmptyBlockShapeBehaviours;
} // namespace

// 形状覆写表的公开查询入口。在 `bindBlockShapeBehaviours` 之前调用会得到全
// `nullptr` 的空表，等价于「该方块没有覆写」。
const BlockShapeBehaviours &blockShapeBehaviours(const Block &block) {
  const std::size_t index = static_cast<std::size_t>(block.index());
  const auto &bindings = shapeBindings();
  if (index < bindings.size())
    return bindings[index];
  return gEmptyBlockShapeBehaviours;
}

namespace detail {
void bindBlockShapeBehaviours(Block &block) {
  const std::size_t index = static_cast<std::size_t>(block.index());
  auto &bindings = shapeBindings();
  if (index >= bindings.size())
    bindings.resize(index + 1);
  BlockShapeBehaviours &b = bindings[index];

  // ---- ScaffoldingBlock（`ScaffoldingBlock.java:140-149`）----
  if (block.is(Blocks::SCAFFOLDING)) {
    markDynamicCollisionStateRange(block.firstState(), block.stateCount());
    b.getCollisionShape = [](World &, Pos pos, const BlockState &state,
                             const CollisionContext &ctx) -> VoxelShape {
      if (ctx.isPlacement())
        return VoxelShape{};
      if (ctx.isAbove(unitCubeShape(), pos, true) && !ctx.isDescending())
        return kScaffoldingStable;
      const int distance = parseIntStateProp(state, "distance", 7);
      if (distance != 0 && state.getView("bottom") == "true" &&
          ctx.isAbove(kScaffoldingBelowBlock, pos, true)) {
        return kScaffoldingUnstableBottom;
      }
      return VoxelShape{};
    };
    // `ScaffoldingBlock.getShape`：持脚手架物品时整方块，否则按 `bottom` 二选一。
    b.getShape = [](World &, Pos, const BlockState &state,
                    const CollisionContext &ctx) -> VoxelShape {
      const Item *scaffoldingItem = itemForBlock(Blocks::SCAFFOLDING);
      if (scaffoldingItem == nullptr ||
          !ctx.isHoldingItem(*scaffoldingItem)) {
        return state.getView("bottom") == "true" ? kScaffoldingUnstable
                                                 : kScaffoldingStable;
      }
      return unitCubeShape();
    };
    return;
  }

  // ---- PowderSnowBlock（`PowderSnowBlock.java:115-131`）----
  if (block.is(Blocks::POWDER_SNOW)) {
    markDynamicCollisionStateRange(block.firstState(), block.stateCount());
    b.getCollisionShape = [](World &, Pos pos, const BlockState &,
                             const CollisionContext &ctx) -> VoxelShape {
      if (!ctx.isPlacement() && ctx.entity() != nullptr) {
        if (ctx.entity()->fallDistance > 2.5)
          return kPowderSnowFallingCollision;
        const bool isFallingBlock =
            ctx.entity()->typeName() == "minecraft:falling_block";
        if (isFallingBlock ||
            (canEntityWalkOnPowderSnow(*ctx.entity()) &&
             ctx.isAbove(unitCubeShape(), pos, false) && !ctx.isDescending())) {
          // `Blocks.java:5855-5864` has `hasCollision = true`; `super.getCollisionShape`
          // returns `state.getShape()` = `Shapes.block()` (`unitCubeShape()`).
          return unitCubeShape();
        }
      }
      return VoxelShape{};
    };
    return;
  }

  // ---- LightBlock（`LightBlock.java:66-69`）----
  if (block.is(Blocks::LIGHT)) {
    b.getShape = [](World &, Pos, const BlockState &,
                    const CollisionContext &ctx) -> VoxelShape {
      const Item *lightItem = itemByName("minecraft:light");
      return (lightItem != nullptr && ctx.isHoldingItem(*lightItem))
                 ? unitCubeShape()
                 : VoxelShape{};
    };
    return;
  }

  // ---- LiquidBlock（`LiquidBlock.java:79-93`）----
  if (block.isLiquid()) {
    markDynamicCollisionStateRange(block.firstState(), block.stateCount());
    b.getCollisionShape = [](World &world, Pos pos, const BlockState &state,
                             const CollisionContext &ctx) -> VoxelShape {
      if (ctx.alwaysCollideWithFluid())
        return unitCubeShape();
      if (parseIntStateProp(state, "level", 0) != 0)
        return VoxelShape{};
      const auto *mob = dynamic_cast<const Mob *>(ctx.entity());
      if (mob == nullptr)
        return VoxelShape{};
      const VoxelShape liquidShape = mob->getLiquidCollisionShape();
      const FluidState aboveFluid =
          fluidStateOf(world.getBlock(pos.relative(Direction::Up)));
      if (ctx.isAbove(liquidShape, pos, true) &&
          ctx.canStandOnFluid(aboveFluid, fluidStateOf(state))) {
        return liquidShape;
      }
      return VoxelShape{};
    };
    return;
  }

  // ---- ShulkerBoxBlock（`ShulkerBoxBlock.java:144-155`）----
  if (block.isShulkerBox()) {
    markDynamicCollisionStateRange(block.firstState(), block.stateCount());
    b.getShape = [](World &world, Pos pos, const BlockState &state,
                    const CollisionContext &) -> VoxelShape {
      return shulkerBoxCollisionShape(world, pos, state);
    };
    b.getCollisionShape = [](World &world, Pos pos, const BlockState &state,
                             const CollisionContext &) -> VoxelShape {
      return shulkerBoxCollisionShape(world, pos, state);
    };
    return;
  }
}
} // namespace detail
namespace {
const VoxelShape &fullCubeShape() {
  static const VoxelShape shape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
  return shape;
}
VoxelShape movingPistonCollisionShape(World &w, Pos p) {
  return movingPistonCollisionShapeT(w, p);
}
} // namespace

VoxelShape collisionShape(World &w, Pos p, const BlockState &s) {
  return collisionShape(w, p, s, CollisionContext::empty());
}

// 对应 `BlockBehaviour.BlockStateBase.getCollisionShape(BlockGetter, BlockPos,
// CollisionContext)`：依次尝试 `getCollisionShape` -> `getShape` -> 静态形状，
// 等价于原版 `hasCollision ? state.getShape(level, pos) : Shapes.empty()`
//（本引擎的 `noCollision()` 已落进静态空形状）。
VoxelShape collisionShape(World &w, Pos p, const BlockState &s,
                          const CollisionContext &context) {
  if (s.is(Blocks::MOVING_PISTON))
    return movingPistonCollisionShape(w, p);
  const BlockShapeBehaviours &b = blockShapeBehaviours(s.block());
  if (b.getCollisionShape)
    return b.getCollisionShape(w, p, s, context);
  if (b.getShape)
    return b.getShape(w, p, s, context);
  return collisionShape(s);
}

VoxelShape outlineShape(World &w, Pos p, const BlockState &s,
                        const CollisionContext &context) {
  const BlockShapeBehaviours &b = blockShapeBehaviours(s.block());
  if (b.getShape)
    return b.getShape(w, p, s, context);
  return outlineShape(s);
}

namespace {
// Matches Java 26.1 ShulkerBoxBlock.SHAPES_OPEN_SUPPORT / getBlockSupportShape
// (ShulkerBoxBlock.java:47,144-149): closed shulker boxes (or without a block
// entity) support as Shapes.block(), while non-closed shulker boxes expose a
// 1-pixel plate on the face opposite FACING (`Shapes.rotateAll(Block.boxZ(16, 0, 1))`).
VoxelShape shulkerBoxSupportShape(World &w, Pos p, const BlockState &s) {
  if (auto shulker = w.getBlockEntity<ShulkerBoxBlockEntity>(p);
      shulker && !shulker->isClosed()) {
    const Direction supportFace =
        opposite(directionFromString(s.getView("facing", "up")));
    switch (supportFace) {
    case Direction::North:
      return {{0.0, 0.0, 0.0, 16.0, 16.0, 1.0}};
    case Direction::South:
      return {{0.0, 0.0, 15.0, 16.0, 16.0, 16.0}};
    case Direction::West:
      return {{0.0, 0.0, 0.0, 1.0, 16.0, 16.0}};
    case Direction::East:
      return {{15.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
    case Direction::Down:
      return {{0.0, 0.0, 0.0, 16.0, 1.0, 16.0}};
    case Direction::Up:
      return {{0.0, 15.0, 0.0, 16.0, 16.0, 16.0}};
    }
  }
  return fullCubeShape();
}
} // namespace

bool faceSturdy(World &w, Pos p, const BlockState &s, Direction d,
                SupportType type) {
  if (s.block().isLeaves())
    return false;
  if (s.is(Blocks::MUD) || s.is(Blocks::SOUL_SAND))
    return true;
  if (s.block().isShulkerBox())
    return sturdyShape(shulkerBoxSupportShape(w, p, s), d, type);
  if (!s.is(Blocks::MOVING_PISTON))
    return faceSturdy(s, d, type);
  return sturdyShape(collisionShape(w, p, s), d, type);
}
bool faceSturdy(World &w, Pos p, const BlockState &s, Direction d,
                const CollisionContext &context, SupportType type) {
  if (s.block().isLeaves())
    return false;
  if (s.is(Blocks::MUD) || s.is(Blocks::SOUL_SAND))
    return true;
  if (s.block().isShulkerBox())
    return sturdyShape(shulkerBoxSupportShape(w, p, s), d, type);
  if (!s.is(Blocks::MOVING_PISTON) &&
      blockShapeBehaviours(s.block()).getCollisionShape == nullptr) {
    return faceSturdy(s, d, type);
  }
  return sturdyShape(collisionShape(w, p, s, context), d, type);
}
bool coralCanSurvive(World &w, Pos p, const BlockState &state) {
  const auto facing = isDeadCoralWallFan(state)
                          ? directionFromString(state.getView("facing", "north"))
                          : Direction::Up;
  const auto support = p.relative(opposite(facing));
  return faceSturdy(w, support, w.getBlock(support), facing);
}

bool isSuffocating(const World &world, Pos pos, const BlockState &state) {
  if (state.isAir())
    return false;
  const Block &block = state.block();
  // 26.1 Blocks.java explicit `.isSuffocating(Blocks::never)`.
  if (block.is(Blocks::MANGROVE_ROOTS) || block.isLeaves() ||
      block.is(Blocks::GLASS) || block.is(Blocks::TINTED_GLASS) ||
      isStainedGlass(block) || block.is(Blocks::MOVING_PISTON) ||
      isCopperGrate(block)) {
    return false;
  }
  // 26.1 Blocks.java explicit `.isSuffocating(Blocks::always)`.
  if (block.is(Blocks::FARMLAND) || block.is(Blocks::SOUL_SAND) ||
      block.is(Blocks::DIRT_PATH) || block.is(Blocks::MUD)) {
    return true;
  }
  // 26.1 Blocks.java `NOT_EXTENDED_PISTON`.
  if (block.isPiston()) {
    return !extendedOf(state);
  }
  // 26.1 Blocks.java `NOT_CLOSED_SHULKER`: defaults to true without block entity.
  if (block.isShulkerBox()) {
    if (auto shulker = world.getBlockEntity<ShulkerBoxBlockEntity>(pos))
      return shulker->animationStatus == ShulkerAnimationStatus::Closed;
    return true;
  }
  // 26.1 BlockBehaviour.Properties default:
  // `state.blocksMotion() && state.isCollisionShapeFullBlock(level, pos)`.
  if (!blocksMotion(state))
    return false;
  if (state.isSchemaState())
    return stateCollisionKindId(state.id()) == BlockCollisionKind::FullCube;
  const VoxelShape &shape = collisionShape(state);
  return shape.size() == 1 && shape.front().x0 <= 0.0 &&
         shape.front().y0 <= 0.0 && shape.front().z0 <= 0.0 &&
         shape.front().x1 >= 16.0 && shape.front().y1 >= 16.0 &&
         shape.front().z1 >= 16.0;
}

BlockState wallUpdateShape(World &w, Pos p, const BlockState &s,
                           Direction changed) {
  return wallUpdateShape(w, p, s, changed, w.getBlock(p.relative(changed)));
}
BlockState wallUpdateShape(World &w, Pos p, const BlockState &s,
                           Direction changed,
                           const BlockState &capturedNeighbor) {
  return wallUpdateShapeT(w, p, s, changed, capturedNeighbor);
}

BlockState fenceUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed) {
  return fenceUpdateShapeT(w, p, s, changed);
}

BlockState fenceUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed,
                            const BlockState &capturedNeighbor) {
  return fenceUpdateShapeT(w, p, s, changed, capturedNeighbor);
}

BlockState ironBarsUpdateShape(World &w, Pos p, const BlockState &s,
                               Direction changed) {
  return ironBarsUpdateShapeT(w, p, s, changed);
}

BlockState ironBarsUpdateShape(World &w, Pos p, const BlockState &s,
                               Direction changed,
                               const BlockState &capturedNeighbor) {
  return ironBarsUpdateShapeT(w, p, s, changed, capturedNeighbor);
}

BlockState stairUpdateShape(World &w, Pos p, const BlockState &s) {
  return stairUpdateShapeT(w, p, s);
}

BlockState stairUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed,
                            const BlockState &capturedNeighbor) {
  return stairUpdateShapeT(w, p, s, changed, capturedNeighbor);
}
} // namespace tuff
