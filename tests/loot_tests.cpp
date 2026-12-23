#include "tuff/core/json.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/loot/number_provider.hpp"
#include "tuff/world/loot/random_sequences.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace tuff;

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
  assert(diag.todoFunctionNodes == 0);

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

constexpr auto kIntMin = std::numeric_limits<std::int32_t>::min();
constexpr auto kIntMax = std::numeric_limits<std::int32_t>::max();

void testLootContextOwnershipAndNumericBoundaries() {
  LootTableRegistry registry;
  LootContext::Builder builder(LootParams{.luck = 2.5f});
  auto owned = builder.withRegistry(&registry).create();
  assert(owned.luck() == 2.5f);
  LootParams params{.luck = 1.0f};
  LootContext snapshot(params, LootRng(worldgen::LegacyRandomSource(0)));
  params.luck = 5.0f;
  assert(snapshot.luck() == 1.0f);

  constexpr int bound = 1073741825;
  Random rng(0);
  assert(rng.nextInt(bound) == 516548029); // The first two Java LCG samples reject.
  Random uniformRng(0);
  LootContext uniformCtx(LootParams{}, LootRng(&uniformRng));
  const auto uniform = NumberProvider::uniform(
      NumberProvider::constant(0.0f), NumberProvider::constant(1073741824.0f));
  assert(uniform.getInt(uniformCtx) == 516548029);
  const auto wide = NumberProvider::uniform(
      NumberProvider::constant(static_cast<float>(kIntMin)),
      NumberProvider::constant(static_cast<float>(kIntMax)));
  bool rejected = false;
  try {
    (void)wide.getInt(uniformCtx);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  assert(rejected); // Java's wrapped width is zero.

  assert(IntRange::range(5, 2).clamp(snapshot, 0) == 2);
  LevelBasedValueIR clamped;
  clamped.kind = LevelBasedValueIR::Kind::Clamped;
  clamped.a = 5;
  clamped.b = 2;
  assert(clamped.calculate(0) == 2.0f);

  World world;
  auto &tag = world.commandStorage["minecraft:loot_test"];
  tag = nbt::Tag::makeCompound();
  LootContext storageCtx(LootParams{.world = &world}, LootRng(&uniformRng));
  const auto provider = NumberProvider::storage("loot_test", "v");
  const auto assertStorage = [&](nbt::Tag value, int expected) {
    tag.put("v", std::move(value));
    assert(provider.getInt(storageCtx) == expected);
  };
  assertStorage(nbt::Tag::makeByte(-1), -1);
  assertStorage(nbt::Tag::makeShort(-200), -200);
  assertStorage(nbt::Tag::makeInt(kIntMin), kIntMin);
  assertStorage(nbt::Tag::makeLong(0x1FFFFFFFFLL), -1);
  assertStorage(nbt::Tag::makeFloat(-1.75f), -1);
  assertStorage(nbt::Tag::makeDouble(2147483648.0), kIntMax);
  assertStorage(nbt::Tag::makeDouble(-2147483649.0), kIntMin);
  assertStorage(nbt::Tag::makeDouble(std::numeric_limits<double>::quiet_NaN()), 0);

  const auto sum = [](float value) {
    return NumberProvider::sum({NumberProvider::constant(value)});
  };
  assert(sum(-1.25f).getInt(snapshot) == -2);
  assert(sum(2147483648.0f).getInt(snapshot) == kIntMax);
  assert(sum(-std::numeric_limits<float>::infinity()).getInt(snapshot) == kIntMin);
  assert(sum(std::numeric_limits<float>::quiet_NaN()).getInt(snapshot) == 0);
}

void testCheckedLootJsonIntegers() {
  LootTableRegistry registry;
  std::string error;
  for (const bool exact : {false, true}) {
    const auto doc = JsonDoc::parse(
        "[2147483648.0,-2147483649.0,9223372036854775808.0,"
        "-9223372036854777856.0,-9223372036854775808.0,1.75]", &error, exact);
    assert(doc);
    const auto values = doc.root();
    for (const std::size_t i : {0u, 1u})
      assert(values.at(i).asInt(91) == 91);
    for (const std::size_t i : {2u, 3u})
      assert(values.at(i).asInt64(91) == 91);
    assert(values.at(4).asInt64(91) == std::numeric_limits<std::int64_t>::min());
    assert(values.at(5).asInt(91) == 1 && values.at(5).asInt64(91) == 1);
  }
  const auto belowMin = JsonDoc::parse("-9223372036854775809", &error, true);
  assert(belowMin && belowMin.root().asInt64(91) == 91);
  const auto exponents = JsonDoc::parse("[1e-400,-1e-400,1e309,-1e309]", &error, true);
  assert(exponents && exponents.root().at(0).tryDouble() == 0.0);
  assert(std::signbit(exponents.root().at(1).asDouble(1.0)));
  assert(!exponents.root().at(2).tryDouble() && !exponents.root().at(3).tryDouble());
  const std::string deepUnused = R"({"pools":[{"rolls":1e-400,"entries":[]}],"unused":)" +
                                 std::string(32000, '[') + "1e309,1e-400" +
                                 std::string(32000, ']') + "}";
  assert(registry.loadSingleJson("test:unused", deepUnused, error));
  assert(!registry.loadSingleJson("test:overflow_rolls",
      R"({"pools":[{"rolls":1e309,"entries":[]}]})", error));
  assert(registry.loadSingleJson("test:weights", R"({"pools":[{"rolls":1,
    "entries":[{"type":"minecraft:empty","weight":2147483647,"quality":-2147483648}]}]})",
                                 error));
  const auto &entry = registry.find("test:weights")->pools[0].entries[0];
  assert(entry.weight == kIntMax && entry.quality == kIntMin);
  for (std::string_view literal : {"2147483648", "-2147483649",
                                   "2147483647.00000001", "1.5", "1e309"}) {
    const std::string json = R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:empty","weight":)" +
                             std::string(literal) + "}]}]}";
    assert(!registry.loadSingleJson("test:bad_weight", json, error));
  }

  LootConditionNode condition;
  assert(parseLootPredicateJson(R"({"condition":"minecraft:time_check","clock":"minecraft:overworld",
    "period":9223372036854775807,"value":2147483647})", condition, error));
  assert(condition.timePeriod == std::numeric_limits<std::int64_t>::max());
  assert(!parseLootPredicateJson(R"({"condition":"minecraft:time_check","clock":"minecraft:overworld",
    "period":9223372036854775808,"value":0})", condition, error));
  assert(!parseLootPredicateJson(R"({"condition":"minecraft:time_check",
    "value":0})", condition, error));
  assert(!parseLootPredicateJson(R"({"condition":"minecraft:time_check",
    "clock":"minecraft:overworld","value":2147483648})", condition, error));
  assert(!parseLootPredicateJson(R"({"condition":"minecraft:location_check",
    "offsetX":-2147483649})", condition, error));

  std::vector<LootFunctionNode> functions;
  assert(parseLootItemModifierJson(R"({"function":"minecraft:set_loot_table",
    "name":"test:loot","seed":-9223372036854775808})", functions, error));
  assert(functions[0].lootTableSeed == std::numeric_limits<std::int64_t>::min());
  assert(parseLootItemModifierJson(R"({"function":"minecraft:set_loot_table",
    "name":"test:loot","seed":9.223372036854775807e18})", functions, error));
  assert(functions[0].lootTableSeed == std::numeric_limits<std::int64_t>::max());
  assert(!parseLootItemModifierJson(R"({"function":"minecraft:set_loot_table",
    "name":"test:loot","seed":-9223372036854775809})", functions, error));
  assert(!parseLootItemModifierJson(R"({"function":"minecraft:set_fireworks",
    "flight_duration":2147483648})", functions, error));
  assert(!parseLootItemModifierJson(R"({"function":"minecraft:set_components",
    "components":{"minecraft:max_damage":2147483648}})", functions, error));
  assert(!parseLootItemModifierJson(R"({"function":"minecraft:set_count","count":
    {"type":"minecraft:enchantment_level","amount":
    {"type":"minecraft:clamped","value":1,"min":5,"max":2}}})",
                                    functions, error));
}

