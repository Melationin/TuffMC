#include "tuff/world/level/world.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/core/shapes.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void setupFloor(World &world) {
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);
  for (int x = -16; x <= 15; ++x)
    for (int z = -16; z <= 15; ++z)
      world.rawSetBlock({x, 63, z}, Blocks::SMOOTH_STONE.defaultState());
}

void stepTicks(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

int wirePower(const World &world, Pos pos) {
  const BlockState s = world.getBlock(pos);
  require(s.is(Blocks::REDSTONE_WIRE), "expected redstone wire");
  return std::stoi(s.get("power", "0"));
}

void placeWire(World &world, Pos pos) {
  world.setBlock(pos, redstoneWirePlacementState(world, pos), 3);
}

void placeRepeater(World &world, Pos pos, Direction facingToOutput,
                   int delay = 1) {
  // facing property points toward INPUT (opposite of output direction).
  BlockState s =
      repeaterPlacementState(world, pos, facingToOutput)
          .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
  world.setBlock(pos, s, 3);
  diodeSetPlacedBy(world, pos, s);
}

void placeComparator(World &world, Pos pos, Direction facingToOutput,
                     bool subtract = false) {
  BlockState s = comparatorPlacementState(facingToOutput);
  if (subtract)
    s = s.with("mode", "subtract");
  world.setBlock(pos, s, 3);
  diodeSetPlacedBy(world, pos, s);
}

void testWireDecayAndNonSelfLoop() {
  World world;
  setupFloor(world);

  // Place 16 blocks of redstone wire going East from x=0..15 at (x, 64, 0).
  for (int x = 0; x <= 15; ++x)
    placeWire(world, {x, 64, 0});

  // Power x=0 directly from a redstone block at (-1, 64, 0).
  world.setBlock({-1, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  for (int x = 0; x <= 14; ++x)
    require(wirePower(world, {x, 64, 0}) == 15 - x,
            "wire power must decay linearly by 1 per block");
  require(wirePower(world, {15, 64, 0}) == 0,
          "16th wire block must have power 0");

  // Remove the power source: wire must not feed itself into a non-zero loop.
  world.setBlock({-1, 64, 0}, airState(), 3);
  for (int x = 0; x <= 15; ++x)
    require(wirePower(world, {x, 64, 0}) == 0,
            "removing source must depressurize entire wire line to 0");
}

void testWireStrongPowerVsWireIsolation() {
  World world;
  setupFloor(world);

  // Redstone block -> wire -> stone conductor -> wire.
  // A wire strongly powers the conductor it points into, which powers repeaters/
  // lamps, EXCEPT DefaultRedstoneWireEvaluator sets shouldSignal=false while
  // computing block signals for wires so a second wire cannot read through the stone!
  placeWire(world, {1, 64, 0});
  placeWire(world, {2, 64, 0});
  world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 3);
  placeWire(world, {4, 64, 0});
  world.setBlock({3, 64, 1}, Blocks::REDSTONE_LAMP.defaultState(), 3);
  placeRepeater(world, {4, 64, 0}, Direction::East); // actually replace {4,64,0} test first

  // Put lamp at {3,64,1} and wire at {4,64,0}; wait {4,64,0} is after stone {3,64,0}.
  world.setBlock({0, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);

  require(wirePower(world, {1, 64, 0}) == 15, "input wire is 15");
  require(wirePower(world, {2, 64, 0}) == 14, "wire entering stone is 14");
  // Wait: {4,64,0} currently has a Repeater because we called placeRepeater there!
  // Let's re-test wire behind stone cleanly at z=4.
  for (int x = 0; x <= 4; ++x)
    world.rawSetBlock({x, 64, 4}, airState());
  placeWire(world, {1, 64, 4});
  placeWire(world, {2, 64, 4});
  world.setBlock({3, 64, 4}, Blocks::STONE.defaultState(), 3);
  placeWire(world, {4, 64, 4});
  world.setBlock({3, 64, 5}, Blocks::REDSTONE_LAMP.defaultState(), 3);
  world.setBlock({0, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState(), 3);

  require(world.getSignal({3, 64, 4}, Direction::West) == 14,
          "wire strongly powers the conductor block it runs into (lamp/repeater sees 14)");
  require(world.getBlock({3, 64, 5}).get("lit") == "true",
          "lamp beside strongly-powered stone turns on");
  require(wirePower(world, {4, 64, 4}) == 0,
          "wire behind strongly-powered stone cannot be powered by wire");

  // Meanwhile a repeater pointing out of {3, 64, 4} DOES turn on after 1+2 ticks.
  stepTicks(world, 3);
  require(world.getBlock({4, 64, 0}).get("powered") == "true",
          "repeater behind wire-powered conductor turns on");
}

void testWireDiagonalCutAndCrossDotToggle() {
  World world;
  setupFloor(world);

  // Wire at (0, 64, 0) steps UP onto stone block at (1, 64, 0) -> wire at (1, 65, 0).
  world.setBlock({1, 64, 0}, Blocks::STONE.defaultState(), 3);
  placeWire(world, {0, 64, 0});
  placeWire(world, {1, 65, 0});
  world.setBlock({-1, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  require(wirePower(world, {1, 65, 0}) == 14,
          "wire must step up onto block with air above lower wire");

  // Putting opaque STONE above (0, 64, 0) at (0, 65, 0) cuts diagonal wire.
  world.setBlock({0, 65, 0}, Blocks::STONE.defaultState(), 3);
  require(wirePower(world, {1, 65, 0}) == 0,
          "opaque conductor above lower wire must cut step-up connection");
  require(world.getBlock({0, 64, 0}).get("east") == "side",
          "step-up east connection drops from up to straight-line side when cut by conductor");

  // Replacing with GLASS (non-conductor) restores step-up connection.
  world.setBlock({0, 65, 0}, Blocks::GLASS.defaultState(), 3);
  require(wirePower(world, {1, 65, 0}) == 14,
          "glass above lower wire must allow step-up connection");

  // Cross <-> Dot toggle on isolated powered wire at (5, 64, 5).
  world.setBlock({5, 65, 5}, airState(), 3);
  world.setBlock({6, 64, 5}, Blocks::STONE.defaultState(), 3);
  world.setBlock({6, 64, 6}, Blocks::REDSTONE_LAMP.defaultState(), 3);
  placeWire(world, {5, 64, 5}); // default placed is cross ("side" on N/E/S/W)
  world.setBlock({5, 63, 5}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  require(world.getBlock({6, 64, 6}).get("lit") == "true",
          "cross wire powers east stone block strongly");

  require(redstoneWireUse(world, {5, 64, 5}, world.getBlock({5, 64, 5})),
          "right-click toggles cross to dot");
  require(world.getBlock({5, 64, 5}).get("east") == "none",
          "toggled wire becomes dot");
  stepTicks(world, 4);
  require(world.getBlock({6, 64, 6}).get("lit") == "false",
          "dot wire no longer strongly powers adjacent east stone block");
}

void testRedstoneTorchInversionWallAndBurnout() {
  World world;
  setupFloor(world);

  // Standing torch on stone at (0, 64, 0), stone directly above at (0, 66, 0) (air at 65)
  // Actually block directly above torch is (0, 65, 0).
  world.setBlock({0, 64, 0}, Blocks::REDSTONE_TORCH.defaultState(), 3);
  world.setBlock({0, 65, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({1, 64, 0}, Blocks::STONE.defaultState(), 3);
  placeWire(world, {1, 65, 0});
  require(world.getBlock({0, 64, 0}).get("lit") == "true", "torch defaults lit");
  require(wirePower(world, {1, 65, 0}) == 15,
          "standing torch strongly powers solid block directly above");

  // Redstone block only emits weak power, so adjacent stone (0, 63, 0) stays
  // at getDirectSignalTo == 0 and torch stays lit.
  world.setBlock({-1, 63, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  stepTicks(world, 3);
  require(world.getBlock({0, 64, 0}).get("lit") == "true",
          "redstone block beside base stone does not strongly power it to invert torch");

  // Power the base block (0, 63, 0) strongly via attached wall lever -> 2-tick delay.
  world.setBlock({-1, 63, 0},
                 Blocks::LEVER.defaultState()
                     .with("face", "wall")
                     .with("facing", "west")
                     .with("powered", "false"),
                 3);
  leverUse(world, {-1, 63, 0}, world.getBlock({-1, 63, 0}));
  require(world.getBlock({0, 64, 0}).get("lit") == "true",
          "torch stays lit on same tick before 2-tick delay");
  stepTicks(world, 1);
  require(world.getBlock({0, 64, 0}).get("lit") == "true",
          "torch stays lit after 1 tick");
  stepTicks(world, 1);
  require(world.getBlock({0, 64, 0}).get("lit") == "false",
          "torch turns off after 2 ticks");
  require(wirePower(world, {1, 65, 0}) == 0,
          "wire above unlit torch turns off");

  // Wall torch on East face of wall at (5, 64, 5) -> wall torch at (6, 64, 5) facing East.
  world.setBlock({5, 64, 5}, Blocks::STONE.defaultState(), 3);
  world.setBlock({6, 64, 5},
                 Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "east"),
                 3);
  world.setBlock({6, 65, 5}, Blocks::STONE.defaultState(), 3);
  world.setBlock({7, 64, 5}, Blocks::STONE.defaultState(), 3);
  placeWire(world, {7, 65, 5});
  require(wirePower(world, {7, 65, 5}) == 15,
          "wall torch strongly powers block above it");
  require(world.getSignal({6, 64, 5}, Direction::East) == 0,
          "wall torch does not power the wall it is attached to");

  // Power the wall at (5, 64, 5) via lever -> wall torch turns off in 2 ticks.
  world.setBlock({4, 64, 5},
                 Blocks::LEVER.defaultState()
                     .with("face", "wall")
                     .with("facing", "west")
                     .with("powered", "false"),
                 3);
  leverUse(world, {4, 64, 5}, world.getBlock({4, 64, 5}));
  stepTicks(world, 2);
  require(world.getBlock({6, 64, 5}).get("lit") == "false",
          "wall torch inverts when attached wall is powered");

  // Burnout test: 1-tick rapid self-loop feedback:
  // Torch at (10, 64, 10) on stone (10, 63, 10).
  // Stone above at (10, 65, 10) powers wire at (11, 65, 10) -> stone (11, 64, 10)? No:
  // Wire at (11, 65, 10) powers block below it (11, 64, 10) and wire at (11, 64, 11) -> (10, 64, 11)?
  // Classic 1-torch burnout: stone (10, 64, 10)? Wait:
  // Block at (10, 63, 10) [stone], Torch on North side of (10, 64, 10) -> torch at (10, 64, 9) facing North.
  // Actually simpler: standing torch at (10, 64, 10) on stone (10, 63, 10):
  // Block above torch: (10, 65, 10) [stone] -> wire at (10, 64, 11) (Wait: (10, 65, 11) wire -> powers (10, 64, 11) -> NO:
  // Classic burnout clock in Vanilla:
  // Torch at (10, 65, 10) attached to North face of (10, 65, 11) [stone], OR standing torch at (10, 64, 10):
  // Wire at (11, 63, 10)? Wait: if torch is at (10, 64, 10), block above torch is (10, 65, 10) [stone],
  // wire next to (10, 65, 10) is on top of (11, 64, 10) [wire at (11, 65, 10)]? No, wire at (10, 65, 11)
  // doesn't power (10, 63, 10)! Put dust at (10, 63, 10)... wait dust can't be in same block as stone.
  // Put wire at (11, 64, 10) on stone (11, 63, 10): wait (10, 65, 10) has wire on TOP at (10, 66, 10)?
  // Easiest 1-torch burnout in Vanilla:
  // Torch on top of stone (10, 64, 10) -> torch at (10, 65, 10).
  // Stone above torch at (10, 66, 10)? No: put wire on TOP of (11, 64, 10) [wire at (11, 65, 10)]:
  // wait (10, 65, 10) is a lit torch -> powers wire at (11, 65, 10)!
  // Wait (11, 64, 10) is next to (10, 64, 10) -> wait if (11, 65, 10) is wire on stone (11, 64, 10),
  // put another wire at (11, 64, 11) -> (10, 64, 11) -> Wait if (10, 64, 11) is wire pointing at stone (10, 64, 10),
  // IT STRONGLY POWERS (10, 64, 10), WHICH TURNS OFF THE TORCH AT (10, 65, 10)!
  // Let's trace: Torch at (10, 65, 10) on stone (10, 64, 10).
  // Block above torch: (10, 66, 10) [stone] powers wire at (11, 66, 10) on stone (11, 65, 10) -> steps down to
  // wire at (11, 65, 11) -> steps down to (10, 65, 11)? No! Even simpler:
  // Torch at (10, 64, 10) on stone (10, 63, 10). No! Wall torch!
  // Wall torch at (10, 65, 9) facing North attached to (10, 65, 10) [stone].
  // Stone above wall torch at (10, 66, 9).
  // Wait: put wire at (10, 66, 10) on top of (10, 65, 10)!
  // Let's trace THAT!
  // Wall torch at (10, 65, 9) facing North -> strongly powers (10, 66, 9) [AIR? Wait: NO! Put STONE at (10, 66, 9)?
  // Wait if (10, 66, 9) is STONE, it powers wire at (10, 66, 10)? No, wire is at y=67 on stone (10, 66, 10) ->
  // wire at (10, 66, 10) rests on STONE (10, 65, 10)!!
  // Wait: if STONE (10, 66, 9) is adjacent to wire (10, 66, 10), and wire (10, 66, 10) is ON TOP of STONE (10, 65, 10),
  // then STONE (10, 66, 9) powers WIRE (10, 66, 10), which powers STONE (10, 65, 10), which turns off TORCH (10, 65, 9)!
  // 2 ticks later torch turns OFF -> stone (10, 66, 9) unpowers -> wire (10, 66, 10) unpowers -> stone (10, 65, 10) unpowers -> 2 ticks later torch turns ON -> REPEATS EVERY 2 TICKS UNTIL BURNOUT!
  world.setBlock({10, 65, 10}, Blocks::STONE.defaultState(), 3);
  world.setBlock({10, 66, 9}, Blocks::STONE.defaultState(), 3);
  world.setBlock({10, 65, 9},
                 Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "north"),
                 3);
  placeWire(world, {10, 66, 10});

  int offCount = 0;
  for (int t = 0; t < 50; ++t) {
    stepTicks(world, 1);
    if (world.getBlock({10, 65, 9}).get("lit") == "false")
      ++offCount;
  }
  require(offCount > 10, "clock must oscillate and burn out in off state");
  require(world.getBlock({10, 65, 9}).get("lit") == "false",
          "burned out torch must remain unlit during cooldown");

  // Burnout restart delay (160 ticks) when neighborSignal drops AFTER the
  // burnout tick (so scheduleTick(160) is not superseded inside setBlock).
  world.setBlock({15, 64, 15}, Blocks::REDSTONE_TORCH.defaultState(), 3);
  world.setBlock({14, 63, 15},
                 Blocks::LEVER.defaultState()
                     .with("face", "wall")
                     .with("facing", "west")
                     .with("powered", "false"),
                 3);
  for (int i = 0; i < 8; ++i) {
    leverUse(world, {14, 63, 15}, world.getBlock({14, 63, 15})); // ON
    stepTicks(world, 2); // torch turns OFF (counts toggle #i+1)
    if (i < 7) {
      leverUse(world, {14, 63, 15}, world.getBlock({14, 63, 15})); // OFF
      stepTicks(world, 2); // torch turns back ON
    }
  }
  require(world.getBlock({15, 64, 15}).get("lit") == "false",
          "8th toggle in 60 ticks burns out torch");
  // Release lever AFTER burnout tick scheduled 160-tick restart.
  leverUse(world, {14, 63, 15}, world.getBlock({14, 63, 15}));
  stepTicks(world, 159);
  require(world.getBlock({15, 64, 15}).get("lit") == "false",
          "burned out torch stays off until tick 159");
  stepTicks(world, 1);
  require(world.getBlock({15, 64, 15}).get("lit") == "true",
          "burned out torch relights at exact 160-tick restart delay");
}

void testRepeaterDelaysPulseLengthAndLocking() {
  World world;
  setupFloor(world);

  // Repeater delay=3 (6 ticks) at (1, 64, 0) pointing East.
  placeRepeater(world, {1, 64, 0}, Direction::East, 3);
  world.setBlock({2, 64, 0}, Blocks::REDSTONE_LAMP.defaultState(), 3);

  // Input source at (0, 64, 0): 1-tick pulse (on for 2 ticks? Actually 2-tick pulse!)
  world.setBlock({0, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  stepTicks(world, 2);
  world.setBlock({0, 64, 0}, airState(), 3); // removed after 2 ticks (< 6 tick delay)
  stepTicks(world, 3);
  require(world.getBlock({1, 64, 0}).get("powered") == "false",
          "delay-3 repeater still unpowered at tick 5");
  stepTicks(world, 1);
  require(world.getBlock({1, 64, 0}).get("powered") == "true",
          "delay-3 repeater powers on at tick 6 even though input already dropped");
  require(world.getBlock({2, 64, 0}).get("lit") == "true",
          "downstream lamp lights when repeater turns on");
  // Repeater lengthens output pulse to 6 ticks!
  stepTicks(world, 5);
  require(world.getBlock({1, 64, 0}).get("powered") == "true",
          "repeater holds output for full 6 ticks");
  stepTicks(world, 1);
  require(world.getBlock({1, 64, 0}).get("powered") == "false",
          "repeater turns off 6 ticks after turning on");

  // Diode Locking: side repeater at (1, 64, -1) facing South into (1, 64, 0).
  world.setBlock({1, 64, -2}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  placeRepeater(world, {1, 64, -1}, Direction::South, 1);
  stepTicks(world, 2); // locking repeater turns on at (1, 64, -1)
  require(world.getBlock({1, 64, 0}).get("locked") == "true",
          "side active repeater locks target repeater");

  // Power main input while locked -> output must stay OFF.
  world.setBlock({0, 64, 0}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  stepTicks(world, 10);
  require(world.getBlock({1, 64, 0}).get("powered") == "false",
          "locked repeater ignores input turning on");

  // Verify side redstone wire does NOT lock a repeater.
  world.setBlock({1, 64, -2}, airState(), 3);
  stepTicks(world, 3);
  require(world.getBlock({1, 64, 0}).get("locked") == "false",
          "repeater unlocks when side repeater turns off");
  stepTicks(world, 6);
  require(world.getBlock({1, 64, 0}).get("powered") == "true",
          "repeater updates to powered once unlocked");

  placeWire(world, {1, 64, 1});
  world.setBlock({1, 64, 2}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  require(world.getBlock({1, 64, 0}).get("locked") == "false",
          "side redstone wire must NOT lock repeater");
}

void testComparatorCompareSubtractAndAnalogRead() {
  World world;
  setupFloor(world);

  // Composter level=6 behind stone conductor at (0, 64, 0), stone at (1, 64, 0),
  // comparator at (2, 64, 0) pointing East, wire at (3, 64, 0)..(12, 64, 0).
  world.setBlock({0, 64, 0}, Blocks::COMPOSTER.defaultState().with("level", "6"),
                 3);
  world.setBlock({1, 64, 0}, Blocks::STONE.defaultState(), 3);
  placeComparator(world, {2, 64, 0}, Direction::East, false);
  for (int x = 3; x <= 10; ++x)
    placeWire(world, {x, 64, 0});

  // Trigger comparator update (1 tick from diodeSetPlacedBy).
  stepTicks(world, 2);
  require(world.getBlock({2, 64, 0}).get("powered") == "true",
          "comparator powers on reading composter through stone conductor");
  require(world.comparatorOutput({2, 64, 0}) == 6,
          "comparator output matches composter level 6");
  require(wirePower(world, {3, 64, 0}) == 6,
          "output wire receives analog strength 6");
  require(wirePower(world, {8, 64, 0}) == 1, "wire at distance 6 is 1");
  require(wirePower(world, {9, 64, 0}) == 0, "wire at distance 7 is 0");

  // Side wire at (2, 64, 1) with strength 4 -> in compare mode 6 >= 4 -> output stays 6.
  placeWire(world, {2, 64, 1});
  placeWire(world, {3, 64, 1});
  world.setBlock({4, 64, 1}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  // 4->redstone_block => (3,64,1)=15, wait place further so side wire is 4!
  world.setBlock({4, 64, 1}, airState(), 3);
  // Side source: copper_bulb lit? Wait wire length or composter+comparator on side!
  world.setBlock({2, 64, 2}, Blocks::CAULDRON.defaultState(), 3);
  world.setBlock({2, 64, 2},
                 Blocks::WATER_CAULDRON.defaultState().with("level", "2"), 3);
  world.setBlock({2, 64, 1}, airState(), 3);
  world.setBlock({3, 64, 1}, airState(), 3);
  placeComparator(world, {2, 64, 1}, Direction::North, false);
  stepTicks(world, 4);
  require(world.comparatorOutput({2, 64, 1}) == 2, "side comparator outputs 2");
  require(world.comparatorOutput({2, 64, 0}) == 6,
          "compare mode (6 >= 2) keeps output 6");

  // Toggle main comparator to subtract mode -> 6 - 2 = 4!
  require(comparatorUse(world, {2, 64, 0}, world.getBlock({2, 64, 0})),
          "right-click comparator toggles subtract mode");
  require(world.comparatorOutput({2, 64, 0}) == 4,
          "subtract mode immediately outputs 6 - 2 = 4");
  require(wirePower(world, {3, 64, 0}) == 4,
          "output wire updates to subtracted strength 4");

  // Raise side signal to lava cauldron + copper bulb? Test side > rear (15 > 6 -> 0).
  world.setBlock({2, 64, 2}, Blocks::COPPER_BULB.defaultState().with("lit", "true"),
                 3);
  stepTicks(world, 4);
  require(world.comparatorOutput({2, 64, 1}) == 15,
          "lit copper bulb gives analog output 15");
  require(world.comparatorOutput({2, 64, 0}) == 0,
          "when side > rear, comparator output drops to 0");
  require(world.getBlock({2, 64, 0}).get("powered") == "false",
          "comparator unpowers when output is 0");

  // Breaking comparator clears ComparatorBlockEntity state.
  world.setBlock({2, 64, 2}, Blocks::WATER_CAULDRON.defaultState().with("level", "2"),
                 3);
  stepTicks(world, 4);
  require(world.comparatorOutput({2, 64, 0}) == 4, "restored output 4");
  world.removeBlock({2, 64, 0});
  require(world.comparatorOutput({2, 64, 0}) == 0,
          "removing comparator clears stored output signal");
}

void testButtonsCopperBulbAndPistons() {
  World world;
  setupFloor(world);

  // Stone button (20 ticks) and oak button (30 ticks).
  world.setBlock({0, 64, 0}, Blocks::STONE.defaultState(), 3);
  const BlockState sBtn = Blocks::STONE_BUTTON.defaultState()
                              .with("face", "wall")
                              .with("facing", "west");
  world.setBlock({-1, 64, 0}, sBtn, 3);
  world.setBlock({1, 64, 0}, Blocks::COPPER_BULB.defaultState(), 3);

  require(buttonUse(world, {-1, 64, 0}, sBtn), "press stone button");
  require(world.getBlock({1, 64, 0}).get("lit") == "true",
          "copper bulb toggles lit=true on rising edge");
  require(world.getBlock({1, 64, 0}).get("powered") == "true",
          "copper bulb powered=true while button pressed");
  stepTicks(world, 19);
  require(world.getBlock({-1, 64, 0}).get("powered") == "true",
          "stone button remains pressed at tick 19");
  stepTicks(world, 1);
  require(world.getBlock({-1, 64, 0}).get("powered") == "false",
          "stone button releases at tick 20");
  require(world.getBlock({1, 64, 0}).get("lit") == "true",
          "copper bulb remains lit after falling edge");
  require(world.getBlock({1, 64, 0}).get("powered") == "false",
          "copper bulb powered=false after falling edge");

  // Second press toggles copper bulb off; wire activates piston.
  require(buttonUse(world, {-1, 64, 0}, world.getBlock({-1, 64, 0})),
          "second press");
  require(world.getBlock({1, 64, 0}).get("lit") == "false",
          "copper bulb toggles lit=false on second rising edge");

  // Piston powered by wire.
  world.setBlock({5, 64, 5}, Blocks::PISTON.defaultState().with("facing", "east"),
                 3);
  placeWire(world, {4, 64, 5});
  world.setBlock({3, 64, 5}, Blocks::LEVER.defaultState().with("face", "floor"),
                 3);
  leverUse(world, {3, 64, 5}, world.getBlock({3, 64, 5}));
  stepTicks(world, 4);
  require(world.getBlock({5, 64, 5}).get("extended") == "true",
          "lever -> redstone wire extends piston");
  require(world.getBlock({6, 64, 5}).is(Blocks::PISTON_HEAD),
          "piston head extended via redstone wire");
}

void testRailSlopeRequiresConnection() {
  for (const Block *rail : {&Blocks::RAIL, &Blocks::POWERED_RAIL,
                            &Blocks::ACTIVATOR_RAIL, &Blocks::DETECTOR_RAIL}) {
    for (bool crossing : {true, false}) {
      World w;
      w.loadChunk(0, 0);
      const Pos low{7, 64, 7};
      w.setBlock({7, 63, 7}, Blocks::STONE.defaultState());
      // A high east-west line already has both connections. A single
      // high north-south rail can accept the slope.
      for (int x = 6; x <= 8; ++x) {
        if (!crossing && x != 7)
          continue;
        w.setBlock({x, 64, 6}, Blocks::STONE.defaultState());
        w.setBlock({x, 65, 6}, Blocks::RAIL.defaultState().with(
                                   "shape", crossing ? "east_west" : "north_south"));
      }
      w.setBlock(low, rail->defaultState().with("shape", "north_south"));
      for (int i = 0; i < 5; ++i)
        w.tick();
      const auto shape = w.getBlock(low).getView("shape");
      require(shape == (crossing ? "north_south" : "ascending_north"),
              "high rail must accept the connection before selecting a slope");
    }
  }
}

void testRailTJunctionSignalSources() {
  // RailBlock.updateState (RailBlock.java:29-33): any block with
  // defaultBlockState().isSignalSource() switches a 3-connection normal rail.
  const auto buildTJunction = [](World &w) {
    w.loadChunk(0, 0);
    for (int x = 1; x <= 9; ++x)
      for (int z = 1; z <= 9; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
    w.setBlock({5, 64, 4}, Blocks::RAIL.defaultState(), 3);
    w.setBlock({5, 64, 6}, Blocks::RAIL.defaultState(), 3);
    w.setBlock({6, 64, 5}, Blocks::RAIL.defaultState(), 3);
    w.setBlock({5, 64, 5}, Blocks::RAIL.defaultState(), 3);
  };

  // 1. Lever triggers T-junction curve toggle.
  {
    World w;
    buildTJunction(w);
    const std::string unpoweredShape = w.getBlock({5, 64, 5}).get("shape");
    w.setBlock({4, 64, 5}, Blocks::LEVER.defaultState().with("face", "floor"), 3);
    leverUse(w, {4, 64, 5}, w.getBlock({4, 64, 5}));
    const std::string poweredShape = w.getBlock({5, 64, 5}).get("shape");
    require(poweredShape != unpoweredShape,
            "lever must curve 3-connection rail T-junction");
    leverUse(w, {4, 64, 5}, w.getBlock({4, 64, 5}));
    require(w.getBlock({5, 64, 5}).get("shape") == unpoweredShape,
            "turning lever off must restore T-junction curve");
  }

  // 2. Redstone torch toggling via tick notifies adjacent rail with source REDSTONE_TORCH.
  {
    World w;
    buildTJunction(w);
    const std::string initialShape = w.getBlock({5, 64, 5}).get("shape");
    // Place an unlit torch on {4, 64, 5} supported by {4, 63, 5}; powering
    // {4, 63, 5} with a wall lever at {3, 63, 5} and then turning it off ticks
    // the torch to lit=true (oldState=REDSTONE_TORCH -> notifies {5, 64, 5}).
    w.rawSetBlock({4, 64, 5},
                  Blocks::REDSTONE_TORCH.defaultState().with("lit", "false"));
    w.setBlock({3, 63, 5},
               Blocks::LEVER.defaultState().with("face", "wall").with("facing", "west"),
               3);
    leverUse(w, {3, 63, 5}, w.getBlock({3, 63, 5}));
    stepTicks(w, 4);
    require(w.getBlock({4, 64, 5}).get("lit") == "false",
            "redstone_torch stays off while support block is powered");
    leverUse(w, {3, 63, 5}, w.getBlock({3, 63, 5}));
    stepTicks(w, 4);
    require(w.getBlock({4, 64, 5}).get("lit") == "true",
            "redstone_torch turns on after support is unpowered");
    require(w.getBlock({5, 64, 5}).get("shape") != initialShape,
            "redstone_torch must curve 3-connection rail T-junction");
  }

  // 3. Repeater triggers T-junction curve.
  {
    World w;
    buildTJunction(w);
    const std::string initialShape = w.getBlock({5, 64, 5}).get("shape");
    // Repeater facing west emits signal east into {5, 64, 5}.
    w.setBlock({4, 64, 5},
               Blocks::REPEATER.defaultState().with("facing", "west"), 3);
    w.setBlock({3, 64, 5}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    stepTicks(w, 4);
    require(w.getBlock({5, 64, 5}).get("shape") != initialShape,
            "repeater must curve 3-connection rail T-junction");
  }

  // 4. Target block is a signal source; Stone is NOT a signal source.
  {
    World w;
    buildTJunction(w);
    const std::string initialShape = w.getBlock({5, 64, 5}).get("shape");
    // Power rail indirectly via rawSetBlock so only the explicit neighborChanged
    // source decides whether RailBlock.updateState runs.
    w.rawSetBlock({4, 64, 5}, Blocks::REDSTONE_BLOCK.defaultState());
    w.neighborChanged({5, 64, 5}, Blocks::STONE);
    require(w.getBlock({5, 64, 5}).get("shape") == initialShape,
            "non-signal-source STONE must not curve rail T-junction");
    w.neighborChanged({5, 64, 5}, Blocks::TARGET);
    require(w.getBlock({5, 64, 5}).get("shape") != initialShape,
            "TARGET signal source must curve rail T-junction");
  }
}

std::uint32_t javaPosHashForTest(Pos p) noexcept {
  const std::uint32_t h = (static_cast<std::uint32_t>(p.y) +
                           static_cast<std::uint32_t>(p.z) * 31u) *
                              31u +
                          static_cast<std::uint32_t>(p.x);
  return h ^ (h >> 16);
}

void testS3Batch1ParityFixes() {
  // S3A-P0-4: 64-bit sub-tick order across INT32_MAX must not wrap negative.
  {
    World w;
    setupFloor(w);
    const std::int64_t olderOrder =
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());
    const std::int64_t newerOrder = olderOrder + 1;
    w.scheduleTick(ScheduledTick{{1, 64, 1}, Blocks::STONE, 5, 0, olderOrder});
    w.scheduleTick(ScheduledTick{{2, 64, 1}, Blocks::STONE, 5, 0, newerOrder});
    const auto ticks = w.scheduledTicks();
    require(ticks.size() == 2, "two ticks scheduled across INT32_MAX");
    require(ticks[0].order == olderOrder && ticks[1].order == newerOrder,
            "64-bit sub-tick order preserved without 32-bit sign wrap");
  }

  // S3A-P0-5 / S3C-P0-3: Unified registration-ordered block entity tick pass
  // (Campfire registered before Hopper pops cooked item before Hopper sucks it).
  {
    auto runCampfireHopper = [](bool campfireFirst) -> bool {
      World w;
      setupFloor(w);
      const Pos hopperPos{4, 64, 4};
      const Pos campfirePos{4, 65, 4};
      if (campfireFirst) {
        w.setBlock(campfirePos,
                   Blocks::CAMPFIRE.defaultState().with("lit", "true"), 3);
        w.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
      } else {
        w.setBlock(hopperPos,
                   Blocks::HOPPER.defaultState().with("facing", "down"), 3);
        w.setBlock(campfirePos,
                   Blocks::CAMPFIRE.defaultState().with("lit", "true"), 3);
      }
      auto cf = w.getBlockEntity<CampfireBlockEntity>(campfirePos);
      auto hop = w.getBlockEntity<HopperBlockEntity>(hopperPos);
      require(cf != nullptr && hop != nullptr, "campfire and hopper created");
      cf->items[0] = itemStack("minecraft:beef", 1);
      cf->cookingTime[0] = 600;
      cf->cookingProgress[0] = 599;
      hop->cooldownTime = 0;
      w.tick();
      return !hop->isEmpty();
    };
    require(runCampfireHopper(true),
            "campfire registered before hopper cooks before hopper sucks on same tick");
    require(!runCampfireHopper(false),
            "hopper registered before campfire ticks before campfire finishes cooking");
  }

  // S3A-P0-6: Redstone wire notifies the 7-position batch in Java HashSet order.
  {
    World w;
    setupFloor(w);
    const Pos wirePos{4, 64, 4};
    placeWire(w, wirePos);
    w.rawSetBlock({3, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState());
    w.traceUpdates = true;
    w.log.clear();
    w.neighborChanged(wirePos, Blocks::REDSTONE_BLOCK);

    std::array<Pos, 7> expected{
        wirePos,
        wirePos.relative(Direction::Down),
        wirePos.relative(Direction::Up),
        wirePos.relative(Direction::North),
        wirePos.relative(Direction::South),
        wirePos.relative(Direction::West),
        wirePos.relative(Direction::East),
    };
    std::stable_sort(expected.begin(), expected.end(), [](Pos a, Pos b) {
      return (javaPosHashForTest(a) & 15u) < (javaPosHashForTest(b) & 15u);
    });
    // The first neighbor notification emitted by each center's updateNeighborsAt
    // is center.relative(West), so check the West-offset of each expected center
    // in order within the 7*6 wire-sourced neighbor notifications.
    std::vector<Pos> centers;
    int seen = 0;
    for (const auto &entry : w.log) {
      if (entry.kind == "neighbor" && entry.detail == "minecraft:redstone_wire") {
        // Every Multi update visits West, East, Down, Up, North, South (6 entries).
        if (centers.size() < 7) {
          if (seen == 0) {
            centers.push_back(entry.pos.relative(Direction::East));
          }
          seen = (seen + 1) % 6;
        }
      }
    }
    require(centers.size() == 7, "wire emitted 7 neighbor-center batches");
    for (std::size_t i = 0; i < 7; ++i) {
      require(centers[i] == expected[i],
              "wire notification center order matches Java HashSet<BlockPos>");
    }
  }

  // S3A-P0-7: Piston clears & shape-updates vacated cells in Java HashMap order.
  {
    World w;
    setupFloor(w);
    // Raise assembly above floor (y=66..67). Slime at {4,66,13..15} pushes Stone
    // at {4,67,14} (Java HashMap bucket 15) and {4,67,15} (bucket 0). Observers
    // at {3,67,14..15} face East toward the non-sticky Stone cells so they stay
    // put and schedule ticks in exact vacated-cell shape-update order.
    w.rawSetBlock({2, 66, 13}, Blocks::REDSTONE_BLOCK.defaultState());
    w.rawSetBlock({3, 66, 13},
                  Blocks::PISTON.defaultState().with("facing", "east"));
    w.rawSetBlock({4, 66, 13}, Blocks::SLIME_BLOCK.defaultState());
    w.rawSetBlock({4, 66, 14}, Blocks::SLIME_BLOCK.defaultState());
    w.rawSetBlock({4, 66, 15}, Blocks::SLIME_BLOCK.defaultState());
    const Pos v14{4, 67, 14};
    const Pos v15{4, 67, 15};
    w.rawSetBlock(v14, Blocks::STONE.defaultState());
    w.rawSetBlock(v15, Blocks::STONE.defaultState());
    w.rawSetBlock({3, 67, 14},
                  Blocks::OBSERVER.defaultState().with("facing", "east"));
    w.rawSetBlock({3, 67, 15},
                  Blocks::OBSERVER.defaultState().with("facing", "east"));
    w.blockEvent({3, 66, 13}, Blocks::PISTON, 0,
                 static_cast<int>(Direction::East));
    w.tick();

    const auto ticks = w.scheduledTicks();
    int idx14 = -1, idx15 = -1;
    for (int i = 0; i < static_cast<int>(ticks.size()); ++i) {
      if (ticks[static_cast<std::size_t>(i)].pos == Pos{3, 67, 14})
        idx14 = i;
      if (ticks[static_cast<std::size_t>(i)].pos == Pos{3, 67, 15})
        idx15 = i;
    }
    require(idx14 >= 0 && idx15 >= 0,
            "both observers scheduled ticks on vacated cells");
    require((javaPosHashForTest(v15) & 15u) < (javaPosHashForTest(v14) & 15u),
            "test fixture verifies reversed HashMap bucket order (0 < 15)");
    require(idx15 < idx14,
            "vacated-cell shape updates follow Java HashMap bucket order");
  }

  // S3A-P0-8: PistonStructureResolver puts only the struck half of tall_seagrass
  // in toDestroy; upper half collapses via updateShape and restores water.
  {
    World w;
    setupFloor(w);
    const Pos pistonPos{2, 64, 2};
    const Pos low{3, 64, 2};
    const Pos high{3, 65, 2};
    w.rawSetBlock(pistonPos,
                  Blocks::PISTON.defaultState().with("facing", "east"));
    w.rawSetBlock(low, Blocks::TALL_SEAGRASS.defaultState().with("half", "lower"));
    w.rawSetBlock(high, Blocks::TALL_SEAGRASS.defaultState().with("half", "upper"));
    PistonStructureResolver r(w, pistonPos, Direction::East, true);
    require(r.resolve(), "piston resolves into tall_seagrass lower half");
    require(r.toDestroy().size() == 1 && r.toDestroy()[0] == low,
            "only struck tall_seagrass half enters toDestroy");

    w.setBlock({1, 64, 2}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    stepTicks(w, 4);
    require(w.getBlock(high).is(Blocks::WATER),
            "upper tall_seagrass collapses via updateShape and restores water");
  }

  // S3A-P0-9: World::isHandlingTick() is true during scheduled functions.
  {
    World w;
    setupFloor(w);
    bool seenHandlingTick = false;
    w.observers().functionExecutor = [&](World &world, std::string_view, bool) {
      seenHandlingTick = world.isHandlingTick();
      return 1;
    };
    w.scheduledFunctions.push_back(ScheduledFunction{"test:fn", 1, 1, false});
    w.tick();
    require(seenHandlingTick,
            "handlingTick_ is true while scheduled functions execute");
    require(!w.isHandlingTick(),
            "handlingTick_ is cleared after World::tick()");
  }

  // S3A-P0-10: Same-type rail rewrite still invokes affectNeighborsAfterRemoval.
  {
    World w;
    setupFloor(w);
    const Pos railPos{5, 64, 5};
    w.rawSetBlock(
        railPos,
        Blocks::RAIL.defaultState().with("shape", "ascending_east"));
    w.traceUpdates = true;
    w.log.clear();
    w.setBlock(railPos,
               Blocks::RAIL.defaultState().with("shape", "east_west"), 3);
    bool notifiedAbove = false;
    for (const auto &entry : w.log) {
      if (entry.kind == "neighbor" &&
          entry.pos == railPos.relative(Direction::Up).relative(Direction::West) &&
          entry.detail == "minecraft:rail") {
        notifiedAbove = true;
        break;
      }
    }
    require(notifiedAbove,
            "same-type ascending->flat rail rewrite runs railAffectNeighborsAfterRemoval");
  }

  // S3A-P0-11: Sparse random tick tests exact sampled coordinate (not ordinal).
  {
    auto decayTickForPos = [](Pos grassPos) -> int {
      World w;
      w.loadChunk(0, 0);
      w.setSeed(42);
      w.random.setSeed(42);
      w.setWeatherParameters(1000000, 0, false, false);
      w.rawSetBlock(grassPos, Blocks::GRASS_BLOCK.defaultState());
      w.rawSetBlock(grassPos.relative(Direction::Up),
                    Blocks::WATER.defaultState());
      w.rules.randomTickSpeed = 1;
      for (int t = 1; t <= 16384; ++t) {
        w.tick();
        if (w.getBlock(grassPos).is(Blocks::DIRT))
          return t;
      }
      return -1;
    };
    const int tickA = decayTickForPos({0, 64, 0});
    const int tickB = decayTickForPos({15, 78, 15});
    require(tickA > 0 && tickB > 0,
            "single sparse grass block decays via exact random-tick coordinate");
    require(tickA != tickB,
            "different coordinates in same sparse section do not share ordinal-0 hit tick");
  }

  // S3B-P0-1 / S3D-P0-4: Copper golem statue preserves BlockEntity across variants.
  {
    World w;
    setupFloor(w);
    const Block *normalStatue = findBlockByName("minecraft:copper_golem_statue");
    const Block *exposedStatue =
        findBlockByName("minecraft:exposed_copper_golem_statue");
    require(normalStatue != nullptr && exposedStatue != nullptr,
            "copper golem statue blocks registered");
    const Pos statuePos{6, 64, 6};
    w.setBlock(statuePos, normalStatue->defaultState(), 3);
    auto beBefore = w.getBlockEntity(statuePos);
    require(beBefore != nullptr &&
                beBefore->type == BlockEntityType::CopperGolemStatue,
            "copper golem statue block entity created");
    beBefore->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    beBefore->extraNbt->put("CustomName", nbt::Tag::makeString("\"Buddy\""));

    w.setBlock(statuePos, exposedStatue->defaultState(), 3);
    auto beAfter = w.getBlockEntity(statuePos);
    require(beAfter.get() == beBefore.get(),
            "copper golem statue variant change preserves existing BlockEntity");
    require(beAfter->cachedState.is(*exposedStatue),
            "preserved statue BlockEntity updates cachedState");
    require(beAfter->extraNbt != nullptr &&
                beAfter->extraNbt->get("CustomName") != nullptr,
            "preserved statue BlockEntity retains CustomName");
  }
}

void testS3Batch2AParityFixes() {
  // S3A-P1-1: Shape-driven destruction emits BlockDestroy with displaced state.
  {
    World w;
    setupFloor(w);
    const Pos support{2, 64, 2};
    const Pos torchPos{2, 65, 2};
    w.setBlock(support, Blocks::STONE.defaultState(), 3);
    w.setBlock(torchPos, Blocks::TORCH.defaultState(), 3);
    bool sawDestroy = false;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                          const GameEventContext &ctx) {
      if (id == GameEventId::BlockDestroy &&
          Pos{static_cast<int>(pos.x), static_cast<int>(pos.y),
              static_cast<int>(pos.z)} == torchPos &&
          ctx.affectedState.has_value() && ctx.affectedState->is(Blocks::TORCH)) {
        sawDestroy = true;
      }
    };
    w.setBlock(support, Blocks::AIR.defaultState(), 3);
    require(w.getBlock(torchPos).isAir(), "unsupported torch destroyed by shape update");
    require(sawDestroy, "S3A-P1-1: shape-driven destruction emits BlockDestroy");
  }

  // S3A-P1-3: Wooden button uses outline AABB bounds and arrow-attributed event.
  {
    World w;
    setupFloor(w);
    const Pos btnPos{4, 64, 4};
    w.setBlock(btnPos, Blocks::OAK_BUTTON.defaultState().with("face", "floor"), 3);
    Entity *activateSource = nullptr;
    int activateCount = 0;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &ctx) {
      if (id == GameEventId::BlockActivate) {
        ++activateCount;
        activateSource = ctx.sourceEntity;
      }
    };
    // Arrow intersecting floor button outline (y=64.02 overlaps 0..2/16).
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos(4.5, 64.02, 4.5);
    arrow->setInGround(true);
    w.addEntity(arrow);
    StepBasedInsideBlockEffectApplier applier;
    w.getBlock(btnPos).block().entityInside(w, btnPos, w.getBlock(btnPos),
                                            *arrow, applier, true);
    require(poweredOf(w.getBlock(btnPos)),
            "S3A-P1-3: intersecting arrow activates wooden button via entityInside");
    require(activateCount == 1 && activateSource == arrow.get(),
            "S3A-P1-3: wooden button emits BlockActivate attributed to arrow");
    stepTicks(w, 35);
    require(poweredOf(w.getBlock(btnPos)),
            "S3A-P1-3: arrow overlapping outline holds button pressed");
    // Move arrow up inside the same cell but above pressed outline (y=64.4 > 1/16)
    // and suspend gravity so it stays hovering above the button outline.
    arrow->setNoGravity(true);
    arrow->deltaMovement = {0.0, 0.0, 0.0};
    arrow->setPos(4.5, 64.4, 4.5);
    stepTicks(w, 35);
    require(!poweredOf(w.getBlock(btnPos)),
            "S3A-P1-3: arrow outside button outline does not hold button pressed");
  }

  // S3A-P1-4 / S3C-P1-31: Pressure plate excludes spectators and attributes entity.
  {
    World w;
    setupFloor(w);
    const Pos platePos{6, 64, 4};
    w.setBlock(platePos, Blocks::OAK_PRESSURE_PLATE.defaultState(), 3);
    Entity *lastActivateSrc = nullptr;
    Entity *lastDeactivateSrc = reinterpret_cast<Entity *>(0x1);
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &ctx) {
      if (id == GameEventId::BlockActivate)
        lastActivateSrc = ctx.sourceEntity;
      if (id == GameEventId::BlockDeactivate)
        lastDeactivateSrc = ctx.sourceEntity;
    };
    auto spec = std::make_shared<ServerPlayer>(w, Vec3{6.5, 64.0, 4.5}, "Spec");
    spec->spectator = true;
    w.addEntity(spec);
    StepBasedInsideBlockEffectApplier applier;
    w.getBlock(platePos).block().entityInside(w, platePos, w.getBlock(platePos),
                                              *spec, applier, true);
    require(!poweredOf(w.getBlock(platePos)),
            "S3A-P1-4: spectator does not activate pressure plate");

    auto player = std::make_shared<ServerPlayer>(w, Vec3{6.5, 64.0, 4.5}, "P");
    player->spectator = false;
    w.addEntity(player);
    w.getBlock(platePos).block().entityInside(w, platePos, w.getBlock(platePos),
                                              *player, applier, true);
    require(poweredOf(w.getBlock(platePos)), "normal player activates plate");
    require(lastActivateSrc == player.get(),
            "S3C-P1-31: pressure plate activation attributes triggering entity");

    // Remove normal player, keep spectator -> scheduled tick must release plate.
    player->discard();
    stepTicks(w, 25);
    require(!poweredOf(w.getBlock(platePos)),
            "S3A-P1-4: spectator cannot hold pressed pressure plate down");
    require(lastDeactivateSrc == nullptr,
            "S3C-P1-31: scheduled pressure plate release uses null source");
  }

  // S3A-P1-5: Manual lever click passes nullptr game-event source.
  {
    World w;
    setupFloor(w);
    const Pos leverPos{8, 64, 4};
    w.setBlock(leverPos,
               Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"),
               3);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{8.5, 64.0, 5.5}, "P");
    w.addEntity(player);
    Entity *seenSrc = player.get();
    bool sawEvent = false;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &ctx) {
      if (id == GameEventId::BlockActivate) {
        sawEvent = true;
        seenSrc = ctx.sourceEntity;
      }
    };
    BlockUseContext ctx;
    ctx.sourceEntity = player.get();
    require(Blocks::LEVER.useWithoutItem(w, leverPos, w.getBlock(leverPos), ctx),
            "lever use succeeds");
    require(sawEvent && seenSrc == nullptr,
            "S3A-P1-5: manual lever pull emits BlockActivate with null source");
  }

  // S3A-P1-6: Wind-triggered lever and button emit activation events.
  {
    World w;
    setupFloor(w);
    const Pos leverPos{10, 64, 4};
    const Pos btnPos{12, 64, 4};
    w.setBlock(leverPos, Blocks::LEVER.defaultState().with("face", "floor"), 3);
    w.setBlock(btnPos, Blocks::OAK_BUTTON.defaultState().with("face", "floor"), 3);
    int activateEvents = 0;
    w.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                          const GameEventContext &ctx) {
      if (id == GameEventId::BlockActivate && ctx.sourceEntity == nullptr)
        ++activateEvents;
    };
    ExplosionHitContext trig;
    trig.interaction = ExplosionBlockInteraction::TriggerBlock;
    Blocks::LEVER.onExplosionHit(w, leverPos, w.getBlock(leverPos), trig);
    Blocks::OAK_BUTTON.onExplosionHit(w, btnPos, w.getBlock(btnPos), trig);
    require(poweredOf(w.getBlock(leverPos)) && poweredOf(w.getBlock(btnPos)),
            "S3A-P1-6: wind trigger powers lever and button");
    require(activateEvents == 2,
            "S3A-P1-6: wind trigger emits BlockActivate for both lever and button");
  }

  // S3A-P1-7: Detector rail returns raw command-minecart successCount (>15).
  {
    World w;
    setupFloor(w);
    const Pos railPos{2, 64, 8};
    auto cart = std::make_shared<MinecartCommandBlock>(w, Vec3{2.5, 64.0, 8.5});
    cart->successCount = 20;
    w.addEntity(cart);
    w.setBlock(railPos,
               Blocks::DETECTOR_RAIL.defaultState().with("powered", "true"), 3);
    require(comparatorAnalogOutput(w, railPos, w.getBlock(railPos),
                                   Direction::Up) == 20,
            "S3A-P1-7: detector rail does not clip command minecart SuccessCount");
  }

  // S3A-P1-8: Moving slime piston skips ServerPlayer & marker ArmorStand;
  // moving honey piston drags supported entities and skips marker ArmorStand.
  {
    World w;
    setupFloor(w);
    const Pos pPos{4, 64, 8};
    w.setBlock(pPos,
               Blocks::STICKY_PISTON.defaultState().with("facing", "up"), 3);
    w.setBlock({4, 65, 8}, Blocks::SLIME_BLOCK.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{4.5, 66.0, 8.5}, "P");
    w.addEntity(player);
    auto marker = std::make_shared<ArmorStand>(w, Vec3{4.5, 66.0, 8.5});
    marker->setMarker(true);
    w.addEntity(marker);
    auto item = std::make_shared<ItemEntity>(
        w, Vec3{4.5, 66.0, 8.5}, itemStack("minecraft:stone", 1), Vec3{});
    item->pickupDelay = 40;
    w.addEntity(item);
    w.setBlock({4, 64, 7}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    stepTicks(w, 2);
    require(player->deltaMovement.y == 0.0,
            "S3A-P1-8: moving slime piston does not bounce ServerPlayer");
    require(marker->deltaMovement.y == 0.0 && marker->position.y == 66.0,
            "S3A-P1-8: moving slime piston ignores marker ArmorStand");
    require(item->deltaMovement.y > 0.0,
            "S3A-P1-8: moving slime piston bounces normal ItemEntity");
  }

  // S3A-P1-12: Suppressing block-entity removal side effects (flag 256) skips
  // SculkShrieker tryRespond.
  {
    World w;
    setupFloor(w);
    w.setDifficulty(Difficulty::Normal);
    const Pos shPos{8, 64, 8};
    w.setBlock(shPos,
               Blocks::SCULK_SHRIEKER.defaultState()
                   .with("can_summon", "true")
                   .with("shrieking", "true"),
               3);
    auto be = w.getBlockEntity<SculkShriekerBlockEntity>(shPos);
    require(be != nullptr, "shrieker block entity created");
    be->warningLevel = 1;
    auto player = std::make_shared<ServerPlayer>(w, Vec3{8.5, 64.0, 9.5}, "P");
    player->creative = false;
    w.addEntity(player);
    w.setBlock(shPos, Blocks::AIR.defaultState(), 256);
    require(!player->hasEffect(MobEffectId::Darkness),
            "S3A-P1-12: flag 256 suppresses shrieker preRemoveSideEffects");
  }

  // S3C-P1-32: Wind-charge trigger ignores powered doors/trapdoors/gates and
  // upper door half, while toggling unpowered lower door half & trapdoor/gate.
  {
    World w;
    setupFloor(w);
    ExplosionHitContext trig;
    trig.interaction = ExplosionBlockInteraction::TriggerBlock;

    // Powered gate & trapdoor must not toggle.
    const Pos pGate{10, 64, 8};
    const Pos pTrap{11, 64, 8};
    w.setBlock(pGate,
               Blocks::OAK_FENCE_GATE.defaultState()
                   .with("powered", "true")
                   .with("open", "true"),
               3);
    w.setBlock(pTrap,
               Blocks::OAK_TRAPDOOR.defaultState()
                   .with("powered", "true")
                   .with("open", "true"),
               3);
    Blocks::OAK_FENCE_GATE.onExplosionHit(w, pGate, w.getBlock(pGate), trig);
    Blocks::OAK_TRAPDOOR.onExplosionHit(w, pTrap, w.getBlock(pTrap), trig);
    require(openOf(w.getBlock(pGate)) && openOf(w.getBlock(pTrap)),
            "S3C-P1-32: wind charge does not toggle powered fence gate or trapdoor");

    // Unpowered door: upper half hit does nothing; lower half hit toggles both.
    const Pos dLow{12, 64, 8};
    const Pos dHigh{12, 65, 8};
    w.setBlock(dLow, Blocks::OAK_DOOR.defaultState().with("half", "lower"), 3);
    w.setBlock(dHigh, Blocks::OAK_DOOR.defaultState().with("half", "upper"), 3);
    Blocks::OAK_DOOR.onExplosionHit(w, dHigh, w.getBlock(dHigh), trig);
    require(!openOf(w.getBlock(dLow)) && !openOf(w.getBlock(dHigh)),
            "S3C-P1-32: wind charge on upper door half does not toggle door");
    Blocks::OAK_DOOR.onExplosionHit(w, dLow, w.getBlock(dLow), trig);
    require(openOf(w.getBlock(dLow)) && openOf(w.getBlock(dHigh)),
            "S3C-P1-32: wind charge on unpowered lower door half toggles both halves");
  }
}

void testS3Batch3ParityFixes() {
  // S3A-P2-4: DetectorRailBlock.tick only runs checkPressed when powered=true,
  // so a stale scheduled tick cannot power an unpowered detector rail.
  {
    World w;
    setupFloor(w);
    const Pos railPos{4, 64, 10};
    w.rawSetBlock(railPos, Blocks::DETECTOR_RAIL.defaultState()
                               .with("shape", "north_south")
                               .with("powered", "false"));
    auto cart = std::make_shared<Minecart>(w, Vec3{4.5, 64.0625, 10.5});
    w.addEntity(cart);

    Blocks::DETECTOR_RAIL.tick(w, railPos, w.getBlock(railPos), w.random);
    require(!poweredOf(w.getBlock(railPos)),
            "S3A-P2-4: stale detector rail tick must not power unpowered rail");
    require(!w.hasScheduledTick(railPos, Blocks::DETECTOR_RAIL),
            "S3A-P2-4: stale detector rail tick must not reschedule while unpowered");

    w.rawSetBlock(railPos, Blocks::DETECTOR_RAIL.defaultState()
                               .with("shape", "north_south")
                               .with("powered", "true"));
    Blocks::DETECTOR_RAIL.tick(w, railPos, w.getBlock(railPos), w.random);
    require(poweredOf(w.getBlock(railPos)),
            "S3A-P2-4: powered detector rail with cart stays powered on tick");
    require(w.hasScheduledTick(railPos, Blocks::DETECTOR_RAIL),
            "S3A-P2-4: powered detector rail with cart reschedules tick");

    cart->discard();
    Blocks::DETECTOR_RAIL.tick(w, railPos, w.getBlock(railPos), w.random);
    require(!poweredOf(w.getBlock(railPos)),
            "S3A-P2-4: powered detector rail without cart releases on tick");
  }
}

void testS3ReauditBatchR1Fixes() {
  // S3A-R-P0-5: ComparatorBlock.updateShape breaks comparator when support
  // below is lost during shape updates, while keeping state for rigid support
  // or non-downward neighbor updates.
  {
    World w;
    setupFloor(w);
    const Pos compPos{4, 64, 4};
    const Pos belowPos = compPos.relative(Direction::Down);
    const BlockState compState =
        Blocks::COMPARATOR.defaultState().with("facing", "north");

    const BlockState onAir = comparatorUpdateShape(
        w, compPos, compState, Direction::Down, belowPos, airState());
    require(onAir.isAir(),
            "S3A-R-P0-5: comparatorUpdateShape returns air when block below is air");

    const BlockState onLeaves = comparatorUpdateShape(
        w, compPos, compState, Direction::Down, belowPos,
        Blocks::OAK_LEAVES.defaultState());
    require(onLeaves.isAir(),
            "S3A-R-P0-5: comparatorUpdateShape returns air when block below is leaves");

    const BlockState onStone = comparatorUpdateShape(
        w, compPos, compState, Direction::Down, belowPos,
        Blocks::STONE.defaultState());
    require(onStone == compState,
            "S3A-R-P0-5: comparatorUpdateShape keeps state on rigid stone support");

    const BlockState sideAir = comparatorUpdateShape(
        w, compPos, compState, Direction::North,
        compPos.relative(Direction::North), airState());
    require(sideAir == compState,
            "S3A-R-P0-5: comparatorUpdateShape ignores non-Down direction");
  }

  // S3A-R-P1-4: RailState honors datapack changes to `#minecraft:rails`.
  {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path packDir =
        std::filesystem::temp_directory_path() /
        ("tuff_s3a_r_p1_4_rails_" + std::to_string(stamp));
    struct PackCleanup {
      std::filesystem::path dir;
      ~PackCleanup() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
      }
    } cleanup{packDir};

    const std::filesystem::path tagFile =
        packDir / "data" / "minecraft" / "tags" / "block" / "rails.json";
    std::filesystem::create_directories(tagFile.parent_path());
    {
      std::ofstream out(tagFile, std::ios::binary | std::ios::trunc);
      out << R"({"replace": true, "values": ["minecraft:rail", "minecraft:detector_rail", "minecraft:activator_rail"]})";
      require(out.good(), "S3A-R-P1-4: wrote custom rails tag datapack");
    }

    World w;
    setupFloor(w);
    const auto reload = w.reloadTags({packDir});
    require(reload.applied, "S3A-R-P1-4: reloadTags applied custom rails tag");
    require(!w.hasTag(Blocks::POWERED_RAIL, BlockTag::Rails),
            "S3A-R-P1-4: powered_rail removed from #minecraft:rails");

    // Place powered_rail to the east and normal rail to the south, then place
    // a rail at the center: without powered_rail in #minecraft:rails, center
    // stays north_south instead of curving south_east.
    w.setBlock({5, 64, 4},
               Blocks::POWERED_RAIL.defaultState().with("shape", "east_west"),
               3);
    w.setBlock({4, 64, 5},
               Blocks::RAIL.defaultState().with("shape", "north_south"), 3);
    w.setBlock({4, 64, 4},
               Blocks::RAIL.defaultState().with("shape", "north_south"), 3);
    require(w.getBlock({4, 64, 4}).getView("shape") == "north_south",
            "S3A-R-P1-4: rail ignores adjacent powered_rail excluded from #minecraft:rails");

    // Restoring vanilla tags re-enables curving toward powered_rail.
    const auto reset = w.reloadTags({});
    require(reset.applied, "S3A-R-P1-4: reset to vanilla tags");
    w.setBlock({4, 64, 4}, airState(), 3);
    w.setBlock({4, 64, 4},
               Blocks::RAIL.defaultState().with("shape", "north_south"), 3);
    require(w.getBlock({4, 64, 4}).getView("shape") == "south_east",
            "S3A-R-P1-4: rail curves south_east when powered_rail is in #minecraft:rails");
  }
}

} // namespace

int main() {
  testWireDecayAndNonSelfLoop();
  testWireStrongPowerVsWireIsolation();
  testWireDiagonalCutAndCrossDotToggle();
  testRedstoneTorchInversionWallAndBurnout();
  testRepeaterDelaysPulseLengthAndLocking();
  testComparatorCompareSubtractAndAnalogRead();
  testButtonsCopperBulbAndPistons();
  testRailSlopeRequiresConnection();
  testRailTJunctionSignalSources();
  testS3Batch1ParityFixes();
  testS3Batch2AParityFixes();
  testS3Batch3ParityFixes();
  testS3ReauditBatchR1Fixes();
  std::cout << "redstone_components_tests passed\n";
  return 0;
}
