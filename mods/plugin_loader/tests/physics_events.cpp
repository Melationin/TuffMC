#include "../bridge/interaction.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player_block_interaction.hpp"
#include "tuff/world/entity/player_game_mode.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::plugin;

void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

constexpr Pos p{6, 64, 6};
struct Fixture final : ActionSink {
  World w;
  unsigned deny{}, alsoDeny{};
  bool second{};
  std::optional<double> edit;
  unsigned before[TP_EVENT_LAST + 1]{}, ok[TP_EVENT_LAST + 1]{};
  uint64_t id[TP_EVENT_LAST + 1]{};
  std::array<double, 3> dest{};
  Fixture() { w.loadChunk(0, 0); }
  void listen() { bindActions(w, this, ~uint64_t{}); }
  ~Fixture() { bindActions(w, nullptr, 0); }
  void identify(Action &, Entity *) override {}
  bool decide(Action &a) override {
    check(a.id && &a.world == &w, "routing");
    ++before[a.kind];
    id[a.kind] = a.id;
    if (a.kind == TP_REDSTONE) {
      check(a.mutableFields == TP_EDIT_VALUE && a.minValue == 0 &&
            a.maxValue == 15, "redstone range");
      if (edit)
        a.value = *edit;
    }
    if (a.kind == TP_FLOW || a.kind == TP_PISTON)
      dest = a.destination;
    return a.kind != deny && a.kind != alsoDeny &&
           !(second && a.kind == TP_PLACE && (a.flags & SecondCell));
  }
  bool action(const Action &a, bool after, bool success) override {
    check(after, "expected result");
    if (success)
      ++ok[a.kind];
    if (a.kind == TP_FLOW || a.kind == TP_PISTON)
      check(id[a.kind] == a.id, "mismatched action");
    return true;
  }
};

void blocks() {
  Fixture f;
  f.listen();
  f.deny = TP_BLOCK_SET;
  check(!f.w.setBlock(p, Blocks::CHEST.defaultState()) &&
        f.w.getBlock(p).isAir() && !f.w.getBlockEntity(p) &&
        !f.ok[TP_BLOCK_CHANGE], "set veto");
  f.deny = 0;
  check(f.w.setBlock(p, Blocks::CHEST.defaultState()) &&
        f.ok[TP_BLOCK_SET] == 1 && f.ok[TP_BLOCK_CHANGE] == 1, "commit");
  auto chest = f.w.getBlockEntity(p);
  f.deny = TP_BLOCK_SET;
  check(chest && !f.w.destroyBlock(p, true) && f.w.getBlockEntity(p) == chest &&
        f.ok[TP_BLOCK_CHANGE] == 1, "destroy veto before removal");
  check(!f.w.setBlock(p, f.w.getBlock(p)) &&
        !f.w.setBlock({40, 64, 40}, Blocks::STONE.defaultState()) &&
        f.before[TP_BLOCK_SET] == 3, "invalid writes");
}

void signals() {
  Fixture f;
  auto &w = f.w;
  w.setBlock(p.relative(Direction::Down), Blocks::STONE.defaultState());
  w.setBlock(p, redstoneWirePlacementState(w, p));
  f.listen();
  f.edit = 6;
  w.setBlock(p.relative(Direction::West), Blocks::REDSTONE_BLOCK.defaultState());
  check(propertyValue(w.getBlock(p), PropertyKind::Power) == 6 && f.ok[TP_REDSTONE], "live wire edit");
  f.deny = TP_REDSTONE;
  w.removeBlock(p.relative(Direction::West), false);
  check(propertyValue(w.getBlock(p), PropertyKind::Power) == 6, "wire veto");
  f.deny = 0;
  for (double bad : {-1., 16., 1.5, std::nan("")}) {
    f.edit = bad;
    check(!w.setBlock(p, w.getBlock(p).with("power", "7"), 2) &&
          propertyValue(w.getBlock(p), PropertyKind::Power) == 6, "invalid power");
  }
  f.edit.reset();
  w.setBlock(p, Blocks::STONE_BUTTON.defaultState().with("face", "floor"));
  f.deny = TP_REDSTONE;
  check(!buttonUse(w, p, w.getBlock(p)) && !poweredOf(w.getBlock(p)) &&
        !w.hasScheduledTick(p, Blocks::STONE_BUTTON), "button veto");
  f.deny = 0;
  check(buttonUse(w, p, w.getBlock(p)) && poweredOf(w.getBlock(p)) &&
        w.hasScheduledTick(p, Blocks::STONE_BUTTON), "button acceptance");
}

