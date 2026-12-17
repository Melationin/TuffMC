#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/building_decor_pack.hpp"
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/simulation/mechanism_sculk_pack.hpp"
#include "tuff/simulation/plant_flora_pack.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/redstone_full_pack.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace tuff;

namespace {

static_assert(redstone_core::RedstoneCoreWorld<World>);
static_assert(redstone_core::RedstoneCoreWorld<FixedGridWorld<256, 256>>);

struct Box {
  Pos min;
  Pos max;
};

struct CoreTraceEvent {
  std::string kind;
  Pos pos{};
  std::string detail;
  bool operator==(const CoreTraceEvent &) const = default;
};

bool isCoreTraceKind(const std::string &kind) noexcept {
  return kind == "neighbor" || kind == "shape" || kind == "scheduled_tick" ||
         kind == "block_event" || kind == "neighbor_update_limit";
}

template <class Entry>
std::vector<CoreTraceEvent> filterTrace(const std::vector<Entry> &entries) {
  std::vector<CoreTraceEvent> out;
  for (const auto &e : entries) {
    if (isCoreTraceKind(e.kind)) {
      out.push_back(CoreTraceEvent{e.kind, e.pos, e.detail});
    }
  }
  return out;
}

template <std::size_t SizeX, std::size_t SizeZ>
class DualWorldHarness {
public:
  DualWorldHarness(int minY, int maxY, int originX, int originZ, Box watchBox,
                   int maxNeighborUpdates = 1000000, bool fullRedstonePack = false,
                   bool buildingDecorPack = false, bool fluidEnvPack = false,
                   bool plantFloraPack = false, bool mechanismSculkPack = false)
      : world(minY, maxY, maxNeighborUpdates),
        grid(minY, maxY, originX, originZ, maxNeighborUpdates),
        box_(watchBox) {
    if (fullRedstonePack && buildingDecorPack && fluidEnvPack &&
        plantFloraPack && mechanismSculkPack) {
      registerStandardBlocksPack(grid.behaviours());
    } else {
      if (fullRedstonePack) {
        redstone_sim::registerRedstoneFullPack(grid.behaviours());
      } else {
        redstone_core::registerRedstoneCorePack(grid.behaviours());
      }
      if (buildingDecorPack) {
        building_sim::registerBuildingDecorPack(grid.behaviours());
      }
      if (fluidEnvPack) {
        fluid_env_sim::registerFluidEnvPack(grid.behaviours());
      }
      if (plantFloraPack) {
        plant_sim::registerPlantFloraPack(grid.behaviours());
      }
      if (mechanismSculkPack) {
        mechanism_sculk_sim::registerMechanismSculkPack(grid.behaviours());
      }
    }
    grid.finalizeBehaviours();

    const int minCx = box_.min.x >> 4;
    const int maxCx = box_.max.x >> 4;
    const int minCz = box_.min.z >> 4;
    const int maxCz = box_.max.z >> 4;
    for (int cx = minCx - 1; cx <= maxCx + 1; ++cx) {
      for (int cz = minCz - 1; cz <= maxCz + 1; ++cz) {
        world.loadChunk(cx, cz);
      }
    }
    world.traceUpdates = true;
    grid.traceUpdates = true;
  }

  void setBlock(Pos p, BlockState state, int flags = BlockUpdateFlags::kAll,
                int limit = 512) {
    const bool wOk = world.setBlock(p, state, flags, limit);
    const bool gOk = grid.setBlock(p, state, flags, limit);
    assert(wOk == gOk);
    assertParity("setBlock");
  }

  void removeBlock(Pos p, bool movedByPiston = false) {
    const bool wOk = world.removeBlock(p, movedByPiston);
    const bool gOk = grid.removeBlock(p, movedByPiston);
    assert(wOk == gOk);
    assertParity("removeBlock");
  }

  void blockEvent(Pos p, const BlockRef &block, int type, int data) {
    world.blockEvent(p, block, type, data);
    grid.blockEvent(p, block, type, data);
    assertParity("blockEvent");
  }

  void placeWire(Pos p) {
    const BlockState ws = redstoneWirePlacementState(world, p);
    const BlockState gs = redstone_sim::redstoneWirePlacementStateT(grid, p);
    assert(ws == gs);
    setBlock(p, ws, 3);
  }

  void placeRepeater(Pos p, Direction outputDir, int delay = 1) {
    const BlockState ws =
        repeaterPlacementState(world, p, outputDir)
            .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
    const BlockState gs =
        redstone_sim::repeaterPlacementStateT(grid, p, outputDir)
            .with(PropertyKind::Delay, static_cast<std::uint8_t>(delay));
    assert(ws == gs);
    assert(world.setBlock(p, ws, 3) == grid.setBlock(p, gs, 3));
    diodeSetPlacedBy(world, p, ws);
    redstone_sim::diodeSetPlacedByT(grid, p, gs);
    assertParity("placeRepeater");
  }

  void placeComparator(Pos p, Direction outputDir, bool subtract = false) {
    BlockState ws = comparatorPlacementState(outputDir);
    BlockState gs = redstone_sim::comparatorPlacementStateT(outputDir);
    if (subtract) {
      ws = ws.with(PropertyKind::Mode, std::uint8_t{1});
      gs = gs.with(PropertyKind::Mode, std::uint8_t{1});
    }
    assert(ws == gs);
    assert(world.setBlock(p, ws, 3) == grid.setBlock(p, gs, 3));
    diodeSetPlacedBy(world, p, ws);
    redstone_sim::diodeSetPlacedByT(grid, p, gs);
    assertParity("placeComparator");
  }

  void useLever(Pos p) {
    const bool wOk = leverUse(world, p, world.getBlock(p));
    const bool gOk = redstone_sim::leverUseT(grid, p, grid.getBlock(p));
    assert(wOk == gOk);
    assertParity("useLever");
  }

  void useComparator(Pos p) {
    const bool wOk = comparatorUse(world, p, world.getBlock(p));
    const bool gOk = redstone_sim::comparatorUseT(grid, p, grid.getBlock(p));
    assert(wOk == gOk);
    assertParity("useComparator");
  }

