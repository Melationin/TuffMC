#include "tuff/core/allocator.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"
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

void placeWire(Grid &grid, Pos p) {
  grid.setBlock(p, redstone_sim::redstoneWirePlacementStateT(grid, p), 3);
}

void placeComparator(Grid &grid, Pos p, Direction outputDir) {
  const BlockState s = redstone_sim::comparatorPlacementStateT(outputDir);
  grid.setBlock(p, s, 3);
  redstone_sim::diodeSetPlacedByT(grid, p, s);
}

void placeRepeater(Grid &grid, Pos p, Direction outputDir, int delay = 1) {
  const BlockState s =
      redstone_sim::repeaterPlacementStateT(grid, p, outputDir)
          .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
  grid.setBlock(p, s, 3);
  redstone_sim::diodeSetPlacedByT(grid, p, s);
}

void testSidedSlotRulesAndHopperChainCooldown() {
  // 1. Direct sided-slot placement/extraction math.
  sim::ContainerInventory furnace(sim::ContainerKind::Furnace);
  assert(sim::canPlaceItemFromFaceSim(furnace, 0, ItemStack(Items::IRON_ORE, 1),
                                      Direction::Up));
  assert(!sim::canPlaceItemFromFaceSim(
      furnace, 1, ItemStack(Items::COAL, 1), Direction::Up));
  assert(sim::canPlaceItemFromFaceSim(furnace, 1, ItemStack(Items::COAL, 1),
                                      Direction::North));
  assert(!sim::canPlaceItemFromFaceSim(
      furnace, 2, ItemStack(Items::IRON_INGOT, 1), Direction::Down));
  assert(sim::canTakeItemFromFaceSim(
      furnace, 2, ItemStack(Items::IRON_INGOT, 1), Direction::Down));
  assert(sim::canTakeItemFromFaceSim(
      furnace, 1, ItemStack(Items::BUCKET, 1), Direction::Down));
  assert(!sim::canTakeItemFromFaceSim(
      furnace, 1, ItemStack(Items::COAL, 1), Direction::Down));

  sim::ContainerInventory brewing(sim::ContainerKind::BrewingStand);
  assert(sim::canPlaceItemFromFaceSim(
      brewing, 3, ItemStack(Items::NETHER_WART, 1), Direction::Up));
  assert(!sim::canPlaceItemFromFaceSim(
      brewing, 4, ItemStack(Items::BLAZE_POWDER, 1), Direction::Up));
  assert(sim::canPlaceItemFromFaceSim(
      brewing, 4, ItemStack(Items::BLAZE_POWDER, 1), Direction::East));
  assert(sim::canTakeItemFromFaceSim(
      brewing, 0, ItemStack(Items::POTION, 1), Direction::Down));
  assert(!sim::canTakeItemFromFaceSim(
      brewing, 3, ItemStack(Items::NETHER_WART, 1), Direction::Down));
  assert(sim::canTakeItemFromFaceSim(
      brewing, 3, ItemStack(Items::GLASS_BOTTLE, 1), Direction::Down));

  // 2. 3-hopper chain 8/7-tick cooldown parity (both forward and reverse placement orders).
  auto runChain = [](bool reverseOrder) {
    Grid grid(0, 32, -4, -4);
    initGrid(grid);
    const BlockState eastHopper =
        Blocks::HOPPER.defaultState().with("facing", "east");
    if (reverseOrder) {
      assert(grid.setBlock({2, 10, 0}, eastHopper));
      assert(grid.setBlock({1, 10, 0}, eastHopper));
      assert(grid.setBlock({0, 10, 0}, eastHopper));
    } else {
      assert(grid.setBlock({0, 10, 0}, eastHopper));
      assert(grid.setBlock({1, 10, 0}, eastHopper));
      assert(grid.setBlock({2, 10, 0}, eastHopper));
    }
    assert(grid.setBlock({3, 10, 0}, Blocks::CHEST.defaultState()));
    grid.setContainerItem({0, 10, 0}, 0, ItemStack(Items::STONE, 2));

    // Tick 1: H0 pushes 1st stone into H1; H1 ends tick 1 with cooldown 7.
    grid.tick();
    assert(grid.containerAt({0, 10, 0})->inv.getItem(0).count == 1);
    assert(grid.containerAt({0, 10, 0})->transferCooldown == 8);
    assert(grid.containerAt({1, 10, 0})->inv.getItem(0).count == 1);
    assert(grid.containerAt({1, 10, 0})->transferCooldown == 7);
    assert(grid.containerAt({2, 10, 0})->inv.isEmpty());

    // Ticks 2..7: H1 counts down 7->1, nothing arrives in H2 yet.
    tickN(grid, 6);
    assert(grid.containerAt({2, 10, 0})->inv.isEmpty());

    // Tick 8 (7 ticks after tick 1): H1 pushes 1st stone into H2 with cd=7.
    grid.tick();
    assert(grid.containerAt({1, 10, 0})->inv.isEmpty());
    assert(grid.containerAt({2, 10, 0})->inv.getItem(0).count == 1);
    assert(grid.containerAt({2, 10, 0})->transferCooldown == 7);
    assert(grid.containerAt({3, 10, 0})->inv.isEmpty());

    // Tick 9 (8 ticks after tick 1): H0 pushes 2nd stone into H1.
    grid.tick();
    assert(grid.containerAt({0, 10, 0})->inv.isEmpty());
    assert(grid.containerAt({1, 10, 0})->inv.getItem(0).count == 1);
    assert(grid.containerAt({1, 10, 0})->transferCooldown == 7);

    // Ticks 10..14: chest still empty.
    tickN(grid, 5);
    assert(grid.containerAt({3, 10, 0})->inv.isEmpty());

    // Tick 15 (1 + 7 + 7): 1st stone arrives in Chest!
    grid.tick();
    assert(grid.containerAt({3, 10, 0})->inv.getItem(0).count == 1);
    // Tick 16: H1 pushes 2nd stone into H2.
    grid.tick();
    assert(grid.containerAt({2, 10, 0})->inv.getItem(0).count == 1);
    // Tick 23 (16 + 7): 2nd stone arrives in Chest!
    tickN(grid, 7);
    assert(grid.containerAt({3, 10, 0})->inv.getItem(0).count == 2);
  };

  runChain(false);
  runChain(true);
}

