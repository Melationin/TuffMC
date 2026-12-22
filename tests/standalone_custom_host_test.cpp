// No World, FixedGridWorld or game entity headers. Link only the kernels.
#include "tuff/simulation/block_entity_tick_pass.hpp"
#include "tuff/simulation/containers/brewing_core.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/world/item/potion_registry.hpp"
#include "tuff/simulation/scheduled_dispatch.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/redstone/state_output.hpp"

#include <cassert>
#include <unordered_map>
#include <vector>

using namespace tuff;

namespace {
struct SparseHost {
  std::unordered_map<Pos, BlockState, PosHash> cells;
  struct Random {
    int nextInt(int) { return 0; }
  } random;
  struct Rules {
    bool waterSourceConversion = true;
    bool lavaSourceConversion = false;
  } rules;
  int fluidTicks = 0, blockTicks = 0, fizz = 0, drops = 0;
  std::vector<int> order;
  BlockState getBlock(Pos p) const {
    auto it = cells.find(p);
    return it == cells.end() ? Blocks::AIR.defaultState() : it->second;
  }
  bool setBlock(Pos p, BlockState state, int) {
    if (getBlock(p) == state)
      return false;
    cells.insert_or_assign(p, state);
    return true;
  }
  void scheduleTick(Pos, BlockRef, int) { ++blockTicks; }
  void scheduleFluidTick(Pos, FluidRef, int) { ++fluidTicks; }
  void levelEvent(int id, Pos, int) {
    assert(id == fluid_sim::kLevelEventLavaFizz);
    ++fizz;
  }
  void dropBlockLoot(Pos, BlockState) { ++drops; }
};

struct Circuit : SparseHost {
  bool hasScheduledTick(Pos, BlockRef) const { return blockTicks != 0; }
  bool hasNeighborSignal(Pos) const { return false; }
  void neighborChanged(Pos, BlockRef) { order.push_back(1); }
  void updateNeighborsAt(Pos, BlockRef, std::optional<Direction>) {
    order.push_back(2);
  }
};

void testSharedBinding() {
  Circuit host;
  BlockBehaviourTable<Circuit> table;
  BlockSimulationBehaviours<Circuit> extra;
  extra.triggerEvent = [](Circuit &, Pos, const BlockState &, int, int) {
    return true;
  };
  table.registerBlock(Blocks::OBSERVER, extra);
  table.registerBlock(Blocks::STONE, extra);
  redstone_core::registerRedstoneCorePack(table, BehaviourRegistrationMode::AllowOverride);
  table.finalize();
  const Pos p{1, 2, 3};
  auto state = Blocks::OBSERVER.defaultState().with("facing", "north");
  assert(table.triggerEvent(host, p, state, 0, 0));
  assert(table.triggerEvent(host, p, Blocks::STONE.defaultState(), 0, 0));
  table.tick(host, p, state);
  const auto powered = host.getBlock(p);
  assert(poweredOf(powered) && host.blockTicks == 1);
  assert(table.getSignal(host, p, powered, Direction::North) == 15);
  assert(table.getDirectSignal(host, p, powered, Direction::South) == 0);

  // The same binder works with the split registry and an explicit RNG.
  BlockUpdateCallbacks<Circuit, Circuit::Random &> updates;
  BlockSignalCallbacks<Circuit> signals;
  assert(redstone_core::bindRedstoneCore(Blocks::OBSERVER, updates, signals));
  assert(!redstone_core::bindRedstoneCore(Blocks::DIRT, updates, signals));
  sim::BlockDispatch{updates, host}.tick(p, powered, host.random);
  assert(!poweredOf(host.getBlock(p)) && host.blockTicks == 1);
  assert((host.order == std::vector<int>{1, 2, 1, 2}));
  assert(signals.getDirectSignal(host, p, powered, Direction::North) == 15);
  assert(redstone_sim::bindStateOutput(Blocks::CAULDRON, signals));
  assert(signals.getAnalogOutputSignal);
  assert(signals.getAnalogOutputSignal(host, p, Blocks::CAULDRON.defaultState(),
                                       Direction::North) == 0);
  assert(redstone_sim::bindStateOutput(Blocks::RESPAWN_ANCHOR, signals));
  const auto anchor = Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "3");
  assert(signals.getAnalogOutputSignal(host, p, anchor, Direction::North) == 11);
}

