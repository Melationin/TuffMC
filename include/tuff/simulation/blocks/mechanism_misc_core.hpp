#pragma once
// 独立 B5 机关与杂项方块模拟模板核心（零 World / Entity / BlockEntity / Portal /
// GameEvent / Loot / tuff_core 依赖）：
// 覆盖堆肥桶、下界传送门、顶层雪、大小垂滴叶、脚手架、龙蛋、钟、嗅探兽蛋、
// 干瘪恶魂、炼药锅滴水石柱填充、避雷针刻复位、箱子双箱连接、漏斗启停、
// 发射器/投掷器/合成器触发调度与铜傀儡雕像拆除输出刷新。
#ifdef TUFF_CARPET
#include "mods/carpet/redstone.hpp"
#endif
#include "tuff/core/pos.hpp"
#include "tuff/generated/tags.hpp"
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/blocks/building_core.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::mechanism_sim {

inline constexpr std::array<Direction, 4> kHorizontalDirections{
    Direction::North, Direction::East, Direction::South, Direction::West};

inline bool isHorizontalDirection(Direction dir) noexcept {
  return dir != Direction::Down && dir != Direction::Up;
}

inline Direction horizontalClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

inline Direction horizontalCounterClockWise(Direction d) noexcept {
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

inline int axisOfDirectionInt(Direction dir) noexcept {
  switch (dir) {
  case Direction::West:
  case Direction::East:
    return 0; // X
  case Direction::Down:
  case Direction::Up:
    return 1; // Y
  case Direction::North:
  case Direction::South:
    return 2; // Z
  }
  return 1;
}

inline bool isInsideWorldY(int minY, int maxY, int y) noexcept {
  return y >= minY && y < maxY;
}

// ---------------------------------------------------------------------------
// 独立 NetherPortal 完整框架判定（对齐 PortalShape::findAnyShape）
// ---------------------------------------------------------------------------
template <class W> struct MechanismWorldTraits;

namespace detail {

constexpr int kPortalMinWidth = 2;
constexpr int kPortalMaxWidth = 21;
constexpr int kPortalMinHeight = 3;
constexpr int kPortalMaxHeight = 21;

constexpr int stepX(Direction d) noexcept {
  return d == Direction::East ? 1 : (d == Direction::West ? -1 : 0);
}
constexpr int stepY(Direction d) noexcept {
  return d == Direction::Up ? 1 : (d == Direction::Down ? -1 : 0);
}
constexpr int stepZ(Direction d) noexcept {
  return d == Direction::South ? 1 : (d == Direction::North ? -1 : 0);
}
constexpr Pos movePos(Pos p, Direction d, int steps = 1) noexcept {
  return {p.x + stepX(d) * steps, p.y + stepY(d) * steps,
          p.z + stepZ(d) * steps};
}

template <class W>
inline bool portalIsEmptyBlockT(const W &world, const BlockState &state) {
  return state.isAir() || state.is(Blocks::NETHER_PORTAL) ||
         MechanismWorldTraits<W>::hasBlockTag(world, state, "minecraft:fire");
}

inline bool portalIsFrameBlock(const BlockState &state) noexcept {
  return state.is(Blocks::OBSIDIAN);
}

template <class W>
inline int portalDistanceUntilEdgeAboveFrame(const W &world, Pos pos,
                                             Direction direction) {
  for (int width = 0; width <= kPortalMaxWidth; ++width) {
    const Pos cur = movePos(pos, direction, width);
    const BlockState state = world.getBlock(cur);
    if (!portalIsEmptyBlockT(world, state)) {
      if (portalIsFrameBlock(state))
        return width;
      break;
    }
    const Pos below = movePos(cur, Direction::Down, 1);
    if (!portalIsFrameBlock(world.getBlock(below)))
      break;
  }
  return 0;
}

template <class W>
inline std::optional<Pos>
portalCalculateBottomLeft(const W &world, Direction rightDir, Pos pos) {
  const int minY = std::max(world.minY(), pos.y - kPortalMaxHeight);
  while (pos.y > minY &&
         portalIsEmptyBlockT(world,
                             world.getBlock(movePos(pos, Direction::Down)))) {
    --pos.y;
  }
  const Direction leftDir = opposite(rightDir);
  const int edge = portalDistanceUntilEdgeAboveFrame(world, pos, leftDir) - 1;
  return edge < 0 ? std::nullopt
                  : std::optional<Pos>(movePos(pos, leftDir, edge));
}

template <class W>
inline int portalCalculateWidth(const W &world, Pos bottomLeft,
                                Direction rightDir) {
  const int width =
      portalDistanceUntilEdgeAboveFrame(world, bottomLeft, rightDir);
  return (width >= kPortalMinWidth && width <= kPortalMaxWidth) ? width : 0;
}

template <class W>
inline bool portalHasTopFrame(const W &world, Pos bottomLeft,
                              Direction rightDir, int width, int height) {
  for (int i = 0; i < width; ++i) {
    const Pos framePos =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, i);
    if (!portalIsFrameBlock(world.getBlock(framePos)))
      return false;
  }
  return true;
}

template <class W>
inline int portalDistanceUntilTop(const W &world, Pos bottomLeft,
                                  Direction rightDir, int width,
                                  int &portalBlockCount) {
  for (int height = 0; height < kPortalMaxHeight; ++height) {
    const Pos leftFrame =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, -1);
    if (!portalIsFrameBlock(world.getBlock(leftFrame)))
      return height;

    const Pos rightFrame =
        movePos(movePos(bottomLeft, Direction::Up, height), rightDir, width);
    if (!portalIsFrameBlock(world.getBlock(rightFrame)))
      return height;

    for (int i = 0; i < width; ++i) {
      const Pos interior =
          movePos(movePos(bottomLeft, Direction::Up, height), rightDir, i);
      const BlockState state = world.getBlock(interior);
      if (!portalIsEmptyBlockT(world, state))
        return height;
      if (state.is(Blocks::NETHER_PORTAL))
        ++portalBlockCount;
    }
  }
  return kPortalMaxHeight;
}

template <class W>
inline int portalCalculateHeight(const W &world, Pos bottomLeft,
                                 Direction rightDir, int width,
                                 int &portalBlockCount) {
  const int height = portalDistanceUntilTop(world, bottomLeft, rightDir, width,
                                            portalBlockCount);
  if (height >= kPortalMinHeight && height <= kPortalMaxHeight &&
      portalHasTopFrame(world, bottomLeft, rightDir, width, height)) {
    return height;
  }
  return 0;
}

template <class W>
inline bool netherPortalIsCompleteT(const W &world, Pos pos, bool isAxisX) {
  const Direction rightDir = isAxisX ? Direction::West : Direction::South;
  const std::optional<Pos> bottomLeft =
      portalCalculateBottomLeft(world, rightDir, pos);
  if (!bottomLeft.has_value())
    return false;
  const int width = portalCalculateWidth(world, *bottomLeft, rightDir);
  if (width == 0)
    return false;
  int portalBlockCount = 0;
  const int height = portalCalculateHeight(world, *bottomLeft, rightDir, width,
                                           portalBlockCount);
  return width >= kPortalMinWidth && width <= kPortalMaxWidth &&
         height >= kPortalMinHeight && height <= kPortalMaxHeight &&
         portalBlockCount == width * height;
}

} // namespace detail