void testLootArithmeticAndLocationBoundaries() {
  Random rng(3);
  LootParams params{.luck = 1.0f};
  LootContext ctx(params, LootRng(&rng));
  const auto maxNumber = NumberProvider::constant(static_cast<float>(kIntMax));

  LootEntry weighted;
  weighted.weight = kIntMax;
  weighted.quality = kIntMax;
  assert(weighted.effectiveWeight(2.0f) == kIntMax);
  assert(weighted.effectiveWeight(std::numeric_limits<float>::quiet_NaN()) == 0);
  weighted.type = LootEntry::Type::Item;
  weighted.itemName = "minecraft:stone";
  LootPool pool;
  pool.entries = {weighted, weighted};
  int count = 0;
  LootStackSink sink{&count, [](void *out, ItemStack) {
                       ++*static_cast<int *>(out);
                     }};
  pool.addRandomItems(ctx, sink);
  assert(count == 0); // Wrapped total weight is negative.
  pool.entries.pop_back();
  pool.bonusRolls = maxNumber;
  pool.addRandomItems(ctx, sink);
  assert(count == 0); // One roll plus INT_MAX wraps negative.
  pool.bonusRolls = NumberProvider::constant(0);
  pool.addRandomItems(ctx, sink);
  assert(count == 1);

  ItemStack stone = itemStack("minecraft:stone", 1);
  LootFunctionNode fn;
  fn.kind = LootFunctionNode::Kind::SetCount;
  fn.add = true;
  fn.numberValue = maxNumber;
  assert(applyLootFunction(fn, stone, ctx).empty());

  ItemComponentData toolData;
  toolData.getOrEmplace<ComponentId::Enchantments>()["minecraft:fortune"] = 1;
toolData.set<ComponentId::MaxDamage>(kIntMax);
  const ItemStack tool = withItemComponents(
      itemStack("minecraft:diamond_pickaxe", 1), std::move(toolData));
  params.tool = &tool;
  LootContext toolCtx(params, LootRng(&rng));
  fn = {};
  fn.kind = LootFunctionNode::Kind::SetDamage;
  assert(applyLootFunction(fn, tool, toolCtx).damageValue() == kIntMax);
  fn.numberValue = NumberProvider::constant(std::numeric_limits<float>::quiet_NaN());
  assert(applyLootFunction(fn, tool, toolCtx).damageValue() == 0);

  fn = {};
  fn.kind = LootFunctionNode::Kind::SetEnchantments;
  fn.add = true;
  fn.enchantments.emplace_back("minecraft:fortune", maxNumber);
  assert(applyLootFunction(fn, tool, toolCtx).enchantmentLevel("fortune") == 0);

  stone.count = kIntMax;
  fn = {};
  fn.kind = LootFunctionNode::Kind::ApplyBonus;
  fn.id = "minecraft:fortune";
  fn.bonusFormula = LootFunctionNode::BonusFormula::OreDrops;
  // Seed 3 selects a multiplier of 2.
  assert(applyLootFunction(fn, stone, toolCtx).empty());
  fn.bonusFormula = LootFunctionNode::BonusFormula::UniformBonusCount;
  fn.bonusMultiplier = 2;
  rng.setSeed(3);
  assert(applyLootFunction(fn, stone, toolCtx).empty());
  fn.bonusMultiplier = kIntMax;
  bool rejected = false;
  try {
    (void)applyLootFunction(fn, stone, toolCtx);
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  assert(rejected); // Wrapped bound is negative.
  fn.bonusFormula = LootFunctionNode::BonusFormula::BinomialWithBonusCount;
  fn.bonusProbability = 1.0f;
  assert(applyLootFunction(fn, stone, toolCtx).empty());
  fn.bonusExtra = kIntMax;
  assert(applyLootFunction(fn, stone, toolCtx).count == kIntMax);

  fn = {};
  fn.kind = LootFunctionNode::Kind::SetStewEffect;
  fn.stewEffects.push_back({"minecraft:night_vision", maxNumber});
  const ItemStack stew =
      applyLootFunction(fn, itemStack("minecraft:suspicious_stew", 1), ctx);
  const auto &effects = *stew.components->getExtra(
      "minecraft:suspicious_stew_effects");
  assert(effects.asList().front().get("duration")->asNumber() == -20);

  World world;
  auto killer = std::make_shared<ServerPlayer>(world, Vec3{}, "Tester");
  killer->setItemSlot(EquipmentSlot::MainHand, withItemEnchantment(
      itemStack("minecraft:diamond_sword", 1), "minecraft:looting", 1));
  LootContext killerCtx(LootParams{.attackingEntity = killer.get()},
                        LootRng(&rng));
  fn = {};
  fn.kind = LootFunctionNode::Kind::EnchantedCountIncrease;
  fn.id = "minecraft:looting";
  fn.numberValue = maxNumber;
  fn.limit = 64;
  assert(applyLootFunction(fn, itemStack("minecraft:stone", 1), killerCtx).empty());
  fn.numberValue = NumberProvider::constant(2);
  stone.count = -3;
  assert(applyLootFunction(fn, stone, killerCtx).count == 2);

  LootContext locationCtx(
      LootParams{.world = &world, .origin = Vec3{1.5, 64.0, -0.5}},
      LootRng(&rng));
  LootConditionNode location;
  location.kind = LootConditionNode::Kind::LocationCheck;
  location.offsetX = kIntMax;
  auto &predicate = location.locationPredicate.emplace();
  predicate.posX = DoubleBoundsIR{2147483648.5, 2147483648.5};
  assert(evaluateLootCondition(location, locationCtx));
  predicate.hasBlock = true;
  assert(!evaluateLootCondition(location, locationCtx)); // Saturated block is unloaded.
  assert((loot_detail::containingBlockPos({2147483648.5, -0.5, -2147483649.0}) ==
          Pos{kIntMax, -1, kIntMin}));

  const Vec3 distantOrigin{2147483648.5, 64.0, -2147483649.0};
  LootContext attributeCtx(LootParams{.world = &world, .origin = distantOrigin},
                           LootRng(&rng));
  const auto skyLightLevel =
      NumberProvider::environmentAttribute("minecraft:gameplay/sky_light_level");
  assert(skyLightLevel.getInt(attributeCtx) == 15 - world.skyDarken);

  LootContext mapCtx(LootParams{.origin = distantOrigin}, LootRng(&rng));
  fn = {};
  fn.kind = LootFunctionNode::Kind::ExplorationMap;
  const ItemStack map =
      applyLootFunction(fn, itemStack("minecraft:map", 1), mapCtx);
  assert(map.is(Items::FILLED_MAP));
  const auto &decorations =
      *map.components->getExtra("minecraft:map_decorations");
  assert(decorations.get("+")->get("x")->asReal() == kIntMax);
  assert(decorations.get("+")->get("z")->asReal() == kIntMin);
}

void testAcyclicLootTableNestingLimit() {
  std::vector<std::shared_ptr<LootTable>> chain;
  for (std::size_t i = 0; i <= LootContext::kMaxLootTableNestingDepth; ++i)
    chain.push_back(std::make_shared<LootTable>());
  for (std::size_t i = 0; i < chain.size(); ++i) {
    auto &entry = chain[i]->pools.emplace_back().entries.emplace_back();
    if (i + 1 < chain.size()) {
      entry.type = LootEntry::Type::LootTable;
      entry.inlineTable = chain[i + 1];
    } else {
      entry.type = LootEntry::Type::Item;
      entry.itemName = "minecraft:stone";
    }
  }
  LootContext ctx(LootParams{}, LootRng(worldgen::LegacyRandomSource(0)));
  chain.back()->id = "test:too_deep";
  std::ostringstream diagnostics;
  auto *previous = std::clog.rdbuf(diagnostics.rdbuf());
  const auto drops = chain.front()->getRandomItems(ctx);
  std::clog.rdbuf(previous);
  assert(drops.empty() && diagnostics.str().find("test:too_deep") != std::string::npos);
  assert(!ctx.hasVisitedTable(chain.front().get()));
  assert(ctx.cycleCount() == 0);
  assert(chain[1]->getRandomItems(ctx).size() == 1);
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
      assert(s.id() == "minecraft:diamond");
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
    assert(drops[0].id() == "minecraft:stone" && drops[0].count == 64);
    assert(drops[1].id() == "minecraft:stone" && drops[1].count == 64);
    assert(drops[2].id() == "minecraft:stone" && drops[2].count == 2);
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
    assert(drops[0].id() == "minecraft:emerald");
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
    assert(itemHasTag(oneDisc[0].id(), "minecraft:creeper_drop_music_discs")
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
    assert(drops[0].id() == "minecraft:diamond" && drops[0].count == 3);
    assert(drops[1].id() == "minecraft:emerald" && drops[1].count == 2);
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
  assert(drops[0].id() == "minecraft:enchanted_book");
  assert(drops[0].components != nullptr);
  assert(drops[0].components->get<ComponentId::StoredEnchantments>() && !drops[0].components->get<ComponentId::StoredEnchantments>()->empty());
assert(drops[0].components->get<ComponentId::StoredEnchantments>()->at("minecraft:sharpness") >= 2);

  // iron_pickaxe: maxDamage=250; after 0.25 then +0.25 => remaining=0.5 => damage=floor(0.5*250)=125 (approx due to float floor on intermediate)
  assert(drops[1].id() == "minecraft:iron_pickaxe");
  assert(drops[1].damageValue() > 0 && drops[1].damageValue() < drops[1].maxDamage());

  assert(drops[2].id() == "minecraft:potion");
  assert(drops[2].components != nullptr &&
         drops[2].components->get<ComponentId::PotionContents>() && drops[2].components->get<ComponentId::PotionContents>()->potionId == "minecraft:fire_resistance");

  // set_name is now implemented (LT-5) -> sets itemName without recording unsupported
  assert(drops[3].id() == "minecraft:cobblestone");
  assert(drops[3].components != nullptr &&
         drops[3].components->itemNamePlain() == "Custom");
  assert(ctx.unsupportedFunctionCount() == 0);

  LootTableRegistry unknownReg;
  assert(unknownReg.loadSingleJson("test:unknown_fn", R"({
    "pools": [{
      "rolls": 1,
      "entries": [{
        "type": "minecraft:item",
        "name": "minecraft:stick",
        "functions": [{ "function": "test:nonexistent_fn" }]
      }]
    }]
  })", err));
  LootContext uCtx(params, LootRng(&rng), &unknownReg);
  const auto uDrops = unknownReg.find("test:unknown_fn")->getRandomItems(uCtx);
  assert(uDrops.size() == 1 && uCtx.unsupportedFunctionCount() == 1);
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:diamond" &&
           drops[0].count == 1);
  }
  {
    LootParams p;
    p.tool = &silkPick;
    worldgen::XoroshiroRandomSource rng(100);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = diamondOre->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id() == "minecraft:diamond_ore" &&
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
      assert(d.size() == 1 && d[0].id() == "minecraft:diamond");
      maxDiamond = std::max(maxDiamond, d[0].count);

      worldgen::XoroshiroRandomSource rng2(seed);
      LootContext c2(p, LootRng(&rng2), &reg);
      const auto c = coalOre->getRandomItems(c2);
      assert(c.size() == 1 && c[0].id() == "minecraft:coal");
      maxCoal = std::max(maxCoal, c[0].count);

      worldgen::XoroshiroRandomSource rng3(seed);
      LootContext c3(p, LootRng(&rng3), &reg);
      const auto r = redstoneOre->getRandomItems(c3);
      assert(r.size() == 1 && r[0].id() == "minecraft:redstone");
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:wheat_seeds");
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
        if (st.id() == "minecraft:wheat")
          sawWheat = true;
        if (st.id() == "minecraft:wheat_seeds")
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:oak_leaves");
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
        if (st.id() == "minecraft:oak_sapling")
          saplings += st.count;
        if (st.id() == "minecraft:apple")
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:glowstone_dust");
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
      if (st.id() == "minecraft:iron_ingot")
        ingots += st.count;
      else if (st.id() == "minecraft:poppy")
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
      if (st.id() == "minecraft:beef")
        sawRawBeef = true;
      assert(st.id() != "minecraft:cooked_beef");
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
      if (st.id() == "minecraft:cooked_beef")
        sawCookedBeef = true;
      assert(st.id() != "minecraft:beef");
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
      if (st.id() == "minecraft:cooked_chicken")
        sawCookedChicken = true;
      assert(st.id() != "minecraft:chicken");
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
        if (st.id() == "minecraft:wither_skeleton_skull")
          skulls += st.count;
        if (st.id() == "minecraft:coal")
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
        if (st.id() == "minecraft:iron_ingot" || st.id() == "minecraft:carrot" ||
            st.id() == "minecraft:potato") {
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
      if (itemHasTag(st.id(), "minecraft:creeper_drop_music_discs")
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
      assert(st.id() != "minecraft:magma_cream");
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
        if (st.id() == "minecraft:magma_cream")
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
      if (st.id() == "minecraft:bowl")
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
      if (st.id() == "minecraft:music_disc_tears")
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
      if (st.id() == "minecraft:red_wool")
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:beehive");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->get<ComponentId::BlockState>() && drops[0].components->get<ComponentId::BlockState>()->at("honey_level") == "5");
  }

  // 2. copy_components on shulker_box (custom_name + container + lock) & decorated_pot (pot_decorations)
  const LootTable *shulkerTable =
      reg.find("minecraft:blocks/black_shulker_box");
  assert(shulkerTable);
  {
    auto chest = std::make_shared<ChestBlockEntity>(Pos{0, 64, 0});
    chest->items[0] = itemStack("minecraft:diamond", 5);
    chest->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    chest->extraNbt->put("CustomName", nbt::Tag::makeString("Stash"));

    LootParams p;
    p.blockEntity = chest.get();
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = shulkerTable->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id() == "minecraft:black_shulker_box");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->customNamePlain() == "Stash");
assert(drops[0].components->get<ComponentId::Container>() && !drops[0].components->get<ComponentId::Container>()->empty());
assert((*drops[0].components->get<ComponentId::Container>())[0].id() == "minecraft:diamond");
assert((*drops[0].components->get<ComponentId::Container>())[0].count == 5);
  }

  const LootTable *potTable = reg.find("minecraft:blocks/decorated_pot");
  assert(potTable);
  {
    nbt::Tag raw = nbt::Tag::makeCompound();
    nbt::Tag sherds = nbt::Tag::makeList(8);
    for (const char *s : {"minecraft:brick", "minecraft:angler_pottery_sherd",
                          "minecraft:brick", "minecraft:brick"}) {
      sherds.asList().push_back(nbt::Tag::makeString(s));
    }
    raw.put("sherds", std::move(sherds));
    UnknownBlockEntity potBe(Pos{1, 64, 1}, "minecraft:decorated_pot",
                             std::move(raw));

    LootParams p;
    p.blockEntity = &potBe;
    worldgen::XoroshiroRandomSource rng(1);
    LootContext ctx(p, LootRng(&rng), &reg);
    const auto drops = potTable->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].id() == "minecraft:decorated_pot");
    assert(drops[0].components != nullptr);
    assert(drops[0].components->hasExtra(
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:short_grass" &&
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
    assert(drops.size() == 1 && drops[0].id() == "minecraft:diamond_sword");
    assert(drops[0].components != nullptr &&
           drops[0].components->get<ComponentId::Enchantments>() && !drops[0].components->get<ComponentId::Enchantments>()->empty());
  }
}

