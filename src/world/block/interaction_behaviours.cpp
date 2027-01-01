#include "tuff/world/block/block.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/block/block_leaves.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/world.hpp"
#include "world/block/blocks/block_families_internal.hpp"

#include <array>
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#include "tuff/world/entity/entity_base.hpp"
#endif
#include <cmath>
#include <numbers>

namespace tuff {

namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace

std::array<Direction, 6> placementDirections(const BlockPlaceContext &ctx) {
  float yaw = ctx.playerYaw;
#ifdef TUFF_CARPET
  if (!carpet::placementRotationFix && ctx.sourceEntity && ctx.sourceEntity->isPlayer())
    yaw = ctx.sourceEntity->getYHeadRot();
#endif
  return lookingDirections(yaw, ctx.playerPitch);
}

std::array<Direction, 6> lookingDirections(float yaw, float pitch) {
  const double yr = yaw * std::numbers::pi / 180.0;
  const double pr = pitch * std::numbers::pi / 180.0;
  const double x = -std::sin(yr) * std::cos(pr);
  const double y = -std::sin(pr);
  const double z = std::cos(yr) * std::cos(pr);
  const auto dx = x > 0.0 ? Direction::East : Direction::West;
  const auto dy = y > 0.0 ? Direction::Up : Direction::Down;
  const auto dz = z > 0.0 ? Direction::South : Direction::North;
  std::array<Direction, 3> first;
  if (std::abs(x) > std::abs(z)) {
    if (std::abs(y) > std::abs(x))
      first = {dy, dx, dz};
    else if (std::abs(z) > std::abs(y))
      first = {dx, dz, dy};
    else
      first = {dx, dy, dz};
  } else {
    if (std::abs(y) > std::abs(z))
      first = {dy, dz, dx};
    else if (std::abs(x) > std::abs(y))
      first = {dz, dx, dy};
    else
      first = {dz, dy, dx};
  }
  return {first[0],           first[1],           first[2],
          opposite(first[2]), opposite(first[1]), opposite(first[0])};
}

namespace {

std::optional<BlockState>
genericFacingGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  const Direction dir3d = placementDirections(ctx)[0];
  const Direction candidate = opposite(dir3d);
  const Property *facingProp = block.stateDefinition().find("facing");
  std::uint32_t idx = 0;
  const Direction finalDir =
      (facingProp && facingProp->indexOf(directionName(candidate), idx))
          ? candidate
          : opposite(ctx.horizontalFacing);
  return detail::applyStandardWaterlogging(
      world, ctx.targetPos,
      block.defaultState().with("facing", directionName(finalDir)));
}

} // namespace

namespace detail {
void bindInteractionBehaviours(Block &block) {
  auto &i = block.interactionBehaviours_;

  bindCropAndStemInteractions(block, i);
  bindPlantAndFloraInteractions(block, i);
  bindGrowingPlantInteractions(block, i);
  bindAquaticInteractions(block, i);
  bindBuildingInteractions(block, i);
  bindMechanismAndMiscInteractions(block, i);
  bindSculkInteractionBehaviours(block, i);
  bindDecorAndFurnitureInteractions(block, i);
  bindDripstoneAndCrystalInteractions(block, i);
  bindSignAndCopperInteractions(block, i);

  if (block.isLeaves()) {
    // `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）。
    i.getStateForPlacement = [](World &w, const Block &b,
                                const BlockPlaceContext &ctx)
        -> std::optional<BlockState> {
      return leavesPlacementState(b.defaultState(), w, ctx.targetPos);
    };
  } else if (!i.getStateForPlacement &&
             block.stateDefinition().find("facing") != nullptr) {
    i.getStateForPlacement = &genericFacingGetStateForPlacement;
  }

  // Batch 5：13 种「存储型」方块实体所在方块的 useItemOn / useWithoutItem。
  // 放在最后，保证它只填补上面各家族没有覆盖到的方块——既有 13 种 BE 与
  // 其它已绑定交互的方块一个字节都不受影响。
  bindStorageBlockInteractions(block);
}
} // namespace detail

void BlockInteractionBehaviours::PlayerWillDestroySlot::operator()(
    World &world, Pos pos, const BlockState &state, bool creative) const {
  if (withTool)
    withTool(world, pos, state, creative, ItemStack{});
  else if (legacy)
    legacy(world, pos, state, creative);
}

