#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/container_pack.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/crafter_core.hpp"
#include "tuff/simulation/containers/furnace_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>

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

std::optional<sim::SimCraftingMatch>
testCraftingRecipes(std::span<const ItemStack> slots) {
  if (slots.size() < 9)
    return std::nullopt;
  // 1. 9 gold_ingot -> 1 gold_block
  bool allGold = true;
  for (int i = 0; i < 9; ++i) {
    if (!slots[static_cast<std::size_t>(i)].is(Items::GOLD_INGOT)) {
      allGold = false;
      break;
    }
  }
  if (allGold) {
    return sim::SimCraftingMatch{ItemStack(Items::GOLD_BLOCK, 1), {}};
  }
  // 2. 2 iron_ingot in slots 0,1 (rest empty) -> heavy_weighted_pressure_plate
  if (slots[0].is(Items::IRON_INGOT) && slots[1].is(Items::IRON_INGOT)) {
    bool restEmpty = true;
    for (int i = 2; i < 9; ++i) {
      if (!slots[static_cast<std::size_t>(i)].empty()) {
        restEmpty = false;
        break;
      }
    }
    if (restEmpty) {
      return sim::SimCraftingMatch{
          ItemStack(Items::HEAVY_WEIGHTED_PRESSURE_PLATE, 1), {}};
    }
  }
  // 3. Cake: 3 milk_bucket (0..2), sugar (3,5), egg (4), wheat (6..8) + 3 bucket remainders
  if (slots[0].is(Items::MILK_BUCKET) && slots[1].is(Items::MILK_BUCKET) &&
      slots[2].is(Items::MILK_BUCKET) && slots[3].is(Items::SUGAR) &&
      slots[4].is(Items::EGG) && slots[5].is(Items::SUGAR) &&
      slots[6].is(Items::WHEAT) && slots[7].is(Items::WHEAT) &&
      slots[8].is(Items::WHEAT)) {
    return sim::SimCraftingMatch{
        ItemStack(Items::CAKE, 1),
        {ItemStack(Items::BUCKET, 1), ItemStack(Items::BUCKET, 1),
         ItemStack(Items::BUCKET, 1)}};
  }
  return std::nullopt;
}

std::optional<sim::SimSmeltingMatch>
testSmeltingRecipes(sim::ContainerKind kind, const ItemStack &ingredient) {
  if (ingredient.is(Items::RAW_IRON) &&
      (kind == sim::ContainerKind::Furnace ||
       kind == sim::ContainerKind::BlastFurnace)) {
    return sim::SimSmeltingMatch{
        ItemStack(Items::IRON_INGOT, 1),
        kind == sim::ContainerKind::BlastFurnace ? 100 : 200,
        "minecraft:iron_ingot_from_smelting_raw_iron"};
  }
  if (ingredient.is(Items::BEEF) &&
      (kind == sim::ContainerKind::Furnace ||
       kind == sim::ContainerKind::Smoker)) {
    return sim::SimSmeltingMatch{
        ItemStack(Items::COOKED_BEEF, 1),
        kind == sim::ContainerKind::Smoker ? 100 : 200,
        "minecraft:cooked_beef"};
  }
  if (ingredient.is(Items::WET_SPONGE) &&
      kind == sim::ContainerKind::Furnace) {
    return sim::SimSmeltingMatch{ItemStack(Items::SPONGE, 1), 200,
                                 "minecraft:sponge"};
  }
  return std::nullopt;
}