  void tick() {
    world.tick();
    grid.tick();
    assertParity("tick");
  }

  void tickN(int n) {
    for (int i = 0; i < n; ++i) {
      tick();
    }
  }

  std::vector<CoreTraceEvent> lastTrace;

  void assertParity(const char *phase) {
    assert(world.gameTime() == grid.gameTime());
    assert(world.scheduledTickCount() == grid.scheduledTickCount());
    assert(world.fluidTickCount() == grid.fluidTickCount());
    assert(world.blockEventCount() == grid.blockEventCount());

    auto canonicalTicks = [](std::vector<ScheduledTick> ticks) {
      std::vector<std::tuple<Pos, const Block *, std::int64_t, int>> out;
      out.reserve(ticks.size());
      for (const auto &t : ticks) {
        out.emplace_back(t.pos, t.block.block(), t.trigger, t.priority);
      }
      std::sort(out.begin(), out.end());
      return out;
    };
    const auto wt_ticks = canonicalTicks(world.scheduledTicks());
    const auto gt_ticks = canonicalTicks(grid.scheduledTicks());
    if (wt_ticks != gt_ticks) {
      std::cerr << "Scheduled tick mismatch during " << phase
                << " tick=" << world.gameTime() << "\n";
      for (const auto &[pos, blk, trig, prio] : wt_ticks) {
        std::cerr << "  world: (" << pos.x << "," << pos.y << "," << pos.z
                  << ") " << (blk ? blk->name() : "null") << " trigger=" << trig
                  << " prio=" << prio << "\n";
      }
      for (const auto &[pos, blk, trig, prio] : gt_ticks) {
        std::cerr << "  grid:  (" << pos.x << "," << pos.y << "," << pos.z
                  << ") " << (blk ? blk->name() : "null") << " trigger=" << trig
                  << " prio=" << prio << "\n";
      }
      assert(wt_ticks == gt_ticks);
    }

    auto canonicalFluidTicks =
        [](std::vector<std::pair<ScheduledTick, FluidRef>> ticks) {
          std::vector<std::tuple<Pos, const Fluid *, std::int64_t, int>> out;
          out.reserve(ticks.size());
          for (const auto &[t, f] : ticks) {
            out.emplace_back(t.pos, f.fluid(), t.trigger, t.priority);
          }
          std::sort(out.begin(), out.end());
          return out;
        };
    assert(canonicalFluidTicks(world.fluidTicks()) ==
           canonicalFluidTicks(grid.scheduledFluidTicks()));

    for (int x = box_.min.x; x <= box_.max.x; ++x) {
      for (int y = box_.min.y; y <= box_.max.y; ++y) {
        for (int z = box_.min.z; z <= box_.max.z; ++z) {
          const Pos p{x, y, z};
          const BlockState ws = world.getBlock(p);
          const BlockState gs = grid.getBlock(p);
          if (ws != gs) {
            std::cerr << "State mismatch at (" << x << "," << y << "," << z
                      << ") during " << phase << " tick=" << world.gameTime()
                      << " world=" << ws.name() << " grid=" << gs.name()
                      << "\n";
            assert(ws == gs);
          }
        }
      }
    }

    const auto wt = filterTrace(world.log);
    const auto gt = filterTrace(grid.log);
    if (wt != gt) {
      std::cerr << "Trace mismatch during " << phase
                << " tick=" << world.gameTime() << " worldLen=" << wt.size()
                << " gridLen=" << gt.size() << "\n";
      const std::size_t n = std::min(wt.size(), gt.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (wt[i] != gt[i]) {
          std::cerr << "  first diff at [" << i << "]: world=(" << wt[i].kind
                    << "," << wt[i].pos.x << "," << wt[i].pos.y << ","
                    << wt[i].pos.z << "," << wt[i].detail << ") grid=("
                    << gt[i].kind << "," << gt[i].pos.x << "," << gt[i].pos.y
                    << "," << gt[i].pos.z << "," << gt[i].detail << ")\n";
          break;
        }
      }
      assert(wt == gt);
    }
    lastTrace = wt;
    world.log.clear();
    grid.log.clear();
  }

