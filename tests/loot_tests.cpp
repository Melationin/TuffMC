#include "redstone/world/block/block.hpp"
#include "redstone/world/block/entity/block_entity.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/mob/livestock.hpp"
#include "redstone/world/entity/mob/slime.hpp"
#include "redstone/world/entity/mob/overworld_monsters.hpp"
#include "redstone/world/entity/player.hpp"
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
  assert(diag.supportedConditionNodes == 1545);
  assert(diag.todoConditionNodes == 0);
  assert(diag.supportedFunctionNodes > 0);
  // Only the 6 LT-5 long-tail functions remain deferred (6 + 3 + 3 + 3 + 3 + 1 = 19 nodes)
  assert(diag.todoFunctionNodes == 19);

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

  // 2. Empty + Alternatives (first matching child wins; unknown condition returns false)
  assert(reg.loadSingleJson("test:alternatives", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{
        "type": "minecraft:alternatives",
        "children": [
          { "type": "minecraft:item", "name": "minecraft:bedrock",
            "conditions": [{ "condition": "test:unknown_condition" }] },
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
            { "function": "minecraft:set_name", "name": "Custom", "target": "item_name" }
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

  // set_name is LT-5 TODO -> must explicitly record unsupported function
  assert(drops[3].id == "minecraft:cobblestone");
  assert(ctx.unsupportedFunctionCount() == 1);
}

void testLt2BlockTablesAndToolEnchantments() {
  const auto &reg = defaultLootTableRegistry();

  // 1. Diamond ore / Coal ore / Redstone ore: plain vs Silk Touch vs Fortune III
  const LootTable *diamondOre = reg.find("minecraft:blocks/diamond_ore");
  const LootTable *coalOre = reg.find("minecraft:blocks/coal_ore");
  const LootTable *redstoneOre = reg.find("minecraft:blocks/redstone_ore");
  assert(diamondOre && coalOre && redstoneOre);

  ItemStack plainPick = itemStack("minecraft:diamond_pickaxe", 1);
  ItemStack silkPick =
      withItemEnchantment(plainPick, "minecraft:silk_touch", 1);
  ItemStack fortunePick =
      withItemEnchantment(plainPick, "minecraft:fortune", 3);

  {
    LootParams p;
    p.tool = &plainPick;
    worldgen::XoroshiroRandomSource rng(100);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = diamondOre->getRandomItems(ctx);
    assert(ctx.unsupportedConditionCount() == 0);
    assert(ctx.unsupportedFunctionCount() == 0);
    assert(drops.size() == 1 && drops[0].id == "minecraft:diamond" &&
           drops[0].count == 1);
  }
  {
    LootParams p;
    p.tool = &silkPick;
    worldgen::XoroshiroRandomSource rng(100);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = diamondOre->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:diamond_ore" &&
           drops[0].count == 1);
  }
  {
    int maxDiamond = 0;
    int maxCoal = 0;
    int maxRedstone = 0;
    for (int seed = 1; seed <= 60; ++seed) {
      LootParams p;
      p.tool = &fortunePick;
      worldgen::XoroshiroRandomSource rng1(seed);
      LootContext c1(p, LootRng(&rng1), &reg);
      const auto d = diamondOre->getRandomItems(c1);
      assert(d.size() == 1 && d[0].id == "minecraft:diamond");
      maxDiamond = std::max(maxDiamond, d[0].count);

      worldgen::XoroshiroRandomSource rng2(seed);
      LootContext c2(p, LootRng(&rng2), &reg);
      const auto c = coalOre->getRandomItems(c2);
      assert(c.size() == 1 && c[0].id == "minecraft:coal");
      maxCoal = std::max(maxCoal, c[0].count);

      worldgen::XoroshiroRandomSource rng3(seed);
      LootContext c3(p, LootRng(&rng3), &reg);
      const auto r = redstoneOre->getRandomItems(c3);
      assert(r.size() == 1 && r[0].id == "minecraft:redstone");
      maxRedstone = std::max(maxRedstone, r[0].count);
    }
    assert(maxDiamond > 1 && maxDiamond <= 4); // ore_drops Fortune III -> up to 4
    assert(maxCoal > 1 && maxCoal <= 4);       // ore_drops Fortune III -> up to 4
    assert(maxRedstone > 5 && maxRedstone <= 8); // uniform(4,5) + uniform_bonus_count(1)*3 -> up to 8
  }

  // 2. Wheat: block_state_property(age=7) + binomial_with_bonus_count
  const LootTable *wheat = reg.find("minecraft:blocks/wheat");
  assert(wheat);
  {
    LootParams youngParams;
    youngParams.blockState =
        BlockState("minecraft:wheat", {{"age", "3"}});
    worldgen::XoroshiroRandomSource rng(42);
    LootContext ctx(youngParams, LootRng(&rng), &reg);
    const auto drops = wheat->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:wheat_seeds");
  }
  {
    LootParams matureParams;
    matureParams.blockState =
        BlockState("minecraft:wheat", {{"age", "7"}});
    matureParams.tool = &fortunePick;
    int totalSeeds = 0;
    bool sawWheat = false;
    for (int s = 1; s <= 20; ++s) {
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(matureParams, LootRng(&rng), &reg);
      for (const auto &st : wheat->getRandomItems(ctx)) {
        if (st.id == "minecraft:wheat")
          sawWheat = true;
        if (st.id == "minecraft:wheat_seeds")
          totalSeeds += st.count;
      }
    }
    assert(sawWheat);
    assert(totalSeeds > 20);
  }

  // 3. Oak leaves: shears (match_tool) vs table_bonus (saplings/apples)
  const LootTable *oakLeaves = reg.find("minecraft:blocks/oak_leaves");
  assert(oakLeaves);
  {
    ItemStack shears = itemStack("minecraft:shears", 1);
    LootParams p;
    p.tool = &shears;
    worldgen::XoroshiroRandomSource rng(7);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = oakLeaves->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:oak_leaves");
  }
  {
    int saplings = 0;
    int apples = 0;
    for (int s = 1; s <= 400; ++s) {
      LootParams p;
      p.tool = &fortunePick; // Fortune III: sapling chance=0.1, apple=0.008333
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : oakLeaves->getRandomItems(ctx)) {
        if (st.id == "minecraft:oak_sapling")
          saplings += st.count;
        if (st.id == "minecraft:apple")
          apples += st.count;
      }
    }
    assert(saplings > 10);
    assert(apples >= 1);
  }

  // 4. Glowstone: limit_count(1..4) even with Fortune III
  const LootTable *glowstone = reg.find("minecraft:blocks/glowstone");
  assert(glowstone);
  for (int s = 1; s <= 30; ++s) {
    LootParams p;
    p.tool = &fortunePick;
    worldgen::XoroshiroRandomSource rng(s);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = glowstone->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:glowstone_dust");
    assert(drops[0].count >= 1 && drops[0].count <= 4);
  }

  // 5. Explosion survival & explosion_decay
  const LootTable *stone = reg.find("minecraft:blocks/stone");
  assert(stone);
  {
    // explosion_decay: stone has explosion_decay? Wait: stone drops cobblestone with survives_explosion.
    // Test glowstone (has explosion_decay) & stone (survives_explosion).
    int stoneDrops = 0;
    int glowCountSum = 0;
    for (int s = 1; s <= 200; ++s) {
      LootParams p;
      p.explosionRadius = 4.0f; // 25% survival
      worldgen::XoroshiroRandomSource r1(s);
      LootContext c1(p, LootRng(&r1), &reg);
      stoneDrops += static_cast<int>(stone->getRandomItems(c1).size());

      worldgen::XoroshiroRandomSource r2(s);
      LootContext c2(p, LootRng(&r2), &reg);
      for (const auto &st : glowstone->getRandomItems(c2))
        glowCountSum += st.count;
    }
    assert(stoneDrops > 20 && stoneDrops < 100);
    assert(glowCountSum > 50 && glowCountSum < 300);

    // Without explosionRadius -> 100% survival
    LootParams noExp;
    worldgen::XoroshiroRandomSource r3(1);
    LootContext c3(noExp, LootRng(&r3), &reg);
    assert(stone->getRandomItems(c3).size() == 1);
  }
}

void testLt2MobTablesAndConditions() {
  const auto &reg = defaultLootTableRegistry();
  World world;
  world.setSeed(2026);

  // 1. Iron golem: 3-5 iron_ingot + 0-2 poppy
  const LootTable *golemTable = reg.find("minecraft:entities/iron_golem");
  assert(golemTable);
  for (int s = 1; s <= 30; ++s) {
    LootParams p;
    worldgen::XoroshiroRandomSource rng(s);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = golemTable->getRandomItems(ctx);
    int ingots = 0, poppies = 0;
    for (const auto &st : drops) {
      if (st.id == "minecraft:iron_ingot")
        ingots += st.count;
      else if (st.id == "minecraft:poppy")
        poppies += st.count;
    }
    assert(ingots >= 3 && ingots <= 5);
    assert(poppies >= 0 && poppies <= 2);
  }

  // 2. Cow / Pig / Chicken with is_on_fire & direct_attacker fire_aspect -> furnace_smelt
  auto cow = createMob(world, "minecraft:cow");
  auto pig = createMob(world, "minecraft:pig");
  auto chicken = createMob(world, "minecraft:chicken");
  assert(cow && pig && chicken);

  // Raw drops (not on fire)
  {
    LootParams p;
    p.thisEntity = cow.get();
    worldgen::XoroshiroRandomSource rng(12);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawRawBeef = false;
    for (const auto &st :
         reg.find("minecraft:entities/cow")->getRandomItems(ctx)) {
      if (st.id == "minecraft:beef")
        sawRawBeef = true;
      assert(st.id != "minecraft:cooked_beef");
    }
    assert(sawRawBeef);
  }

  // Burning cow -> cooked_beef via entity_properties(flags.is_on_fire) + furnace_smelt
  cow->igniteForSeconds(5.0f);
  {
    LootParams p;
    p.thisEntity = cow.get();
    worldgen::XoroshiroRandomSource rng(12);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawCookedBeef = false;
    for (const auto &st :
         reg.find("minecraft:entities/cow")->getRandomItems(ctx)) {
      if (st.id == "minecraft:cooked_beef")
        sawCookedBeef = true;
      assert(st.id != "minecraft:beef");
    }
    assert(sawCookedBeef);
  }

  // Chicken killed by direct_attacker wielding Fire Aspect (#minecraft:smelts_loot) -> cooked_chicken
  auto killer = createMob(world, "minecraft:zombie");
  assert(killer);
  ItemStack fireSword = withItemEnchantment(
      itemStack("minecraft:iron_sword", 1), "minecraft:fire_aspect", 1);
  killer->setItemSlot(EquipmentSlot::MainHand, fireSword);
  {
    LootParams p;
    p.thisEntity = chicken.get();
    p.directAttackingEntity = killer.get();
    p.attackingEntity = killer.get();
    worldgen::XoroshiroRandomSource rng(15);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawCookedChicken = false;
    for (const auto &st :
         reg.find("minecraft:entities/chicken")->getRandomItems(ctx)) {
      if (st.id == "minecraft:cooked_chicken")
        sawCookedChicken = true;
      assert(st.id != "minecraft:chicken");
    }
    assert(sawCookedChicken);
  }

  // 3. Killed by player + Looting III (enchanted_count_increase + random_chance_with_enchanted_bonus)
  auto player = std::make_shared<ServerPlayer>(world, Vec3{}, "Tester");
  ItemStack lootingSword = withItemEnchantment(
      itemStack("minecraft:diamond_sword", 1), "minecraft:looting", 3);
  player->setItemSlot(EquipmentSlot::MainHand, lootingSword);

  // Wither skeleton skull: unenchanted=0.025, Looting III = 0.035 + 2*0.01 = 0.055; coal boosted by Looting
  const LootTable *witherSkel = reg.find("minecraft:entities/wither_skeleton");
  assert(witherSkel);
  {
    int skulls = 0;
    int maxCoal = 0;
    for (int s = 1; s <= 300; ++s) {
      LootParams p;
      p.attackingEntity = player.get();
      p.lastDamagePlayer = player.get();
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : witherSkel->getRandomItems(ctx)) {
        if (st.id == "minecraft:wither_skeleton_skull")
          skulls += st.count;
        if (st.id == "minecraft:coal")
          maxCoal = std::max(maxCoal, st.count);
      }
    }
    assert(skulls >= 3); // ~16.5 expected out of 300
    assert(maxCoal > 1); // Looting III increases coal count beyond 1
  }

  // Zombie iron_ingot requires killed_by_player -> absent when lastDamagePlayer==nullptr
  const LootTable *zombieTable = reg.find("minecraft:entities/zombie");
  assert(zombieTable);
  {
    bool sawRareDrop = false;
    for (int s = 1; s <= 200; ++s) {
      LootParams p;
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : zombieTable->getRandomItems(ctx)) {
        if (st.id == "minecraft:iron_ingot" || st.id == "minecraft:carrot" ||
            st.id == "minecraft:potato") {
          sawRareDrop = true;
        }
      }
    }
    assert(!sawRareDrop);
  }

  // 4. Creeper killed by skeleton (#minecraft:skeletons) -> drops music disc
  auto skeleton = createMob(world, "minecraft:skeleton");
  assert(skeleton);
  {
    LootParams p;
    p.attackingEntity = skeleton.get();
    worldgen::XoroshiroRandomSource rng(5);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawDisc = false;
    for (const auto &st :
         reg.find("minecraft:entities/creeper")->getRandomItems(ctx)) {
      if (itemHasTag(st.id, "minecraft:creeper_drop_music_discs")
              .value_or(false)) {
        sawDisc = true;
      }
    }
    assert(sawDisc);
  }

  // 5. Magma cube size >= 2 vs size == 1 vs killed by Frog -> damage_source_properties + type_specific(slime) + inverted
  auto magmaCube = std::dynamic_pointer_cast<MagmaCube>(
      createMob(world, "minecraft:magma_cube"));
  auto frog = createMob(world, "minecraft:frog");
  assert(magmaCube && frog);
  magmaCube->setSize(2, true);
  DamageSource frogDmg =
      DamageSource::fromKind(DamageKind::MobAttack, frog.get(), frog.get());
  {
    LootParams p;
    p.thisEntity = magmaCube.get();
    p.origin = Vec3{0.0, 64.0, 0.0};
    p.damageSource = &frogDmg;
    worldgen::XoroshiroRandomSource rng(9);
    LootContext ctx(p, LootRng(&rng), &reg);
    // Frog kill suppresses magma_cream via inverted(damage_source_properties(frog))
    for (const auto &st :
         reg.find("minecraft:entities/magma_cube")->getRandomItems(ctx)) {
      assert(st.id != "minecraft:magma_cream");
    }
  }
  {
    DamageSource playerDmg = DamageSource::fromKind(
        DamageKind::PlayerAttack, player.get(), player.get());
    LootParams p;
    p.thisEntity = magmaCube.get();
    p.origin = Vec3{0.0, 64.0, 0.0};
    p.damageSource = &playerDmg;
    bool sawMagmaCream = false;
    for (int s = 1; s <= 30; ++s) {
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st :
           reg.find("minecraft:entities/magma_cube")->getRandomItems(ctx)) {
        if (st.id == "minecraft:magma_cream")
          sawMagmaCream = true;
      }
    }
    assert(sawMagmaCream);

    // Tiny magma_cube (size 1) drops no magma_cream
    magmaCube->setSize(1, true);
    for (int s = 1; s <= 30; ++s) {
      worldgen::XoroshiroRandomSource rng(s);
      LootContext ctx(p, LootRng(&rng), &reg);
      assert(reg.find("minecraft:entities/magma_cube")
                 ->getRandomItems(ctx)
                 .empty());
    }
  }

  // Turtle killed by lightning (damage_source_properties: is_lightning) -> bowl
  {
    DamageSource lightningDmg =
        DamageSource::fromKind(DamageKind::LightningBolt);
    LootParams p;
    p.origin = Vec3{0.0, 64.0, 0.0};
    p.damageSource = &lightningDmg;
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawBowl = false;
    for (const auto &st :
         reg.find("minecraft:entities/turtle")->getRandomItems(ctx)) {
      if (st.id == "minecraft:bowl")
        sawBowl = true;
    }
    assert(sawBowl);
  }

  // 6. Ghast killed by fireball (damage_source_properties: direct_entity=fireball, is_projectile=true)
  auto fireball = createEntityById(world, "minecraft:fireball");
  assert(fireball);
  DamageSource fireballDmg = DamageSource::fromKind(
      DamageKind::Projectile, player.get(), fireball.get());
  {
    LootParams p;
    p.origin = Vec3{0.0, 70.0, 0.0};
    p.damageSource = &fireballDmg;
    p.lastDamagePlayer = player.get();
    worldgen::XoroshiroRandomSource rng(3);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawDisc = false;
    for (const auto &st :
         reg.find("minecraft:entities/ghast")->getRandomItems(ctx)) {
      if (st.id == "minecraft:music_disc_tears")
        sawDisc = true;
    }
    assert(sawDisc);
  }

  // 7. Sheep color + sheared predicate (entities/sheep)
  auto sheep =
      std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
  assert(sheep);
  sheep->setColor(14); // red
  sheep->setSheared(false);
  {
    LootParams p;
    p.thisEntity = sheep.get();
    worldgen::XoroshiroRandomSource rng(11);
    LootContext ctx(p, LootRng(&rng), &reg);
    bool sawRedWool = false;
    for (const auto &st :
         reg.find("minecraft:entities/sheep")->getRandomItems(ctx)) {
      if (st.id == "minecraft:red_wool")
        sawRedWool = true;
    }
    assert(sawRedWool);
  }
}

