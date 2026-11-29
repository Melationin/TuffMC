// `GrowingPlantBlock`、`VineBlock`、`KelpBlock`、`CaveVinesBlock`、`WeepingVinesBlock`、
// `TwistingVinesBlock`、`BambooStalkBlock`、`BambooSaplingBlock`、`CactusBlock`、
// `SugarCaneBlock`、`ChorusPlantBlock` 与 `ChorusFlowerBlock` 实现。

#include "world/block/blocks/block_families_internal.hpp"
#include "redstone/core/shapes.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace redstone {
namespace {

// ---------------------------------------------------------------------------
// updateShape / tick 回调
// ---------------------------------------------------------------------------
bool chorusPlantCanSurvive(World &world, Pos pos) {
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool blockAboveOrBelow =
      !world.getBlock(pos.relative(Direction::Up)).isAir() &&
      !belowState.isAir();
  for (Direction d :
       {Direction::North, Direction::East, Direction::South, Direction::West}) {
    const Pos neighborPos = pos.relative(d);
    const BlockState neighborState = world.getBlock(neighborPos);
    if (neighborState.is(Blocks::CHORUS_PLANT)) {
      if (blockAboveOrBelow)
        return false;
      const BlockState below =
          world.getBlock(neighborPos.relative(Direction::Down));
      if (below.is(Blocks::CHORUS_PLANT) ||
          world.hasBlockTag(below, "minecraft:supports_chorus_plant")
              .value_or(false)) {
        return true;
      }
    }
  }
  return belowState.is(Blocks::CHORUS_PLANT) ||
         world.hasBlockTag(belowState, "minecraft:supports_chorus_plant")
             .value_or(false);
}

BlockState chorusPlantUpdateShape(World &world, Pos p, const BlockState &state,
                                  Direction dirToNeighbor, Pos,
                                  const BlockState &neighborState) {
  if (!chorusPlantCanSurvive(world, p)) {
    world.scheduleTick(p, Blocks::CHORUS_PLANT.name(), 1);
    return state;
  }
  const bool connect =
      neighborState.is(Blocks::CHORUS_PLANT) ||
      neighborState.is(Blocks::CHORUS_FLOWER) ||
      (dirToNeighbor == Direction::Down &&
       world.hasBlockTag(neighborState, "minecraft:supports_chorus_plant")
           .value_or(false));
  const std::string propName = directionName(dirToNeighbor);
  return state.hasProperty(propName)
             ? state.with(propName, connect ? "true" : "false")
             : state;
}

void chorusPlantTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!chorusPlantCanSurvive(world, pos)) {
    world.dropBlockLoot(pos, world.getBlock(pos));
    world.removeBlock(pos, false);
  }
}

bool kelpCanSurvive(World &world, Pos pos) {
  const Pos attachedToPos = pos.relative(Direction::Down);
  const BlockState attachedToState = world.getBlock(attachedToPos);
  if (world.hasBlockTag(attachedToState, "minecraft:cannot_support_kelp")
          .value_or(false))
    return false;
  if (attachedToState.is(Blocks::KELP) ||
      attachedToState.is(Blocks::KELP_PLANT))
    return true;
  return faceSturdy(world, attachedToPos, attachedToState, Direction::Up);
}

void kelpTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!kelpCanSurvive(world, pos))
    detail::destroyBlockWithFluidFallback(world, pos, true);
}

bool cactusCanSurviveWorld(World &world, Pos pos) {
  for (Direction d : detail::kHorizontalDirections) {
    const BlockState neighbor = world.getBlock(pos.relative(d));
    if (blocksMotion(neighbor) ||
        fluidStateOf(neighbor).getType().is(Fluids::lava()))
      return false;
  }
  const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
  const bool belowOk =
      belowState.is(Blocks::CACTUS) ||
      world.hasBlockTag(belowState, "minecraft:supports_cactus")
          .value_or(false);
  return belowOk && !isLiquidBlock(world.getBlock(pos.relative(Direction::Up)));
}

void cactusTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!cactusCanSurviveWorld(world, pos))
    detail::destroyBlockWithFluidFallback(world, pos, true);
}

