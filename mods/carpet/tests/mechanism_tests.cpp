#include "mechanisms.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

using namespace tuff;

namespace {
void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

void chains() {
  World world;
  world.loadChunk(0, 0);
  const Pos base{5, 64, 5};
  const Pos first = base.relative(Direction::East);
  const Pos above = first.relative(Direction::Up);
  const Pos side = first.relative(Direction::North);
  const auto iron = Blocks::IRON_CHAIN.defaultState();
  const auto stone = Blocks::STONE.defaultState();
  world.rawSetBlock(base, Blocks::PISTON.defaultState().with("facing", "east"));
  world.rawSetBlock(first, iron);
  world.rawSetBlock(above, stone);
  world.rawSetBlock(side, stone);
  auto pushed = [&](bool extending = true) {
    PistonStructureResolver resolver(world, base, Direction::East, extending);
    check(resolver.resolve(), "unexpectedly blocked piston");
    const auto line = resolver.toPush();
    return std::vector<Pos>(line.begin(), line.end());
  };
  check(pushed() == std::vector<Pos>{first}, "disabled chain");
  carpet::chainStone = "true";
  check(pushed() == std::vector<Pos>{first, above}, "only long ends stick");
  world.rawSetBlock(above, iron.with("axis", "z"));
  check(pushed().size() == 1, "perpendicular chain");
  world.rawSetBlock(above, iron.with("waterlogged", "true"));
  check(pushed().size() == 2, "same chain with different waterlogged state");
  world.rawSetBlock(above, Blocks::END_ROD.defaultState().with("facing", "down"));
  check(pushed().size() == 2, "aligned end rod");
  world.rawSetBlock(above, Blocks::END_ROD.defaultState().with("facing", "east"));
  check(pushed().size() == 1, "perpendicular end rod");
  world.rawSetBlock(above, Blocks::OAK_FENCE_GATE.defaultState());
  check(pushed().size() == 1, "unstable bottom center");
  world.rawSetBlock(above, Blocks::STONE_SLAB.defaultState().with("type", "top"));
  check(pushed().size() == 1, "unsupported bottom center");
  carpet::chainStone = "stick_to_all";
  check(pushed() == std::vector<Pos>{first, above}, "all still respects chain axis");
  world.rawSetBlock(above, Blocks::OBSIDIAN.defaultState());
  check(pushed().size() == 1, "stick_to_all cannot bypass immovability");

  carpet::chainStone = "true";
  world.rawSetBlock(first, Blocks::SLIME_BLOCK.defaultState());
  world.rawSetBlock(side, iron);
  check(pushed() == std::vector<Pos>{first, side}, "slime grabs chain side");
  world.rawSetBlock(side, airState());
  world.rawSetBlock(first, airState());
  const Pos near = first.relative(Direction::East);
  const Pos far = near.relative(Direction::East);
  world.rawSetBlock(near, iron.with("axis", "x"));
  world.rawSetBlock(far, stone);
  check(pushed(false) == std::vector<Pos>{far, near}, "pull scans behind first");
  world.rawSetBlock(near, iron);
  check(pushed(false) == std::vector<Pos>{near}, "pull respects axis");

  world.rawSetBlock(near, airState());
  world.rawSetBlock(far, airState());
  const auto copper = Blocks::WAXED_OXIDIZED_COPPER_CHAIN.defaultState();
  world.rawSetBlock(first, copper);
  world.rawSetBlock(above, stone);
  world.setBlock(base.relative(Direction::West), Blocks::REDSTONE_BLOCK.defaultState(), 3);
  for (int i = 0; i < 4; ++i)
    world.tick();
  check(world.getBlock(near) == copper && world.getBlock(above).isAir() &&
            world.getBlock(near.relative(Direction::Up)) == stone,
        "powered piston actually moves the copper chain and its load");
  carpet::chainStone = "false";
}

void suppression() {
  const Pos center{7, 64, 7};
  const Pos barrier = center.relative(Direction::West);
  const Pos rail = barrier.relative(Direction::Up);
  const Pos lamp = center.relative(Direction::East);
  const auto off = Blocks::ACTIVATOR_RAIL.defaultState();
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock(barrier, Blocks::BARRIER.defaultState());
  world.rawSetBlock(rail, off);
  world.neighborChanged(barrier, Blocks::STONE);
  check(!world.hasScheduledTick(barrier, Blocks::BARRIER), "disabled barrier");
  carpet::updateSuppressionBlock = 0;
  world.rawSetBlock(rail, Blocks::POWERED_RAIL.defaultState());
  world.neighborChanged(barrier, Blocks::STONE);
  world.rawSetBlock(rail, off.with("powered", "true"));
  world.neighborChanged(barrier, Blocks::STONE);
  check(!world.hasScheduledTick(barrier, Blocks::BARRIER), "wrong or powered rail");

  world.rawSetBlock(rail, off);
  world.rawSetBlock(lamp.relative(Direction::East), Blocks::REDSTONE_BLOCK.defaultState());
  world.traceUpdates = true;
  // West changes the budget. East still runs, lighting the lamp and queuing
  // six shape updates. Only newly enqueued entries count against the budget.
  for (int remaining : {0, 2, 10}) {
    carpet::updateSuppressionBlock = remaining;
    world.rawSetBlock(lamp, Blocks::REDSTONE_LAMP.defaultState());
    world.log.clear();
    world.updateNeighborsAt(center, Blocks::STONE);
    int shapes = 0, skipped = 0;
    for (const auto &entry : world.log) {
      shapes += entry.kind == "shape";
      skipped += entry.kind == "neighbor_update_limit";
    }
    check(litOf(world.getBlock(lamp)) && shapes == std::min(remaining, 6) &&
              skipped == (remaining < 6 ? 1 : 0), "active chain budget");
    check(world.hasScheduledTick(barrier, Blocks::BARRIER) &&
              !poweredOf(world.getBlock(rail)), "delayed rail power");
    world.rawSetBlock(lamp, Blocks::REDSTONE_LAMP.defaultState());
    world.log.clear();
    world.neighborChanged(lamp, Blocks::STONE);
    check(std::count_if(world.log.begin(), world.log.end(), [](const auto &e) {
            return e.kind == "shape";
          }) == 6, "next top-level update starts fresh");
  }
  check(world.scheduledTickCount() == 1, "coalesced barrier tick");
  int writes = 0;
  world.observers().blockUpdateObserver = [&](Pos pos, const BlockState &s, int flags) {
    if (pos != rail || !poweredOf(s))
      return;
    ++writes;
    check(flags == 262 && world.getSignal(barrier, Direction::Down) == 15 &&
              world.getSignal(barrier, Direction::Up) == 0 &&
              world.getDirectSignal(barrier, Direction::Down) == 0,
          "transient downward weak signal and exact flags");
  };
  carpet::updateSuppressionBlock = -1;
  world.tick();
  check(writes == 1 && poweredOf(world.getBlock(rail)) &&
            world.getSignal(barrier, Direction::Down) == 0,
        "scheduled tick survives rule disable and restores signal");
  world.observers().blockUpdateObserver = {};
  carpet::updateSuppressionBlock = 0;
  world.neighborChanged(rail, Blocks::STONE);
  check(!poweredOf(world.getBlock(rail)) &&
            world.hasScheduledTick(barrier, Blocks::BARRIER),
        "rail losing power schedules its own barrier");
  world.rawSetBlock(rail, Blocks::POWERED_RAIL.defaultState());
  world.tick();
  check(!poweredOf(world.getBlock(rail)), "recheck rail identity on tick");
  carpet::updateSuppressionBlock = -1;
}

constexpr Pos origin{8, 64, 8};
constexpr Pos top = origin.relative(Direction::Up);

void applyMeal(World &world) {
  auto stack = itemStack("minecraft:bone_meal", 2);
  ItemUseOnParams params;
  params.clickedPos = origin;
  const auto result = useItemOnBlock(world, stack, params);
  check(result.outcome == InteractionOutcome::Success && stack.count == 1,
        "valid target consumes one bone meal");
}

void coralTargets() {
  World world;
  world.loadChunk(0, 0);
  const auto plant = Blocks::FIRE_CORAL.defaultState();
  const auto fan = Blocks::TUBE_CORAL_FAN.defaultState();
  const auto valid = [&](const BlockState &s) {
    world.rawSetBlock(origin, s);
    return s.block().isValidBonemealTarget(world, origin, s);
  };
  world.rawSetBlock(origin.relative(Direction::Down), Blocks::STONE.defaultState());
  world.rawSetBlock(top, Blocks::WATER.defaultState().with("level", "4"));
  check(!valid(plant) && !valid(fan), "disabled coral");
  carpet::renewableCoral = "true";
  check(valid(plant) && !valid(fan), "true only supports plants under water");
  carpet::renewableCoral = "expanded";
  check(valid(plant) && valid(fan) && !valid(Blocks::TUBE_CORAL_WALL_FAN.defaultState()) &&
            !valid(Blocks::DEAD_TUBE_CORAL_FAN.defaultState()) &&
            !valid(Blocks::DEAD_FIRE_CORAL.defaultState()) &&
            !valid(plant.with("waterlogged", "false")), "expanded target classes");
  world.rawSetBlock(top, airState());
  check(!valid(plant), "water required above");
  world.rawSetBlock(top, Blocks::IRON_CHAIN.defaultState().with("waterlogged", "true"));
  check(valid(plant), "waterlogged host counts as water above");
  // Java LCG: seed 0 fails the roll. 4096 selects claw, whose root needs
  // literal water above it. A failed feature restores the original state.
  world.random.setSeed(0);
  applyMeal(world);
  check(world.getBlock(origin) == plant, "failed roll leaves plant");
  world.random.setSeed(4096);
  applyMeal(world);
  Random afterClaw(4096);
  (void)afterClaw.nextFloat();
  (void)afterClaw.nextInt(3);
  check(world.getBlock(origin) == plant &&
            world.random.rawState() == afterClaw.rawState(),
        "failed claw restores plant without a color or sponge roll");
  // Tree reports success even with a rejected root. Seed 2 at performBonemeal
  // gives variant 1, a sponge roll of zero, then offsets (-8,3,5).
  const auto sponge = origin.offset(-8, 3, 5);
  world.rawSetBlock(sponge, Blocks::BRAIN_CORAL_BLOCK.defaultState());
  world.random.setSeed(2);
  check(plant.block().performBonemeal(world, origin, plant) &&
            world.getBlock(origin).is(Blocks::WATER) &&
            world.getBlock(sponge).is(Blocks::WET_SPONGE), "sponge RNG order");
}

// After the success roll: 4096 -> claw, 4099 -> tree, 4098 -> mushroom.
// Mushroom edges can still receive wall decorations from adjacent blocks.
void coralFeature(int seed, const Block &source, const Block &expected) {
  World world;
  world.loadChunk(0, 0);
  for (int x = -6; x <= 6; ++x)
    for (int z = -6; z <= 6; ++z)
      for (int y = -3; y <= 11; ++y)
        world.rawSetBlock(origin.offset(x, y, z), Blocks::WATER.defaultState());
  world.rawSetBlock(origin.relative(Direction::Down), Blocks::STONE.defaultState());
  world.rawSetBlock(origin, source.defaultState());
  world.random.setSeed(seed);
  applyMeal(world);
  int count = 0;
  for (int x = -6; x <= 6; ++x)
    for (int z = -6; z <= 6; ++z)
      for (int y = -3; y <= 11; ++y) {
        const auto state = world.getBlock(origin.offset(x, y, z));
        if (world.hasTag(state, BlockTag::CoralBlocks)) {
          check(state.is(expected), "wrong coral color");
          ++count;
        }
      }
  check(count > 1, "coral feature grew multiple blocks");
  check(seed == 4098 ? !world.getBlock(origin).is(expected)
                     : world.getBlock(origin).is(expected),
        "mushroom excludes edges, claw and tree place their root");
}

void coralDispenser() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos = origin.relative(Direction::West);
  const auto dispenser = Blocks::DISPENSER.defaultState().with("facing", "east");
  world.setBlock(pos, dispenser, 3);
  const auto entity = dispenserEntityAt(world, pos);
  check(entity != nullptr, "missing dispenser");
  entity->setItem(0, itemStack("minecraft:bone_meal", 3));
  const auto fan = Blocks::BRAIN_CORAL_FAN.defaultState();
  world.rawSetBlock(origin.relative(Direction::Down), Blocks::STONE.defaultState());
  world.rawSetBlock(origin, fan);
  world.rawSetBlock(top, Blocks::WATER.defaultState());
  auto fire = [&](int seed) {
    world.random.setSeed(seed);
    Blocks::DISPENSER.tick(world, pos, dispenser, world.random);
    return entity->getItem(0).count;
  };
  carpet::renewableCoral = "false";
  check(fire(42) == 3 && world.getBlock(origin) == fan, "disabled dispenser");
  carpet::renewableCoral = "expanded";
  check(fire(0) == 2 && world.getBlock(origin) == fan, "dispenser failed roll");
  check(fire(42) == 1 && world.getBlock(origin).is(Blocks::BRAIN_CORAL_BLOCK),
        "dispenser successful claw");
  carpet::renewableCoral = "false";
}
} // namespace

int main() {
  check(carpet::chainStone == "false" && carpet::renewableCoral == "false" &&
            carpet::updateSuppressionBlock == -1, "rule defaults");
  chains();
  suppression();
  coralTargets();
  carpet::renewableCoral = "true";
  coralFeature(4096, Blocks::FIRE_CORAL, Blocks::FIRE_CORAL_BLOCK);
  coralFeature(4099, Blocks::HORN_CORAL, Blocks::HORN_CORAL_BLOCK);
  carpet::renewableCoral = "expanded";
  coralFeature(4098, Blocks::BUBBLE_CORAL_FAN, Blocks::BUBBLE_CORAL_BLOCK);
  coralFeature(4099, Blocks::TUBE_CORAL_FAN, Blocks::TUBE_CORAL_BLOCK);
  coralDispenser();
}
