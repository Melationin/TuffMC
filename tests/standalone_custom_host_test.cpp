// No World, FixedGridWorld or game entity headers. Link only the kernels.
#include "tuff/simulation/block_entity_tick_pass.hpp"
#include "tuff/simulation/containers/brewing_core.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/world/item/potion_registry.hpp"
#include "tuff/simulation/scheduled_dispatch.hpp"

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
  stand->setItem(0, makePotionStack("minecraft:potion", "water"));
  stand->setItem(3, ItemStack(Items::NETHER_WART, 1));
  stand->setItem(4, ItemStack(Items::BLAZE_POWDER, 1));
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
}
