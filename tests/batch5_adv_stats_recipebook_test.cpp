#include "tuff/core/nbt.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool condition, const std::string &msg) {
  if (!condition)
    throw std::runtime_error(msg);
}

Bytes extractPayloadAndCheckId(Bytes frameBytes, int expectedPacketId) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected exactly one valid framed packet");
  Reader r(*body);
  const int pid = r.varInt();
  require(pid == expectedPacketId,
          "packet id mismatch: got " + std::to_string(pid) + ", expected " +
              std::to_string(expectedPacketId));
  auto rest = r.raw(r.remaining());
  return Bytes(rest.begin(), rest.end());
}

nbt::Tag readNetworkNbtField(Reader &r) {
  std::size_t consumed = 0;
  nbt::Tag tag = nbt::readNetworkAny(r.data.subspan(r.pos), &consumed);
  r.pos += consumed;
  return tag;
}

std::filesystem::path resolveProtocolDir(const char *arg) {
  std::filesystem::path p = arg ? std::filesystem::path(arg)
                                : std::filesystem::path("assets/protocol775");
  if (!std::filesystem::exists(p / "packet_ids.tsv")) {
    const std::filesystem::path fallback(
        "/home/zhddsj/cpp/redstone-cpp/assets/protocol775");
    if (std::filesystem::exists(fallback / "packet_ids.tsv"))
      return fallback;
  }
  return p;
}

