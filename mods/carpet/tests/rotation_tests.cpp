#include "rotation.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include <stdexcept>

using namespace tuff;

static void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

int main() {
  using enum Direction;
  check(!carpet::rotatorBlock, "rotatorBlock must default to false");
  // Test through the real random-slot and stack dispatch paths.
  auto fire = [](Direction source, const Block &target, Direction initial,
                 Direction expected, bool dropper = false, bool powered = false,
                 bool blocked = false, bool extended = false) {
    World world;
    world.loadChunk(0, 0);
    constexpr Pos pos{8, 64, 8};
    const Pos front = pos.relative(source);
    const auto base = (dropper ? Blocks::DROPPER : Blocks::DISPENSER)
                          .defaultState().with("facing", directionName(source));
    world.setBlock(pos, base, 2);
    auto state = target.defaultState().with("facing", directionName(initial));
    if (extended)
      state = state.with("extended", "true");
    world.setBlock(front, state, 2);
    if (blocked)
      world.setBlock(front.relative(initial), Blocks::OBSIDIAN.defaultState(), 2);
    if (powered)
      world.setBlock(front.relative(Down), Blocks::REDSTONE_BLOCK.defaultState(), 2);
    auto entity = dispenserEntityAt(world, pos);
    check(entity != nullptr, "missing source inventory");
    entity->setItem(4, itemStack(Items::CACTUS, 2));
    if (dropper)
      dropperTick(world, pos, base, world.random);
    else
      dispenserTick(world, pos, base, world.random);
    const auto result = world.getBlock(front);
    check(result.is(target) && result.getView("facing") == directionNameView(expected),
          "wrong target block or direction");
    check(entity->getItem(4) == itemStack(Items::CACTUS, carpet::rotatorBlock && !dropper ? 2 : 1),
          "wrong cactus consumption");
  };

  fire(East, Blocks::OBSERVER, North, North);
  carpet::rotatorBlock = true;
  check(hasCustomDispenseBehavior(&Items::CACTUS), "cactus behavior not active");
  fire(East, Blocks::OBSERVER, North, North, true);
  fire(East, Blocks::OBSERVER, North, Down);
  fire(West, Blocks::OBSERVER, North, Up);
  fire(North, Blocks::DISPENSER, Up, West);
  fire(South, Blocks::DROPPER, Up, East);
  fire(Up, Blocks::END_ROD, North, East);
  fire(Down, Blocks::OBSERVER, North, West);
  fire(East, Blocks::OBSERVER, West, East);
  fire(Up, Blocks::OBSERVER, Up, Down);
  fire(Down, Blocks::LOOM, North, West);
  fire(West, Blocks::CARVED_PUMPKIN, North, East);
  fire(Down, Blocks::HOPPER, North, East);
  fire(East, Blocks::HOPPER, Down, Down);
  fire(East, Blocks::FURNACE, North, North);
  fire(East, Blocks::PISTON, North, Down);
  fire(East, Blocks::PISTON, North, North, false, true);
  fire(East, Blocks::STICKY_PISTON, North, Down, false, true, true);
  fire(East, Blocks::PISTON, North, North, false, false, false, true);
  carpet::rotatorBlock = false;
  check(!hasCustomDispenseBehavior(&Items::CACTUS), "stale cactus behavior");
}