void testDataPackOverlay() {
  TempDir tmp;
  const auto packLow = tmp.path / "pack_low";
  const auto packHigh = tmp.path / "pack_high";
  const auto barterFile = "data/minecraft/loot_table/gameplay/piglin_bartering.json";
  writeTextFile(packLow / barterFile, R"({"pools":false})");
  writeTextFile(packHigh / barterFile,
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
  assert(items.size() == 1 && items[0].id() == "minecraft:golden_apple");

  const auto customItems = reg.find("custom:gift")->getRandomItems(ctx);
  assert(customItems.size() == 1 && customItems[0].id() == "minecraft:cookie");

  writeTextFile(packLow / barterFile, R"({"pools":[]})");
  writeTextFile(packHigh / barterFile, R"({"pools":false})");
  const auto worldPath = tmp.path / "world";
  assert(ensureWorldDirectory(worldPath, 26100));
  auto worlds = ServerWorldSet::open(worldPath,
      {.withChunkManagers = false, .extraBlockTagPacks = packs});
  const auto &active = worlds.overworld()->world->lootTables();
  assert(!active.find("minecraft:gameplay/piglin_bartering") && active.find("custom:gift"));
  assert(active.diagnostics().parseErrors == 1 &&
         active.diagnostics().errors.front().find("pack_high") != std::string::npos);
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
  reloadedRng.consumeCount(0);
  assert(!reloaded.dirty());
  assert(reloadedRng.nextLong() == expectedRng.nextLong());
  assert(reloadedRng.nextInt(469) == expectedRng.nextInt(469));
  auto damaged = reloaded.toNbt();
  auto *saved = damaged.value.get("data")->get("sequences");
  saved->put("test:malformed", nbt::Tag::makeCompound())
      .put("source", nbt::Tag::makeLongArray({1}));
  saved_data::writeGzipNbtAtomic(savePath, damaged);
  auto recovered = RandomSequences::load(savePath);
  assert(recovered.size() == 1 && !recovered.find("test:malformed"));
  assert(recovered.get("minecraft:gameplay/piglin_bartering", worldSeed).nextLong() ==
         reloadedRng.nextLong());
  reloaded.clearDirty();
  reloadedRng.consumeCount(1);
  assert(reloaded.dirty());
  reloaded.clearDirty();
  reloaded.reset("test:reset", worldSeed);
  reloaded.reset("test:reset", worldSeed, 42, true, false);
  assert(reloaded.find("test:reset") && !reloaded.dirty());
  assert(reloaded.clear() == 2 && !reloaded.dirty());

  // ServerWorldSet integration round-trip
  const auto worldDir = tmp.path / "srv_world";
  assert(ensureWorldDirectory(worldDir, 26100));
  {
    ServerWorldSet sws = ServerWorldSet::open(worldDir);
    assert(sws.randomSequences().dirty());
    sws.saveMetadataAndTickets();
    assert(std::filesystem::exists(randomSequencesPath(worldDir)));
    assert(!sws.randomSequences().dirty());
    auto *ow = sws.overworld();
    assert(ow && ow->world);
    const auto barter = rollPiglinBarterLoot(*ow->world);
    assert(barter.size() == 1 && !barter[0].empty());
    sws.saveMetadataAndTickets();
    assert(std::filesystem::exists(randomSequencesPath(worldDir)));
  }
  {
    ServerWorldSet sws2 = ServerWorldSet::open(worldDir);
    assert(!sws2.randomSequences().dirty());
    assert(sws2.randomSequences().find("minecraft:gameplay/piglin_bartering") !=
           nullptr);
  }
}

void testRandomSequenceHandlesOutliveEntriesAndOwner() {
  constexpr std::string_view key = "test:sequence";
  auto expected = RandomSequence::createSequence(42, key);
  auto detached = [&] {
    RandomSequences sequences;
    auto old = sequences.get(key, 42);
    auto alias = sequences.get(key, 42);
    assert(old.inner() == alias.inner());
    assert(alias.nextLong() == expected.nextLong());

    sequences.reset(key, 80);
    auto replacement = sequences.get(key, 80);
    auto expectedReplacement = RandomSequence::createSequence(80, key);
    assert(replacement.inner() != old.inner());
    assert(replacement.nextLong() == expectedReplacement.nextLong());
    sequences.clearDirty();
    assert(old.nextLong() == expected.nextLong());
    assert(sequences.dirty());

    RandomSequences copy = sequences;
    assert(copy.get(key, 80).inner() != replacement.inner());
    copy.clearDirty();
    assert(!copy.dirty() && sequences.dirty());

    assert(sequences.clear() == 1);
    assert(replacement.nextLong() == expectedReplacement.nextLong());
    assert(old.nextLong() == expected.nextLong());
    return old;
  }();
  assert(detached.nextLong() == expected.nextLong());
}

void testLt3BlockDropsIntegration() {
  World world;
  world.setSeed(26103);
  world.loadChunk(0, 0);
  world.loadChunk(-1, 0);

  const BlockState diamondOre = Blocks::DIAMOND_ORE.defaultState();
  // 1. requiresCorrectToolForDrops & tool-based drops
  assert(!blockRequiresCorrectToolForDrops(Blocks::STONE.defaultState()) ||
         blockRequiresCorrectToolForDrops(Blocks::STONE.defaultState()));
  assert(blockRequiresCorrectToolForDrops(diamondOre));
  assert(!blockRequiresCorrectToolForDrops(Blocks::OAK_LOG.defaultState()));
  assert(!blockCanHarvestWithTool(diamondOre, ItemStack{}));
  assert(blockDropsForTool(diamondOre, ItemStack{}).empty());

  ItemStack ironPick = itemStack("minecraft:iron_pickaxe", 1);
  assert(blockCanHarvestWithTool(diamondOre, ironPick));
  auto ironDrops = blockDropsForTool(diamondOre, ironPick);
  assert(ironDrops.size() == 1 && ironDrops[0].id() == "minecraft:diamond" &&
         ironDrops[0].count == 1);

  ItemStack silkPick = withItemEnchantment(
      itemStack("minecraft:diamond_pickaxe", 1), "minecraft:silk_touch", 1);
  auto silkDrops = blockDropsForTool(diamondOre, silkPick);
  assert(silkDrops.size() == 1 && silkDrops[0].id() == "minecraft:diamond_ore" &&
         silkDrops[0].count == 1);

  ItemStack fortunePick = withItemEnchantment(
      itemStack("minecraft:diamond_pickaxe", 1), "minecraft:fortune", 3);
  bool sawFortuneMulti = false;
  for (int i = 0; i < 20; ++i) {
    BlockLootOptions opts;
    opts.tool = &fortunePick;
    auto fd = world.evaluateBlockLoot({2, 64, 2}, diamondOre, opts);
    assert(fd.size() == 1 && fd[0].id() == "minecraft:diamond" &&
           fd[0].count >= 1 && fd[0].count <= 4);
    if (fd[0].count > 1)
      sawFortuneMulti = true;
  }
  assert(sawFortuneMulti);

  // 2. Leaves decay vs Shears + Tall Grass / Wheat
  ItemStack shears = itemStack("minecraft:shears", 1);
  {
    BlockLootOptions shearOpts;
    shearOpts.tool = &shears;
    auto leafSelf = world.evaluateBlockLoot({3, 64, 2},
                                            Blocks::OAK_LEAVES.defaultState(),
                                            shearOpts);
    assert(leafSelf.size() == 1 && leafSelf[0].id() == "minecraft:oak_leaves");
  }
  {
    int leafItems = 0;
    for (int i = 0; i < 400; ++i) {
      auto d = world.evaluateBlockLoot({3, 64, 2},
                                       Blocks::OAK_LEAVES.defaultState());
      for (const auto &s : d) {
        assert(s.id() == "minecraft:oak_sapling" || s.id() == "minecraft:stick" ||
               s.id() == "minecraft:apple");
        leafItems += s.count;
      }
    }
    assert(leafItems > 0);
  }
  {
    const BlockState lowerTallGrass =
        Blocks::TALL_GRASS.defaultState().with("half", "lower");
    const BlockState upperTallGrass =
        Blocks::TALL_GRASS.defaultState().with("half", "upper");
    world.setBlock({4, 64, 2}, lowerTallGrass, 2);
    world.setBlock({4, 65, 2}, upperTallGrass, 2);
    bool sawSeeds = false;
    for (int i = 0; i < 80; ++i) {
      auto d = world.evaluateBlockLoot({4, 64, 2}, lowerTallGrass);
      for (const auto &s : d) {
        if (s.id() == "minecraft:wheat_seeds")
          sawSeeds = true;
      }
    }
    assert(sawSeeds);
    world.setBlock({4, 64, 2}, Blocks::AIR.defaultState(), 2);
    assert(world.evaluateBlockLoot({4, 65, 2}, upperTallGrass).empty());
    world.setBlock({4, 65, 2}, Blocks::AIR.defaultState(), 2);
  }
  {
    auto unripe = world.evaluateBlockLoot(
        {5, 64, 2}, Blocks::WHEAT.defaultState().with("age", "0"));
    assert(unripe.size() == 1 && unripe[0].id() == "minecraft:wheat_seeds" &&
           unripe[0].count == 1);
    auto ripe = world.evaluateBlockLoot(
        {5, 64, 2}, Blocks::WHEAT.defaultState().with("age", "7"));
    int wheatCount = 0;
    int seedCount = 0;
    for (const auto &s : ripe) {
      if (s.id() == "minecraft:wheat")
        wheatCount += s.count;
      else if (s.id() == "minecraft:wheat_seeds")
        seedCount += s.count;
    }
    assert(wheatCount == 1 && seedCount >= 1 && seedCount <= 4);
  }

  // 3. Wall block override loot tables + water washing torch/wheat
  {
    auto wallTorch = world.evaluateBlockLoot(
        {6, 64, 2}, Blocks::REDSTONE_WALL_TORCH.defaultState());
    assert(wallTorch.size() == 1 &&
           wallTorch[0].id() == "minecraft:redstone_torch");
    auto wallSign = world.evaluateBlockLoot(
        {6, 64, 3}, Blocks::OAK_WALL_SIGN.defaultState());
    assert(wallSign.size() == 1 && wallSign[0].id() == "minecraft:oak_sign");
  }
  {
    World fluidWorld;
    fluidWorld.setSeed(777);
    fluidWorld.loadChunk(0, 0);
    fluidWorld.setBlock({5, 64, 4}, Blocks::STONE.defaultState(), 3);
    fluidWorld.setBlock({5, 65, 4}, Blocks::TORCH.defaultState(), 3);
    fluidWorld.setBlock({6, 64, 4}, Blocks::STONE.defaultState(), 3);
    fluidWorld.setBlock({7, 65, 4}, Blocks::STONE.defaultState(), 3);
    fluidWorld.setBlock({6, 65, 5}, Blocks::STONE.defaultState(), 3);
    fluidWorld.setBlock({6, 65, 3}, Blocks::STONE.defaultState(), 3);
    fluidWorld.setBlock({6, 65, 4}, Blocks::WATER.defaultState(), 3);
    for (int t = 0; t < 12; ++t)
      fluidWorld.tick();
    bool sawWashedTorch = false;
    for (const auto &e : fluidWorld.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.id() == "minecraft:torch")
          sawWashedTorch = true;
      }
    }
    assert(sawWashedTorch);
  }

  // 4. Shulker Box copy_components & Decorated Pot sherds dynamic drop
  auto makeByteTag = [](std::int64_t v) {
    return nbt::Tag::makeIntKind(1, v);
  };
  {
    const Pos shulkerPos{8, 64, 8};
    world.setBlock(shulkerPos, Blocks::SHULKER_BOX.defaultState(), 3);
    nbt::Tag shulkerTag = nbt::Tag::makeCompound();
    nbt::Tag itemsList = nbt::Tag::makeList(10);
    nbt::Tag slot0 = encodeItemStackNbt(itemStack("minecraft:diamond", 5), true);
    slot0.put("Slot", makeByteTag(0));
    itemsList.asList().push_back(std::move(slot0));
    shulkerTag.put("Items", std::move(itemsList));
    world.setBlockEntity(std::make_shared<UnknownBlockEntity>(
        shulkerPos, "minecraft:shulker_box", std::move(shulkerTag),
        Blocks::SHULKER_BOX.defaultState()));
    const auto beforeCount = world.entities.size();
    world.dropBlockLoot(shulkerPos, Blocks::SHULKER_BOX.defaultState());
    assert(world.entities.size() == beforeCount + 1);
    const auto *ie =
        dynamic_cast<const ItemEntity *>(world.entities.back().get());
    assert(ie && ie->item.id() == "minecraft:shulker_box" &&
           ie->item.components &&
           ie->item.components->get<ComponentId::Container>() &&
!ie->item.components->get<ComponentId::Container>()->empty() &&
(*ie->item.components->get<ComponentId::Container>())[0].id() == "minecraft:diamond" &&
(*ie->item.components->get<ComponentId::Container>())[0].count == 5);
  }
  {
    const Pos potPos{9, 64, 8};
    const BlockState crackedPot =
        Blocks::DECORATED_POT.defaultState().with("cracked", "true");
    world.setBlock(potPos, crackedPot, 3);
    auto pot = std::make_shared<DecoratedPotBlockEntity>(potPos, crackedPot);
    pot->hasSherds = true;
    pot->sherds = {"minecraft:angler_pottery_sherd", "minecraft:brick",
                   "minecraft:arms_up_pottery_sherd", "minecraft:brick"};
    world.setBlockEntity(pot);
    auto potDrops = world.evaluateBlockLoot(potPos, crackedPot);
    assert(potDrops.size() == 4);
    assert(potDrops[0].id() == "minecraft:angler_pottery_sherd");
    assert(potDrops[1].id() == "minecraft:brick");
    assert(potDrops[2].id() == "minecraft:arms_up_pottery_sherd");
    assert(potDrops[3].id() == "minecraft:brick");
  }

  // 5. Explosion drop decay & block_drops = false game rule
  {
    auto runExplosionCase = [](bool decay, int &outDestroyed, int &outItems) {
      World expWorld;
      expWorld.setSeed(888);
      expWorld.loadChunk(0, 0);
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          expWorld.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 3);
      expWorld.rules.blockExplosionDropDecay = decay;
      expWorld.explode(nullptr, {4.5, 64.5, 4.5}, 4.0f, false, nullptr);
      int remaining = 0;
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          if (!expWorld.getBlock({x, 63, z}).isAir())
            ++remaining;
      outDestroyed = 49 - remaining;
      outItems = 0;
      for (const auto &e : expWorld.entities) {
        if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get()))
          outItems += ie->item.count;
      }
    };

    int destroyedDecay = 0, itemsDecay = 0;
    runExplosionCase(true, destroyedDecay, itemsDecay);
    assert(destroyedDecay > 0);
    assert(itemsDecay > 0 && itemsDecay < destroyedDecay);

    int destroyedFull = 0, itemsFull = 0;
    runExplosionCase(false, destroyedFull, itemsFull);
    assert(destroyedFull == destroyedDecay);
    assert(itemsFull == destroyedFull);

    World noDropWorld;
    noDropWorld.setSeed(999);
    noDropWorld.loadChunk(0, 0);
    noDropWorld.rules.blockDrops = false;
    noDropWorld.dropBlockLoot({4, 64, 4}, Blocks::STONE.defaultState());
    assert(noDropWorld.entities.empty());
  }
}

