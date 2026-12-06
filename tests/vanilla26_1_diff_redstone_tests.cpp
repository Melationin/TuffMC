// Vanilla Minecraft Java Edition 26.1 differential test suite for Redstone,
// Pistons, Hoppers, Dispensers/Droppers, Copper Bulb, Torch Burnout, and
// Block Update Order.
//
// Loads real 26.1 golden oracle data captured by
// `validation/vanilla26_1/capture_diff_redstone.py` into
// `validation/vanilla26_1/golden_redstone_26_1.json` and executes all 17
// scenarios on TuffMC `World`, asserting strict parity against the real 26.1
// server.

#include "picojson.h"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

struct ItemRecord {
  int slot = 0;
  std::string id;
  int count = 0;
  int damage = 0;

  bool operator==(const ItemRecord &o) const = default;
};

std::string formatItem(const ItemRecord &r) {
  std::ostringstream os;
  os << "{slot=" << r.slot << ",id=" << r.id << ",count=" << r.count;
  if (r.damage > 0)
    os << ",damage=" << r.damage;
  os << "}";
  return os.str();
}

std::string formatItems(const std::vector<ItemRecord> &items) {
  std::ostringstream os;
  os << "[";
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i > 0)
      os << ",";
    os << formatItem(items[i]);
  }
  os << "]";
  return os.str();
}

const picojson::object &asObj(const picojson::value &v, const char *ctx) {
  if (!v.is<picojson::object>())
    throw std::runtime_error(std::string("Expected JSON object for ") + ctx);
  return v.get<picojson::object>();
}

const picojson::array &asArr(const picojson::value &v, const char *ctx) {
  if (!v.is<picojson::array>())
    throw std::runtime_error(std::string("Expected JSON array for ") + ctx);
  return v.get<picojson::array>();
}

const picojson::value &field(const picojson::object &o, const std::string &k) {
  auto it = o.find(k);
  if (it == o.end())
    throw std::runtime_error("Missing JSON key: " + k);
  return it->second;
}

int asInt(const picojson::value &v, const char *ctx) {
  if (!v.is<double>())
    throw std::runtime_error(std::string("Expected JSON int for ") + ctx);
  return static_cast<int>(std::llround(v.get<double>()));
}

std::string asStr(const picojson::value &v, const char *ctx) {
  if (!v.is<std::string>())
    throw std::runtime_error(std::string("Expected JSON string for ") + ctx);
  return v.get<std::string>();
}

std::vector<ItemRecord> parseJsonItems(const picojson::value &v) {
  const auto &arr = asArr(v, "items");
  std::vector<ItemRecord> out;
  out.reserve(arr.size());
  for (const auto &el : arr) {
    const auto &o = asObj(el, "item");
    ItemRecord r;
    r.slot = asInt(field(o, "slot"), "slot");
    r.id = asStr(field(o, "id"), "id");
    r.count = asInt(field(o, "count"), "count");
    auto dit = o.find("damage");
    if (dit != o.end() && dit->second.is<double>())
      r.damage = static_cast<int>(std::llround(dit->second.get<double>()));
    out.push_back(std::move(r));
  }
  std::sort(out.begin(), out.end(),
            [](const ItemRecord &a, const ItemRecord &b) {
              return a.slot < b.slot;
            });
  return out;
}

std::vector<ItemRecord> readContainerItems(const World &w, Pos p) {
  std::vector<ItemRecord> out;
  auto be = w.getBlockEntity(p);
  auto *c = blockEntityCast<ContainerBlockEntity>(be.get());
  if (!c)
    return out;
  for (int slot = 0; slot < c->containerSize(); ++slot) {
    const ItemStack &s = c->getItem(slot);
    if (s.empty())
      continue;
    ItemRecord r;
    r.slot = slot;
    r.id = s.id();
    r.count = s.count;
    r.damage = s.components ? s.components->damage : 0;
    out.push_back(std::move(r));
  }
  return out;
}

struct ParsedBlockSpec {
  std::string blockId;
  std::vector<std::pair<std::string, std::string>> props;
};

ParsedBlockSpec parseBlockSpec(const std::string &spec) {
  ParsedBlockSpec out;
  auto lb = spec.find('[');
  if (lb == std::string::npos) {
    out.blockId = spec;
    return out;
  }
  out.blockId = spec.substr(0, lb);
  auto rb = spec.find(']', lb);
  if (rb == std::string::npos)
    return out;
  std::string body = spec.substr(lb + 1, rb - lb - 1);
  std::size_t pos = 0;
  while (pos < body.size()) {
    auto comma = body.find(',', pos);
    std::string kv = (comma == std::string::npos)
                         ? body.substr(pos)
                         : body.substr(pos, comma - pos);
    auto eq = kv.find('=');
    if (eq != std::string::npos)
      out.props.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
    if (comma == std::string::npos)
      break;
    pos = comma + 1;
  }
  return out;
}

std::pair<bool, std::string> matchBlockSpec(const BlockState &actual,
                                            const std::string &expectedSpec) {
  ParsedBlockSpec parsed = parseBlockSpec(expectedSpec);
  std::ostringstream actStr;
  actStr << actual.name();
  bool ok = (actual.name() == parsed.blockId);
  if (!parsed.props.empty()) {
    actStr << "[";
    for (std::size_t i = 0; i < parsed.props.size(); ++i) {
      if (i > 0)
        actStr << ",";
      const auto &[k, ev] = parsed.props[i];
      std::string av = std::string(actual.getView(k));
      actStr << k << "=" << (av.empty() ? "<missing>" : av);
      if (av != ev)
        ok = false;
    }
    actStr << "]";
  }
  return {ok, actStr.str()};
}

class DiffRunner {
public:
  int passed = 0;
  int knownDiffs = 0;
  int unexpectedFails = 0;
  std::set<std::string> knownDiffKeys;

  void check(const std::string &scenario, const std::string &label, bool ok,
             const std::string &expected, const std::string &actual) {
    const std::string full = scenario + "." + label;
    if (ok) {
      ++passed;
      return;
    }
    if (knownDiffKeys.count(full) > 0) {
      ++knownDiffs;
      std::cout << "[KNOWN_DIFF] " << full << ": expected=" << expected
                << " actual=" << actual << "\n";
    } else {
      ++unexpectedFails;
      std::cerr << "[FAIL] " << full << ": expected=" << expected
                << " actual=" << actual << "\n";
    }
  }

  void checkBlock(const std::string &scenario, const std::string &label,
                  const World &w, Pos pos, const std::string &expectedSpec) {
    auto [ok, actStr] = matchBlockSpec(w.getBlock(pos), expectedSpec);
    check(scenario, label, ok, expectedSpec, actStr);
  }

  void checkInt(const std::string &scenario, const std::string &label,
                int expected, int actual) {
    check(scenario, label, expected == actual, std::to_string(expected),
          std::to_string(actual));
  }

  void checkItems(const std::string &scenario, const std::string &label,
                  const World &w, Pos pos, const picojson::value &expectedVal) {
    auto exp = parseJsonItems(expectedVal);
    auto act = readContainerItems(w, pos);
    check(scenario, label, exp == act, formatItems(exp), formatItems(act));
  }
};

