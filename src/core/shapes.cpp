#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
namespace tuff {
#include "generated/block_shapes.inc"
namespace {
constexpr std::size_t kRandomTickFlagCount = std::size(kStateBasicInfo);
consteval std::array<std::uint8_t, kRandomTickFlagCount> makeRandomTickFlags() {
  std::array<std::uint8_t, kRandomTickFlagCount> flags{};
  for (std::size_t i = 0; i < kRandomTickFlagCount; ++i)
    flags[i] = static_cast<std::uint8_t>(kStateBasicInfo[i].flags & 1u);
  return flags;
}
inline constexpr auto kRandomTickFlags = makeRandomTickFlags();
consteval std::array<std::uint8_t, kRandomTickFlagCount>
makeCollisionKindFlags() {
  std::array<std::uint8_t, kRandomTickFlagCount> flags{};
  for (std::size_t i = 0; i < kRandomTickFlagCount; ++i) {
    const ShapeSpan span = kBlockShapeSpans[kStateBasicInfo[i].collisionShape];
    if (span.count == 0u) {
      flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Empty);
      continue;
    }
    bool oversized = false;
    for (std::uint16_t j = 0; j < span.count; ++j) {
      const ShapeBox &b = kBlockShapeBoxes[span.offset + j];
      if (b.x0 < 0.0 || b.y0 < 0.0 || b.z0 < 0.0 || b.x1 > 16.0 ||
          b.y1 > 16.0 || b.z1 > 16.0) {
        oversized = true;
        break;
      }
    }
    if (oversized) {
      flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Oversized);
      continue;
    }
    if (span.count == 1u) {
      const ShapeBox &b = kBlockShapeBoxes[span.offset];
      if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
          b.y1 >= 16.0 && b.z1 >= 16.0) {
        flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::FullCube);
        continue;
      }
    }
    flags[i] = static_cast<std::uint8_t>(BlockCollisionKind::Partial);
  }
  return flags;
}
constinit auto gCollisionKindStorage = makeCollisionKindFlags();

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
std::vector<BlockShapeBehaviours> gBlockShapeBehaviours;
BlockShapeBehaviours gEmptyBlockShapeBehaviours;
} // namespace

// 形状覆写表的公开查询入口。在 `bindBlockShapeBehaviours` 之前调用会得到全
// `nullptr` 的空表，等价于「该方块没有覆写」。
const BlockShapeBehaviours &blockShapeBehaviours(const Block &block) {
  const std::size_t index = static_cast<std::size_t>(block.index());
  if (index < gBlockShapeBehaviours.size())
    return gBlockShapeBehaviours[index];
  return gEmptyBlockShapeBehaviours;
}

