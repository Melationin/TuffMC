// `PointedDripstoneBlock`、`BuddingAmethystBlock` 与 `WeatheringCopper` 随机刻实现。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {
namespace {

// ---------------------------------------------------------------------------
// PointedDripstoneBlock
// ---------------------------------------------------------------------------
bool dripIsPointedWithDir(const BlockState &s, std::string_view dir) {
  return s.is(Blocks::POINTED_DRIPSTONE) &&
         s.getView("vertical_direction") == dir;
}

bool dripIsTip(const BlockState &s, bool includeMerged) {
  if (!s.is(Blocks::POINTED_DRIPSTONE))
    return false;
  const auto thickness = s.getView("thickness");
  return thickness == "tip" || (includeMerged && thickness == "tip_merge");
}

bool dripIsUnmergedTipWithDir(const BlockState &s, std::string_view dir) {
  return dripIsTip(s, false) && s.getView("vertical_direction") == dir;
}

bool dripCanDrip(const BlockState &s) {
  return dripIsPointedWithDir(s, "down") && s.getView("thickness") == "tip" &&
         s.getView("waterlogged") != "true";
}

bool dripIsStalactiteStartPos(RandomTickAccess &level, const BlockState &s,
                              Pos pos) {
  return dripIsPointedWithDir(s, "down") &&
         !level.getBlock(pos.relative(Direction::Up))
              .is(Blocks::POINTED_DRIPSTONE);
}

bool dripCanDripThrough(RandomTickAccess &level, Pos pos, const BlockState &s) {
  if (s.isAir())
    return true;
  if (level.isSolidRender(s))
    return false;
  if (!fluidStateOf(s).isEmpty())
    return false;
  return !level.hasCollisionIntersecting(pos, 7.0, 0.0, 7.0, 9.0, 16.0, 9.0);
}

bool dripValidPlacement(RandomTickAccess &level, Pos pos,
                        Direction tipDirection) {
  const Pos behindPos = pos.relative(opposite(tipDirection));
  const BlockState behindState = level.getBlock(behindPos);
  const std::string_view dirView =
      tipDirection == Direction::Down ? "down" : "up";
  return level.isFaceSturdy(behindPos, behindState, tipDirection) ||
         dripIsPointedWithDir(behindState, dirView);
}

template <class PathPred, class TargetPred>
std::optional<Pos> findBlockVertical(RandomTickAccess &level, Pos pos,
                                     Direction stepDir, PathPred &&pathPred,
                                     TargetPred &&targetPred, int maxSteps) {
  Pos cur = pos;
  for (int i = 1; i < maxSteps; ++i) {
    cur = cur.relative(stepDir);
    const BlockState state = level.getBlock(cur);
    if (targetPred(state))
      return cur;
    if (!level.isInsideBuildHeight(cur.y) || !pathPred(cur, state))
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<Pos> dripFindTip(RandomTickAccess &level, const BlockState &s,
                               Pos pos, int maxSearch, bool includeMerged) {
  if (dripIsTip(s, includeMerged))
    return pos;
  const std::string_view tipDirView = s.getView("vertical_direction");
  const Direction searchDir =
      tipDirView == "down" ? Direction::Down : Direction::Up;
  return findBlockVertical(
      level, pos, searchDir,
      [&](Pos, const BlockState &cur) {
        return dripIsPointedWithDir(cur, tipDirView);
      },
      [&](const BlockState &cur) { return dripIsTip(cur, includeMerged); },
      maxSearch);
}

void createDripstone(RandomTickAccess &level, Pos pos,
                     std::string_view tipDirection,
                     std::string_view thickness) {
  const auto isWater = level.isWaterFluid(pos);
  const bool waterlogged =
      isWater && *isWater &&
      fluidStateOf(level.getBlock(pos)).getType().is(Fluids::water());
  const BlockState next =
      Blocks::POINTED_DRIPSTONE.defaultState()
          .with("vertical_direction", tipDirection)
          .with("thickness", thickness)
          .with("waterlogged", waterlogged ? "true" : "false");
  level.setBlock(pos, next, 3);
}

void dripCreateMergedTips(RandomTickAccess &level, const BlockState &tipState,
                          Pos tipPos) {
  Pos stalactitePos = tipPos;
  Pos stalagmitePos = tipPos;
  if (tipState.getView("vertical_direction") == "up")
    stalactitePos = tipPos.relative(Direction::Up);
  else
    stalagmitePos = tipPos.relative(Direction::Down);
  createDripstone(level, stalactitePos, "down", "tip_merge");
  createDripstone(level, stalagmitePos, "up", "tip_merge");
}

void dripGrow(RandomTickAccess &level, Pos growFromPos,
              Direction growToDirection) {
  const Pos targetPos = growFromPos.relative(growToDirection);
  const BlockState existing = level.getBlock(targetPos);
  const std::string_view oppView =
      growToDirection == Direction::Down ? "up" : "down";
  const std::string_view toView =
      growToDirection == Direction::Down ? "down" : "up";
  if (dripIsUnmergedTipWithDir(existing, oppView)) {
    dripCreateMergedTips(level, existing, targetPos);
  } else if (existing.isAir() || existing.is(Blocks::WATER)) {
    createDripstone(level, targetPos, toView, "tip");
  }
}

bool dripCanTipGrow(RandomTickAccess &level, const BlockState &tipState,
                    Pos tipPos) {
  const Direction growDir = tipState.getView("vertical_direction") == "down"
                                ? Direction::Down
                                : Direction::Up;
  const Pos growPos = tipPos.relative(growDir);
  const BlockState atGrow = level.getBlock(growPos);
  if (!fluidStateOf(atGrow).isEmpty())
    return false;
  if (atGrow.isAir())
    return true;
  const std::string_view oppView =
      growDir == Direction::Down ? "up" : "down";
  return dripIsUnmergedTipWithDir(atGrow, oppView);
}

bool dripCanReceiveFluid(const BlockState &cauldronState, const Fluid &fluid) {
  if (cauldronState.is(Blocks::CAULDRON))
    return true;
  if (cauldronState.is(Blocks::WATER_CAULDRON))
    return fluid.is(Fluids::water());
  return false;
}

void dripMaybeTransferFluid(RandomTickAccess &level, const BlockState &state,
                            Pos pos, float randomValue) {
  if (randomValue > 0.17578125f && randomValue > 0.05859375f)
    return;
  if (!dripIsStalactiteStartPos(level, state, pos))
    return;
  const std::string_view tipDirView = state.getView("vertical_direction");
  const Direction oppDir =
      tipDirView == "down" ? Direction::Up : Direction::Down;
  const auto rootPos = findBlockVertical(
      level, pos, oppDir,
      [&](Pos, const BlockState &cur) {
        return dripIsPointedWithDir(cur, tipDirView);
      },
      [](const BlockState &cur) {
        return !cur.is(Blocks::POINTED_DRIPSTONE);
      },
      11);
  if (!rootPos)
    return;
  const Pos abovePos = rootPos->relative(Direction::Up);
  const BlockState aboveState = level.getBlock(abovePos);
  const Fluid *fluid = &Fluids::empty();
  const bool mudWater = aboveState.is(Blocks::MUD) && !level.waterEvaporates();
  if (mudWater) {
    fluid = &Fluids::water();
  } else {
    fluid = &fluidStateOf(aboveState).getType();
  }
  float transferProb = 0.0f;
  if (fluid->is(Fluids::water()))
    transferProb = 0.17578125f;
  else if (fluid->is(Fluids::lava()))
    transferProb = 0.05859375f;
  else
    return;
  if (randomValue >= transferProb)
    return;
  const auto tipPos = dripFindTip(level, state, pos, 11, false);
  if (!tipPos)
    return;
  if (mudWater && fluid->is(Fluids::water())) {
    level.setBlockAndUpdate(abovePos, Blocks::CLAY.defaultState());
    return;
  }
  const auto cauldronPos = findBlockVertical(
      level, *tipPos, Direction::Down,
      [&](Pos p, const BlockState &s) {
        return dripCanDripThrough(level, p, s);
      },
      [&](const BlockState &s) { return dripCanReceiveFluid(s, *fluid); }, 11);
  if (cauldronPos) {
    const int fallDistance = tipPos->y - cauldronPos->y;
    const int delay = 50 + fallDistance;
    level.scheduleTick(*cauldronPos, level.getBlock(*cauldronPos).name(),
                       delay);
  }
}

void dripGrowStalactiteOrStalagmite(RandomTickAccess &level,
                                    const BlockState &startState, Pos startPos,
                                    Random &random) {
  const BlockState rootState =
      level.getBlock(startPos.relative(Direction::Up));
  const BlockState twoAboveState =
      level.getBlock({startPos.x, startPos.y + 2, startPos.z});
  const FluidState fs = fluidStateOf(twoAboveState);
  if (!rootState.is(Blocks::DRIPSTONE_BLOCK) ||
      !fs.getType().is(Fluids::water()) || !fs.isSource())
    return;
  const auto tipPos = dripFindTip(level, startState, startPos, 7, false);
  if (!tipPos)
    return;
  const BlockState tipState = level.getBlock(*tipPos);
  if (!dripCanDrip(tipState) || !dripCanTipGrow(level, tipState, *tipPos))
    return;
  if (random.nextInt(2) == 0) {
    dripGrow(level, *tipPos, Direction::Down);
    return;
  }
  Pos p = *tipPos;
  for (int i = 0; i < 10; ++i) {
    p = p.relative(Direction::Down);
    const BlockState s = level.getBlock(p);
    if (!fluidStateOf(s).isEmpty())
      return;
    if (dripIsUnmergedTipWithDir(s, "up") && dripCanTipGrow(level, s, p)) {
      dripGrow(level, p, Direction::Up);
      return;
    }
    const Pos below = p.relative(Direction::Down);
    if (dripValidPlacement(level, p, Direction::Up) &&
        !fluidStateOf(level.getBlock(below)).getType().is(Fluids::water())) {
      dripGrow(level, below, Direction::Up);
      return;
    }
    if (!dripCanDripThrough(level, p, s))
      return;
  }
}

RandomTickResult pointedDripstoneRandomTick(RandomTickAccess &level, Pos pos,
                                            const BlockState &state,
                                            Random &random) {
  dripMaybeTransferFluid(level, state, pos, random.nextFloat());
  if (random.nextFloat() < 0.011377778f &&
      dripIsStalactiteStartPos(level, state, pos)) {
    dripGrowStalactiteOrStalagmite(level, state, pos, random);
  }
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// BuddingAmethystBlock
// ---------------------------------------------------------------------------
RandomTickResult buddingAmethystRandomTick(RandomTickAccess &level, Pos pos,
                                           const BlockState &, Random &random) {
  if (random.nextInt(5) != 0)
    return RandomTickResult::Applied;
  const Direction dir =
      detail::kAllDirections[static_cast<std::size_t>(random.nextInt(6))];
  const Pos growPos = pos.relative(dir);
  const BlockState rel = level.getBlock(growPos);
  const Block *nextStage = nullptr;
  const FluidState relFluid = fluidStateOf(rel);
  if (rel.isAir() || (rel.is(Blocks::WATER) && relFluid.isFull())) {
    nextStage = &Blocks::SMALL_AMETHYST_BUD;
  } else if (rel.is(Blocks::SMALL_AMETHYST_BUD) &&
             rel.getView("facing") == directionName(dir)) {
    nextStage = &Blocks::MEDIUM_AMETHYST_BUD;
  } else if (rel.is(Blocks::MEDIUM_AMETHYST_BUD) &&
             rel.getView("facing") == directionName(dir)) {
    nextStage = &Blocks::LARGE_AMETHYST_BUD;
  } else if (rel.is(Blocks::LARGE_AMETHYST_BUD) &&
             rel.getView("facing") == directionName(dir)) {
    nextStage = &Blocks::AMETHYST_CLUSTER;
  }
  if (nextStage) {
    const bool waterlogged = relFluid.getType().is(Fluids::water());
    level.setBlockAndUpdate(
        growPos, nextStage->defaultState()
                     .with("facing", directionName(dir))
                     .with("waterlogged", waterlogged ? "true" : "false"));
  }
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// ChangeOverTimeBlock / WeatheringCopper
// ---------------------------------------------------------------------------
struct CopperStageEntry {
  const Block *block = nullptr;
  std::uint8_t age = 0; // 0=unaffected, 1=exposed, 2=weathered, 3=oxidized
  const Block *next = nullptr;
};

constexpr CopperStageEntry kCopperStages[] = {
    {&Blocks::COPPER_BLOCK, 0, &Blocks::EXPOSED_COPPER},
    {&Blocks::EXPOSED_COPPER, 1, &Blocks::WEATHERED_COPPER},
    {&Blocks::WEATHERED_COPPER, 2, &Blocks::OXIDIZED_COPPER},
    {&Blocks::OXIDIZED_COPPER, 3, nullptr},

    {&Blocks::CUT_COPPER, 0, &Blocks::EXPOSED_CUT_COPPER},
    {&Blocks::EXPOSED_CUT_COPPER, 1, &Blocks::WEATHERED_CUT_COPPER},
    {&Blocks::WEATHERED_CUT_COPPER, 2, &Blocks::OXIDIZED_CUT_COPPER},
    {&Blocks::OXIDIZED_CUT_COPPER, 3, nullptr},

    {&Blocks::CHISELED_COPPER, 0, &Blocks::EXPOSED_CHISELED_COPPER},
    {&Blocks::EXPOSED_CHISELED_COPPER, 1, &Blocks::WEATHERED_CHISELED_COPPER},
    {&Blocks::WEATHERED_CHISELED_COPPER, 2, &Blocks::OXIDIZED_CHISELED_COPPER},
    {&Blocks::OXIDIZED_CHISELED_COPPER, 3, nullptr},

    {&Blocks::CUT_COPPER_SLAB, 0, &Blocks::EXPOSED_CUT_COPPER_SLAB},
    {&Blocks::EXPOSED_CUT_COPPER_SLAB, 1, &Blocks::WEATHERED_CUT_COPPER_SLAB},
    {&Blocks::WEATHERED_CUT_COPPER_SLAB, 2, &Blocks::OXIDIZED_CUT_COPPER_SLAB},
    {&Blocks::OXIDIZED_CUT_COPPER_SLAB, 3, nullptr},

    {&Blocks::CUT_COPPER_STAIRS, 0, &Blocks::EXPOSED_CUT_COPPER_STAIRS},
    {&Blocks::EXPOSED_CUT_COPPER_STAIRS, 1, &Blocks::WEATHERED_CUT_COPPER_STAIRS},
    {&Blocks::WEATHERED_CUT_COPPER_STAIRS, 2, &Blocks::OXIDIZED_CUT_COPPER_STAIRS},
    {&Blocks::OXIDIZED_CUT_COPPER_STAIRS, 3, nullptr},

    {&Blocks::COPPER_DOOR, 0, &Blocks::EXPOSED_COPPER_DOOR},
    {&Blocks::EXPOSED_COPPER_DOOR, 1, &Blocks::WEATHERED_COPPER_DOOR},
    {&Blocks::WEATHERED_COPPER_DOOR, 2, &Blocks::OXIDIZED_COPPER_DOOR},
    {&Blocks::OXIDIZED_COPPER_DOOR, 3, nullptr},

    {&Blocks::COPPER_TRAPDOOR, 0, &Blocks::EXPOSED_COPPER_TRAPDOOR},
    {&Blocks::EXPOSED_COPPER_TRAPDOOR, 1, &Blocks::WEATHERED_COPPER_TRAPDOOR},
    {&Blocks::WEATHERED_COPPER_TRAPDOOR, 2, &Blocks::OXIDIZED_COPPER_TRAPDOOR},
    {&Blocks::OXIDIZED_COPPER_TRAPDOOR, 3, nullptr},

    {&Blocks::COPPER_BARS, 0, &Blocks::EXPOSED_COPPER_BARS},
    {&Blocks::EXPOSED_COPPER_BARS, 1, &Blocks::WEATHERED_COPPER_BARS},
    {&Blocks::WEATHERED_COPPER_BARS, 2, &Blocks::OXIDIZED_COPPER_BARS},
    {&Blocks::OXIDIZED_COPPER_BARS, 3, nullptr},

    {&Blocks::COPPER_GRATE, 0, &Blocks::EXPOSED_COPPER_GRATE},
    {&Blocks::EXPOSED_COPPER_GRATE, 1, &Blocks::WEATHERED_COPPER_GRATE},
    {&Blocks::WEATHERED_COPPER_GRATE, 2, &Blocks::OXIDIZED_COPPER_GRATE},
    {&Blocks::OXIDIZED_COPPER_GRATE, 3, nullptr},

    {&Blocks::COPPER_BULB, 0, &Blocks::EXPOSED_COPPER_BULB},
    {&Blocks::EXPOSED_COPPER_BULB, 1, &Blocks::WEATHERED_COPPER_BULB},
    {&Blocks::WEATHERED_COPPER_BULB, 2, &Blocks::OXIDIZED_COPPER_BULB},
    {&Blocks::OXIDIZED_COPPER_BULB, 3, nullptr},

    {&Blocks::COPPER_LANTERN, 0, &Blocks::EXPOSED_COPPER_LANTERN},
    {&Blocks::EXPOSED_COPPER_LANTERN, 1, &Blocks::WEATHERED_COPPER_LANTERN},
    {&Blocks::WEATHERED_COPPER_LANTERN, 2, &Blocks::OXIDIZED_COPPER_LANTERN},
    {&Blocks::OXIDIZED_COPPER_LANTERN, 3, nullptr},

    {&Blocks::COPPER_CHEST, 0, &Blocks::EXPOSED_COPPER_CHEST},
    {&Blocks::EXPOSED_COPPER_CHEST, 1, &Blocks::WEATHERED_COPPER_CHEST},
    {&Blocks::WEATHERED_COPPER_CHEST, 2, &Blocks::OXIDIZED_COPPER_CHEST},
    {&Blocks::OXIDIZED_COPPER_CHEST, 3, nullptr},

    {&Blocks::COPPER_GOLEM_STATUE, 0, &Blocks::EXPOSED_COPPER_GOLEM_STATUE},
    {&Blocks::EXPOSED_COPPER_GOLEM_STATUE, 1,
     &Blocks::WEATHERED_COPPER_GOLEM_STATUE},
    {&Blocks::WEATHERED_COPPER_GOLEM_STATUE, 2,
     &Blocks::OXIDIZED_COPPER_GOLEM_STATUE},
    {&Blocks::OXIDIZED_COPPER_GOLEM_STATUE, 3, nullptr},

    {&Blocks::LIGHTNING_ROD, 0, &Blocks::EXPOSED_LIGHTNING_ROD},
    {&Blocks::EXPOSED_LIGHTNING_ROD, 1, &Blocks::WEATHERED_LIGHTNING_ROD},
    {&Blocks::WEATHERED_LIGHTNING_ROD, 2, &Blocks::OXIDIZED_LIGHTNING_ROD},
    {&Blocks::OXIDIZED_LIGHTNING_ROD, 3, nullptr},

    {&Blocks::COPPER_CHAIN, 0, &Blocks::EXPOSED_COPPER_CHAIN},
    {&Blocks::EXPOSED_COPPER_CHAIN, 1, &Blocks::WEATHERED_COPPER_CHAIN},
    {&Blocks::WEATHERED_COPPER_CHAIN, 2, &Blocks::OXIDIZED_COPPER_CHAIN},
    {&Blocks::OXIDIZED_COPPER_CHAIN, 3, nullptr},
};

const CopperStageEntry *findCopperStageRuntime(const Block &block) {
  static const std::vector<const CopperStageEntry *> kByIndex = [] {
    std::size_t maxIdx = 0;
    for (const auto &entry : kCopperStages)
      maxIdx = std::max<std::size_t>(maxIdx, entry.block->index());
    std::vector<const CopperStageEntry *> table(maxIdx + 1, nullptr);
    for (const auto &entry : kCopperStages)
      table[entry.block->index()] = &entry;
    return table;
  }();
  const std::size_t idx = block.index();
  return idx < kByIndex.size() ? kByIndex[idx] : nullptr;
}

BlockState transferProperties(const BlockState &from, const Block &toBlock) {
  BlockState out = toBlock.defaultState();
  for (const auto &prop : from.block().stateDefinition().properties()) {
    if (out.hasProperty(prop.name()))
      out = out.with(prop.name(), from.getView(prop.name()));
  }
  return out;
}

RandomTickResult weatheringCopperRandomTick(RandomTickAccess &level, Pos pos,
                                            const BlockState &state,
                                            Random &random) {
  if (state.block().isDoor() && state.getView("half", "lower") != "lower")
    return RandomTickResult::Applied;
  if (state.block().isChest() &&
      (state.getView("type", "single") == "right" ||
       level.isContainerOpen(pos))) {
    return RandomTickResult::Applied;
  }
  const CopperStageEntry *own = findCopperStageRuntime(state.block());
  if (!own || !own->next)
    return RandomTickResult::Applied;
  if (random.nextFloat() >= 0.05688889f)
    return RandomTickResult::Applied;
  int sameAgeCount = 0;
  int olderCount = 0;
  for (int dx = -4; dx <= 4; ++dx) {
    const int remX = 4 - std::abs(dx);
    for (int dy = -remX; dy <= remX; ++dy) {
      const int remY = remX - std::abs(dy);
      for (int dz = -remY; dz <= remY; ++dz) {
        if (dx == 0 && dy == 0 && dz == 0)
          continue;
        const CopperStageEntry *neighbor = findCopperStageRuntime(
            level.getBlock({pos.x + dx, pos.y + dy, pos.z + dz}).block());
        if (!neighbor)
          continue;
        if (neighbor->age < own->age)
          return RandomTickResult::Applied;
        if (neighbor->age > own->age)
          ++olderCount;
        else
          ++sameAgeCount;
      }
    }
  }
  const float chance = static_cast<float>(olderCount + 1) /
                       static_cast<float>(olderCount + sameAgeCount + 1);
  const float modifier = (own->age == 0) ? 0.75f : 1.0f;
  const float actualChance = chance * chance * modifier;
  if (random.nextFloat() < actualChance) {
    level.setBlockAndUpdate(pos, transferProperties(state, *own->next));
    if (state.block().isDoor()) {
      const Pos abovePos = pos.relative(Direction::Up);
      const BlockState aboveState = level.getBlock(abovePos);
      if (aboveState.block().isDoor() &&
          aboveState.getView("half", "lower") == "upper") {
        level.setBlockAndUpdate(abovePos,
                                transferProperties(aboveState, *own->next));
      }
    }
  }
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// AmethystClusterBlock（含 3 种紫水晶芽：`AmethystClusterBlock.java`）
// ---------------------------------------------------------------------------
bool isAmethystClusterOrBud(const Block &block) noexcept {
  return &block == &Blocks::AMETHYST_CLUSTER ||
         &block == &Blocks::LARGE_AMETHYST_BUD ||
         &block == &Blocks::MEDIUM_AMETHYST_BUD ||
         &block == &Blocks::SMALL_AMETHYST_BUD;
}

bool amethystClusterCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction facing = directionOf(state, Direction::Up);
  const Pos supportPos = pos.relative(opposite(facing));
  return faceSturdy(world, supportPos, world.getBlock(supportPos), facing);
}

BlockState amethystClusterUpdateShape(World &world, Pos pos,
                                      const BlockState &state,
                                      Direction direction, Pos,
                                      const BlockState &) {
  if (waterloggedOf(state)) {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }
  const Direction facing = directionOf(state, Direction::Up);
  if (direction == opposite(facing) &&
      !amethystClusterCanSurvive(world, pos, state)) {
    return airState();
  }
  return state;
}

std::optional<BlockState>
amethystClusterGetStateForPlacement(World &world, const Block &block,
                                    const BlockPlaceContext &ctx) {
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("facing", directionName(ctx.clickedFace)));
}

} // namespace

namespace detail {

void bindDripstoneAndCrystalBehaviours(Block &block, BlockBehaviours &b) {
  if (isAmethystClusterOrBud(block))
    b.updateShape = &amethystClusterUpdateShape;
}

void bindDripstoneAndCrystalInteractions(Block &block,
                                         BlockInteractionBehaviours &i) {
  if (isAmethystClusterOrBud(block)) {
    i.canSurvive = &amethystClusterCanSurvive;
    i.getStateForPlacement = &amethystClusterGetStateForPlacement;
  }
}

void bindDripstoneAndCrystalRandomTick(Block &block, BlockBehaviours &b) {
  if (&block == &Blocks::POINTED_DRIPSTONE) {
    b.randomTick = &pointedDripstoneRandomTick;
    return;
  }
  if (&block == &Blocks::BUDDING_AMETHYST) {
    b.randomTick = &buddingAmethystRandomTick;
    return;
  }
  // 注册期 SIOF 安全查表：仅比较/哈希 `&Blocks::*` 链接期指针，不解引用其他 Block。
  static const phmap::flat_hash_map<const Block *, bool> kHasNextCopperStage =
      [] {
        phmap::flat_hash_map<const Block *, bool> map;
        map.reserve(std::size(kCopperStages));
        for (const auto &entry : kCopperStages)
          map.emplace(entry.block, entry.next != nullptr);
        return map;
      }();
  if (const auto it = kHasNextCopperStage.find(&block);
      it != kHasNextCopperStage.end() && it->second) {
    b.randomTick = &weatheringCopperRandomTick;
  }
}

} // namespace detail
} // namespace tuff