void testLt2CopyStateCopyComponentsLocationAndEnchantLevels() {
  const auto &reg = defaultLootTableRegistry();

  // 1. copy_state on beehive (honey_level = 5)
  const LootTable *beehiveTable = reg.find("minecraft:blocks/beehive");
  assert(beehiveTable);
  {
    ItemStack silkPick = withItemEnchantment(
        itemStack("minecraft:diamond_pickaxe", 1), "minecraft:silk_touch", 1);
    LootParams p;
    p.tool = &silkPick;
    p.blockState = BlockState("minecraft:beehive", {{"honey_level", "5"}});
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = beehiveTable->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:beehive");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->blockState.at("honey_level") == "5");
  }

  // 2. copy_components on shulker_box (custom_name + container + lock) & decorated_pot (pot_decorations)
  const LootTable *shulkerTable =
      reg.find("minecraft:blocks/black_shulker_box");
  assert(shulkerTable);
  {
    auto chest = std::make_shared<ChestBlockEntity>(Pos{0, 64, 0});
    chest->items[0] = itemStack("minecraft:diamond", 5);
    chest->extraNbt = std::make_unique<nbt::Tag>();
    chest->extraNbt->type = 10;
    nbt::Tag cn;
    cn.type = 8;
    cn.text = "Stash";
    chest->extraNbt->compound.emplace("CustomName", std::move(cn));

    LootParams p;
    p.blockEntity = chest.get();
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = shulkerTable->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:black_shulker_box");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->customName == "Stash");
    assert(!drops[0].components->containerItems.empty());
    assert(drops[0].components->containerItems[0].id == "minecraft:diamond");
    assert(drops[0].components->containerItems[0].count == 5);
  }

  const LootTable *potTable = reg.find("minecraft:blocks/decorated_pot");
  assert(potTable);
  {
    nbt::Tag raw;
    raw.type = 10;
    nbt::Tag sherds;
    sherds.type = 9;
    sherds.listElementType = 8;
    for (const char *s : {"minecraft:brick", "minecraft:angler_pottery_sherd",
                          "minecraft:brick", "minecraft:brick"}) {
      nbt::Tag st;
      st.type = 8;
      st.text = s;
      sherds.list.push_back(std::move(st));
    }
    raw.compound.emplace("sherds", std::move(sherds));
    UnknownBlockEntity potBe(Pos{1, 64, 1}, "minecraft:decorated_pot",
                             std::move(raw));

    LootParams p;
    p.blockEntity = &potBe;
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = potTable->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:decorated_pot");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->extraComponents.contains(
        "minecraft:pot_decorations"));
  }

  // 3. location_check on tall_grass (upper vs lower half) + range property matcher
  const LootTable *tallGrass = reg.find("minecraft:blocks/tall_grass");
  assert(tallGrass);
  {
    World world;
    world.loadChunk(0, 0);
    world.rawSetBlock(Pos{4, 64, 4},
                      BlockState("minecraft:tall_grass", {{"half", "lower"}}));
    world.rawSetBlock(Pos{4, 65, 4},
                      BlockState("minecraft:tall_grass", {{"half", "upper"}}));
    ItemStack shears = itemStack("minecraft:shears", 1);

    LootParams p;
    p.world = &world;
    p.origin = Vec3{4.5, 64.5, 4.5};
    p.blockState = world.getBlock(Pos{4, 64, 4});
    p.tool = &shears;
    worldgen::XoroshiroRandomSource rng(2);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = tallGrass->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:short_grass" &&
           drops[0].count == 2);

    // Break upper block missing lower half -> drops nothing
    world.rawSetBlock(Pos{4, 64, 4}, airState());
    p.origin = Vec3{4.5, 65.5, 4.5};
    p.blockState = world.getBlock(Pos{4, 65, 4});
    LootContext ctxFail(p, LootRng(&rng), &reg);
    assert(tallGrass->getRandomItems(ctxFail).empty());
  }

  // 4. enchant_with_levels + all_of + inverted + random_chance + ranged block_state_property
  LootTableRegistry custom;
  std::string err;
  assert(custom.loadSingleJson("test:lt2_misc", R"({
    "pools": [
      {
        "rolls": 1,
        "conditions": [
          {
            "condition": "minecraft:all_of",
            "terms": [
              { "condition": "minecraft:random_chance", "chance": 1.0 },
              { "condition": "minecraft:inverted", "term": { "condition": "minecraft:killed_by_player" } },
              { "condition": "minecraft:block_state_property", "block": "minecraft:wheat", "properties": { "age": { "min": "5", "max": "7" } } }
            ]
          }
        ],
        "entries": [
          {
            "type": "minecraft:item",
            "name": "minecraft:diamond_sword",
            "functions": [
              { "function": "minecraft:enchant_with_levels", "levels": 30, "options": "#minecraft:on_random_loot" }
            ]
          }
        ]
      }
    ]
  })", err));
  {
    LootParams p;
    p.blockState = BlockState("minecraft:wheat", {{"age", "6"}});
    worldgen::XoroshiroRandomSource rng(99);
    LootContext ctx(p, LootRng(&rng), &custom);
    const auto drops = custom.find("test:lt2_misc")->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id == "minecraft:diamond_sword");
    assert(drops[0].components != nullptr &&
           !drops[0].components->enchantments.empty());
  }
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
  testLt2BlockTablesAndToolEnchantments();
  testLt2MobTablesAndConditions();
  testLt2CopyStateCopyComponentsLocationAndEnchantLevels();
  testDataPackOverlay();
  testRandomSequencesAndPersistence();
  testPiglinBarteringWorldE2E();
  std::cout << "loot_tests ok\n";
  return 0;
}