void initWorld(World &w, int ox, int oz) {
  w.rules.randomTickSpeed = 0;
  w.rules.spawnMobs = false;
  w.rules.advanceWeather = false;
  int cx0 = (ox >> 4) - 1;
  int cz0 = (oz >> 4) - 1;
  for (int cx = cx0; cx <= cx0 + 3; ++cx)
    for (int cz = cz0; cz <= cz0 + 3; ++cz)
      w.loadChunk(cx, cz);
}

void buildFloor(World &w, int x1, int y, int z1, int x2, int z2) {
  for (int x = x1; x <= x2; ++x)
    for (int z = z1; z <= z2; ++z)
      w.setBlock({x, y, z}, defaultState("smooth_stone"), 3);
}

void step(World &w, int n) {
  for (int i = 0; i < n; ++i)
    w.tick();
}

int wirePower(const World &w, Pos p) {
  const BlockState s = w.getBlock(p);
  if (!s.is(Blocks::REDSTONE_WIRE))
    return -1;
  return std::stoi(s.get("power", "0"));
}

int countEntitiesNear(const World &w, Vec3 center, double radius,
                      std::string_view typeId) {
  int count = 0;
  const double r2 = radius * radius;
  for (const auto &e : w.entities) {
    if (e->isRemoved() || e->typeName() != typeId)
      continue;
    double dx = e->position.x - center.x;
    double dy = e->position.y - center.y;
    double dz = e->position.z - center.z;
    if (dx * dx + dy * dy + dz * dz <= r2)
      ++count;
  }
  return count;
}

BlockState wireEW() {
  return Blocks::REDSTONE_WIRE.defaultState()
      .with("east", "side")
      .with("west", "side")
      .with("north", "none")
      .with("south", "none");
}

BlockState wireNS() {
  return Blocks::REDSTONE_WIRE.defaultState()
      .with("north", "side")
      .with("south", "side")
      .with("east", "none")
      .with("west", "none");
}

// ---------------------------------------------------------------------------
// Scenarios 1 - 9
// ---------------------------------------------------------------------------

void runStickyPistonSpitRegrab(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "sticky_piston_1tick_spit_regrab";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz},
             defaultState("sticky_piston").with("facing", "east").with("extended", "false"),
             3);
  w.setBlock({ox + 1, oy, oz}, defaultState("stone"), 3);

  // Pulse 1: 1-tick pulse -> spit
  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  step(w, 1);
  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  step(w, 5);
  const auto &spit = asObj(field(sc, "after_spit"), "after_spit");
  dr.checkBlock(name, "after_spit.piston", w, {ox, oy, oz},
                asStr(field(spit, "piston"), "piston"));
  dr.checkBlock(name, "after_spit.pos1", w, {ox + 1, oy, oz},
                asStr(field(spit, "pos1"), "pos1"));
  dr.checkBlock(name, "after_spit.pos2", w, {ox + 2, oy, oz},
                asStr(field(spit, "pos2"), "pos2"));

  // Pulse 2: 1-tick pulse -> re-grab
  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  step(w, 1);
  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  step(w, 5);
  const auto &regrab = asObj(field(sc, "after_regrab"), "after_regrab");
  dr.checkBlock(name, "after_regrab.piston", w, {ox, oy, oz},
                asStr(field(regrab, "piston"), "piston"));
  dr.checkBlock(name, "after_regrab.pos1", w, {ox + 1, oy, oz},
                asStr(field(regrab, "pos1"), "pos1"));
  dr.checkBlock(name, "after_regrab.pos2", w, {ox + 2, oy, oz},
                asStr(field(regrab, "pos2"), "pos2"));
}

void runPistonPushLimit(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "piston_push_limit_12_vs_13";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz},
             defaultState("piston").with("facing", "east").with("extended", "false"),
             3);
  for (int i = 1; i <= 12; ++i)
    w.setBlock({ox + i, oy, oz}, defaultState("stone"), 3);

  w.setBlock({ox, oy, oz + 4},
             defaultState("piston").with("facing", "east").with("extended", "false"),
             3);
  for (int i = 1; i <= 13; ++i)
    w.setBlock({ox + i, oy, oz + 4}, defaultState("stone"), 3);

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 5);

  const auto &res = asObj(field(sc, "result"), "result");
  dr.checkBlock(name, "p12_base", w, {ox, oy, oz}, asStr(field(res, "p12_base"), ""));
  dr.checkBlock(name, "p12_pos1", w, {ox + 1, oy, oz}, asStr(field(res, "p12_pos1"), ""));
  dr.checkBlock(name, "p12_pos12", w, {ox + 12, oy, oz}, asStr(field(res, "p12_pos12"), ""));
  dr.checkBlock(name, "p12_pos13", w, {ox + 13, oy, oz}, asStr(field(res, "p12_pos13"), ""));
  dr.checkBlock(name, "p13_base", w, {ox, oy, oz + 4}, asStr(field(res, "p13_base"), ""));
  dr.checkBlock(name, "p13_pos1", w, {ox + 1, oy, oz + 4}, asStr(field(res, "p13_pos1"), ""));
  dr.checkBlock(name, "p13_pos13", w, {ox + 13, oy, oz + 4}, asStr(field(res, "p13_pos13"), ""));
  dr.checkBlock(name, "p13_pos14", w, {ox + 14, oy, oz + 4}, asStr(field(res, "p13_pos14"), ""));
}