namespace detail {
const std::uint8_t *const gRandomTickStateFlags = kRandomTickFlags.data();
const std::uint32_t gRandomTickStateCount =
    static_cast<std::uint32_t>(kRandomTickFlags.size());
const std::uint8_t *const gCollisionKindFlags = gCollisionKindStorage.data();
const std::uint32_t gCollisionKindCount =
    static_cast<std::uint32_t>(gCollisionKindStorage.size());
void bindBlockShapeBehaviours(Block &block) {
  const std::size_t index = static_cast<std::size_t>(block.index());
  if (index >= gBlockShapeBehaviours.size())
    gBlockShapeBehaviours.resize(index + 1);
  BlockShapeBehaviours &b = gBlockShapeBehaviours[index];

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
    const std::uint32_t first = block.firstState();
    const std::uint32_t end = std::min(
        first + block.stateCount(),
        static_cast<std::uint32_t>(gCollisionKindStorage.size()));
    for (std::uint32_t id = first; id < end; ++id)
      gCollisionKindStorage[id] =
          static_cast<std::uint8_t>(BlockCollisionKind::Dynamic);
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

void markDynamicCollisionStateRange(std::uint32_t first, std::uint32_t count) {
  const std::uint32_t end =
      std::min(first + count, static_cast<std::uint32_t>(gCollisionKindStorage.size()));
  for (std::uint32_t id = first; id < end; ++id)
    gCollisionKindStorage[id] = static_cast<std::uint8_t>(BlockCollisionKind::Dynamic);
}
} // namespace detail
bool stateIsRandomlyTicking(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 1u) != 0;
}
bool stateBlocksMotion(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 2u) != 0;
}
bool stateIsRedstoneConductor(const BlockState &state) {
  return state.isSchemaState() && state.id() < std::size(kStateBasicInfo) &&
         (kStateBasicInfo[state.id()].flags & 4u) != 0;
}
bool blocksMotion(const BlockState &state) {
  if (state.isSchemaState())
    return stateBlocksMotion(state);
  if (blockMetadata(state).forceSolid || state.block().isFenceGate())
    return true;
  // TODO: forceSolidOff has no registered user yet.
  const VoxelShape &shape = collisionShape(state);
  if (shape.empty())
    return false;
  double x0 = 16.0, y0 = 16.0, z0 = 16.0, x1 = 0.0, y1 = 0.0, z1 = 0.0;
  for (const ShapeBox &box : shape) {
    x0 = std::min(x0, box.x0);
    y0 = std::min(y0, box.y0);
    z0 = std::min(z0, box.z0);
    x1 = std::max(x1, box.x1);
    y1 = std::max(y1, box.y1);
    z1 = std::max(z1, box.z1);
  }
  const double xs = (x1 - x0) / 16.0;
  const double ys = (y1 - y0) / 16.0;
  const double zs = (z1 - z0) / 16.0;
  return (xs + ys + zs) / 3.0 >= 0.7291666666666666 || ys >= 1.0;
}
namespace {
bool wall(const BlockState &s) { return isWallBlock(s); }
[[maybe_unused]] ShapeBox orient(ShapeBox b, Direction d) {
  // Rotate north-facing shape around block center.
  switch (d) {
  case Direction::North:
    return b;
  case Direction::South:
    return {16 - b.x1, b.y0, 16 - b.z1, 16 - b.x0, b.y1, 16 - b.z0};
  case Direction::East:
    return {16 - b.z1, b.y0, b.x0, 16 - b.z0, b.y1, b.x1};
  case Direction::West:
    return {b.z0, b.y0, 16 - b.x1, b.z1, b.y1, 16 - b.x0};
  case Direction::Up:
    return {b.x0, 16 - b.z1, b.y0, b.x1, 16 - b.z0, b.y1};
  case Direction::Down:
    return {b.x0, b.z0, 16 - b.y1, b.x1, b.z1, 16 - b.y0};
  }
  return b;
}
struct Rect {
  double a, b, c, d;
};
std::vector<Rect> face(const VoxelShape &shape, Direction d) {
  std::vector<Rect> r;
  for (auto b : shape) {
    switch (d) {
    case Direction::Down:
      if (b.y0 <= 0 && b.y1 > 0)
        r.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::Up:
      if (b.y0 < 16 && b.y1 >= 16)
        r.push_back({b.x0, b.z0, b.x1, b.z1});
      break;
    case Direction::North:
      if (b.z0 <= 0 && b.z1 > 0)
        r.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::South:
      if (b.z0 < 16 && b.z1 >= 16)
        r.push_back({b.x0, b.y0, b.x1, b.y1});
      break;
    case Direction::West:
      if (b.x0 <= 0 && b.x1 > 0)
        r.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    case Direction::East:
      if (b.x0 < 16 && b.x1 >= 16)
        r.push_back({b.z0, b.y0, b.z1, b.y1});
      break;
    }
  }
  return r;
}
bool covers(const std::vector<Rect> &rs, Rect target) {
  if (rs.empty())
    return false;
  if (rs.size() == 1) {
    const auto &r = rs.front();
    return r.a <= target.a && r.b <= target.b && r.c >= target.c &&
           r.d >= target.d;
  }
  std::vector<double> xs{target.a, target.c}, ys{target.b, target.d};
  for (auto r : rs) {
    xs.push_back(std::clamp(r.a, target.a, target.c));
    xs.push_back(std::clamp(r.c, target.a, target.c));
    ys.push_back(std::clamp(r.b, target.b, target.d));
    ys.push_back(std::clamp(r.d, target.b, target.d));
  }
  std::sort(xs.begin(), xs.end());
  std::sort(ys.begin(), ys.end());
  for (size_t i = 1; i < xs.size(); ++i)
    for (size_t j = 1; j < ys.size(); ++j) {
      if (xs[i] == xs[i - 1] || ys[j] == ys[j - 1])
        continue;
      double x = (xs[i] + xs[i - 1]) / 2, y = (ys[j] + ys[j - 1]) / 2;
      bool hit = false;
      for (auto r : rs)
        if (x >= r.a && x <= r.c && y >= r.b && y <= r.d) {
          hit = true;
          break;
        }
      if (!hit)
        return false;
    }
  return true;
}
bool sturdyShape(const VoxelShape &shape, Direction d, SupportType type) {
  if (shape.empty())
    return false;
  if (type == SupportType::Full) {
    if (shape.size() != 1)
      return covers(face(shape, d), {0, 0, 16, 16});
    const auto &b = shape.front();
    switch (d) {
    case Direction::Down:
      return b.y0 <= 0 && b.y1 > 0 && b.x0 <= 0 && b.z0 <= 0 &&
             b.x1 >= 16 && b.z1 >= 16;
    case Direction::Up:
      return b.y0 < 16 && b.y1 >= 16 && b.x0 <= 0 && b.z0 <= 0 &&
             b.x1 >= 16 && b.z1 >= 16;
    case Direction::North:
      return b.z0 <= 0 && b.z1 > 0 && b.x0 <= 0 && b.y0 <= 0 &&
             b.x1 >= 16 && b.y1 >= 16;
    case Direction::South:
      return b.z0 < 16 && b.z1 >= 16 && b.x0 <= 0 && b.y0 <= 0 &&
             b.x1 >= 16 && b.y1 >= 16;
    case Direction::West:
      return b.x0 <= 0 && b.x1 > 0 && b.z0 <= 0 && b.y0 <= 0 &&
             b.z1 >= 16 && b.y1 >= 16;
    case Direction::East:
      return b.x0 < 16 && b.x1 >= 16 && b.z0 <= 0 && b.y0 <= 0 &&
             b.z1 >= 16 && b.y1 >= 16;
    }
    return false;
  }
  const auto rects = face(shape, d);
  if (type == SupportType::Center)
    return covers(rects, {7, 7, 9, 9});
  return covers(rects, {0, 0, 16, 2}) && covers(rects, {0, 14, 16, 16}) &&
         covers(rects, {0, 2, 2, 14}) && covers(rects, {14, 2, 16, 14});
}
const std::array<Direction, 4> dirs{Direction::North, Direction::East,
                                    Direction::South, Direction::West};
Rect wallTest(Direction d) {
  switch (d) {
  case Direction::North:
    return {7, 0, 9, 9};
  case Direction::South:
    return {7, 7, 9, 16};
  case Direction::West:
    return {0, 7, 9, 9};
  default:
    return {7, 7, 16, 9};
  }
}
} // namespace