void testCrafterDisabledSlotsAndComparatorSignal() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 1001);

  for (int x = 0; x <= 10; ++x)
    for (int z = 0; z <= 10; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  const Pos crafterPos{4, 10, 4};
  const Pos compPos{5, 10, 4};
  const Pos wirePos{6, 10, 4};
  assert(grid.setBlock(
      crafterPos,
      Blocks::CRAFTER.defaultState().with("orientation", "north_up"), 3));
  assert(grid.setBlock(
      compPos,
      Blocks::COMPARATOR.defaultState().with("facing", "west"), 3));
  assert(grid.setBlock(wirePos, Blocks::REDSTONE_WIRE.defaultState(), 3));

  auto *crafter = grid.containerAt(crafterPos);
  assert(crafter != nullptr);
  assert(grid.getAnalogOutputSignal(crafterPos, grid.getBlock(crafterPos),
                                    Direction::East) == 0);

  // Disable slots 0..8 one by one and check comparator analog signal 0..9.
  for (int i = 0; i < 9; ++i) {
    assert(grid.setCrafterSlotState(crafterPos, i, false));
    assert(crafter->inv.isSlotDisabled(i));
    assert(grid.getAnalogOutputSignal(crafterPos, grid.getBlock(crafterPos),
                                      Direction::East) == i + 1);
  }
  tickN(grid, 2);
  assert(grid.getBlock(wirePos).getView("power") == "9");

  // Re-enable slots 0 and 1, leave 2..8 disabled (signal = 7).
  assert(grid.setCrafterSlotState(crafterPos, 0, true));
  assert(grid.setCrafterSlotState(crafterPos, 1, true));
  assert(grid.getAnalogOutputSignal(crafterPos, grid.getBlock(crafterPos),
                                    Direction::East) == 7);

  // Inserting into a disabled slot directly re-enables it!
  assert(grid.setContainerItem(crafterPos, 4, ItemStack(Items::IRON_INGOT, 1)));
  assert(!crafter->inv.isSlotDisabled(4));
  // Signal remains 7 (slots 2,3,5,6,7,8 disabled + slot 4 occupied = 7).
  assert(grid.getAnalogOutputSignal(crafterPos, grid.getBlock(crafterPos),
                                    Direction::East) == 7);
  // Non-empty slot 4 cannot be disabled.
  assert(!grid.setCrafterSlotState(crafterPos, 4, false));
  assert(!crafter->inv.isSlotDisabled(4));

  // Clear slot 4 and disable all 9 -> signal 9, then place 1 item in every slot -> signal 9.
  assert(grid.setContainerItem(crafterPos, 4, {}));
  assert(grid.setCrafterSlotState(crafterPos, 4, false));
  for (int i = 0; i < 9; ++i) {
    if (crafter->inv.isSlotDisabled(i)) {
      assert(!crafter->inv.canPlaceItem(i, ItemStack(Items::STICK, 1)));
    }
    assert(grid.setContainerItem(crafterPos, i, ItemStack(Items::STICK, 1)));
    assert(!crafter->inv.isSlotDisabled(i));
  }
  assert(grid.getAnalogOutputSignal(crafterPos, grid.getBlock(crafterPos),
                                    Direction::East) == 9);
  tickN(grid, 2);
  assert(grid.getBlock(wirePos).getView("power") == "9");
}