void runPistonImmovable(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "piston_immovable_blocks";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz}, defaultState("piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz}, defaultState("obsidian"), 3);

  w.setBlock({ox, oy, oz + 3}, defaultState("piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz + 3}, defaultState("piston").with("facing", "north"), 3);
  w.setBlock({ox + 1, oy, oz + 4}, defaultState("redstone_block"), 3);

  w.setBlock({ox, oy, oz + 7}, defaultState("piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz + 7}, defaultState("chest").with("facing", "north"), 3);

  w.setBlock({ox, oy, oz + 10}, defaultState("piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz + 10}, defaultState("stone"), 3);
  w.setBlock({ox + 2, oy, oz + 10}, defaultState("obsidian"), 3);

  step(w, 4);
  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 3}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 7}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 10}, defaultState("redstone_block"), 3);
  step(w, 5);

  const auto &res = asObj(field(sc, "result"), "result");
  dr.checkBlock(name, "obsidian_piston", w, {ox, oy, oz}, asStr(field(res, "obsidian_piston"), ""));
  dr.checkBlock(name, "obsidian_block", w, {ox + 1, oy, oz}, asStr(field(res, "obsidian_block"), ""));
  dr.checkBlock(name, "ext_piston_pusher", w, {ox, oy, oz + 3}, asStr(field(res, "ext_piston_pusher"), ""));
  dr.checkBlock(name, "ext_piston_target", w, {ox + 1, oy, oz + 3}, asStr(field(res, "ext_piston_target"), ""));
  dr.checkBlock(name, "chest_piston", w, {ox, oy, oz + 7}, asStr(field(res, "chest_piston"), ""));
  dr.checkBlock(name, "chest_block", w, {ox + 1, oy, oz + 7}, asStr(field(res, "chest_block"), ""));
  dr.checkBlock(name, "stone_obs_piston", w, {ox, oy, oz + 10}, asStr(field(res, "stone_obs_piston"), ""));
  dr.checkBlock(name, "stone_obs_stone", w, {ox + 1, oy, oz + 10}, asStr(field(res, "stone_obs_stone"), ""));
}

void runSlimeHoneyChains(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "slime_honey_block_chains";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz}, defaultState("sticky_piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz}, defaultState("slime_block"), 3);
  w.setBlock({ox + 1, oy + 1, oz}, defaultState("slime_block"), 3);
  w.setBlock({ox + 1, oy + 2, oz}, defaultState("gold_block"), 3);
  w.setBlock({ox + 1, oy, oz + 1}, defaultState("honey_block"), 3);
  w.setBlock({ox + 1, oy + 1, oz + 1}, defaultState("iron_block"), 3);

  w.setBlock({ox, oy, oz + 5}, defaultState("sticky_piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz + 5}, defaultState("honey_block"), 3);
  w.setBlock({ox + 1, oy + 1, oz + 5}, defaultState("emerald_block"), 3);

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 5}, defaultState("redstone_block"), 3);
  step(w, 5);

  const auto &ext = asObj(field(sc, "extended"), "extended");
  dr.checkBlock(name, "ext.slime0_x2", w, {ox + 2, oy, oz}, asStr(field(ext, "slime0_x2"), ""));
  dr.checkBlock(name, "ext.slime1_x2", w, {ox + 2, oy + 1, oz}, asStr(field(ext, "slime1_x2"), ""));
  dr.checkBlock(name, "ext.gold_x2", w, {ox + 2, oy + 2, oz}, asStr(field(ext, "gold_x2"), ""));
  dr.checkBlock(name, "ext.adj_honey_x1", w, {ox + 1, oy, oz + 1}, asStr(field(ext, "adj_honey_x1"), ""));
  dr.checkBlock(name, "ext.adj_honey_x2", w, {ox + 2, oy, oz + 1}, asStr(field(ext, "adj_honey_x2"), ""));
  dr.checkBlock(name, "ext.adj_iron_x1", w, {ox + 1, oy + 1, oz + 1}, asStr(field(ext, "adj_iron_x1"), ""));
  dr.checkBlock(name, "ext.adj_iron_x2", w, {ox + 2, oy + 1, oz + 1}, asStr(field(ext, "adj_iron_x2"), ""));
  dr.checkBlock(name, "ext.honey_chain_x2", w, {ox + 2, oy, oz + 5}, asStr(field(ext, "honey_chain_x2"), ""));
  dr.checkBlock(name, "ext.emerald_x2", w, {ox + 2, oy + 1, oz + 5}, asStr(field(ext, "emerald_x2"), ""));

  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  w.setBlock({ox - 1, oy, oz + 5}, airState(), 3);
  step(w, 5);

  const auto &ret = asObj(field(sc, "retracted"), "retracted");
  dr.checkBlock(name, "ret.slime0_x1", w, {ox + 1, oy, oz}, asStr(field(ret, "slime0_x1"), ""));
  dr.checkBlock(name, "ret.slime1_x1", w, {ox + 1, oy + 1, oz}, asStr(field(ret, "slime1_x1"), ""));
  dr.checkBlock(name, "ret.gold_x1", w, {ox + 1, oy + 2, oz}, asStr(field(ret, "gold_x1"), ""));
  dr.checkBlock(name, "ret.gold_x2", w, {ox + 2, oy + 2, oz}, asStr(field(ret, "gold_x2"), ""));
  dr.checkBlock(name, "ret.adj_honey_x1", w, {ox + 1, oy, oz + 1}, asStr(field(ret, "adj_honey_x1"), ""));
  dr.checkBlock(name, "ret.honey_chain_x1", w, {ox + 1, oy, oz + 5}, asStr(field(ret, "honey_chain_x1"), ""));
  dr.checkBlock(name, "ret.emerald_x1", w, {ox + 1, oy + 1, oz + 5}, asStr(field(ret, "emerald_x1"), ""));
  dr.checkBlock(name, "ret.emerald_x2", w, {ox + 2, oy + 1, oz + 5}, asStr(field(ret, "emerald_x2"), ""));
}

void runQcPistonBud(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "quasi_connectivity_piston_bud";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz}, defaultState("piston").with("facing", "east"), 3);
  w.setBlock({ox + 1, oy, oz}, defaultState("stone"), 3);
  w.setBlock({ox, oy + 2, oz}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &b1 = asObj(field(sc, "before_bud"), "before_bud");
  dr.checkBlock(name, "before_bud.piston", w, {ox, oy, oz}, asStr(field(b1, "piston"), ""));
  dr.checkBlock(name, "before_bud.stone_x1", w, {ox + 1, oy, oz}, asStr(field(b1, "stone_x1"), ""));

  w.setBlock({ox, oy, oz + 1}, defaultState("stone"), 3);
  step(w, 4);
  const auto &b2 = asObj(field(sc, "after_bud_extend"), "after_bud_extend");
  dr.checkBlock(name, "after_bud_extend.piston", w, {ox, oy, oz}, asStr(field(b2, "piston"), ""));
  dr.checkBlock(name, "after_bud_extend.pos1", w, {ox + 1, oy, oz}, asStr(field(b2, "pos1"), ""));
  dr.checkBlock(name, "after_bud_extend.pos2", w, {ox + 2, oy, oz}, asStr(field(b2, "pos2"), ""));

  w.setBlock({ox, oy + 2, oz}, airState(), 3);
  step(w, 4);
  const auto &b3 = asObj(field(sc, "before_retract_bud"), "before_retract_bud");
  dr.checkBlock(name, "before_retract_bud.piston", w, {ox, oy, oz}, asStr(field(b3, "piston"), ""));

  w.setBlock({ox, oy, oz + 1}, airState(), 3);
  step(w, 4);
  const auto &b4 = asObj(field(sc, "after_retract_bud"), "after_retract_bud");
  dr.checkBlock(name, "after_retract_bud.piston", w, {ox, oy, oz}, asStr(field(b4, "piston"), ""));
  dr.checkBlock(name, "after_retract_bud.pos1", w, {ox + 1, oy, oz}, asStr(field(b4, "pos1"), ""));
}

void runQcDropperDispenserBud(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "quasi_connectivity_dropper_dispenser_bud";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 1, oy - 1, oz - 1, ox + 5, oz + 7);

  w.setBlock({ox, oy, oz}, defaultState("dropper").with("facing", "east"), 3);
  auto dropBe = dispenserEntityAt(w, {ox, oy, oz});
  dropBe->setItem(0, itemStack("stone", 2));
  dropBe->setChanged(w);
  w.setBlock({ox + 1, oy, oz}, defaultState("chest").with("facing", "north"), 3);

  w.setBlock({ox, oy, oz + 4}, defaultState("dispenser").with("facing", "east"), 3);
  auto dispBe = dispenserEntityAt(w, {ox, oy, oz + 4});
  dispBe->setItem(0, itemStack("water_bucket", 1));
  dispBe->setChanged(w);
  w.setBlock({ox + 2, oy, oz + 4}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz + 3}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz + 5}, defaultState("smooth_stone"), 3);

  w.setBlock({ox, oy + 2, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox, oy + 2, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 6);

  auto checkStage = [&](const std::string &stageKey) {
    const auto &st = asObj(field(sc, stageKey), stageKey.c_str());
    const auto &blks = asObj(field(st, "blocks"), "blocks");
    dr.checkBlock(name, stageKey + ".dropper", w, {ox, oy, oz}, asStr(field(blks, "dropper"), ""));
    dr.checkBlock(name, stageKey + ".dispenser", w, {ox, oy, oz + 4}, asStr(field(blks, "dispenser"), ""));
    dr.checkBlock(name, stageKey + ".basin", w, {ox + 1, oy, oz + 4}, asStr(field(blks, "basin"), ""));
    dr.checkItems(name, stageKey + ".chest", w, {ox + 1, oy, oz}, field(st, "chest_items"));
  };
  checkStage("before_bud");

  w.setBlock({ox, oy, oz + 1}, defaultState("stone"), 3);
  w.setBlock({ox, oy, oz + 5}, defaultState("stone"), 3);
  step(w, 3);
  checkStage("after_bud_t3");

  step(w, 1);
  checkStage("after_bud_t4");
  const auto &t4 = asObj(field(sc, "after_bud_t4"), "after_bud_t4");
  dr.checkItems(name, "after_bud_t4.dropper_items", w, {ox, oy, oz}, field(t4, "dropper_items"));
  dr.checkItems(name, "after_bud_t4.dispenser_items", w, {ox, oy, oz + 4}, field(t4, "dispenser_items"));
}