bool sugarCaneCanSurvive(World &world, Pos pos) {
  const Pos below = pos.relative(Direction::Down);
  const BlockState stateBelow = world.getBlock(below);
  if (stateBelow.is(Blocks::SUGAR_CANE))
    return true;
  if (!world.hasBlockTag(stateBelow, "minecraft:supports_sugar_cane")
           .value_or(false))
    return false;
  for (Direction d : detail::kHorizontalDirections) {
    const BlockState blockState = world.getBlock(below.relative(d));
    const FluidState fluidState = fluidStateOf(blockState);
    if (fluidHasTag(fluidState.getType(), FluidTag::Water) ||
        world.hasBlockTag(blockState,
                          "minecraft:supports_sugar_cane_adjacently")
            .value_or(false))
      return true;
  }
  return false;
}

void sugarCaneTick(World &world, Pos pos, const BlockState &, Random &) {
  if (!sugarCaneCanSurvive(world, pos))
    detail::destroyBlockWithFluidFallback(world, pos, true);
}

// ---------------------------------------------------------------------------
// randomTick 回调
// ---------------------------------------------------------------------------
bool vineIsAcceptableNeighbour(RandomTickAccess &level, Pos neighbourPos,
                               Direction directionToNeighbour) {
  const BlockState neighbourState = level.getBlock(neighbourPos);
  return level.isFaceFullBlockSupportOrCollision(neighbourPos, neighbourState,
                                                 directionToNeighbour);
}

bool vineCanSupportAtFace(RandomTickAccess &level, Pos pos,
                          Direction direction) {
  if (direction == Direction::Down)
    return false;
  const Pos rel = pos.relative(direction);
  if (vineIsAcceptableNeighbour(level, rel, direction))
    return true;
  if (direction == Direction::Up)
    return false;
  const std::string_view prop = detail::facePropertyName(direction);
  const BlockState above = level.getBlock(pos.relative(Direction::Up));
  return above.is(Blocks::VINE) && above.getView(prop) == "true";
}

bool vineHasHorizontalConnection(const BlockState &state) {
  return state.getView("north") == "true" || state.getView("east") == "true" ||
         state.getView("south") == "true" || state.getView("west") == "true";
}

bool vineCanSpread(RandomTickAccess &level, Pos pos) {
  int max = 5;
  for (int x = pos.x - 4; x <= pos.x + 4; ++x) {
    for (int y = pos.y - 1; y <= pos.y + 1; ++y) {
      for (int z = pos.z - 4; z <= pos.z + 4; ++z) {
        if (level.getBlock({x, y, z}).is(Blocks::VINE) && --max <= 0)
          return false;
      }
    }
  }
  return true;
}

BlockState vineCopyRandomFaces(const BlockState &from, BlockState to,
                               Random &random) {
  for (Direction d : detail::kHorizontalDirections) {
    if (random.nextInt(2) == 0) {
      const std::string_view prop = detail::facePropertyName(d);
      if (from.getView(prop) == "true")
        to = to.with(prop, "true");
    }
  }
  return to;
}

