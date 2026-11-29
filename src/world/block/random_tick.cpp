#include "redstone/world/block/random_tick.hpp"
#include "redstone/world/block/block_eyeblossom.hpp"
#include "redstone/world/block/block_leaves.hpp"
#include "redstone/world/fluid/fluid.hpp"
#include "world/block/blocks/block_families_internal.hpp"

#include <string_view>

namespace redstone {
namespace {

RandomTickResult leavesRandomTick(RandomTickAccess &level, Pos pos,
                                  const BlockState &state, Random &random) {
  // Drops match 26.1 blocks/*_leaves.json for empty-tool decay through
  // `World::dropBlockLoot`; the shared path is `leavesDecayRandomTick`.
  return leavesDecayRandomTick(level, pos, state, random);
}

// ---------------------------------------------------------------------------
// Snow, Ice, Lava, Redstone Ore, Dried Ghast
// ---------------------------------------------------------------------------
RandomTickResult snowLayerRandomTick(RandomTickAccess &level, Pos pos,
                                     const BlockState &state, Random &random) {
  const auto blockLight = level.blockBrightness(pos);
  if (!blockLight)
    return RandomTickResult::Unsupported;
  if (*blockLight <= 11)
    return RandomTickResult::Applied;
  // Per 26.1 snow.json + Block.getDrops(null THIS_ENTITY), melting without a
  // breaking entity fails the entity_properties("this", {}) condition and
  // yields 0 drops; generic JSON LootTable evaluation remains a separate TODO.
  if (!level.dropBlockResources(pos, state, random))
    return RandomTickResult::Unsupported;
  level.removeBlock(pos, false);
  return RandomTickResult::Applied;
}

RandomTickResult iceRandomTick(RandomTickAccess &level, Pos pos,
                               const BlockState &state, Random &) {
  const auto blockLight = level.blockBrightness(pos);
  if (!blockLight)
    return RandomTickResult::Unsupported;
  const int dampening = static_cast<int>(lightPropertiesOf(state).dampening);
  if (*blockLight <= 11 - dampening)
    return RandomTickResult::Applied;
  if (level.waterEvaporates()) {
    level.removeBlock(pos, false);
  } else {
    level.setBlockAndUpdate(pos, Blocks::WATER.defaultState());
    level.neighborChanged(pos, Blocks::WATER.name());
  }
  return RandomTickResult::Applied;
}

RandomTickResult lavaRandomTick(RandomTickAccess &level, Pos pos,
                                const BlockState &state, Random &random) {
  return fluidStateOf(state).randomTick(level, pos, random);
}

RandomTickResult redstoneOreRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state, Random &) {
  if (state.getView("lit") == "true")
    level.setBlock(pos, state.with("lit", "false"), 3);
  return RandomTickResult::Applied;
}

RandomTickResult driedGhastRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &) {
  const bool wet = state.getView("waterlogged") == "true" ||
                   detail::parseIntView(state.getView("hydration"), 0) > 0;
  if (wet && !level.hasScheduledTick(pos, Blocks::DRIED_GHAST.name()))
    level.scheduleTick(pos, Blocks::DRIED_GHAST.name(), 5000);
  return RandomTickResult::Applied;
}

RandomTickResult netherPortalRandomTick(RandomTickAccess &level, Pos pos,
                                        const BlockState &, Random &random) {
  const auto spawned = level.trySpawnNetherPortalPiglin(pos, random);
  return spawned ? RandomTickResult::Applied : RandomTickResult::Unsupported;
}

} // namespace