void runObserverChainAndFacing(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "observer_chain_and_facing";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  for (int i = 0; i < 4; ++i)
    w.setBlock({ox + i, oy, oz},
               defaultState("observer").with("facing", "west").with("powered", "false"),
               3);
  step(w, 16);
  w.setBlock({ox - 1, oy, oz}, defaultState("stone"), 3);

  const auto &chain = asArr(field(sc, "chain_4"), "chain_4");
  for (const auto &entry : chain) {
    const auto &o = asObj(entry, "chain_entry");
    int t = asInt(field(o, "t"), "t");
    step(w, 1);
    const auto &expPow = asArr(field(o, "powered"), "powered");
    for (int i = 0; i < 4; ++i) {
      int act = (w.getBlock({ox + i, oy, oz}).getView("powered") == "true") ? 1 : 0;
      dr.checkInt(name, "chain_4.t" + std::to_string(t) + ".o" + std::to_string(i),
                  asInt(expPow[i], "p"), act);
    }
  }

  // Sub-case B: captured via `/setblock` (BlockInput.place runs
  // Block.updateFromNeighbourShapes before setBlock, scheduling both observers
  // at t=2 and flipping their subTickOrder at t=4).
  command::Dispatcher dispatcher;
  command::registerSetBlockCommand(dispatcher);
  command::Context cmdCtx;
  cmdCtx.world = &w;
  cmdCtx.dispatcher = &dispatcher;
  command::Source cmdSrc;
  cmdSrc.permissionLevel = 4;
  cmdSrc.name = "Server";
  cmdSrc.world = &w;
  auto runSetBlock = [&](int x, int y, int z, const char *spec) {
    cmdSrc.messages.clear();
    cmdSrc.hadFailure = false;
    const std::string cmd = "setblock " + std::to_string(x) + " " +
                            std::to_string(y) + " " + std::to_string(z) + " " +
                            spec;
    dispatcher.run(cmd, cmdSrc, cmdCtx);
  };
  runSetBlock(ox, oy, oz + 4, "minecraft:observer[facing=east,powered=false]");
  runSetBlock(ox + 1, oy, oz + 4, "minecraft:observer[facing=west,powered=false]");
  const auto &pair = asArr(field(sc, "facing_pair"), "facing_pair");
  for (const auto &entry : pair) {
    const auto &o = asObj(entry, "pair_entry");
    int t = asInt(field(o, "t"), "t");
    step(w, 1);
    int a = (w.getBlock({ox, oy, oz + 4}).getView("powered") == "true") ? 1 : 0;
    int b = (w.getBlock({ox + 1, oy, oz + 4}).getView("powered") == "true") ? 1 : 0;
    dr.checkInt(name, "facing_pair.t" + std::to_string(t) + ".a", asInt(field(o, "a"), "a"), a);
    dr.checkInt(name, "facing_pair.t" + std::to_string(t) + ".b", asInt(field(o, "b"), "b"), b);
  }
}

void runDustAndDiagonalCut(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "dust_and_diagonal_cut";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 2, oy - 1, oz - 1, ox + 17, oz + 6);

  for (int i = 0; i < 16; ++i)
    w.setBlock({ox + i, oy, oz}, wireEW(), 3);
  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  const auto &decay = asArr(field(sc, "decay_16"), "decay_16");
  for (int i = 0; i < 16; ++i)
    dr.checkInt(name, "decay_16.w" + std::to_string(i), asInt(decay[i], "p"),
                wirePower(w, {ox + i, oy, oz}));

  w.setBlock({ox + 1, oy, oz + 4}, defaultState("stone"), 3);
  w.setBlock({ox, oy, oz + 4},
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("east", "up")
                 .with("west", "side")
                 .with("north", "none")
                 .with("south", "none"),
             3);
  w.setBlock({ox + 1, oy + 1, oz + 4}, wireEW(), 3);
  w.setBlock({ox - 1, oy, oz + 4}, defaultState("redstone_block"), 3);
  dr.checkInt(name, "diagonal_open", asInt(field(sc, "diagonal_open"), ""),
              wirePower(w, {ox + 1, oy + 1, oz + 4}));

  w.setBlock({ox, oy + 1, oz + 4}, defaultState("stone"), 3);
  dr.checkInt(name, "diagonal_cut_stone", asInt(field(sc, "diagonal_cut_stone"), ""),
              wirePower(w, {ox + 1, oy + 1, oz + 4}));

  w.setBlock({ox, oy + 1, oz + 4}, defaultState("glass"), 3);
  dr.checkInt(name, "diagonal_glass", asInt(field(sc, "diagonal_glass"), ""),
              wirePower(w, {ox + 1, oy + 1, oz + 4}));
}