RandomTickResult vineRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random) {
  if (!level.spreadVinesEnabled() || random.nextInt(4) != 0)
    return RandomTickResult::Applied;
  const Direction testDir =
      detail::kAllDirections[static_cast<std::size_t>(random.nextInt(6))];
  const Pos abovePos = pos.relative(Direction::Up);
  const bool testIsHorizontal =
      testDir != Direction::Down && testDir != Direction::Up;
  if (testIsHorizontal &&
      state.getView(detail::facePropertyName(testDir)) != "true") {
    if (!vineCanSpread(level, pos))
      return RandomTickResult::Applied;
    const Pos testPos = pos.relative(testDir);
    const BlockState edgeState = level.getBlock(testPos);
    if (edgeState.isAir()) {
      const Direction cw = detail::clockwise(testDir);
      const Direction ccw = detail::counterClockwise(testDir);
      const std::string_view cwProp = detail::facePropertyName(cw);
      const std::string_view ccwProp = detail::facePropertyName(ccw);
      const bool cwHas = state.getView(cwProp) == "true";
      const bool ccwHas = state.getView(ccwProp) == "true";
      const Pos cwTestPos = testPos.relative(cw);
      const Pos ccwTestPos = testPos.relative(ccw);
      const BlockState def = Blocks::VINE.defaultState();
      if (cwHas && vineIsAcceptableNeighbour(level, cwTestPos, cw)) {
        level.setBlock(testPos, def.with(cwProp, "true"), 2);
      } else if (ccwHas && vineIsAcceptableNeighbour(level, ccwTestPos, ccw)) {
        level.setBlock(testPos, def.with(ccwProp, "true"), 2);
      } else {
        const Direction opp = opposite(testDir);
        const std::string_view oppProp = detail::facePropertyName(opp);
        if (cwHas && level.getBlock(cwTestPos).isAir() &&
            vineIsAcceptableNeighbour(level, pos.relative(cw), opp)) {
          level.setBlock(cwTestPos, def.with(oppProp, "true"), 2);
        } else if (ccwHas && level.getBlock(ccwTestPos).isAir() &&
                   vineIsAcceptableNeighbour(level, pos.relative(ccw), opp)) {
          level.setBlock(ccwTestPos, def.with(oppProp, "true"), 2);
        } else if (random.nextFloat() < 0.05f &&
                   vineIsAcceptableNeighbour(
                       level, testPos.relative(Direction::Up), Direction::Up)) {
          level.setBlock(testPos, def.with("up", "true"), 2);
        }
      }
    } else if (vineIsAcceptableNeighbour(level, testPos, testDir)) {
      level.setBlock(
          pos, state.with(detail::facePropertyName(testDir), "true"), 2);
    }
    return RandomTickResult::Applied;
  }

  if (testDir == Direction::Up && pos.y < level.maxBlockY()) {
    if (vineCanSupportAtFace(level, pos, testDir)) {
      level.setBlock(pos, state.with("up", "true"), 2);
      return RandomTickResult::Applied;
    }
    if (level.getBlock(abovePos).isAir()) {
      if (!vineCanSpread(level, pos))
        return RandomTickResult::Applied;
      BlockState aboveState = state;
      for (Direction d : detail::kHorizontalDirections) {
        if (random.nextInt(2) == 0 ||
            !vineIsAcceptableNeighbour(level, abovePos.relative(d), d)) {
          aboveState =
              aboveState.with(detail::facePropertyName(d), "false");
        }
      }
      if (vineHasHorizontalConnection(aboveState))
        level.setBlock(abovePos, aboveState, 2);
      return RandomTickResult::Applied;
    }
  }

  if (pos.y > level.minY()) {
    const Pos belowPos = pos.relative(Direction::Down);
    const BlockState belowState = level.getBlock(belowPos);
    if (belowState.isAir() || belowState.is(Blocks::VINE)) {
      const BlockState before =
          belowState.isAir() ? Blocks::VINE.defaultState() : belowState;
      const BlockState after = vineCopyRandomFaces(state, before, random);
      if (before != after && vineHasHorizontalConnection(after))
        level.setBlock(belowPos, after, 2);
    }
  }
  return RandomTickResult::Applied;
}

RandomTickResult growingPlantHeadRandomTick(RandomTickAccess &level, Pos pos,
                                            const BlockState &state,
                                            Random &random, Direction growthDir,
                                            double probability,
                                            bool caveVines) {
  const int age = detail::parseIntView(state.getView("age"), 25);
  if (age >= 25 || random.nextDouble() >= probability)
    return RandomTickResult::Applied;
  const Pos growthPos = pos.relative(growthDir);
  const BlockState target = level.getBlock(growthPos);
  const bool canGrow =
      state.is(Blocks::KELP) ? target.is(Blocks::WATER) : target.isAir();
  if (!canGrow)
    return RandomTickResult::Applied;
  BlockState next = state.with("age", detail::intDigitView(age + 1));
  if (caveVines)
    next = next.with("berries", random.nextFloat() < 0.11f ? "true" : "false");
  level.setBlockAndUpdate(growthPos, next);
  return RandomTickResult::Applied;
}