template <class W> struct MechanismWorldTraits {
  static void playSound(W &, std::string_view, Pos, float, float) noexcept {}

  static void gameEventBlockChange(W &, Pos, const BlockState &) noexcept {}

  static void gameEventBlockPlace(W &, Pos, const BlockState &) noexcept {}

  static void levelEventParticlesEggCrack(W &, Pos) noexcept {}

  static void levelEventCauldronDrip(W &, Pos, bool /*isWater*/) noexcept {}

  static void updateNeighbourForOutputSignal(W &w, Pos pos,
                                             const Block &block) {
    if constexpr (requires { w.updateNeighbourForOutputSignal(pos, block); }) {
      w.updateNeighbourForOutputSignal(pos, block);
    }
  }

  static void scheduleWaterTick(W &w, Pos pos) {
    if constexpr (requires {
                    w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                                        Fluids::water().tickDelay());
                  }) {
      w.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
    }
  }

  static bool faceSturdy(W &w, Pos pos, const BlockState &state, Direction dir,
                         SupportType type = SupportType::Full) {
    return tuff::faceSturdyT(w, pos, state, dir, type);
  }

  static VoxelShape collisionShape(W &w, Pos pos, const BlockState &state) {
    return tuff::collisionShapeT(w, pos, state);
  }

  static bool isSolidRender(const W &, Pos, const BlockState &state) noexcept {
    const BlockLightProperties &lp = tuff::lightPropertiesOf(state);
    return lp.supported && lp.canOcclude && lp.dampening == 15;
  }

  static bool hasTag(const W &w, const BlockState &state,
                     BlockTag tag) noexcept {
    return w.hasTag(state, tag);
  }

  static bool hasBlockTag(const W &w, const BlockState &state,
                          std::string_view tagName) {
    if constexpr (requires { w.hasBlockTag(state, tagName); }) {
      if (const auto r = w.hasBlockTag(state, tagName))
        return *r;
    }
    return false;
  }

  static bool waterEvaporates(const W &w) noexcept {
    if constexpr (requires { w.waterEvaporates(); }) {
      return w.waterEvaporates();
    } else {
      return false;
    }
  }

  static void destroyBlockWithFluidFallback(W &w, Pos pos, bool) {
    w.removeBlock(pos, false);
  }

  static void bellAttemptToRing(W &, Pos, const BlockState &) noexcept {}

  static void spawnBabySniffer(W &, Pos) noexcept {}

  static void spawnBabyHappyGhast(W &, Pos, const BlockState &) noexcept {}

  static void ensureContainerBlockEntity(W &, Pos,
                                         const BlockState &) noexcept {}

  static void wakeHopper(W &, Pos) noexcept {}

  static void setCrafterTriggered(W &, Pos, bool) noexcept {}

  static bool isCompleteNetherPortal(const W &w, Pos pos, bool isAxisX) {
    return detail::netherPortalIsCompleteT(w, pos, isAxisX);
  }
};