void testCrafterCycleChestCrafterAndAirEjection() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 2002);
  grid.setCraftingMatcher(&testCraftingRecipes);
  grid.traceUpdates = true;

  // Floor
  for (int x = 0; x <= 20; ++x)
    for (int z = 0; z <= 20; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // Placement state check
  const BlockState placedDown = sim::crafterPlacementStateT(
      grid, {2, 10, 2}, Blocks::CRAFTER.defaultState(), Direction::Up,
      Direction::North);
  assert(placedDown.getView("orientation") == "down_south");
  assert(placedDown.getView("triggered") == "false");

  // 1. Crafter crafting into facing chest (heavy_weighted_pressure_plate)
  const Pos crafterPos{4, 10, 4};
  const Pos chestPos{5, 10, 4};
  const Pos powerPos{3, 10, 4};
  assert(grid.setBlock(
      crafterPos,
      Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3));
  assert(grid.setBlock(chestPos, Blocks::CHEST.defaultState(), 3));
  for (int i = 2; i < 9; ++i)
    assert(grid.setCrafterSlotState(crafterPos, i, false));
  assert(grid.setContainerItem(crafterPos, 0, ItemStack(Items::IRON_INGOT, 2)));
  assert(grid.setContainerItem(crafterPos, 1, ItemStack(Items::IRON_INGOT, 2)));

  // Rising edge triggers 4-tick craft
  assert(grid.setBlock(powerPos, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  assert(grid.getBlock(crafterPos).getView("triggered") == "true");
  assert(grid.containerAt(crafterPos)->crafterTriggered == true);
  assert(grid.hasScheduledTick(crafterPos, Blocks::CRAFTER));

  tickN(grid, 4);
  assert(grid.getBlock(crafterPos).getView("crafting") == "true");
  assert(grid.containerAt(crafterPos)->crafterCraftingTicksRemaining == 5);
  assert(grid.containerAt(chestPos)
             ->inv.getItem(0)
             .is(Items::HEAVY_WEIGHTED_PRESSURE_PLATE));
  assert(grid.containerAt(chestPos)->inv.getItem(0).count == 1);
  assert(grid.containerAt(crafterPos)->inv.getItem(0).count == 1);
  assert(grid.containerAt(crafterPos)->inv.getItem(1).count == 1);

  // Remaining 5 server ticks bring craftingTicksRemaining to 0 and reset crafting=false
  tickN(grid, 5);
  assert(grid.containerAt(crafterPos)->crafterCraftingTicksRemaining == 0);
  assert(grid.getBlock(crafterPos).getView("crafting") == "false");

  // Falling edge resets triggered=false
  assert(grid.setBlock(powerPos, Blocks::AIR.defaultState(), 3));
  assert(grid.getBlock(crafterPos).getView("triggered") == "false");
  assert(grid.containerAt(crafterPos)->crafterTriggered == false);

  // 2. Crafter -> Crafter 1-by-1 insertion (cake + 3 bucket remainders into target Crafter!)
  const Pos crafterA{10, 10, 4};
  const Pos crafterB{11, 10, 4};
  const Pos powerA{9, 10, 4};
  assert(grid.setBlock(
      crafterA,
      Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3));
  assert(grid.setBlock(
      crafterB,
      Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3));
  assert(grid.setContainerItem(crafterA, 0, ItemStack(Items::MILK_BUCKET, 1)));
  assert(grid.setContainerItem(crafterA, 1, ItemStack(Items::MILK_BUCKET, 1)));
  assert(grid.setContainerItem(crafterA, 2, ItemStack(Items::MILK_BUCKET, 1)));
  assert(grid.setContainerItem(crafterA, 3, ItemStack(Items::SUGAR, 1)));
  assert(grid.setContainerItem(crafterA, 4, ItemStack(Items::EGG, 1)));
  assert(grid.setContainerItem(crafterA, 5, ItemStack(Items::SUGAR, 1)));
  assert(grid.setContainerItem(crafterA, 6, ItemStack(Items::WHEAT, 1)));
  assert(grid.setContainerItem(crafterA, 7, ItemStack(Items::WHEAT, 1)));
  assert(grid.setContainerItem(crafterA, 8, ItemStack(Items::WHEAT, 1)));

  assert(grid.setBlock(powerA, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  tickN(grid, 4);
  // Cake in crafterB[0], 3 buckets in crafterB[1..3]
  assert(grid.containerAt(crafterB)->inv.getItem(0).is(Items::CAKE));
  int bucketCountInB = 0;
  for (int i = 1; i < 9; ++i) {
    if (grid.containerAt(crafterB)->inv.getItem(i).is(Items::BUCKET))
      bucketCountInB += grid.containerAt(crafterB)->inv.getItem(i).count;
  }
  assert(bucketCountInB == 3);
  assert(grid.gridEntityCount() == 0);

  // 3. Eject into air when no container + fail when empty
  for (int i = 0; i < 9; ++i)
    assert(grid.setContainerItem(crafterB, i, {}));
  assert(grid.setBlock(crafterB, Blocks::AIR.defaultState(), 3));
  assert(grid.setBlock(powerA, Blocks::AIR.defaultState(), 3));
  for (int i = 0; i < 9; ++i)
    assert(grid.setContainerItem(crafterA, i, ItemStack(Items::GOLD_INGOT, 1)));
  assert(grid.setBlock(powerA, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  tickN(grid, 4);
  assert(grid.containerAt(crafterA)->inv.isEmpty());
  assert(grid.gridEntityCount() == 1);
  assert(grid.gridEntities().front()->isItemEntity());
  assert(grid.gridEntities().front()->itemStack.is(Items::GOLD_BLOCK));

  // Trigger empty crafter -> crafter_fail logged
  assert(grid.setBlock(powerA, Blocks::AIR.defaultState(), 3));
  grid.log.clear();
  assert(grid.setBlock(powerA, Blocks::REDSTONE_BLOCK.defaultState(), 3));
  tickN(grid, 4);
  bool sawFail = false;
  for (const auto &entry : grid.log) {
    if (entry.kind == "crafter_fail" && entry.pos == crafterA)
      sawFail = true;
  }
  assert(sawFail);
}

void testFurnaceBlastSmokerAndBuckets() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 3003);
  grid.setSmeltingMatcher(&testSmeltingRecipes);

  // 1. Furnace with coal (1600 ticks) vs BlastFurnace (800 ticks, 100-tick smelt)
  //    vs Smoker (800 ticks, 100-tick smelt).
  const Pos furPos{2, 10, 2};
  const Pos blastPos{4, 10, 2};
  const Pos smokerPos{6, 10, 2};
  assert(grid.setBlock(furPos, Blocks::FURNACE.defaultState(), 3));
  assert(grid.setBlock(blastPos, Blocks::BLAST_FURNACE.defaultState(), 3));
  assert(grid.setBlock(smokerPos, Blocks::SMOKER.defaultState(), 3));

  assert(grid.setContainerItem(furPos, 0, ItemStack(Items::RAW_IRON, 1)));
  assert(grid.setContainerItem(furPos, 1, ItemStack(Items::COAL, 1)));
  assert(grid.setContainerItem(blastPos, 0, ItemStack(Items::RAW_IRON, 1)));
  assert(grid.setContainerItem(blastPos, 1, ItemStack(Items::COAL, 1)));
  assert(grid.setContainerItem(smokerPos, 0, ItemStack(Items::BEEF, 1)));
  assert(grid.setContainerItem(smokerPos, 1, ItemStack(Items::COAL, 1)));

  tickN(grid, 1);
  assert(grid.getBlock(furPos).getView("lit") == "true");
  assert(grid.getBlock(blastPos).getView("lit") == "true");
  assert(grid.getBlock(smokerPos).getView("lit") == "true");
  assert(grid.containerAt(furPos)->litTotalTime == 1600);
  assert(grid.containerAt(furPos)->litTimeRemaining == 1600);
  assert(grid.containerAt(blastPos)->litTotalTime == 800);
  assert(grid.containerAt(blastPos)->litTimeRemaining == 800);
  assert(grid.containerAt(smokerPos)->litTotalTime == 800);
  assert(grid.containerAt(smokerPos)->litTimeRemaining == 800);

  tickN(grid, 99);
  assert(grid.containerAt(blastPos)->inv.getItem(2).is(Items::IRON_INGOT));
  assert(grid.containerAt(blastPos)->inv.getItem(0).empty());
  assert(grid.containerAt(blastPos)->cookingTotalTime == 100);
  assert(grid.containerAt(smokerPos)->inv.getItem(2).is(Items::COOKED_BEEF));
  assert(grid.containerAt(smokerPos)->inv.getItem(0).empty());
  assert(grid.containerAt(smokerPos)->cookingTotalTime == 100);
  assert(grid.containerAt(furPos)->inv.getItem(2).empty());
  assert(grid.containerAt(furPos)->cookingTimer == 100);

  // Verify BlastFurnace & Smoker preserve 100-tick cookingTotalTime across
  // multi-item -> last-item completion as well.
  assert(grid.setContainerItem(blastPos, 0, ItemStack(Items::RAW_IRON, 2)));
  assert(grid.containerAt(blastPos)->cookingTotalTime == 100);
  tickN(grid, 100);
  assert(grid.containerAt(blastPos)->inv.getItem(2).count == 2);
  assert(grid.containerAt(blastPos)->inv.getItem(0).count == 1);
  assert(grid.containerAt(blastPos)->cookingTotalTime == 100);
  tickN(grid, 100);
  assert(grid.containerAt(blastPos)->inv.getItem(2).count == 3);
  assert(grid.containerAt(blastPos)->inv.getItem(0).empty());
  assert(grid.containerAt(blastPos)->cookingTotalTime == 100);

  tickN(grid, 100);
  assert(grid.containerAt(furPos)->inv.getItem(2).is(Items::IRON_INGOT));
  assert(grid.containerAt(furPos)->inv.getItem(2).count == 1);

  // 2. Lava bucket leaves empty bucket in fuel slot, and wet_sponge fills it with water_bucket!
  const Pos spongeFur{10, 10, 2};
  assert(grid.setBlock(spongeFur, Blocks::FURNACE.defaultState(), 3));
  assert(grid.setContainerItem(spongeFur, 0, ItemStack(Items::WET_SPONGE, 1)));
  assert(grid.setContainerItem(spongeFur, 1, ItemStack(Items::LAVA_BUCKET, 1)));
  tickN(grid, 1);
  assert(grid.getBlock(spongeFur).getView("lit") == "true");
  assert(grid.containerAt(spongeFur)->litTotalTime == 20000);
  assert(grid.containerAt(spongeFur)->inv.getItem(1).is(Items::BUCKET));
  tickN(grid, 199);
  assert(grid.containerAt(spongeFur)->inv.getItem(2).is(Items::SPONGE));
  assert(grid.containerAt(spongeFur)->inv.getItem(1).is(Items::WATER_BUCKET));

  // 3. Stick (100 burn ticks) runs out mid-smelt -> lit turns false and cookingTimer cools down -2/tick!
  const Pos coolFur{14, 10, 2};
  assert(grid.setBlock(coolFur, Blocks::FURNACE.defaultState(), 3));
  assert(grid.setContainerItem(coolFur, 0, ItemStack(Items::RAW_IRON, 1)));
  assert(grid.setContainerItem(coolFur, 1, ItemStack(Items::STICK, 1)));
  tickN(grid, 100);
  assert(grid.getBlock(coolFur).getView("lit") == "true");
  assert(grid.containerAt(coolFur)->litTimeRemaining == 1);
  assert(grid.containerAt(coolFur)->cookingTimer == 100);

  tickN(grid, 1);
  assert(grid.getBlock(coolFur).getView("lit") == "false");
  assert(grid.containerAt(coolFur)->litTimeRemaining == 0);
  // On tick 101: litTimeRemaining decremented 1 -> 0 (isLit=false), hasFuel=false -> else branch: 100 - 2 = 98!
  assert(grid.containerAt(coolFur)->cookingTimer == 98);
  tickN(grid, 10);
  assert(grid.containerAt(coolFur)->cookingTimer == 78);
}

void testEndToEndHopperSuperSmelter() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid, 4004);
  grid.setSmeltingMatcher(&testSmeltingRecipes);

  for (int x = 0; x <= 12; ++x)
    for (int z = 0; z <= 12; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // Layout:
  //   topHopper (5, 12, 5) facing down -> furnace (5, 11, 5)
  //   sideHopper (4, 11, 5) facing east -> furnace (5, 11, 5)
  //   bottomHopper (5, 10, 5) facing east -> outputChest (6, 10, 5)
  //   comparator (7, 10, 5) facing west (reads outputChest) -> wire (8, 10, 5)
  const Pos topHopper{5, 12, 5};
  const Pos sideHopper{4, 11, 5};
  const Pos furnacePos{5, 11, 5};
  const Pos bottomHopper{5, 10, 5};
  const Pos outputChest{6, 10, 5};
  const Pos compPos{7, 10, 5};
  const Pos wirePos{8, 10, 5};

  assert(grid.setBlock(
      topHopper, Blocks::HOPPER.defaultState().with("facing", "down"), 3));
  assert(grid.setBlock(
      sideHopper, Blocks::HOPPER.defaultState().with("facing", "east"), 3));
  assert(grid.setBlock(furnacePos, Blocks::FURNACE.defaultState(), 3));
  assert(grid.setBlock(
      bottomHopper, Blocks::HOPPER.defaultState().with("facing", "east"), 3));
  assert(grid.setBlock(outputChest, Blocks::CHEST.defaultState(), 3));
  assert(grid.setBlock(
      compPos, Blocks::COMPARATOR.defaultState().with("facing", "west"), 3));
  assert(grid.setBlock(wirePos, Blocks::REDSTONE_WIRE.defaultState(), 3));

  assert(grid.setContainerItem(topHopper, 0, ItemStack(Items::RAW_IRON, 4)));
  assert(grid.setContainerItem(sideHopper, 0, ItemStack(Items::COAL, 2)));

  // Tick enough for all 4 raw iron to enter, smelt (4 * 200 = 800 ticks), and drain into chest.
  tickN(grid, 900);

  assert(grid.containerAt(outputChest)->inv.getItem(0).is(Items::IRON_INGOT));
  assert(grid.containerAt(outputChest)->inv.getItem(0).count == 4);
  assert(grid.containerAt(furnacePos)->inv.getItem(0).empty());
  assert(grid.containerAt(furnacePos)->inv.getItem(2).empty());
  assert(grid.getAnalogOutputSignal(outputChest, grid.getBlock(outputChest),
                                    Direction::East) == 1);
  assert(grid.getBlock(wirePos).getView("power") == "1");
}

} // namespace

int main() {
  testCrafterDisabledSlotsAndComparatorSignal();
  testCrafterCycleChestCrafterAndAirEjection();
  testFurnaceBlastSmokerAndBuckets();
  testEndToEndHopperSuperSmelter();
  std::cout << "standalone_crafter_furnace_test passed\n";
  return 0;
}