VoxelShape spanToShape(std::uint16_t spanIndex) {
  const ShapeSpan span = kBlockShapeSpans[spanIndex];
  VoxelShape out;
  out.reserve(span.count);
  for (std::uint16_t i = 0; i < span.count; ++i)
    out.push_back(kBlockShapeBoxes[span.offset + i]);
  return out;
}

// 碰撞形状按 ShapeSpan 去重：所有 schema 状态共享同一组不可变 VoxelShape，
// 首次访问时一次性建表，之后只读，避免多线程 lazy 构造争用全局容器。
namespace {
std::vector<VoxelShape> buildCollisionSpanShapes() {
  std::vector<VoxelShape> shapes(std::size(kBlockShapeSpans));
  for (std::size_t i = 0; i < shapes.size(); ++i)
    shapes[i] = spanToShape(static_cast<std::uint16_t>(i));
  return shapes;
}
const std::vector<VoxelShape> &collisionSpanShapes() {
  static const std::vector<VoxelShape> shapes = buildCollisionSpanShapes();
  return shapes;
}
const VoxelShape &fullCubeShape() {
  static const VoxelShape shape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
  return shape;
}
} // namespace

VoxelShape computeStateShape(const BlockState &s) {
  if (s.isSchemaState() && s.id() < std::size(kStateBasicInfo))
    return spanToShape(kStateBasicInfo[s.id()].collisionShape);
  return {{0, 0, 0, 16, 16, 16}};
}
VoxelShape outlineShape(const BlockState &s) {
  if (s.isSchemaState() && s.id() < std::size(kStateBasicInfo))
    return spanToShape(kStateBasicInfo[s.id()].outlineShape);
  return collisionShape(s);
}
const VoxelShape &collisionShape(const BlockState &s) {
  const auto id = static_cast<std::size_t>(s.id());
  if (s.isSchemaState() && id < std::size(kStateBasicInfo)) {
    const std::uint16_t span = kStateBasicInfo[id].collisionShape;
    const auto &shapes = collisionSpanShapes();
    if (span < shapes.size())
      return shapes[span];
  }
  return fullCubeShape();
}
namespace {
// 活塞动态形状与 `CollisionContext` 无关（`PistonMovingBlockEntity.getCollisionShape`
// 只读进度与方向），因此两条入口共用同一段实现。
VoxelShape movingPistonCollisionShape(World &w, Pos p) {
  auto e = w.pistonEntityAt(p);
  if (!e)
    return {};
  VoxelShape result;
  if (w.pistonNoClip && e->progress < 1.0f &&
      e->movementDirection() == *w.pistonNoClip) {
    // PistonMovingBlockEntity.getCollisionShape's NOCLIP branch: a piston base
    // being retracted still exposes its extended head shape, while moved blocks
    // expose nothing so the pushed entity can travel through the moving space.
    if (!e->extending && e->source &&
        (e->movedState.is(Blocks::PISTON) ||
         e->movedState.is(Blocks::STICKY_PISTON)))
      result = collisionShape(e->movedState.with("extended", "true"));
    return result;
  }
  if (!e->extending && e->source &&
      (e->movedState.is(Blocks::PISTON) || e->movedState.is(Blocks::STICKY_PISTON)))
    result = collisionShape(e->movedState.with("extended", "true"));
  auto moved =
      e->source
          ? defaultState("piston_head")
                .with("facing", directionName(e->direction))
                .with("short", (e->extending != (1.0f - e->progress < 0.25f))
                                   ? "true"
                                   : "false")
          : e->movedState;
  const auto &parts = collisionShape(moved);
  result.reserve(result.size() + parts.size());
  double offset = (e->extending ? e->progress - 1.0 : 1.0 - e->progress) * 16;
  auto next = p.relative(e->direction);
  double dx = (next.x - p.x) * offset, dy = (next.y - p.y) * offset,
         dz = (next.z - p.z) * offset;
  for (auto b : parts)
    result.push_back(
        {b.x0 + dx, b.y0 + dy, b.z0 + dz, b.x1 + dx, b.y1 + dy, b.z1 + dz});
  return result;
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

bool faceSturdy(const BlockState &s, Direction d, SupportType type) {
  // 26.1 LeavesBlock.getBlockSupportShape returns Shapes.empty().
  if (s.block().isLeaves())
    return false;
  // 26.1 MudBlock.getBlockSupportShape / SoulSandBlock.getBlockSupportShape
  // return Shapes.block() even though their collision shape is 14px tall.
  if (s.is(Blocks::MUD) || s.is(Blocks::SOUL_SAND))
    return true;
  return sturdyShape(collisionShape(s), d, type);
}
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
namespace {
bool isHorizontalDir(Direction d) {
  return d == Direction::North || d == Direction::South ||
         d == Direction::East || d == Direction::West;
}

int horizontalAxis(Direction d) {
  return (d == Direction::East || d == Direction::West) ? 0
         : (d == Direction::North || d == Direction::South) ? 2
                                                            : 1;
}

Direction counterClockWise(Direction d) {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

BlockState computeStairShape(World &w, Pos p, const BlockState &s,
                             Direction *overrideDir,
                             const BlockState *overrideState) {
  const auto neighborAt = [&](Direction d) -> BlockState {
    if (overrideDir && overrideState && d == *overrideDir)
      return *overrideState;
    return w.getBlock(p.relative(d));
  };
  const Direction facing = directionFromString(s.getView("facing", "north"));
  const auto half = s.getView("half", "bottom");
  const auto canTakeShape = [&](Direction neighbourDir) {
    const BlockState ns = neighborAt(neighbourDir);
    return !ns.block().isStairs() ||
           directionFromString(ns.getView("facing", "north")) != facing ||
           ns.getView("half", "bottom") != half;
  };
  const BlockState behindState = neighborAt(facing);
  if (behindState.block().isStairs() &&
      half == behindState.getView("half", "bottom")) {
    const Direction behindFacing =
        directionFromString(behindState.getView("facing", "north"));
    if (horizontalAxis(behindFacing) != horizontalAxis(facing) &&
        canTakeShape(opposite(behindFacing))) {
      return s.with("shape", behindFacing == counterClockWise(facing)
                                 ? "outer_left"
                                 : "outer_right");
    }
  }
  const BlockState frontState = neighborAt(opposite(facing));
  if (frontState.block().isStairs() &&
      half == frontState.getView("half", "bottom")) {
    const Direction frontFacing =
        directionFromString(frontState.getView("facing", "north"));
    if (horizontalAxis(frontFacing) != horizontalAxis(facing) &&
        canTakeShape(frontFacing)) {
      return s.with("shape", frontFacing == counterClockWise(facing)
                                 ? "inner_left"
                                 : "inner_right");
    }
  }
  return s.with("shape", "straight");
}
} // namespace

bool isIronBarsBlock(const BlockState &s) {
  return s.block().isIronBars();
}

bool isExceptionForConnection(const BlockState &s) {
  return s.block().isLeaves() || s.is(Blocks::BARRIER) ||
         s.is(Blocks::CARVED_PUMPKIN) || s.is(Blocks::JACK_O_LANTERN) ||
         s.is(Blocks::MELON) || s.is(Blocks::PUMPKIN) ||
         s.block().isShulkerBox();
}

bool isCopperGrate(const Block &block) {
  return block.is(Blocks::COPPER_GRATE) ||
         block.is(Blocks::EXPOSED_COPPER_GRATE) ||
         block.is(Blocks::WEATHERED_COPPER_GRATE) ||
         block.is(Blocks::OXIDIZED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_EXPOSED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_WEATHERED_COPPER_GRATE) ||
         block.is(Blocks::WAXED_OXIDIZED_COPPER_GRATE);
}

bool isStainedGlass(const Block &block) {
  return block.is(Blocks::WHITE_STAINED_GLASS) ||
         block.is(Blocks::ORANGE_STAINED_GLASS) ||
         block.is(Blocks::MAGENTA_STAINED_GLASS) ||
         block.is(Blocks::LIGHT_BLUE_STAINED_GLASS) ||
         block.is(Blocks::YELLOW_STAINED_GLASS) ||
         block.is(Blocks::LIME_STAINED_GLASS) ||
         block.is(Blocks::PINK_STAINED_GLASS) ||
         block.is(Blocks::GRAY_STAINED_GLASS) ||
         block.is(Blocks::LIGHT_GRAY_STAINED_GLASS) ||
         block.is(Blocks::CYAN_STAINED_GLASS) ||
         block.is(Blocks::PURPLE_STAINED_GLASS) ||
         block.is(Blocks::BLUE_STAINED_GLASS) ||
         block.is(Blocks::BROWN_STAINED_GLASS) ||
         block.is(Blocks::GREEN_STAINED_GLASS) ||
         block.is(Blocks::RED_STAINED_GLASS) ||
         block.is(Blocks::BLACK_STAINED_GLASS);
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

bool fenceGateConnectsToDirection(const BlockState &s, Direction d) {
  if (!isFenceGate(s) || !isHorizontalDir(d))
    return false;
  const auto gateFacing = directionFromString(s.getView("facing", "north"));
  return (gateFacing == Direction::North || gateFacing == Direction::South) !=
         (d == Direction::North || d == Direction::South);
}

BlockState wallUpdateShape(World &w, Pos p, const BlockState &s,
                           Direction changed) {
  return wallUpdateShape(w, p, s, changed, w.getBlock(p.relative(changed)));
}
BlockState wallUpdateShape(World &w, Pos p, const BlockState &s,
                           Direction changed,
                           const BlockState &capturedNeighbor) {
  if (changed == Direction::Down)
    return s;
  bool connections[4];
  for (int i = 0; i < 4; ++i) {
    auto d = dirs[i];
    auto n = changed == d ? capturedNeighbor : w.getBlock(p.relative(d));
    const bool connects =
        wall(n) || fenceGateConnectsToDirection(n, d) || isIronBarsBlock(n) ||
        (!isExceptionForConnection(n) &&
         faceSturdy(w, p.relative(d), n, opposite(d)));
    connections[i] =
        changed == d ? connects : s.getView(directionName(d), "none") != "none";
  }
  auto above = changed == Direction::Up ? capturedNeighbor
                                        : w.getBlock(p.relative(Direction::Up));
  VoxelShape movingCoverage;
  const auto &aboveShape = above.is(Blocks::MOVING_PISTON)
                               ? (movingCoverage = collisionShape(
                                      w, p.relative(Direction::Up), above),
                                  movingCoverage)
                               : collisionShape(above);
  auto coverage = face(aboveShape, Direction::Down);
  BlockState out = s;
  for (int i = 0; i < 4; ++i)
    out = out.with(directionName(dirs[i]),
                   connections[i]
                       ? (covers(coverage, wallTest(dirs[i])) ? "tall" : "low")
                       : "none");
  bool n = connections[0], e = connections[1], south = connections[2],
       west = connections[3];
  bool corner = (!n && !e && !south && !west) || (n != south) || (e != west);
  bool high = (out.getView("north") == "tall" && out.getView("south") == "tall") ||
              (out.getView("east") == "tall" && out.getView("west") == "tall");
  bool post = (wall(above) && above.getView("up", "true") == "true") || corner ||
              (!high && (w.hasTag(above, BlockTag::WallPostOverride) ||
                         covers(coverage, {7, 7, 9, 9})));
  return out.with("up", post ? "true" : "false");
}

BlockState fenceUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed) {
  return fenceUpdateShape(w, p, s, changed, w.getBlock(p.relative(changed)));
}

BlockState fenceUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed,
                            const BlockState &capturedNeighbor) {
  if (!isHorizontalDir(changed))
    return s;
  const bool sameFence =
      w.hasBlockTag(capturedNeighbor, "minecraft:fences").value_or(false) &&
      w.hasBlockTag(capturedNeighbor, "minecraft:wooden_fences").value_or(false) ==
          w.hasBlockTag(s, "minecraft:wooden_fences").value_or(false);
  const bool gate =
      fenceGateConnectsToDirection(capturedNeighbor, opposite(changed));
  const bool solid =
      !isExceptionForConnection(capturedNeighbor) &&
      faceSturdy(w, p.relative(changed), capturedNeighbor, opposite(changed));
  return s.with(directionName(changed),
                (sameFence || gate || solid) ? "true" : "false");
}

BlockState ironBarsUpdateShape(World &w, Pos p, const BlockState &s,
                               Direction changed) {
  return ironBarsUpdateShape(w, p, s, changed, w.getBlock(p.relative(changed)));
}

BlockState ironBarsUpdateShape(World &w, Pos p, const BlockState &s,
                               Direction changed,
                               const BlockState &capturedNeighbor) {
  if (!isHorizontalDir(changed))
    return s;
  const bool wallAttach =
      w.hasBlockTag(capturedNeighbor, "minecraft:walls").value_or(wall(capturedNeighbor));
  const bool attach =
      isIronBarsBlock(capturedNeighbor) || wallAttach ||
      (!isExceptionForConnection(capturedNeighbor) &&
       faceSturdy(w, p.relative(changed), capturedNeighbor, opposite(changed)));
  return s.with(directionName(changed), attach ? "true" : "false");
}

BlockState stairUpdateShape(World &w, Pos p, const BlockState &s) {
  return computeStairShape(w, p, s, nullptr, nullptr);
}

BlockState stairUpdateShape(World &w, Pos p, const BlockState &s,
                            Direction changed,
                            const BlockState &capturedNeighbor) {
  if (!isHorizontalDir(changed))
    return s;
  return computeStairShape(w, p, s, &changed, &capturedNeighbor);
}
} // namespace tuff