void BlockInteractionBehaviours::PlayerWillDestroySlot::operator()(
    World &world, Pos pos, const BlockState &state, bool creative,
    const ItemStack &tool) const {
  if (withTool)
    withTool(world, pos, state, creative, tool);
  else if (legacy)
    legacy(world, pos, state, creative);
}

void BlockInteractionBehaviours::PlayerDestroySlot::operator()(
    World &world, Pos pos, const BlockState &state) const {
  if (withTool)
    withTool(world, pos, state, ItemStack{});
  else if (legacy)
    legacy(world, pos, state);
}

void BlockInteractionBehaviours::PlayerDestroySlot::operator()(
    World &world, Pos pos, const BlockState &state,
    const ItemStack &tool) const {
  if (withTool)
    withTool(world, pos, state, tool);
  else if (legacy)
    legacy(world, pos, state);
}

void Block::attack(World &world, Pos pos, const BlockState &state,
                   const BlockUseContext &ctx) const {
  if (interactionBehaviours_.attack)
    interactionBehaviours_.attack(world, pos, state, ctx);
}

bool Block::useItemOn(World &world, Pos pos, const BlockState &state,
                      const BlockUseContext &ctx) const {
  return interactionBehaviours_.useItemOn &&
         interactionBehaviours_.useItemOn(world, pos, state, ctx);
}

bool Block::useWithoutItem(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx) const {
  return interactionBehaviours_.useWithoutItem &&
         interactionBehaviours_.useWithoutItem(world, pos, state, ctx);
}

bool Block::canBeReplaced(const BlockState &state,
                          const BlockPlaceContext &ctx) const {
  if (interactionBehaviours_.canBeReplaced)
    return interactionBehaviours_.canBeReplaced(state, ctx);
  return state.isAir() || state.block().isLiquid() ||
         state.block().metadata().replaceable;
}

std::optional<BlockState>
Block::getStateForPlacement(World &world, const BlockPlaceContext &ctx) const {
  if (interactionBehaviours_.getStateForPlacement)
    return interactionBehaviours_.getStateForPlacement(world, *this, ctx);
  return detail::applyStandardWaterlogging(world, ctx.targetPos,
                                           defaultState());
}

bool Block::canSurvive(World &world, Pos pos, const BlockState &state) const {
  if (interactionBehaviours_.canSurvive)
    return interactionBehaviours_.canSurvive(world, pos, state);
  return true;
}

void Block::setPlacedBy(World &world, Pos pos, const BlockState &state) const {
  if (interactionBehaviours_.setPlacedBy)
    interactionBehaviours_.setPlacedBy(world, pos, state);
}

void Block::playerWillDestroy(World &world, Pos pos, const BlockState &state,
                              bool creative) const {
  if (interactionBehaviours_.playerWillDestroy)
    interactionBehaviours_.playerWillDestroy(world, pos, state, creative);
}

void Block::playerWillDestroy(World &world, Pos pos, const BlockState &state,
                              bool creative, const ItemStack &tool) const {
  if (interactionBehaviours_.playerWillDestroy)
    interactionBehaviours_.playerWillDestroy(world, pos, state, creative, tool);
}

void Block::playerDestroy(World &world, Pos pos, const BlockState &state) const {
  if (interactionBehaviours_.playerDestroy)
    interactionBehaviours_.playerDestroy(world, pos, state);
}

void Block::playerDestroy(World &world, Pos pos, const BlockState &state,
                          const ItemStack &tool) const {
  if (interactionBehaviours_.playerDestroy)
    interactionBehaviours_.playerDestroy(world, pos, state, tool);
}

bool Block::isValidBonemealTarget(const World &world, Pos pos,
                                   const BlockState &state) const {
  return interactionBehaviours_.performBonemeal &&
         interactionBehaviours_.isValidBonemealTarget &&
         interactionBehaviours_.isValidBonemealTarget(world, pos, state);
}

bool Block::isBonemealSuccess(World &world, Random &random, Pos pos,
                              const BlockState &state) const {
  return interactionBehaviours_.performBonemeal &&
         interactionBehaviours_.isBonemealSuccess &&
         interactionBehaviours_.isBonemealSuccess(world, random, pos, state);
}

bool Block::performBonemeal(World &world, Pos pos,
                            const BlockState &state) const {
  return interactionBehaviours_.performBonemeal &&
         interactionBehaviours_.performBonemeal(world, pos, state);
}

} // namespace tuff
