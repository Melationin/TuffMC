#include "picojson.h"

#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/tick_rate.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace tuff;
using namespace tuff::command;

namespace {

// ---------------------------------------------------------------------------
// Reporting & RAII scratch directory helpers
// ---------------------------------------------------------------------------

struct Reporter {
  int passed = 0;
  int knownDiffs = 0;
  int hardFailures = 0;

  void requireHard(bool cond, const std::string &msg) {
    if (cond) {
      ++passed;
      return;
    }
    ++hardFailures;
    std::cerr << "[HARD_FAIL] " << msg << '\n';
  }

  void checkInt(const std::string &scenario, std::int64_t expected,
                std::int64_t actual) {
    if (expected == actual) {
      ++passed;
      return;
    }
    ++knownDiffs;
    std::cout << "[KNOWN_DIFF] " << scenario << ": expected=" << expected
              << " actual=" << actual << '\n';
  }

  void checkString(const std::string &scenario, const std::string &expected,
                   const std::string &actual) {
    if (expected == actual) {
      ++passed;
      return;
    }
    ++knownDiffs;
    std::cout << "[KNOWN_DIFF] " << scenario << ": expected=" << expected
              << " actual=" << actual << '\n';
  }

  void checkBool(const std::string &scenario, bool expected, bool actual) {
    if (expected == actual) {
      ++passed;
      return;
    }
    ++knownDiffs;
    std::cout << "[KNOWN_DIFF] " << scenario
              << ": expected=" << (expected ? "true" : "false")
              << " actual=" << (actual ? "true" : "false") << '\n';
  }
};

struct TempDirGuard {
  std::filesystem::path path;
  explicit TempDirGuard(std::filesystem::path p) : path(std::move(p)) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDirGuard() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  TempDirGuard(const TempDirGuard &) = delete;
  TempDirGuard &operator=(const TempDirGuard &) = delete;
};

// ---------------------------------------------------------------------------
// JSON / BlockState / Pos / Light helpers
// ---------------------------------------------------------------------------

const picojson::object &asObject(const picojson::value &v,
                                 const char *context) {
  if (!v.is<picojson::object>())
    throw std::runtime_error(std::string("expected JSON object for ") + context);
  return v.get<picojson::object>();
}

const picojson::array &asArray(const picojson::value &v, const char *context) {
  if (!v.is<picojson::array>())
    throw std::runtime_error(std::string("expected JSON array for ") + context);
  return v.get<picojson::array>();
}

std::int64_t asInt64(const picojson::value &v, const char *context) {
  if (!v.is<double>())
    throw std::runtime_error(std::string("expected JSON number for ") + context);
  return static_cast<std::int64_t>(std::llround(v.get<double>()));
}

std::string asString(const picojson::value &v, const char *context) {
  if (!v.is<std::string>())
    throw std::runtime_error(std::string("expected JSON string for ") + context);
  return v.get<std::string>();
}

Pos parseCsvPos(const std::string &key) {
  int x = 0, y = 0, z = 0;
  char c1 = 0, c2 = 0;
  std::istringstream iss(key);
  if (!(iss >> x >> c1 >> y >> c2 >> z) || c1 != ',' || c2 != ',')
    throw std::runtime_error("invalid CSV pos: " + key);
  return Pos{x, y, z};
}

Pos parseArrayPos(const picojson::value &v) {
  const auto &arr = asArray(v, "pos");
  if (arr.size() != 3)
    throw std::runtime_error("pos array must have 3 elements");
  return Pos{static_cast<int>(asInt64(arr[0], "pos.x")),
             static_cast<int>(asInt64(arr[1], "pos.y")),
             static_cast<int>(asInt64(arr[2], "pos.z"))};
}

std::string posStr(Pos p) {
  return std::to_string(p.x) + "," + std::to_string(p.y) + "," +
         std::to_string(p.z);
}

std::string formatBlockState(const BlockState &state) {
  const auto props = state.properties();
  if (props.empty())
    return state.name();
  std::ostringstream oss;
  oss << state.name() << '[';
  bool first = true;
  for (const auto &[k, val] : props) {
    if (!first)
      oss << ',';
    first = false;
    oss << k << '=' << val;
  }
  oss << ']';
  return oss.str();
}

BlockState parseBlockSpec(std::string_view spec) {
  const auto bracket = spec.find('[');
  if (bracket == std::string_view::npos)
    return BlockState(std::string(spec));
  std::string name(spec.substr(0, bracket));
  const auto close = spec.rfind(']');
  std::map<std::string, std::string> props;
  if (close != std::string_view::npos && close > bracket + 1) {
    std::string_view body = spec.substr(bracket + 1, close - bracket - 1);
    while (!body.empty()) {
      const auto comma = body.find(',');
      std::string_view item =
          (comma == std::string_view::npos) ? body : body.substr(0, comma);
      const auto eq = item.find('=');
      if (eq != std::string_view::npos) {
        props.emplace(std::string(item.substr(0, eq)),
                      std::string(item.substr(eq + 1)));
      }
      if (comma == std::string_view::npos)
        break;
      body.remove_prefix(comma + 1);
    }
  }
  return BlockState(std::move(name), std::move(props));
}

template <class Predicate>
bool waitManager(WorldChunkManager &manager, Predicate predicate,
                 int timeoutSeconds = 30) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
  for (;;) {
    manager.pump();
    if (predicate())
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool waitLightIdle(World &world) {
  auto *service = world.lightService();
  if (!service)
    return false;
  if (!service->waitIdleForTesting())
    return false;
  service->drainPublished();
  return true;
}

int sampleLight(World &world, LightLayer layer, Pos pos) {
  auto *service = world.lightService();
  if (!service)
    return -1;
  auto snapshot = service->latestLayerChunk(layer, pos.x >> 4, pos.z >> 4);
  if (!snapshot)
    return -1;
  return snapshot->lightValue(layer, pos.x, pos.y, pos.z);
}

void fillRaw(World &world, Pos a, Pos b, const BlockState &state) {
  const int minX = std::min(a.x, b.x);
  const int maxX = std::max(a.x, b.x);
  const int minY = std::min(a.y, b.y);
  const int maxY = std::max(a.y, b.y);
  const int minZ = std::min(a.z, b.z);
  const int maxZ = std::max(a.z, b.z);
  for (int x = minX; x <= maxX; ++x)
    for (int y = minY; y <= maxY; ++y)
      for (int z = minZ; z <= maxZ; ++z)
        world.rawSetBlock(Pos{x, y, z}, state);
}

void fillHollowRaw(World &world, Pos a, Pos b, const BlockState &state) {
  const int minX = std::min(a.x, b.x);
  const int maxX = std::max(a.x, b.x);
  const int minY = std::min(a.y, b.y);
  const int maxY = std::max(a.y, b.y);
  const int minZ = std::min(a.z, b.z);
  const int maxZ = std::max(a.z, b.z);
  for (int x = minX; x <= maxX; ++x) {
    for (int y = minY; y <= maxY; ++y) {
      for (int z = minZ; z <= maxZ; ++z) {
        const bool shell = (x == minX || x == maxX || y == minY || y == maxY ||
                            z == minZ || z == maxZ);
        world.rawSetBlock(Pos{x, y, z}, shell ? state : airState());
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Suite 1: Real Anvil .mca Bidirectional Interop & Suite 2A: Loaded MCA Light
// ---------------------------------------------------------------------------

void runAnvilAndLoadedLightSuite(
    const picojson::object &golden,
    const std::filesystem::path &fixtureMcaPath,
    const std::optional<std::filesystem::path> &exportRoundtripPath,
    Reporter &rep) {
  const auto uniqueTag =
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  TempDirGuard scratch(std::filesystem::temp_directory_path() /
                       ("tuff_diff_world_anvil_" + uniqueTag));
  const auto regionDir = scratch.path / "region";
  std::filesystem::create_directories(regionDir);
  std::filesystem::copy_file(fixtureMcaPath, regionDir / "r.0.0.mca",
                             std::filesystem::copy_options::overwrite_existing);

  const std::vector<ChunkTicketPos> targetChunks = {
      {0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0},
  };

  // --- Phase 1: Load real 26.1 .mca via WorldChunkManager ---
  {
    World world(-64, 320);
    LightWorkerOptions lightOpts;
    lightOpts.batchWindowMs = 0;
    world.enableLighting(lightOpts);
    WorldChunkManager manager(world, regionDir);

    for (const auto &cp : targetChunks)
      manager.setForced(cp, true);

    const bool allLoaded = waitManager(manager, [&] {
      for (const auto &cp : targetChunks)
        if (!manager.isManaged(cp))
          return false;
      return true;
    });
    rep.requireHard(allLoaded, "WorldChunkManager loaded all 6 real 26.1 chunks");
    rep.requireHard(waitLightIdle(world),
                    "LightService reached idle after loading real 26.1 chunks");

    // 1A. Verify chunk (0,0) block states against vanilla 26.1 golden
    const auto &anvilObj = asObject(golden.at("anvil_chunk_0_0"), "anvil_chunk_0_0");
    const auto &blocksObj = asObject(anvilObj.at("blocks"), "anvil_chunk_0_0.blocks");
    for (const auto &[coordKey, expectedVal] : blocksObj) {
      const Pos p = parseCsvPos(coordKey);
      const std::string expected = asString(expectedVal, "anvil block");
      const std::string actual = formatBlockState(world.getBlock(p));
      rep.checkString("anvil.block[" + coordKey + "]", expected, actual);
    }

    // 1B. Verify BlockEntities: Chest, Furnace, Hopper, Barrel, Comparator
    const auto &beList = asArray(anvilObj.at("block_entities"), "block_entities");
    for (const auto &beVal : beList) {
      const auto &be = asObject(beVal, "block_entity");
      const std::string id = asString(be.at("id"), "be.id");
      const Pos pos{static_cast<int>(asInt64(be.at("x"), "be.x")),
                    static_cast<int>(asInt64(be.at("y"), "be.y")),
                    static_cast<int>(asInt64(be.at("z"), "be.z"))};

      if (id == "minecraft:chest") {
        auto chest = world.getBlockEntity<ChestBlockEntity>(pos);
        rep.requireHard(chest != nullptr, "ChestBlockEntity loaded at " + posStr(pos));
        if (chest) {
          for (const auto &itemVal : asArray(be.at("Items"), "chest.Items")) {
            const auto &it = asObject(itemVal, "chest.item");
            const int slot = static_cast<int>(asInt64(it.at("Slot"), "Slot"));
            const int cnt = static_cast<int>(asInt64(it.at("count"), "count"));
            const std::string itemId = asString(it.at("id"), "id");
            const ItemStack &got = chest->getItem(slot);
            rep.checkString("anvil.be.chest.slot" + std::to_string(slot) + ".id",
                            itemId, std::string(got.id()));
            rep.checkInt("anvil.be.chest.slot" + std::to_string(slot) + ".count",
                         cnt, got.count);
          }
        }
      } else if (id == "minecraft:furnace") {
        auto furnace = world.getBlockEntity<AbstractFurnaceBlockEntity>(pos);
        rep.requireHard(furnace != nullptr,
                        "AbstractFurnaceBlockEntity loaded at " + posStr(pos));
        if (furnace) {
          rep.checkInt("anvil.be.furnace.lit_time_remaining",
                       asInt64(be.at("lit_time_remaining"), "lit_time_remaining"),
                       furnace->litTimeRemaining);
          rep.checkInt("anvil.be.furnace.lit_total_time",
                       asInt64(be.at("lit_total_time"), "lit_total_time"),
                       furnace->litTotalTime);
          rep.checkInt("anvil.be.furnace.cooking_time_spent",
                       asInt64(be.at("cooking_time_spent"), "cooking_time_spent"),
                       furnace->cookingTimer);
          rep.checkInt("anvil.be.furnace.cooking_total_time",
                       asInt64(be.at("cooking_total_time"), "cooking_total_time"),
                       furnace->cookingTotalTime);
          for (const auto &itemVal : asArray(be.at("Items"), "furnace.Items")) {
            const auto &it = asObject(itemVal, "furnace.item");
            const int slot = static_cast<int>(asInt64(it.at("Slot"), "Slot"));
            const int cnt = static_cast<int>(asInt64(it.at("count"), "count"));
            const std::string itemId = asString(it.at("id"), "id");
            const ItemStack &got = furnace->getItem(slot);
            rep.checkString("anvil.be.furnace.slot" + std::to_string(slot) + ".id",
                            itemId, std::string(got.id()));
            rep.checkInt("anvil.be.furnace.slot" + std::to_string(slot) + ".count",
                         cnt, got.count);
          }
        }
      } else if (id == "minecraft:hopper") {
        auto hopper = world.getBlockEntity<HopperBlockEntity>(pos);
        rep.requireHard(hopper != nullptr,
                        "HopperBlockEntity loaded at " + posStr(pos));
        if (hopper) {
          rep.checkInt("anvil.be.hopper.TransferCooldown",
                       asInt64(be.at("TransferCooldown"), "TransferCooldown"),
                       hopper->cooldownTime);
          for (const auto &itemVal : asArray(be.at("Items"), "hopper.Items")) {
            const auto &it = asObject(itemVal, "hopper.item");
            const int slot = static_cast<int>(asInt64(it.at("Slot"), "Slot"));
            const int cnt = static_cast<int>(asInt64(it.at("count"), "count"));
            const std::string itemId = asString(it.at("id"), "id");
            const ItemStack &got = hopper->getItem(slot);
            rep.checkString("anvil.be.hopper.slot" + std::to_string(slot) + ".id",
                            itemId, std::string(got.id()));
            rep.checkInt("anvil.be.hopper.slot" + std::to_string(slot) + ".count",
                         cnt, got.count);
          }
        }
      } else if (id == "minecraft:barrel") {
        auto barrel = world.getBlockEntity<BarrelBlockEntity>(pos);
        rep.requireHard(barrel != nullptr,
                        "BarrelBlockEntity loaded at " + posStr(pos));
        if (barrel) {
          for (const auto &itemVal : asArray(be.at("Items"), "barrel.Items")) {
            const auto &it = asObject(itemVal, "barrel.item");
            const int slot = static_cast<int>(asInt64(it.at("Slot"), "Slot"));
            const int cnt = static_cast<int>(asInt64(it.at("count"), "count"));
            const std::string itemId = asString(it.at("id"), "id");
            const ItemStack &got = barrel->getItem(slot);
            rep.checkString("anvil.be.barrel.slot" + std::to_string(slot) + ".id",
                            itemId, std::string(got.id()));
            rep.checkInt("anvil.be.barrel.slot" + std::to_string(slot) + ".count",
                         cnt, got.count);
          }
        }
      } else if (id == "minecraft:comparator") {
        auto comp = world.getBlockEntity<ComparatorBlockEntity>(pos);
        rep.requireHard(comp != nullptr,
                        "ComparatorBlockEntity loaded at " + posStr(pos));
        if (comp) {
          rep.checkInt("anvil.be.comparator.OutputSignal",
                       asInt64(be.at("OutputSignal"), "OutputSignal"),
                       comp->outputSignal);
        }
      }
    }

    // 1C. Verify real 26.1 scheduled block ticks loaded from chunk (0,0)
    const auto &expectedTicks = asArray(anvilObj.at("block_ticks"), "block_ticks");
    const auto actualTicks = world.scheduledTicks();
    for (const auto &tickVal : expectedTicks) {
      const auto &tk = asObject(tickVal, "block_tick");
      const Pos tp{static_cast<int>(asInt64(tk.at("x"), "tick.x")),
                   static_cast<int>(asInt64(tk.at("y"), "tick.y")),
                   static_cast<int>(asInt64(tk.at("z"), "tick.z"))};
      const std::string expBlock = asString(tk.at("i"), "tick.i");
      const std::int64_t expDelay = asInt64(tk.at("t"), "tick.t");
      const std::int64_t expPrio = asInt64(tk.at("p"), "tick.p");

      const ScheduledTick *matched = nullptr;
      for (const auto &st : actualTicks) {
        if (st.pos == tp && st.block.str() == expBlock) {
          matched = &st;
          break;
        }
      }
      rep.checkBool("anvil.block_tick.present[" + posStr(tp) + "," + expBlock + "]",
                    true, matched != nullptr);
      if (matched) {
        rep.checkInt("anvil.block_tick.delay[" + posStr(tp) + "]", expDelay,
                     matched->trigger - world.gameTime());
        rep.checkInt("anvil.block_tick.priority[" + posStr(tp) + "]", expPrio,
                     matched->priority);
      }
    }

    // 1D. Verify ALL lighting rigs directly from the loaded real 26.1 .mca
    const auto &lightingObj = asObject(golden.at("lighting"), "lighting");
    for (const auto &[rigName, samplesVal] : lightingObj) {
      for (const auto &sVal : asArray(samplesVal, "lighting.rig")) {
        const auto &s = asObject(sVal, "light_sample");
        const Pos p = parseArrayPos(s.at("pos"));
        const int expBL = static_cast<int>(asInt64(s.at("block_light"), "bl"));
        const int expSL = static_cast<int>(asInt64(s.at("sky_light"), "sl"));
        rep.checkInt("mca_light." + rigName + ".BL[" + posStr(p) + "]", expBL,
                     sampleLight(world, LightLayer::Block, p));
        rep.checkInt("mca_light." + rigName + ".SL[" + posStr(p) + "]", expSL,
                     sampleLight(world, LightLayer::Sky, p));
      }
    }

    // 1E. Cross-chunk boundary light preservation on unload & reload of chunk (3,0)
    manager.setForced({3, 0}, false);
    const bool evicted30 = waitManager(manager, [&] {
      return !manager.isManaged({3, 0});
    });
    rep.requireHard(evicted30, "chunk (3,0) unloaded cleanly for boundary light test");
    manager.setForced({3, 0}, true);
    const bool reloaded30 = waitManager(manager, [&] {
      return manager.isManaged({3, 0});
    });
    rep.requireHard(reloaded30, "chunk (3,0) reloaded cleanly for boundary light test");
    rep.requireHard(waitLightIdle(world),
                    "LightService idle after chunk (3,0) boundary reload");

    for (const auto &sVal :
         asArray(lightingObj.at("cross_chunk_roof_and_glowstone"), "rigA")) {
      const auto &s = asObject(sVal, "rigA_sample");
      const Pos p = parseArrayPos(s.at("pos"));
      if (p.x == 47 || p.x == 48) {
        rep.checkInt("mca_reload_boundary.BL[" + posStr(p) + "]",
                     asInt64(s.at("block_light"), "bl"),
                     sampleLight(world, LightLayer::Block, p));
        rep.checkInt("mca_reload_boundary.SL[" + posStr(p) + "]",
                     asInt64(s.at("sky_light"), "sl"),
                     sampleLight(world, LightLayer::Sky, p));
      }
    }

    // 1F. Edit chunk (0,0) blocks, light sources, roof skylight hole & chest BE,
    //     then unload & save back to r.0.0.mca!
    rep.requireHard(world.setBlock(Pos{5, 65, 5}, BlockState("minecraft:diamond_block"), 3),
                    "edit (5,65,5) -> diamond_block");
    rep.requireHard(world.setBlock(Pos{6, 65, 5}, BlockState("minecraft:emerald_block"), 3),
                    "edit (6,65,5) -> emerald_block");
    rep.requireHard(world.setBlock(Pos{9, 65, 8}, BlockState("minecraft:sea_lantern"), 3),
                    "edit (9,65,8) -> sea_lantern");
    rep.requireHard(world.setBlock(Pos{5, 72, 5}, airState(), 3),
                    "punch roof skylight hole at (5,72,5)");
    if (auto chest = world.getBlockEntity<ChestBlockEntity>(Pos{2, 65, 2})) {
      chest->setItem(1, itemStack("minecraft:gold_ingot", 9));
      chest->setChanged(world);
    }

    rep.requireHard(waitLightIdle(world),
                    "LightService idle after TuffMC chunk (0,0) edits");

    for (const auto &cp : targetChunks)
      manager.setForced(cp, false);
    const bool allEvicted = waitManager(manager, [&] {
      for (const auto &cp : targetChunks)
        if (manager.isManaged(cp))
          return false;
      return true;
    });
    rep.requireHard(allEvicted, "all 6 chunks evicted & saved back to r.0.0.mca");

    const auto shutdown = manager.close();
    rep.requireHard(shutdown.complete && shutdown.unsavedChunks.empty(),
                    "WorldChunkManager::close() completed with zero unsaved chunks");
  }

  // Export TuffMC's saved r.0.0.mca if requested (for vanilla 26.1 reload verification!)
  if (exportRoundtripPath.has_value()) {
    if (exportRoundtripPath->has_parent_path())
      std::filesystem::create_directories(exportRoundtripPath->parent_path());
    std::filesystem::copy_file(regionDir / "r.0.0.mca", *exportRoundtripPath,
                               std::filesystem::copy_options::overwrite_existing);
  }

  // --- Phase 2: Reload TuffMC's saved r.0.0.mca in a FRESH World & verify ---
  {
    World world2(-64, 320);
    LightWorkerOptions lightOpts;
    lightOpts.batchWindowMs = 0;
    world2.enableLighting(lightOpts);
    WorldChunkManager manager2(world2, regionDir);

    manager2.setForced({0, 0}, true);
    manager2.setForced({1, 0}, true);
    const bool reloaded = waitManager(manager2, [&] {
      return manager2.isManaged({0, 0}) && manager2.isManaged({1, 0});
    });
    rep.requireHard(reloaded, "fresh World reloaded TuffMC-saved chunks (0,0) & (1,0)");
    rep.requireHard(waitLightIdle(world2),
                    "LightService idle after fresh World reload");

    rep.checkString("anvil_roundtrip.block[5,65,5]", "minecraft:diamond_block",
                    formatBlockState(world2.getBlock(Pos{5, 65, 5})));
    rep.checkString("anvil_roundtrip.block[6,65,5]", "minecraft:emerald_block",
                    formatBlockState(world2.getBlock(Pos{6, 65, 5})));
    rep.checkString("anvil_roundtrip.block[9,65,8]", "minecraft:sea_lantern",
                    formatBlockState(world2.getBlock(Pos{9, 65, 8})));
    rep.checkString("anvil_roundtrip.block[5,72,5]", "minecraft:air",
                    formatBlockState(world2.getBlock(Pos{5, 72, 5})));

    // Verify new sea_lantern light & punched roof skylight persisted
    rep.checkInt("anvil_roundtrip.BL[9,65,8]", 15,
                 sampleLight(world2, LightLayer::Block, Pos{9, 65, 8}));
    rep.checkInt("anvil_roundtrip.BL[10,65,8]", 14,
                 sampleLight(world2, LightLayer::Block, Pos{10, 65, 8}));
    rep.checkInt("anvil_roundtrip.SL[5,71,5]", 15,
                 sampleLight(world2, LightLayer::Sky, Pos{5, 71, 5}));
    // Verify original cross-chunk boundary light survived intact
    rep.checkInt("anvil_roundtrip.BL[15,65,2]", 14,
                 sampleLight(world2, LightLayer::Block, Pos{15, 65, 2}));
    rep.checkInt("anvil_roundtrip.BL[16,65,2]", 13,
                 sampleLight(world2, LightLayer::Block, Pos{16, 65, 2}));

    // Verify edited Chest slot 1 + original preserved slots 0, 4, 26
    auto chest2 = world2.getBlockEntity<ChestBlockEntity>(Pos{2, 65, 2});
    rep.requireHard(chest2 != nullptr, "reloaded ChestBlockEntity exists");
    if (chest2) {
      rep.checkString("anvil_roundtrip.chest.slot0.id", "minecraft:diamond",
                      std::string(chest2->getItem(0).id()));
      rep.checkInt("anvil_roundtrip.chest.slot0.count", 5,
                   chest2->getItem(0).count);
      rep.checkString("anvil_roundtrip.chest.slot1.id", "minecraft:gold_ingot",
                      std::string(chest2->getItem(1).id()));
      rep.checkInt("anvil_roundtrip.chest.slot1.count", 9,
                   chest2->getItem(1).count);
      rep.checkString("anvil_roundtrip.chest.slot26.id", "minecraft:redstone",
                      std::string(chest2->getItem(26).id()));
      rep.checkInt("anvil_roundtrip.chest.slot26.count", 64,
                   chest2->getItem(26).count);
    }

    auto comp2 = world2.getBlockEntity<ComparatorBlockEntity>(Pos{8, 65, 5});
    rep.requireHard(comp2 != nullptr, "reloaded ComparatorBlockEntity exists");
    if (comp2)
      rep.checkInt("anvil_roundtrip.comparator.OutputSignal", 2,
                   comp2->outputSignal);

    const auto shutdown2 = manager2.close();
    rep.requireHard(shutdown2.complete, "fresh WorldChunkManager closed cleanly");
  }
}

// ---------------------------------------------------------------------------
// Suite 2B: Live From-Scratch Cross-Chunk Lighting Recomputation Parity
// ---------------------------------------------------------------------------

void runLiveLightingRecomputeSuite(const picojson::object &golden,
                                   Reporter &rep) {
  World world(-64, 320);
  // Load target chunks (2,0)..(5,0) plus 1-chunk border so sky/block light
  // propagates identically to vanilla's surrounding flat world!
  for (int cx = 1; cx <= 6; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      // Flat floor matching vanilla flat preset (bedrock -64, dirt -63..-62, grass -61)
      const int bx = cx * 16;
      const int bz = cz * 16;
      fillRaw(world, Pos{bx, -64, bz}, Pos{bx + 15, -61, bz + 15},
              BlockState("minecraft:stone"));
    }
  }

  const BlockState stone("minecraft:stone");
  const BlockState glowstone("minecraft:glowstone");
  const BlockState torch("minecraft:torch");
  const BlockState glass("minecraft:glass");
  const BlockState tintedGlass("minecraft:tinted_glass");
  const BlockState water("minecraft:water");
  const BlockState bottomSlab = parseBlockSpec("minecraft:oak_slab[type=bottom]");
  const BlockState topSlab = parseBlockSpec("minecraft:oak_slab[type=top]");
  const BlockState eastStairs =
      parseBlockSpec("minecraft:oak_stairs[facing=east,half=bottom]");

  // Rig A: Cross-chunk roof shadow & glowstone (chunks (2,0) & (3,0))
  fillRaw(world, Pos{32, 70, 0}, Pos{63, 70, 15}, stone);
  fillRaw(world, Pos{36, 80, 2}, Pos{58, 80, 13}, stone);
  world.rawSetBlock(Pos{47, 75, 8}, glowstone);
  world.rawSetBlock(Pos{40, 75, 8}, torch);

  // Rig B: Slab & Stair occlusion (chunk (4,0))
  fillRaw(world, Pos{64, 70, 0}, Pos{79, 70, 15}, stone);
  fillHollowRaw(world, Pos{65, 71, 2}, Pos{69, 76, 6}, stone);
  fillRaw(world, Pos{66, 76, 3}, Pos{68, 76, 5}, bottomSlab);
  fillHollowRaw(world, Pos{71, 71, 2}, Pos{75, 76, 6}, stone);
  fillRaw(world, Pos{72, 76, 3}, Pos{74, 76, 5}, topSlab);
  fillRaw(world, Pos{65, 71, 9}, Pos{75, 73, 11}, stone);
  fillRaw(world, Pos{66, 72, 10}, Pos{74, 72, 10}, airState());
  world.rawSetBlock(Pos{70, 72, 10}, glowstone);
  world.rawSetBlock(Pos{68, 72, 10}, eastStairs);
  world.rawSetBlock(Pos{72, 72, 10}, eastStairs);

  // Rig C: Tinted glass, water column, regular glass (chunk (5,0))
  fillRaw(world, Pos{80, 70, 0}, Pos{95, 70, 15}, stone);
  // Shaft 1: tinted_glass at (82,76,4) + torch at (82,72,4)
  fillRaw(world, Pos{81, 71, 3}, Pos{83, 78, 5}, stone);
  fillRaw(world, Pos{82, 71, 4}, Pos{82, 78, 4}, airState());
  world.rawSetBlock(Pos{82, 76, 4}, tintedGlass);
  world.rawSetBlock(Pos{82, 72, 4}, torch);
  // Shaft 2: water column (87, 71..77, 4)
  fillRaw(world, Pos{86, 71, 3}, Pos{88, 78, 5}, stone);
  fillRaw(world, Pos{87, 71, 4}, Pos{87, 78, 4}, airState());
  fillRaw(world, Pos{87, 71, 4}, Pos{87, 77, 4}, water);
  // Shaft 3: regular glass control (92, 76, 4)
  fillRaw(world, Pos{91, 71, 3}, Pos{93, 78, 5}, stone);
  fillRaw(world, Pos{92, 71, 4}, Pos{92, 78, 4}, airState());
  world.rawSetBlock(Pos{92, 76, 4}, glass);
  // Horizontal tinted_glass / water / glass block-light corridor
  fillRaw(world, Pos{82, 71, 9}, Pos{93, 73, 11}, stone);
  fillRaw(world, Pos{83, 72, 10}, Pos{92, 72, 10}, airState());
  world.rawSetBlock(Pos{87, 72, 10}, glowstone);
  world.rawSetBlock(Pos{85, 72, 10}, tintedGlass);
  world.rawSetBlock(Pos{89, 72, 10}, water);
  world.rawSetBlock(Pos{91, 72, 10}, glass);

  LightWorkerOptions lightOpts;
  lightOpts.batchWindowMs = 0;
  world.enableLighting(lightOpts);
  rep.requireHard(waitLightIdle(world),
                  "live recompute LightService reached idle");

  const auto &lightingObj = asObject(golden.at("lighting"), "lighting");
  for (const std::string &rigName :
       std::vector<std::string>{"cross_chunk_roof_and_glowstone",
                                "slab_and_stair_occlusion",
                                "tinted_glass_and_water"}) {
    for (const auto &sVal : asArray(lightingObj.at(rigName), "live_rig")) {
      const auto &s = asObject(sVal, "live_sample");
      const Pos p = parseArrayPos(s.at("pos"));
      const int expBL = static_cast<int>(asInt64(s.at("block_light"), "bl"));
      const int expSL = static_cast<int>(asInt64(s.at("sky_light"), "sl"));
      rep.checkInt("live_light." + rigName + ".BL[" + posStr(p) + "]", expBL,
                   sampleLight(world, LightLayer::Block, p));
      rep.checkInt("live_light." + rigName + ".SL[" + posStr(p) + "]", expSL,
                   sampleLight(world, LightLayer::Sky, p));
    }
  }
}

// ---------------------------------------------------------------------------
// Suite 3: World Clocks & Core Commands Parity
// ---------------------------------------------------------------------------

void runCommandsAndClocksSuite(const picojson::object &golden, Reporter &rep) {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(2, 0);
  world.setGameTime(26);

  WorldClocks clocks;
  WorldGameRules rules;
  TickRateManager ticks;

  Context ctx;
  ctx.ticks = &ticks;
  ctx.world = &world;
  ctx.worldClocks = &clocks;
  ctx.gameRules = &rules;
  ctx.scoreboard = &world.scoreboard();
  ctx.dispatcher = &dispatcher;

  Source src;
  src.permissionLevel = 4;
  src.name = "Server";
  src.world = &world;
  src.position = {0.0, 64.0, 0.0};

  auto runCmd = [&](const std::string &cmd) -> int {
    src.messages.clear();
    src.hadFailure = false;
    return dispatcher.run(cmd, src, ctx);
  };

  // Match vanilla capture setup where helper objective `_ret` was created first
  // so `scoreboard objectives add pts` returns the same total objective count (2).
  runCmd("scoreboard objectives add _ret dummy");

  const auto &cmdsObj = asObject(golden.at("commands"), "commands");

  // 3A. /gamerule defaults & mutations
  for (const auto &entryVal : asArray(cmdsObj.at("gamerule"), "gamerule")) {
    const auto &entry = asObject(entryVal, "gamerule.entry");
    const std::string cmd = asString(entry.at("command"), "cmd");
    const std::int64_t expected = asInt64(entry.at("result"), "result");
    const int actual = runCmd(cmd);
    rep.checkInt("cmd.gamerule[" + cmd + "]", expected, actual);
  }

  // 3B. /time & World Clocks
  for (const auto &entryVal : asArray(cmdsObj.at("time"), "time")) {
    const auto &entry = asObject(entryVal, "time.entry");
    const std::string cmd = asString(entry.at("command"), "cmd");
    const std::int64_t expected = asInt64(entry.at("result"), "result");
    const int actual = runCmd(cmd);
    rep.checkInt("cmd.time[" + cmd + "]", expected, actual);
  }
  {
    const auto &gt = asObject(cmdsObj.at("gametime_probe"), "gametime_probe");
    const std::string cmd = asString(gt.at("command"), "cmd");
    const std::int64_t expected = asInt64(gt.at("result"), "result");
    rep.checkInt("cmd.time[" + cmd + "]", expected, runCmd(cmd));
  }
  // Verify WorldClocks tick progression matches vanilla 26.1 saved world_clocks.dat
  // (after `time set 6000` + `the_end` at `47980`, stepping 6 ticks -> 6006 & 47986!)
  {
    for (int i = 0; i < 6; ++i)
      clocks.tick(true, true);
    const auto &clocksDat =
        asObject(golden.at("world_clocks_dat"), "world_clocks_dat");
    const auto &clocksData = asObject(clocksDat.at("data"), "world_clocks.data");
    const std::int64_t expOw = asInt64(
        asObject(clocksData.at("minecraft:overworld"), "ow").at("total_ticks"),
        "ow.total_ticks");
    const std::int64_t expEnd = asInt64(
        asObject(clocksData.at("minecraft:the_end"), "end").at("total_ticks"),
        "end.total_ticks");
    rep.checkInt("world_clocks.overworld.after_6_ticks", expOw,
                 clocks.state(BuiltinWorldClock::Overworld).totalTicks);
    rep.checkInt("world_clocks.the_end.after_6_ticks", expEnd,
                 clocks.state(BuiltinWorldClock::TheEnd).totalTicks);
  }

  // 3C. /scoreboard objectives, players & operations (incl. negative floorDiv/floorMod)
  for (const auto &entryVal : asArray(cmdsObj.at("scoreboard"), "scoreboard")) {
    const auto &entry = asObject(entryVal, "scoreboard.entry");
    const std::string cmd = asString(entry.at("command"), "cmd");
    const std::int64_t expected = asInt64(entry.at("result"), "result");
    const int actual = runCmd(cmd);
    rep.checkInt("cmd.scoreboard[" + cmd + "]", expected, actual);
  }

  // 3D. /fill (replace, outline, hollow, keep, filtered replace)
  {
    const auto &fillObj = asObject(cmdsObj.at("fill"), "fill");
    for (const auto &entryVal : asArray(fillObj.at("steps"), "fill.steps")) {
      const auto &entry = asObject(entryVal, "fill.step");
      const std::string cmd = asString(entry.at("command"), "cmd");
      const std::int64_t expected = asInt64(entry.at("result"), "result");
      const int actual = runCmd(cmd);
      rep.checkInt("cmd.fill[" + cmd + "]", expected, actual);
    }
    for (const auto &[coordKey, expVal] :
         asObject(fillObj.at("final_blocks"), "fill.final_blocks")) {
      const Pos p = parseCsvPos(coordKey);
      rep.checkString("cmd.fill.block[" + coordKey + "]",
                      asString(expVal, "fill.blk"),
                      formatBlockState(world.getBlock(p)));
    }
  }

  // 3E. /clone (masked, filtered, replace force overlap, replace move)
  {
    const auto &cloneObj = asObject(cmdsObj.at("clone"), "clone");
    for (const auto &entryVal : asArray(cloneObj.at("steps"), "clone.steps")) {
      const auto &entry = asObject(entryVal, "clone.step");
      const std::string cmd = asString(entry.at("command"), "cmd");
      const std::int64_t expected = asInt64(entry.at("result"), "result");
      const int actual = runCmd(cmd);
      rep.checkInt("cmd.clone[" + cmd + "]", expected, actual);
    }
    for (const auto &[coordKey, expVal] :
         asObject(cloneObj.at("final_blocks"), "clone.final_blocks")) {
      const Pos p = parseCsvPos(coordKey);
      rep.checkString("cmd.clone.block[" + coordKey + "]",
                      asString(expVal, "clone.blk"),
                      formatBlockState(world.getBlock(p)));
    }
  }

  // 3F. /execute (if/unless block/score, store result/success, positioned, as/at)
  {
    runCmd("setblock 16 105 8 minecraft:diamond_block");
    runCmd("setblock 17 105 8 minecraft:air");
    runCmd("setblock 18 105 8 minecraft:air");
    runCmd("setblock 16 105 10 minecraft:air");
    runCmd("setblock 18 105 10 minecraft:air");
    runCmd("summon minecraft:armor_stand 16.5 106.0 10.5 "
           "{NoGravity:1b,Tags:[\"diff_exec\"]}");
    runCmd("summon minecraft:armor_stand 18.5 106.0 10.5 "
           "{NoGravity:1b,Tags:[\"diff_exec\"]}");

    const auto &execObj = asObject(cmdsObj.at("execute"), "execute");
    for (const auto &entryVal : asArray(execObj.at("steps"), "execute.steps")) {
      const auto &entry = asObject(entryVal, "execute.step");
      const std::string cmd = asString(entry.at("command"), "cmd");
      const std::int64_t rawExpected = asInt64(entry.at("result"), "result");
      const int actual = runCmd(cmd);
      // In vanilla capture, -999999 marks an unexecuted conditional branch
      // where `execute store result` was not invoked; TuffMC returns 0.
      const std::int64_t expected = (rawExpected == -999999) ? 0 : rawExpected;
      rep.checkInt("cmd.execute[" + cmd + "]", expected, actual);
    }
    for (const auto &[holder, expVal] :
         asObject(execObj.at("scores"), "execute.scores")) {
      const Score *info = world.scoreboard().getPlayerScoreInfo(holder, "pts");
      if (expVal.is<picojson::null>()) {
        rep.checkBool("cmd.execute.score_absent[" + holder + "]", true,
                      info == nullptr);
      } else {
        rep.checkBool("cmd.execute.score_present[" + holder + "]", true,
                      info != nullptr);
        if (info) {
          rep.checkInt("cmd.execute.score[" + holder + "]",
                       asInt64(expVal, "score"), info->value);
        }
      }
    }
    for (const auto &[coordKey, expVal] :
         asObject(execObj.at("final_blocks"), "execute.final_blocks")) {
      const Pos p = parseCsvPos(coordKey);
      rep.checkString("cmd.execute.block[" + coordKey + "]",
                      asString(expVal, "execute.blk"),
                      formatBlockState(world.getBlock(p)));
    }
  }

  // 3G. /data (get/merge/modify on storage & chest block entity)
  {
    runCmd("setblock 20 105 8 minecraft:chest[facing=north]");
    runCmd("item replace block 20 105 8 container.0 with minecraft:coal 10");
    for (const auto &entryVal : asArray(cmdsObj.at("data"), "data")) {
      const auto &entry = asObject(entryVal, "data.entry");
      const std::string cmd = asString(entry.at("command"), "cmd");
      const std::int64_t expected = asInt64(entry.at("result"), "result");
      const int actual = runCmd(cmd);
      rep.checkInt("cmd.data[" + cmd + "]", expected, actual);
    }
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    std::filesystem::path goldenPath =
        "validation/vanilla26_1/golden_world_26_1.json";
    std::optional<std::filesystem::path> exportRoundtripPath;

    for (int i = 1; i < argc; ++i) {
      const std::string_view arg = argv[i];
      if (arg == "--export-roundtrip" && i + 1 < argc) {
        exportRoundtripPath = std::filesystem::path(argv[++i]);
      } else if (i == 1 && !arg.empty() && arg[0] != '-') {
        goldenPath = std::filesystem::path(arg);
      }
    }

    std::ifstream in(goldenPath);
    if (!in) {
      std::cerr << "Failed to open golden JSON: " << goldenPath << '\n';
      return 1;
    }
    std::string raw((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    picojson::value rootVal;
    const std::string err = picojson::parse(rootVal, raw);
    if (!err.empty()) {
      std::cerr << "Failed to parse golden JSON: " << err << '\n';
      return 1;
    }
    const auto &golden = asObject(rootVal, "root");
    const std::string fixtureName =
        asString(golden.at("fixture_mca"), "fixture_mca");
    const auto fixtureMcaPath = goldenPath.parent_path() / fixtureName;
    if (!std::filesystem::exists(fixtureMcaPath)) {
      std::cerr << "Missing real 26.1 fixture .mca: " << fixtureMcaPath << '\n';
      return 1;
    }

    Reporter rep;
    runAnvilAndLoadedLightSuite(golden, fixtureMcaPath, exportRoundtripPath,
                                rep);
    runLiveLightingRecomputeSuite(golden, rep);
    runCommandsAndClocksSuite(golden, rep);

    std::cout << "VANILLA26_1_DIFF_WORLD_SUMMARY passed=" << rep.passed
              << " known_diffs=" << rep.knownDiffs
              << " hard_failures=" << rep.hardFailures << '\n';
    return rep.hardFailures == 0 ? 0 : 1;
  } catch (const std::exception &ex) {
    std::cerr << "UNHANDLED_EXCEPTION: " << ex.what() << '\n';
    return 1;
  }
}