RandomTickResult bambooStalkRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state,
                                       Random &random) {
  if (state.getView("stage") != "0")
    return RandomTickResult::Applied;
  if (random.nextInt(3) != 0)
    return RandomTickResult::Applied;
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(above);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness < 9)
    return RandomTickResult::Applied;
  int heightBelow = 0;
  while (heightBelow < 16 &&
         level.getBlock({pos.x, pos.y - (heightBelow + 1), pos.z})
             .is(Blocks::BAMBOO)) {
    ++heightBelow;
  }
  const int height = heightBelow + 1;
  if (height >= 16)
    return RandomTickResult::Applied;
  const BlockState below = level.getBlock(pos.relative(Direction::Down));
  const Pos twoBelowPos{pos.x, pos.y - 2, pos.z};
  const BlockState twoBelow = level.getBlock(twoBelowPos);
  std::string_view leaves = "none";
  if (height >= 1) {
    if (!below.is(Blocks::BAMBOO) || below.getView("leaves") == "none") {
      leaves = "small";
    } else if (below.is(Blocks::BAMBOO) && below.getView("leaves") != "none") {
      leaves = "large";
      if (twoBelow.is(Blocks::BAMBOO)) {
        level.setBlock(pos.relative(Direction::Down),
                       below.with("leaves", "small"), 3);
        level.setBlock(twoBelowPos, twoBelow.with("leaves", "none"), 3);
      }
    }
  }
  const std::string_view age =
      (state.getView("age") != "1" && !twoBelow.is(Blocks::BAMBOO)) ? "0" : "1";
  const std::string_view stage =
      ((height < 11 || random.nextFloat() >= 0.25f) && height != 15) ? "0"
                                                                     : "1";
  level.setBlock(above, Blocks::BAMBOO.defaultState()
                            .with("age", age)
                            .with("leaves", leaves)
                            .with("stage", stage),
                 3);
  return RandomTickResult::Applied;
}

RandomTickResult bambooSaplingRandomTick(RandomTickAccess &level, Pos pos,
                                         const BlockState &, Random &random) {
  if (random.nextInt(3) != 0)
    return RandomTickResult::Applied;
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  const auto brightness = level.maxLocalRawBrightness(above);
  if (!brightness)
    return RandomTickResult::Unsupported;
  if (*brightness >= 9) {
    level.setBlock(above, Blocks::BAMBOO.defaultState().with("leaves", "small"),
                   3);
  }
  return RandomTickResult::Applied;
}

RandomTickResult sugarCaneRandomTick(RandomTickAccess &level, Pos pos,
                                     const BlockState &state, Random &) {
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  int height = 1;
  while (level.getBlock({pos.x, pos.y - height, pos.z}).is(Blocks::SUGAR_CANE))
    ++height;
  if (height >= 3)
    return RandomTickResult::Applied;
  const int age = detail::parseIntView(state.getView("age"), 0);
  if (age == 15) {
    level.setBlockAndUpdate(above, Blocks::SUGAR_CANE.defaultState());
    level.setBlock(pos, state.with("age", "0"), 260);
  } else {
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 260);
  }
  return RandomTickResult::Applied;
}

bool cactusCanSurviveRandom(RandomTickAccess &level, Pos pos) {
  for (Direction d : detail::kHorizontalDirections) {
    const Pos nPos = pos.relative(d);
    const BlockState n = level.getBlock(nPos);
    if (blocksMotion(n) || fluidStateOf(n).getType().is(Fluids::lava()))
      return false;
  }
  const BlockState below = level.getBlock(pos.relative(Direction::Down));
  const auto supports = level.hasBlockTag(below, "minecraft:supports_cactus");
  const bool validBelow = below.is(Blocks::CACTUS) || (supports && *supports);
  return validBelow &&
         !isLiquidBlock(level.getBlock(pos.relative(Direction::Up)));
}

RandomTickResult cactusRandomTick(RandomTickAccess &level, Pos pos,
                                  const BlockState &state, Random &random) {
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir())
    return RandomTickResult::Applied;
  int height = 1;
  const int age = detail::parseIntView(state.getView("age"), 0);
  while (level.getBlock({pos.x, pos.y - height, pos.z}).is(Blocks::CACTUS)) {
    if (++height == 3 && age == 15)
      return RandomTickResult::Applied;
  }
  if (age == 8 && cactusCanSurviveRandom(level, above)) {
    const double flowerChance = height >= 3 ? 0.25 : 0.1;
    if (random.nextDouble() <= flowerChance)
      level.setBlockAndUpdate(above, Blocks::CACTUS_FLOWER.defaultState());
  } else if (age == 15 && height < 3) {
    level.setBlockAndUpdate(above, Blocks::CACTUS.defaultState());
    const BlockState zeroed = state.with("age", "0");
    level.setBlock(pos, zeroed, 260);
    level.neighborChanged(above, Blocks::CACTUS.name());
  }
  if (age < 15)
    level.setBlock(pos, state.with("age", detail::intDigitView(age + 1)), 260);
  return RandomTickResult::Applied;
}