void testAdvancementsCoreAndTriggers(const std::filesystem::path &scratchDir) {
  AdvancementRegistry reg = AdvancementRegistry::createBuiltinVanilla();
  require(reg.contains("minecraft:story/root"), "missing story/root");
  require(reg.contains("minecraft:story/mine_diamond"),
          "missing story/mine_diamond");
  require(reg.contains("minecraft:nether/root"), "missing nether/root");
  require(reg.contains("minecraft:end/root"), "missing end/root");
  require(reg.contains("minecraft:end/kill_dragon"), "missing end/kill_dragon");
  require(reg.contains("minecraft:adventure/root"), "missing adventure/root");
  require(reg.contains("minecraft:husbandry/root"), "missing husbandry/root");

  // Layout positions should be computed cleanly.
  const auto *storyRoot = reg.get("minecraft:story/root");
  const auto *mineStone = reg.get("minecraft:story/mine_stone");
  require(storyRoot && storyRoot->display && storyRoot->display->x == 0.0f,
          "story/root x must be 0");
  require(mineStone && mineStone->display && mineStone->display->x == 1.0f,
          "story/mine_stone x must be 1");

  // Load datapack JSON with CNF AND/OR requirements and rewards.
  const std::filesystem::path packDir = scratchDir / "datapack";
  std::filesystem::create_directories(packDir / "data" / "custom" / "advancement");
  {
    std::ofstream out(packDir / "data" / "custom" / "advancement" /
                      "master_crafter.json");
    out << R"({
      "parent": "minecraft:story/root",
      "display": {
        "icon": { "id": "minecraft:diamond_pickaxe", "count": 1 },
        "title": { "text": "Master Crafter" },
        "description": { "text": "Craft or smelt" },
        "frame": "challenge",
        "show_toast": true,
        "announce_to_chat": true,
        "hidden": false
      },
      "criteria": {
        "has_diamond": {
          "trigger": "minecraft:inventory_changed",
          "conditions": { "items": [ { "items": "minecraft:diamond", "count": { "min": 2 } } ] }
        },
        "smelted_iron": {
          "trigger": "minecraft:recipe_unlocked",
          "conditions": { "recipe": "minecraft:iron_ingot_from_smelting_iron_ore" }
        },
        "entered_nether": {
          "trigger": "minecraft:changed_dimension",
          "conditions": { "to": "minecraft:the_nether" }
        },
        "secret_impossible": {
          "trigger": "minecraft:impossible"
        }
      },
      "requirements": [
        [ "has_diamond", "smelted_iron" ],
        [ "entered_nether" ],
        [ "has_diamond", "secret_impossible" ]
      ],
      "rewards": {
        "experience": 42,
        "recipes": [ "minecraft:beacon" ],
        "loot": [ "minecraft:chests/simple_dungeon" ],
        "function": "custom:celebrate"
      },
      "sends_telemetry_event": true
    })";
  }
  const auto loadStats = reg.loadDatapackDirectory(packDir);
  require(loadStats.loadedCount == 1 && loadStats.parseErrors == 0,
          "expected 1 custom datapack advancement loaded");
  const auto *customAdv = reg.get("custom:master_crafter");
  require(customAdv != nullptr, "missing custom:master_crafter");
  require(customAdv->rewards.experience == 42, "reward xp mismatch");
  require(customAdv->display &&
              customAdv->display->frame == AdvancementFrame::Challenge,
          "frame mismatch");

  PlayerAdvancements adv;
  int masterRewardCalls = 0;
  int lastXp = 0;
  int announceCalls = 0;
  adv.setRewardCallback([&](const tuff::adv::AdvancementDefinition &d) {
    if (d.id == "custom:master_crafter") {
      ++masterRewardCalls;
      lastXp = d.rewards.experience;
    }
  });
  adv.setAnnounceCallback([&](const tuff::adv::AdvancementDefinition &) { ++announceCalls; });

  // First dirty sync: before any advancement is completed, trees are hidden per
  // vanilla AdvancementVisibilityEvaluator.
  const AdvancementSyncUpdate initSync = adv.consumeDirtyUpdate(reg);
  require(initSync.reset, "initial sync must have reset=true");
  require(initSync.added.empty(),
          "initial sync with zero progress must hide unfinished trees");

  // Impossible trigger must NEVER fire automatically.
  require(CriteriaTriggerEngine::dispatch(CriteriaTriggerId::Impossible, reg,
                                          adv, TriggerContext{}) == 0,
          "impossible trigger must not fire");

  // Trigger inventory_changed with 1 diamond (does not satisfy min: 2 on custom,
  // but DOES satisfy minecraft:story/mine_diamond and item tag stone_tool_materials).
  {
    TriggerContext ctx;
    ctx.inventoryItems.push_back(itemStack("minecraft:cobblestone", 1));
    ctx.inventoryItems.push_back(itemStack("minecraft:diamond", 1));
    ctx.timestampEpochMillis = 1764877021000LL; // 2025-12-04T19:37:01Z
    const std::size_t hits =
        CriteriaTriggerEngine::onInventoryChanged(reg, adv, ctx);
    require(hits >= 2, "expected stone_tool_materials & diamond triggers");
    require(adv.isDone("minecraft:story/mine_stone"),
            "story/mine_stone should complete via #minecraft:stone_tool_materials");
    require(adv.isDone("minecraft:story/mine_diamond"),
            "story/mine_diamond should complete");
    require(!adv.isDone("custom:master_crafter"),
            "custom:master_crafter needs min: 2 diamonds");
  }

  // Trigger changed_dimension to nether -> satisfies clause [entered_nether] + nether/root.
  {
    TriggerContext ctx;
    ctx.fromDimension = "minecraft:overworld";
    ctx.toDimension = "minecraft:the_nether";
    ctx.timestampEpochMillis = 1764877022000LL;
    CriteriaTriggerEngine::onChangedDimension(reg, adv, ctx);
    require(adv.isDone("minecraft:nether/root"), "nether/root should complete");
    require(!adv.isDone("custom:master_crafter"),
            "master_crafter still missing diamond count >= 2");
  }

  // Trigger inventory_changed with 2 diamonds -> completes custom:master_crafter!
  {
    TriggerContext ctx;
    ctx.inventoryItems.push_back(itemStack("minecraft:diamond", 2));
    ctx.timestampEpochMillis = 1764877023000LL;
    CriteriaTriggerEngine::onInventoryChanged(reg, adv, ctx);
    require(adv.isDone("custom:master_crafter"),
            "custom:master_crafter should now complete");
    require(masterRewardCalls == 1 && lastXp == 42,
            "reward callback must trigger exactly once for custom:master_crafter");
  }

  // Verify incremental dirty update contains newly completed progress & children.
  const AdvancementSyncUpdate incSync = adv.consumeDirtyUpdate(reg);
  require(!incSync.reset, "incremental sync must have reset=false");
  require(incSync.progress.contains("custom:master_crafter"),
          "incremental sync must include custom:master_crafter progress");
  const auto &critTs =
      incSync.progress.at("custom:master_crafter").criteria.at("has_diamond");
  require(critTs.granted &&
              critTs.obtainedIsoUtc == "2025-12-04T19:37:03Z",
          "ISO-8601 UTC timestamp mismatch: " + critTs.obtainedIsoUtc);

  // Test remaining trigger types!
  {
    // player_killed_entity (ender dragon + return_to_sender with killingBlow)
    TriggerContext killCtx;
    killCtx.entityType = "minecraft:ender_dragon";
    CriteriaTriggerEngine::onPlayerKilledEntity(reg, adv, killCtx);
    require(adv.isDone("minecraft:end/kill_dragon"),
            "end/kill_dragon should complete");

    TriggerContext ghastCtx;
    ghastCtx.entityType = "minecraft:ghast";
    ghastCtx.damageTags.push_back("minecraft:is_projectile");
    ghastCtx.directDamageEntityType = "minecraft:fireball";
    CriteriaTriggerEngine::onPlayerKilledEntity(reg, adv, ghastCtx);
    require(adv.isDone("minecraft:nether/return_to_sender"),
            "nether/return_to_sender should complete");

    // entity_killed_player
    TriggerContext deathCtx;
    deathCtx.entityType = "minecraft:zombie";
    CriteriaTriggerEngine::onEntityKilledPlayer(reg, adv, deathCtx);
    require(adv.isDone("minecraft:adventure/root"),
            "adventure/root should complete on entity_killed_player");

    // consume_item
    TriggerContext eatCtx;
    eatCtx.item = itemStack("minecraft:apple", 1);
    CriteriaTriggerEngine::onConsumeItem(reg, adv, eatCtx);
    require(adv.isDone("minecraft:husbandry/root"),
            "husbandry/root should complete on consume_item");

    // placed_block
    TriggerContext placeCtx;
    placeCtx.blockId = "minecraft:wheat";
    CriteriaTriggerEngine::onPlacedBlock(reg, adv, placeCtx);
    require(adv.isDone("minecraft:husbandry/plant_seed"),
            "husbandry/plant_seed should complete on placed_block");

    // enter_block
    TriggerContext enterCtx;
    enterCtx.blockId = "minecraft:end_gateway";
    CriteriaTriggerEngine::onEnterBlock(reg, adv, enterCtx);
    require(adv.isDone("minecraft:end/enter_end_gateway"),
            "end/enter_end_gateway should complete on enter_block");

    // location
    TriggerContext locCtx;
    locCtx.dimension = "minecraft:the_end";
    locCtx.structure = "minecraft:end_city";
    CriteriaTriggerEngine::onLocation(reg, adv, locCtx);
    require(adv.isDone("minecraft:end/find_end_city"),
            "end/find_end_city should complete on location");

    // bred_animals, tame_animal, enchanted_item, brewed_potion, summoned_entity, hero_of_the_village
    CriteriaTriggerEngine::onBredAnimals(reg, adv, TriggerContext{});
    require(adv.isDone("minecraft:husbandry/breed_an_animal"),
            "breed_an_animal should complete");
    CriteriaTriggerEngine::onTameAnimal(reg, adv, TriggerContext{});
    require(adv.isDone("minecraft:husbandry/tame_an_animal"),
            "tame_an_animal should complete");
    CriteriaTriggerEngine::onEnchantedItem(reg, adv, TriggerContext{});
    require(adv.isDone("minecraft:story/enchant_item"),
            "story/enchant_item should complete");
    CriteriaTriggerEngine::onBrewedPotion(reg, adv, TriggerContext{});
    require(adv.isDone("minecraft:nether/brew_potion"),
            "nether/brew_potion should complete");
    {
      TriggerContext sumCtx;
      sumCtx.entityType = "minecraft:wither";
      CriteriaTriggerEngine::onSummonedEntity(reg, adv, sumCtx);
      require(adv.isDone("minecraft:nether/summon_wither"),
              "nether/summon_wither should complete");
    }
    CriteriaTriggerEngine::onHeroOfTheVillage(reg, adv, TriggerContext{});
    require(adv.isDone("minecraft:adventure/hero_of_the_village"),
            "hero_of_the_village should complete");
  }

  // Test tick, recipe_unlocked, effects_changed, used_totem, nether_travel via custom advancements
  {
    tuff::adv::AdvancementDefinition tickAdv;
    tickAdv.id = "custom:extra_triggers";
    tickAdv.criteria.emplace("t", AdvancementCriterion{"t", CriteriaTriggerId::Tick, {}});
    tickAdv.criteria.emplace("r", AdvancementCriterion{"r", CriteriaTriggerId::RecipeUnlocked, [&]() {
      CriterionConditions c;
      c.recipeId = "minecraft:bread";
      return c;
    }()});
    tickAdv.criteria.emplace("e", AdvancementCriterion{"e", CriteriaTriggerId::EffectsChanged, [&]() {
      CriterionConditions c;
      c.effectIds = {"minecraft:speed"};
      return c;
    }()});
    tickAdv.criteria.emplace("u", AdvancementCriterion{"u", CriteriaTriggerId::UsedTotem, {}});
    tickAdv.criteria.emplace("n", AdvancementCriterion{"n", CriteriaTriggerId::NetherTravel, [&]() {
      CriterionConditions c;
      AdvDistancePredicate dp;
      dp.horizontal.min = 100.0;
      c.distance = dp;
      return c;
    }()});
    require(reg.add(tickAdv), "add custom:extra_triggers");

    CriteriaTriggerEngine::onTick(reg, adv, TriggerContext{});
    {
      TriggerContext c;
      c.recipeId = "minecraft:bread";
      CriteriaTriggerEngine::onRecipeUnlocked(reg, adv, c);
    }
    {
      TriggerContext c;
      c.activeEffects = {"minecraft:speed"};
      CriteriaTriggerEngine::onEffectsChanged(reg, adv, c);
    }
    {
      TriggerContext c;
      c.item = itemStack("minecraft:totem_of_undying", 1);
      CriteriaTriggerEngine::onUsedTotem(reg, adv, c);
    }
    {
      TriggerContext c;
      c.hasStartPosition = true;
      c.startX = 0.0;
      c.startY = 64.0;
      c.startZ = 0.0;
      c.x = 120.0;
      c.y = 64.0;
      c.z = 0.0;
      CriteriaTriggerEngine::onNetherTravel(reg, adv, c);
    }
    require(adv.isDone("custom:extra_triggers"),
            "tick/recipe_unlocked/effects_changed/used_totem/nether_travel must complete");
  }

  // Test revoke and JSON persistence round-trip (<world>/players/advancements/<uuid>.json, DataVersion: 4786)
  require(adv.revokeCriterion(reg, "custom:master_crafter", "has_diamond"),
          "revokeCriterion must succeed");
  require(!adv.isDone("custom:master_crafter"),
          "revoking has_diamond must un-complete custom:master_crafter");

  const std::string uuid = "12345678-1234-3456-9abc-1234567890ab";
  const auto advPath = PlayerAdvancements::advancementFilePath(scratchDir, uuid);
  require(advPath ==
              scratchDir / "players" / "advancements" / (uuid + ".json"),
          "advancementFilePath uses 26.1 players/advancements/<uuid>.json");
  adv.saveToFile(advPath);
  require(std::filesystem::exists(advPath), "advancements json must exist");
  {
    std::ifstream in(advPath);
    std::string raw((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    require(raw.find("\"DataVersion\": 4786") != std::string::npos ||
                raw.find("\"DataVersion\":4786") != std::string::npos,
            "advancements json must contain DataVersion 4786");
  }

  PlayerAdvancements reloaded;
  require(reloaded.loadFromFile(advPath, reg),
          "reloading advancements json must succeed");
  require(reloaded.isDone("minecraft:end/kill_dragon"),
          "reloaded advancements must keep kill_dragon");
  require(!reloaded.isDone("custom:master_crafter"),
          "reloaded advancements must keep revoked state");
  require(reloaded.isDone("custom:extra_triggers"),
          "reloaded advancements must keep custom:extra_triggers");
}

void testStatsCounter(const std::filesystem::path &scratchDir) {
  ServerStatsCounter stats;
  stats.increment(StatCategory::Mined, "minecraft:stone", 12);
  stats.increment(StatCategory::Crafted, "minecraft:crafting_table", 1);
  stats.increment(StatCategory::Used, "minecraft:diamond_pickaxe", 7);
  stats.increment(StatCategory::Broken, "minecraft:wooden_pickaxe", 2);
  stats.increment(StatCategory::PickedUp, "minecraft:diamond", 5);
  stats.increment(StatCategory::Dropped, "minecraft:cobblestone", 3);
  stats.increment(StatCategory::Killed, "minecraft:zombie", 9);
  stats.increment(StatCategory::KilledBy, "minecraft:creeper", 1);
  stats.increment(StatCategory::Custom, "minecraft:jump", 25);

  require(stats.getValue(StatCategory::Mined, "minecraft:stone") == 12,
          "mined stone mismatch");
  require(stats.getValue(StatCategory::Custom, "minecraft:jump") == 25,
          "custom jump mismatch");
  require(statCategoryProtocolId(StatCategory::Mined) == 0 &&
              statCategoryProtocolId(StatCategory::Custom) == 8,
          "stat category protocol IDs mismatch");
  require(customStatProtocolId("minecraft:jump") == 23,
          "custom stat minecraft:jump protocol ID must be 23");

  // Dirty snapshot clears dirty flags.
  const auto dirty1 = stats.dirtySnapshot();
  require(dirty1.size() == 9, "expected 9 dirty stat entries");
  require(!stats.hasDirty(), "dirtySnapshot must clear dirty set");

  // JSON save/load round-trip (<world>/players/stats/<uuid>.json).
  const std::string uuid = "12345678-1234-3456-9abc-1234567890ab";
  const auto statsPath = ServerStatsCounter::statsFilePath(scratchDir, uuid);
  require(statsPath == scratchDir / "players" / "stats" / (uuid + ".json"),
          "statsFilePath uses 26.1 players/stats/<uuid>.json");
  stats.saveToFile(statsPath);
  require(std::filesystem::exists(statsPath), "stats json must exist");
  {
    std::ifstream in(statsPath);
    std::string raw((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
    require(raw.find("\"DataVersion\": 4786") != std::string::npos ||
                raw.find("\"DataVersion\":4786") != std::string::npos,
            "stats json must contain DataVersion 4786");
    require(raw.find("\"minecraft:killed_by\"") != std::string::npos,
            "stats json must serialize killed_by");
  }

  ServerStatsCounter reloaded;
  require(reloaded.loadFromFile(statsPath), "loadFromFile stats must succeed");
  require(reloaded.getValue(StatCategory::Mined, "minecraft:stone") == 12,
          "reloaded mined stone mismatch");
  require(reloaded.getValue(StatCategory::KilledBy, "minecraft:creeper") == 1,
          "reloaded killed_by creeper mismatch");
  require(reloaded.getValue(StatCategory::Custom, "minecraft:jump") == 25,
          "reloaded custom jump mismatch");
}

void testRecipeBookAndKnowledgeBook() {
  ServerRecipeBook book;
  book.setBookSetting(RecipeBookType::Crafting, true, true);
  book.setBookSetting(RecipeBookType::Furnace, false, true);
  book.setBookSetting(RecipeBookType::BlastFurnace, true, false);
  book.setBookSetting(RecipeBookType::Smoker, false, false);

  const std::vector<std::string> initial = {"minecraft:oak_planks",
                                            "minecraft:stick"};
  const auto added = book.addRecipes(initial, true);
  require(added.size() == 2, "expected 2 recipes added");
  require(book.contains("minecraft:oak_planks"), "missing oak_planks");
  require(book.isHighlighted("minecraft:oak_planks"),
          "oak_planks should be highlighted");
  require(book.removeHighlight("minecraft:oak_planks"),
          "removeHighlight must return true");
  require(!book.isHighlighted("minecraft:oak_planks"),
          "oak_planks highlight must be cleared");

  // Knowledge Book with minecraft:recipes component.
  auto comp = std::make_shared<ItemComponentData>();
  std::vector<nbt::Tag> recipeList;
  recipeList.push_back(nbt::Tag::makeString("minecraft:crafting_table"));
  recipeList.push_back(nbt::Tag::makeString("minecraft:furnace"));
  comp->extraComponents.emplace("minecraft:recipes",
                                nbt::Tag::makeList(8, std::move(recipeList)));
  ItemStack kb = itemStack("minecraft:knowledge_book", 1);
  kb.components = comp;
  const auto kbRes = book.applyKnowledgeBook(kb);
  require(kbRes.applied && kbRes.newlyAddedRecipes.size() == 2,
          "knowledge book must unlock 2 new recipes");
  require(book.contains("minecraft:crafting_table") &&
              book.contains("minecraft:furnace"),
          "knowledge book recipes missing");

  // Remove recipe
  const std::vector<std::string> toRemove = {"minecraft:stick"};
  const auto removed = book.removeRecipes(toRemove);
  require(removed.size() == 1 && !book.contains("minecraft:stick"),
          "removeRecipes must remove stick");

  // NBT round-trip matching vanilla playerdata recipeBook keys.
  const nbt::Tag saved = book.saveNbt();
  require(saved.isCompound(), "recipeBook NBT must be compound");
  require(saved.get("isGuiOpen")->asNumber() == 1 &&
              saved.get("isFilteringCraftable")->asNumber() == 1 &&
              saved.get("isFurnaceGuiOpen")->asNumber() == 0 &&
              saved.get("isFurnaceFilteringCraftable")->asNumber() == 1 &&
              saved.get("isBlastingFurnaceGuiOpen")->asNumber() == 1 &&
              saved.get("isBlastingFurnaceFilteringCraftable")->asNumber() == 0 &&
              saved.get("isSmokerGuiOpen")->asNumber() == 0 &&
              saved.get("isSmokerFilteringCraftable")->asNumber() == 0,
          "recipeBook settings NBT fields mismatch");

  ServerRecipeBook restored;
  restored.loadNbt(saved);
  require(restored.settings() == book.settings(),
          "restored recipeBook settings mismatch");
  require(restored.knownRecipes() == book.knownRecipes(),
          "restored known recipes mismatch");
  require(restored.highlightedRecipes() == book.highlightedRecipes(),
          "restored highlighted recipes mismatch");
}

void testProgressionSyncWirePackets(const ProtocolData &protocol) {
  // 1. update_advancements
  {
    AdvancementRegistry reg = AdvancementRegistry::createBuiltinVanilla();
    PlayerAdvancements adv;
    TriggerContext ctx;
    ctx.inventoryItems.push_back(itemStack("minecraft:crafting_table", 1));
    ctx.timestampEpochMillis = 1764877021000LL;
    CriteriaTriggerEngine::onInventoryChanged(reg, adv, ctx);

    const Bytes pkt =
        encodeUpdateAdvancements(protocol, true, adv, reg, true);
    const Bytes payload = extractPayloadAndCheckId(
        pkt, protocol.packet("play", "clientbound", "update_advancements"));
    Reader r(payload);
    require(r.bool_() == true, "reset flag mismatch");
    const int addedCount = r.varInt();
    require(addedCount >= 3,
            "expected visible advancements in added list when story/root is done");
    bool sawStoryRoot = false;
    for (int i = 0; i < addedCount; ++i) {
      const std::string id = r.string();
      const bool hasParent = r.bool_();
      if (hasParent)
        (void)r.string();
      const bool hasDisplay = r.bool_();
      if (hasDisplay) {
        (void)readNetworkNbtField(r); // title
        (void)readNetworkNbtField(r); // description
        const int iconItemId = r.varInt();
        const int iconCount = r.varInt();
        require(iconItemId >= 0 && iconCount == 1, "icon template mismatch");
        const int addComp = r.varInt();
        const int remComp = r.varInt();
        require(addComp == 0 && remComp == 0, "expected empty patch");
        const int frame = r.varInt();
        require(frame >= 0 && frame <= 2, "invalid advancement frame");
        const std::int32_t flags = r.i32();
        if ((flags & 0x01) != 0)
          (void)r.string(); // background
        (void)r.f32();      // x
        (void)r.f32();      // y
      }
      const int reqOuter = r.varInt();
      for (int c = 0; c < reqOuter; ++c) {
        const int reqInner = r.varInt();
        for (int k = 0; k < reqInner; ++k)
          (void)r.string();
      }
      (void)r.bool_(); // sendsTelemetry
      if (id == "minecraft:story/root")
        sawStoryRoot = true;
    }
    require(sawStoryRoot, "story/root must appear in added list");
    const int removedCount = r.varInt();
    require(removedCount == 0, "expected 0 removed");
    const int progCount = r.varInt();
    require(progCount >= 1, "expected progress entries");
    for (int i = 0; i < progCount; ++i) {
      (void)r.string();
      const int critCount = r.varInt();
      for (int j = 0; j < critCount; ++j) {
        (void)r.string();
        if (r.bool_())
          (void)r.i64();
      }
    }
    require(r.bool_() == true, "showAdvancements must be true");
    require(r.empty(), "trailing bytes in update_advancements");
  }

  // 2. award_stats
  {
    ServerStatsCounter stats;
    stats.increment(StatCategory::Mined, "minecraft:stone", 4);
    stats.increment(StatCategory::Custom, "minecraft:jump", 11);
    const Bytes pkt = encodeAwardStats(protocol, stats);
    const Bytes payload = extractPayloadAndCheckId(
        pkt, protocol.packet("play", "clientbound", "award_stats"));
    Reader r(payload);
    const int count = r.varInt();
    require(count == 2, "expected 2 stat entries");
    const int cat0 = r.varInt();
    const int val0Id = r.varInt();
    const int val0 = r.varInt();
    require(cat0 == 0 && val0Id == protocol.blockIds.at("minecraft:stone") &&
                val0 == 4,
            "mined stone wire mismatch");
    const int cat1 = r.varInt();
    const int val1Id = r.varInt();
    const int val1 = r.varInt();
    require(cat1 == 8 && val1Id == 23 && val1 == 11,
            "custom jump wire mismatch");
    require(r.empty(), "trailing bytes in award_stats");
  }

  // 3. recipe_book_settings
  {
    ServerRecipeBook book;
    book.setBookSetting(RecipeBookType::Crafting, true, false);
    book.setBookSetting(RecipeBookType::Furnace, false, true);
    book.setBookSetting(RecipeBookType::BlastFurnace, true, true);
    book.setBookSetting(RecipeBookType::Smoker, false, false);
    const Bytes pkt = encodeRecipeBookSettings(protocol, book);
    const Bytes payload = extractPayloadAndCheckId(
        pkt, protocol.packet("play", "clientbound", "recipe_book_settings"));
    Reader r(payload);
    require(r.bool_() == true && r.bool_() == false, "crafting settings mismatch");
    require(r.bool_() == false && r.bool_() == true, "furnace settings mismatch");
    require(r.bool_() == true && r.bool_() == true, "blast settings mismatch");
    require(r.bool_() == false && r.bool_() == false, "smoker settings mismatch");
    require(r.empty(), "trailing bytes in recipe_book_settings");
  }

  // 4. recipe_book_add & recipe_book_remove
  {
    RecipeDisplayEntry entry;
    entry.id = 7;
    entry.display.kind = RecipeDisplayKind::CraftingShaped;
    entry.display.width = 2;
    entry.display.height = 2;
    entry.display.ingredients = {
        SlotDisplay::item("minecraft:oak_planks"),
        SlotDisplay::item("minecraft:oak_planks"),
        SlotDisplay::item("minecraft:oak_planks"),
        SlotDisplay::item("minecraft:oak_planks"),
    };
    entry.display.result =
        SlotDisplay::stack(itemStack("minecraft:crafting_table", 1));
    entry.display.craftingStation =
        SlotDisplay::item("minecraft:crafting_table");
    entry.group = 3;
    entry.category = RecipeBookCategoryId::CraftingMisc;
    entry.craftingRequirements = std::vector<RecipeIngredientWire>{
        RecipeIngredientWire{"minecraft:planks", {}}};
    entry.notification = true;
    entry.highlight = true;

    const Bytes addPkt = encodeRecipeBookAdd(protocol, {entry}, true);
    const Bytes addPayload = extractPayloadAndCheckId(
        addPkt, protocol.packet("play", "clientbound", "recipe_book_add"));
    Reader r(addPayload);
    require(r.varInt() == 1, "entry count mismatch");
    require(r.varInt() == 7, "display id mismatch");
    require(r.varInt() == 1, "crafting_shaped type id must be 1");
    require(r.varInt() == 2 && r.varInt() == 2, "width/height mismatch");
    require(r.varInt() == 4, "ingredients count mismatch");
    for (int i = 0; i < 4; ++i) {
      require(r.varInt() == 4, "SlotDisplay.Item id must be 4");
      require(r.varInt() == protocol.registry.itemId("minecraft:oak_planks"),
              "planks item id mismatch");
    }
    require(r.varInt() == 5, "SlotDisplay.ItemStack id must be 5");
    require(r.varInt() == protocol.registry.itemId("minecraft:crafting_table"),
            "crafting_table item id mismatch");
    require(r.varInt() == 1, "count mismatch");
    require(r.varInt() == 0 && r.varInt() == 0, "empty patch mismatch");
    require(r.varInt() == 4, "craftingStation SlotDisplay.Item must be 4");
    require(r.varInt() == protocol.registry.itemId("minecraft:crafting_table"),
            "station item id mismatch");
    require(r.varInt() == 4, "OptionalInt(3) encodes as 4");
    require(r.varInt() == 3, "CraftingMisc category id must be 3");
    require(r.bool_() == true, "craftingRequirements present");
    require(r.varInt() == 1, "1 ingredient");
    require(r.varInt() == 0 && r.string() == "minecraft:planks",
            "named tag holderSet mismatch");
    require(r.u8() == 0x03, "flags notification|highlight must be 3");
    require(r.bool_() == true, "replace must be true");
    require(r.empty(), "trailing bytes in recipe_book_add");

    const Bytes remPkt = encodeRecipeBookRemove(protocol, {7, 19});
    const Bytes remPayload = extractPayloadAndCheckId(
        remPkt, protocol.packet("play", "clientbound", "recipe_book_remove"));
    Reader rr(remPayload);
    require(rr.varInt() == 2 && rr.varInt() == 7 && rr.varInt() == 19 &&
                rr.empty(),
            "recipe_book_remove payload mismatch");
  }

  // 5. Serverbound decoders round-trip
  {
    Writer w1;
    w1.varInt(2); // BlastFurnace
    w1.bool_(true);
    w1.bool_(false);
    Reader r1(w1.data);
    const auto s1 = decodeRecipeBookChangeSettings(r1);
    require(s1.bookType == RecipeBookType::BlastFurnace && s1.open &&
                !s1.filtering && r1.empty(),
            "decodeRecipeBookChangeSettings mismatch");

    Writer w2;
    w2.varInt(99);
    Reader r2(w2.data);
    const auto s2 = decodeRecipeBookSeenRecipe(r2);
    require(s2.displayId == 99 && r2.empty(),
            "decodeRecipeBookSeenRecipe mismatch");

    Writer w3;
    w3.varInt(0); // OPENED_TAB
    w3.string("minecraft:nether/root");
    Reader r3(w3.data);
    const auto s3 = decodeSeenAdvancements(r3);
    require(s3.action == SeenAdvancementsAction::OpenedTab && s3.tab &&
                *s3.tab == "minecraft:nether/root" && r3.empty(),
            "decodeSeenAdvancements OPENED_TAB mismatch");

    Writer w3b;
    w3b.varInt(1); // CLOSED_SCREEN
    Reader r3b(w3b.data);
    const auto s3b = decodeSeenAdvancements(r3b);
    require(s3b.action == SeenAdvancementsAction::ClosedScreen && !s3b.tab &&
                r3b.empty(),
            "decodeSeenAdvancements CLOSED_SCREEN mismatch");

    Writer w4;
    w4.varInt(3);
    w4.varInt(45);
    w4.bool_(true);
    Reader r4(w4.data);
    const auto s4 = decodePlaceRecipe(r4);
    require(s4.containerId == 3 && s4.recipeDisplayId == 45 && s4.useMaxItems &&
                r4.empty(),
            "decodePlaceRecipe mismatch");
  }
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path protocolDir =
        resolveProtocolDir(argc > 1 ? argv[1] : nullptr);
    const std::filesystem::path scratchDir =
        argc > 2 ? std::filesystem::path(argv[2])
                 : std::filesystem::temp_directory_path() /
                       "batch5-adv-stats-scratch";
    std::error_code ec;
    std::filesystem::remove_all(scratchDir, ec);
    std::filesystem::create_directories(scratchDir, ec);

    testAdvancementsCoreAndTriggers(scratchDir);
    testStatsCounter(scratchDir);
    testRecipeBookAndKnowledgeBook();

    const ProtocolData protocol(protocolDir);
    testProgressionSyncWirePackets(protocol);

    std::filesystem::remove_all(scratchDir, ec);
    std::cout << "batch5_adv_stats_recipebook_test: ALL PASSED\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAILED: " << e.what() << "\n";
    return 1;
  }
}