void testBlockDispatch() {
  SparseHost host;
  BlockBehaviourTable<SparseHost> table;
  BlockSimulationBehaviours<SparseHost> entry;
  entry.onPlace = [](SparseHost &w, Pos, const BlockState &,
                     const BlockState &old, bool moved) {
    assert(!moved && old.isAir());
    w.order.push_back(1);
  };
  entry.updateShape = [](SparseHost &w, Pos, const BlockState &s, Direction,
                         Pos, const BlockState &captured) {
    assert(captured.is(Blocks::STONE));
    w.order.push_back(2);
    return s.with("lit", "true");
  };
  entry.updateIndirectNeighbourShapes = [](SparseHost &w, Pos,
      const BlockState &, int flags, int depth) {
    assert(flags == 3 && depth == 7);
    w.order.push_back(3);
  };
  entry.neighborChanged = [](SparseHost &w, Pos, const BlockState &,
                             const BlockRef &source, bool moved) {
    assert(source.block() == &Blocks::STONE && moved);
    w.order.push_back(4);
  };
  entry.tick = [](SparseHost &w, Pos, const BlockState &s) {
    assert(s.getView("lit") == "true");
    w.order.push_back(5);
  };
  entry.triggerEvent = [](SparseHost &w, Pos, const BlockState &, int a, int b) {
    assert(a == 2 && b == 3);
    w.order.push_back(6);
    return true;
  };
  entry.affectNeighborsAfterRemoval = [](SparseHost &w, Pos, const BlockState &, bool) {
    w.order.push_back(7);
  };
  entry.isSignalSource = [](const SparseHost &, const BlockState &) { return true; };
  entry.getSignal = [](const SparseHost &, Pos, const BlockState &, Direction) { return 8; };
  entry.getDirectSignal = [](const SparseHost &, Pos, const BlockState &, Direction) { return 9; };
  entry.getAnalogOutputSignal = [](SparseHost &, Pos, const BlockState &, Direction) { return 10; };
  const auto &block = Blocks::REDSTONE_LAMP;
  table.registerBlock(block, entry);
  table.registerNoOverride(Blocks::STONE);
  table.finalize();
  const Pos p{1, 1, 1};
  const auto stone = Blocks::STONE.defaultState();
  const auto face = Direction::North;
  const auto original = block.defaultState();
  host.setBlock(p, original, 3);
  table.onPlace(host, p, original, Blocks::AIR.defaultState(), false);
  const auto lit = table.updateShape(host, p, original, face, p.relative(face), stone);
  host.setBlock(p, lit, 3);
  table.updateIndirectNeighbourShapes(host, p, lit, 3, 7);
  table.neighborChanged(host, p, lit, Blocks::STONE, true);
  assert(table.isSignalSource(host, lit));
  assert(table.getSignal(host, p, lit, face) == 8);
  assert(table.getDirectSignal(host, p, lit, face) == 9);
  assert(table.getAnalogOutputSignal(host, p, lit, face) == 10);
  auto tick = [&](BlockState s) { table.tick(host, p, s); };
  auto event = [&](BlockState s) { return table.triggerEvent(host, p, s, 2, 3); };
  const BlockEvent queued{p, block, 2, 3};
  assert(sim::dispatchBlockTick(host, p, &block, tick));
  assert(sim::dispatchBlockEvent(host, queued, event));
  host.setBlock(p, stone, 3);
  table.affectNeighborsAfterRemoval(host, p, lit, false);
  assert(!sim::dispatchBlockTick(host, p, &block, tick));
  assert(!sim::dispatchBlockEvent(host, queued, event));
  assert(!event(stone) && table.getSignal(host, p, stone, face) == 0);
  assert(table.updateShape(host, p, stone, face, p.relative(face), lit) == stone);
  assert((host.order == std::vector<int>{1, 2, 3, 4, 5, 6, 7}));
}

void testLiquidDispatch() {
  SparseHost host;
  BlockBehaviourTable<SparseHost> table;
  fluid_env_sim::registerLiquidBlocks(table);
  table.finalize();
  const Pos p{0, 1, 0}, below{0, 0, 0};
  const auto water = Blocks::WATER.defaultState();
  host.setBlock(p, water, 3);
  host.setBlock(below, Blocks::SOUL_SAND.defaultState(), 3);
  table.onPlace(host, p, water, Blocks::AIR.defaultState(), false);
  assert(host.fluidTicks == 1 && host.blockTicks == 1);
  auto due = [&](const BlockState &state) { table.tick(host, p, state); };
  assert(!sim::dispatchBlockTick(host, p, &Blocks::LAVA, due));
  assert(sim::dispatchBlockTick(host, p, &Blocks::WATER, due));
  assert(host.getBlock(p).is(Blocks::BUBBLE_COLUMN));
  assert(host.getBlock(p).getView("drag") == "false");

  host.setBlock(p, water, 3);
  host.setBlock(below, Blocks::TORCH.defaultState(), 3);
  bool matched = false;
  auto trace = [&](bool match) { matched = match; };
  auto run = [&](const BlockState &state, const FluidState &fluid) {
    fluid_sim::fluidTickT(host, p, state, fluid);
  };
  assert(!sim::dispatchFluidTick(host, p, &Fluids::flowingWater(), trace, run));
  assert(!matched && host.getBlock(below).is(Blocks::TORCH));
  assert(sim::dispatchFluidTick(host, p, &Fluids::water(), trace, run));
  assert(matched && host.getBlock(below).is(Blocks::WATER) && host.drops == 1);
  assert(!sim::dispatchFluidTick(host, {4, 2, 0}, &Fluids::empty(), trace, run));
  assert(matched);

  const auto lava = Blocks::LAVA.defaultState();
  host.setBlock(p, lava, 3);
  host.setBlock({1, 1, 0}, water, 3);
  table.neighborChanged(host, p, lava, Blocks::WATER, false);
  assert(host.getBlock(p).is(Blocks::OBSIDIAN) && host.fizz == 1);

  const auto slab = Blocks::OAK_SLAB.defaultState();
  host.setBlock(p, slab, 3);
  assert(fluid_sim::placeLiquidT(host, p, slab, fluidStateOf(water)));
  assert(waterloggedOf(host.getBlock(p)) && host.fluidTicks == 2);
  host.setBlock(p, water.with("level", "2"), 3);
  host.setBlock({-1, 1, 0}, water, 3);
  host.setBlock(below, Blocks::STONE.defaultState(), 3);
  auto next = [&] {
    return fluid_sim::fluidNewLiquidT(host, p, host.getBlock(p), Fluids::flowingWater());
  };
  assert(next().isSource());
  host.rules.waterSourceConversion = false;
  assert(!next().isSource());
}
struct Stand : sim::ContainerInventory {
  Stand() : ContainerInventory(sim::ContainerKind::BrewingStand) {}
  bool removed = false, potionCountInitialized = false;
  int fuel = 0, brewTime = 0, changes = 0, completions = 0;
  std::array<bool, 3> lastPotionCount{};
  std::string brewingIngredient;
  std::vector<ItemStack> dropped;