// ---- ComposterBlock ----
inline int composterLevelOf(const BlockState &state) noexcept {
  return static_cast<int>(propertyValue(state, PropertyKind::Level, 0));
}

template <class W>
inline void composterOnPlaceT(W &world, Pos pos, const BlockState &state,
                              const BlockState &, bool) {
  if (composterLevelOf(state) == 7)
    world.scheduleTick(pos, state.block(), 20);
}

template <class W>
inline void composterTickT(W &world, Pos pos, const BlockState &state) {
  if (composterLevelOf(state) == 7) {
    world.setBlock(pos, state.with("level", "8"), 3);
    MechanismWorldTraits<W>::updateNeighbourForOutputSignal(world, pos,
                                                            state.block());
  }
}

// ---- NetherPortalBlock ----
template <class W>
inline BlockState netherPortalUpdateShapeT(W &world, Pos p,
                                           const BlockState &state,
                                           Direction direction, Pos,
                                           const BlockState &neighbor) {
  const int updateAxis = axisOfDirectionInt(direction);
  const bool isAxisX = state.getView("axis") != "z";
  const int portalAxis = isAxisX ? 0 : 2;
  const bool wrongAxis =
      portalAxis != updateAxis &&
      mechanism_sim::isHorizontalDirection(direction);
  if (!wrongAxis && !neighbor.is(Blocks::NETHER_PORTAL) &&
      !MechanismWorldTraits<W>::isCompleteNetherPortal(world, p, isAxisX)) {
    return airState();
  }
  return state;
}

// ---- SnowLayerBlock ----
template <class W>
inline bool snowCanSurviveT(W &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState below = world.getBlock(belowPos);
  if (MechanismWorldTraits<W>::hasBlockTag(
          world, below, "minecraft:cannot_support_snow_layer")) {
    return false;
  }
  if (MechanismWorldTraits<W>::hasBlockTag(
          world, below, "minecraft:support_override_snow_layer")) {
    return true;
  }
  if (below.is(Blocks::SNOW) &&
      propertyValue(below, PropertyKind::Layers, 1) == 8) {
    return true;
  }
  return sturdyShape(
      MechanismWorldTraits<W>::collisionShape(world, belowPos, below),
      Direction::Up, SupportType::Full);
}

