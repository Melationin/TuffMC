#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/block_eyeblossom.hpp"
#include "tuff/world/block/block_leaves.hpp"
#include "world/block/blocks/block_families_internal.hpp"

#include <array>

namespace tuff {
namespace {

RandomTickResult leavesRandomTick(RandomTickAccess &level, Pos pos,
                                  const BlockState &state, Random &random) {
  // Drops match 26.1 blocks/*_leaves.json for empty-tool decay through
  // `World::dropBlockLoot`; the shared path is `leavesDecayRandomTick`.
  return leavesDecayRandomTick(level, pos, state, random);
}

} // namespace

namespace detail {
void bindRandomTickBehaviour(Block &block) {
  if (block.isLeaves()) {
    block.behaviours_.randomTick = &leavesRandomTick;
  }

  bindDripstoneAndCrystalRandomTick(block, block.behaviours_);
  bindCropAndStemRandomTick(block, block.behaviours_);
  bindPlantAndFloraRandomTick(block, block.behaviours_);
  bindGrowingPlantRandomTick(block, block.behaviours_);
  bindAquaticRandomTick(block, block.behaviours_);
  bindMechanismAndMiscRandomTick(block, block.behaviours_);
  bindDecorAndFurnitureRandomTick(block, block.behaviours_);
  bindSignAndCopperRandomTick(block, block.behaviours_);

  // `EyeblossomBlock.java:57-69`：`randomTick` 与 `tick` 都走 `tryChangingState`。
  // `tick` 只由本方块自己的邻近重排刻触发（`tryChangingState` 内），因此两个槽位都要
  // 登记；`potted_*` 走 `FlowerPotBlock.randomTick` 的独立分支。
  static constexpr BlockBehavioursBinderFn kBindEyeblossom =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &eyeblossomRandomTick;
        beh.tick = &eyeblossomTick;
      };
  static constexpr BlockBehavioursBinderFn kBindPottedEyeblossom =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &pottedEyeblossomRandomTick;
      };
  static constexpr auto kEyeblossomEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::OPEN_EYEBLOSSOM, kBindEyeblossom},
      {&Blocks::CLOSED_EYEBLOSSOM, kBindEyeblossom},
      {&Blocks::POTTED_OPEN_EYEBLOSSOM, kBindPottedEyeblossom},
      {&Blocks::POTTED_CLOSED_EYEBLOSSOM, kBindPottedEyeblossom},
  });
  static const auto kEyeblossomMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEyeblossomEntries));
  bindFromMap(kEyeblossomMap, block, block.behaviours_);
}
} // namespace detail

float turtleEggHatchChanceIn(const World &world) {
  const DimensionTypeSpec &dim = world.dimension();
  if (dim.hasFixedTime || dim.defaultClock != "minecraft:overworld")
    return 0.002f;
  std::int64_t ticks = world.dayTime() % 24000;
  if (ticks < 0)
    ticks += 24000;
  return (ticks >= 21062 && ticks < 21905) ? 1.0f : 0.002f;
}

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
} // namespace tuff
