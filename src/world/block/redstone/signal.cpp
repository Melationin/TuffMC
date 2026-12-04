#include "world/block/redstone/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"

namespace tuff {
namespace {

using redstone_detail::faceAttachedConnectedDirection;
using redstone_detail::isWireConnected;
using redstone_detail::pressurePlateSignalOf;
using redstone_detail::wirePowerOf;

// ---- shared signal helpers ----
bool alwaysSignalSource(const World &, const BlockState &) { return true; }

int redstoneWireGetSignal(const World &world, Pos pos, const BlockState &state,
                          Direction direction) {
  if (!world.wireShouldSignal() || direction == Direction::Down)
    return 0;
  const int power = wirePowerOf(state);
  if (power == 0)
    return 0;
  if (direction == Direction::Up)
    return power;
  const BlockState conn = redstoneWireConnectionState(world, pos, state);
  return isWireConnected(conn, opposite(direction)) ? power : 0;
}

int redstoneWallTorchGetSignal(const World &, Pos, const BlockState &state,
                               Direction direction) {
  return (litOf(state) && directionOf(state) != direction) ? 15 : 0;
}

int repeaterGetSignal(const World &, Pos, const BlockState &state,
                      Direction direction) {
  return (poweredOf(state) && directionOf(state) == direction) ? 15 : 0;
}

int comparatorGetSignal(const World &world, Pos pos, const BlockState &state,
                        Direction direction) {
  return (poweredOf(state) && directionOf(state) == direction)
             ? world.comparatorOutput(pos)
             : 0;
}

int poweredFullSignal(const World &, Pos, const BlockState &state, Direction) {
  return poweredOf(state) ? 15 : 0;
}

int powerPropertyGetSignal(const World &, Pos, const BlockState &state,
                           Direction) {
  return static_cast<int>(propertyValue(state, PropertyKind::Power));
}

template <PropertyKind Kind, std::uint8_t Fallback = 0>
int propAnalogOutput(World &, Pos, const BlockState &state, Direction) {
  return static_cast<int>(propertyValue(state, Kind, Fallback));
}

template <int Value>
int constAnalogOutput(World &, Pos, const BlockState &, Direction) {
  return Value;
}

int observerGetSignal(const World &, Pos, const BlockState &state,
                      Direction direction) {
  return (poweredOf(state) &&
          directionOf(state, Direction::South) == direction)
             ? 15
             : 0;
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

// 对应 `CandleCakeBlock.getAnalogOutputSignal`：恒为 `CakeBlock.FULL_CAKE_SIGNAL`，
// 即 `getOutputSignal(0) == (7 - 0) * 2 == 14`。
int candleCakeAnalogOutput(World &, Pos, const BlockState &, Direction) {
  return (7 - 0) * 2;
}

// `LecternBlock` / `JukeboxBlock` / `ChiseledBookShelfBlock` / `DecoratedPotBlock` /
// `CrafterBlock` 的模拟输出都需要对应方块实体（`getRedstoneSignal` /
// `getComparatorOutput` / `getLastInteractedSlot`），而这些 BE 尚未建模；
// 它们保持无 `getAnalogOutputSignal` 槽位（`hasAnalogOutputSignal()` 为 false），
// 绝不返回伪造值。见 `docs/block-functionality-plan.md` 的 Batch 5 / Batch 9。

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
      return std::clamp(cmdCart->successCount, 0, 15);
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
  if (&block == &Blocks::REDSTONE_BLOCK) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = [](const World &, Pos, const BlockState &, Direction) {
      return 15;
    };
  } else if (&block == &Blocks::REDSTONE_WIRE) {
    s.isSignalSource = [](const World &w, const BlockState &) {
      return w.wireShouldSignal();
    };
    s.getSignal = s.getDirectSignal = &redstoneWireGetSignal;
  } else if (&block == &Blocks::REDSTONE_TORCH) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = [](const World &, Pos, const BlockState &st, Direction d) {
      return (litOf(st) && d != Direction::Up) ? 15 : 0;
    };
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return (d == Direction::Down && litOf(st)) ? 15 : 0;
    };
  } else if (&block == &Blocks::REDSTONE_WALL_TORCH) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &redstoneWallTorchGetSignal;
    s.getDirectSignal = [](const World &w, Pos p, const BlockState &st,
                           Direction d) {
      return d == Direction::Down ? redstoneWallTorchGetSignal(w, p, st, d) : 0;
    };
  } else if (&block == &Blocks::REPEATER) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = s.getDirectSignal = &repeaterGetSignal;
  } else if (&block == &Blocks::COMPARATOR) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = s.getDirectSignal = &comparatorGetSignal;
  } else if (&block == &Blocks::LEVER || block.isButton()) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return (poweredOf(st) && faceAttachedConnectedDirection(st) == d) ? 15
                                                                        : 0;
    };
  } else if (block.isPressurePlate()) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = [](const World &, Pos, const BlockState &st, Direction) {
      return pressurePlateSignalOf(st);
    };
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return d == Direction::Up ? pressurePlateSignalOf(st) : 0;
    };
  } else if (&block == &Blocks::TARGET ||
             &block == &Blocks::DAYLIGHT_DETECTOR) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &powerPropertyGetSignal;
  } else if (&block == &Blocks::OBSERVER) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = s.getDirectSignal = &observerGetSignal;
  } else if (&block == &Blocks::DETECTOR_RAIL) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = &poweredUpDirectSignal;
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
  } else if (&block == &Blocks::COMPOSTER) {
    s.getAnalogOutputSignal = &propAnalogOutput<PropertyKind::Level>;
  } else if (&block == &Blocks::CAULDRON) {
    s.getAnalogOutputSignal = &constAnalogOutput<0>;
  } else if (&block == &Blocks::WATER_CAULDRON ||
             &block == &Blocks::POWDER_SNOW_CAULDRON) {
    s.getAnalogOutputSignal = &propAnalogOutput<PropertyKind::Level, 1>;
  } else if (&block == &Blocks::LAVA_CAULDRON) {
    s.getAnalogOutputSignal = &constAnalogOutput<3>;
  } else if (&block == &Blocks::CAKE) {
    s.getAnalogOutputSignal = [](World &, Pos, const BlockState &st,
                                 Direction) {
      return (7 - static_cast<int>(propertyValue(st, PropertyKind::Bites))) * 2;
    };
  } else if (&block == &Blocks::RESPAWN_ANCHOR) {
    s.getAnalogOutputSignal = [](World &, Pos, const BlockState &st,
                                 Direction) {
      const int charges =
          static_cast<int>(propertyValue(st, PropertyKind::Charges));
      return charges == 0 ? 0 : charges * 4 - 1;
    };
  } else if (&block == &Blocks::BEEHIVE || &block == &Blocks::BEE_NEST) {
    s.getAnalogOutputSignal = &propAnalogOutput<PropertyKind::HoneyLevel>;
  } else if (block.isCopperBulb()) {
    s.getAnalogOutputSignal = [](World &, Pos, const BlockState &st,
                                 Direction) {
      return litOf(st) ? 15 : 0;
    };
  } else if (&block == &Blocks::END_PORTAL_FRAME) {
    s.getAnalogOutputSignal = [](World &, Pos, const BlockState &st,
                                 Direction) {
      return propertyValue(st, PropertyKind::Eye) != 0 ? 15 : 0;
    };
  } else if (&block == &Blocks::FURNACE || &block == &Blocks::SMOKER ||
             &block == &Blocks::BLAST_FURNACE) {
    // `AbstractFurnaceBlock` 是 `BaseEntityBlock` 的子类，容器信号走方块实体；
    // `containers.cpp` 已把三种熔炉 BE 描述符的 `analogOutput` 接到
    // `containerComparatorSignal`，此处只需把方块侧的槽位接上。
    s.getAnalogOutputSignal = &furnaceAnalogOutput;
  } else if (&block == &Blocks::COPPER_GOLEM_STATUE ||
             &block == &Blocks::EXPOSED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::WEATHERED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::OXIDIZED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::WAXED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE ||
             &block == &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE) {
    s.getAnalogOutputSignal = &copperGolemStatueAnalogOutput;
  } else if (block.blockEntityType() == BlockEntityType::Shelf) {
    s.getAnalogOutputSignal = &shelfAnalogOutput;
  } else if (block.shortName().ends_with("lightning_rod")) {
    s.isSignalSource = &alwaysSignalSource;
    s.getSignal = &poweredFullSignal;
    s.getDirectSignal = [](const World &, Pos, const BlockState &st,
                           Direction d) {
      return (poweredOf(st) && directionOf(st, Direction::Up) == d) ? 15 : 0;
    };
  } else if (block.isCandleCake()) {
    s.getAnalogOutputSignal = &candleCakeAnalogOutput;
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
  return signalBehaviours_.isSignalSource &&
         signalBehaviours_.isSignalSource(world, state);
}

int Block::getSignal(const World &world, Pos pos, const BlockState &state,
                     Direction direction) const {
  return signalBehaviours_.getSignal
             ? signalBehaviours_.getSignal(world, pos, state, direction)
             : 0;
}

int Block::getDirectSignal(const World &world, Pos pos, const BlockState &state,
                           Direction direction) const {
  return signalBehaviours_.getDirectSignal
             ? signalBehaviours_.getDirectSignal(world, pos, state, direction)
             : 0;
}

int Block::getAnalogOutputSignal(World &world, Pos pos, const BlockState &state,
                                 Direction direction) const {
  return signalBehaviours_.getAnalogOutputSignal
             ? signalBehaviours_.getAnalogOutputSignal(world, pos, state,
                                                       direction)
             : 0;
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
