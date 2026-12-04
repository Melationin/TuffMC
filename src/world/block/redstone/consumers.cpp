#include "tuff/world/block/redstone.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/core/shapes.hpp"

namespace tuff {
namespace {

std::string_view doorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_DOOR)) {
    return open ? "minecraft:block.iron_door.open"
                : "minecraft:block.iron_door.close";
  }
  if (state.block().shortName().ends_with("copper_door")) {
    return open ? "minecraft:block.copper_door.open"
                : "minecraft:block.copper_door.close";
  }
  if (state.is(Blocks::CHERRY_DOOR)) {
    return open ? "minecraft:block.cherry_wood_door.open"
                : "minecraft:block.cherry_wood_door.close";
  }
  if (state.is(Blocks::CRIMSON_DOOR) || state.is(Blocks::WARPED_DOOR)) {
    return open ? "minecraft:block.nether_wood_door.open"
                : "minecraft:block.nether_wood_door.close";
  }
  if (state.is(Blocks::BAMBOO_DOOR)) {
    return open ? "minecraft:block.bamboo_wood_door.open"
                : "minecraft:block.bamboo_wood_door.close";
  }
  return open ? "minecraft:block.wooden_door.open"
              : "minecraft:block.wooden_door.close";
}

std::string_view trapdoorSoundId(const BlockState &state, bool open) {
  if (state.is(Blocks::IRON_TRAPDOOR)) {
    return open ? "minecraft:block.iron_trapdoor.open"
                : "minecraft:block.iron_trapdoor.close";
  }
  if (state.block().shortName().ends_with("copper_trapdoor")) {
    return open ? "minecraft:block.copper_trapdoor.open"
                : "minecraft:block.copper_trapdoor.close";
  }
  if (state.is(Blocks::CHERRY_TRAPDOOR)) {
    return open ? "minecraft:block.cherry_wood_trapdoor.open"
                : "minecraft:block.cherry_wood_trapdoor.close";
  }
  if (state.is(Blocks::CRIMSON_TRAPDOOR) || state.is(Blocks::WARPED_TRAPDOOR)) {
    return open ? "minecraft:block.nether_wood_trapdoor.open"
                : "minecraft:block.nether_wood_trapdoor.close";
  }
  if (state.is(Blocks::BAMBOO_TRAPDOOR)) {
    return open ? "minecraft:block.bamboo_wood_trapdoor.open"
                : "minecraft:block.bamboo_wood_trapdoor.close";
  }
  return open ? "minecraft:block.wooden_trapdoor.open"
              : "minecraft:block.wooden_trapdoor.close";
}

void copperBulbCheckAndFlip(World &world, Pos pos, const BlockState &state) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    BlockState next = state;
    if (!poweredOf(state)) {
      next = next.with(PropertyKind::Lit,
                       litOf(state) ? std::uint8_t{0} : std::uint8_t{1});
      world.playSound(litOf(next) ? "minecraft:block.copper_bulb.turn_on"
                                  : "minecraft:block.copper_bulb.turn_off",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
    }
    world.setBlock(
        pos,
        next.with(PropertyKind::Powered,
                  signal ? std::uint8_t{1} : std::uint8_t{0}),
        3);
  }
}

} // namespace

void doorNeighborChanged(World &world, Pos pos, const BlockState &state,
                         const BlockRef &source, bool) {
  if (state.is(source.block() ? *source.block() : Blocks::AIR))
    return;
  const bool isLower = state.getView("half", "lower") == "lower";
  const bool signal =
      world.hasNeighborSignal(pos) ||
      world.hasNeighborSignal(
          pos.relative(isLower ? Direction::Up : Direction::Down));
  if (signal != poweredOf(state)) {
    if (signal != openOf(state)) {
      const float pitch = world.random.nextFloat() * 0.1f + 0.9f;
      world.playSound(doorSoundId(state, signal), SoundSource::Blocks, pos,
                      1.0f, pitch);
      world.gameEvent(signal ? GameEventId::BlockOpen : GameEventId::BlockClose,
                      pos);
    }
    const BlockState next =
        state
            .with(PropertyKind::Powered,
                  signal ? std::uint8_t{1} : std::uint8_t{0})
            .with(PropertyKind::Open,
                  signal ? std::uint8_t{1} : std::uint8_t{0});
    world.setBlock(pos, next, 2);
  }
}

BlockState doorUpdateShape(World &world, Pos, const BlockState &state,
                           Direction direction, Pos neighborPos,
                           const BlockState &neighbor) {
  const bool isLower = state.getView("half", "lower") == "lower";
  const bool matchAxis =
      (direction == Direction::Up && isLower) ||
      (direction == Direction::Down && !isLower);
  if (!matchAxis) {
    if (isLower && direction == Direction::Down &&
        !faceSturdy(world, neighborPos, neighbor, Direction::Up,
                    SupportType::Full))
      return airState();
    return state;
  }
  if (neighbor.block().isDoor() &&
      neighbor.getView("half") != state.getView("half")) {
    return neighbor.with("half", isLower ? "lower" : "upper");
  }
  return airState();
}

void trapdoorNeighborChanged(World &world, Pos pos, const BlockState &state,
                             const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    BlockState next =
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0});
    if (openOf(state) != signal) {
      next = next.with(PropertyKind::Open,
                       signal ? std::uint8_t{1} : std::uint8_t{0});
      const float pitch = world.random.nextFloat() * 0.1f + 0.9f;
      world.playSound(trapdoorSoundId(state, signal), SoundSource::Blocks, pos,
                      1.0f, pitch);
      world.gameEvent(signal ? GameEventId::BlockOpen : GameEventId::BlockClose,
                      pos);
    }
    world.setBlock(pos, next, 2);
    if (waterloggedOf(next))
      world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                              Fluids::water().tickDelay());
  }
}

void copperBulbOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    copperBulbCheckAndFlip(world, pos, state);
}

void copperBulbNeighborChanged(World &world, Pos pos, const BlockState &state,
                               const BlockRef &, bool) {
  copperBulbCheckAndFlip(world, pos, state);
}

} // namespace tuff