void comparator() {
  Fixture f;
  auto &w = f.w;
  w.setBlock(p.relative(Direction::Down), Blocks::STONE.defaultState());
  w.setBlock(p, Blocks::COMPARATOR.defaultState().with("facing", "north"));
  w.setBlock(p.relative(Direction::North), Blocks::REDSTONE_BLOCK.defaultState());
  f.listen();
  f.deny = TP_REDSTONE;
  comparatorTick(w, p, w.getBlock(p), w.random);
  check(f.before[TP_REDSTONE] == 1 && !w.comparatorOutput(p) &&
        !poweredOf(w.getBlock(p)), "comparator veto");
  f.deny = TP_BLOCK_SET;
  f.edit = 8;
  comparatorTick(w, p, w.getBlock(p), w.random);
  check(f.ok[TP_REDSTONE] && w.comparatorOutput(p) == 8 &&
        poweredOf(w.getBlock(p)) && !f.before[TP_BLOCK_SET], "comparator edit");
}

void piston() {
  Fixture f;
  auto &w = f.w;
  const Pos arm = p.relative(Direction::East);
  const Pos end = arm.relative(Direction::East);
  const Pos power = p.relative(Direction::West);
  w.setBlock(p, Blocks::PISTON.defaultState().with("facing", "east"));
  w.setBlock(arm, Blocks::STONE.defaultState());
  w.setBlock(power, Blocks::REDSTONE_BLOCK.defaultState());
  f.listen();
  f.deny = TP_PISTON;
  w.tick();
  check(f.before[TP_PISTON] == 1 && !extendedOf(w.getBlock(p)) &&
        !w.hasMovingPistons() && w.getBlock(arm).is(Blocks::STONE) &&
        w.getBlock(end).isAir(), "queued extension veto");
  f.deny = TP_BLOCK_SET;
  check(Blocks::PISTON.triggerEvent(w, p, w.getBlock(p), 0, int(Direction::East)) &&
        extendedOf(w.getBlock(p)) && w.pistonEntityAt(arm) && w.pistonEntityAt(end) &&
        f.ok[TP_PISTON] == 1 && !f.before[TP_BLOCK_SET], "atomic extension");
  for (int i = 0; i < 4; ++i)
    w.tick();
  check(!w.hasMovingPistons() && w.getBlock(end).is(Blocks::STONE) &&
        w.getBlock(arm).is(Blocks::PISTON_HEAD), "piston completion");
  f.deny = TP_PISTON;
  w.removeBlock(power, false);
  w.tick();
  check(f.before[TP_PISTON] == 3 && extendedOf(w.getBlock(p)) &&
        w.getBlock(arm).is(Blocks::PISTON_HEAD) && !w.hasMovingPistons(),
        "retraction veto");
}

void flow() {
  Fixture f;
  auto &w = f.w;
  const Pos below = p.relative(Direction::Down);
  w.setBlock(p, Blocks::WATER.defaultState());
  f.listen();
  f.deny = TP_FLOW;
  auto spread = [&] { fluidSpread(w, p, w.getBlock(p), fluidStateOf(w.getBlock(p))); };
  spread();
  check(f.before[TP_FLOW] == 1 && f.dest[1] == 63 &&
        w.getBlock(below).isAir() && !f.ok[TP_FLOW], "downward veto");
  f.deny = TP_BLOCK_SET;
  spread();
  check(w.getBlock(below).is(Blocks::WATER) && f.ok[TP_FLOW] == 1 &&
        !f.before[TP_BLOCK_SET], "flow commit");
}