void runRepeaterTimingAndLock(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "repeater_timing_and_lock";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 2, oy - 1, oz - 3, ox + 8, oz + 5);

  w.setBlock({ox + 1, oy, oz},
             Blocks::REPEATER.defaultState()
                 .with("facing", "west")
                 .with("delay", "3")
                 .with("locked", "false")
                 .with("powered", "false"),
             3);
  w.setBlock({ox, oy, oz}, defaultState("redstone_block"), 3);

  const auto &pulse = asArr(field(sc, "pulse_delay3_ticks"), "pulse_delay3_ticks");
  for (const auto &entry : pulse) {
    const auto &o = asObj(entry, "pulse_entry");
    int t = asInt(field(o, "t"), "t");
    step(w, 1);
    if (t == 2)
      w.setBlock({ox, oy, oz}, airState(), 3);
    int act = (w.getBlock({ox + 1, oy, oz}).getView("powered") == "true") ? 1 : 0;
    dr.checkInt(name, "pulse_delay3.t" + std::to_string(t),
                asInt(field(o, "powered"), "powered"), act);
  }

  // Locking: place side repeater FIRST, then redstone_block
  w.setBlock({ox + 1, oy, oz - 1},
             Blocks::REPEATER.defaultState()
                 .with("facing", "north")
                 .with("delay", "1")
                 .with("locked", "false")
                 .with("powered", "false"),
             3);
  w.setBlock({ox + 1, oy, oz - 2}, defaultState("redstone_block"), 3);
  step(w, 3);
  w.setBlock({ox, oy, oz}, defaultState("redstone_block"), 3);
  step(w, 10);
  dr.checkBlock(name, "lock_while_off", w, {ox + 1, oy, oz},
                asStr(field(sc, "lock_while_off"), ""));

  w.setBlock({ox + 1, oy, oz - 2}, airState(), 3);
  step(w, 10);
  dr.checkBlock(name, "unlocked_turns_on", w, {ox + 1, oy, oz},
                asStr(field(sc, "unlocked_turns_on"), ""));

  w.setBlock({ox + 1, oy, oz - 2}, defaultState("redstone_block"), 3);
  step(w, 3);
  w.setBlock({ox, oy, oz}, airState(), 3);
  step(w, 10);
  dr.checkBlock(name, "lock_while_on_holds", w, {ox + 1, oy, oz},
                asStr(field(sc, "lock_while_on_holds"), ""));

  w.setBlock({ox + 1, oy, oz - 2}, airState(), 3);
  w.setBlock({ox + 1, oy, oz + 1}, wireNS(), 3);
  w.setBlock({ox + 1, oy, oz + 2}, defaultState("redstone_block"), 3);
  step(w, 4);
  dr.checkBlock(name, "side_wire_does_not_lock", w, {ox + 1, oy, oz},
                asStr(field(sc, "side_wire_does_not_lock"), ""));
}

// ---------------------------------------------------------------------------
// Scenarios 10 - 17
// ---------------------------------------------------------------------------

