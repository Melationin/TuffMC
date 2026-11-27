#include "redstone/world/entity/mob/piglin_bartering.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_tags.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/level/server_worlds.hpp"
#include "redstone/world/loot/loot_context.hpp"
#include "redstone/world/loot/loot_table.hpp"
#include "redstone/world/loot/loot_table_registry.hpp"
#include "redstone/world/loot/number_provider.hpp"
#include "redstone/world/loot/random_sequences.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace redstone;

class TempDir {
public:
  TempDir() {
    const auto base = std::filesystem::current_path() /
                      ("redstone_loot_test-" +
                       std::to_string(std::chrono::steady_clock::now()
                                          .time_since_epoch()
                                          .count()));
    for (unsigned i = 0;; ++i) {
      path = base;
      path += "-" + std::to_string(i);
      if (std::filesystem::create_directory(path))
        break;
    }
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  std::filesystem::path path;
};

void writeTextFile(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(out.good());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  assert(out.good());
}

void testAll1326VanillaTablesParse() {
  const auto lootDir = discoverDefaultLootDirectory();
  assert(!lootDir.empty());

  LootTableRegistry registry;
  const bool ok = registry.load(lootDir);
  assert(ok);
  const auto &diag = registry.diagnostics();
  assert(diag.parseErrors == 0);
  assert(diag.errors.empty());
  assert(diag.tablesLoaded == 1326);
  assert(registry.size() == 1326);

  // 12 vanilla conditions & 19 vanilla functions (18 top-level + set_components in inline equipment table)
  if (diag.conditionCounts.size() != 12 || diag.functionCounts.size() != 19) {
    std::cerr << "conds=" << diag.conditionCounts.size()
              << " funcs=" << diag.functionCounts.size() << "\n";
    for (const auto &[k, v] : diag.functionCounts)
      std::cerr << "  func " << k << " = " << v << "\n";
  }
  assert(diag.conditionCounts.size() == 12);
  assert(diag.functionCounts.size() == 19);
  assert(diag.supportedFunctionNodes > 0);
  assert(diag.todoFunctionNodes > 0);
  assert(diag.todoConditionNodes > 0);

  const LootTable *barter =
      registry.find("minecraft:gameplay/piglin_bartering");
  assert(barter != nullptr);
  assert(barter->randomSequence.has_value());
  assert(*barter->randomSequence == "minecraft:gameplay/piglin_bartering");
  assert(barter->pools.size() == 1);
  assert(barter->pools[0].entries.size() == 19);

  // Also test lookup without namespace prefix
  assert(registry.find("gameplay/piglin_bartering") == barter);
  assert(registry.find("blocks/stone") != nullptr);
  assert(registry.find("entities/creeper") != nullptr);
  assert(registry.find("blocks/decorated_pot") != nullptr);
}

void testNumberProvidersAndIntRange() {
  LootParams params;
  worldgen::XoroshiroRandomSource rng(12345);
  LootContext ctx(params, LootRng(&rng));

  const auto c = NumberProvider::constant(3.6f);
  assert(std::abs(c.getFloat(ctx) - 3.6f) < 1e-6f);
  assert(c.getInt(ctx) == 4); // Java Math.round(3.6f)

  const auto cHalf = NumberProvider::constant(2.5f);
  assert(cHalf.getInt(ctx) == 3);

  const auto u = NumberProvider::uniform(NumberProvider::constant(2.0f),
                                         NumberProvider::constant(5.0f));
  bool sawMin = false, sawMax = false;
  for (int i = 0; i < 200; ++i) {
    const int iv = u.getInt(ctx);
    assert(iv >= 2 && iv <= 5);
    if (iv == 2)
      sawMin = true;
    if (iv == 5)
      sawMax = true;
    const float fv = u.getFloat(ctx);
    assert(fv >= 2.0f && fv <= 5.0f);
  }
  assert(sawMin && sawMax);

  const auto b = NumberProvider::binomial(NumberProvider::constant(4.0f),
                                          NumberProvider::constant(0.5f));
  for (int i = 0; i < 100; ++i) {
    const int bv = b.getInt(ctx);
    assert(bv >= 0 && bv <= 4);
  }

  const IntRange r = IntRange::range(3, 7);
  assert(r.clamp(ctx, 1) == 3);
  assert(r.clamp(ctx, 5) == 5);
  assert(r.clamp(ctx, 10) == 7);
  assert(!r.test(ctx, 2) && r.test(ctx, 3) && r.test(ctx, 7) && !r.test(ctx, 8));
  assert(IntRange::lowerBound(2).clamp(ctx, 0) == 2);
  assert(IntRange::upperBound(5).clamp(ctx, 9) == 5);
}

void testEntriesWeightsAlternativesCyclesTagDynamicSplitter() {
  LootTableRegistry reg;
  std::string err;

  // 1. Quality * luck weighting + bonus_rolls * luck + stack splitter
  assert(reg.loadSingleJson("test:weighted", R"({
    "pools": [
      {
        "rolls": 1,
        "bonus_rolls": 2.0,
        "entries": [
          { "type": "minecraft:item", "name": "minecraft:stone", "weight": 1, "quality": -2,
            "functions": [{ "function": "minecraft:set_count", "count": 130 }] },
          { "type": "minecraft:item", "name": "minecraft:diamond", "weight": 1, "quality": 3,
            "functions": [{ "function": "minecraft:set_count", "count": 1 }] }
        ]
      }
    ]
  })", err));

  {
    LootParams highLuck;
    highLuck.luck = 1.0f; // stone weight = max(floor(1 + -2*1), 0) = 0; diamond weight = 4; rolls = 1 + floor(2*1) = 3
    worldgen::XoroshiroRandomSource rng(77);
    LootContext ctx(highLuck, LootRng(&rng), &reg);
    const auto drops = reg.find("test:weighted")->getRandomItems(ctx);
    assert(drops.size() == 3);
    for (const auto &s : drops) {
      assert(s.id == "minecraft:diamond");
      assert(s.count == 1);
    }
  }

  {
    LootParams zeroLuck;
    zeroLuck.luck = 0.0f;
    // With stone weight=1 and count=130, createStackSplitter splits 130 -> 64, 64, 2
    assert(reg.loadSingleJson("test:split", R"({
      "pools": [{
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:stone",
          "functions": [{ "function": "minecraft:set_count", "count": 130 }]
        }]
      }]
    })", err));
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(zeroLuck, LootRng(&rng), &reg);
    const auto drops = reg.find("test:split")->getRandomItems(ctx);
    assert(drops.size() == 3);
    assert(drops[0].id == "minecraft:stone" && drops[0].count == 64);
    assert(drops[1].id == "minecraft:stone" && drops[1].count == 64);
    assert(drops[2].id == "minecraft:stone" && drops[2].count == 2);
  }

  // 2. Empty + Alternatives (first matching child wins; deferred condition returns false)
  assert(reg.loadSingleJson("test:alternatives", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{
        "type": "minecraft:alternatives",
        "children": [
          { "type": "minecraft:item", "name": "minecraft:bedrock",
            "conditions": [{ "condition": "minecraft:survives_explosion" }] },
          { "type": "minecraft:item", "name": "minecraft:emerald" },
          { "type": "minecraft:item", "name": "minecraft:coal" }
        ]
      }]
    }]
  })", err));
  {
    LootParams params;
    worldgen::XoroshiroRandomSource rng(5);
    LootContext ctx(params, LootRng(&rng), &reg);
    const auto drops = reg.find("test:alternatives")->getRandomItems(ctx);
    assert(ctx.unsupportedConditionCount() == 1);
    assert(drops.size() == 1);
    assert(drops[0].id == "minecraft:emerald");
  }

  assert(reg.loadSingleJson("test:empty", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{ "type": "minecraft:empty" }]
    }]
  })", err));
  {
    LootParams params;
    worldgen::XoroshiroRandomSource rng(5);
    LootContext ctx(params, LootRng(&rng), &reg);
    assert(reg.find("test:empty")->getRandomItems(ctx).empty());
  }

  // 3. Nested loot_table + cycle detection
  assert(reg.loadSingleJson("test:cycle_a", R"({
    "pools": [{
      "rolls": 1,
      "entries": [
        { "type": "minecraft:loot_table", "value": "test:cycle_b" },
        { "type": "minecraft:item", "name": "minecraft:gold_ingot" }
      ]
    }]
  })", err));
  assert(reg.loadSingleJson("test:cycle_b", R"({
    "pools": [{
      "rolls": 1,
      "entries": [
        { "type": "minecraft:loot_table", "value": "test:cycle_a" }
      ]
    }]
  })", err));
  {
    LootParams params;
    worldgen::XoroshiroRandomSource rng(9);
    LootContext ctx(params, LootRng(&rng), &reg);
    const auto drops = reg.find("test:cycle_a")->getRandomItems(ctx);
    assert(ctx.cycleCount() >= 1);
    (void)drops;
  }

  // 4. TagEntry (expand=true vs expand=false)
  assert(reg.loadSingleJson("test:tag_expand", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{ "type": "minecraft:tag", "name": "minecraft:creeper_drop_music_discs", "expand": true }]
    }]
  })", err));
  assert(reg.loadSingleJson("test:tag_all", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{ "type": "minecraft:tag", "name": "minecraft:creeper_drop_music_discs", "expand": false }]
    }]
  })", err));
  {
    const auto expectedDiscs = itemsInTag("minecraft:creeper_drop_music_discs");
    assert(!expectedDiscs.empty());
    LootParams params;
    worldgen::XoroshiroRandomSource rng(12);
    LootContext ctx1(params, LootRng(&rng), &reg);
    const auto oneDisc = reg.find("test:tag_expand")->getRandomItems(ctx1);
    assert(oneDisc.size() == 1);
    assert(itemHasTag(oneDisc[0].id, "minecraft:creeper_drop_music_discs")
               .value_or(false));

    LootContext ctx2(params, LootRng(&rng), &reg);
    const auto allDiscs = reg.find("test:tag_all")->getRandomItems(ctx2);
    assert(allDiscs.size() == expectedDiscs.size());
  }

  // 5. Dynamic entry
  assert(reg.loadSingleJson("test:dynamic", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{ "type": "minecraft:dynamic", "name": "minecraft:contents" }]
    }]
  })", err));
  {
    LootParams params;
    std::string capturedLoc;
    params.dynamicDropCallback = [](void *user, std::string_view loc,
                                    LootStackSink &sink) {
      *static_cast<std::string *>(user) = std::string(loc);
      sink(itemStack("minecraft:diamond", 3));
      sink(itemStack("minecraft:emerald", 2));
    };
    params.dynamicDropUserData = &capturedLoc;
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(params, LootRng(&rng), &reg);
    const auto drops = reg.find("test:dynamic")->getRandomItems(ctx);
    assert(capturedLoc == "minecraft:contents");
    assert(drops.size() == 2);
    assert(drops[0].id == "minecraft:diamond" && drops[0].count == 3);
    assert(drops[1].id == "minecraft:emerald" && drops[1].count == 2);
  }
}