void testLt4EntityDropsAndShearingIntegration() {
  // 1. Iron Golem drops 3-5 iron ingots + 0-2 poppy
  {
    bool sawPoppy = false;
    for (int i = 0; i < 20; ++i) {
      World w;
      w.setSeed(100 + i);
      w.loadChunk(0, 0);
      auto golem = std::make_shared<IronGolem>();
      golem->setPos({4.5, 64.0, 4.5});
      w.addEntity(golem);
      golem->hurtServer(w, DamageSource::fromKind(DamageKind::GenericKill),
                        500.0f);
      int ingots = 0;
      int poppies = 0;
      for (const auto &e : w.entities) {
        if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
          if (ie->item.id() == "minecraft:iron_ingot")
            ingots += ie->item.count;
          else if (ie->item.id() == "minecraft:poppy") {
            poppies += ie->item.count;
            sawPoppy = true;
          }
        }
      }
      assert(ingots >= 3 && ingots <= 5);
      assert(poppies >= 0 && poppies <= 2);
    }
    assert(sawPoppy);
  }

  // 2. Cow / Pig / Chicken normal vs burning (`furnace_smelt`)
  auto checkMeat = [](std::string_view mobId, std::string_view rawId,
                      std::string_view cookedId) {
    World w1;
    w1.setSeed(500);
    w1.loadChunk(0, 0);
    auto m1 = createMob(w1, mobId);
    assert(m1 != nullptr);
    m1->setPos({4.5, 64.0, 4.5});
    w1.addEntity(m1);
    m1->hurtServer(w1, DamageSource::fromKind(DamageKind::GenericKill), 500.0f);
    int rawCount = 0;
    for (const auto &e : w1.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.id() == rawId)
          rawCount += ie->item.count;
      }
    }
    assert(rawCount >= 1);

    World w2;
    w2.setSeed(501);
    w2.loadChunk(0, 0);
    auto m2 = createMob(w2, mobId);
    assert(m2 != nullptr);
    m2->setPos({4.5, 64.0, 4.5});
    m2->remainingFireTicks = 100;
    w2.addEntity(m2);
    m2->hurtServer(w2, DamageSource::fromKind(DamageKind::Fire), 500.0f);
    int cookedCount = 0;
    for (const auto &e : w2.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.id() == cookedId)
          cookedCount += ie->item.count;
      }
    }
    assert(cookedCount >= 1);
  };
  checkMeat("minecraft:cow", "minecraft:beef", "minecraft:cooked_beef");
  checkMeat("minecraft:pig", "minecraft:porkchop", "minecraft:cooked_porkchop");
  checkMeat("minecraft:chicken", "minecraft:chicken",
            "minecraft:cooked_chicken");

  // 3. WitherSkeleton / Zombie / Creeper killed_by_player + Looting III
  {
    World wNoPlayer;
    wNoPlayer.setSeed(600);
    wNoPlayer.loadChunk(0, 0);
    for (int i = 0; i < 40; ++i) {
      auto ws = std::make_shared<WitherSkeleton>();
      ws->setPos({4.5, 64.0, 4.5});
      wNoPlayer.addEntity(ws);
      ws->hurtServer(wNoPlayer,
                     DamageSource::fromKind(DamageKind::GenericKill), 500.0f);
    }
    for (const auto &e : wNoPlayer.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get()))
        assert(ie->item.id() != "minecraft:wither_skeleton_skull");
    }

    World wLooting;
    wLooting.setSeed(601);
    wLooting.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(wLooting, Vec3{4.5, 64.0, 4.5});
    player->setItemSlot(
        EquipmentSlot::MainHand,
        withItemEnchantment(itemStack("minecraft:diamond_sword", 1),
                            "minecraft:looting", 3));
    int maxRottenFlesh = 0;
    bool sawGunpowderAbove2 = false;
    bool sawSkull = false;
    for (int i = 0; i < 120; ++i) {
      auto z = std::make_shared<Zombie>("minecraft:zombie");
      z->setPos({4.5, 64.0, 4.5});
      wLooting.addEntity(z);
      const std::size_t startIdx = wLooting.entities.size();
      z->hurtServer(
          wLooting,
          DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                 player.get()),
          500.0f);
      int flesh = 0;
      for (std::size_t idx = startIdx; idx < wLooting.entities.size(); ++idx) {
        if (const auto *ie =
                dynamic_cast<const ItemEntity *>(wLooting.entities[idx].get())) {
          if (ie->item.id() == "minecraft:rotten_flesh")
            flesh += ie->item.count;
        }
      }
      maxRottenFlesh = std::max(maxRottenFlesh, flesh);

      auto c = std::make_shared<Creeper>();
      c->setPos({4.5, 64.0, 4.5});
      wLooting.addEntity(c);
      const std::size_t cStart = wLooting.entities.size();
      c->hurtServer(
          wLooting,
          DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                 player.get()),
          500.0f);
      int gp = 0;
      for (std::size_t idx = cStart; idx < wLooting.entities.size(); ++idx) {
        if (const auto *ie =
                dynamic_cast<const ItemEntity *>(wLooting.entities[idx].get())) {
          if (ie->item.id() == "minecraft:gunpowder")
            gp += ie->item.count;
        }
      }
      if (gp > 2)
        sawGunpowderAbove2 = true;

      auto ws = std::make_shared<WitherSkeleton>();
      ws->setPos({4.5, 64.0, 4.5});
      wLooting.addEntity(ws);
      const std::size_t wStart = wLooting.entities.size();
      ws->hurtServer(
          wLooting,
          DamageSource::fromKind(DamageKind::PlayerAttack, player.get(),
                                 player.get()),
          500.0f);
      for (std::size_t idx = wStart; idx < wLooting.entities.size(); ++idx) {
        if (const auto *ie =
                dynamic_cast<const ItemEntity *>(wLooting.entities[idx].get())) {
          if (ie->item.id() == "minecraft:wither_skeleton_skull")
            sawSkull = true;
        }
      }
    }
    assert(maxRottenFlesh > 2);
    assert(sawGunpowderAbove2);
    assert(sawSkull);
  }

  // 4. Baby Animal (0 drops) vs Baby Monster (still drops) + mob_drops = false
  {
    World w;
    w.setSeed(700);
    w.loadChunk(0, 0);
    auto babyCow = std::make_shared<Cow>();
    babyCow->setPos({4.5, 64.0, 4.5});
    babyCow->setBaby(true);
    assert(!babyCow->shouldDropLoot(w));
    w.addEntity(babyCow);
    babyCow->hurtServer(w, DamageSource::fromKind(DamageKind::GenericKill),
                        500.0f);
    for (const auto &e : w.entities)
      assert(dynamic_cast<const ItemEntity *>(e.get()) == nullptr);

    auto babyZombie = std::make_shared<Zombie>("minecraft:zombie");
    babyZombie->setPos({4.5, 64.0, 4.5});
    babyZombie->setBaby(true);
    assert(babyZombie->shouldDropLoot(w));
    bool zombieDropped = false;
    for (int i = 0; i < 10 && !zombieDropped; ++i) {
      auto bz = std::make_shared<Zombie>("minecraft:zombie");
      bz->setPos({4.5, 64.0, 4.5});
      bz->setBaby(true);
      w.addEntity(bz);
      const std::size_t s = w.entities.size();
      bz->hurtServer(w, DamageSource::fromKind(DamageKind::GenericKill),
                     500.0f);
      if (w.entities.size() > s)
        zombieDropped = true;
    }
    assert(zombieDropped);

    World wDisabled;
    wDisabled.setSeed(701);
    wDisabled.loadChunk(0, 0);
    wDisabled.rules.mobDrops = false;
    auto golem = std::make_shared<IronGolem>();
    golem->setPos({4.5, 64.0, 4.5});
    wDisabled.addEntity(golem);
    golem->hurtServer(wDisabled,
                      DamageSource::fromKind(DamageKind::GenericKill), 500.0f);
    for (const auto &e : wDisabled.entities)
      assert(dynamic_cast<const ItemEntity *>(e.get()) == nullptr);
  }

  // 5. Sheep & SnowGolem shearing via loot tables
  {
    World w;
    w.setSeed(800);
    w.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 4.5});
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:shears", 1));
    auto sheep = std::make_shared<Sheep>();
    sheep->setPos({5.0, 64.0, 4.5});
    sheep->setColor(11); // blue
    w.addEntity(sheep);
    assert(sheep->interact(w, *player));
    assert(sheep->isSheared());
    int woolCount = 0;
    for (const auto &e : w.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        assert(ie->item.id() == "minecraft:blue_wool");
        woolCount += ie->item.count;
      }
    }
    assert(woolCount >= 1 && woolCount <= 3);

    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:shears", 1));
    auto golem = std::make_shared<SnowGolem>();
    golem->setPos({6.0, 64.0, 4.5});
    w.addEntity(golem);
    assert(golem->hasPumpkin());
    assert(golem->interact(w, *player));
    assert(!golem->hasPumpkin());
    bool sawPumpkin = false;
    for (const auto &e : w.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.id() == "minecraft:carved_pumpkin")
          sawPumpkin = true;
      }
    }
    assert(sawPumpkin);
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