template <class W>
inline BlockState snowUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                   Direction, Pos, const BlockState &) {
  return snowCanSurviveT(world, pos, state) ? state : airState();
}

// ---- BigDripleaf / BigDripleafStem / SmallDripleaf ----
template <class W>
inline bool bigDripleafCanSurviveT(W &world, Pos pos, const BlockState &state) {
  return aquatic_sim::bigDripleafCanSurviveT(world, pos, state);
}

template <class W>
inline void bigDripleafNeighborChangedT(W &world, Pos pos,
                                        const BlockState &state,
                                        const BlockRef &source,
                                        bool movedByPiston) {
  aquatic_sim::bigDripleafNeighborChangedT(world, pos, state, source,
                                           movedByPiston);
}

template <class W>
inline BlockState bigDripleafUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state,
                                          Direction direction, Pos neighborPos,
                                          const BlockState &neighbor) {
  return aquatic_sim::bigDripleafUpdateShapeT(world, pos, state, direction,
                                              neighborPos, neighbor);
}

template <class W> inline bool bigDripleafStemCanSurviveT(W &world, Pos pos) {
  return aquatic_sim::bigDripleafStemCanSurviveT(world, pos);
}

template <class W>
inline BlockState bigDripleafStemUpdateShapeT(W &world, Pos pos,
                                              const BlockState &state,
                                              Direction direction,
                                              Pos neighborPos,
                                              const BlockState &neighbor) {
  return aquatic_sim::bigDripleafStemUpdateShapeT(world, pos, state, direction,
                                                  neighborPos, neighbor);
}

template <class W>
inline bool smallDripleafCanSurviveT(W &world, Pos pos,
                                     const BlockState &state) {
  if (state.getView("half") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(Blocks::SMALL_DRIPLEAF) &&
           below.getView("half") == "lower";
  }
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  if (MechanismWorldTraits<W>::hasBlockTag(
          world, below, "minecraft:supports_small_dripleaf")) {
    return true;
  }
  const FluidState atPos = fluidStateOf(world.getBlock(pos));
  return atPos.isSourceOfType(Fluids::water()) &&
         MechanismWorldTraits<W>::hasTag(world, below,
                                         BlockTag::SupportsVegetation);
}

template <class W>
inline BlockState smallDripleafUpdateShapeT(W &world, Pos pos,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &neighbor) {
  if (waterloggedOf(state))
    MechanismWorldTraits<W>::scheduleWaterTick(world, pos);
  const bool isLower = state.getView("half") == "lower";
  if ((direction == Direction::Up && isLower) ||
      (direction == Direction::Down && !isLower)) {
    if (!neighbor.is(Blocks::SMALL_DRIPLEAF) ||
        neighbor.getView("half") == state.getView("half")) {
      return airState();
    }
  }
  if (isLower && direction == Direction::Down &&
      !smallDripleafCanSurviveT(world, pos, state)) {
    return airState();
  }
  return state;
}

// ---- ScaffoldingBlock ----
template <class W>
inline void scaffoldingOnPlaceT(W &world, Pos pos, const BlockState &state,
                                const BlockState &, bool) {
  world.scheduleTick(pos, state.block(), 1);
}

template <class W>
inline BlockState scaffoldingUpdateShapeT(W &world, Pos pos,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
  if (waterloggedOf(state))
    MechanismWorldTraits<W>::scheduleWaterTick(world, pos);
  world.scheduleTick(pos, state.block(), 1);
  return state;
}

// ---- DragonEggBlock ----
template <class W>
inline void dragonEggOnPlaceT(W &world, Pos pos, const BlockState &state,
                              const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    world.scheduleTick(pos, state.block(), 5);
}

template <class W>
inline BlockState dragonEggUpdateShapeT(W &world, Pos pos,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
  world.scheduleTick(pos, state.block(), 5);
  return state;
}

// ---- BellBlock ----
template <class W>
inline void bellNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                 const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    if (signal)
      MechanismWorldTraits<W>::bellAttemptToRing(world, pos, state);
    world.setBlock(
        pos,
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0}),
        3);
  }
}