bool chorusAllNeighborsEmpty(const RandomTickAccess &level, Pos pos,
                             std::optional<Direction> ignore) {
  for (Direction dir : detail::kHorizontalDirections) {
    if ((!ignore || dir != *ignore) &&
        !level.getBlock(pos.relative(dir)).isAir())
      return false;
  }
  return true;
}

BlockState chorusPlantStateWithConnections(const RandomTickAccess &level,
                                           Pos pos) {
  const BlockState down = level.getBlock(pos.relative(Direction::Down));
  const BlockState up = level.getBlock(pos.relative(Direction::Up));
  const BlockState north = level.getBlock(pos.relative(Direction::North));
  const BlockState east = level.getBlock(pos.relative(Direction::East));
  const BlockState south = level.getBlock(pos.relative(Direction::South));
  const BlockState west = level.getBlock(pos.relative(Direction::West));
  auto isConn = [](const BlockState &s) {
    return s.is(Blocks::CHORUS_PLANT) || s.is(Blocks::CHORUS_FLOWER);
  };
  const bool downConn =
      isConn(down) ||
      level.hasBlockTag(down, "minecraft:supports_chorus_plant").value_or(false);
  return Blocks::CHORUS_PLANT.defaultState()
      .with("down", downConn ? "true" : "false")
      .with("up", isConn(up) ? "true" : "false")
      .with("north", isConn(north) ? "true" : "false")
      .with("east", isConn(east) ? "true" : "false")
      .with("south", isConn(south) ? "true" : "false")
      .with("west", isConn(west) ? "true" : "false");
}

RandomTickResult chorusFlowerRandomTick(RandomTickAccess &level, Pos pos,
                                        const BlockState &state,
                                        Random &random) {
  const Pos above = pos.relative(Direction::Up);
  if (!level.getBlock(above).isAir() || above.y > level.maxBlockY())
    return RandomTickResult::Applied;
  const int currentAge = detail::parseIntView(state.getView("age"), 5);
  if (currentAge >= 5)
    return RandomTickResult::Applied;

  bool growUpwards = false;
  bool pillarOnSupportBlock = false;
  const BlockState belowState = level.getBlock(pos.relative(Direction::Down));
  const auto supportsBelow =
      level.hasBlockTag(belowState, "minecraft:supports_chorus_flower");
  if (!supportsBelow)
    return RandomTickResult::Unsupported;
  if (*supportsBelow) {
    growUpwards = true;
  } else if (belowState.is(Blocks::CHORUS_PLANT)) {
    int height = 1;
    for (int i = 0; i < 4; ++i) {
      const BlockState testState =
          level.getBlock({pos.x, pos.y - (height + 1), pos.z});
      if (!testState.is(Blocks::CHORUS_PLANT)) {
        if (level.hasBlockTag(testState, "minecraft:supports_chorus_flower")
                .value_or(false)) {
          pillarOnSupportBlock = true;
        }
        break;
      }
      ++height;
    }
    if (height < 2 ||
        height <= random.nextInt(pillarOnSupportBlock ? 5 : 4)) {
      growUpwards = true;
    }
  } else if (belowState.isAir()) {
    growUpwards = true;
  }

  if (growUpwards && chorusAllNeighborsEmpty(level, above, std::nullopt) &&
      level.getBlock({pos.x, pos.y + 2, pos.z}).isAir()) {
    level.setBlock(pos, chorusPlantStateWithConnections(level, pos), 2);
    level.setBlock(
        above,
        Blocks::CHORUS_FLOWER.defaultState().with(
            "age", detail::intDigitView(currentAge)),
        2);
  } else if (currentAge < 4) {
    int numBranchAttempts = random.nextInt(4);
    if (pillarOnSupportBlock)
      ++numBranchAttempts;
    bool createdBranch = false;
    for (int i = 0; i < numBranchAttempts; ++i) {
      const Direction direction =
          detail::kHorizontalDirections[static_cast<std::size_t>(
              random.nextInt(4))];
      const Pos target = pos.relative(direction);
      if (level.getBlock(target).isAir() &&
          level.getBlock(target.relative(Direction::Down)).isAir() &&
          chorusAllNeighborsEmpty(level, target, opposite(direction))) {
        level.setBlock(target,
                       Blocks::CHORUS_FLOWER.defaultState().with(
                           "age", detail::intDigitView(currentAge + 1)),
                       2);
        createdBranch = true;
      }
    }
    if (createdBranch) {
      level.setBlock(pos, chorusPlantStateWithConnections(level, pos), 2);
    } else {
      level.setBlock(
          pos, Blocks::CHORUS_FLOWER.defaultState().with("age", "5"), 2);
    }
  } else {
    level.setBlock(pos, Blocks::CHORUS_FLOWER.defaultState().with("age", "5"),
                   2);
  }
  return RandomTickResult::Applied;
}