void testLt5TailFunctionsAndContainerFill() {
  const auto &reg = defaultLootTableRegistry();

  // 1. set_components (equipment/trial_chamber.json -> minecraft:trim)
  {
    const LootTable *tbl = reg.find("minecraft:equipment/trial_chamber");
    assert(tbl != nullptr);
    bool sawTrim = false;
    for (int seed = 1; seed <= 40; ++seed) {
      LootParams p;
      worldgen::XoroshiroRandomSource rng(seed);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : tbl->getRandomItems(ctx)) {
        assert(ctx.unsupportedFunctionCount() == 0);
        if (st.components) {
          if (const auto *trimTag = st.components->getExtra("minecraft:trim")) {
const nbt::Tag *mat = trimTag->get("material");
const nbt::Tag *pat = trimTag->get("pattern");
            assert(mat && mat->asStringView() == "minecraft:copper");
            assert(pat && (pat->asStringView() == "minecraft:bolt" ||
                           pat->asStringView() == "minecraft:flow"));
            sawTrim = true;
          }
        }
      }
    }
    assert(sawTrim);
  }

  // 2. set_stew_effect (chests/ancient_city_ice_box.json)
  {
    const LootTable *tbl = reg.find("minecraft:chests/ancient_city_ice_box");
    assert(tbl != nullptr);
    bool sawStew = false;
    for (int seed = 1; seed <= 50; ++seed) {
      LootParams p;
      worldgen::XoroshiroRandomSource rng(seed);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : tbl->getRandomItems(ctx)) {
        assert(ctx.unsupportedFunctionCount() == 0);
        if (st.id() == "minecraft:suspicious_stew") {
          assert(st.components != nullptr);
          const auto *stewTag = st.components->getExtra(
"minecraft:suspicious_stew_effects");
assert(stewTag != nullptr &&
stewTag->type() == 9 && stewTag->asList().size() == 1);
const nbt::Tag &eff = stewTag->asList()[0];
          const nbt::Tag *idTag = eff.get("id");
          const nbt::Tag *durTag = eff.get("duration");
          assert(idTag &&
                 (idTag->asStringView() == "minecraft:night_vision" ||
                  idTag->asStringView() == "minecraft:blindness"));
          assert(durTag && durTag->asNumber() >= 100 && durTag->asNumber() <= 200);
          sawStew = true;
        }
      }
    }
    assert(sawStew);
  }

  // 3. exploration_map + set_name (chests/shipwreck_map.json)
  {
    const LootTable *tbl = reg.find("minecraft:chests/shipwreck_map");
    assert(tbl != nullptr);
    bool sawMap = false;
    for (int seed = 1; seed <= 20; ++seed) {
      LootParams p;
      p.origin = Vec3{128.5, 64.0, -64.5};
      worldgen::XoroshiroRandomSource rng(seed);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : tbl->getRandomItems(ctx)) {
        assert(ctx.unsupportedFunctionCount() == 0);
        if (st.id() == "minecraft:filled_map") {
          assert(st.components != nullptr);
          assert(st.components->itemNamePlain() == "filled_map.buried_treasure");
const auto *decTag = st.components->getExtra(
"minecraft:map_decorations");
assert(decTag != nullptr);
const nbt::Tag *plus = decTag->get("+");
          assert(plus && plus->get("type") &&
                 plus->get("type")->asStringView() == "minecraft:red_x");
          sawMap = true;
        }
      }
    }
    assert(sawMap);
  }

  // 4. set_ominous_bottle_amplifier (chests/trial_chambers/reward_ominous_common.json)
  {
    const LootTable *tbl =
        reg.find("minecraft:chests/trial_chambers/reward_ominous_common");
    assert(tbl != nullptr);
    bool sawBottle = false;
    for (int seed = 1; seed <= 60; ++seed) {
      LootParams p;
      worldgen::XoroshiroRandomSource rng(seed);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : tbl->getRandomItems(ctx)) {
        assert(ctx.unsupportedFunctionCount() == 0);
        if (st.id() == "minecraft:ominous_bottle") {
          assert(st.components != nullptr);
          const auto *ampTag = st.components->getExtra(
"minecraft:ominous_bottle_amplifier");
assert(ampTag != nullptr);
assert(ampTag->asNumber() >= 2 && ampTag->asNumber() <= 4);
          sawBottle = true;
        }
      }
    }
    assert(sawBottle);
  }

  // 5. set_instrument (chests/pillager_outpost.json)
  {
    const LootTable *tbl = reg.find("minecraft:chests/pillager_outpost");
    assert(tbl != nullptr);
    bool sawHorn = false;
    for (int seed = 1; seed <= 80; ++seed) {
      LootParams p;
      worldgen::XoroshiroRandomSource rng(seed);
      LootContext ctx(p, LootRng(&rng), &reg);
      for (const auto &st : tbl->getRandomItems(ctx)) {
        assert(ctx.unsupportedFunctionCount() == 0);
        if (st.id() == "minecraft:goat_horn") {
          std::string_view inst = "minecraft:ponder_goat_horn";
          if (st.components) {
            if (const auto *instId = st.components->get<ComponentId::Instrument>()) {
inst = *instId;
} else if (const auto *instTag = st.components->getExtra(ComponentId::Instrument);
instTag != nullptr && instTag->type() == 8) {
inst = instTag->asStringView();
}
          }
          assert(inst == "minecraft:ponder_goat_horn" ||
                 inst == "minecraft:sing_goat_horn" ||
                 inst == "minecraft:seek_goat_horn" ||
                 inst == "minecraft:feel_goat_horn");
          sawHorn = true;
        }
      }
    }
    assert(sawHorn);
  }

  // 6. LootTable::fill on spawn_bonus_chest & simple_dungeon
  {
    World w1, w2;
    w1.setSeed(26105);
    w2.setSeed(26105);
    w1.loadChunk(0, 0);
    w2.loadChunk(0, 0);
    const Pos p{4, 64, 4};
    w1.setBlock(p, Blocks::CHEST.defaultState(), 3);
    w2.setBlock(p, Blocks::CHEST.defaultState(), 3);
    auto c1 = chestEntityAt(w1, p);
    auto c2 = chestEntityAt(w2, p);
    assert(c1 && c2);
    const LootTable *bonus = reg.find("minecraft:chests/spawn_bonus_chest");
    assert(bonus != nullptr);
    LootParams lp1;
    lp1.world = &w1;
    lp1.origin = Vec3{4.5, 64.5, 4.5};
    LootParams lp2;
    lp2.world = &w2;
    lp2.origin = Vec3{4.5, 64.5, 4.5};
    bonus->fill(*c1, lp1, 987654321LL);
    bonus->fill(*c2, lp2, 987654321LL);
    int occupied = 0;
    for (int i = 0; i < c1->containerSize(); ++i) {
      assert(c1->getItem(i) == c2->getItem(i));
      if (!c1->getItem(i).empty())
        ++occupied;
    }
    assert(occupied >= 4);
  }
}

void testActiveBlockLootAndRecipes() {
  TempDir tmp;
  writeTextFile(tmp.path / "data/test/tags/item/tools.json",
                R"({"values":["minecraft:diamond_pickaxe"]})");
  writeTextFile(tmp.path / "data/test/tags/item/drops.json",
                R"({"values":["minecraft:blackstone"]})");
  writeTextFile(tmp.path / "data/minecraft/loot_table/blocks/stone.json", R"({
    "random_sequence":"test:stone","pools":[{"rolls":1,
    "conditions":[{"condition":"minecraft:match_tool","predicate":{"items":"#test:tools"}}],
    "entries":[{"type":"minecraft:tag","name":"test:drops","expand":false,
    "functions":[{"function":"minecraft:set_count","count":{"type":"minecraft:uniform","min":4,"max":7}},
                 {"function":"minecraft:furnace_smelt"}]}]}]})");
  writeTextFile(tmp.path / "data/test/recipe/a.json", R"({
    "type":"minecraft:smelting","ingredient":"minecraft:blackstone",
    "result":{"id":"minecraft:blaze_powder","count":2,"components":{
      "minecraft:custom_name":"Recipe result","minecraft:max_stack_size":6}}})");
  for (const auto *path : {"data/alpha/recipe/z.json", "data/zulu/recipe/a.json"}) {
    writeTextFile(tmp.path / path, R"({"type":"minecraft:smelting",
      "ingredient":"minecraft:blackstone","result":{"id":"minecraft:coal"}})");
  }

  World world;
  auto registry = std::make_shared<LootTableRegistry>();
  const std::array packs{tmp.path};
  assert(registry->load({}, packs));
  (void)world.reloadTags({tmp.path});
  assert(world.hasItemTag("minecraft:diamond_pickaxe", "test:tools").value_or(false));
  world.setLootTables(registry);
  const ItemStack tool = itemStack(Items::DIAMOND_PICKAXE, 1);
  BlockLootOptions options;
  options.tool = &tool;
  const auto stone = Blocks::STONE.defaultState();
  const Pos pos{3, 64, 3};
  const auto drops = world.getBlockDrops(pos, stone, options);
  assert(drops.size() == 1 && drops.front().id() == "minecraft:blaze_powder");
  assert(drops.front().count == 6 &&
         drops.front().components->customNamePlain() == "Recipe result");

  const auto key = std::string_view("test:stone");
  auto expected = RandomSequence::createSequence(world.randomSequenceSeed(), key);
  (void)expected.nextInt(4);
  world.rules.blockDrops = false;
  world.dropBlockLoot(pos, stone, options);
  (void)expected.nextInt(4);
  const auto *sequence = world.randomSequences().find(key);
  assert(sequence && sequence->random().engine().seedLo() == expected.engine().seedLo());
  assert(sequence->random().engine().seedHi() == expected.engine().seedHi());
  assert(world.getBlockDrops(pos, stone, {}).empty());
  for (const auto &entry : world.log)
    assert(entry.kind != "entity_spawn");
}

void testCorruptSequencesAndServerClockLoot() {
  TempDir tmp;
  assert(ensureWorldDirectory(tmp.path, 26100));
  const auto file = randomSequencesPath(tmp.path);
  writeTextFile(file, "corrupt random sequence data");
  auto server = ServerWorldSet::open(tmp.path, {.withChunkManagers = false});
  assert(server.randomSequences().empty() && !server.randomSequences().dirty());
  server.saveMetadataAndTickets();
  std::ifstream in(file, std::ios::binary);
  const std::string saved(std::istreambuf_iterator<char>(in), {});
  assert(saved == "corrupt random sequence data");

  World &world = *server.overworld()->world;
  world.setDayTime(93);
  server.metadata().worldClocks.ensureClock("test:alternate", {.totalTicks = -13});
  LootContext context(LootParams{.world = &world}, LootRng(&world.random));
  LootConditionNode condition;
  std::string error;
  assert(parseLootPredicateJson(R"({"condition":"minecraft:time_check",
    "clock":"test:alternate","period":-5,"value":-3})", condition, error));
  assert(evaluateLootCondition(condition, context));
  condition.clockId = "test:missing";
  assert(!evaluateLootCondition(condition, context));
  condition.clockId = "test:alternate";
  condition.timePeriod = 0;
  bool rejected = false;
  try {
    (void)evaluateLootCondition(condition, context);
  } catch (const std::domain_error &) {
    rejected = true;
  }
  assert(rejected);
}

void testLootModifierRegressions() {
  Random random(3);
  worldgen::LegacyRandomSource java(3);
  LootRng rng(&random);
  for (int i = 0; i < 16; ++i)
    assert(rng.nextBoolean() == java.nextBoolean());
  // The first two 32-bit draws are both INT32_MIN for this seed.
  constexpr std::int64_t wrapSeed = 247775869193412LL;
  constexpr std::int64_t wrappedLong = 9223372034707292160LL;
  random.setSeed(wrapSeed);
  LootRng legacy{worldgen::LegacyRandomSource(wrapSeed)};
  assert(rng.nextLong() == wrappedLong && legacy.nextLong() == wrappedLong);

  LootContext ctx(LootParams{.explosionRadius = std::numeric_limits<float>::infinity(),
                             .additionalCostComponentAllowed = true},
                  LootRng(&random));
  std::string error;
  auto apply = [&](const ItemStack &stack, std::string_view json) {
    std::vector<LootFunctionNode> functions;
    assert(parseLootItemModifierJson(json, functions, error));
    return applyLootFunctions(functions, stack, ctx);
  };
  ItemStack tool = withItemDamage(itemStack(Items::DIAMOND_PICKAXE, 1), 4);
  tool = withItemEnchantment(tool, "minecraft:fortune", 3);
  const auto patched = apply(tool, R"({"function":"minecraft:set_components","components":{
    "minecraft:enchantments":{"minecraft:silk_touch":1},"!minecraft:damage":{}}})");
  assert(patched.enchantmentLevel("fortune") == 0 &&
         patched.enchantmentLevel("silk_touch") == 1 &&
         itemIsComponentRemoved(patched, "minecraft:damage"));
  assert(apply(tool, R"({"function":"minecraft:set_components","components":{
    "minecraft:max_stack_size":4,"minecraft:enchantments":{}}})") == tool);
  for (const auto *value : {"0", "-1"}) {
    const std::string modifier = R"({"function":"minecraft:set_components","components":{
      "minecraft:enchantable":{"value":)" + std::string(value) + "}}}";
    assert(apply(tool, modifier) == tool);
  }
  const auto seededChest = apply(itemStack(Items::CHEST, 1), R"({
    "function":"minecraft:set_components","components":{"minecraft:container_loot":{
      "loot_table":"test:seeded","seed":9007199254740993}}})");
  assert(seededChest.components);
  const auto *seed = seededChest.components->getExtra("minecraft:container_loot")->get("seed");
  assert(seed && seed->isLong() && seed->asNumber() == 9007199254740993LL);
  std::vector<LootFunctionNode> invalidPatch;
  assert(!parseLootItemModifierJson(R"({"function":"minecraft:set_components",
    "components":{"minecraft:container_loot":{"loot_table":"test:seeded","seed":1e309}}})",
    invalidPatch, error));
  for (const std::string_view first : {
           R"({"function":"minecraft:set_count","count":0})",
           R"({"function":"minecraft:limit_count","limit":0})",
           R"({"function":"minecraft:explosion_decay"})"}) {
    const auto restored = apply(tool, "[" + std::string(first) +
        R"(,{"function":"minecraft:set_count","count":1}])");
    assert(restored == tool);
  }

  const auto stew = apply(itemStack(Items::SUSPICIOUS_STEW, 1), R"({
    "function":"minecraft:set_stew_effect",
    "effects":[{"type":"minecraft:saturation","duration":7}]})");
  const auto &effects = *stew.components->getExtra("minecraft:suspicious_stew_effects");
  assert(effects.asList().front().get("duration")->asNumber() == 7);

  const auto book = withItemCustomName(itemStack(Items::BOOK, 4), "Unenchanted");
  assert(apply(book, R"({"function":"minecraft:enchant_randomly","options":[]})") == book);
  const auto enchanted = apply(book, R"({"function":"minecraft:enchant_with_levels",
    "levels":12,"options":[],"include_additional_cost_component":true})");
  assert(enchanted.is(Items::ENCHANTED_BOOK) && enchanted.count == 1);
  assert(!enchanted.components->has(ComponentId::CustomName) && (!enchanted.components->get<ComponentId::StoredEnchantments>() || enchanted.components->get<ComponentId::StoredEnchantments>()->empty()));
