#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace tuff;

namespace {

using Grid = FixedGridWorld<32, 32>;

void initGrid(Grid &grid, std::int64_t seed = 20261) {
  registerStandardBlocksPack(grid.behaviours());
  grid.finalizeBehaviours();
  grid.random.setSeed(seed);
}

void tickN(Grid &grid, int n) {
  for (int i = 0; i < n; ++i)
    grid.tick();
}

void testContainerInventoryCore() {
  // 1. Basic single chest / barrel / shulker box slot operations, clamping, summary cache.
  sim::ContainerInventory chestInv(sim::ContainerKind::Chest);
  assert(chestInv.size() == 27);
  assert(chestInv.isEmpty());
  assert(!chestInv.isInventoryFull());
  assert(chestInv.occupiedSlotCount() == 0);
  assert(chestInv.fullSlotCount() == 0);
  assert(chestInv.singleComparatorSignal() == 0);

  // 1 item -> signal 1
  chestInv.setItem(0, ItemStack(Items::STONE, 1));
  assert(!chestInv.isEmpty());
  assert(chestInv.occupiedSlotCount() == 1);
  assert(chestInv.fullSlotCount() == 0);
  assert(chestInv.singleComparatorSignal() == 1);

  // Clamping at item's maxStackSize (16 for ender pearl, 64 for stone, 1 for diamond sword).
  chestInv.setItem(1, ItemStack(Items::ENDER_PEARL, 64));
  assert(chestInv.getItem(1).count == 16);
  assert(chestInv.fullSlotCount() == 1);

  chestInv.setItem(2, ItemStack(Items::STONE, 99));
  assert(chestInv.getItem(2).count == 64);

  // restoreLoadedItem preserves loaded count without clamping to 64.
  chestInv.restoreLoadedItem(3, ItemStack(Items::STONE, 80));
  assert(chestInv.getItem(3).count == 80);

  // removeItem & removeItemNoUpdate
  ItemStack taken = chestInv.removeItem(2, 10);
  assert(taken.is(Items::STONE) && taken.count == 10);
  assert(chestInv.getItem(2).count == 54);
  ItemStack all = chestInv.removeItemNoUpdate(3);
  assert(all.is(Items::STONE) && all.count == 80);
  assert(chestInv.getItem(3).empty());

  // Half full barrel (13.5 stacks -> 13*64 + 32 = signal 8) and full barrel (27*64 = signal 15).
  sim::ContainerInventory barrelInv(sim::ContainerKind::Barrel);
  for (int i = 0; i < 13; ++i)
    barrelInv.setItem(i, ItemStack(Items::STONE, 64));
  barrelInv.setItem(13, ItemStack(Items::STONE, 32));
  assert(barrelInv.singleComparatorSignal() == 8);
  for (int i = 13; i < 27; ++i)
    barrelInv.setItem(i, ItemStack(Items::STONE, 64));
  assert(barrelInv.isInventoryFull());
  assert(barrelInv.fullSlotCount() == 27);
  assert(barrelInv.singleComparatorSignal() == 15);

  // canMergeContainerItems
  assert(sim::canMergeContainerItems(ItemStack(Items::STONE, 10),
                                     ItemStack(Items::STONE, 5)));
  assert(!sim::canMergeContainerItems(ItemStack(Items::STONE, 64),
                                      ItemStack(Items::STONE, 1)));
  assert(!sim::canMergeContainerItems(ItemStack(Items::STONE, 10),
                                      ItemStack(Items::DIRT, 1)));

  // Placement rules: ShulkerBox, Furnace, BrewingStand, Crafter
  sim::ContainerInventory shulkerInv(sim::ContainerKind::ShulkerBox);
  assert(shulkerInv.canPlaceItem(0, ItemStack(Items::DIAMOND, 1)));
  assert(!shulkerInv.canPlaceItem(0, ItemStack(Items::SHULKER_BOX, 1)));
  assert(!shulkerInv.canPlaceItem(0, ItemStack(Items::BLUE_SHULKER_BOX, 1)));

  sim::ContainerInventory furnaceInv(sim::ContainerKind::Furnace);
  assert(furnaceInv.canPlaceItem(0, ItemStack(Items::IRON_ORE, 1)));
  assert(furnaceInv.canPlaceItem(1, ItemStack(Items::COAL, 1)));
  assert(furnaceInv.canPlaceItem(1, ItemStack(Items::BUCKET, 1)));
  assert(!furnaceInv.canPlaceItem(1, ItemStack(Items::STONE, 1)));
  assert(!furnaceInv.canPlaceItem(2, ItemStack(Items::IRON_INGOT, 1)));
  furnaceInv.setItem(1, ItemStack(Items::BUCKET, 1));
  assert(!furnaceInv.canPlaceItem(1, ItemStack(Items::BUCKET, 1)));

  sim::ContainerInventory brewingInv(sim::ContainerKind::BrewingStand);
  assert(brewingInv.canPlaceItem(0, ItemStack(Items::POTION, 1)));
  assert(brewingInv.canPlaceItem(1, ItemStack(Items::GLASS_BOTTLE, 1)));
  assert(!brewingInv.canPlaceItem(0, ItemStack(Items::STONE, 1)));
  assert(brewingInv.canPlaceItem(3, ItemStack(Items::NETHER_WART, 1)));
  assert(!brewingInv.canPlaceItem(3, ItemStack(Items::DIAMOND, 1)));
  assert(brewingInv.canPlaceItem(4, ItemStack(Items::BLAZE_POWDER, 1)));
  assert(!brewingInv.canPlaceItem(4, ItemStack(Items::COAL, 1)));
  brewingInv.setItem(0, ItemStack(Items::POTION, 1));
  assert(!brewingInv.canPlaceItem(0, ItemStack(Items::POTION, 1)));

  sim::ContainerInventory crafterInv(sim::ContainerKind::Crafter);
  crafterInv.setSlotDisabled(4, true);
  assert(!crafterInv.canPlaceItem(4, ItemStack(Items::STICK, 1)));
  assert(crafterInv.crafterAnalogSignal() == 1);
  crafterInv.setItem(0, ItemStack(Items::STICK, 1));
  assert(crafterInv.crafterAnalogSignal() == 2);
}

void testDoubleChestAndBlockedSignal() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  // Place floor
  for (int x = -2; x <= 12; ++x)
    for (int z = -2; z <= 12; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // 1. Place single chest facing north, then place second chest next to it via chestPlacementStateT.
  const BlockState firstChest = sim::chestPlacementStateT(
      grid, {0, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(firstChest.getView("facing") == "north");
  assert(firstChest.getView("type") == "single");
  assert(grid.setBlock({0, 10, 0}, firstChest));
  assert(grid.containerAt({0, 10, 0}) != nullptr);

  const BlockState secondChest = sim::chestPlacementStateT(
      grid, {1, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(secondChest.getView("facing") == "north");
  assert(secondChest.getView("type") == "right");
  assert(grid.setBlock({1, 10, 0}, secondChest));
  assert(grid.getBlock({0, 10, 0}).getView("type") == "left");
  assert(grid.getBlock({1, 10, 0}).getView("type") == "right");

  // 54-slot double chest analog signal: fill 27 slots of right half -> 50% -> signal 8.
  for (int i = 0; i < 27; ++i)
    grid.setContainerItem({1, 10, 0}, i, ItemStack(Items::STONE, 64));
  assert(grid.getAnalogOutputSignal({0, 10, 0}, grid.getBlock({0, 10, 0}),
                                    Direction::North) == 8);
  assert(grid.getAnalogOutputSignal({1, 10, 0}, grid.getBlock({1, 10, 0}),
                                    Direction::North) == 8);

  // Fill all 54 slots -> signal 15.
  for (int i = 0; i < 27; ++i)
    grid.setContainerItem({0, 10, 0}, i, ItemStack(Items::STONE, 64));
  assert(grid.getAnalogOutputSignal({0, 10, 0}, grid.getBlock({0, 10, 0}),
                                    Direction::North) == 15);

  // Blocked by redstone conductor above either half -> signal 0 for both!
  assert(grid.setBlock({0, 11, 0}, Blocks::STONE.defaultState()));
  assert(grid.getAnalogOutputSignal({0, 10, 0}, grid.getBlock({0, 10, 0}),
                                    Direction::North) == 0);
  assert(grid.getAnalogOutputSignal({1, 10, 0}, grid.getBlock({1, 10, 0}),
                                    Direction::North) == 0);

  // Non-conductor (GLASS) above chest does NOT block it!
  assert(grid.setBlock({0, 11, 0}, Blocks::GLASS.defaultState()));
  assert(grid.getAnalogOutputSignal({0, 10, 0}, grid.getBlock({0, 10, 0}),
                                    Direction::North) == 15);

  // 2. Copper chest double pairing & oxidation stage sync.
  const BlockState copperA = Blocks::WAXED_OXIDIZED_COPPER_CHEST.defaultState()
                                 .with("facing", "north")
                                 .with("type", "single");
  assert(grid.setBlock({4, 10, 0}, copperA));
  const BlockState copperB = sim::chestPlacementStateT(
      grid, {5, 10, 0}, Blocks::COPPER_CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(copperB.is(Blocks::COPPER_CHEST));
  assert(copperB.getView("type") == "right");
  assert(grid.setBlock({5, 10, 0}, copperB));
  assert(grid.getBlock({4, 10, 0}).is(Blocks::COPPER_CHEST));
  assert(grid.getBlock({4, 10, 0}).getView("type") == "left");
  assert((sim::resolveDoubleChestPartnerT(grid, {4, 10, 0},
                                          grid.getBlock({4, 10, 0})) ==
          Pos{5, 10, 0}));

  // 3. Trapped chest signal via openCount.
  assert(grid.setBlock({8, 10, 0}, Blocks::TRAPPED_CHEST.defaultState()));
  grid.containerAt({8, 10, 0})->openCount = 3;
  assert(grid.getSignal({8, 10, 0}, Direction::North) == 3);
  assert(grid.getDirectSignal({8, 10, 0}, Direction::Up) == 3);
  assert(grid.getDirectSignal({8, 10, 0}, Direction::North) == 0);
}

void testItemDropsPhysicsAndShulkerNoDrop() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  for (int x = -2; x <= 12; ++x)
    for (int z = -2; z <= 12; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // 1. Place chest at {2, 12, 2} with 64 diamonds and 17 oak planks, then break it.
  assert(grid.setBlock({2, 12, 2}, Blocks::CHEST.defaultState()));
  grid.setContainerItem({2, 12, 2}, 0, ItemStack(Items::DIAMOND, 64));
  grid.setContainerItem({2, 12, 2}, 5, ItemStack(Items::OAK_PLANKS, 17));
  assert(grid.removeBlock({2, 12, 2}));
  assert(grid.containerAt({2, 12, 2}) == nullptr);
  assert(grid.gridEntityCount() > 0);

  int diamondTotal = 0;
  int planksTotal = 0;
  for (const auto &e : grid.gridEntities()) {
    assert(e->kind == GridEntityKind::Item);
    if (e->itemStack.is(Items::DIAMOND))
      diamondTotal += e->itemStack.count;
    else if (e->itemStack.is(Items::OAK_PLANKS))
      planksTotal += e->itemStack.count;
  }
  assert(diamondTotal == 64);
  assert(planksTotal == 17);

  // Tick 60 ticks: dropped items fall and settle on the stone floor at y=10.
  tickN(grid, 60);
  diamondTotal = 0;
  planksTotal = 0;
  for (const auto &e : grid.gridEntities()) {
    assert(!e->removed);
    assert(e->onGround);
    assert(e->position.y >= 9.99 && e->position.y <= 10.05);
    if (e->itemStack.is(Items::DIAMOND))
      diamondTotal += e->itemStack.count;
    else if (e->itemStack.is(Items::OAK_PLANKS))
      planksTotal += e->itemStack.count;
  }
  assert(diamondTotal == 64);
  assert(planksTotal == 17);

  // 2. Test explicit item merging and 6000-tick despawn.
  grid.spawnItemEntity({8.5, 10.0, 8.5}, ItemStack(Items::IRON_INGOT, 10), {},
                       0);
  grid.spawnItemEntity({8.6, 10.0, 8.5}, ItemStack(Items::IRON_INGOT, 15), {},
                       0);
  tickN(grid, 45);
  int ironEntities = 0;
  int ironCount = 0;
  for (const auto &e : grid.gridEntities()) {
    if (e->itemStack.is(Items::IRON_INGOT)) {
      ++ironEntities;
      ironCount += e->itemStack.count;
    }
  }
  assert(ironEntities == 1);
  assert(ironCount == 25);

  // Fast-forward itemAge to 5998 and tick 3 times -> despawns at 6000.
  for (const auto &e : grid.gridEntities()) {
    if (e->itemStack.is(Items::IRON_INGOT))
      const_cast<GridEntity *>(e.get())->itemAge = 5998;
  }
  tickN(grid, 3);
  ironCount = 0;
  for (const auto &e : grid.gridEntities()) {
    if (e->itemStack.is(Items::IRON_INGOT))
      ironCount += e->itemStack.count;
  }
  assert(ironCount == 0);

  // 3. Breaking a ShulkerBox does NOT scatter its items as loose item entities.
  const std::size_t beforeShulker = grid.gridEntityCount();
  assert(grid.setBlock({6, 10, 2}, Blocks::SHULKER_BOX.defaultState()));
  assert(grid.containerAt({6, 10, 2}) != nullptr);
  assert(!grid.containerAt({6, 10, 2})
              ->inv.canPlaceItem(0, ItemStack(Items::SHULKER_BOX, 1)));
  grid.setContainerItem({6, 10, 2}, 0, ItemStack(Items::EMERALD, 12));
  assert(grid.removeBlock({6, 10, 2}));
  assert(grid.containerAt({6, 10, 2}) == nullptr);
  assert(grid.gridEntityCount() == beforeShulker);
}

void testComposterAndLiveComparatorCircuit() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  for (int x = -2; x <= 14; ++x)
    for (int z = -2; z <= 14; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // 1. Composter insertion up to level 7 -> 20 ticks -> level 8 -> comparator signal 8 -> extract bone meal -> 0.
  assert(grid.setBlock({0, 10, 0}, Blocks::COMPOSTER.defaultState()));
  assert(grid.setBlock(
      {1, 10, 0},
      redstone_sim::comparatorPlacementStateT(Direction::East)));
  for (int x = 2; x <= 10; ++x) {
    assert(grid.setBlock(
        {x, 10, 0},
        redstone_sim::redstoneWirePlacementStateT(grid, {x, 10, 0})));
  }

  // Insert guaranteed-100% compostables (pumpkin pie has 1.0 chance) until level 7.
  for (int step = 0; step < 7; ++step) {
    assert(sim::composterTryInsertItemT(grid, {0, 10, 0},
                                        grid.getBlock({0, 10, 0}),
                                        ItemStack(Items::PUMPKIN_PIE, 1)));
  }
  assert(sim::composterAnalogSignal(grid.getBlock({0, 10, 0})) == 7);
  assert(grid.hasScheduledTick({0, 10, 0}, Blocks::COMPOSTER));

  tickN(grid, 20);
  assert(sim::composterAnalogSignal(grid.getBlock({0, 10, 0})) == 8);
  tickN(grid, 2);
  assert(grid.getBlock({1, 10, 0}).getView("powered") == "true");
  assert(grid.comparatorOutput({1, 10, 0}) == 8);
  assert(grid.getBlock({2, 10, 0}).getView("power") == "8");
  assert(grid.getBlock({9, 10, 0}).getView("power") == "1");
  assert(grid.getBlock({10, 10, 0}).getView("power") == "0");

  // Extract bone meal -> resets to level 0, comparator turns off.
  ItemStack bonemeal = sim::composterTryExtractBoneMealT(
      grid, {0, 10, 0}, grid.getBlock({0, 10, 0}));
  assert(bonemeal.is(Items::BONE_MEAL) && bonemeal.count == 1);
  assert(sim::composterAnalogSignal(grid.getBlock({0, 10, 0})) == 0);
  tickN(grid, 2);
  assert(grid.getBlock({1, 10, 0}).getView("powered") == "false");
  assert(grid.getBlock({2, 10, 0}).getView("power") == "0");

  // 2. Live comparator reading double chest through wire.
  assert(grid.setBlock({0, 10, 4},
                       Blocks::CHEST.defaultState()
                           .with("facing", "north")
                           .with("type", "left")));
  assert(grid.setBlock({1, 10, 4},
                       Blocks::CHEST.defaultState()
                           .with("facing", "north")
                           .with("type", "right")));
  assert(grid.setBlock(
      {2, 10, 4},
      redstone_sim::comparatorPlacementStateT(Direction::East)));
  for (int x = 3; x <= 10; ++x) {
    assert(grid.setBlock(
        {x, 10, 4},
        redstone_sim::redstoneWirePlacementStateT(grid, {x, 10, 4})));
  }

  // Fill 18 slots of 54 (1/3 full -> floor(1/3 * 14) + 1 = 5).
  for (int i = 0; i < 18; ++i)
    grid.setContainerItem({1, 10, 4}, i, ItemStack(Items::STONE, 64));
  tickN(grid, 2);
  assert(grid.comparatorOutput({2, 10, 4}) == 5);
  assert(grid.getBlock({3, 10, 4}).getView("power") == "5");
  assert(grid.getBlock({7, 10, 4}).getView("power") == "1");
  assert(grid.getBlock({8, 10, 4}).getView("power") == "0");

  // Place solid stone above left half -> analog drops to 0; comparator updates on notify.
  assert(grid.setBlock({0, 11, 4}, Blocks::STONE.defaultState()));
  assert(grid.getAnalogOutputSignal({1, 10, 4}, grid.getBlock({1, 10, 4}),
                                    Direction::North) == 0);
  grid.setContainerChanged({1, 10, 4});
  tickN(grid, 2);
  assert(grid.comparatorOutput({2, 10, 4}) == 0);
  assert(grid.getBlock({3, 10, 4}).getView("power") == "0");

  // Remove blocking stone + notify -> comparator restores to 5.
  assert(grid.removeBlock({0, 11, 4}));
  grid.setContainerChanged({1, 10, 4});
  tickN(grid, 2);
  assert(grid.comparatorOutput({2, 10, 4}) == 5);
  assert(grid.getBlock({3, 10, 4}).getView("power") == "5");

  // 3. A-P1-4: BrewingStand 5-slot container, comparator analog signal & content drop.
  const Pos brewPos{0, 10, 8};
  const Pos brewComp{1, 10, 8};
  const Pos brewWire{2, 10, 8};
  assert(grid.setBlock(brewPos, Blocks::BREWING_STAND.defaultState()));
  assert(grid.setBlock(
      brewComp, redstone_sim::comparatorPlacementStateT(Direction::East)));
  assert(grid.setBlock(
      brewWire, redstone_sim::redstoneWirePlacementStateT(grid, brewWire)));
  assert(grid.containerAt(brewPos) != nullptr);
  assert(grid.containerAt(brewPos)->inv.size() == 5);
  assert(grid.getAnalogOutputSignal(brewPos, grid.getBlock(brewPos),
                                    Direction::East) == 0);

  // 1 potion in slot 0 (1/5 full -> floor(14 * 0.2) + 1 = 3).
  assert(grid.setContainerItem(brewPos, 0, ItemStack(Items::POTION, 1)));
  assert(grid.getAnalogOutputSignal(brewPos, grid.getBlock(brewPos),
                                    Direction::East) == 3);
  tickN(grid, 2);
  assert(grid.comparatorOutput(brewComp) == 3);
  assert(grid.getBlock(brewWire).getView("power") == "3");

  // Full 5 slots -> signal 15.
  assert(grid.setContainerItem(brewPos, 1, ItemStack(Items::POTION, 1)));
  assert(grid.setContainerItem(brewPos, 2, ItemStack(Items::POTION, 1)));
  assert(grid.setContainerItem(brewPos, 3, ItemStack(Items::NETHER_WART, 64)));
  assert(grid.setContainerItem(brewPos, 4, ItemStack(Items::BLAZE_POWDER, 64)));
  assert(grid.getAnalogOutputSignal(brewPos, grid.getBlock(brewPos),
                                    Direction::East) == 15);
  tickN(grid, 2);
  assert(grid.comparatorOutput(brewComp) == 15);
  assert(grid.getBlock(brewWire).getView("power") == "15");

  const std::size_t itemsBeforeBreak = grid.gridEntityCount();
  assert(grid.removeBlock(brewPos));
  assert(grid.containerAt(brewPos) == nullptr);
  assert(grid.gridEntityCount() > itemsBeforeBreak);
  tickN(grid, 2);
  assert(grid.comparatorOutput(brewComp) == 0);
  assert(grid.getBlock(brewWire).getView("power") == "0");
}

} // namespace

int main() {
  testContainerInventoryCore();
  testDoubleChestAndBlockedSignal();
  testItemDropsPhysicsAndShulkerNoDrop();
  testComposterAndLiveComparatorCircuit();
  std::cout << "standalone_container_storage_test passed\n";
  return 0;
}