void testEthoHopperClock() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  for (int x = -1; x <= 7; ++x)
    for (int z = -1; z <= 3; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // Z=0: [Stone 0] <- [Comp 1] [Hopper_L 2 ->] [<- Hopper_R 3] [Comp 4] -> [Stone 5]
  // Z=1: [Dust 0] [StickyPiston_L 1 ->] [Air/RB 2] [RB/Air 3] [<- StickyPiston_R 4] [Dust 5]
  grid.setBlock({0, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({5, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({2, 10, 0},
                Blocks::HOPPER.defaultState().with("facing", "east"));
  grid.setBlock({3, 10, 0},
                Blocks::HOPPER.defaultState().with("facing", "west"));
  placeComparator(grid, {1, 10, 0}, Direction::West);
  placeComparator(grid, {4, 10, 0}, Direction::East);

  placeWire(grid, {0, 10, 1});
  placeWire(grid, {5, 10, 1});
  grid.setBlock({1, 10, 1},
                Blocks::STICKY_PISTON.defaultState().with("facing", "east"));
  grid.setBlock({4, 10, 1},
                Blocks::STICKY_PISTON.defaultState().with("facing", "west"));
  // Initialize steady-state half-cycle A:
  // RB at (3,10,1) locking Hopper_R, Hopper_L holds 5 items.
  grid.setBlock({3, 10, 1}, Blocks::REDSTONE_BLOCK.defaultState());
  grid.setContainerItem({2, 10, 0}, 0, ItemStack(Items::STONE, 5));
  tickN(grid, 6);
  // Piston_L must be extended with head at (2,10,1) and RB at (3,10,1).
  assert(grid.getBlock({1, 10, 1}).getView("extended") == "true");
  assert(grid.getBlock({2, 10, 1}).is(Blocks::PISTON_HEAD));
  assert(grid.getBlock({3, 10, 1}).is(Blocks::REDSTONE_BLOCK));

  // Wait until Hopper_L empties completely and clock flips RB to (2,10,1)!
  bool flippedToLeft = false;
  for (int t = 0; t < 80; ++t) {
    grid.tick();
    if (grid.getBlock({2, 10, 1}).is(Blocks::REDSTONE_BLOCK) &&
        grid.getBlock({3, 10, 1}).is(Blocks::PISTON_HEAD)) {
      flippedToLeft = true;
      break;
    }
  }
  assert(flippedToLeft);
  assert(grid.getBlock({2, 10, 0}).getView("enabled") == "false");
  assert(grid.getBlock({3, 10, 0}).getView("enabled") == "true");

  // Wait until Hopper_R drains all 5 items back to Hopper_L and clock flips RB back to (3,10,1)!
  bool flippedBackToRight = false;
  for (int t = 0; t < 80; ++t) {
    grid.tick();
    if (grid.getBlock({3, 10, 1}).is(Blocks::REDSTONE_BLOCK) &&
        grid.getBlock({2, 10, 1}).is(Blocks::PISTON_HEAD)) {
      flippedBackToRight = true;
      break;
    }
  }
  assert(flippedBackToRight);
  assert(grid.getBlock({3, 10, 0}).getView("enabled") == "false");
  assert(grid.getBlock({2, 10, 0}).getView("enabled") == "true");
  assert(grid.containerAt({2, 10, 0})->inv.getItem(0).count +
             grid.containerAt({3, 10, 0})->inv.getItem(0).count ==
         5);
}

void testImpulseSvItemSorter() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  for (int x = -2; x <= 4; ++x)
    for (int z = -1; z <= 6; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  // Exact 1-wide tileable impulseSV item sorter:
  // y=10: Torch(0,10,1) on Stone(0,10,2) <- Repeater(0,10,3) <- Stone(0,10,4)
  // y=11: OutHopper(0,11,0)->Chest(1,11,0), Stone(0,11,1..3), Dust(0,11,4)
  // y=12: FilterHopper(0,12,0), Comparator(0,12,1), Dust(0,12,2), Dust(0,12,3)
  // y=13: TopHopper0(-1,13,0) -> TopHopper1(0,13,0) -> OverflowChest(1,13,0)
  grid.setBlock({0, 10, 2}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({0, 10, 4}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({0, 10, 1}, Blocks::REDSTONE_WALL_TORCH.defaultState()
                                .with("facing", "north")
                                .with("lit", "true"));
  placeRepeater(grid, {0, 10, 3}, Direction::North, 1);

  grid.setBlock({0, 11, 1}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({0, 11, 2}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({0, 11, 3}, Blocks::SMOOTH_STONE.defaultState());
  grid.setBlock({1, 11, 0}, Blocks::CHEST.defaultState());
  grid.setBlock({0, 11, 0},
                Blocks::HOPPER.defaultState().with("facing", "east"));
  placeWire(grid, {0, 11, 4});

  grid.setBlock({0, 12, 0},
                Blocks::HOPPER.defaultState().with("facing", "north"));
  placeComparator(grid, {0, 12, 1}, Direction::South);
  placeWire(grid, {0, 12, 2});
  placeWire(grid, {0, 12, 3});

  // Load 41 diamonds + 4 filler sticks (total 45 -> signal 2 -> OutHopper locked).
  grid.setContainerItem({0, 12, 0}, 0, ItemStack(Items::DIAMOND, 41));
  grid.setContainerItem({0, 12, 0}, 1, ItemStack(Items::STICK, 1));
  grid.setContainerItem({0, 12, 0}, 2, ItemStack(Items::STICK, 1));
  grid.setContainerItem({0, 12, 0}, 3, ItemStack(Items::STICK, 1));
  grid.setContainerItem({0, 12, 0}, 4, ItemStack(Items::STICK, 1));
  tickN(grid, 6);
  assert(grid.getBlock({0, 12, 2}).getView("power") == "2");
  assert(grid.getBlock({0, 12, 3}).getView("power") == "1");
  assert(grid.getBlock({0, 11, 4}).getView("power") == "0");
  assert(grid.getBlock({0, 10, 1}).getView("lit") == "true");
  assert(grid.getBlock({0, 11, 0}).getView("enabled") == "false");

  // Top item stream: TopHopper0 (-1, 13, 0) -> TopHopper1 (0, 13, 0) -> OverflowChest (1, 13, 0).
  grid.setBlock({1, 13, 0}, Blocks::CHEST.defaultState());
  grid.setBlock({0, 13, 0},
                Blocks::HOPPER.defaultState().with("facing", "east"));
  grid.setBlock({-1, 13, 0},
                Blocks::HOPPER.defaultState().with("facing", "east"));

  // Feed 10 emeralds (non-matching) + 10 diamonds (matching) into TopHopper0.
  grid.setContainerItem({-1, 13, 0}, 0, ItemStack(Items::EMERALD, 10));
  grid.setContainerItem({-1, 13, 0}, 1, ItemStack(Items::DIAMOND, 10));

  tickN(grid, 220);

  // Filter hopper returns to exact 41 diamonds + 4 sticks, OutHopper relocked!
  assert(grid.containerAt({0, 12, 0})->inv.getItem(0).is(Items::DIAMOND));
  assert(grid.containerAt({0, 12, 0})->inv.getItem(0).count == 41);
  for (int s = 1; s <= 4; ++s) {
    assert(grid.containerAt({0, 12, 0})->inv.getItem(s).is(Items::STICK));
    assert(grid.containerAt({0, 12, 0})->inv.getItem(s).count == 1);
  }
  assert(grid.getBlock({0, 11, 0}).getView("enabled") == "false");
  // impulseSV sorters keep 1 matched item buffered in OutHopper when locked
  // (6gt unlock window < 8gt hopper cooldown on the final item).
  assert(grid.containerAt({0, 11, 0})->inv.getItem(0).is(Items::DIAMOND));
  assert(grid.containerAt({0, 11, 0})->inv.getItem(0).count == 1);

  // SortedChest received 9 diamonds (+ 1 buffered in OutHopper = 10),
  // OverflowChest received all 10 emeralds!
  assert(grid.containerAt({1, 11, 0})->inv.getItem(0).is(Items::DIAMOND));
  assert(grid.containerAt({1, 11, 0})->inv.getItem(0).count == 9);
  assert(grid.containerAt({1, 13, 0})->inv.getItem(0).is(Items::EMERALD));
  assert(grid.containerAt({1, 13, 0})->inv.getItem(0).count == 10);
}

void testDoubleChestPushAndPull() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  // Double chest at (0, 10, 0) [left] and (1, 10, 0) [right], facing North.
  const BlockState leftHalf = sim::chestPlacementStateT(
      grid, {0, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(grid.setBlock({0, 10, 0}, leftHalf));
  const BlockState rightHalf = sim::chestPlacementStateT(
      grid, {1, 10, 0}, Blocks::CHEST.defaultState(), Direction::South,
      Direction::Up, false);
  assert(grid.setBlock({1, 10, 0}, rightHalf));
  assert(grid.getBlock({0, 10, 0}).getView("type") == "left");
  assert(grid.getBlock({1, 10, 0}).getView("type") == "right");

  // Push hopper pointing into left half (0, 10, 0): must fill right (slots 0..26) then left (slots 27..53).
  assert(grid.setBlock({-1, 10, 0},
                       Blocks::HOPPER.defaultState().with("facing", "east")));
  // Pre-fill right half (0..26) with 64-stacks, leaving slot 26 empty and left half empty.
  for (int i = 0; i < 26; ++i)
    grid.setContainerItem({1, 10, 0}, i, ItemStack(Items::STONE, 64));
  grid.setContainerItem({-1, 10, 0}, 0, ItemStack(Items::DIAMOND_SWORD, 1));
  grid.setContainerItem({-1, 10, 0}, 1, ItemStack(Items::IRON_SWORD, 1));
  tickN(grid, 20);
  // First sword went to right[26] (combined slot 26), second went to left[0] (combined slot 27)!
  assert(grid.containerAt({1, 10, 0})->inv.getItem(26).is(Items::DIAMOND_SWORD));
  assert(grid.containerAt({0, 10, 0})->inv.getItem(0).is(Items::IRON_SWORD));

  // Pull hopper underneath left half (0, 9, 0): pulls in exact 0..53 order (right first!).
  assert(grid.setBlock({0, 9, 0},
                       Blocks::HOPPER.defaultState().with("facing", "down")));
  // Empty slot 0..25 of right half except slot 25 and 26, leave iron sword in left[0].
  for (int i = 0; i < 25; ++i)
    grid.setContainerItem({1, 10, 0}, i, {});
  grid.setContainerItem({1, 10, 0}, 25, ItemStack(Items::GOLD_INGOT, 1));
  tickN(grid, 30);
  assert(grid.containerAt({0, 9, 0})->inv.getItem(0).is(Items::GOLD_INGOT));
  assert(grid.containerAt({0, 9, 0})->inv.getItem(1).is(Items::DIAMOND_SWORD));
  assert(grid.containerAt({0, 9, 0})->inv.getItem(2).is(Items::IRON_SWORD));
}

void testItemEntitySuctionAndBlocking() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  for (int x = 0; x <= 6; ++x)
    for (int z = 0; z <= 6; ++z)
      grid.rawSetBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());

  assert(grid.setBlock({2, 10, 2},
                       Blocks::HOPPER.defaultState().with("facing", "down")));

  // 1. Item dropped above hopper is sucked in.
  grid.spawnItemEntity({2.5, 11.2, 2.5}, ItemStack(Items::DIAMOND, 3));
  tickN(grid, 2);
  assert(grid.containerAt({2, 10, 2})->inv.getItem(0).is(Items::DIAMOND));
  assert(grid.containerAt({2, 10, 2})->inv.getItem(0).count == 3);
  assert(grid.gridEntityCount() == 0);

  // 2. Full collision block (STONE) above blocks item suction.
  assert(grid.setBlock({2, 11, 2}, Blocks::STONE.defaultState()));
  grid.spawnItemEntity({2.5, 12.05, 2.5}, ItemStack(Items::GLASS, 2));
  tickN(grid, 10);
  assert(grid.containerAt({2, 10, 2})->inv.getItem(1).empty());
  assert(grid.gridEntityCount() == 1);

  // 3. Replacing STONE with BEEHIVE (#minecraft:does_not_block_hoppers) allows suction!
  // Wait: beehive is at y=11 (height 1.0, so item at y=12.0 sits at top of y=11,
  // whereas suckBox maxY is y+2.0 = 12.0! Item box minY=12.0 touches maxY=12.0:
  // Aabb::intersects uses strict < on maxY vs minY, so item on top of full 16x16x16
  // beehive at y=12.0 doesn't intersect 12.0, whereas an item at y=11.9 inside suckBox does!).
  // Test item intersecting suckBox while inside beehive block space (y=11.5):
  grid.setBlock({2, 11, 2}, Blocks::BEEHIVE.defaultState());
  grid.spawnItemEntity({2.5, 11.5, 2.5}, ItemStack(Items::EMERALD, 1));
  tickN(grid, 2);
  assert(grid.containerAt({2, 10, 2})->inv.getItem(1).is(Items::EMERALD));
}

void testComposterTopInsertAndBottomExtract() {
  Grid grid(0, 32, -4, -4);
  initGrid(grid);

  assert(grid.setBlock({4, 12, 4},
                       Blocks::HOPPER.defaultState().with("facing", "down")));
  assert(grid.setBlock({4, 11, 4}, Blocks::COMPOSTER.defaultState()));
  assert(grid.setBlock({4, 10, 4},
                       Blocks::HOPPER.defaultState().with("facing", "east")));
  assert(grid.setBlock({5, 10, 4}, Blocks::CHEST.defaultState()));

  // PUMPKIN_PIE has 1.0 compost chance (guaranteed level +1 per item).
  grid.setContainerItem({4, 12, 4}, 0, ItemStack(Items::PUMPKIN_PIE, 7));

  // 7 * 8 = 56 ticks to fill to level 7 + 20 ticks to level 8 + bottom hopper extraction.
  tickN(grid, 110);
  assert(grid.getBlock({4, 11, 4}).getView("level") == "0");
  assert(grid.containerAt({5, 10, 4})->inv.getItem(0).is(Items::BONE_MEAL));
  assert(grid.containerAt({5, 10, 4})->inv.getItem(0).count == 1);
  assert(grid.containerAt({4, 12, 4})->inv.isEmpty());
}

} // namespace

int main() {
  testSidedSlotRulesAndHopperChainCooldown();
  testEthoHopperClock();
  testImpulseSvItemSorter();
  testDoubleChestPushAndPull();
  testItemEntitySuctionAndBlocking();
  testComposterTopInsertAndBottomExtract();
  std::cout << "standalone_hopper_test passed\n";
  return 0;
}