assert(enchanted.components->getExtra("minecraft:additional_trade_cost") && (*enchanted.components->getExtra("minecraft:additional_trade_cost"))
             .asNumber() == 12);

  random.setSeed(0);
  const auto chest = apply(itemStack(Items::CHEST, 1), R"({
    "function":"minecraft:set_contents","component":"minecraft:container","entries":[
      {"type":"minecraft:item","name":"minecraft:stone","weight":0,
       "functions":[{"function":"minecraft:set_count",
          "count":{"type":"minecraft:uniform","min":2,"max":3}}]},
      {"type":"minecraft:item","name":"minecraft:diamond",
       "conditions":[{"condition":"minecraft:random_chance","chance":0.8}]}
    ]})");
  const auto &contents = *chest.components->get<ComponentId::Container>();
  assert(contents.size() == 1 && contents.front().is(Items::STONE) &&
         contents.front().count == 3);

  auto bundle = withItemBundleContents(itemStack("minecraft:bundle", 1),
                                      {itemStack(Items::DIAMOND, 1)});
  bundle = apply(bundle, R"({"function":"minecraft:set_contents",
    "component":"minecraft:bundle_contents","entries":[
      {"type":"minecraft:item","name":"minecraft:shulker_box"},
      {"type":"minecraft:item","name":"minecraft:stone"},
      {"type":"minecraft:item","name":"minecraft:cookie"},
      {"type":"minecraft:item","name":"minecraft:stone","functions":[
        {"function":"minecraft:set_count","count":64}]},
      {"type":"minecraft:item","name":"minecraft:apple"}]})");
  const auto &bundled = *bundle.components->get<ComponentId::BundleContents>();
  assert(bundled.size() == 2 && bundled[0].is(Items::STONE) &&
         bundled[0].count == 63 && bundled[1].id() == "minecraft:cookie");
}

void testFarmDrops() {
  for (bool drops : {false, true}) {
    World world;
    world.loadChunk(0, 0);
    world.rules.mobDrops = drops;
    Cow first, second;
    first.setPos({4, 64, 4});
    first.spawnChildFromBreeding(world, second);
    int orbs = 0;
    for (const auto &e : world.entities) {
      if (auto *orb = dynamic_cast<ExperienceOrb *>(e.get())) {
        ++orbs;
        assert(orb->xpValue >= 1 && orb->xpValue <= 7);
      }
    }
    assert(orbs == (drops ? 1 : 0));
    for (bool charged : {false, true}) {
      auto creeper = std::make_shared<Creeper>();
      creeper->setPowered(charged);
      creeper->setPos({5, 64, 4});
      world.addEntity(creeper);
      for (const auto id : {"minecraft:cow", "minecraft:skeleton", "minecraft:zombie"}) {
        auto victim = createEntityById(world, id, {6, 64, 4});
        assert(victim);
        world.addEntity(victim);
        victim->hurtServer(world, DamageSource::fromKind(
            DamageKind::Explosion, creeper.get(), creeper.get()), 500.0f);
      }
      int skulls = 0;
      for (const auto &e : world.entities) {
        auto *item = dynamic_cast<ItemEntity *>(e.get());
        if (!item)
          continue;
        assert(item->item.id() != "minecraft:zombie_head");
        if (item->item.id() == "minecraft:skeleton_skull")
          skulls += item->item.count;
      }
      assert(skulls == (drops && charged ? 1 : 0));
    }
  }
}

void testExplosionCallbacksAndFillRandom() {
  World world;
  world.loadChunk(0, 0);
  for (const bool trigger : {false, true}) {
    world.random.setSeed(3);
    Random expected(3);
    for (int i = 0; i < 16 * 16 * 16 - 14 * 14 * 14; ++i)
      (void)expected.nextFloat();
    // The rays cross the eight air cells touching this integer corner.
    for (int size = 8; size > 1; --size)
      (void)expected.nextInt(size);
    const Vec3 corner{8.0, 64.0, 8.0};
    const auto result = trigger ? world.explodeTriggerBlock(nullptr, corner, 0.5f, 1.0f)
                                : world.explode(nullptr, corner, 0.5f, false);
    assert(result.blockCount == 0 && world.random.nextInt() == expected.nextInt());
  }
  const Pos pos{3, 64, 3};
  const auto ore = Blocks::DIAMOND_ORE.defaultState();
  auto player = std::make_shared<ServerPlayer>(world, Vec3{}, "Miner");
  world.addEntity(player);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{});
  tnt->setOwner(player.get());
  world.setBlock(pos, ore, 3);

  struct ObservedDrops {
    const World &world;
    bool sawDrop = false;
  } observed{world};
  ExplosionHitContext hit;
  hit.sourceEntity = tnt.get();
  hit.dropUserData = &observed;
  hit.onDrop = [](void *data, Pos, const ItemStack &stack) {
    auto &state = *static_cast<ObservedDrops *>(data);
    assert(stack.is(Items::DIAMOND));
    bool sawExperience = false;
    for (const auto &entity : state.world.entities)
      sawExperience |= entity->typeName() == "minecraft:experience_orb";
    assert(sawExperience); // The indirect player's XP precedes the loot callback.
    state.sawDrop = true;
  };
  const auto tntBlock = Blocks::TNT.defaultState();
  world.setBlock(pos, tntBlock, 3);
  world.random.setSeed(3);
  Random expectedTnt(3);
  (void)expectedTnt.nextDouble();
  const int expectedFuse = expectedTnt.nextInt(20) + 10;
  tntBlock.block().onExplosionHit(world, pos, tntBlock, hit);
  const auto *chained = dynamic_cast<PrimedTnt *>(world.entities.back().get());
  assert(chained && chained->getOwner(world) == player.get() && chained->fuse == expectedFuse);
  assert(world.getBlock(pos).isAir() && world.random.nextInt() == expectedTnt.nextInt());
  hit.sourceEntity = world.entities.back().get();
  world.setBlock(pos, ore, 3);
  ore.block().onExplosionHit(world, pos, ore, hit);
  assert(observed.sawDrop && world.getBlock(pos).isAir());

  const auto infested = Blocks::INFESTED_STONE.defaultState();
  world.rules.mobDrops = false;
  const auto before = world.entities.size();
  world.spawnAfterBreak(pos, infested, nullptr, false);
  assert(world.entities.size() == before + 1 &&
         world.entities.back()->typeName() == "minecraft:silverfish");
  world.rules.blockDrops = false;
  world.spawnAfterBreak(pos, infested, nullptr, true);
  assert(world.entities.size() == before + 1);

  world.setBlock(pos, Blocks::CHEST.defaultState(), 3);
  auto chest = chestEntityAt(world, pos);
  assert(chest);
  for (int i = 2; i < chest->containerSize(); ++i)
    chest->setItem(i, itemStack(Items::STONE, 1));
  LootTableRegistry registry;
  std::string error;
  assert(registry.loadSingleJson("test:split", R"({"pools":[{"rolls":1,
    "entries":[{"type":"minecraft:item","name":"minecraft:diamond",
    "functions":[{"function":"minecraft:set_count","count":2}]}]}]})", error));
  Random actual(3);
  Random expected(3);
  (void)expected.nextInt(2); // shuffle the two slots
  (void)expected.nextInt(2); // shuffle the two resulting stacks
  registry.find("test:split")->fill(*chest, LootParams{.legacyRandom = &actual});
  assert(chest->getItem(0).is(Items::DIAMOND) &&
         chest->getItem(1).is(Items::DIAMOND));
  assert(actual.nextInt() == expected.nextInt());
}

void testLootDamageTagsAndSkullName() {
  Random random(3);
  std::string error;
  LootConditionNode condition;
  assert(parseLootPredicateJson(R"({"condition":"minecraft:damage_source_properties",
    "predicate":{"tags":[{"id":"minecraft:is_fire","expected":true}]}})",
    condition, error));
  for (const auto &[kind, isFire] : {std::pair{DamageKind::LightningBolt, false},
                                    std::pair{DamageKind::OnFire, true},
                                    std::pair{DamageKind::Lava, true}}) {
    const auto source = DamageSource::fromKind(kind);
    LootContext ctx(LootParams{.origin = Vec3{}, .damageSource = &source},
                    LootRng(&random));
    assert(evaluateLootCondition(condition, ctx) == isFire);
  }

  SkullBlockEntity skull;
  nbt::Tag name = nbt::Tag::makeCompound();
  name.put("text", nbt::Tag::makeString("Keeper"));
  name.put("color", nbt::Tag::makeString("gold"));
  skull.customName = name;
  LootContext ctx(LootParams{.blockEntity = &skull}, LootRng(&random));
  for (const std::string_view json : {
      R"({"function":"minecraft:copy_components","source":"block_entity","include":["minecraft:custom_name"]})",
      R"({"function":"minecraft:copy_name","source":"block_entity"})"}) {
    std::vector<LootFunctionNode> functions;
    assert(parseLootItemModifierJson(json, functions, error));
    const auto head = applyLootFunctions(functions, itemStack(Items::PLAYER_HEAD, 1), ctx);
    assert(head.components->customNameTag() && *head.components->customNameTag() == name);
  }
}

void testExplorationMapClaimsAndStorageComponents() {
  World world;
  world.loadChunk(0, 0);
  auto *chunk = world.chunkMap().findWorldChunk(0, 0);
  assert(chunk);
  auto &start = worldgen::chunkStructureData(*chunk).starts["minecraft:buried_treasure"];
  start.pieces.emplace_back();
  LootFunctionNode fn;
  fn.kind = LootFunctionNode::Kind::ExplorationMap;
  const auto base = withItemCustomName(itemStack(Items::MAP, 4), "Blank");
  LootContext noOrigin(LootParams{.world = &world}, LootRng(&world.random));
  assert(applyLootFunction(fn, base, noOrigin) == base && start.references == 0);
  LootContext ctx(LootParams{.world = &world, .origin = Vec3{0, 64, 0}},
                  LootRng(&world.random));
  const auto filled = applyLootFunction(fn, base, ctx);
  assert(filled.is(Items::FILLED_MAP) && filled.count == 1);
  assert(!filled.components->has(ComponentId::CustomName) && start.references == 1);
  assert(applyLootFunction(fn, base, ctx) == base);

  std::string error;
  std::vector<LootFunctionNode> functions;
  assert(parseLootItemModifierJson(R"({"function":"minecraft:set_components",
    "components":{"!minecraft:jukebox_playable":{}}})", functions, error));
  const auto disc = itemStack("minecraft:music_disc_13");
  assert(!JukeboxBlockEntity::songIdOf(disc).empty());
  const auto removed = applyLootFunctions(functions, disc, ctx);
  assert(JukeboxBlockEntity::songIdOf(removed).empty());

  const Pos pos{3, 64, 3};
  const auto spawnerState = Blocks::SPAWNER.defaultState();
  world.setBlock(pos, spawnerState, 3);
  const auto spawner = spawnerEntityAt(world, pos);
  assert(spawner);
  assert(parseLootItemModifierJson(R"({"function":"minecraft:set_components",
    "components":{"minecraft:entity_data":{"id":"minecraft:skeleton"}}})",
    functions, error));
  const auto egg = applyLootFunctions(functions, itemStack("minecraft:pig_spawn_egg"), ctx);
  BlockUseContext use;
  use.heldItem = &egg;
  assert(spawnerState.block().useItemOn(world, pos, spawnerState, use));
  assert(spawner->entityId() == "minecraft:skeleton");
  assert(parseLootItemModifierJson(R"({"function":"minecraft:set_components",
    "components":{"!minecraft:entity_data":{}}})", functions, error));
  const auto removedEgg = applyLootFunctions(functions, egg, ctx);
  use.heldItem = &removedEgg;
  assert(!spawnerState.block().useItemOn(world, pos, spawnerState, use));
  assert(spawner->entityId() == "minecraft:skeleton");
}

