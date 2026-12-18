#include "tuff/core/nbt.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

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
  std::error_code ec;
  if (std::filesystem::exists(p / "packet_ids.tsv", ec))
    return p;
  std::filesystem::path cur = std::filesystem::current_path(ec);
  for (int i = 0; i < 6 && !cur.empty(); ++i) {
    const auto cand = cur / "assets/protocol775";
    if (std::filesystem::exists(cand / "packet_ids.tsv", ec))
      return cand;
    const auto parent = cur.parent_path();
    if (parent == cur)
      break;
    cur = parent;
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
              critTs.obtainedIsoUtc == "2025-12-04 19:37:03 +0000",
          "Vanilla UTC timestamp mismatch: " + critTs.obtainedIsoUtc);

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

void testS5DP0AdvancementAndRecipeFixes(const ProtocolData &protocol) {
  // S5D-P0-3: CuredZombieVillager trigger, builtin story/cure_zombie_villager,
  // ZombieVillager::finishConversion observer, and SessionProgression hooks.
  {
    AdvancementRegistry reg = AdvancementRegistry::createBuiltinVanilla();
    require(reg.contains("minecraft:story/cure_zombie_villager"),
            "builtin vanilla registry must include story/cure_zombie_villager");
    const auto *builtinCure = reg.get("minecraft:story/cure_zombie_villager");
    require(builtinCure != nullptr &&
                builtinCure->criteria.contains("cured_zombie") &&
                builtinCure->criteria.at("cured_zombie").trigger ==
                    CriteriaTriggerId::CuredZombieVillager,
            "story/cure_zombie_villager must use CuredZombieVillager trigger");

    std::string err;
    require(reg.loadSingleJson(
                "custom:cure_in_nether",
                R"({
                  "criteria": {
                    "cured": {
                      "trigger": "minecraft:cured_zombie_villager",
                      "conditions": {
                        "zombie": { "type": "minecraft:zombie_villager" },
                        "villager": { "type": "minecraft:villager" },
                        "player": {
                          "location": { "dimension": "minecraft:the_nether" }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:cure_in_nether: " + err);

    PlayerAdvancements adv;
    // Wrong dimension -> rejected by SimpleCriterionTrigger player predicate (S5D-P0-4).
    TriggerContext wrongDim;
    wrongDim.dimension = "minecraft:overworld";
    wrongDim.zombieEntityType = "minecraft:zombie_villager";
    wrongDim.villagerEntityType = "minecraft:villager";
    CriteriaTriggerEngine::onCuredZombieVillager(reg, adv, wrongDim);
    require(adv.isDone("minecraft:story/cure_zombie_villager"),
            "builtin story/cure_zombie_villager should complete in overworld");
    require(!adv.isDone("custom:cure_in_nether"),
            "custom:cure_in_nether must reject wrong player dimension");

    // Wrong zombie type -> rejected.
    TriggerContext wrongZombie;
    wrongZombie.dimension = "minecraft:the_nether";
    wrongZombie.zombieEntityType = "minecraft:husk";
    wrongZombie.villagerEntityType = "minecraft:villager";
    CriteriaTriggerEngine::onCuredZombieVillager(reg, adv, wrongZombie);
    require(!adv.isDone("custom:cure_in_nether"),
            "custom:cure_in_nether must reject non-zombie_villager");

    // Matching dimension + zombie + villager -> accepted!
    TriggerContext okCtx;
    okCtx.dimension = "minecraft:the_nether";
    okCtx.zombieEntityType = "minecraft:zombie_villager";
    okCtx.villagerEntityType = "minecraft:villager";
    CriteriaTriggerEngine::onCuredZombieVillager(reg, adv, okCtx);
    require(adv.isDone("custom:cure_in_nether"),
            "custom:cure_in_nether must complete when all predicates match");

    // ZombieVillager::finishConversion must fire WorldObservers::curedZombieVillagerObserver.
    World world;
    world.loadChunk(0, 0);
    const std::array<std::int32_t, 4> curerUuid{11, 22, 33, 44};
    bool observerFired = false;
    std::string observedZombie, observedVillager;
    std::array<std::int32_t, 4> observedUuid{};
    world.observers().curedZombieVillagerObserver =
        [&](const std::array<std::int32_t, 4> &uid, std::string_view zType,
            std::string_view vType) {
          observerFired = true;
          observedUuid = uid;
          observedZombie = std::string(zType);
          observedVillager = std::string(vType);
        };
    auto zv = std::make_shared<ZombieVillager>();
    zv->setPos({8.5, 64.0, 8.5});
    world.addEntity(zv);
    zv->startConverting(world, curerUuid, 1);
    auto cured = zv->finishConversion(world);
    require(cured != nullptr && observerFired,
            "ZombieVillager::finishConversion must fire curedZombieVillagerObserver");
    require(observedUuid == curerUuid &&
                observedZombie == "minecraft:zombie_villager" &&
                observedVillager == "minecraft:villager",
            "curedZombieVillagerObserver payload mismatch");

    // SessionProgression::onCuredZombieVillager + onSummonedEntity hooks.
    SessionProgression prog(reg);
    prog.onCuredZombieVillager("minecraft:zombie_villager",
                               "minecraft:villager");
    require(prog.advancements().isDone("minecraft:story/cure_zombie_villager"),
            "SessionProgression::onCuredZombieVillager must complete cure_zombie_villager");
    prog.onSummonedEntity("minecraft:ender_dragon");
    require(prog.advancements().isDone("minecraft:end/respawn_dragon"),
            "SessionProgression::onSummonedEntity must complete end/respawn_dragon");
  }

  // S5D-P0-4: SimpleCriterionTrigger `player` predicate on ConsumeItem,
  // InventoryChanged, PlacedBlock (including location + effects).
  {
    AdvancementRegistry reg;
    std::string err;
    require(reg.loadSingleJson(
                "custom:eat_in_nether_with_speed",
                R"({
                  "criteria": {
                    "eat": {
                      "trigger": "minecraft:consume_item",
                      "conditions": {
                        "item": { "items": "minecraft:apple" },
                        "player": [
                          {
                            "condition": "minecraft:entity_properties",
                            "entity": "this",
                            "predicate": {
                              "location": { "dimension": "minecraft:the_nether" },
                              "effects": { "minecraft:speed": {} }
                            }
                          }
                        ]
                      }
                    }
                  }
                })",
                &err),
            "parse custom:eat_in_nether_with_speed: " + err);
    require(reg.loadSingleJson(
                "custom:inv_in_end",
                R"({
                  "criteria": {
                    "has_pearl": {
                      "trigger": "minecraft:inventory_changed",
                      "conditions": {
                        "items": [ { "items": "minecraft:ender_pearl" } ],
                        "player": {
                          "location": { "dimension": "minecraft:the_end" }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:inv_in_end: " + err);

    PlayerAdvancements adv;
    // Eat apple in overworld with speed -> must fail player.location.dimension.
    TriggerContext eatWrongDim;
    eatWrongDim.item = itemStack("minecraft:apple", 1);
    eatWrongDim.dimension = "minecraft:overworld";
    eatWrongDim.activeEffects = {"minecraft:speed"};
    CriteriaTriggerEngine::onConsumeItem(reg, adv, eatWrongDim);
    require(!adv.isDone("custom:eat_in_nether_with_speed"),
            "ConsumeItem must reject when player dimension mismatches");

    // Eat apple in nether without speed -> must fail player.effects.
    TriggerContext eatNoEffect;
    eatNoEffect.item = itemStack("minecraft:apple", 1);
    eatNoEffect.dimension = "minecraft:the_nether";
    CriteriaTriggerEngine::onConsumeItem(reg, adv, eatNoEffect);
    require(!adv.isDone("custom:eat_in_nether_with_speed"),
            "ConsumeItem must reject when player effects mismatch");

    // Eat apple in nether with speed -> succeeds.
    TriggerContext eatOk = eatNoEffect;
    eatOk.activeEffects = {"minecraft:speed"};
    CriteriaTriggerEngine::onConsumeItem(reg, adv, eatOk);
    require(adv.isDone("custom:eat_in_nether_with_speed"),
            "ConsumeItem must pass when item and player predicates match");

    // InventoryChanged in overworld -> rejected by player predicate.
    TriggerContext invWrong;
    invWrong.dimension = "minecraft:overworld";
    invWrong.changedStack = itemStack("minecraft:ender_pearl", 1);
    invWrong.inventoryItems = {itemStack("minecraft:ender_pearl", 1)};
    CriteriaTriggerEngine::onInventoryChanged(reg, adv, invWrong);
    require(!adv.isDone("custom:inv_in_end"),
            "InventoryChanged must reject when player dimension mismatches");

    invWrong.dimension = "minecraft:the_end";
    CriteriaTriggerEngine::onInventoryChanged(reg, adv, invWrong);
    require(adv.isDone("custom:inv_in_end"),
            "InventoryChanged must pass when player dimension matches");
  }

  // S5D-P0-5: InventoryChangeTrigger single-predicate checks ONLY changedStack,
  // multi-predicate checks full inventory.
  {
    AdvancementRegistry reg;
    std::string err;
    require(reg.loadSingleJson(
                "custom:single_diamond",
                R"({
                  "criteria": {
                    "d": {
                      "trigger": "minecraft:inventory_changed",
                      "conditions": {
                        "items": [ { "items": "minecraft:diamond" } ]
                      }
                    }
                  }
                })",
                &err),
            "parse custom:single_diamond: " + err);
    require(reg.loadSingleJson(
                "custom:diamond_and_emerald",
                R"({
                  "criteria": {
                    "both": {
                      "trigger": "minecraft:inventory_changed",
                      "conditions": {
                        "items": [
                          { "items": "minecraft:diamond" },
                          { "items": "minecraft:emerald" }
                        ]
                      }
                    }
                  }
                })",
                &err),
            "parse custom:diamond_and_emerald: " + err);

    World world;
    ServerPlayer player(world, {0.5, 64.0, 0.5}, "InvTester");
    player.setInventoryItem(0, itemStack("minecraft:diamond", 1));
    player.setInventoryItem(1, itemStack("minecraft:emerald", 1));

    SessionProgression prog(reg);
    // Picking up dirt when diamond+emerald are already in inventory:
    // - single_diamond (1 item predicate) checks ONLY changedStack (dirt) -> FALSE!
    // - diamond_and_emerald (2 item predicates) scans full inventory -> TRUE!
    prog.onInventoryChanged(player, itemStack("minecraft:dirt", 1));
    require(!prog.advancements().isDone("custom:single_diamond"),
            "single-item InventoryChanged must test only changedStack");
    require(prog.advancements().isDone("custom:diamond_and_emerald"),
            "multi-item InventoryChanged must scan full inventory");

    // Empty changedStack (e.g. dropping item) must NOT satisfy single-item predicate.
    prog.onInventoryChanged(player, ItemStack{});
    require(!prog.advancements().isDone("custom:single_diamond"),
            "empty changedStack must not trigger single-item InventoryChanged");

    // Changing slot to diamond triggers single_diamond.
    prog.onInventoryChanged(player, itemStack("minecraft:diamond", 1));
    require(prog.advancements().isDone("custom:single_diamond"),
            "diamond changedStack must trigger single-item InventoryChanged");
  }

  // S5D-P0-6: Advancement rewards.recipes validates existence & !isSpecial and
  // fires CriteriaTriggerId::RecipeUnlocked.
  {
    AdvancementRegistry reg;
    std::string err;
    require(reg.loadSingleJson(
                "custom:grant_recipes_adv",
                R"({
                  "criteria": {
                    "go": { "trigger": "minecraft:tick" }
                  },
                  "rewards": {
                    "recipes": [
                      "minecraft:crafting_table",
                      "minecraft:nonexistent_fake_recipe",
                      "minecraft:armor_dye"
                    ]
                  }
                })",
                &err),
            "parse custom:grant_recipes_adv: " + err);
    require(reg.loadSingleJson(
                "custom:on_table_unlocked",
                R"({
                  "criteria": {
                    "u": {
                      "trigger": "minecraft:recipe_unlocked",
                      "conditions": { "recipe": "minecraft:crafting_table" }
                    }
                  }
                })",
                &err),
            "parse custom:on_table_unlocked: " + err);

    RecipeDisplayCatalog customCat;
    RecipeDisplayCatalogEntry tableEntry;
    tableEntry.recipeId = "minecraft:crafting_table";
    tableEntry.isSpecial = false;
    tableEntry.displayEntry.display.kind = RecipeDisplayKind::CraftingShapeless;
    tableEntry.displayEntry.display.result =
        SlotDisplay::stack(itemStack("minecraft:crafting_table", 1));
    tableEntry.displayEntry.display.craftingStation =
        SlotDisplay::item("minecraft:crafting_table");
    customCat.addCustomEntry(std::move(tableEntry));

    RecipeDisplayCatalogEntry specialEntry;
    specialEntry.recipeId = "minecraft:armor_dye";
    specialEntry.isSpecial = true;
    customCat.addCustomEntry(std::move(specialEntry));
    customCat.finalize();

    SessionProgression prog(reg, &customCat);
    World world;
    ServerPlayer player(world, {0.5, 64.0, 0.5}, "RecipeAdvTester");
    prog.onTick(player, &world);

    require(prog.advancements().isDone("custom:grant_recipes_adv"),
            "grant_recipes_adv must complete on tick");
    require(prog.recipeBook().contains("minecraft:crafting_table"),
            "valid reward recipe must be added to recipeBook");
    require(!prog.recipeBook().contains("minecraft:nonexistent_fake_recipe"),
            "unregistered reward recipe must be skipped");
    require(!prog.recipeBook().contains("minecraft:armor_dye"),
            "special reward recipe must be skipped");
    require(prog.advancements().isDone("custom:on_table_unlocked"),
            "advancement rewards.recipes must fire RecipeUnlocked trigger");
    const auto frames = prog.flushDirtyFrames(protocol, true);
    require(frames.size() >= 2,
            "flushDirtyFrames must emit update_advancements and recipe_book_add");
  }

  // S5D-P0-7: Java advancement timestamp format on save, dual-format parse on
  // load, and rejecting unreadable timestamps instead of granting at epoch 0.
  {
    AdvancementRegistry reg;
    std::string err;
    require(reg.loadSingleJson(
                "custom:ts_test",
                R"({
                  "criteria": {
                    "vanilla_utc": { "trigger": "minecraft:impossible" },
                    "vanilla_tz": { "trigger": "minecraft:impossible" },
                    "legacy_iso": { "trigger": "minecraft:impossible" },
                    "corrupt_ts": { "trigger": "minecraft:impossible" },
                    "bad_date": { "trigger": "minecraft:impossible" }
                  }
                })",
                &err),
            "parse custom:ts_test: " + err);

    PlayerAdvancements adv;
    const std::int64_t expectedMs = 1764877023000LL; // 2025-12-04 19:37:03 +0000
    require(adv.grantCriterion(reg, "custom:ts_test", "vanilla_utc", expectedMs),
            "grant vanilla_utc");
    const std::string saved = adv.saveJson();
    require(saved.find("2025-12-04 19:37:03 +0000") != std::string::npos,
            "saved advancement JSON must use Java 'yyyy-MM-dd HH:mm:ss Z' format: " +
                saved);

    const std::string mixedJson = R"({
      "custom:ts_test": {
        "criteria": {
          "vanilla_utc": "2025-12-04 19:37:03 +0000",
          "vanilla_tz": "2025-12-04 14:37:03 -0500",
          "legacy_iso": "2025-12-04T19:37:03Z",
          "corrupt_ts": "not-a-timestamp",
          "bad_date": "2025-02-31 19:37:03 +0000"
        },
        "done": false
      },
      "DataVersion": 4786
    })";
    PlayerAdvancements loaded;
    require(loaded.loadJson(mixedJson, reg, &err),
            "loadJson with mixed valid + corrupt timestamps: " + err);
    const auto *prog = loaded.progressOf("custom:ts_test");
    require(prog != nullptr, "missing custom:ts_test progress");
    require(prog->criteria.at("vanilla_utc").granted &&
                prog->criteria.at("vanilla_utc").obtainedEpochMillis == expectedMs,
            "vanilla UTC timestamp load mismatch");
    require(prog->criteria.at("vanilla_tz").granted &&
                prog->criteria.at("vanilla_tz").obtainedEpochMillis == expectedMs,
            "vanilla timezone-offset timestamp load mismatch");
    require(prog->criteria.at("legacy_iso").granted &&
                prog->criteria.at("legacy_iso").obtainedEpochMillis == expectedMs,
            "legacy ISO-8601 timestamp load mismatch");
    require(!prog->criteria.at("corrupt_ts").granted,
            "unreadable timestamp must be rejected, not granted at epoch 0");
    require(!prog->criteria.at("bad_date").granted,
            "invalid calendar date timestamp must be rejected");

    // S5D-P0-7 polish: pre-1970 negative epoch millis and Java ±18:00 timezone offset bounds.
    const auto pre1970Utc =
        PlayerAdvancements::parseTimestampToEpochMillis("1969-12-31 23:59:59 +0000");
    require(pre1970Utc.has_value() && *pre1970Utc == -1000LL,
            "pre-1970 Java timestamp must parse to -1000 ms");
    const auto pre1970Tz =
        PlayerAdvancements::parseTimestampToEpochMillis("1969-12-31 18:59:59 -0500");
    require(pre1970Tz.has_value() && *pre1970Tz == -1000LL,
            "pre-1970 Java timestamp with offset must parse to -1000 ms");
    const auto pre1970Iso =
        PlayerAdvancements::parseTimestampToEpochMillis("1969-12-31T23:59:59.250Z");
    require(pre1970Iso.has_value() && *pre1970Iso == -750LL,
            "pre-1970 ISO timestamp with millis must parse to -750 ms");
    require(PlayerAdvancements::formatObtainedTimestamp(-1000LL) ==
                "1969-12-31 23:59:59 +0000",
            "formatObtainedTimestamp must round-trip pre-1970 dates");
    require(PlayerAdvancements::formatIso8601Utc(-1000LL) ==
                "1969-12-31T23:59:59Z",
            "formatIso8601Utc must round-trip pre-1970 dates");

    // Valid ±18:00 boundary offsets accepted, >18:00 (e.g. +1801, +2300) rejected.
    const auto maxPosTz =
        PlayerAdvancements::parseTimestampToEpochMillis("2025-01-01 18:00:00 +1800");
    const auto base2025 =
        PlayerAdvancements::parseTimestampToEpochMillis("2025-01-01 00:00:00 +0000");
    require(maxPosTz.has_value() && base2025.has_value() &&
                *maxPosTz == *base2025,
            "+1800 boundary offset must be accepted");
    const auto maxNegTz =
        PlayerAdvancements::parseTimestampToEpochMillis("2025-01-01 00:00:00 -1800");
    const auto base2025Plus18 =
        PlayerAdvancements::parseTimestampToEpochMillis("2025-01-01 18:00:00 +0000");
    require(maxNegTz.has_value() && base2025Plus18.has_value() &&
                *maxNegTz == *base2025Plus18,
            "-1800 boundary offset must be accepted");
    require(!PlayerAdvancements::parseTimestampToEpochMillis(
                 "2025-01-01 12:00:00 +1801")
                 .has_value(),
            "+1801 timezone offset must be rejected");
    require(!PlayerAdvancements::parseTimestampToEpochMillis(
                 "2025-01-01 12:00:00 -1801")
                 .has_value(),
            "-1801 timezone offset must be rejected");
    require(!PlayerAdvancements::parseTimestampToEpochMillis(
                 "2025-01-01 12:00:00 +2300")
                 .has_value(),
            "+2300 timezone offset must be rejected");
  }

  // B1-R4 + S5D-P0-3/4: SessionProgression propagates tracked player dimension
  // and position into kill, recipe_unlocked, cured_zombie_villager, and
  // summoned_entity TriggerContext evaluations.
  {
    AdvancementRegistry reg;
    std::string err;
    require(reg.loadSingleJson(
                "custom:kill_in_nether",
                R"({
                  "criteria": {
                    "k": {
                      "trigger": "minecraft:player_killed_entity",
                      "conditions": {
                        "entity": { "type": "minecraft:blaze" },
                        "player": {
                          "location": {
                            "dimension": "minecraft:the_nether",
                            "position": { "y": { "min": 50.0 } }
                          }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:kill_in_nether: " + err);
    require(reg.loadSingleJson(
                "custom:recipe_in_nether",
                R"({
                  "criteria": {
                    "r": {
                      "trigger": "minecraft:recipe_unlocked",
                      "conditions": {
                        "recipe": "minecraft:crafting_table",
                        "player": {
                          "location": { "dimension": "minecraft:the_nether" }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:recipe_in_nether: " + err);
    require(reg.loadSingleJson(
                "custom:cure_in_nether",
                R"({
                  "criteria": {
                    "c": {
                      "trigger": "minecraft:cured_zombie_villager",
                      "conditions": {
                        "player": {
                          "location": { "dimension": "minecraft:the_nether" }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:cure_in_nether: " + err);
    require(reg.loadSingleJson(
                "custom:summon_in_nether",
                R"({
                  "criteria": {
                    "s": {
                      "trigger": "minecraft:summoned_entity",
                      "conditions": {
                        "entity": { "type": "minecraft:iron_golem" },
                        "player": {
                          "location": { "dimension": "minecraft:the_nether" }
                        }
                      }
                    }
                  }
                })",
                &err),
            "parse custom:summon_in_nether: " + err);

    World overworld(overworldDimensionType(), 100000, "minecraft:overworld");
    World nether(netherDimensionType(), 100000, "minecraft:the_nether");
    ServerPlayer player(overworld, {0.5, 70.0, 0.5}, "DimTriggerTester");

    SessionProgression prog(reg);
    prog.onTick(player, &overworld);
    prog.onEntityKilled("minecraft:blaze");
    prog.onCuredZombieVillager("minecraft:zombie_villager", "minecraft:villager");
    prog.onSummonedEntity("minecraft:iron_golem");
    std::vector<Bytes> frames;
    require(prog.grantRecipes({"minecraft:crafting_table"}, protocol, frames) == 1,
            "grant crafting_table in overworld");
    require(!prog.advancements().isDone("custom:kill_in_nether"),
            "kill in overworld must not satisfy nether player.location");
    require(!prog.advancements().isDone("custom:recipe_in_nether"),
            "recipe unlock in overworld must not satisfy nether player.location");
    require(!prog.advancements().isDone("custom:cure_in_nether"),
            "cure in overworld must not satisfy nether player.location");
    require(!prog.advancements().isDone("custom:summon_in_nether"),
            "summon in overworld must not satisfy nether player.location");

    // Revoke so we can re-unlock after moving to the Nether.
    frames.clear();
    require(prog.revokeRecipes({"minecraft:crafting_table"}, protocol, frames) == 1,
            "revoke crafting_table");

    // Move to Nether at y=30 (below min: 50) -> kill must still fail y bound.
    player.position.y = 30.0;
    prog.onDimensionChanged("minecraft:overworld", "minecraft:the_nether");
    prog.onTick(player, &nether);
    prog.onEntityKilled("minecraft:blaze");
    require(!prog.advancements().isDone("custom:kill_in_nether"),
            "kill in nether at y=30 must fail y>=50 predicate");

    // Move to y=70 in Nether -> all 4 triggers must now pass!
    player.position.y = 70.0;
    prog.onTick(player, &nether);
    prog.onEntityKilled("minecraft:blaze");
    prog.onCuredZombieVillager("minecraft:zombie_villager", "minecraft:villager");
    prog.onSummonedEntity("minecraft:iron_golem");
    frames.clear();
    require(prog.grantRecipes({"minecraft:crafting_table"}, protocol, frames) == 1,
            "re-grant crafting_table in nether");
    require(prog.advancements().isDone("custom:kill_in_nether"),
            "B1-R4: kill in nether at y=70 must satisfy player.location");
    require(prog.advancements().isDone("custom:recipe_in_nether"),
            "B1-R4: recipe unlock in nether must satisfy player.location");
    require(prog.advancements().isDone("custom:cure_in_nether"),
            "B1-R4: cure in nether must satisfy player.location");
    require(prog.advancements().isDone("custom:summon_in_nether"),
            "B1-R4: summon in nether must satisfy player.location");
  }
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

  // S5D-P1-4: Legacy DataVersion stat renames + strict per-category registry validation.
  {
    ServerStatsCounter upgraded;
    std::string err;
    const std::string legacyJson = R"({
      "DataVersion": 2586,
      "stats": {
        "minecraft:custom": {
          "minecraft:play_one_minute": 420,
          "minecraft:jump": 7,
          "minecraft:not_a_real_custom_stat": 99
        },
        "minecraft:mined": {
          "minecraft:stone": 10,
          "minecraft:not_a_real_block": 55
        },
        "minecraft:used": {
          "minecraft:diamond_pickaxe": 3,
          "minecraft:not_a_real_item": 44
        },
        "minecraft:killed": {
          "minecraft:zombie": 4,
          "minecraft:not_a_real_entity": 33
        }
      }
    })";
    require(upgraded.loadJson(legacyJson, &err),
            "S5D-P1-4 legacy stats JSON load failed: " + err);
    require(upgraded.getValue(StatCategory::Custom, "minecraft:play_time") == 420,
            "S5D-P1-4: play_one_minute must upgrade to play_time for DataVersion < 2710");
    require(upgraded.getValue(StatCategory::Custom, "minecraft:play_one_minute") == 0,
            "S5D-P1-4: old play_one_minute key must not remain");
    require(upgraded.getValue(StatCategory::Custom, "minecraft:jump") == 7,
            "S5D-P1-4: valid custom stat must survive");
    require(upgraded.getValue(StatCategory::Custom, "minecraft:not_a_real_custom_stat") == 0,
            "S5D-P1-4: invalid custom stat must be discarded");
    require(upgraded.getValue(StatCategory::Mined, "minecraft:stone") == 10 &&
                upgraded.getValue(StatCategory::Mined, "minecraft:not_a_real_block") == 0,
            "S5D-P1-4: mined stat must validate against block registry");
    require(upgraded.getValue(StatCategory::Used, "minecraft:diamond_pickaxe") == 3 &&
                upgraded.getValue(StatCategory::Used, "minecraft:not_a_real_item") == 0,
            "S5D-P1-4: used stat must validate against item registry");
    require(upgraded.getValue(StatCategory::Killed, "minecraft:zombie") == 4 &&
                upgraded.getValue(StatCategory::Killed, "minecraft:not_a_real_entity") == 0,
            "S5D-P1-4: killed stat must validate against entity registry");
    require(upgraded.size() == 5,
            "S5D-P1-4: only 5 valid stats should be retained");

    // Pre-1510 SwimStatsRenameFix upgrades swim_one_cm -> walk_on_water_one_cm
    // and dive_one_cm -> walk_under_water_one_cm.
    ServerStatsCounter pre1510;
    require(pre1510.loadJson(R"({
      "DataVersion": 1460,
      "stats": {
        "minecraft:custom": {
          "minecraft:swim_one_cm": 111,
          "minecraft:dive_one_cm": 222
        }
      }
    })"),
            "S5D-P1-4 pre-1510 load failed");
    require(pre1510.getValue(StatCategory::Custom, "minecraft:walk_on_water_one_cm") == 111 &&
                pre1510.getValue(StatCategory::Custom, "minecraft:walk_under_water_one_cm") == 222 &&
                pre1510.getValue(StatCategory::Custom, "minecraft:swim_one_cm") == 0,
            "S5D-P1-4: DataVersion < 1510 must rename swim_one_cm & dive_one_cm");

    // Current DataVersion (4786) keeps swim_one_cm as swim_one_cm and rejects
    // play_one_minute and legacy grass_path as unknown.
    ServerStatsCounter current;
    require(current.loadJson(R"({
      "DataVersion": 4786,
      "stats": {
        "minecraft:custom": {
          "minecraft:swim_one_cm": 88,
          "minecraft:play_one_minute": 99
        },
        "minecraft:mined": {
          "minecraft:grass_path": 5
        }
      }
    })"),
            "S5D-P1-4 current DataVersion load failed");
    require(current.getValue(StatCategory::Custom, "minecraft:swim_one_cm") == 88 &&
                current.getValue(StatCategory::Custom, "minecraft:play_time") == 0 &&
                current.getValue(StatCategory::Custom, "minecraft:play_one_minute") == 0 &&
                current.getValue(StatCategory::Mined, "minecraft:dirt_path") == 0 &&
                current.getValue(StatCategory::Mined, "minecraft:grass_path") == 0,
            "S5D-P1-4: current DataVersion must not apply legacy renames");

    // F2-R2: Versioned block/item/entity stat renames migrate legacy keys
    // before registry validation and persist cleanly on save.
    ServerStatsCounter legacyBlocksItems;
    require(legacyBlocksItems.loadJson(R"({
      "DataVersion": 2586,
      "stats": {
        "minecraft:mined": {
          "minecraft:grass_path": 7,
          "minecraft:grass": 4,
          "minecraft:chain": 2,
          "minecraft:weathered_copper_block": 3
        },
        "minecraft:crafted": {
          "minecraft:grass_path": 6
        },
        "minecraft:used": {
          "minecraft:scute": 5
        },
        "minecraft:picked_up": {
          "minecraft:pottery_shard_archer": 11
        }
      }
    })"),
            "F2-R2: DataVersion 2586 stats load failed");
    require(legacyBlocksItems.getValue(StatCategory::Mined, "minecraft:dirt_path") == 7 &&
                legacyBlocksItems.getValue(StatCategory::Mined, "minecraft:short_grass") == 4 &&
                legacyBlocksItems.getValue(StatCategory::Mined, "minecraft:iron_chain") == 2 &&
                legacyBlocksItems.getValue(StatCategory::Mined, "minecraft:oxidized_copper") == 3 &&
                legacyBlocksItems.getValue(StatCategory::Crafted, "minecraft:dirt_path") == 6 &&
                legacyBlocksItems.getValue(StatCategory::Used, "minecraft:turtle_scute") == 5 &&
                legacyBlocksItems.getValue(StatCategory::PickedUp, "minecraft:archer_pottery_sherd") == 11,
            "F2-R2: legacy block/item stat keys must migrate to 26.1 IDs");
    const std::string migratedSaved = legacyBlocksItems.saveJson();
    require(migratedSaved.find("\"minecraft:dirt_path\"") != std::string::npos &&
                migratedSaved.find("\"minecraft:grass_path\"") == std::string::npos,
            "F2-R2: saved stats JSON must persist migrated dirt_path key");
    ServerStatsCounter migratedReloaded;
    require(migratedReloaded.loadJson(migratedSaved) &&
                migratedReloaded.getValue(StatCategory::Mined, "minecraft:dirt_path") == 7 &&
                migratedReloaded.getValue(StatCategory::Used, "minecraft:turtle_scute") == 5 &&
                migratedReloaded.getValue(StatCategory::PickedUp, "minecraft:archer_pottery_sherd") == 11,
            "F2-R2: migrated stats must survive save/load round-trip");

    ServerStatsCounter legacyEntityStats;
    require(legacyEntityStats.loadJson(R"({
      "DataVersion": 2500,
      "stats": {
        "minecraft:killed": {
          "minecraft:zombie_pigman": 9
        }
      }
    })"),
            "F2-R2: DataVersion 2500 entity stats load failed");
    require(legacyEntityStats.getValue(StatCategory::Killed, "minecraft:zombified_piglin") == 9,
            "F2-R2: legacy entity stat zombie_pigman must migrate to zombified_piglin");
  }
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
  comp->setExtra("minecraft:recipes",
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

  // S5D-P1-5: KnowledgeBookItem::use binding & survival consume-before-validate.
  {
    World world;
    ServerPlayer player(world, {0.5, 64.0, 0.5}, "KnowledgeTester");
    player.creative = false;

    auto makeKb = [](const std::vector<std::string> &recipes) {
      ItemStack st = itemStack(Items::KNOWLEDGE_BOOK, 1);
      if (!recipes.empty()) {
        auto c = std::make_shared<ItemComponentData>();
        std::vector<nbt::Tag> list;
        for (const auto &r : recipes)
          list.push_back(nbt::Tag::makeString(r));
        c->setExtra("minecraft:recipes",
                    nbt::Tag::makeList(8, std::move(list)));
        st.components = std::move(c);
      }
      return st;
    };

    ItemUseParams survivalParams;
    survivalParams.creative = false;
    survivalParams.player = &player;

    // 1. Missing/empty recipes in survival: book IS consumed, outcome is Fail.
    ItemStack emptyBook = makeKb({});
    const ItemUseResult emptyRes =
        useItemInAir(world, emptyBook, survivalParams);
    require(emptyRes.outcome == InteractionOutcome::Fail,
            "S5D-P1-5: knowledge book with no recipes must return Fail");
    require(emptyBook.empty(),
            "S5D-P1-5: survival knowledge book must be consumed before validation");

    // 2. Invalid recipe ID in survival: book IS consumed, outcome is Fail.
    ItemStack badBook =
        makeKb({"minecraft:crafting_table", "minecraft:does_not_exist_999"});
    const ItemUseResult badRes = useItemInAir(world, badBook, survivalParams);
    require(badRes.outcome == InteractionOutcome::Fail,
            "S5D-P1-5: knowledge book with invalid recipe must return Fail");
    require(badBook.empty(),
            "S5D-P1-5: survival knowledge book must be consumed even on invalid recipe");

    // 3. Valid recipe IDs in survival: book consumed, outcome is Success.
    ItemStack goodBook = makeKb({"minecraft:crafting_table", "minecraft:furnace"});
    const ItemUseResult goodRes = useItemInAir(world, goodBook, survivalParams);
    require(goodRes.outcome == InteractionOutcome::Success,
            "S5D-P1-5: knowledge book with valid vanilla recipes must return Success");
    require(goodBook.empty(),
            "S5D-P1-5: survival knowledge book must be consumed on success");

    // 4. Creative mode: book NOT consumed, outcome is Success.
    ItemUseParams creativeParams = survivalParams;
    creativeParams.creative = true;
    ItemStack creativeBook = makeKb({"minecraft:crafting_table"});
    const ItemUseResult creativeRes =
        useItemInAir(world, creativeBook, creativeParams);
    require(creativeRes.outcome == InteractionOutcome::Success &&
                !creativeBook.empty() && creativeBook.count == 1,
            "S5D-P1-5: creative knowledge book must succeed without consuming");

    // 5. F2-R1 part B: explicit empty minecraft:recipes=[] list consumes in
    // survival (Fail) and does NOT consume in creative (Fail); stacked book
    // consumes 1; unnamespaced valid recipe succeeds.
    {
      ItemStack explicitEmpty = itemStack(Items::KNOWLEDGE_BOOK, 1);
      auto c = std::make_shared<ItemComponentData>();
      c->setExtra("minecraft:recipes", nbt::Tag::makeList(8, {}));
      explicitEmpty.components = c;
      const ItemUseResult survEmptyRes =
          useItemInAir(world, explicitEmpty, survivalParams);
      require(survEmptyRes.outcome == InteractionOutcome::Fail &&
                  explicitEmpty.empty(),
              "F2-R1B: explicit empty recipes list consumes in survival and returns Fail");

      ItemStack creativeEmpty = itemStack(Items::KNOWLEDGE_BOOK, 1);
      creativeEmpty.components = c;
      const ItemUseResult creaEmptyRes =
          useItemInAir(world, creativeEmpty, creativeParams);
      require(creaEmptyRes.outcome == InteractionOutcome::Fail &&
                  !creativeEmpty.empty() && creativeEmpty.count == 1,
              "F2-R1B: explicit empty recipes list in creative fails without consuming");

      ItemStack stackedBad = makeKb({"minecraft:nonexistent_recipe_f2"});
      stackedBad.count = 2;
      const ItemUseResult stackedRes =
          useItemInAir(world, stackedBad, survivalParams);
      require(stackedRes.outcome == InteractionOutcome::Fail &&
                  stackedBad.count == 1,
              "F2-R1B: survival invalid book consumes exactly 1 item");

      ItemStack unnamespaced = makeKb({"crafting_table"});
      const ItemUseResult unnsRes =
          useItemInAir(world, unnamespaced, survivalParams);
      require(unnsRes.outcome == InteractionOutcome::Success &&
                  unnamespaced.empty(),
              "F2-R1B: unnamespaced valid recipe succeeds and consumes in survival");
    }

    // 6. ServerRecipeBook::applyKnowledgeBook rejects unknown recipe atomically.
    ServerRecipeBook strictBook;
    ItemStack mixedBook =
        makeKb({"minecraft:crafting_table", "minecraft:does_not_exist_999"});
    const auto badApply = strictBook.applyKnowledgeBook(mixedBook);
    require(!badApply.applied && !strictBook.contains("minecraft:crafting_table"),
            "S5D-P1-5: applyKnowledgeBook must reject invalid recipe atomically");
  }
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
    testS5DP0AdvancementAndRecipeFixes(protocol);

    std::filesystem::remove_all(scratchDir, ec);
    std::cout << "batch5_adv_stats_recipebook_test: ALL PASSED\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAILED: " << e.what() << "\n";
    return 1;
  }
}
