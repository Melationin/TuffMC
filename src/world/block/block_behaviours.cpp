#include "tuff/world/block/block.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/block_leaves.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "world/block/block_transform_overrides.hpp"
#include "world/block/blocks/block_families_internal.hpp"

namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace
namespace detail {

void bindBlockTransformOverrides(Block &block) {
  auto &b = block.behaviours_;
  if (block.isStairs()) {
    b.rotate = &stairsRotate;
    b.mirror = &stairsMirror;
  } else if (block.isDoor()) {
    b.rotate = &doorRotate;
    b.mirror = &doorMirror;
  } else if (block.isTrapdoor() || block.isFenceGate()) {
    b.rotate = &horizontalRotate;
    b.mirror = &horizontalMirror;
  } else if (block.isFence() || block.isWall() || block.isIronBars()) {
    b.rotate = &crossCollisionRotate;
    b.mirror = &crossCollisionMirror;
  }
  // 其余方块沿用 bindBlockBehaviours 里登记的默认通用变换。
}

void bindBlockBehaviours(Block &block) {
  auto &b = block.behaviours_;
  if (block.isLeaves()) {
    // `LeavesBlock.updateShape`（`LeavesBlock.java:95-104`）与 `LeavesBlock.tick`
    // （`:81-84`）：前者只在距离需要更新时排 1 刻，后者调用 `updateDistance` 并写回。
    // 移除只发生在 `randomTick`（`leavesDecayRandomTick`），`tick` 不 drop、不 remove。
    // `SimpleWaterloggedBlock` 的流体刻由 `World::updateShapeState` 统一调度，
    // 这里不再重复排刻。
    b.updateShape = &leavesUpdateShape;
    b.tick = &leavesTick;
  }

  bindFireBlockBehaviours(block, b);
  bindCropAndStemBehaviours(block, b);
  bindPlantAndFloraBehaviours(block, b);
  bindGrowingPlantBehaviours(block, b);
  bindAquaticBlockBehaviours(block, b);
  bindBuildingBlockBehaviours(block, b);
  bindMechanismAndMiscBehaviours(block, b);
  bindSculkBlockBehaviours(block, b);
  bindDecorAndFurnitureBehaviours(block, b);
  bindDripstoneAndCrystalBehaviours(block, b);
  bindSignAndCopperBehaviours(block, b);
  bindStorageCommandBlockBehaviours(block);
  bindStorageStructureBlockBehaviours(block);
  bindTestBlockBehaviours(block);

  // BaseEntityBlock / ComparatorBlock fallback: routes Block::triggerEvent to
  // BlockEntityTypeDesc::triggerEvent while keeping Piston and NoteBlock intact.
  if (!b.triggerEvent && block.hasBlockEntity())
    b.triggerEvent = &baseEntityBlockTriggerEvent;

  // 默认旋转/镜像：通用属性变换（facing/axis/orientation/rotation/四向连接/rail shape）。
  // 覆写这些槽位的方块族在 `bindBlockTransformBehaviours` 之外单独登记。
  if (!b.rotate)
    b.rotate = &blockTransformRotate;
  if (!b.mirror)
    b.mirror = &blockTransformMirror;
  // 族级覆写（楼梯 / 门 / 活板门 / 栅栏门 / 十字碰撞方块）在默认通用变换之后登记，
  // 因为它们的 mirror 在原版里有非对称的特例分支，不能靠通用推断。
  bindBlockTransformOverrides(block);
  bindBlockDropsBehaviours(block);
}

} // namespace detail

void Block::onPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston) const {
  if (behaviours_.onPlace)
    behaviours_.onPlace(world, pos, state, oldState, movedByPiston);
}

void Block::affectNeighborsAfterRemoval(World &world, Pos pos,
                                        const BlockState &state,
                                        bool movedByPiston) const {
  if (behaviours_.affectNeighborsAfterRemoval)
    behaviours_.affectNeighborsAfterRemoval(world, pos, state, movedByPiston);
}

void Block::neighborChanged(World &world, Pos pos, const BlockState &state,
                            const BlockRef &source, bool movedByPiston) const {
  if (behaviours_.neighborChanged)
    behaviours_.neighborChanged(world, pos, state, source, movedByPiston);
}

BlockState Block::updateShape(World &world, Pos pos, const BlockState &state,
                              Direction direction, Pos neighborPos,
                              const BlockState &neighbor) const {
  if (behaviours_.updateShape)
    return behaviours_.updateShape(world, pos, state, direction, neighborPos,
                                   neighbor);
  return state;
}

void Block::updateIndirectNeighbourShapes(World &world, Pos pos,
                                          const BlockState &state, int flags,
                                          int limit) const {
  if (behaviours_.updateIndirectNeighbourShapes)
    behaviours_.updateIndirectNeighbourShapes(world, pos, state, flags, limit);
}

void Block::tick(World &world, Pos pos, const BlockState &state,
                Random &random) const {
  if (behaviours_.tick)
    behaviours_.tick(world, pos, state, random);
}

bool Block::triggerEvent(World &world, Pos pos, const BlockState &state,
                         int type, int data) const {
  return behaviours_.triggerEvent &&
         behaviours_.triggerEvent(world, pos, state, type, data);
}

BlockState Block::rotate(const BlockState &state, Rotation rotation) const {
  return behaviours_.rotate ? behaviours_.rotate(state, rotation) : state;
}

BlockState Block::mirror(const BlockState &state, Mirror mirror) const {
  return behaviours_.mirror ? behaviours_.mirror(state, mirror) : state;
}

std::optional<std::vector<ItemStack>>
Block::getDrops(World &world, Pos pos, const BlockState &state,
                const BlockDropsContext &ctx) const {
  if (!behaviours_.getDrops)
    return std::nullopt;
  return behaviours_.getDrops(world, pos, state, ctx);
}

void Block::spawnAfterBreak(World &world, Pos pos, const BlockState &state,
                            const ItemStack &tool, bool dropExperience) const {
  if (behaviours_.spawnAfterBreak)
    behaviours_.spawnAfterBreak(world, pos, state, tool, dropExperience);
}

} // namespace tuff