// ---- SnifferEggBlock ----
template <class W>
inline void snifferEggOnPlaceT(W &world, Pos pos, const BlockState &state,
                               const BlockState &, bool) {
  const bool boosted = MechanismWorldTraits<W>::hasBlockTag(
      world, world.getBlock(pos.relative(Direction::Down)),
      "minecraft:sniffer_egg_hatch_boost");
  if (boosted) {
    MechanismWorldTraits<W>::levelEventParticlesEggCrack(world, pos);
  }
  const int hatchTime = boosted ? 12000 : 24000;
  const int progressionTickDelay = hatchTime / 3;
  MechanismWorldTraits<W>::gameEventBlockPlace(world, pos, state);
  world.scheduleTick(pos, state.block(),
                     progressionTickDelay + world.random.nextInt(300));
}

template <class W>
inline void snifferEggTickT(W &world, Pos pos, const BlockState &state) {
  const int hatch =
      static_cast<int>(propertyValue(state, PropertyKind::Hatch, 0));
  if (hatch < 2) {
    MechanismWorldTraits<W>::playSound(
        world, "minecraft:block.sniffer_egg.crack", pos, 0.7f,
        0.9f + world.random.nextFloat() * 0.2f);
    world.setBlock(pos, state.with("hatch", std::to_string(hatch + 1)), 2);
  } else {
    MechanismWorldTraits<W>::playSound(
        world, "minecraft:block.sniffer_egg.hatch", pos, 0.7f,
        0.9f + world.random.nextFloat() * 0.2f);
    MechanismWorldTraits<W>::destroyBlockWithFluidFallback(world, pos, false);
    MechanismWorldTraits<W>::spawnBabySniffer(world, pos);
  }
}

// ---- DriedGhastBlock ----
template <class W>
inline void driedGhastTickT(W &world, Pos pos, const BlockState &state) {
  const int hydration =
      static_cast<int>(propertyValue(state, PropertyKind::Hydration, 0));
  if (waterloggedOf(state)) {
    if (hydration < 3) {
      MechanismWorldTraits<W>::playSound(
          world, "minecraft:block.dried_ghast.transition", pos, 1.0f, 1.0f);
      world.setBlock(
          pos, state.with("hydration", std::to_string(hydration + 1)), 2);
      MechanismWorldTraits<W>::gameEventBlockChange(world, pos, state);
    } else {
      world.removeBlock(pos, false);
      MechanismWorldTraits<W>::spawnBabyHappyGhast(world, pos, state);
    }
  } else if (hydration > 0) {
    world.setBlock(pos, state.with("hydration", std::to_string(hydration - 1)),
                   2);
    MechanismWorldTraits<W>::gameEventBlockChange(world, pos, state);
  }
}

// ---- CauldronBlock (PointedDripstone fill) ----
template <class W>
inline void cauldronReceiveDripT(W &world, Pos pos, const Fluid &fluid) {
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::CAULDRON)) {
    if (fluid.is(Fluids::water())) {
      const BlockState next =
          Blocks::WATER_CAULDRON.defaultState().with("level", "1");
      world.setBlock(pos, next, 3);
      MechanismWorldTraits<W>::gameEventBlockChange(world, pos, next);
      MechanismWorldTraits<W>::levelEventCauldronDrip(world, pos, true);
    } else if (fluid.is(Fluids::lava())) {
      const BlockState next = Blocks::LAVA_CAULDRON.defaultState();
      world.setBlock(pos, next, 3);
      MechanismWorldTraits<W>::gameEventBlockChange(world, pos, next);
      MechanismWorldTraits<W>::levelEventCauldronDrip(world, pos, false);
    }
    return;
  }
  if (state.is(Blocks::WATER_CAULDRON) && fluid.is(Fluids::water())) {
    const int level =
        static_cast<int>(propertyValue(state, PropertyKind::Level, 1));
    if (level < 3) {
      const BlockState next = state.with(PropertyKind::Level,
                                         static_cast<std::uint8_t>(level + 1));
      world.setBlock(pos, next, 3);
      MechanismWorldTraits<W>::gameEventBlockChange(world, pos, next);
      MechanismWorldTraits<W>::levelEventCauldronDrip(world, pos, true);
    }
  }
}