  World world;
  FixedGridWorld<SizeX, SizeZ> grid;

private:
  Box box_;
};

void testScenario1RedstoneBlockAndLampDelay() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-4, 8, -2}, {4, 12, 4}});

  h.setBlock({0, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 2}, Blocks::REDSTONE_LAMP.defaultState());

  // Power both lamps, then unpower, wait 2 ticks, re-power, unpower, tick 6.
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({0, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(litOf(h.grid.getBlock({0, 10, 0})));
  assert(litOf(h.grid.getBlock({-1, 10, 2})));

  h.setBlock({1, 10, 0}, airState());
  h.setBlock({0, 10, 2}, airState());
  h.tickN(2);
  assert(litOf(h.grid.getBlock({0, 10, 0})));

  // Re-power before 4-tick delay expires.
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({0, 10, 2}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(2);
  assert(litOf(h.grid.getBlock({0, 10, 0})));
  assert(litOf(h.grid.getBlock({-1, 10, 2})));

  // Unpower and let both turn off cleanly over 6 ticks.
  h.setBlock({1, 10, 0}, airState());
  h.setBlock({0, 10, 2}, airState());
  h.tickN(6);
  assert(!litOf(h.grid.getBlock({0, 10, 0})));
  assert(!litOf(h.grid.getBlock({-1, 10, 2})));
}

void testScenario2ObserverChainAcrossChunkBoundary() {
  // Crosses chunk boundary x=15 -> x=16.
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{13, 8, -1}, {20, 12, 9}});
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");

  // Conductor path: trigger(14) -> obs1(15) -> obs2(16) -> stone(17) -> lamps.
  h.setBlock({15, 10, 0}, obsWest);
  h.setBlock({16, 10, 0}, obsWest);
  h.setBlock({17, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({17, 10, 1}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({18, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());

  // Non-conductor control path: trigger(14) -> obs1(15) -> obs2(16) -> glass(17) -> lamp.
  h.setBlock({15, 10, 6}, obsWest);
  h.setBlock({16, 10, 6}, obsWest);
  h.setBlock({17, 10, 6}, Blocks::GLASS.defaultState());
  h.setBlock({17, 10, 7}, Blocks::REDSTONE_LAMP.defaultState());

  // Trigger both branches.
  h.setBlock({14, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({14, 10, 6}, Blocks::STONE.defaultState());

  bool sawConductorLampLit = false;
  bool sawGlassLampLit = false;
  for (int t = 0; t < 12; ++t) {
    h.tick();
    sawConductorLampLit =
        sawConductorLampLit || litOf(h.grid.getBlock({17, 10, 1}));
    sawGlassLampLit = sawGlassLampLit || litOf(h.grid.getBlock({17, 10, 7}));
  }
  assert(sawConductorLampLit);
  assert(!sawGlassLampLit);
}

void testScenario3FacingObserverClockAndBoundary() {
  // Crosses x=-1 / x=0 boundary.
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-4, 8, -2}, {4, 12, 12}});
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");
  const BlockState obsEast =
      Blocks::OBSERVER.defaultState().with("facing", "east");
  const BlockState obsWestPowered =
      obsWest.with(PropertyKind::Powered, std::uint8_t{1});

  // 1. Place powered=true observer at {-1, 10, 10} next to lamp at {0, 10, 10}.
  h.setBlock({0, 10, 10}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 10}, obsWestPowered);
  assert(!poweredOf(h.grid.getBlock({-1, 10, 10})));

  // 2. Facing observer 2-tick clock at {-1, 10, 0} (east) & {0, 10, 0} (west),
  //    driving side lamps at {-2, 10, 0} and {1, 10, 0}.
  h.setBlock({-2, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({-1, 10, 0}, obsEast);
  h.setBlock({0, 10, 0}, obsWest);

  // Tick 8 ticks and advance until {0, 10, 0} is powered=true, verifying exact parity every tick.
  h.tickN(8);
  for (int extra = 0; extra < 4 && !poweredOf(h.grid.getBlock({0, 10, 0}));
       ++extra) {
    h.tick();
  }
  assert(poweredOf(h.grid.getBlock({0, 10, 0})));
  assert(h.grid.hasScheduledTick({0, 10, 0}, Blocks::OBSERVER));
  h.removeBlock({0, 10, 0});
  h.tickN(8);
}

void testScenario4NeighborUpdateLimitTruncation() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {2, 12, 2}},
                               /*maxNeighborUpdates=*/2);

  h.setBlock({-1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({1, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 9, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 11, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 10, -1}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({0, 10, 1}, Blocks::REDSTONE_LAMP.defaultState());

  // Placing REDSTONE_BLOCK enqueues 1 Multi entry (slot 1); each lit lamp
  // updates shape cascade / nested entries, hitting maxNeighborUpdates=2 and
  // emitting "neighbor_update_limit" identically on both backends.
  h.setBlock({0, 10, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  int limitEvents = 0;
  for (const auto &entry : h.lastTrace) {
    if (entry.kind == "neighbor_update_limit") {
      ++limitEvents;
    }
  }
  assert(limitEvents >= 1);

  // Also inject a blockEvent on both backends and confirm identical "block_event"
  // dispatch trace and queue emptying on tick.
  h.blockEvent({0, 10, 0}, Blocks::REDSTONE_BLOCK, 1, 7);
  h.tick();
  bool sawBlockEvent = false;
  for (const auto &entry : h.lastTrace) {
    if (entry.kind == "block_event" && entry.pos == Pos{0, 10, 0} &&
        entry.detail == "minecraft:redstone_block") {
      sawBlockEvent = true;
    }
  }
  assert(sawBlockEvent);
  assert(h.world.blockEventCount() == 0u);
  assert(h.grid.blockEventCount() == 0u);
  h.tick();
}

void runThroughputDiagnostic() {
  constexpr int kClocks = 16;
  constexpr int kTicks = 500;
  const BlockState obsWest =
      Blocks::OBSERVER.defaultState().with("facing", "west");
  const BlockState obsEast =
      Blocks::OBSERVER.defaultState().with("facing", "east");

  World world(0, 64);
  for (int cx = 0; cx <= 4; ++cx) {
    for (int cz = 0; cz <= 4; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
  FixedGridWorld<256, 256> grid(0, 64, 0, 0);
  redstone_core::registerRedstoneCorePack(grid.behaviours());
  grid.finalizeBehaviours();

  for (int i = 0; i < kClocks; ++i) {
    const int x = 4 + i * 3;
    world.setBlock({x, 10, 4}, Blocks::REDSTONE_LAMP.defaultState());
    world.setBlock({x + 1, 10, 4}, obsEast);
    world.setBlock({x + 2, 10, 4}, obsWest);

    grid.setBlock({x, 10, 4}, Blocks::REDSTONE_LAMP.defaultState());
    grid.setBlock({x + 1, 10, 4}, obsEast);
    grid.setBlock({x + 2, 10, 4}, obsWest);
  }

  const auto wStart = std::chrono::steady_clock::now();
  for (int t = 0; t < kTicks; ++t) {
    world.tick();
  }
  const auto wEnd = std::chrono::steady_clock::now();

  const auto gStart = std::chrono::steady_clock::now();
  for (int t = 0; t < kTicks; ++t) {
    grid.tick();
  }
  const auto gEnd = std::chrono::steady_clock::now();

  // Verify final states match after 500 un-traced ticks as well.
  assert(world.gameTime() == grid.gameTime());
  for (int i = 0; i < kClocks; ++i) {
    const int x = 4 + i * 3;
    assert(world.getBlock({x, 10, 4}) == grid.getBlock({x, 10, 4}));
    assert(world.getBlock({x + 1, 10, 4}) == grid.getBlock({x + 1, 10, 4}));
    assert(world.getBlock({x + 2, 10, 4}) == grid.getBlock({x + 2, 10, 4}));
  }

  const double worldMs =
      std::chrono::duration<double, std::milli>(wEnd - wStart).count();
  const double gridMs =
      std::chrono::duration<double, std::milli>(gEnd - gStart).count();
  std::cout << "[throughput] " << kClocks << " observer clocks x " << kTicks
            << " ticks: World=" << worldMs
            << " ms, FixedGridWorld<256,256>=" << gridMs << " ms\n";
}

void testScenario5FullRedstoneCircuitParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {16, 15, 16}},
                               1000000, /*fullRedstonePack=*/true);

  for (int x = -1; x <= 14; ++x) {
    for (int z = -1; z <= 14; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Lever -> wire -> repeater (locked/unlocked by side repeater) -> stone -> copper bulb + iron door.
  h.setBlock({0, 10, 0},
             Blocks::LEVER.defaultState().with("face", "floor").with("facing", "east"));
  h.placeWire({1, 10, 0});
  h.placeWire({2, 10, 0});
  h.placeRepeater({3, 10, 0}, Direction::East, 2);
  // Side lock repeater at (3, 10, 1) facing north, controlled by wire at (3, 10, 2).
  h.placeRepeater({3, 10, 1}, Direction::North, 1);
  h.placeWire({3, 10, 2});
  h.setBlock({4, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({4, 10, -1}, Blocks::COPPER_BULB.defaultState());
  h.setBlock({4, 10, 1},
             Blocks::IRON_DOOR.defaultState().with("half", "lower").with("facing", "north"));
  h.setBlock({4, 11, 1},
             Blocks::IRON_DOOR.defaultState().with("half", "upper").with("facing", "north"));

  // Lock the repeater first, flip lever on, tick 6 -> repeater stays locked off.
  h.setBlock({3, 10, 3}, Blocks::REDSTONE_BLOCK.defaultState());
  h.tickN(4);
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!poweredOf(h.grid.getBlock({3, 10, 0})));
  assert(!litOf(h.grid.getBlock({4, 10, -1})));
  assert(!openOf(h.grid.getBlock({4, 10, 1})));

  // Unlock repeater -> propagates through repeater -> lights copper bulb & opens iron door.
  h.setBlock({3, 10, 3}, airState());
  h.tickN(6);
  assert(poweredOf(h.grid.getBlock({3, 10, 0})));
  assert(litOf(h.grid.getBlock({4, 10, -1})));
  assert(openOf(h.grid.getBlock({4, 10, 1})));

  // Flip lever off and back on -> copper bulb toggles lit off on rising edge.
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!openOf(h.grid.getBlock({4, 10, 1})));
  assert(litOf(h.grid.getBlock({4, 10, -1})));
  h.useLever({0, 10, 0});
  h.tickN(6);
  assert(!litOf(h.grid.getBlock({4, 10, -1})));

  // 2. Comparator reading Composter (compare -> subtract) through stone block.
  h.setBlock(
      {0, 10, 8},
      Blocks::COMPOSTER.defaultState().with(PropertyKind::Level, std::uint8_t{6}));
  h.setBlock({1, 10, 8}, Blocks::STONE.defaultState());
  h.placeComparator({2, 10, 8}, Direction::East, false);
  h.placeWire({3, 10, 8});
  h.setBlock(
      {2, 10, 6},
      Blocks::CAKE.defaultState().with(PropertyKind::Bites, std::uint8_t{6})); // output 2
  h.placeComparator({2, 10, 7}, Direction::South, false);
  h.tickN(6);
  assert(h.world.comparatorOutput({2, 10, 8}) == 6);
  assert(h.grid.comparatorOutput({2, 10, 8}) == 6);
  h.useComparator({2, 10, 8}); // subtract: 6 - 2 = 4
  assert(h.world.comparatorOutput({2, 10, 8}) == 4);
  assert(h.grid.comparatorOutput({2, 10, 8}) == 4);

  // 3. Torch burnout clock parity across 180 ticks.
  h.setBlock({10, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 9},
             Blocks::REDSTONE_WALL_TORCH.defaultState().with("facing", "north"));
  h.setBlock({10, 11, 9}, Blocks::STONE.defaultState());
  h.placeWire({10, 12, 9});
  h.placeWire({10, 11, 10});
  h.tickN(185);
}

void testScenario6BuildingDecorParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 8, -2}, {22, 16, 14}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true);

  for (int x = -1; x <= 21; ++x) {
    for (int z = -1; z <= 13; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Fence + Nether Brick Fence + Fence Gate (in_wall + redstone toggle).
  h.setBlock({0, 10, 0}, Blocks::OAK_FENCE.defaultState());
  h.setBlock({1, 10, 0}, Blocks::OAK_FENCE.defaultState());
  h.setBlock({2, 10, 0}, Blocks::NETHER_BRICK_FENCE.defaultState());
  h.setBlock({3, 10, 0},
             Blocks::OAK_FENCE_GATE.defaultState().with("facing", "north"));
  h.setBlock({4, 10, 0}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({3, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  h.setBlock({3, 11, 0}, airState());
  h.setBlock({4, 10, 0}, airState());

  // 2. Wall + Torch (WallPostOverride) + Stone (tall).
  h.setBlock({0, 10, 4}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 10, 3}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 10, 5}, Blocks::COBBLESTONE_WALL.defaultState());
  h.setBlock({0, 11, 4}, Blocks::STONE.defaultState());
  h.setBlock({0, 11, 4}, Blocks::TORCH.defaultState());
  h.setBlock({0, 11, 4}, airState());

  // 3. Stairs inner/outer/straight transitions.
  h.setBlock({4, 10, 4},
             Blocks::OAK_STAIRS.defaultState().with("facing", "north"));
  h.setBlock({4, 10, 3},
             Blocks::OAK_STAIRS.defaultState().with("facing", "east"));
  h.setBlock({4, 10, 3}, airState());
  h.setBlock({4, 10, 5},
             Blocks::OAK_STAIRS.defaultState().with("facing", "west"));
  h.setBlock({4, 10, 5}, airState());

  // 4. Iron bars + glass pane + wall.
  h.setBlock({7, 10, 4}, Blocks::IRON_BARS.defaultState());
  h.setBlock({8, 10, 4}, Blocks::GLASS_PANE.defaultState());
  h.setBlock({9, 10, 4}, Blocks::COBBLESTONE_WALL.defaultState());

  // 5. Bed two-half break cascade.
  h.setBlock({11, 10, 0},
             Blocks::RED_BED.defaultState().with("facing", "north").with("part", "foot"));
  h.setBlock({11, 10, -1},
             Blocks::RED_BED.defaultState().with("facing", "north").with("part", "head"));
  h.removeBlock({11, 10, 0});

  // 6. Torch, wall torch, lantern (standing & hanging), ladder, standing & wall sign.
  h.setBlock({13, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({13, 11, 0}, Blocks::TORCH.defaultState());
  h.setBlock({14, 10, 0},
             Blocks::WALL_TORCH.defaultState().with("facing", "east"));
  h.setBlock({13, 10, 1},
             Blocks::LADDER.defaultState().with("facing", "south"));
  h.setBlock({13, 10, -1},
             Blocks::OAK_WALL_SIGN.defaultState().with("facing", "north"));
  h.removeBlock({13, 10, 0});

  h.setBlock({15, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({15, 11, 0}, Blocks::LANTERN.defaultState());
  h.setBlock({15, 13, 0}, Blocks::STONE.defaultState());
  h.setBlock({15, 12, 0},
             Blocks::LANTERN.defaultState().with("hanging", "true"));
  h.setBlock({16, 10, 0}, Blocks::STONE.defaultState());
  h.setBlock({16, 11, 0}, Blocks::OAK_SIGN.defaultState());
  h.removeBlock({15, 10, 0});
  h.removeBlock({15, 13, 0});
  h.removeBlock({16, 10, 0});

  // 7. Scaffolding: pillar + horizontal extension at y=11, then break top of pillar.
  h.setBlock({18, 10, 4}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({18, 11, 4}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({19, 11, 4}, Blocks::SCAFFOLDING.defaultState());
  h.tickN(2);
  assert(propertyValue(h.grid.getBlock({19, 11, 4}), PropertyKind::Distance) == 1);
  h.removeBlock({18, 11, 4});
  h.tickN(2);
  assert(h.grid.getBlock({19, 11, 4}).isAir());

  // 8. Lightning rod powered=true -> 8-tick reset & neighbor update parity.
  h.setBlock({18, 10, 8}, Blocks::STONE.defaultState());
  h.setBlock({19, 10, 8}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock(
      {18, 11, 8},
      Blocks::LIGHTNING_ROD.defaultState().with("facing", "up").with("powered", "true"));
  h.tickN(10);
}

void testScenario7FluidEnvParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 18, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }

  // 1. Water flow + BFS drop-off + infinite water source.
  h.setBlock({2, 9, 0}, airState());
  h.setBlock({2, 8, 0}, airState());
  h.setBlock({0, 10, 0}, Blocks::WATER.defaultState());
  // Boxed infinite water source at z=10 so water stays contained.
  for (int x = -1; x <= 3; ++x) {
    h.setBlock({x, 10, 9}, Blocks::SMOOTH_STONE.defaultState());
    h.setBlock({x, 10, 11}, Blocks::SMOOTH_STONE.defaultState());
  }
  h.setBlock({-1, 10, 10}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({3, 10, 10}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({0, 10, 10}, Blocks::WATER.defaultState());
  h.setBlock({2, 10, 10}, Blocks::WATER.defaultState());
  h.tickN(20);
  assert(fluidStateOf(h.grid.getBlock({1, 10, 10})).isSourceOfType(Fluids::water()));
  assert(fluidStateOf(h.grid.getBlock({2, 9, 0})).isFalling());

  // 2. Cobblestone generator + basalt generator.
  // Boxed 3x1 channel at z=0: lava at x=8 flows to x=7 in 30 ticks, then water at x=6
  // turns flowing lava at x=7 into COBBLESTONE.
  for (int x = 5; x <= 9; ++x) {
    h.setBlock({x, 10, -1}, Blocks::SMOOTH_STONE.defaultState());
    h.setBlock({x, 10, 1}, Blocks::SMOOTH_STONE.defaultState());
  }
  h.setBlock({5, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({9, 10, 0}, Blocks::SMOOTH_STONE.defaultState());
  h.setBlock({8, 10, 0}, Blocks::LAVA.defaultState());
  h.tickN(35);
  h.setBlock({6, 10, 0}, Blocks::WATER.defaultState());
  h.tickN(5);
  assert(h.grid.getBlock({7, 10, 0}).is(Blocks::COBBLESTONE));

  h.setBlock({11, 9, 20}, Blocks::SOUL_SOIL.defaultState());
  h.setBlock({12, 10, 20}, Blocks::BLUE_ICE.defaultState());
  h.setBlock({11, 10, 20}, Blocks::LAVA.defaultState());
  assert(h.grid.getBlock({11, 10, 20}).is(Blocks::BASALT));

  // 3. Sponge absorption.
  for (int x = 14; x <= 16; ++x) {
    for (int z = 0; z <= 2; ++z) {
      h.setBlock({x, 10, z}, Blocks::WATER.defaultState());
      h.setBlock({x, 11, z}, Blocks::WATER.defaultState());
    }
  }
  h.setBlock({15, 11, 1}, Blocks::SPONGE.defaultState());
  assert(h.grid.getBlock({15, 11, 1}).is(Blocks::WET_SPONGE));

  // 4. Bubble columns (soul sand + magma block) inside glass/stone curb.
  for (int x = 18; x <= 22; ++x) {
    for (int z = 14; z <= 16; ++z) {
      if (z == 15 && (x == 19 || x == 21))
        continue;
      h.setBlock({x, 10, z}, Blocks::SMOOTH_STONE.defaultState());
      h.setBlock({x, 11, z}, Blocks::SMOOTH_STONE.defaultState());
    }
  }
  h.setBlock({19, 9, 15}, Blocks::SOUL_SAND.defaultState());
  h.setBlock({19, 10, 15}, Blocks::WATER.defaultState());
  h.setBlock({19, 11, 15}, Blocks::WATER.defaultState());
  h.setBlock({21, 9, 15}, Blocks::MAGMA_BLOCK.defaultState());
  h.setBlock({21, 10, 15}, Blocks::WATER.defaultState());
  h.setBlock({21, 11, 15}, Blocks::WATER.defaultState());
  h.tickN(22);
  assert(h.grid.getBlock({19, 11, 15}).is(Blocks::BUBBLE_COLUMN));
  assert(h.grid.getBlock({19, 11, 15}).getView("drag") == "false");
  assert(h.grid.getBlock({21, 11, 15}).is(Blocks::BUBBLE_COLUMN));
  assert(h.grid.getBlock({21, 11, 15}).getView("drag") == "true");

  // 5. Live coral drying out vs staying alive next to water.
  h.setBlock({0, 10, 24}, Blocks::TUBE_CORAL_BLOCK.defaultState());
  h.setBlock({1, 10, 24}, Blocks::STONE.defaultState()); // triggers CoralBlock::updateShape
  h.setBlock({10, 10, 24}, Blocks::WATER.defaultState());
  h.setBlock({11, 10, 24}, Blocks::BRAIN_CORAL_BLOCK.defaultState());

  // 6. Pointed dripstone shape update + detachment.
  h.setBlock({18, 15, 24}, Blocks::DRIPSTONE_BLOCK.defaultState());
  h.setBlock({18, 14, 24},
             Blocks::POINTED_DRIPSTONE.defaultState()
                 .with("vertical_direction", "down")
                 .with("thickness", "tip"));
  h.setBlock({18, 13, 24},
             Blocks::POINTED_DRIPSTONE.defaultState()
                 .with("vertical_direction", "down")
                 .with("thickness", "tip"));
  assert(h.grid.getBlock({18, 14, 24}).getView("thickness") == "frustum");
  h.removeBlock({18, 15, 24});

  h.tickN(110);
  assert(h.grid.getBlock({0, 10, 24}).is(Blocks::DEAD_TUBE_CORAL_BLOCK));
  assert(h.grid.getBlock({11, 10, 24}).is(Blocks::BRAIN_CORAL_BLOCK));
  assert(h.grid.getBlock({18, 14, 24}).isAir());
  assert(h.grid.getBlock({18, 13, 24}).isAir());
}

void testScenario8PlantFloraParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 18, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::DIRT.defaultState());
    }
  }

  // 1. Farmland + Wheat: farmland covered by stone turns to dirt in 1 tick, breaking wheat above?
  // Also test farmland directly breaking wheat when turned to dirt.
  h.setBlock({0, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({0, 10, 0}, Blocks::WHEAT.defaultState().with("age", "4"));
  h.setBlock({0, 9, 0}, Blocks::DIRT.defaultState());
  assert(h.grid.getBlock({0, 10, 0}).isAir());

  h.setBlock({2, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({2, 10, 0}, Blocks::STONE.defaultState());
  h.tickN(1);
  assert(h.grid.getBlock({2, 9, 0}).is(Blocks::DIRT));

  // 2. Attached pumpkin stem reverts to PUMPKIN_STEM(age=7) when pumpkin broken.
  h.setBlock({5, 9, 0}, Blocks::FARMLAND.defaultState());
  h.setBlock({6, 10, 0}, Blocks::PUMPKIN.defaultState());
  h.setBlock({5, 10, 0},
             Blocks::ATTACHED_PUMPKIN_STEM.defaultState().with("facing", "east"));
  h.removeBlock({6, 10, 0});
  assert(h.grid.getBlock({5, 10, 0}).is(Blocks::PUMPKIN_STEM));
  assert(h.grid.getBlock({5, 10, 0}).getView("age") == "7");

  // 3. Sugar cane: boxed sand + water + 3-tall column, remove water -> 3-tick cascade.
  for (int x = 8; x <= 12; ++x) {
    for (int z = -1; z <= 1; ++z) {
      if (x == 10 && z == 0)
        continue;
      h.setBlock({x, 9, z}, Blocks::STONE.defaultState());
    }
  }
  h.setBlock({9, 9, 0}, Blocks::SAND.defaultState());
  h.setBlock({10, 9, 0}, Blocks::WATER.defaultState());
  h.setBlock({9, 10, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({9, 11, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({9, 12, 0}, Blocks::SUGAR_CANE.defaultState());
  h.setBlock({10, 9, 0}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 0}, Blocks::GLASS.defaultState());
  h.tickN(4);
  assert(h.grid.getBlock({9, 10, 0}).isAir());
  assert(h.grid.getBlock({9, 11, 0}).isAir());
  assert(h.grid.getBlock({9, 12, 0}).isAir());

  // 4. Cactus: sand + 2-tall cactus -> stone beside -> cascade.
  h.setBlock({14, 9, 0}, Blocks::SAND.defaultState());
  h.setBlock({14, 10, 0}, Blocks::CACTUS.defaultState());
  h.setBlock({14, 11, 0}, Blocks::CACTUS.defaultState());
  h.setBlock({15, 10, 0}, Blocks::STONE.defaultState());
  h.tickN(2);
  assert(h.grid.getBlock({14, 10, 0}).isAir());
  assert(h.grid.getBlock({14, 11, 0}).isAir());

  // 5. Bamboo: 2-tall bamboo on dirt -> remove dirt -> cascade.
  h.setBlock({18, 10, 0}, Blocks::BAMBOO.defaultState());
  h.setBlock({18, 11, 0}, Blocks::BAMBOO.defaultState());
  h.removeBlock({18, 9, 0});
  h.tickN(2);
  assert(h.grid.getBlock({18, 10, 0}).isAir());
  assert(h.grid.getBlock({18, 11, 0}).isAir());

  // 6. Double plant (TALL_GRASS): break dirt -> both halves break.
  h.setBlock({22, 10, 0}, Blocks::TALL_GRASS.defaultState().with("half", "lower"));
  h.setBlock({22, 11, 0}, Blocks::TALL_GRASS.defaultState().with("half", "upper"));
  h.removeBlock({22, 9, 0});
  assert(h.grid.getBlock({22, 10, 0}).isAir());
  assert(h.grid.getBlock({22, 11, 0}).isAir());

  // 7. Snowy grass block: place/remove SNOW above GRASS_BLOCK.
  h.setBlock({0, 9, 10}, Blocks::GRASS_BLOCK.defaultState());
  h.setBlock({0, 10, 10}, Blocks::SNOW.defaultState());
  assert(snowyOf(h.grid.getBlock({0, 9, 10})));
  h.removeBlock({0, 10, 10});
  assert(!snowyOf(h.grid.getBlock({0, 9, 10})));

  // 8. Huge mushroom: BROWN_MUSHROOM_BLOCK face-bit updateShape.
  h.setBlock({4, 10, 10}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState());
  h.setBlock({5, 10, 10}, Blocks::BROWN_MUSHROOM_BLOCK.defaultState());
  assert(h.grid.getBlock({4, 10, 10}).getView("east") == "false");
  assert(h.grid.getBlock({5, 10, 10}).getView("west") == "false");

  // 9. Glow lichen multiface detachment.
  h.setBlock({8, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({9, 11, 10}, Blocks::STONE.defaultState());
  h.setBlock({9, 10, 10},
             Blocks::GLOW_LICHEN.defaultState()
                 .with("west", "true")
                 .with("up", "true"));
  h.removeBlock({8, 10, 10});
  assert(h.grid.getBlock({9, 10, 10}).getView("west") == "false");
  assert(h.grid.getBlock({9, 10, 10}).getView("up") == "true");
  h.removeBlock({9, 11, 10});
  assert(h.grid.getBlock({9, 10, 10}).isAir());

  // 10. Oak log + oak leaves distance cascade (1->3->5->7, 2->4->6->7 over 6 ticks).
  h.setBlock({14, 10, 10}, Blocks::OAK_LOG.defaultState());
  h.setBlock({15, 10, 10}, Blocks::OAK_LEAVES.defaultState().with("distance", "1"));
  h.setBlock({16, 10, 10}, Blocks::OAK_LEAVES.defaultState().with("distance", "2"));
  h.removeBlock({14, 10, 10});
  h.tickN(6);
  assert(h.grid.getBlock({15, 10, 10}).getView("distance") == "7");
  assert(h.grid.getBlock({16, 10, 10}).getView("distance") == "7");

  // 11. Eyeblossom night open + cascade parity.
  h.world.random.setSeed(99999);
  h.grid.random.setSeed(99999);
  h.world.setDayTime(14000);
  h.grid.setDayTime(14000);
  h.setBlock({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM.defaultState());
  h.setBlock({21, 10, 10}, Blocks::CLOSED_EYEBLOSSOM.defaultState());
  h.world.scheduleTick({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM, 1);
  h.grid.scheduleTick({20, 10, 10}, Blocks::CLOSED_EYEBLOSSOM, 1);
  h.assertParity("eyeblossomSchedule");
  h.tickN(15);
  assert(h.grid.getBlock({20, 10, 10}).is(Blocks::OPEN_EYEBLOSSOM));
  assert(h.grid.getBlock({21, 10, 10}).is(Blocks::OPEN_EYEBLOSSOM));
}

void testScenario9MechanismSculkParity() {
  DualWorldHarness<256, 256> h(0, 64, -64, -64, {{-2, 6, -2}, {30, 20, 30}},
                               1000000, /*fullRedstonePack=*/true,
                               /*buildingDecorPack=*/true,
                               /*fluidEnvPack=*/true,
                               /*plantFloraPack=*/true,
                               /*mechanismSculkPack=*/true);
  h.world.rules.randomTickSpeed = 0;
  h.world.rules.advanceWeather = false;
  h.world.rules.spawnMobs = false;
  h.world.customSpawnersEnabled = false;
  h.world.random.setSeed(20261);
  h.grid.random.setSeed(20261);

  for (int x = -1; x <= 29; ++x) {
    for (int z = -1; z <= 29; ++z) {
      h.setBlock({x, 9, z}, Blocks::STONE.defaultState());
    }
  }

  // 1. Composter 7 -> 8 after 20 ticks + comparator analog signal update.
  h.placeComparator({1, 10, 0}, Direction::East);
  h.setBlock({0, 10, 0}, Blocks::COMPOSTER.defaultState().with("level", "7"));
  h.tickN(2);
  assert(h.grid.getBlock({1, 10, 0}).getView("powered") == "true");
  h.tickN(20);
  assert(h.grid.getBlock({0, 10, 0}).getView("level") == "8");

  // 2. Nether portal breaks when obsidian frame loses a block.
  for (int x = 4; x <= 7; ++x) {
    h.setBlock({x, 10, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({x, 14, 0}, Blocks::OBSIDIAN.defaultState());
  }
  for (int y = 11; y <= 13; ++y) {
    h.setBlock({4, y, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({7, y, 0}, Blocks::OBSIDIAN.defaultState());
    h.setBlock({5, y, 0},
               Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
    h.setBlock({6, y, 0},
               Blocks::NETHER_PORTAL.defaultState().with("axis", "x"));
  }
  h.removeBlock({5, 14, 0});
  assert(h.grid.getBlock({5, 13, 0}).isAir());

  // 3. Snow layer support & break.
  h.setBlock({10, 9, 0}, Blocks::STONE.defaultState());
  h.setBlock({10, 10, 0}, Blocks::SNOW.defaultState().with("layers", "1"));
  h.removeBlock({10, 9, 0});
  assert(h.grid.getBlock({10, 10, 0}).isAir());

  // 4. Scaffolding onPlace / updateShape distance + collapse.
  h.setBlock({13, 10, 0}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({13, 11, 0}, Blocks::SCAFFOLDING.defaultState());
  h.setBlock({14, 11, 0}, Blocks::SCAFFOLDING.defaultState());
  h.tickN(2);
  assert(h.grid.getBlock({14, 11, 0}).getView("distance") == "1");
  h.removeBlock({13, 11, 0});
  h.tickN(2);
  assert(h.grid.getBlock({14, 11, 0}).isAir());

  // 5. BigDripleaf + stem + SmallDripleaf parity.
  h.setBlock({17, 9, 0}, Blocks::CLAY.defaultState());
  h.setBlock({17, 10, 0}, Blocks::BIG_DRIPLEAF_STEM.defaultState());
  h.setBlock({17, 11, 0},
             Blocks::BIG_DRIPLEAF.defaultState().with("tilt", "partial"));
  h.setBlock({18, 11, 0}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock({17, 11, 0}).getView("tilt") == "none");
  h.removeBlock({17, 9, 0});
  h.tickN(2);
  assert(h.grid.getBlock({17, 10, 0}).isAir());

  h.setBlock({20, 9, 0}, Blocks::MOSS_BLOCK.defaultState());
  h.setBlock({20, 10, 0},
             Blocks::SMALL_DRIPLEAF.defaultState().with("half", "lower"));
  h.setBlock({20, 11, 0},
             Blocks::SMALL_DRIPLEAF.defaultState().with("half", "upper"));
  h.removeBlock({20, 9, 0});
  assert(h.grid.getBlock({20, 10, 0}).isAir());
  assert(h.grid.getBlock({20, 11, 0}).isAir());

  // 6. Lightning rod tick parity.
  h.setBlock({23, 10, 0}, Blocks::REDSTONE_LAMP.defaultState());
  h.setBlock({23, 11, 0},
             Blocks::LIGHTNING_ROD.defaultState()
                 .with("facing", "up")
                 .with("powered", "true"));
  h.tickN(10);
  assert(h.grid.getBlock({23, 11, 0}).getView("powered") == "false");

  // 7. Chest double-chest pairing parity.
  h.setBlock({0, 10, 10},
             Blocks::CHEST.defaultState()
                 .with("facing", "north")
                 .with("type", "single"));
  h.setBlock({1, 10, 10},
             Blocks::CHEST.defaultState()
                 .with("facing", "north")
                 .with("type", "right"));
  assert(h.grid.getBlock({0, 10, 10}).getView("type") == "left");
  h.removeBlock({1, 10, 10});
  assert(h.grid.getBlock({0, 10, 10}).getView("type") == "single");

  // 8. Hopper enabled toggle parity.
  h.setBlock({4, 10, 10}, Blocks::HOPPER.defaultState());
  h.setBlock({5, 10, 10}, Blocks::REDSTONE_BLOCK.defaultState());
  assert(h.grid.getBlock({4, 10, 10}).getView("enabled") == "false");
  h.removeBlock({5, 10, 10});
  assert(h.grid.getBlock({4, 10, 10}).getView("enabled") == "true");

  // 9. Sculk sensor deactivation cycle + shrieker + catalyst + vein parity.
  h.setBlock({8, 10, 10}, Blocks::SCULK_SENSOR.defaultState());
  h.setBlock({8, 10, 10},
             Blocks::SCULK_SENSOR.defaultState()
                 .with("sculk_sensor_phase", "active")
                 .with("power", "9"));
  h.world.scheduleTick({8, 10, 10}, Blocks::SCULK_SENSOR, 1);
  h.grid.scheduleTick({8, 10, 10}, Blocks::SCULK_SENSOR, 1);
  h.tickN(1);
  assert(h.grid.getBlock({8, 10, 10}).getView("sculk_sensor_phase") == "cooldown");
  h.tickN(10);
  assert(h.grid.getBlock({8, 10, 10}).getView("sculk_sensor_phase") == "inactive");

  h.setBlock({12, 10, 10},
             Blocks::SCULK_SHRIEKER.defaultState().with("shrieking", "true"));
  h.world.scheduleTick({12, 10, 10}, Blocks::SCULK_SHRIEKER, 1);
  h.grid.scheduleTick({12, 10, 10}, Blocks::SCULK_SHRIEKER, 1);
  h.tickN(1);
  assert(h.grid.getBlock({12, 10, 10}).getView("shrieking") == "false");

  h.setBlock({14, 10, 10},
             Blocks::SCULK_CATALYST.defaultState().with("bloom", "true"));
  h.world.scheduleTick({14, 10, 10}, Blocks::SCULK_CATALYST, 1);
  h.grid.scheduleTick({14, 10, 10}, Blocks::SCULK_CATALYST, 1);
  h.tickN(1);
  assert(h.grid.getBlock({14, 10, 10}).getView("bloom") == "false");

  h.setBlock({16, 10, 10}, Blocks::STONE.defaultState());
  h.setBlock({17, 11, 10}, Blocks::STONE.defaultState());
  h.setBlock({17, 10, 10},
             Blocks::SCULK_VEIN.defaultState()
                 .with("west", "true")
                 .with("up", "true"));
  h.removeBlock({16, 10, 10});
  assert(h.grid.getBlock({17, 10, 10}).getView("west") == "false");
  assert(h.grid.getBlock({17, 10, 10}).getView("up") == "true");
  h.removeBlock({17, 11, 10});
  assert(h.grid.getBlock({17, 10, 10}).isAir());
}

} // namespace

int main() {
  testScenario1RedstoneBlockAndLampDelay();
  testScenario2ObserverChainAcrossChunkBoundary();
  testScenario3FacingObserverClockAndBoundary();
  testScenario4NeighborUpdateLimitTruncation();
  testScenario5FullRedstoneCircuitParity();
  testScenario6BuildingDecorParity();
  testScenario7FluidEnvParity();
  testScenario8PlantFloraParity();
  testScenario9MechanismSculkParity();
  runThroughputDiagnostic();
  std::cout << "fixed_grid_differential_test passed\n";
  return 0;
}