void testLt1FunctionsAndTodoMarkers() {
  LootTableRegistry reg;
  std::string err;
  assert(reg.loadSingleJson("test:funcs", R"({
    "pools": [
      {
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:book",
          "functions": [
            { "function": "minecraft:enchant_randomly", "options": "#minecraft:on_random_loot" },
            { "function": "minecraft:set_enchantments", "enchantments": { "minecraft:sharpness": 2 }, "add": true }
          ]
        }]
      },
      {
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:iron_pickaxe",
          "functions": [
            { "function": "minecraft:set_damage", "damage": 0.25, "add": false },
            { "function": "minecraft:set_damage", "damage": 0.25, "add": true }
          ]
        }]
      },
      {
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:potion",
          "functions": [
            { "function": "minecraft:set_potion", "id": "minecraft:fire_resistance" }
          ]
        }]
      },
      {
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:cobblestone",
          "functions": [
            { "function": "minecraft:explosion_decay" }
          ]
        }]
      }
    ]
  })", err));

  LootParams params;
  worldgen::XoroshiroRandomSource rng(2026);
  LootContext ctx(params, LootRng(&rng), &reg);
  const auto drops = reg.find("test:funcs")->getRandomItems(ctx);
  assert(drops.size() == 4);
  assert(drops[0].id == "minecraft:enchanted_book");
  assert(drops[0].components != nullptr);
  assert(!drops[0].components->storedEnchantments.empty());
  assert(drops[0].components->storedEnchantments.at("minecraft:sharpness") >= 2);

  // iron_pickaxe: maxDamage=250; after 0.25 then +0.25 => remaining=0.5 => damage=floor(0.5*250)=125 (approx due to float floor on intermediate)
  assert(drops[1].id == "minecraft:iron_pickaxe");
  assert(drops[1].damageValue() > 0 && drops[1].damageValue() < drops[1].maxDamage());

  assert(drops[2].id == "minecraft:potion");
  assert(drops[2].components != nullptr &&
         drops[2].components->potionId == "minecraft:fire_resistance");

  // explosion_decay is LT-2 TODO -> must explicitly record unsupported function
  assert(drops[3].id == "minecraft:cobblestone");
  assert(ctx.unsupportedFunctionCount() == 1);
}