// ---------------------------------------------------------------------------
// BonemealableBlock 回调
// ---------------------------------------------------------------------------
bool bambooSaplingIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &) {
  return world.getBlock(pos.relative(Direction::Up)).isAir() &&
         detail::isInsideWorldY(world, pos.y + 1);
}

bool bambooSaplingBonemeal(World &world, Pos pos, const BlockState &) {
  world.setBlock(pos.relative(Direction::Up),
                 Blocks::BAMBOO.defaultState().with("leaves", "small"), 3);
  return true;
}

int bambooHeightAboveUpToMax(const World &world, Pos pos) {
  int height = 0;
  while (height < 16 &&
         world.getBlock(pos.relative(Direction::Up)).is(Blocks::BAMBOO)) {
    ++height;
    pos = pos.relative(Direction::Up);
  }
  return height;
}

int bambooHeightBelowUpToMax(const World &world, Pos pos) {
  int height = 0;
  while (height < 16 &&
         world.getBlock(pos.relative(Direction::Down)).is(Blocks::BAMBOO)) {
    ++height;
    pos = pos.relative(Direction::Down);
  }
  return height;
}

bool bambooStalkIsValidBonemealTarget(const World &world, Pos pos,
                                      const BlockState &) {
  const int heightAbove = bambooHeightAboveUpToMax(world, pos);
  const int heightBelow = bambooHeightBelowUpToMax(world, pos);
  const Pos topPos{pos.x, pos.y + heightAbove, pos.z};
  const Pos growthPos{pos.x, pos.y + heightAbove + 1, pos.z};
  return heightAbove + heightBelow + 1 < 16 &&
         world.getBlock(topPos).getView("stage") != "1" &&
         detail::isInsideWorldY(world, growthPos.y) &&
         world.getBlock(growthPos).isAir();
}

bool bambooStalkBonemeal(World &world, Pos pos, const BlockState &) {
  int heightAbove = bambooHeightAboveUpToMax(world, pos);
  const int heightBelow = bambooHeightBelowUpToMax(world, pos);
  int totalHeight = heightAbove + heightBelow + 1;
  const int newBamboo = 1 + world.random.nextInt(2);
  bool grewAny = false;
  for (int i = 0; i < newBamboo; ++i) {
    const Pos topPos{pos.x, pos.y + heightAbove, pos.z};
    const BlockState topState = world.getBlock(topPos);
    const Pos growthPos{topPos.x, topPos.y + 1, topPos.z};
    if (totalHeight >= 16 || topState.getView("stage") == "1" ||
        !world.getBlock(growthPos).isAir() ||
        !detail::isInsideWorldY(world, growthPos.y)) {
      break;
    }
    world.setBlock(topPos, topState.with("leaves", "small"), 3);
    world.setBlock(growthPos,
                   topState.with("leaves", "large")
                       .with("age", totalHeight >= 11 ? "true" : "false"),
                   3);
    ++heightAbove;
    ++totalHeight;
    grewAny = true;
  }
  return grewAny;
}

bool growingPlantHeadIsValidBonemealTarget(const World &world, Pos pos,
                                           Direction growthDir, bool inWater) {
  const Pos growthPos = pos.relative(growthDir);
  const BlockState target = world.getBlock(growthPos);
  const bool canGrowInto = inWater ? target.is(Blocks::WATER) : target.isAir();
  return canGrowInto && detail::isInsideWorldY(world, growthPos.y);
}