void testLootBatch3SelectionAndTransmutation() {
  LootTableRegistry registry;
  std::string error;
  assert(registry.loadSingleJson("test:selection", R"({
    "pools":[{"rolls":0,"bonus_rolls":10,"entries":[
      {"type":"minecraft:alternatives","children":[
        {"type":"minecraft:group","children":[
          {"type":"minecraft:item","name":"minecraft:diamond","conditions":[
            {"condition":"minecraft:random_chance","chance":0}]}]},
        {"type":"minecraft:item","name":"minecraft:stick","functions":[
          {"function":"minecraft:set_count","count":3},
          {"function":"minecraft:set_name","name":"Kept"},
          {"function":"minecraft:set_item","item":"minecraft:iron_sword"}]}]}]}]
  })", error));
  LootEntry entry;
  entry.weight = 1;
  entry.quality = 10;
  assert(entry.effectiveWeight(0.7f) == 8);
  Random random(3);
  LootContext ctx(LootParams{.luck = 0.7f}, LootRng(&random), &registry);
  const auto drops = registry.find("test:selection")->getRandomItems(ctx);
  assert(drops.size() == 21);
  for (const auto &drop : drops) {
    assert(drop.is(Items::IRON_SWORD) && drop.count == 1);
    assert(drop.components && drop.components->customNamePlain() == "Kept");
  }
}

void testLootBatch3ModifiersAndTargets() {
  World world;
  ServerPlayer player(world, {}, "Keeper");
  player.profileProperties = {{"textures", "signed", "signature"},
                              {"textures", "unsigned", std::nullopt}};
  const auto tool = itemStack(Items::IRON_SWORD);
  LootParams params{.world = &world,
                    .targetEntity = &player,
                    .interactingEntity = &player,
                    .tool = &tool};
  auto modify = [&](std::string_view json, ItemStack stack) {
    std::string error;
    std::vector<LootFunctionNode> functions;
    assert(parseLootItemModifierJson(json, functions, error));
    LootContext ctx(params, LootRng(&world.random));
    return applyLootFunctions(functions, std::move(stack), ctx);
  };
  const auto stick = itemStack(Items::STICK);
  const auto omitted = modify(R"({"function":"minecraft:copy_components","source":"tool",
    "exclude":["max_damage","damage"]})", stick);
  const auto empty = modify(R"({"function":"minecraft:copy_components","source":"tool",
    "include":[]})", stick);
  assert(omitted.maxStackSize() == 1 && empty == stick);
  const auto named = withItemCustomName(stick, "Original");
  const auto cleared = modify(R"({"function":"minecraft:copy_name",
    "source":"interacting_entity"})", named);
  assert(!itemHasComponent(cleared, "minecraft:custom_name"));
  params.thisEntity = &player;
  params.attackingEntity = &player;
  params.directAttackingEntity = &player;
  params.lastDamagePlayer = &player;
  player.setCustomName("Donor");
  for (const std::string_view source : {"this", "attacker", "direct_attacker",
                                      "attacking_player", "target_entity",
                                      "interacting_entity"}) {
    const std::string fn = R"({"function":"minecraft:copy_name","source":")" +
                           std::string(source) + R"("})";
    const auto copied = modify(fn, named);
    assert(copied.components && copied.components->customNamePlain() == "Donor");
  }
  player.setCustomName(std::nullopt);
  for (const std::string_view target : {"target_entity", "interacting_entity"}) {
    const std::string predicate = R"({"condition":"minecraft:entity_properties","entity":")" +
        std::string(target) + R"(","predicate":{"type":"minecraft:player"}})";
    LootConditionNode node;
    std::string error;
    LootContext ctx(params, LootRng(&world.random));
    assert(parseLootPredicateJson(predicate, node, error));
    assert(evaluateLootCondition(node, ctx));
  }
  const auto head = modify(R"({"function":"minecraft:fill_player_head",
    "entity":"target_entity"})", itemStack(Items::PLAYER_HEAD));
  assert(head.components);
  const auto &profile = *head.components->getExtra("minecraft:profile");
  assert(profile.get("name")->asStringView() == player.username);
  assert(profile.get("id")->asInts() ==
         std::vector<std::int32_t>(player.uuid.begin(), player.uuid.end()));
  const auto &properties = profile.get("properties")->asList();
  assert(properties.size() == 2 && properties[0].get("signature"));
  assert(properties[1].get("value")->asStringView() == "unsigned" &&
         !properties[1].get("signature"));
  const auto text = modify(R"([
    {"function":"minecraft:set_name","entity":"target_entity",
     "name":{"selector":"@s","color":"gold"}},
    {"function":"minecraft:set_name","target":"item_name",
     "name":["Base",{"translate":"test.suffix"}]},
    {"function":"minecraft:set_lore","mode":"replace_all","lore":[{"text":"A"}]},
    {"function":"minecraft:set_lore","mode":"insert","offset":0,"lore":["B"]},
    {"function":"minecraft:set_lore","mode":"replace_section","offset":1,"size":1,
     "lore":[{"translate":"test.key"}]},
    {"function":"minecraft:set_lore","mode":"append","entity":"interacting_entity",
     "lore":[{"selector":"@s","italic":false}]}
  ])", stick);
  assert(text.components && text.components->customNamePlain() == "Keeper");
assert(text.components->customNameTag()->get("color")->asStringView() == "gold");
assert(text.components->itemNameTag()->isList());
const auto &loreTag = *text.components->getExtra("minecraft:lore");
  const auto &lore = loreTag.asList();
  assert(lore.size() == 3 && lore[0].isString() &&
         lore[0].asStringView() == "B");
  assert(lore[1].get("translate")->asStringView() == "test.key");
  assert(lore[2].get("text")->asStringView() == "Keeper" && lore[2].get("italic"));
  // Verify mixed lore list round-trips cleanly through binary NBT without leaking wrappers.
  {
    nbt::RootTag wrap{"", nbt::Tag::makeCompound()};
    wrap.value.put("lore", loreTag);
    const auto back = nbt::parseRoot(nbt::writeRoot(wrap));
    const auto &rtLore = back.value.get("lore")->asList();
    assert(rtLore.size() == 3 && rtLore[0].isString() &&
           rtLore[0].asStringView() == "B");
    assert(rtLore[1].isCompound() &&
           rtLore[1].get("translate")->asStringView() == "test.key");
  }
  for (const auto *block : {&Blocks::WHEAT, &Blocks::CARROTS, &Blocks::BEETROOTS}) {
    params.blockState = block->defaultState().with("age", "2");
    const auto copied = modify(R"({"function":"minecraft:copy_state",
      "block":"minecraft:wheat","properties":["age"]})", stick);
    if (block == &Blocks::BEETROOTS)
      assert(!itemHasComponent(copied, "minecraft:block_state"));
    else
      assert(copied.components && copied.components->get<ComponentId::BlockState>() && copied.components->get<ComponentId::BlockState>()->at("age") == "2");
  }
}

void testLootBatch3DynamicDropsXpAndInstrumentTags() {
  TempDir tmp;
  writeTextFile(tmp.path / "data/test/tags/instrument/nested.json",
                R"({"values":["minecraft:dream_goat_horn","minecraft:sing_goat_horn"]})");
  writeTextFile(tmp.path / "data/test/tags/instrument/ordered.json",
                R"({"values":["minecraft:feel_goat_horn","#test:nested",
                              "minecraft:feel_goat_horn"]})");
  auto registry = std::make_shared<LootTableRegistry>();
  const std::array packs{tmp.path};
  assert(registry->load({}, packs));
  std::string error;
  assert(registry->loadSingleItemModifierJson("test:horn",
    R"({"function":"minecraft:set_instrument","options":"#test:ordered"})", error));
  for (const auto &[block, dynamic] :
       {std::pair{"shulker_box", "contents"}, std::pair{"decorated_pot", "sherds"}}) {
    const std::string id = "minecraft:blocks/" + std::string(block);
    const std::string table = R"({"pools":[{"rolls":1,"entries":[
      {"type":"minecraft:dynamic","name":")" + std::string(dynamic) + R"("}]}]})";
    assert(registry->loadSingleJson(id, table, error));
  }

  World world;
  world.setLootTables(registry);
  Random actual(3), expected(3);
  LootContext ctx(LootParams{.world = &world}, LootRng(&actual));
  const auto *functions = registry->findItemModifier("test:horn");
  assert(functions);
  const std::array options{"minecraft:feel_goat_horn", "minecraft:dream_goat_horn",
                           "minecraft:sing_goat_horn"};
  for (int i = 0; i < 8; ++i) {
    const auto horn = applyLootFunctions(*functions, itemStack(Items::GOAT_HORN), ctx);
    assert(horn.components->get<ComponentId::Instrument>() && *horn.components->get<ComponentId::Instrument>() == options[expected.nextInt(3)]);
  }

  const Pos pos{2, 64, 2};
  const auto pot = Blocks::DECORATED_POT.defaultState();
  assert(world.evaluateBlockLoot(pos, pot).empty());
  ShulkerBoxBlockEntity shulker(pos);
  shulker.setItem(2, itemStack(Items::DIAMOND, 3));
  const BlockLootOptions boxOptions{.blockEntity = &shulker};
  assert(world.evaluateBlockLoot(pos, pot, boxOptions).empty());
  const auto contents = world.evaluateBlockLoot(
      pos, Blocks::SHULKER_BOX.defaultState(), boxOptions);
  assert(contents.size() == 1 && contents[0].is(Items::DIAMOND) &&
         contents[0].count == 3);
  assert(registry->loadSingleJson("test:pending_box", R"({"pools":[{"rolls":1,
    "entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})", error));
  shulker.setItem(2, {});
  shulker.setLootTable(std::string("test:pending_box"), 7);
  const auto unpacked = world.evaluateBlockLoot(
      pos, Blocks::SHULKER_BOX.defaultState(), boxOptions);
  assert(unpacked.size() == 1 && unpacked[0].id() == "minecraft:apple" && !shulker.lootTable);

  world.rules.blockDrops = false;
  for (const auto *block : {&Blocks::IRON_ORE, &Blocks::SCULK}) {
    Random before = world.random;
    block->spawnAfterBreak(world, pos, block->defaultState(), {}, true);
    assert(world.random.nextInt() == before.nextInt());
  }
}