template <class W>
inline bool dripCanDripThroughT(W &world, Pos pos, const BlockState &s) {
  if (s.isAir())
    return true;
  if (MechanismWorldTraits<W>::isSolidRender(world, pos, s))
    return false;
  if (!fluidStateOf(s).isEmpty())
    return false;
  const VoxelShape shape =
      MechanismWorldTraits<W>::collisionShape(world, pos, s);
  for (const ShapeBox &b : shape) {
    if (b.x1 > 6.0 && b.x0 < 10.0 && b.y1 > 0.0 && b.y0 < 16.0 &&
        b.z1 > 6.0 && b.z0 < 10.0) {
      return false;
    }
  }
  return true;
}

inline bool dripCanDripState(const BlockState &s) noexcept {
  return s.is(Blocks::POINTED_DRIPSTONE) &&
         s.getView("vertical_direction") == "down" &&
         s.getView("thickness") == "tip" && s.getView("waterlogged") != "true";
}

template <class W>
inline void cauldronTickT(W &world, Pos pos, const BlockState &state) {
  // Find stalactite tip within 1..10 blocks above cauldron.
  std::optional<Pos> tipPos;
  Pos cur = pos;
  for (int i = 1; i < 11; ++i) {
    cur = cur.relative(Direction::Up);
    if (!isInsideWorldY(world.minY(), world.maxY(), cur.y))
      return;
    const BlockState s = world.getBlock(cur);
    if (dripCanDripState(s)) {
      tipPos = cur;
      break;
    }
    if (!dripCanDripThroughT(world, cur, s))
      return;
  }
  if (!tipPos)
    return;

  // Walk up from tip along downward pointed_dripstone to find root block.
  std::optional<Pos> rootPos;
  Pos r = *tipPos;
  for (int i = 1; i < 11; ++i) {
    r = r.relative(Direction::Up);
    if (!isInsideWorldY(world.minY(), world.maxY(), r.y))
      return;
    const BlockState rs = world.getBlock(r);
    if (!rs.is(Blocks::POINTED_DRIPSTONE) ||
        rs.getView("vertical_direction") != "down") {
      rootPos = r;
      break;
    }
  }
  if (!rootPos)
    return;

  const Pos abovePos = rootPos->relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  const FluidState aboveFs = fluidStateOf(aboveState);
  const Fluid &fluid =
      (aboveState.is(Blocks::MUD) &&
       !MechanismWorldTraits<W>::waterEvaporates(world))
          ? Fluids::water()
          : aboveFs.getType();
  const bool canFill = fluid.is(Fluids::water()) ||
                       (fluid.is(Fluids::lava()) && state.is(Blocks::CAULDRON));
  if (canFill)
    cauldronReceiveDripT(world, pos, fluid);
}

// ---- LightningRodBlock ----
template <class W>
inline void lightningRodTickT(W &world, Pos pos, const BlockState &state) {
  world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}), 3);
  const Direction front = opposite(static_cast<Direction>(
      facingOf(state, static_cast<Facing>(Direction::North))));
  world.updateNeighborsAt(pos.relative(front), state.block());
}

// ---- ChestBlock ----
inline Direction chestConnectedDirection(const BlockState &state) noexcept {
  const Direction facing =
      directionFromString(state.getView("facing", "north"));
  return state.getView("type", "single") == "left"
             ? horizontalClockWise(facing)
             : horizontalCounterClockWise(facing);
}

template <class W>
inline bool canChestsConnectT(const W &world, const BlockState &a,
                              const BlockState &b) {
  if (a.sameBlock(b))
    return true;
  return MechanismWorldTraits<W>::hasTag(world, a, BlockTag::CopperChests) &&
         MechanismWorldTraits<W>::hasTag(world, b, BlockTag::CopperChests);
}