bool tryBoneMealGrowingPlant(World &world, Pos pos, const BlockState &state,
                             const Block &headBlock, const Block &bodyBlock,
                             Direction growthDir, bool inWater,
                             bool netherVines) {
  Pos headPos = pos;
  if (state.is(bodyBlock)) {
    while (true) {
      const Pos nextPos = headPos.relative(growthDir);
      if (!detail::isInsideWorldY(world, nextPos.y))
        return false;
      const BlockState nextState = world.getBlock(nextPos);
      if (nextState.is(headBlock)) {
        headPos = nextPos;
        break;
      }
      if (!nextState.is(bodyBlock))
        return false;
      headPos = nextPos;
    }
  }
  const BlockState headState = world.getBlock(headPos);
  if (!headState.is(headBlock))
    return false;
  auto canGrowInto = [&](const BlockState &s) {
    return inWater ? s.is(Blocks::WATER) : s.isAir();
  };
  Pos forwardPos = headPos.relative(growthDir);
  if (!detail::isInsideWorldY(world, forwardPos.y) ||
      !canGrowInto(world.getBlock(forwardPos))) {
    return false;
  }
  int blocksToGrow = 1;
  if (netherVines) {
    double prob = 1.0;
    blocksToGrow = 0;
    while (world.random.nextDouble() < prob) {
      ++blocksToGrow;
      prob *= 0.826;
    }
  }
  int nextAge = std::min(detail::parseIntProp(headState, "age", 0) + 1, 25);
  Pos prevHeadPos = headPos;
  bool grewAny = false;
  for (int i = 0;
       i < blocksToGrow && detail::isInsideWorldY(world, forwardPos.y) &&
       canGrowInto(world.getBlock(forwardPos));
       ++i) {
    world.setBlock(prevHeadPos, bodyBlock.defaultState(), 3);
    world.setBlock(forwardPos, headState.with("age", std::to_string(nextAge)),
                   3);
    prevHeadPos = forwardPos;
    forwardPos = forwardPos.relative(growthDir);
    nextAge = std::min(nextAge + 1, 25);
    grewAny = true;
  }
  return grewAny || blocksToGrow == 0;
}

bool kelpIsValidBonemealTarget(const World &world, Pos pos,
                               const BlockState &state) {
  if (state.is(Blocks::KELP))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Up,
                                                 true);
  const auto headPos = detail::growingPlantHeadPos(
      world, pos, Blocks::KELP_PLANT, Blocks::KELP, Direction::Up);
  return headPos && growingPlantHeadIsValidBonemealTarget(world, *headPos,
                                                          Direction::Up, true);
}

bool weepingVinesIsValidBonemealTarget(const World &world, Pos pos,
                                       const BlockState &state) {
  if (state.is(Blocks::WEEPING_VINES))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Down,
                                                 false);
  const auto headPos = detail::growingPlantHeadPos(
      world, pos, Blocks::WEEPING_VINES_PLANT, Blocks::WEEPING_VINES,
      Direction::Down);
  return headPos && growingPlantHeadIsValidBonemealTarget(
                        world, *headPos, Direction::Down, false);
}

bool twistingVinesIsValidBonemealTarget(const World &world, Pos pos,
                                        const BlockState &state) {
  if (state.is(Blocks::TWISTING_VINES))
    return growingPlantHeadIsValidBonemealTarget(world, pos, Direction::Up,
                                                 false);
  const auto headPos = detail::growingPlantHeadPos(
      world, pos, Blocks::TWISTING_VINES_PLANT, Blocks::TWISTING_VINES,
      Direction::Up);
  return headPos && growingPlantHeadIsValidBonemealTarget(world, *headPos,
                                                          Direction::Up, false);
}

bool caveVinesIsValidBonemealTarget(const World &, Pos,
                                    const BlockState &state) {
  return state.getView("berries") != "true";
}

bool caveVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  if (state.getView("berries") == "true")
    return false;
  world.setBlock(pos, state.with("berries", "true"), 2);
  return true;
}

bool kelpBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::KELP,
                                 Blocks::KELP_PLANT, Direction::Up, true,
                                 false);
}

bool weepingVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::WEEPING_VINES,
                                 Blocks::WEEPING_VINES_PLANT, Direction::Down,
                                 false, true);
}

