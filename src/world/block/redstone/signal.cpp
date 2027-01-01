#include "tuff/simulation/blocks/rail_callbacks.hpp"
#include "tuff/simulation/block_dispatch.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "world/block/redstone/internal.hpp"
#include "world/gameplay_bindings.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "world/block/redstone/world_traits.hpp"
#include "tuff/simulation/redstone/circuit_callbacks.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/redstone/state_output.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"

namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;

#ifdef TUFF_CARPET
// Like the BarrierBlock singleton, all barriers supply the transient weak
// signal during the write. Keep independent simulation threads isolated.
thread_local bool poweringBarrier = false;

void barrierTick(World &world, Pos pos, const BlockState &, Random &) {
  const Pos above = pos.relative(Direction::Up);
  const auto rail = world.getBlock(above);
  if (!rail.is(Blocks::ACTIVATOR_RAIL) || poweredOf(rail))
    return;

  // Carpet checks the rule when scheduling, not when dispatching the tick.
  struct RestorePower {
    bool previous = poweringBarrier;
    ~RestorePower() { poweringBarrier = previous; }
  } restore;
  poweringBarrier = true;
  // 26.1 UPDATE_CLIENTS | UPDATE_NONE (2 | 260).
  world.setBlock(above, rail.with(PropertyKind::Powered, std::uint8_t{1}), 262);
}
#endif

// ---- shared signal helpers ----
bool alwaysSignalSource(const World &, const BlockState &) { return true; }

int poweredFullSignal(const World &, Pos, const BlockState &state, Direction) {
  return poweredOf(state) ? 15 : 0;
}

int poweredUpDirectSignal(const World &, Pos, const BlockState &state,
                          Direction direction) {
  return (direction == Direction::Up && poweredOf(state)) ? 15 : 0;
}

// 对应 `AbstractFurnaceBlock.getAnalogOutputSignal` 的容器语义：
// `AbstractContainerMenu.getRedstoneSignalFromBlockEntity` 对本引擎里已有的熔炉类
// 容器方块实体求 `containerComparatorSignal`（与 `containers.cpp` 中其它容器一致）。
// TODO: `AbstractFurnaceBlockEntity.getTotalCookTime` / `getCookProgress` 在本版本
// 并不参与模拟输出计算（原版 26.1 的 `AbstractFurnaceBlock` 直接返回容器信号）；
// 若将来需要按烧炼进度输出，应新增独立的 `getAnalogOutputSignal` 覆写而不是改动此处。
int furnaceAnalogOutput(World &world, Pos pos, const BlockState &state,
                        Direction) {
  return containerComparatorSignal(world, pos, state);
}

// 对应 `CopperGolemStatueBlock.getAnalogOutputSignal`：`POSE` 枚举序号 + 1。
int copperGolemStatueAnalogOutput(World &, Pos, const BlockState &state,
                                  Direction) {
  return static_cast<int>(
             propertyValue(state, PropertyKind::CopperGolemPose, 0)) +
         1;
}

// 对应 `ShelfBlock.getAnalogOutputSignal`：仅从背面输出 3 格占用的位掩码（0..7）。
int shelfAnalogOutput(World &world, Pos pos, const BlockState &state,
                      Direction direction) {
  if (direction != opposite(directionOf(state, Direction::North)))
    return 0;
  auto shelf = shelfEntityAt(world, pos);
  if (!shelf)
    return 0;
  const int bit0 = shelf->items[0].empty() ? 0 : 1;
  const int bit1 = shelf->items[1].empty() ? 0 : 1;
  const int bit2 = shelf->items[2].empty() ? 0 : 1;
  return bit0 | (bit1 << 1) | (bit2 << 2);
}

// ---- getAnalogOutputSignal ----
int detectorRailAnalogOutput(World &world, Pos pos, const BlockState &state,
                             Direction) {
  if (propertyValue(state, PropertyKind::Powered) == 0)
    return 0;
  const Aabb box{pos.x + 0.2, static_cast<double>(pos.y), pos.z + 0.2,
                 pos.x + 0.8, pos.y + 0.8, pos.z + 0.8};
  for (Entity *entity : world.entitiesIn(box)) {
    if (entity->isRemoved())
      continue;
    if (auto *cmdCart = dynamic_cast<MinecartCommandBlock *>(entity))
      return cmdCart->successCount;
  }
  for (Entity *entity : world.entitiesIn(box)) {
    if (entity->isRemoved())
      continue;
    if (auto *cart = dynamic_cast<Minecart *>(entity)) {
      if (auto *container = dynamic_cast<ContainerEntity *>(cart))
        return container->comparatorSignal();
    }
  }
  return 0;
}

int containerAnalogOutput(World &world, Pos pos, const BlockState &state,
                          Direction) {
  const BlockEntityType beType = blockEntityTypeForBlock(state);
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(beType);
  if (!desc.analogOutput)
    return 0;
  const std::shared_ptr<BlockEntity> be = world.getBlockEntity(pos);
  if (!be || be->type != beType)
    return 0;
  return desc.analogOutput(world, pos, state, *be);
}

} // namespace