void testDataPackOverlay() {
  TempDir tmp;
  const auto packLow = tmp.path / "pack_low";
  const auto packHigh = tmp.path / "pack_high";
  writeTextFile(packLow / "data" / "minecraft" / "loot_table" / "gameplay" /
                    "piglin_bartering.json",
                R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})");
  writeTextFile(packHigh / "data" / "minecraft" / "loot_table" / "gameplay" /
                    "piglin_bartering.json",
                R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:golden_apple"}]}]})");
  writeTextFile(packLow / "data" / "custom" / "loot_table" / "gift.json",
                R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:cookie"}]}]})");

  LootTableRegistry reg;
  const std::vector<std::filesystem::path> packs{packLow, packHigh};
  assert(reg.load(discoverDefaultLootDirectory(), packs));
  assert(reg.size() == 1327); // 1326 vanilla + 1 custom

  LootParams params;
  worldgen::XoroshiroRandomSource rng(1);
  LootContext ctx(params, LootRng(&rng), &reg);
  const auto items =
      reg.find("minecraft:gameplay/piglin_bartering")->getRandomItems(ctx);
  assert(items.size() == 1 && items[0].id == "minecraft:golden_apple");

  const auto customItems = reg.find("custom:gift")->getRandomItems(ctx);
  assert(customItems.size() == 1 && customItems[0].id == "minecraft:cookie");
}

