#include "world/block/redstone/internal.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/entity/entity.hpp"

namespace redstone {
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
  }
  // TODO: remaining analog-output blocks (furnace, smoker, blast_furnace,
  // brewing_stand, shulker_box, lectern, jukebox, chiseled_bookshelf,
  // decorated_pot, crafter) still lack BlockEntity storage.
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

} // namespace redstone