void runComparatorModesAndFullness(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "comparator_modes_and_fullness";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 7, oy - 1, oz - 2, ox + 12, oz + 16);

  w.setBlock({ox, oy, oz}, defaultState("chest").with("facing", "north"), 3);
  w.setBlock({ox + 1, oy, oz},
             Blocks::COMPARATOR.defaultState()
                 .with("facing", "west")
                 .with("mode", "compare")
                 .with("powered", "false"),
             3);
  w.setBlock({ox + 2, oy, oz}, wireEW(), 3);
  step(w, 3);

  auto chest = chestEntityAt(w, {ox, oy, oz});
  auto clearChest = [&]() {
    for (int s = 0; s < chest->containerSize(); ++s)
      chest->setItem(s, ItemStack{});
  };
  const auto &fullness = asObj(field(sc, "container_fullness"), "container_fullness");
  auto measureChest = [&](const std::string &label) {
    chest->setChanged(w);
    step(w, 4);
    dr.checkInt(name, "fullness." + label, asInt(field(fullness, label), ""),
                w.comparatorOutput({ox + 1, oy, oz}));
  };

  clearChest();
  measureChest("empty_0");

  clearChest();
  chest->setItem(0, itemStack("stone", 1));
  measureChest("stone_1");

  clearChest();
  chest->setItem(0, itemStack("stone", 64));
  chest->setItem(1, itemStack("stone", 60));
  measureChest("stone_124");

  clearChest();
  for (int s = 0; s < 13; ++s)
    chest->setItem(s, itemStack("stone", 64));
  chest->setItem(13, itemStack("stone", 32));
  measureChest("stone_half_864");

  clearChest();
  for (int s = 0; s < 27; ++s)
    chest->setItem(s, itemStack("stone", 64));
  measureChest("stone_full_1728");

  clearChest();
  chest->setItem(0, itemStack("wooden_shovel", 1));
  measureChest("shovel_1");

  clearChest();
  chest->setItem(0, itemStack("wooden_shovel", 1));
  chest->setItem(1, itemStack("wooden_shovel", 1));
  measureChest("shovel_2");

  // Compare vs Subtract & 2gt delay
  for (int i = 1; i <= 6; ++i)
    w.setBlock({ox - 6 + i, oy, oz + 4}, wireEW(), 3);
  w.setBlock({ox - 6, oy, oz + 4}, defaultState("redstone_block"), 3);
  w.setBlock({ox + 1, oy, oz + 4},
             Blocks::COMPARATOR.defaultState()
                 .with("facing", "west")
                 .with("mode", "compare")
                 .with("powered", "false"),
             3);
  w.setBlock({ox + 2, oy, oz + 4}, wireEW(), 3);
  const auto &delay = asArr(field(sc, "delay_ticks"), "delay_ticks");
  for (const auto &entry : delay) {
    const auto &o = asObj(entry, "delay_entry");
    int t = asInt(field(o, "t"), "t");
    step(w, 1);
    dr.checkInt(name, "delay.t" + std::to_string(t),
                asInt(field(o, "out_power"), "out_power"),
                wirePower(w, {ox + 2, oy, oz + 4}));
  }

  // Side wire strength 6
  for (int i = 0; i < 10; ++i)
    w.setBlock({ox + 1, oy, oz + 5 + i}, wireNS(), 3);
  w.setBlock({ox + 1, oy, oz + 15}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &c10_6 = asObj(field(sc, "compare_10_vs_6"), "compare_10_vs_6");
  dr.checkInt(name, "compare_10_vs_6.rear", asInt(field(c10_6, "rear"), ""),
              wirePower(w, {ox, oy, oz + 4}));
  dr.checkInt(name, "compare_10_vs_6.side", asInt(field(c10_6, "side"), ""),
              wirePower(w, {ox + 1, oy, oz + 5}));
  dr.checkInt(name, "compare_10_vs_6.out", asInt(field(c10_6, "out"), ""),
              wirePower(w, {ox + 2, oy, oz + 4}));
  dr.checkInt(name, "compare_10_vs_6.signal", asInt(field(c10_6, "signal"), ""),
              w.comparatorOutput({ox + 1, oy, oz + 4}));

  // Subtract mode 10 - 6 = 4
  w.setBlock({ox + 1, oy, oz + 4}, airState(), 3);
  w.setBlock({ox - 6, oy, oz + 4}, airState(), 3);
  w.setBlock({ox + 1, oy, oz + 4},
             Blocks::COMPARATOR.defaultState()
                 .with("facing", "west")
                 .with("mode", "subtract")
                 .with("powered", "false"),
             3);
  w.setBlock({ox - 6, oy, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &s10_6 = asObj(field(sc, "subtract_10_vs_6"), "subtract_10_vs_6");
  dr.checkInt(name, "subtract_10_vs_6.out", asInt(field(s10_6, "out"), ""),
              wirePower(w, {ox + 2, oy, oz + 4}));
  dr.checkInt(name, "subtract_10_vs_6.signal", asInt(field(s10_6, "signal"), ""),
              w.comparatorOutput({ox + 1, oy, oz + 4}));

  // Raise side to 12
  w.setBlock({ox + 1, oy, oz + 9}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &s10_12 = asObj(field(sc, "subtract_10_vs_12"), "subtract_10_vs_12");
  dr.checkInt(name, "subtract_10_vs_12.side", asInt(field(s10_12, "side"), ""),
              wirePower(w, {ox + 1, oy, oz + 5}));
  dr.checkInt(name, "subtract_10_vs_12.out", asInt(field(s10_12, "out"), ""),
              wirePower(w, {ox + 2, oy, oz + 4}));
  dr.checkInt(name, "subtract_10_vs_12.signal", asInt(field(s10_12, "signal"), ""),
              w.comparatorOutput({ox + 1, oy, oz + 4}));

  // Compare mode 10 vs 12 -> 0
  w.setBlock({ox + 1, oy, oz + 4}, airState(), 3);
  w.setBlock({ox - 6, oy, oz + 4}, airState(), 3);
  w.setBlock({ox + 1, oy, oz + 4},
             Blocks::COMPARATOR.defaultState()
                 .with("facing", "west")
                 .with("mode", "compare")
                 .with("powered", "false"),
             3);
  w.setBlock({ox - 6, oy, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &c10_12 = asObj(field(sc, "compare_10_vs_12"), "compare_10_vs_12");
  dr.checkInt(name, "compare_10_vs_12.out", asInt(field(c10_12, "out"), ""),
              wirePower(w, {ox + 2, oy, oz + 4}));
  dr.checkInt(name, "compare_10_vs_12.signal", asInt(field(c10_12, "signal"), ""),
              w.comparatorOutput({ox + 1, oy, oz + 4}));
}

void runHopperPushPullCooldown(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "hopper_push_pull_cooldown";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy + 1, oz}, defaultState("chest").with("facing", "north"), 3);
  auto top = chestEntityAt(w, {ox, oy + 1, oz});
  top->setItem(0, itemStack("diamond", 5));
  top->setChanged(w);

  w.setBlock({ox + 1, oy, oz}, defaultState("chest").with("facing", "north"), 3);
  w.setBlock({ox, oy, oz},
             Blocks::HOPPER.defaultState().with("facing", "east").with("enabled", "true"),
             3);
  auto hop = hopperEntityAt(w, {ox, oy, oz});
  hop->setItem(0, itemStack("emerald", 1));
  hop->cooldownTime = 0;
  hop->setChanged(w);

  const auto &tl = asArr(field(sc, "timeline"), "timeline");
  int curT = 0;
  for (const auto &entry : tl) {
    const auto &o = asObj(entry, "tl_entry");
    int targetT = asInt(field(o, "t"), "t");
    step(w, targetT - curT);
    curT = targetT;
    const std::string pfx = "t" + std::to_string(targetT);
    dr.checkItems(name, pfx + ".top", w, {ox, oy + 1, oz}, field(o, "top"));
    dr.checkItems(name, pfx + ".hopper", w, {ox, oy, oz}, field(o, "hopper"));
    dr.checkItems(name, pfx + ".east", w, {ox + 1, oy, oz}, field(o, "east"));
  }
}

void runHopperLockedAndVerticalDouble(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "hopper_locked_and_vertical_double";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  // Sub-case A: Locked hopper
  w.setBlock({ox, oy, oz + 1}, defaultState("redstone_block"), 3);
  w.setBlock({ox, oy + 1, oz}, defaultState("chest").with("facing", "north"), 3);
  auto topA = chestEntityAt(w, {ox, oy + 1, oz});
  topA->setItem(0, itemStack("gold_ingot", 4));
  topA->setChanged(w);
  w.setBlock({ox + 1, oy, oz}, defaultState("chest").with("facing", "north"), 3);
  w.setBlock({ox, oy, oz},
             Blocks::HOPPER.defaultState().with("facing", "east").with("enabled", "false"),
             3);
  step(w, 20);
  const auto &lk = asObj(field(sc, "locked_after_20"), "locked_after_20");
  dr.checkBlock(name, "locked_after_20.hopper_state", w, {ox, oy, oz},
                asStr(field(lk, "hopper_state"), ""));
  dr.checkItems(name, "locked_after_20.top", w, {ox, oy + 1, oz}, field(lk, "top"));
  dr.checkItems(name, "locked_after_20.east", w, {ox + 1, oy, oz}, field(lk, "east"));

  w.setBlock({ox, oy, oz + 1}, airState(), 3);
  step(w, 40);
  const auto &ulk = asObj(field(sc, "unlocked_after_40"), "unlocked_after_40");
  dr.checkBlock(name, "unlocked_after_40.hopper_state", w, {ox, oy, oz},
                asStr(field(ulk, "hopper_state"), ""));
  dr.checkItems(name, "unlocked_after_40.top", w, {ox, oy + 1, oz}, field(ulk, "top"));
  dr.checkItems(name, "unlocked_after_40.hopper", w, {ox, oy, oz}, field(ulk, "hopper"));
  dr.checkItems(name, "unlocked_after_40.east", w, {ox + 1, oy, oz}, field(ulk, "east"));

  // Sub-case B: Vertical double-hopper
  w.setBlock({ox + 1, oy + 1, oz + 6}, defaultState("chest").with("facing", "north"), 3);
  w.setBlock({ox, oy - 1, oz + 6}, defaultState("chest").with("facing", "north"), 3);
  w.setBlock({ox, oy + 1, oz + 6},
             Blocks::HOPPER.defaultState().with("facing", "east").with("enabled", "true"),
             3);
  hopperEntityAt(w, {ox, oy + 1, oz + 6})->cooldownTime = 0;
  w.setBlock({ox, oy, oz + 6},
             Blocks::HOPPER.defaultState().with("facing", "down").with("enabled", "true"),
             3);
  hopperEntityAt(w, {ox, oy, oz + 6})->cooldownTime = 0;
  w.setBlock({ox, oy + 2, oz + 6}, defaultState("chest").with("facing", "north"), 3);
  auto topB = chestEntityAt(w, {ox, oy + 2, oz + 6});
  topB->setItem(0, itemStack("iron_ingot", 4));
  topB->setChanged(w);

  step(w, 50);
  const auto &vd = asObj(field(sc, "vertical_double_after_50"), "vertical_double_after_50");
  dr.checkItems(name, "vertical_double.top_chest", w, {ox, oy + 2, oz + 6}, field(vd, "top_chest"));
  dr.checkItems(name, "vertical_double.upper_hopper", w, {ox, oy + 1, oz + 6}, field(vd, "upper_hopper"));
  dr.checkItems(name, "vertical_double.lower_hopper", w, {ox, oy, oz + 6}, field(vd, "lower_hopper"));
  dr.checkItems(name, "vertical_double.side_chest", w, {ox + 1, oy + 1, oz + 6}, field(vd, "side_chest"));
  dr.checkItems(name, "vertical_double.bottom_chest", w, {ox, oy - 1, oz + 6}, field(vd, "bottom_chest"));
}

void runDispenserBuckets(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "dispenser_buckets_water_lava";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 1, oy - 1, oz - 2, ox + 4, oz + 7);

  // Water basin
  w.setBlock({ox + 2, oy, oz}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz - 1}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz + 1}, defaultState("smooth_stone"), 3);
  w.setBlock({ox, oy, oz}, defaultState("dispenser").with("facing", "east"), 3);
  auto wDisp = dispenserEntityAt(w, {ox, oy, oz});
  wDisp->setItem(0, itemStack("water_bucket", 1));
  wDisp->setChanged(w);

  // Lava basin
  w.setBlock({ox + 2, oy, oz + 4}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz + 3}, defaultState("smooth_stone"), 3);
  w.setBlock({ox + 1, oy, oz + 5}, defaultState("smooth_stone"), 3);
  w.setBlock({ox, oy, oz + 4}, defaultState("dispenser").with("facing", "east"), 3);
  auto lDisp = dispenserEntityAt(w, {ox, oy, oz + 4});
  lDisp->setItem(0, itemStack("lava_bucket", 1));
  lDisp->setChanged(w);

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &ap = asObj(field(sc, "after_place"), "after_place");
  const auto &apb = asObj(field(ap, "blocks"), "blocks");
  dr.checkBlock(name, "after_place.water_basin", w, {ox + 1, oy, oz}, asStr(field(apb, "water_basin"), ""));
  dr.checkBlock(name, "after_place.lava_basin", w, {ox + 1, oy, oz + 4}, asStr(field(apb, "lava_basin"), ""));
  dr.checkItems(name, "after_place.water_disp", w, {ox, oy, oz}, field(ap, "water_disp"));
  dr.checkItems(name, "after_place.lava_disp", w, {ox, oy, oz + 4}, field(ap, "lava_disp"));

  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  w.setBlock({ox - 1, oy, oz + 4}, airState(), 3);
  step(w, 1);
  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 4}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &pu = asObj(field(sc, "after_pickup"), "after_pickup");
  const auto &pub = asObj(field(pu, "blocks"), "blocks");
  dr.checkBlock(name, "after_pickup.water_basin", w, {ox + 1, oy, oz}, asStr(field(pub, "water_basin"), ""));
  dr.checkBlock(name, "after_pickup.lava_basin", w, {ox + 1, oy, oz + 4}, asStr(field(pub, "lava_basin"), ""));
  dr.checkItems(name, "after_pickup.water_disp", w, {ox, oy, oz}, field(pu, "water_disp"));
  dr.checkItems(name, "after_pickup.lava_disp", w, {ox, oy, oz + 4}, field(pu, "lava_disp"));
}