void testRandomSequencesAndPersistence() {
  // Exact 26.1 RandomSequence.seedForKey + XoroshiroRandomSource parity check
  const auto keyHash =
      RandomSequence::seedForKey("minecraft:gameplay/piglin_bartering");
  const auto directMd5 = worldgen::random_support::seedFromHashOf(
      "minecraft:gameplay/piglin_bartering");
  assert(keyHash == directMd5);

  const std::int64_t worldSeed = 123456789012345LL;
  const auto unmixed =
      worldgen::random_support::upgradeSeedTo128bitUnmixed(worldSeed);
  const auto expectedSeed = unmixed.xorWith(keyHash).mixed();
  worldgen::XoroshiroRandomSource expectedRng(expectedSeed);

  RandomSequences seqs;
  assert(!seqs.dirty());
  auto seqRng = seqs.get("minecraft:gameplay/piglin_bartering", worldSeed);
  assert(!seqs.dirty()); // DirtyMarkingRandomSource marks dirty upon consumption
  for (int i = 0; i < 10; ++i) {
    assert(seqRng.nextLong() == expectedRng.nextLong());
  }
  assert(seqs.dirty());

  // Salt / includeWorldSeed / includeSequenceId flags
  RandomSequences customSeqs(42, false, false);
  auto rA = customSeqs.get("minecraft:a", 99999);
  auto rB = customSeqs.get("minecraft:b", 11111);
  assert(rA.nextLong() == rB.nextLong()); // ignores both worldSeed and key -> same salt=42

  // Persistence round-trip at data/minecraft/random_sequences.dat
  TempDir tmp;
  const auto savePath = randomSequencesPath(tmp.path);
  assert(seqs.saveIfDirty(savePath));
  assert(!seqs.dirty());
  assert(!seqs.saveIfDirty(savePath)); // clean -> returns false
  assert(std::filesystem::exists(savePath));

  RandomSequences reloaded = RandomSequences::load(savePath);
  assert(!reloaded.dirty());
  assert(reloaded.size() == 1);
  auto reloadedRng =
      reloaded.get("minecraft:gameplay/piglin_bartering", worldSeed);
  assert(reloadedRng.nextLong() == expectedRng.nextLong());
  assert(reloadedRng.nextInt(469) == expectedRng.nextInt(469));

  // ServerWorldSet integration round-trip
  const auto worldDir = tmp.path / "srv_world";
  assert(ensureWorldDirectory(worldDir, 26100));
  {
    ServerWorldSet sws = ServerWorldSet::open(worldDir);
    auto *ow = sws.overworld();
    assert(ow && ow->world);
    const auto barter = rollPiglinBarterLoot(*ow->world);
    assert(barter.size() == 1 && !barter[0].empty());
    sws.saveMetadataAndTickets();
    assert(std::filesystem::exists(randomSequencesPath(worldDir)));
  }
  {
    ServerWorldSet sws2 = ServerWorldSet::open(worldDir);
    assert(sws2.randomSequences().find("minecraft:gameplay/piglin_bartering") !=
           nullptr);
  }
}

void testPiglinBarteringWorldE2E() {
  World w1;
  w1.setSeed(424242);
  World w2;
  w2.setSeed(424242);
  World w3;
  w3.setSeed(999999);

  for (int i = 0; i < 20; ++i) {
    const auto d1 = rollPiglinBarterLoot(w1);
    const auto d2 = rollPiglinBarterLoot(w2);
    assert(d1.size() == 1 && d2.size() == 1);
    assert(d1[0] == d2[0]);
  }

  bool anyDiff = false;
  for (int i = 0; i < 20; ++i) {
    const auto d1 = rollPiglinBarterLoot(w1);
    const auto d3 = rollPiglinBarterLoot(w3);
    if (!(d1[0] == d3[0]))
      anyDiff = true;
  }
  assert(anyDiff);
}

} // namespace

int main() {
  testAll1326VanillaTablesParse();
  testNumberProvidersAndIntRange();
  testEntriesWeightsAlternativesCyclesTagDynamicSplitter();
  testLt1FunctionsAndTodoMarkers();
  testDataPackOverlay();
  testRandomSequencesAndPersistence();
  testPiglinBarteringWorldE2E();
  std::cout << "loot_tests ok\n";
  return 0;
}
