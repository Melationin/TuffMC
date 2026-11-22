#include "redstone/world/entity/ai/pathfinder/node_evaluator.hpp"

#include "redstone/world/block/block.hpp"
#include "redstone/world/block/block_tags.hpp"
#include "redstone/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/engine.hpp"

#include <cmath>

namespace redstone {

namespace {

Pos mobFloorPos(const Mob &mob) noexcept {
  return Pos{static_cast<int>(std::floor(mob.position.x)),
             static_cast<int>(std::floor(mob.position.y)),
             static_cast<int>(std::floor(mob.position.z))};
}

} // namespace

PathfindingContext::PathfindingContext(World &world, Pos mobPosition)
    : world_(world), mobPosition_(mobPosition) {}

PathfindingContext::PathfindingContext(World &world, const Mob &mob)
    : world_(world), mobPosition_(mobFloorPos(mob)) {}

BlockState PathfindingContext::getBlockState(Pos pos) const {
  return world_.getBlock(pos);
}

PathType PathfindingContext::getPathTypeFromState(int x, int y, int z) {
  const std::uint64_t key = packPathPos(x, y, z);
  if (auto it = cache_.find(key); it != cache_.end()) {
    return it->second;
  }
  const PathType type =
      WalkNodeEvaluator::getPathTypeFromState(world_, Pos{x, y, z});
  cache_.emplace(key, type);
  return type;
}

void NodeEvaluator::prepare(World &world, const Mob &mob,
                            const PathfindingMalusTable *malus) {
  currentContext_ = std::make_unique<PathfindingContext>(world, mob);
  mob_ = &mob;
  malus_ = malus ? malus : &defaultPathfindingMalusTable();
  nodes_.clear();
  const EntityDimensions dims = mob.dimensions();
  entityWidth_ = static_cast<int>(std::floor(dims.width + 1.0f));
  entityHeight_ = static_cast<int>(std::floor(dims.height + 1.0f));
  entityDepth_ = static_cast<int>(std::floor(dims.width + 1.0f));
}

void NodeEvaluator::done() {
  currentContext_.reset();
  mob_ = nullptr;
  malus_ = nullptr;
  nodes_.clear();
}

Node *NodeEvaluator::getNode(Pos pos) {
  auto &slot = nodes_[pos];
  if (!slot) {
    slot = std::make_unique<Node>(pos.x, pos.y, pos.z);
  }
  return slot.get();
}

Node *NodeEvaluator::getNode(int x, int y, int z) {
  return getNode(Pos{x, y, z});
}

Target NodeEvaluator::getTargetNodeAt(double x, double y,
                                      double z) const noexcept {
  return Target(static_cast<int>(std::floor(x)),
                static_cast<int>(std::floor(y)),
                static_cast<int>(std::floor(z)));
}

PathType NodeEvaluator::getPathType(World &world, const Mob &mob, Pos pos) {
  PathfindingContext ctx(world, mob);
  return getPathType(ctx, pos.x, pos.y, pos.z);
}

float NodeEvaluator::getMobPathfindingMalus(PathType type) const noexcept {
  return malus_ ? malus_->get(type) : defaultPathTypeMalus(type);
}

bool NodeEvaluator::isBurningBlock(const World &world,
                                   const BlockState &state) {
  return world.hasBlockTag(state, "minecraft:fire").value_or(false) ||
         state.is(Blocks::LAVA) || state.is(Blocks::MAGMA_BLOCK) ||
         ((state.is(Blocks::CAMPFIRE) || state.is(Blocks::SOUL_CAMPFIRE)) &&
          litOf(state)) ||
         state.is(Blocks::LAVA_CAULDRON);
}

bool NodeEvaluator::isBurningBlock(const BlockState &state) {
  return blockHasTag(state, "minecraft:fire").value_or(false) ||
         state.is(Blocks::LAVA) || state.is(Blocks::MAGMA_BLOCK) ||
         ((state.is(Blocks::CAMPFIRE) || state.is(Blocks::SOUL_CAMPFIRE)) &&
          litOf(state)) ||
         state.is(Blocks::LAVA_CAULDRON);
}

} // namespace redstone