void runDispenserFlintTntBonemeal(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "dispenser_flint_tnt_bonemeal";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 2, oy - 1, oz - 1, ox + 5, oz + 12);

  // A: Flint & steel -> fire
  w.setBlock({ox, oy, oz}, defaultState("dispenser").with("facing", "east"), 3);
  dispenserEntityAt(w, {ox, oy, oz})->setItem(0, itemStack("flint_and_steel", 1));
  dispenserEntityAt(w, {ox, oy, oz})->setChanged(w);

  // B: Flint & steel -> ignite TNT block
  w.setBlock({ox, oy, oz + 3}, defaultState("dispenser").with("facing", "east"), 3);
  dispenserEntityAt(w, {ox, oy, oz + 3})->setItem(0, itemStack("flint_and_steel", 1));
  dispenserEntityAt(w, {ox, oy, oz + 3})->setChanged(w);
  w.setBlock({ox + 1, oy, oz + 3}, defaultState("tnt"), 3);

  // C: TNT item -> primed TNT
  w.setBlock({ox, oy, oz + 6}, defaultState("dispenser").with("facing", "east"), 3);
  dispenserEntityAt(w, {ox, oy, oz + 6})->setItem(0, itemStack("tnt", 1));
  dispenserEntityAt(w, {ox, oy, oz + 6})->setChanged(w);

  // D: Bone meal -> wheat[age=5]
  w.setBlock({ox + 1, oy - 1, oz + 9}, defaultState("farmland").with("moisture", "7"), 3);
  w.setBlock({ox + 1, oy, oz + 9}, defaultState("wheat").with("age", "5"), 3);
  w.setBlock({ox, oy, oz + 9}, defaultState("dispenser").with("facing", "east"), 3);
  dispenserEntityAt(w, {ox, oy, oz + 9})->setItem(0, itemStack("bone_meal", 3));
  dispenserEntityAt(w, {ox, oy, oz + 9})->setChanged(w);

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 3}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 6}, defaultState("redstone_block"), 3);
  w.setBlock({ox - 1, oy, oz + 9}, defaultState("redstone_block"), 3);
  step(w, 4);

  const auto &p1 = asObj(field(sc, "pulse1"), "pulse1");
  const auto &p1b = asObj(field(p1, "blocks"), "blocks");
  dr.checkBlock(name, "pulse1.fire_target", w, {ox + 1, oy, oz}, asStr(field(p1b, "fire_target"), ""));
  dr.checkBlock(name, "pulse1.tnt_block_target", w, {ox + 1, oy, oz + 3}, asStr(field(p1b, "tnt_block_target"), ""));
  dr.checkBlock(name, "pulse1.wheat", w, {ox + 1, oy, oz + 9}, asStr(field(p1b, "wheat"), ""));
  dr.checkItems(name, "pulse1.flint_fire_items", w, {ox, oy, oz}, field(p1, "flint_fire_items"));
  dr.checkItems(name, "pulse1.flint_tnt_items", w, {ox, oy, oz + 3}, field(p1, "flint_tnt_items"));
  dr.checkItems(name, "pulse1.tnt_item_disp", w, {ox, oy, oz + 6}, field(p1, "tnt_item_disp"));
  dr.checkItems(name, "pulse1.bonemeal_disp", w, {ox, oy, oz + 9}, field(p1, "bonemeal_disp"));
  dr.checkInt(name, "pulse1.flint_primed_tnt_count",
              asInt(field(p1, "flint_primed_tnt_count"), ""),
              countEntitiesNear(w, {ox + 1.5, oy + 0.5, oz + 3.5}, 2.5, "minecraft:tnt"));
  dr.checkInt(name, "pulse1.item_primed_tnt_count",
              asInt(field(p1, "item_primed_tnt_count"), ""),
              countEntitiesNear(w, {ox + 1.5, oy + 0.5, oz + 6.5}, 2.5, "minecraft:tnt"));

  // Second bone meal pulse on max-age wheat
  w.setBlock({ox - 1, oy, oz + 9}, airState(), 3);
  step(w, 1);
  w.setBlock({ox - 1, oy, oz + 9}, defaultState("redstone_block"), 3);
  step(w, 4);
  const auto &p2 = asObj(field(sc, "bonemeal_max_age_pulse2"), "bonemeal_max_age_pulse2");
  dr.checkBlock(name, "pulse2.wheat", w, {ox + 1, oy, oz + 9}, asStr(field(p2, "wheat"), ""));
  dr.checkItems(name, "pulse2.bonemeal_disp", w, {ox, oy, oz + 9}, field(p2, "bonemeal_disp"));
}

void runCopperBulbToggle(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "copper_bulb_toggle_and_comparator";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);
  buildFloor(w, ox - 2, oy - 1, oz - 1, ox + 5, oz + 1);

  w.setBlock({ox, oy, oz},
             defaultState("copper_bulb").with("lit", "false").with("powered", "false"),
             3);
  w.setBlock({ox + 1, oy, oz},
             Blocks::COMPARATOR.defaultState()
                 .with("facing", "west")
                 .with("mode", "compare")
                 .with("powered", "false"),
             3);
  w.setBlock({ox + 2, oy, oz}, wireEW(), 3);

  auto checkStage = [&](const std::string &stageKey) {
    const auto &st = asObj(field(sc, stageKey), stageKey.c_str());
    dr.checkBlock(name, stageKey + ".bulb", w, {ox, oy, oz}, asStr(field(st, "bulb"), ""));
    dr.checkInt(name, stageKey + ".comp_signal", asInt(field(st, "comp_signal"), ""),
                w.comparatorOutput({ox + 1, oy, oz}));
    dr.checkInt(name, stageKey + ".dust_power", asInt(field(st, "dust_power"), ""),
                wirePower(w, {ox + 2, oy, oz}));
  };

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  dr.checkBlock(name, "rise1_t0", w, {ox, oy, oz}, asStr(field(sc, "rise1_t0"), ""));
  step(w, 3);
  checkStage("rise1_t3");

  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  step(w, 3);
  checkStage("fall1_t3");

  w.setBlock({ox - 1, oy, oz}, defaultState("redstone_block"), 3);
  step(w, 3);
  checkStage("rise2_t3");

  w.setBlock({ox - 1, oy, oz}, airState(), 3);
  step(w, 3);
  checkStage("fall2_t3");
}