void buckets() {
  Fixture f;
  auto &w = f.w;
  w.setBlock(p.relative(Direction::Down), Blocks::STONE.defaultState());
  ServerPlayer player(w, {6.5, 65, 6.5}, "Bucket");
  player.creative = false;
  auto &mode = player.gameModeController(w);
  mode.eye = {6.5, 66.5, 6.5};
  mode.pitch = 90;
  mode.canInteract = mode.canVisit = [](Pos) { return true; };
  mode.setSlot(0, itemStack("minecraft:water_bucket", 1));
  f.listen();
  f.deny = TP_BLOCK_SET;
  f.alsoDeny = TP_BUCKET;
  mode.useItem(0);
  check(f.before[TP_BUCKET] == 1 && mode.slot(0).is(Items::WATER_BUCKET) &&
        w.getBlock(p).isAir(), "bucket veto");
  f.alsoDeny = 0;
  mode.useItem(0);
  check(f.ok[TP_BUCKET] == 1 && mode.slot(0).is(Items::BUCKET) &&
        w.getBlock(p).is(Blocks::WATER), "bucket empty");
  mode.useItem(0);
  check(f.ok[TP_BUCKET] == 2 && mode.slot(0).is(Items::WATER_BUCKET) &&
        w.getBlock(p).isAir() && !f.before[TP_BLOCK_SET], "bucket fill");
  check(!w.setBlock(p, Blocks::STONE.defaultState()), "bucket guard leaked");
  bindActions(w, &f, uint64_t{1} << TP_BLOCK_SET);
  mode.useItem(0);
  check(mode.slot(0).is(Items::BUCKET) && w.getBlock(p).is(Blocks::WATER) &&
        f.before[TP_BLOCK_SET] == 1, "block-only listener broke bucket");
}

void horizontal() {
  Fixture f;
  auto &w = f.w;
  w.setBlock(p.relative(Direction::Down), Blocks::STONE.defaultState());
  w.setBlock(p, Blocks::LAVA.defaultState());
  f.listen();
  f.deny = TP_FLOW;
  fluidSpread(w, p, w.getBlock(p), fluidStateOf(w.getBlock(p)));
  check(f.before[TP_FLOW] == 4 && !f.ok[TP_FLOW] &&
        w.getBlock(p.relative(Direction::North)).isAir(), "lateral veto");
  f.deny = 0;
  fluidSpread(w, p, w.getBlock(p), fluidStateOf(w.getBlock(p)));
  check(f.ok[TP_FLOW] == 4 &&
        w.getBlock(p.relative(Direction::North)).is(Blocks::LAVA), "lateral flow");
}

void place(const char *item, const Block &block, Direction other) {
  Fixture f;
  auto &w = f.w;
  const Pos floor = p.relative(Direction::Down);
  w.setBlock(floor, Blocks::GRASS_BLOCK.defaultState());
  w.setBlock(floor.relative(Direction::South), Blocks::GRASS_BLOCK.defaultState());
  ServerPlayer player(w, {4.5,64,6.5}, "Builder");
  player.creative = false;
  PlayerBlockInteraction use(w, player);
  use.mode.canInteract = [](Pos) { return true; };
  use.mode.setSlot(0, itemStack(item, 1));
  f.listen();
  f.deny = TP_BLOCK_SET;
  f.second = true;
  auto attempt = [&] {
    return use.useOn({floor, Direction::Up, .5, 1, .5, false}, 0).consumed;
  };
  check(!attempt() && f.before[TP_PLACE] == 2 && w.getBlock(p).isAir() &&
        w.getBlock(p.relative(other)).isAir() && use.mode.slot(0).count == 1,
        "second cell veto");
  f.second = false;
  check(attempt() && f.ok[TP_PLACE] == 2 && !f.before[TP_BLOCK_SET] &&
        w.getBlock(p).is(block) && w.getBlock(p.relative(other)).is(block) &&
        use.mode.slot(0).empty(), item);
  check(!w.setBlock(floor, airState()), "placement guard leaked");
}
} // namespace

int main() {
  blocks();
  signals();
  comparator();
  piston();
  flow();
  horizontal();
  buckets();
  place("minecraft:oak_door", Blocks::OAK_DOOR, Direction::Up);
  place("minecraft:red_bed", Blocks::RED_BED, Direction::South);
  place("minecraft:tall_grass", Blocks::TALL_GRASS, Direction::Up);
}