namespace detail {
void bindRandomTickBehaviour(Block &block) {
  if (block.isLeaves()) {
    block.behaviours_.randomTick = &leavesRandomTick;
  } else if (&block == &Blocks::LAVA) {
    block.behaviours_.randomTick = &lavaRandomTick;
  } else if (&block == &Blocks::SNOW) {
    block.behaviours_.randomTick = &snowLayerRandomTick;
  } else if (&block == &Blocks::ICE || &block == &Blocks::FROSTED_ICE) {
    block.behaviours_.randomTick = &iceRandomTick;
  } else if (&block == &Blocks::REDSTONE_ORE ||
             &block == &Blocks::DEEPSLATE_REDSTONE_ORE) {
    block.behaviours_.randomTick = &redstoneOreRandomTick;
  } else if (&block == &Blocks::DRIED_GHAST) {
    block.behaviours_.randomTick = &driedGhastRandomTick;
  } else if (&block == &Blocks::NETHER_PORTAL) {
    block.behaviours_.randomTick = &netherPortalRandomTick;
  }
  bindDripstoneAndCrystalRandomTick(block, block.behaviours_);
  bindCropAndStemRandomTick(block, block.behaviours_);
  bindPlantAndFloraRandomTick(block, block.behaviours_);
  bindGrowingPlantRandomTick(block, block.behaviours_);
  // `EyeblossomBlock.java:57-69`：`randomTick` 与 `tick` 都走 `tryChangingState`。
  // `tick` 只由本方块自己的邻近重排刻触发（`tryChangingState` 内），因此两个槽位都要
  // 登记；`potted_*` 走 `FlowerPotBlock.randomTick` 的独立分支。
  if (&block == &Blocks::OPEN_EYEBLOSSOM ||
      &block == &Blocks::CLOSED_EYEBLOSSOM) {
    block.behaviours_.randomTick = &eyeblossomRandomTick;
    block.behaviours_.tick = &eyeblossomTick;
  } else if (&block == &Blocks::POTTED_OPEN_EYEBLOSSOM ||
             &block == &Blocks::POTTED_CLOSED_EYEBLOSSOM) {
    block.behaviours_.randomTick = &pottedEyeblossomRandomTick;
  }
  // TODO: TURTLE_EGG（阻塞于 `EntityType.TURTLE` 与 `TURTLE_EGG_HATCH_CHANCE`
  // 环境属性；26.1 `TurtleEggBlock.randomTick` 还需要实体查询与 `gameEvent`）。
}
} // namespace detail

std::optional<bool> RandomTickAccess::canSpreadGrassSurvive(BlockState state,
                                                            Pos above) const {
  const BlockState aboveState = getBlock(above);
  if (aboveState.is(Blocks::SNOW)) {
    if (!aboveState.hasProperty("layers"))
      return std::nullopt;
    if (aboveState.getView("layers") == "1")
      return true;
  }
  const auto full = isFullFluid(above);
  if (!full)
    return std::nullopt;
  if (*full)
    return false;
  const auto blocked = lightBlockIntoUp(state, above);
  if (!blocked)
    return std::nullopt;
  return *blocked < 15;
}

RandomTickAccess::SpreadTargetResult
RandomTickAccess::canSpreadGrassTarget(BlockState spreadDefault,
                                       Pos targetAbove) const {
  const auto survives = canSpreadGrassSurvive(spreadDefault, targetAbove);
  if (!survives)
    return SpreadTargetResult::Unsupported;
  if (!*survives)
    return SpreadTargetResult::CannotSpread;
  const auto water = isWaterFluid(targetAbove);
  if (!water)
    return SpreadTargetResult::Unsupported;
  if (*water)
    return SpreadTargetResult::CannotSpread;
  const auto snowy = isSnowySetting(targetAbove);
  if (!snowy)
    return SpreadTargetResult::Unsupported;
  return *snowy ? SpreadTargetResult::SpreadSnowy
                : SpreadTargetResult::SpreadClear;
}

RandomTickResult Block::randomTick(RandomTickAccess &level, Pos pos,
                                   const BlockState &state,
                                   Random &random) const {
  if (behaviours_.randomTick)
    return behaviours_.randomTick(level, pos, state, random);
  // TODO: implement each remaining BlockBehaviour.randomTick override.
  return RandomTickResult::Unsupported;
}

std::optional<bool> BlockState::isRandomlyTicking() const {
  if (!isSchemaState())
    return std::nullopt;
  return stateIsRandomlyTicking(*this);
}

RandomTickResult BlockState::randomTick(RandomTickAccess &level, Pos pos,
                                        Random &random) const {
  // Fast path: non-randomly-ticking states skip handler dispatch immediately.
  if (isSchemaState() && !stateIsRandomlyTicking(*this))
    return RandomTickResult::Applied;
  return block().randomTick(level, pos, *this, random);
}
} // namespace redstone