template <class W>
inline BlockState chestUpdateShapeT(W &world, Pos pos, const BlockState &state,
                                    Direction direction, Pos,
                                    const BlockState &neighbor) {
  if (waterloggedOf(state))
    MechanismWorldTraits<W>::scheduleWaterTick(world, pos);
  BlockState updated = state;
  const bool isHorizontal =
      direction == Direction::North || direction == Direction::South ||
      direction == Direction::West || direction == Direction::East;
  if (canChestsConnectT(world, state, neighbor) && isHorizontal) {
    const std::string_view neighbourType = neighbor.getView("type", "single");
    if (state.getView("type", "single") == "single" &&
        neighbourType != "single" &&
        state.getView("facing") == neighbor.getView("facing") &&
        mechanism_sim::chestConnectedDirection(neighbor) ==
            opposite(direction)) {
      updated = state.with("type", neighbourType == "left" ? "right" : "left");
    }
  } else if (state.getView("type", "single") != "single" &&
             mechanism_sim::chestConnectedDirection(state) == direction) {
    updated = state.with("type", "single");
  }
  if (MechanismWorldTraits<W>::hasTag(world, state, BlockTag::CopperChests) &&
      MechanismWorldTraits<W>::hasTag(world, neighbor,
                                      BlockTag::CopperChests)) {
    if (updated.getView("type", "single") != "single" &&
        mechanism_sim::chestConnectedDirection(updated) == direction) {
      BlockState synced = neighbor.block().defaultState();
      for (const auto &prop : updated.block().stateDefinition().properties()) {
        if (synced.hasProperty(prop.name()))
          synced = synced.with(prop.name(), updated.getView(prop.name()));
      }
      return synced;
    }
  }
  return updated;
}

// ---- HopperBlock ----
template <class W>
inline void hopperUpdateEnabledT(W &world, Pos pos, const BlockState &state) {
  const bool shouldBeEnabled = !world.hasNeighborSignal(pos);
  const bool currentlyEnabled = state.getView("enabled", "true") == "true";
  if (shouldBeEnabled != currentlyEnabled) {
    world.setBlock(
        pos, state.with("enabled", shouldBeEnabled ? "true" : "false"), 2);
  }
  if (shouldBeEnabled)
    MechanismWorldTraits<W>::wakeHopper(world, pos);
}

template <class W>
inline void hopperOnPlaceT(W &world, Pos pos, const BlockState &state,
                           const BlockState &oldState, bool) {
  MechanismWorldTraits<W>::ensureContainerBlockEntity(world, pos, state);
  if (!oldState.sameBlock(state))
    hopperUpdateEnabledT(world, pos, state);
}

template <class W>
inline void hopperNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                   const BlockRef &, bool) {
  hopperUpdateEnabledT(world, pos, state);
  MechanismWorldTraits<W>::wakeHopper(world, pos);
}

// ---- Dispenser / Dropper ----
template <class W>
inline void dispenserNeighborChangedT(W &world, Pos pos,
                                      const BlockState &state, const BlockRef &,
                                      bool) {
  const bool powered = world.hasNeighborSignal(pos) ||
#ifdef TUFF_CARPET
                       carpet::hasQuasiSignal(world, pos);
#else
                       world.hasNeighborSignal(pos.relative(Direction::Up));
#endif
  const bool triggered = state.getView("triggered", "false") == "true";
  if (powered && !triggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
  } else if (!powered && triggered) {
    world.setBlock(pos, state.with("triggered", "false"), 2);
  }
}

// ---- CrafterBlock ----
template <class W>
inline void crafterNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                    const BlockRef &, bool) {
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  const bool isTriggered = state.getView("triggered", "false") == "true";
  if (shouldTrigger && !isTriggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
    MechanismWorldTraits<W>::setCrafterTriggered(world, pos, true);
  } else if (!shouldTrigger && isTriggered) {
    world.setBlock(
        pos, state.with("triggered", "false").with("crafting", "false"), 2);
    MechanismWorldTraits<W>::setCrafterTriggered(world, pos, false);
  }
}

// ---- CopperGolemStatueBlock ----
template <class W>
inline void copperGolemStatueAffectRemovalT(W &world, Pos pos,
                                            const BlockState &state, bool) {
  MechanismWorldTraits<W>::updateNeighbourForOutputSignal(world, pos,
                                                          state.block());
}

} // namespace tuff::mechanism_sim