  static void tick(SparseHost &host, Pos p, const BlockState &state, Stand &stand) {
    sim::tickBrewingStand(
        stand, state, [](const ItemStack &s) { return s.is(Items::BLAZE_POWDER); },
        [&] { ++stand.changes; },
        [&](ItemStack stack) { stand.dropped.push_back(std::move(stack)); },
        [&] { ++stand.completions; },
        [&](BlockState updated) { host.setBlock(p, updated, 2); });
  }
};

void testContainerTicker() {
  sim::ContainerInventory chest(sim::ContainerKind::Chest, 2);
  chest.setItem(0, ItemStack(Items::STONE, 62));
  const auto left = sim::insertFromFace(chest, ItemStack(Items::STONE, 70),
                                        Direction::West);
  assert(left.count == 4 && chest.isInventoryFull());
  assert(chest.singleComparatorSignal() == 15);
  assert(chest.removeItem(0, 1).count == 1);
  assert(!chest.isInventoryFull() && chest.singleComparatorSignal() == 14);

  SparseHost host;
  const Pos p{4, 2, 1};
  host.setBlock(p, Blocks::BREWING_STAND.defaultState(), 3);
  auto stand = std::make_shared<Stand>();
  sim::BlockEntityTicker<SparseHost, Stand> entry{stand, p, Stand::tick};
  auto step = [&](bool ready = true) {
    return sim::tickBlockEntity(host, entry, [&](Pos at) {
      assert(at == p);
      return ready;
    });
  };
  const auto water = makePotionStack("minecraft:potion", "water");
  assert(!sim::insertFromFace(*stand, water, Direction::Up).empty());
  assert(sim::insertFromFace(*stand, water, Direction::East).empty());
  assert(sim::insertFromFace(*stand, ItemStack(Items::NETHER_WART),
                             Direction::Up).empty());
  assert(sim::insertFromFace(*stand, ItemStack(Items::BLAZE_POWDER),
                             Direction::North).empty());
  assert(!step(false) && !sim::invalidTicker(entry) && stand->changes == 0);
  assert(step() && stand->fuel == 19 && stand->brewTime == 400);
  assert(host.getBlock(p).getView("has_bottle_0") == "true");
  for (int i = 0; i < 399; ++i)
    assert(step());
  assert(stand->brewTime == 1 && !stand->getItem(3).empty());
  assert(step() && stand->completions == 1 && stand->getItem(3).empty());
  assert(stand->getItem(0).isSameItemSameComponents(
      makePotionStack("minecraft:potion", "awkward")));
  stand->setItem(3, ItemStack(Items::SUGAR, 100));
  assert(stand->getItem(3).count == 64 && step() && stand->brewTime == 400);
  assert(stand->removeItem(3, 2).count == 2);
  assert(stand->removeItemNoUpdate(3).count == 62);
  assert(step() && stand->brewTime == 0 && stand->completions == 1);
  stand->setItem(0, makePotionStack("minecraft:splash_potion", "water"));
  stand->setItem(3, ItemStack(Items::DRAGON_BREATH, 2));
  assert(step() && stand->brewTime == 400);
  stand->brewTime = 1;
  assert(step() && stand->getItem(0).is(Items::LINGERING_POTION));
  assert(stand->dropped.size() == 1 && stand->dropped[0].is(Items::GLASS_BOTTLE));
  stand->removed = true;
  assert(!step() && entry.entity.expired());
  entry.entity = stand;
  stand.reset();
  assert(!step() && sim::invalidTicker(entry));
}
} // namespace

int main() {
  testContainerTicker();
  testLiquidDispatch();
  testBlockDispatch();
  testSharedBinding();
}