bool twistingVinesBonemeal(World &world, Pos pos, const BlockState &state) {
  return tryBoneMealGrowingPlant(world, pos, state, Blocks::TWISTING_VINES,
                                 Blocks::TWISTING_VINES_PLANT, Direction::Up,
                                 false, true);
}

} // namespace

namespace detail {

void bindGrowingPlantBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindKelp =
      [](Block &, BlockBehaviours &beh) { beh.tick = &kelpTick; };
  static constexpr std::array<BlockBehavioursEntry, 5> kEntries{{
      {&Blocks::CHORUS_PLANT,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &chorusPlantUpdateShape;
         beh.tick = &chorusPlantTick;
       }},
      {&Blocks::KELP, kBindKelp},
      {&Blocks::KELP_PLANT, kBindKelp},
      {&Blocks::CACTUS,
       [](Block &, BlockBehaviours &beh) { beh.tick = &cactusTick; }},
      {&Blocks::SUGAR_CANE,
       [](Block &, BlockBehaviours &beh) { beh.tick = &sugarCaneTick; }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindGrowingPlantRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr std::array<BlockBehavioursEntry, 10> kEntries{{
      {&Blocks::VINE,
       [](Block &, BlockBehaviours &beh) { beh.randomTick = &vineRandomTick; }},
      {&Blocks::KELP,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return growingPlantHeadRandomTick(l, p, s, r, Direction::Up, 0.14,
                                             false);
         };
       }},
      {&Blocks::CAVE_VINES,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return growingPlantHeadRandomTick(l, p, s, r, Direction::Down, 0.1,
                                             true);
         };
       }},
      {&Blocks::WEEPING_VINES,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return growingPlantHeadRandomTick(l, p, s, r, Direction::Down, 0.1,
                                             false);
         };
       }},
      {&Blocks::TWISTING_VINES,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = [](RandomTickAccess &l, Pos p, const BlockState &s,
                             Random &r) {
           return growingPlantHeadRandomTick(l, p, s, r, Direction::Up, 0.1,
                                             false);
         };
       }},
      {&Blocks::BAMBOO,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &bambooStalkRandomTick;
       }},
      {&Blocks::BAMBOO_SAPLING,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &bambooSaplingRandomTick;
       }},
      {&Blocks::SUGAR_CANE,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &sugarCaneRandomTick;
       }},
      {&Blocks::CACTUS,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &cactusRandomTick;
       }},
      {&Blocks::CHORUS_FLOWER,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &chorusFlowerRandomTick;
       }},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  (void)bindFromMap(kMap, block, b);
}

void bindGrowingPlantInteractions(Block &block, BlockInteractionBehaviours &i) {
  static constexpr BlockInteractionBinderFn kBindCaveVines =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &caveVinesIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &caveVinesBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindKelp =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &kelpIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &kelpBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindWeepingVines =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &weepingVinesIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &weepingVinesBonemeal;
      };
  static constexpr BlockInteractionBinderFn kBindTwistingVines =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.isValidBonemealTarget = &twistingVinesIsValidBonemealTarget;
        ib.isBonemealSuccess = &alwaysBonemealSuccess;
        ib.performBonemeal = &twistingVinesBonemeal;
      };
  static constexpr std::array<BlockInteractionEntry, 10> kEntries{{
      {&Blocks::BAMBOO_SAPLING,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &bambooSaplingIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &bambooSaplingBonemeal;
       }},
      {&Blocks::BAMBOO,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.isValidBonemealTarget = &bambooStalkIsValidBonemealTarget;
         ib.isBonemealSuccess = &alwaysBonemealSuccess;
         ib.performBonemeal = &bambooStalkBonemeal;
       }},
      {&Blocks::CAVE_VINES, kBindCaveVines},
      {&Blocks::CAVE_VINES_PLANT, kBindCaveVines},
      {&Blocks::KELP, kBindKelp},
      {&Blocks::KELP_PLANT, kBindKelp},
      {&Blocks::WEEPING_VINES, kBindWeepingVines},
      {&Blocks::WEEPING_VINES_PLANT, kBindWeepingVines},
      {&Blocks::TWISTING_VINES, kBindTwistingVines},
      {&Blocks::TWISTING_VINES_PLANT, kBindTwistingVines},
  }};
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  (void)bindFromMap(kMap, block, i);
}

} // namespace detail
} // namespace redstone