void runRedstoneTorchBurnout(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "redstone_torch_burnout";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox, oy, oz + 1}, defaultState("stone"), 3);
  w.setBlock({ox, oy + 1, oz}, defaultState("stone"), 3);
  w.setBlock({ox, oy, oz},
             Blocks::REDSTONE_WALL_TORCH.defaultState()
                 .with("facing", "north")
                 .with("lit", "true"),
             3);
  w.setBlock({ox, oy + 1, oz + 1},
             Blocks::REDSTONE_WIRE.defaultState()
                 .with("north", "side")
                 .with("south", "side")
                 .with("east", "side")
                 .with("west", "side"),
             3);

  const auto &ticks = asArr(field(sc, "ticks"), "ticks");
  for (const auto &entry : ticks) {
    const auto &o = asObj(entry, "tick_entry");
    int t = asInt(field(o, "t"), "t");
    step(w, 1);
    int act = (w.getBlock({ox, oy, oz}).getView("lit") == "true") ? 1 : 0;
    dr.checkInt(name, "t" + std::to_string(t), asInt(field(o, "lit"), "lit"), act);
  }
}

void runBlockUpdateOrderPistons(DiffRunner &dr, const picojson::object &sc) {
  const std::string name = "block_update_order_pistons";
  const auto &orig = asArr(field(sc, "origin"), "origin");
  int ox = asInt(orig[0], "ox"), oy = asInt(orig[1], "oy"),
      oz = asInt(orig[2], "oz");
  World w;
  initWorld(w, ox, oz);

  w.setBlock({ox - 1, oy, oz}, defaultState("piston").with("facing", "south"), 3);
  w.setBlock({ox, oy, oz + 1}, defaultState("piston").with("facing", "west"), 3);

  w.setBlock({ox + 7, oy, oz}, defaultState("piston").with("facing", "north"), 3);
  w.setBlock({ox + 6, oy, oz - 1}, defaultState("piston").with("facing", "east"), 3);

  w.setBlock({ox + 12, oy - 1, oz}, defaultState("piston").with("facing", "north"), 3);
  w.setBlock({ox + 12, oy, oz - 1}, defaultState("piston").with("facing", "down"), 3);

  w.setBlock({ox, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox + 6, oy, oz}, defaultState("redstone_block"), 3);
  w.setBlock({ox + 12, oy, oz}, defaultState("redstone_block"), 3);
  step(w, 5);

  const auto &res = asObj(field(sc, "result"), "result");
  dr.checkBlock(name, "pair1_west", w, {ox - 1, oy, oz}, asStr(field(res, "pair1_west"), ""));
  dr.checkBlock(name, "pair1_south", w, {ox, oy, oz + 1}, asStr(field(res, "pair1_south"), ""));
  dr.checkBlock(name, "pair2_east", w, {ox + 7, oy, oz}, asStr(field(res, "pair2_east"), ""));
  dr.checkBlock(name, "pair2_north", w, {ox + 6, oy, oz - 1}, asStr(field(res, "pair2_north"), ""));
  dr.checkBlock(name, "pair3_down", w, {ox + 12, oy - 1, oz}, asStr(field(res, "pair3_down"), ""));
  dr.checkBlock(name, "pair3_north", w, {ox + 12, oy, oz - 1}, asStr(field(res, "pair3_north"), ""));
}

} // namespace

int main(int argc, char **argv) {
  const std::string goldenPath =
      (argc > 1) ? std::string(argv[1])
                 : std::string("validation/vanilla26_1/golden_redstone_26_1.json");
  std::ifstream in(goldenPath);
  if (!in) {
    std::cerr << "Failed to open golden oracle JSON: " << goldenPath << "\n";
    return 2;
  }
  picojson::value rootVal;
  std::string parseErr = picojson::parse(rootVal, in);
  if (!parseErr.empty()) {
    std::cerr << "JSON parse error: " << parseErr << "\n";
    return 2;
  }

  const auto &root = asObj(rootVal, "root");
  const std::string version = asStr(field(root, "version"), "version");
  if (version != "26.1") {
    std::cerr << "Unexpected golden version: " << version << "\n";
    return 2;
  }
  const auto &scenarios = asObj(field(root, "scenarios"), "scenarios");

  DiffRunner dr;
  runStickyPistonSpitRegrab(dr, asObj(field(scenarios, "sticky_piston_1tick_spit_regrab"), "s1"));
  runPistonPushLimit(dr, asObj(field(scenarios, "piston_push_limit_12_vs_13"), "s2"));
  runPistonImmovable(dr, asObj(field(scenarios, "piston_immovable_blocks"), "s3"));
  runSlimeHoneyChains(dr, asObj(field(scenarios, "slime_honey_block_chains"), "s4"));
  runQcPistonBud(dr, asObj(field(scenarios, "quasi_connectivity_piston_bud"), "s5"));
  runQcDropperDispenserBud(dr, asObj(field(scenarios, "quasi_connectivity_dropper_dispenser_bud"), "s6"));
  runObserverChainAndFacing(dr, asObj(field(scenarios, "observer_chain_and_facing"), "s7"));
  runDustAndDiagonalCut(dr, asObj(field(scenarios, "dust_and_diagonal_cut"), "s8"));
  runRepeaterTimingAndLock(dr, asObj(field(scenarios, "repeater_timing_and_lock"), "s9"));
  runComparatorModesAndFullness(dr, asObj(field(scenarios, "comparator_modes_and_fullness"), "s10"));
  runHopperPushPullCooldown(dr, asObj(field(scenarios, "hopper_push_pull_cooldown"), "s11"));
  runHopperLockedAndVerticalDouble(dr, asObj(field(scenarios, "hopper_locked_and_vertical_double"), "s12"));
  runDispenserBuckets(dr, asObj(field(scenarios, "dispenser_buckets_water_lava"), "s13"));
  runDispenserFlintTntBonemeal(dr, asObj(field(scenarios, "dispenser_flint_tnt_bonemeal"), "s14"));
  runCopperBulbToggle(dr, asObj(field(scenarios, "copper_bulb_toggle_and_comparator"), "s15"));
  runRedstoneTorchBurnout(dr, asObj(field(scenarios, "redstone_torch_burnout"), "s16"));
  runBlockUpdateOrderPistons(dr, asObj(field(scenarios, "block_update_order_pistons"), "s17"));

  std::cout << "vanilla26_1_diff_redstone_tests summary: scenarios=17"
            << " passed=" << dr.passed
            << " known_diffs=" << dr.knownDiffs
            << " unexpected_fails=" << dr.unexpectedFails << "\n";
  return (dr.unexpectedFails == 0) ? 0 : 1;
}