namespace detail {
void bindRedstoneBehaviours(Block &block) {
  auto &s = block.signalBehaviours_;
  if (redstone_core::bindRedstoneCore(block, block.mutableBehaviours(), s) ||
      redstone_sim::bindCircuit(block, block.mutableBehaviours(), s) ||
      redstone_sim::bindControl(block, block.mutableBehaviours(), s) ||
      redstone_sim::bindStateOutput(block, s)) {
    // The storage and sculk binders below still run after shared registration.
#ifdef TUFF_CARPET
  } else if (&block == &Blocks::BARRIER) {
    block.mutableBehaviours().tick = &barrierTick;
    s.getSignal = [](const World &, Pos, const BlockState &, Direction dir) {
      return poweringBarrier && dir == Direction::Down ? 15 : 0;
    };
#endif
  } else if (&block == &Blocks::DETECTOR_RAIL) {
    rail_core::bindDetectorRailSignals(s);
    s.getAnalogOutputSignal = &detectorRailAnalogOutput;
  } else if (&block == &Blocks::LECTERN) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = &poweredUpDirectSignal;
  } else if (&block == &Blocks::TRIPWIRE_HOOK) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return (poweredOf(st) && directionOf(st) == d) ? 15 : 0;
    };
  } else if (isContainerBlockEntityType(block.blockEntityType())) {
    if (&block == &Blocks::TRAPPED_CHEST) {
      s.isSignalSource = &alwaysSignalSource;
      s.getSignal = [](const World &w, Pos p, const BlockState &, Direction) {
        return trappedChestSignal(w, p);
      };
      s.getDirectSignal = [](const World &w, Pos p, const BlockState &,
                             Direction d) {
        return d == Direction::Up ? trappedChestSignal(w, p) : 0;
      };
    }
    s.getAnalogOutputSignal = &containerAnalogOutput;
  } else if (&block == &Blocks::FURNACE || &block == &Blocks::SMOKER ||
             &block == &Blocks::BLAST_FURNACE) {
    // `AbstractFurnaceBlock` 是 `BaseEntityBlock` 的子类，容器信号走方块实体；
    // `containers.cpp` 已把三种熔炉 BE 描述符的 `analogOutput` 接到
    // `containerComparatorSignal`，此处只需把方块侧的槽位接上。
    s.getAnalogOutputSignal = &furnaceAnalogOutput;
  } else if (vanillaBlockTagContainsName(BlockTag::CopperGolemStatues,
                                         block.name())) {
    s.getAnalogOutputSignal = &copperGolemStatueAnalogOutput;
  } else if (block.blockEntityType() == BlockEntityType::Shelf) {
    s.getAnalogOutputSignal = &shelfAnalogOutput;
  } else if (vanillaBlockTagContainsName(BlockTag::LightningRods,
                                         block.name())) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return (poweredOf(st) && directionOf(st, Direction::Up) == d) ? 15 : 0;
    };
  } else if (&block == &Blocks::CRAFTER) {
    s.getAnalogOutputSignal = [](World &world, Pos pos, const BlockState &,
                                 Direction) {
      auto crafter = crafterEntityAt(world, pos);
      return crafter ? crafter->getRedstoneSignal() : 0;
    };
  }

  // Batch 5：讲台 / 唱片机 / 雕纹书架 / 饰纹陶罐。
  // 这四种方块在上面的 if/else 链里没有命中任何分支（它们都不是 `isContainerBlockEntityType`），
  // 因此放在最后补齐不会覆盖既有绑定。各自的公式逐条对照：
  //   lectern            → `LecternBlockEntity.getRedstoneSignal()`（scroll 进度 0..14 + 有无书）
  //   jukebox            → `JukeboxBlockEntity.getComparatorOutput()`（歌曲注册表项）
  //   chiseled_bookshelf → `getLastInteractedSlot() + 1`
  //   decorated_pot      → `AbstractContainerMenu.getRedstoneSignalFromBlockEntity`
  detail::bindStorageAnalogOutput(block);
  detail::bindSculkRedstoneBehaviours(block, s);
}
} // namespace detail

bool Block::isSignalSource(const World &world, const BlockState &state) const {
  return sim::BlockDispatch{signalBehaviours_, world}.isSignalSource(state);
}

int Block::getSignal(const World &world, Pos pos, const BlockState &state,
                     Direction direction) const {
  return sim::BlockDispatch{signalBehaviours_, world}.getSignal(
      pos, state, direction);
}

int Block::getDirectSignal(const World &world, Pos pos, const BlockState &state,
                           Direction direction) const {
  return sim::BlockDispatch{signalBehaviours_, world}.getDirectSignal(
      pos, state, direction);
}

int Block::getAnalogOutputSignal(World &world, Pos pos, const BlockState &state,
                                 Direction direction) const {
  return sim::BlockDispatch{signalBehaviours_, world}.getAnalogOutputSignal(
      pos, state, direction);
}

bool isDiodeBlock(const BlockState &state) {
  return state.is(Blocks::REPEATER) || state.is(Blocks::COMPARATOR);
}

bool isRedstoneSignalSource(const World &world, const BlockState &state) {
  return state.block().isSignalSource(world, state);
}

int redstoneBlockDirectSignal(const World &world, Pos pos,
                              const BlockState &state, Direction direction) {
  return state.block().getDirectSignal(world, pos, state, direction);
}

int redstoneBlockSignal(const World &world, Pos pos, const BlockState &state,
                        Direction direction) {
  return state.block().getSignal(world, pos, state, direction);
}

bool hasAnalogOutputSignal(const BlockState &state) {
  return state.block().hasAnalogOutputSignal();
}

int comparatorAnalogOutput(World &world, Pos pos, const BlockState &state,
                           Direction direction) {
  return state.block().getAnalogOutputSignal(world, pos, state, direction);
}

} // namespace tuff