void testS5DP0MobLootRegistrySeedAndLegacyRandomSequences() {
  // S5D-P0-1: LivingEntity::dropFromLootTable resolves from world.lootTables()
  // (honoring datapack overrides) and forwards DeathLootTable + DeathLootTableSeed.
  {
    World world;
    world.loadChunk(0, 0);
    auto reg = std::make_shared<LootTableRegistry>(defaultLootTableRegistry());
    std::string err;
    assert(reg->loadSingleJson(
        "minecraft:entities/pig",
        R"({"type":"minecraft:entity","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]}]})",
        err));
    assert(reg->loadSingleJson(
        "custom:seeded_mob",
        R"({"type":"minecraft:entity","pools":[{"rolls":10,"entries":[
          {"type":"minecraft:item","name":"minecraft:apple","weight":1},
          {"type":"minecraft:item","name":"minecraft:emerald","weight":1},
          {"type":"minecraft:item","name":"minecraft:gold_ingot","weight":1},
          {"type":"minecraft:item","name":"minecraft:iron_ingot","weight":1}
        ]}]})",
        err));
    world.setLootTables(reg);

    auto pig = createMob(world, "minecraft:pig");
    assert(pig != nullptr);
    pig->setPos(0.5, 64.0, 0.5);
    std::vector<ItemStack> pigDrops;
    const DamageSource src = DamageSource::fromKind(DamageKind::Generic);
    pig->dropFromLootTable(world, src, false, pig->getLootTableId(),
                           [&](ItemStack s) { pigDrops.push_back(std::move(s)); });
    assert(pigDrops.size() == 1 && pigDrops[0].is(Items::DIAMOND));

    // DeathLootTable + DeathLootTableSeed determinism + one-shot clear
    auto makeSeededMob = [&](std::int64_t seed) {
      auto m = createMob(world, "minecraft:pig");
      assert(m != nullptr);
      m->setPos(0.5, 64.0, 0.5);
      m->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      m->extraNbt->put("DeathLootTable",
                       nbt::Tag::makeString("custom:seeded_mob"));
      m->extraNbt->put("DeathLootTableSeed", nbt::Tag::makeLong(seed));
      return m;
    };
    auto m1 = makeSeededMob(123456789LL);
    auto m2 = makeSeededMob(123456789LL);
    std::vector<std::string> ids1, ids2;
    m1->dropFromLootTable(world, src, false, m1->getLootTableId(),
                          [&](ItemStack s) { ids1.push_back(std::string(s.id())); });
    m2->dropFromLootTable(world, src, false, m2->getLootTableId(),
                          [&](ItemStack s) { ids2.push_back(std::string(s.id())); });
    assert(ids1.size() == 10 && ids1 == ids2);
    // Calling die() -> dropFromLootTable(world, src, false) clears one-shot
    // DeathLootTable per Mob.java:420.
    m1->die(world, src);
    assert(!m1->extraNbt->contains("DeathLootTable"));
    assert(m1->getLootTableId() == "minecraft:entities/pig");

    // B1-R5: Invalid DeathLootTable resource location falls back to default mob
    // loot (Mob.java:412-426, ResourceKey.java:17-19, Identifier.java:78-100),
    // while "" / "minecraft:empty" remain explicitly empty.
    for (const char *badId :
         {"INVALID:UPPER", "bad table!", "a:b:c", "..:foo"}) {
      auto badMob = createMob(world, "minecraft:pig");
      assert(badMob != nullptr);
      badMob->setPos(0.5, 64.0, 0.5);
      badMob->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      badMob->extraNbt->put("DeathLootTable", nbt::Tag::makeString(badId));
      assert(badMob->getLootTableId() == "minecraft:entities/pig");
      std::vector<ItemStack> fallbackDrops;
      badMob->dropFromLootTable(
          world, src, false, badMob->getLootTableId(),
          [&](ItemStack s) { fallbackDrops.push_back(std::move(s)); });
      assert(fallbackDrops.size() == 1 && fallbackDrops[0].is(Items::DIAMOND));
    }
    // Empty string "" and "minecraft:empty" stay explicitly empty (drop nothing)
    // and clear one-shot DeathLootTable when dropFromLootTable(world, src, ...) runs.
    for (const char *emptyId : {"", "minecraft:empty"}) {
      auto emptyMob = createMob(world, "minecraft:pig");
      assert(emptyMob != nullptr);
      emptyMob->setPos(0.5, 64.0, 0.5);
      emptyMob->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      emptyMob->extraNbt->put("DeathLootTable", nbt::Tag::makeString(emptyId));
      const std::string resolved = emptyMob->getLootTableId();
      assert(resolved.empty() || resolved == "minecraft:empty");
      std::vector<ItemStack> noDrops;
      emptyMob->dropFromLootTable(
          world, src, false, resolved,
          [&](ItemStack s) { noDrops.push_back(std::move(s)); });
      assert(noDrops.empty());
      emptyMob->die(world, src);
      assert(!emptyMob->extraNbt->contains("DeathLootTable"));
    }
    // Syntactically valid nonexistent resource location does NOT fall back to default.
    {
      auto missingMob = createMob(world, "minecraft:pig");
      assert(missingMob != nullptr);
      missingMob->extraNbt =
          std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      missingMob->extraNbt->put("DeathLootTable",
                                nbt::Tag::makeString("minecraft:no_such_table"));
      assert(missingMob->getLootTableId() == "minecraft:no_such_table");
      std::vector<ItemStack> noDrops;
      missingMob->dropFromLootTable(
          world, src, false, missingMob->getLootTableId(),
          [&](ItemStack s) { noDrops.push_back(std::move(s)); });
      assert(noDrops.empty());
    }
    // Valid unprefixed path normalizes to minecraft:<path>.
    {
      auto normMob = createMob(world, "minecraft:zombie");
      assert(normMob != nullptr);
      normMob->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      normMob->extraNbt->put("DeathLootTable",
                             nbt::Tag::makeString("entities/pig"));
      assert(normMob->getLootTableId() == "minecraft:entities/pig");
    }
  }

  // S5D-P0-2: Legacy pre-3565 random_sequences NBT stores sequence entries
  // directly under `data` (without `sequences` sub-compound). Both direct
  // RandomSequences::fromNbt and disk RandomSequences::load (via DFU) must
  // preserve saved sequence progress instead of wiping it.
  {
    const std::int64_t expectedLo = 0x1122334455667788LL;
    const std::int64_t expectedHi = static_cast<std::int64_t>(0x99aabbccddeeff01ULL);

    nbt::RootTag legacyDoc{"", nbt::Tag::makeCompound()};
    legacyDoc.value.put("DataVersion", nbt::Tag::makeInt(3465));
    nbt::Tag data = nbt::Tag::makeCompound();
    nbt::Tag seqEntry = nbt::Tag::makeCompound();
    seqEntry.put("source", nbt::Tag::makeLongArray({expectedLo, expectedHi}));
    data.put("minecraft:blocks/stone", std::move(seqEntry));
    legacyDoc.value.put("data", std::move(data));

    // Direct fromNbt
    const RandomSequences direct = RandomSequences::fromNbt(legacyDoc);
    assert(direct.salt() == 0);
    const RandomSequence *s1 = direct.find("minecraft:blocks/stone");
    assert(s1 != nullptr);
    assert(s1->random().engine().seedLo() == expectedLo);
    assert(s1->random().engine().seedHi() == expectedHi);

    // Disk load through SavedData::loadFile + DataFixer::upgradeSavedDataNbt
    TempDir tmp;
    const auto seqPath = randomSequencesPath(tmp.path);
    saved_data::writeGzipNbtAtomic(seqPath, legacyDoc, false);
    const RandomSequences fromDisk = RandomSequences::load(seqPath);
    assert(fromDisk.salt() == 0);
    const RandomSequence *s2 = fromDisk.find("minecraft:blocks/stone");
    assert(s2 != nullptr);
    assert(s2->random().engine().seedLo() == expectedLo);
    assert(s2->random().engine().seedHi() == expectedHi);
  }
  // S5D-P1-8: SNBT built-in operations bool()/uuid() & trailing whitespace in
  // set_custom_data (TagParser.parseFully + SnbtOperations.java:31-73).
  {
    LootTableRegistry reg;
    std::string err;
    const std::string tableJson = R"({
      "type": "minecraft:generic",
      "pools": [{
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:stone",
          "functions": [{
            "function": "minecraft:set_custom_data",
            "tag": "  {flag:bool(1), zero:bool(0.0), neg:bool(-2.5), t:bool(true), f:bool(false), id:uuid(\"12345678-9abc-def0-1234-56789abcdef0\")}   \t\n"
          }]
        }]
      }]
    })";
    assert(reg.loadSingleJson("test:snbt_ops", tableJson, err));
    const LootTable *tbl = reg.find("test:snbt_ops");
    assert(tbl != nullptr);
    World world;
    LootParams params;
    params.world = &world;
    Random rng(42);
    LootContext ctx(params, LootRng(&rng), &reg);
    const auto drops = tbl->getRandomItems(ctx);
    assert(drops.size() == 1 && drops[0].components);
    const auto *cdPtr =
drops[0].components->getExtra("minecraft:custom_data");
assert(cdPtr != nullptr && cdPtr->isCompound());
const nbt::Tag &cd = *cdPtr;
    assert(cd.get("flag") && cd.get("flag")->isByte() &&
           cd.get("flag")->asNumber() == 1);
    assert(cd.get("zero") && cd.get("zero")->isByte() &&
           cd.get("zero")->asNumber() == 0);
    assert(cd.get("neg") && cd.get("neg")->isByte() &&
           cd.get("neg")->asNumber() == 1);
    assert(cd.get("t") && cd.get("t")->isByte() && cd.get("t")->asNumber() == 1);
    assert(cd.get("f") && cd.get("f")->isByte() && cd.get("f")->asNumber() == 0);
    const nbt::Tag *uuidTag = cd.get("id");
    assert(uuidTag && uuidTag->isIntArray() && uuidTag->asInts().size() == 4);
    assert(uuidTag->asInts()[0] == 0x12345678);
    assert(uuidTag->asInts()[1] == static_cast<std::int32_t>(0x9abcdef0u));
    assert(uuidTag->asInts()[2] == 0x12345678);
    assert(uuidTag->asInts()[3] == static_cast<std::int32_t>(0x9abcdef0u));

    // Reject invalid SNBT built-in operations and trailing non-whitespace junk.
    assert(!reg.loadSingleJson("test:bad_bool", R"({
      "pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stone",
        "functions":[{"function":"minecraft:set_custom_data","tag":"{x:bool(\"str\")}"}]}]}]
    })", err));
    assert(!reg.loadSingleJson("test:bad_uuid", R"({
      "pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stone",
        "functions":[{"function":"minecraft:set_custom_data","tag":"{x:uuid(\"not-a-uuid\")}"}]}]}]
    })", err));
    assert(!reg.loadSingleJson("test:bad_op", R"({
      "pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stone",
        "functions":[{"function":"minecraft:set_custom_data","tag":"{x:unknown(1)}"}]}]}]
    })", err));
    assert(!reg.loadSingleJson("test:bad_trailing", R"({
      "pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stone",
        "functions":[{"function":"minecraft:set_custom_data","tag":"{x:1} trailing"}]}]}]
    })", err));

    // Direct parseSnbtTag coverage for bool() and compact dashed uuid().
    {
      command::StringReader r1("bool(2b)");
      auto b = command::parseSnbtTag(r1);
      assert(b && b->isByte() && b->asNumber() == 1);
      command::StringReader r2("uuid(\"0-0-0-0-1\")");
      auto u = command::parseSnbtTag(r2);
      assert(u && u->isIntArray() &&
             u->asInts() == std::vector<std::int32_t>({0, 0, 0, 1}));
    }
  }
}

} // namespace

int main() {
  testAll1326VanillaTablesParse();
  testNumberProvidersAndIntRange();
  testLootContextOwnershipAndNumericBoundaries();
  testCheckedLootJsonIntegers();
  testLootArithmeticAndLocationBoundaries();
  testAcyclicLootTableNestingLimit();
  testEntriesWeightsAlternativesCyclesTagDynamicSplitter();
  testLt1FunctionsAndTodoMarkers();
  testLt2BlockTablesAndToolEnchantments();
  testLt2MobTablesAndConditions();
  testLt2CopyStateCopyComponentsLocationAndEnchantLevels();
  testDataPackOverlay();
  testRandomSequencesAndPersistence();
  testRandomSequenceHandlesOutliveEntriesAndOwner();
  testPiglinBarteringWorldE2E();
  testLt3BlockDropsIntegration();
  testLt4EntityDropsAndShearingIntegration();
  testLt5TailFunctionsAndContainerFill();
  testActiveBlockLootAndRecipes();
  testCorruptSequencesAndServerClockLoot();
  testLootModifierRegressions();
  testFarmDrops();
  testExplosionCallbacksAndFillRandom();
  testLootDamageTagsAndSkullName();
  testExplorationMapClaimsAndStorageComponents();
  testLootBatch3SelectionAndTransmutation();
  testLootBatch3ModifiersAndTargets();
  testLootBatch3DynamicDropsXpAndInstrumentTags();
  testS5DP0MobLootRegistrySeedAndLegacyRandomSequences();
  std::cout << "loot_tests ok\n";
  return 0;
}
