#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/loot/number_provider.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;
using namespace tuff::command;
using namespace tuff::worldgen;

namespace {

void require(bool cond, std::string_view msg) {
  if (!cond)
    throw std::runtime_error(std::string(msg));
}

ItemStack makeStack(std::string_view id, int count = 1) {
  const Item *item = itemByName(id);
  require(item != nullptr, "unknown test item");
  return ItemStack(item, count);
}

Source makeAdminSource(World &world, Entity *ent = nullptr) {
  Source s;
  s.permissionLevel = 2;
  s.name = "Tester";
  s.world = &world;
  s.position = {0.0, 64.0, 0.0};
  s.entity = ent;
  return s;
}

void testFunctionMacrosAndExecute() {
  Dispatcher d;
  registerVanillaCommands(d);

  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 65.0, 2.5}, "Alice");
  world.addEntity(alice);

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  ctx.dispatcher = &d;
  Source src = makeAdminSource(world, alice.get());

  world.scoreboard().addObjective("macro_val", "dummy", "MacroVal");

  // 1. Inline compound macro + line continuation '\'
  world.registerFunction(
      "test:macro_give",
      {"$item replace entity Alice \\",
       "hotbar.0 with minecraft:$(item) $(cnt)"});
  require(d.run("function test:macro_give {item:\"diamond\",cnt:5}", src,
                ctx) >= 1,
          "/function inline compound macro should succeed");
  require(alice->getInventoryItem(0).is(itemByName("minecraft:diamond")) &&
              alice->getInventoryItem(0).count == 5,
          "inline macro should give 5 diamonds to hotbar.0");

  // 2. Macro `with storage <id> [<path>]`
  require(d.run("data merge storage test:args {sub:{item:\"emerald\",cnt:9}}",
                src, ctx) >= 0,
          "data merge storage setup");
  require(d.run("function test:macro_give with storage test:args sub", src,
                ctx) >= 1,
          "/function with storage path should succeed");
  require(alice->getInventoryItem(0).is(itemByName("minecraft:emerald")) &&
              alice->getInventoryItem(0).count == 9,
          "storage macro should give 9 emeralds to hotbar.0");

  // 3. Macro `with block <pos> [<path>]` and `with entity <target> [<path>]`
  world.registerFunction(
      "test:macro_score",
      {"$scoreboard players set Alice macro_val $(count)"});
  world.setBlock(Pos{4, 65, 4}, BlockState("minecraft:chest"), 3);
  require(d.run("item replace block 4 65 4 container.0 with minecraft:gold_ingot 14",
                src, ctx) == 1,
          "chest container.0 setup");
  require(d.run("function test:macro_score with block 4 65 4 Items[0]", src,
                ctx) >= 1,
          "/function with block path should succeed");
  const Score *sBlock =
      world.scoreboard().getPlayerScoreInfo("Alice", "macro_val");
  require(sBlock != nullptr && sBlock->value == 14,
          "block macro should read Items[0].count == 14");

  require(d.run("function test:macro_score with entity Alice Inventory[0]", src,
                ctx) >= 1,
          "/function with entity path should succeed");
  const Score *sEnt =
      world.scoreboard().getPlayerScoreInfo("Alice", "macro_val");
  require(sEnt != nullptr && sEnt->value == 9,
          "entity macro should read Inventory[0].count == 9");

  // 4. Missing macro key rejection
  world.registerFunction("test:macro_missing", {"$say $(missing_key)"});
  src.hadFailure = false;
  src.messages.clear();
  const int missingRes =
      d.run("function test:macro_missing {item:\"stone\"}", src, ctx);
  require(missingRes == 0 && src.hadFailure,
          "missing macro key must fail instead of silent success");

  // 5. /execute if|unless predicate and if|unless function
  auto lootReg = std::make_shared<LootTableRegistry>();
  std::string err;
  require(lootReg->loadSinglePredicateJson(
              "test:is_raining",
              R"({"condition":"minecraft:weather_check","raining":true})", err),
          err);
  require(lootReg->loadSinglePredicateJson(
              "test:is_morning",
              R"({"condition":"minecraft:time_check","clock":"minecraft:overworld","value":{"min":0,"max":1000}})",
              err),
          err);
  world.setLootTables(lootReg);

  world.setWeatherParameters(6000, 0, false, false);
  world.setDayTime(500);
  require(d.run("execute if predicate test:is_raining run scoreboard players set Alice macro_val 101",
                src, ctx) == 0,
          "execute if predicate clear weather should not run");
  require(d.run("execute unless predicate test:is_raining if predicate test:is_morning run scoreboard players set Alice macro_val 202",
                src, ctx) == 202,
          "execute unless raining & if morning should run");
  require(world.scoreboard().getPlayerScoreInfo("Alice", "macro_val")->value ==
              202,
          "score should be 202");

  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  require(d.run("execute if predicate test:is_raining run scoreboard players set Alice macro_val 303",
                src, ctx) == 303,
          "execute if predicate raining should run");

  world.registerFunction("test:ret_five", {"return 5"});
  world.registerFunction("test:ret_zero", {"return 0"});
  require(d.run("execute if function test:ret_five run scoreboard players set Alice macro_val 404",
                src, ctx) == 404,
          "execute if function nonzero should run");
  require(d.run("execute if function test:ret_zero run scoreboard players set Alice macro_val 505",
                src, ctx) == 0,
          "execute if function zero should not run");
  require(d.run("execute unless function test:ret_zero run scoreboard players set Alice macro_val 606",
                src, ctx) == 606,
          "execute unless function zero should run");
}

void testItemModifyAndNewCommands() {
  Dispatcher d;
  registerVanillaCommands(d);

  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 65.0, 2.5}, "Alice");
  world.addEntity(alice);

  auto lootReg = std::make_shared<LootTableRegistry>();
  std::string err;
  require(lootReg->loadSingleItemModifierJson(
              "test:enhance_sword",
              R"([
                {"function":"minecraft:set_name","name":"Blade","target":"custom_name"},
                {"function":"minecraft:set_damage","damage":0.5},
                {"function":"minecraft:set_custom_data","tag":"{upgraded:1b}"}
              ])",
              err),
          err);
  world.setLootTables(lootReg);

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  ctx.dispatcher = &d;

  bool stopSoundCalled = false;
  std::vector<int> stopTargets;
  std::optional<std::string> stopSoundId;
  std::optional<std::uint8_t> stopSource;
  ctx.stopSound = [&](const std::vector<int> &targets,
                      std::optional<std::string_view> soundId,
                      std::optional<std::uint8_t> source) -> int {
    stopSoundCalled = true;
    stopTargets = targets;
    if (soundId)
      stopSoundId = std::string(*soundId);
    stopSource = source;
    return 3;
  };

  std::string transferredHost;
  int transferredPort = 0;
  std::vector<int> transferredTargets;
  ctx.transferPlayer = [&](const std::vector<int> &targets,
                           std::string_view host, int port) -> int {
    transferredTargets = targets;
    transferredHost = std::string(host);
    transferredPort = port;
    return static_cast<int>(targets.size());
  };

  std::string fetchedQuery;
  bool fetchedByUuid = false;
  ctx.fetchProfile = [&](Source &, std::string_view query, bool byUuid) -> bool {
    fetchedQuery = std::string(query);
    fetchedByUuid = byUuid;
    return true;
  };

  std::string dialogSpec;
  int clearDialogCalls = 0;
  ctx.showDialog = [&](const std::vector<int> &targets,
                       std::string_view spec) -> int {
    dialogSpec = std::string(spec);
    return static_cast<int>(targets.size());
  };
  ctx.clearDialog = [&](const std::vector<int> &targets) -> int {
    ++clearDialogCalls;
    return static_cast<int>(targets.size());
  };

  std::map<std::array<std::int32_t, 4>, Context::WaypointIcon> waypointIcons;
  ctx.waypointIcons = &waypointIcons;
  int waypointChangedCount = 0;
  ctx.waypointChanged = [&](Entity &, const Context::WaypointIcon &) {
    ++waypointChangedCount;
  };

  Source src = makeAdminSource(world, alice.get());

  // /item modify block with inline JSON modifier array
  world.setBlock(Pos{4, 65, 4}, BlockState("minecraft:chest"), 3);
  require(d.run("item replace block 4 65 4 container.0 with minecraft:apple 1",
                src, ctx) == 1,
          "chest apple setup");
  require(d.run(R"(item modify block 4 65 4 container.0 [{"function":"minecraft:set_count","count":12},{"function":"minecraft:set_name","name":"Golden Gift"},{"function":"minecraft:set_lore","lore":["First","Second"],"mode":"replace_all"},{"function":"minecraft:set_components","components":{"minecraft:enchantment_glint_override":true}},{"function":"minecraft:set_custom_data","tag":"{tier:7}"}])",
                src, ctx) == 1,
          "/item modify block inline JSON should succeed");
  auto chestBe = world.getBlockEntity(Pos{4, 65, 4});
  auto *chest = blockEntityCast<ContainerBlockEntity>(chestBe.get());
  require(chest != nullptr, "chest BE missing");
  const ItemStack &chestStack = chest->getItem(0);
  require(chestStack.count == 12 && chestStack.components &&
              chestStack.components->customName == std::string("Golden Gift"),
          "/item modify block set_count + set_name failed");
  require(chestStack.components->extraComponents.contains("minecraft:lore") &&
              chestStack.components->extraComponents.contains("minecraft:custom_data") &&
              chestStack.components->extraComponents.contains("minecraft:enchantment_glint_override"),
          "/item modify block set_lore/set_custom_data/set_components missing");

  // /item modify entity with registered modifier + inline enchant_randomly
  alice->setInventoryItem(0, makeStack("minecraft:diamond_sword", 1));
  require(d.run("item modify entity Alice weapon.mainhand test:enhance_sword",
                src, ctx) == 1,
          "/item modify entity registered modifier should succeed");
  ItemStack held = alice->getItemBySlot(EquipmentSlot::MainHand);
  require(held.components && held.components->customName == std::string("Blade") &&
              held.components->damage > 0 &&
              held.components->extraComponents.contains("minecraft:custom_data"),
          "/item modify registered modifier effects missing");
  require(d.run(R"(item modify entity Alice weapon.mainhand {"function":"minecraft:enchant_randomly","options":["minecraft:sharpness"]})",
                src, ctx) == 1,
          "/item modify inline enchant_randomly should succeed");
  held = alice->getItemBySlot(EquipmentSlot::MainHand);
  require(held.components && held.components->enchantments.contains("minecraft:sharpness"),
          "enchant_randomly should add sharpness");

  // /stopsound wired callback
  require(d.run("stopsound Alice master minecraft:entity.pig.ambient", src,
                ctx) == 3,
          "/stopsound must return ctx.stopSound affected count");
  require(stopSoundCalled && stopTargets == std::vector<int>{alice->id} &&
              stopSoundId == std::optional<std::string>("minecraft:entity.pig.ambient") &&
              stopSource == std::optional<std::uint8_t>(0),
          "/stopsound callback args mismatch");

  // /transfer (requires permission level 3)
  require(d.run("transfer play.example.org 25575 Alice", src, ctx) < 0,
          "/transfer must require permission >= 3");
  src.permissionLevel = 3;
  require(d.run("transfer play.example.org 25575 Alice", src, ctx) == 1,
          "/transfer explicit port should succeed");
  require(transferredHost == "play.example.org" && transferredPort == 25575 &&
              transferredTargets == std::vector<int>{alice->id},
          "/transfer callback args mismatch");
  require(d.run("transfer fallback.example.org", src, ctx) == 1,
          "/transfer default port should succeed");
  require(transferredHost == "fallback.example.org" && transferredPort == 25565,
          "/transfer default port must be 25565");

  // /fetchprofile
  require(d.run("fetchprofile name Notch", src, ctx) == 1,
          "/fetchprofile name should succeed");
  require(fetchedQuery == "Notch" && !fetchedByUuid,
          "/fetchprofile name callback mismatch");
  require(d.run("fetchprofile id 069a79f4-44e9-4726-a5be-fca90e38aaf5", src,
                ctx) == 1,
          "/fetchprofile id should succeed");
  require(fetchedByUuid &&
              fetchedQuery == "069a79f4-44e9-4726-a5be-fca90e38aaf5",
          "/fetchprofile id callback mismatch");

  // /waypoint
  require(d.run("waypoint list", src, ctx) == 1,
          "/waypoint list should count Alice");
  require(d.run("waypoint modify Alice color hex FF00AA", src, ctx) == 0,
          "/waypoint modify color hex executes");
  require(waypointIcons[alice->uuid].color == std::optional<std::uint32_t>(0xFF00AAu),
          "/waypoint hex color mismatch");
  require(d.run("waypoint modify Alice style set minecraft:bowtie", src, ctx) == 0,
          "/waypoint modify style set executes");
  require(waypointIcons[alice->uuid].style == "minecraft:bowtie",
          "/waypoint style mismatch");
  require(d.run("waypoint modify Alice color reset", src, ctx) == 0 &&
              !waypointIcons[alice->uuid].color.has_value(),
          "/waypoint color reset mismatch");
  require(d.run("waypoint modify Alice style reset", src, ctx) == 0 &&
              waypointIcons[alice->uuid].style == "minecraft:default",
          "/waypoint style reset mismatch");
  require(waypointChangedCount == 4, "waypointChanged must fire 4 times");

  // /dialog
  require(d.run("dialog show Alice minecraft:welcome_notice", src, ctx) == 1 &&
              dialogSpec == "minecraft:welcome_notice",
          "/dialog show mismatch");
  require(d.run("dialog clear Alice", src, ctx) == 1 && clearDialogCalls == 1,
          "/dialog clear mismatch");
}

void testLootConditionsFunctionsEntriesAndEnvAttr(
    const std::filesystem::path &lootDir) {
  LootTableRegistry reg;
  if (!lootDir.empty() && std::filesystem::is_directory(lootDir)) {
    require(reg.load(lootDir), "failed loading assets/loot26_1");
  }

  World world;
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 65.0, 2.5}, "Builder");
  world.addEntity(player);
  world.scoreboard().addObjective("pts", "dummy", "Pts");
  world.scoreboard().getOrCreatePlayerScore("Builder", "pts")->value = 10;

  std::string err;

  // 1. environment_attribute number provider & condition
  world.skyDarken = 3;
  require(reg.loadSingleJson(
              "test:env_attr_table",
              R"({
                "pools":[{
                  "rolls":1,
                  "conditions":[
                    {"condition":"minecraft:environment_attribute_check","attribute":"minecraft:gameplay/snow_golem_melts","value":false},
                    {"condition":"minecraft:weather_check","raining":false,"thundering":false},
                    {"condition":"minecraft:time_check","clock":"minecraft:overworld","period":24000,"value":{"min":0,"max":1200}},
                    {"condition":"minecraft:value_check","value":{"type":"minecraft:environment_attribute","attribute":"minecraft:gameplay/sky_light_level"},"range":{"min":10,"max":15}},
                    {"condition":"minecraft:entity_scores","entity":"this","scores":{"pts":{"min":5,"max":20}}},
                    {"condition":"minecraft:enchantment_active_check","active":true}
                  ],
                  "entries":[{
                    "type":"minecraft:item",
                    "name":"minecraft:snowball",
                    "functions":[{"function":"minecraft:set_count","count":{"type":"minecraft:environment_attribute","attribute":"minecraft:gameplay/sky_light_level"}}]
                  }]
                }]
              })",
              err),
          err);

  world.setDayTime(600);
  world.setWeatherParameters(6000, 0, false, false);
  world.setRainLevel(0.0f);

  LootParams params;
  params.world = &world;
  params.origin = Vec3{2.5, 65.0, 2.5};
  params.thisEntity = player.get();
  params.enchantmentActive = true;

  const LootTable *envTbl = reg.find("test:env_attr_table");
  require(envTbl != nullptr, "env_attr_table missing");
  auto envDrops = envTbl->getRandomItems(params, 42);
  require(envDrops.size() == 1 && envDrops[0].count == 12,
          "environment_attribute provider must evaluate sky_light_level == 12");

  params.enchantmentActive = false;
  require(envTbl->getRandomItems(params, 42).empty(),
          "enchantment_active_check must block when false");
  params.enchantmentActive = true;

  // 2. group & sequence composite entries + new loot functions
  require(reg.loadSingleJson(
              "test:funcs_and_composites",
              R"({
                "pools":[
                  {
                    "rolls":10,
                    "entries":[
                      {
                        "type":"minecraft:group",
                        "children":[
                          {"type":"minecraft:item","name":"minecraft:dirt","functions":[{"function":"minecraft:set_item","item":"minecraft:emerald"},{"function":"minecraft:copy_name","source":"this"},{"function":"minecraft:set_lore","lore":["LoreA"],"mode":"replace_all"}]},
                          {"type":"minecraft:item","name":"minecraft:player_head","functions":[{"function":"minecraft:fill_player_head","entity":"this"}]}
                        ]
                      }
                    ]
                  },
                  {
                    "rolls":1,
                    "entries":[
                      {
                        "type":"minecraft:sequence",
                        "children":[
                          {"type":"minecraft:item","name":"minecraft:gold_nugget"},
                          {"type":"minecraft:item","name":"minecraft:diamond","conditions":[{"condition":"minecraft:weather_check","raining":true}]},
                          {"type":"minecraft:item","name":"minecraft:netherite_ingot"}
                        ]
                      }
                    ]
                  },
                  {
                    "rolls":1,
                    "entries":[
                      {
                        "type":"minecraft:item",
                        "name":"minecraft:chest",
                        "functions":[
                          {"function":"minecraft:set_contents","component":"minecraft:container","entries":[{"type":"minecraft:item","name":"minecraft:iron_ingot","functions":[{"function":"minecraft:set_count","count":3}]}]},
                          {"function":"minecraft:set_loot_table","type":"minecraft:chest","name":"minecraft:chests/simple_dungeon","seed":999},
                          {"function":"minecraft:set_attributes","modifiers":[{"attribute":"minecraft:attack_damage","id":"test:bonus","amount":4.5,"operation":"add_value","slot":"mainhand"}]}
                        ]
                      }
                    ]
                  },
                  {
                    "rolls":1,
                    "entries":[
                      {
                        "type":"minecraft:item",
                        "name":"minecraft:firework_rocket",
                        "functions":[
                          {"function":"minecraft:set_fireworks","flight_duration":2,"explosions":{"values":[{"shape":"star","colors":[16711680],"has_twinkle":true}],"mode":"replace_all"}}
                        ]
                      }
                    ]
                  }
                ]
              })",
              err),
          err);

  player->setCustomName(std::string("Architect"));
  const LootTable *compTbl = reg.find("test:funcs_and_composites");
  require(compTbl != nullptr, "funcs_and_composites missing");
  auto compDrops = compTbl->getRandomItems(params, 7);
  // Pool 1 (group with 10 rolls -> 10 items) + Pool 2 (sequence -> 1 gold_nugget) + Pool 3 (chest) + Pool 4 (rocket) = 13 items
  require(compDrops.size() == 13, "group + sequence composite item count mismatch");
  bool sawEmerald = false;
  bool sawHead = false;
  for (std::size_t i = 0; i < 10; ++i) {
    if (compDrops[i].is(itemByName("minecraft:emerald"))) {
      sawEmerald = true;
      require(compDrops[i].components &&
                  compDrops[i].components->customName == std::string("Architect") &&
                  compDrops[i].components->extraComponents.contains("minecraft:lore"),
              "set_item + copy_name + set_lore mismatch");
    } else if (compDrops[i].is(itemByName("minecraft:player_head"))) {
      sawHead = true;
      require(compDrops[i].components &&
                  compDrops[i].components->extraComponents.contains("minecraft:profile"),
              "fill_player_head must populate minecraft:profile");
    } else {
      require(false, "unexpected item in group pool");
    }
  }
  require(sawEmerald && sawHead, "group must expand both children into pool");
  require(compDrops[10].is(itemByName("minecraft:gold_nugget")),
          "sequence must emit gold_nugget and stop at failing diamond condition");
  require(compDrops[11].is(itemByName("minecraft:chest")) &&
              compDrops[11].components &&
              !compDrops[11].components->containerItems.empty() &&
              compDrops[11].components->containerItems[0].is(
                  itemByName("minecraft:iron_ingot")) &&
              compDrops[11].components->containerItems[0].count == 3 &&
              compDrops[11].components->extraComponents.contains("minecraft:container_loot") &&
              compDrops[11].components->extraComponents.contains("minecraft:attribute_modifiers"),
          "chest set_contents + set_loot_table + set_attributes mismatch");
  require(compDrops[12].is(itemByName("minecraft:firework_rocket")) &&
              compDrops[12].components &&
              compDrops[12].components->fireworks.has_value() &&
              compDrops[12].components->fireworks->flightDuration == 2 &&
              compDrops[12].components->fireworks->explosions.size() == 1 &&
              compDrops[12].components->fireworks->explosions[0].hasTwinkle,
          "firework_rocket set_fireworks mismatch");

  // Directly verify set_contents + set_loot_table + set_attributes + set_fireworks
  LootContext lctx(params, LootRng(XoroshiroRandomSource(123)));
  LootFunctionNode fnContents;
  fnContents.kind = LootFunctionNode::Kind::SetContents;
  LootEntry innerEntry;
  innerEntry.type = LootEntry::Type::Item;
  innerEntry.itemName = "minecraft:iron_ingot";
  innerEntry.resolvedItem = itemByName("minecraft:iron_ingot");
  fnContents.contentEntries =
      std::make_shared<std::vector<LootEntry>>(std::vector<LootEntry>{innerEntry});
  ItemStack chestOut =
      applyLootFunction(fnContents, makeStack("minecraft:chest", 1), lctx);
  require(chestOut.components && !chestOut.components->containerItems.empty() &&
              chestOut.components->containerItems[0].is(
                  itemByName("minecraft:iron_ingot")),
          "set_contents must populate containerItems");

  LootFunctionNode fnLoot;
  fnLoot.kind = LootFunctionNode::Kind::SetLootTable;
  fnLoot.id = "minecraft:chests/simple_dungeon";
  fnLoot.lootTableSeed = 12345;
  chestOut = applyLootFunction(fnLoot, std::move(chestOut), lctx);
  require(chestOut.components->extraComponents.contains("minecraft:container_loot"),
          "set_loot_table must write minecraft:container_loot");

  LootFunctionNode fnFw;
  fnFw.kind = LootFunctionNode::Kind::SetFireworks;
  fnFw.flightDuration = 2;
  FireworkExplosionData ex;
  ex.shape = 2;
  ex.hasTwinkle = true;
  fnFw.fireworkExplosions.push_back(ex);
  fnFw.hasFireworkExplosions = true;
  ItemStack rocket =
      applyLootFunction(fnFw, makeStack("minecraft:firework_rocket", 1), lctx);
  require(rocket.components && rocket.components->fireworks.has_value() &&
              rocket.components->fireworks->flightDuration == 2 &&
              rocket.components->fireworks->explosions.size() == 1 &&
              rocket.components->fireworks->explosions[0].hasTwinkle,
          "set_fireworks mismatch");
}

void testLockCodeComponentSubPredicates() {
  // 1. damage sub-predicate + enchantments + custom_data + potion_contents + container + written_book + fireworks + attributes
  ItemStack sword = makeStack("minecraft:diamond_sword", 1);
  ItemComponentData comp;
  comp.damage = 25;
  comp.enchantments["minecraft:sharpness"] = 4;
  nbt::Tag custom = nbt::Tag::makeCompound();
  nbt::Tag quest = nbt::Tag::makeCompound();
  quest.put("stage", nbt::Tag::makeIntKind(3, 2));
  quest.put("extra", nbt::Tag::makeString("ignored"));
  custom.put("quest", std::move(quest));
  custom.put("owner", nbt::Tag::makeString("Tester"));
  comp.extraComponents["minecraft:custom_data"] = std::move(custom);

  nbt::Tag attrMod = nbt::Tag::makeCompound();
  attrMod.put("type", nbt::Tag::makeString("minecraft:attack_damage"));
  attrMod.put("id", nbt::Tag::makeString("test:dmg"));
  attrMod.put("amount", nbt::Tag::makeDouble(7.5));
  attrMod.put("operation", nbt::Tag::makeString("add_value"));
  attrMod.put("slot", nbt::Tag::makeString("mainhand"));
  nbt::Tag attrList = nbt::Tag::makeList(10, {std::move(attrMod)});
  comp.extraComponents["minecraft:attribute_modifiers"] = std::move(attrList);
  sword = withItemComponents(std::move(sword), std::move(comp));

  nbt::Tag lock = nbt::Tag::makeCompound();
  lock.put("items", nbt::Tag::makeString("minecraft:diamond_sword"));
  nbt::Tag preds = nbt::Tag::makeCompound();
  {
    nbt::Tag dmgPred = nbt::Tag::makeCompound();
    nbt::Tag dmgRange = nbt::Tag::makeCompound();
    dmgRange.put("min", nbt::Tag::makeIntKind(3, 10));
    dmgRange.put("max", nbt::Tag::makeIntKind(3, 50));
    dmgPred.put("damage", std::move(dmgRange));
    nbt::Tag durRange = nbt::Tag::makeCompound();
    durRange.put("min", nbt::Tag::makeIntKind(3, 1000));
    dmgPred.put("durability", std::move(durRange));
    preds.put("minecraft:damage", std::move(dmgPred));
  }
  {
    nbt::Tag ep = nbt::Tag::makeCompound();
    ep.put("enchantments", nbt::Tag::makeString("minecraft:sharpness"));
    nbt::Tag lvlRange = nbt::Tag::makeCompound();
    lvlRange.put("min", nbt::Tag::makeIntKind(3, 3));
    ep.put("levels", std::move(lvlRange));
    preds.put("minecraft:enchantments", nbt::Tag::makeList(10, {std::move(ep)}));
  }
  {
    nbt::Tag csub = nbt::Tag::makeCompound();
    nbt::Tag qsub = nbt::Tag::makeCompound();
    qsub.put("stage", nbt::Tag::makeIntKind(3, 2));
    csub.put("quest", std::move(qsub));
    preds.put("minecraft:custom_data", std::move(csub));
  }
  {
    nbt::Tag ap = nbt::Tag::makeCompound();
    ap.put("attribute", nbt::Tag::makeString("minecraft:attack_damage"));
    nbt::Tag amtRange = nbt::Tag::makeCompound();
    amtRange.put("min", nbt::Tag::makeDouble(5.0));
    amtRange.put("max", nbt::Tag::makeDouble(10.0));
    ap.put("amount", std::move(amtRange));
    nbt::Tag modsPred = nbt::Tag::makeCompound();
    modsPred.put("contains", nbt::Tag::makeList(10, {std::move(ap)}));
    nbt::Tag amPred = nbt::Tag::makeCompound();
    amPred.put("modifiers", std::move(modsPred));
    preds.put("minecraft:attribute_modifiers", std::move(amPred));
  }
  lock.put("predicates", std::move(preds));
  require(canUnlockContainer(lock, sword),
          "LockCode predicates should match damage/enchantments/custom_data/attribute_modifiers");

  // Failing damage check
  ItemComponentData brokenComp = *sword.components;
  brokenComp.damage = 1500;
  ItemStack brokenSword =
      withItemComponents(makeStack("minecraft:diamond_sword", 1), brokenComp);
  require(!canUnlockContainer(lock, brokenSword),
          "LockCode predicates must reject out-of-range damage/durability");

  // Potion, container, written_book_content, fireworks sub-predicates
  ItemStack box = makeStack("minecraft:shulker_box", 1);
  ItemComponentData boxComp;
  ItemStack inner = makeStack("minecraft:potion", 1);
  ItemComponentData potComp;
  potComp.potionId = "minecraft:healing";
  inner = withItemComponents(std::move(inner), std::move(potComp));
  boxComp.containerItems = {inner};
  box = withItemComponents(std::move(box), std::move(boxComp));

  nbt::Tag innerPred = nbt::Tag::makeCompound();
  nbt::Tag innerComps = nbt::Tag::makeCompound();
  nbt::Tag potPred = nbt::Tag::makeCompound();
  potPred.put("potion", nbt::Tag::makeString("minecraft:healing"));
  innerComps.put("minecraft:potion_contents", std::move(potPred));
  innerPred.put("predicates", std::move(innerComps));

  nbt::Tag boxLock = nbt::Tag::makeCompound();
  nbt::Tag boxPreds = nbt::Tag::makeCompound();
  nbt::Tag contPred = nbt::Tag::makeCompound();
  contPred.put("size", nbt::Tag::makeIntKind(3, 1));
  contPred.put("contains", nbt::Tag::makeList(10, {std::move(innerPred)}));
  boxPreds.put("minecraft:container", std::move(contPred));
  boxLock.put("predicates", std::move(boxPreds));
  require(canUnlockContainer(boxLock, box),
          "LockCode container sub-predicate should match nested potion");

  ItemStack book = makeStack("minecraft:written_book", 1);
  ItemComponentData bookComp;
  bookComp.writtenBookContent =
      WrittenBookContent{"Diary", "Notch", 0, {"p1", "p2"}, true};
  book = withItemComponents(std::move(book), std::move(bookComp));
  nbt::Tag bookLock = nbt::Tag::makeCompound();
  nbt::Tag bookPreds = nbt::Tag::makeCompound();
  nbt::Tag wbPred = nbt::Tag::makeCompound();
  wbPred.put("author", nbt::Tag::makeString("Notch"));
  nbt::Tag pagesPred = nbt::Tag::makeCompound();
  pagesPred.put("size", nbt::Tag::makeIntKind(3, 2));
  wbPred.put("pages", std::move(pagesPred));
  bookPreds.put("minecraft:written_book_content", std::move(wbPred));
  bookLock.put("predicates", std::move(bookPreds));
  require(canUnlockContainer(bookLock, book),
          "LockCode written_book_content sub-predicate mismatch");
}

void testWorldGenRegionBeAndBlender() {
  // 1. WorldGenRegion::setBlockState BE placeholder & cleanup
  ProtoChunk center({0, 0}, -64, 384, "minecraft:plains");
  center.setPersistedStatus(ChunkStatusId::Carvers);
  const ChunkStep &step =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Features);
  WorldGenRegion region(step, center, {&center}, 0, 12345LL);

  require(region.setBlockState(2, 64, 2, BlockState("minecraft:chest"), 3),
          "WorldGenRegion chest placement should succeed");
  require(center.pendingBlockEntities().size() == 1,
          "WorldGenRegion::setBlockState must record pending BE for chest");

  // Add custom pending BE and verify same-block setBlockState preserves it
  nbt::Tag customChest = nbt::Tag::makeCompound();
  customChest.put("x", nbt::Tag::makeIntKind(3, 2));
  customChest.put("y", nbt::Tag::makeIntKind(3, 64));
  customChest.put("z", nbt::Tag::makeIntKind(3, 2));
  customChest.put("id", nbt::Tag::makeString("minecraft:chest"));
  customChest.put("CustomName", nbt::Tag::makeString("VaultChest"));
  require(region.addPendingBlockEntity(customChest),
          "addPendingBlockEntity should succeed");
  require(center.pendingBlockEntities().size() == 1,
          "addPendingBlockEntity must replace existing entry at pos");
  require(region.setBlockState(2, 64, 2, BlockState("minecraft:chest"), 3),
          "re-setting chest should succeed");
  require(center.pendingBlockEntities().size() == 1 &&
              center.pendingBlockEntities()[0].get("CustomName") != nullptr,
          "re-setting same BE block must preserve existing pending BE");

  // Replacing with a different BE block clears stale BE and records new placeholder
  require(region.setBlockState(2, 64, 2, BlockState("minecraft:furnace"), 3),
          "replacing chest with furnace should succeed");
  require(center.pendingBlockEntities().size() == 1 &&
              center.pendingBlockEntities()[0].get("CustomName") == nullptr &&
              center.pendingBlockEntities()[0].get("id")->asStringView() ==
                  "minecraft:furnace",
          "changing BE block must evict stale BE and emit new BE placeholder");

  // Replacing with a non-BE block removes pending BE
  require(region.setBlockState(2, 64, 2, BlockState("minecraft:stone"), 3),
          "replacing furnace with stone should succeed");
  require(center.pendingBlockEntities().empty(),
          "replacing BE block with stone must remove pending BE");

  // Verify DUMMY id loads into real BlockEntity using blockState
  nbt::Tag dummyChest = nbt::Tag::makeCompound();
  dummyChest.put("x", nbt::Tag::makeIntKind(3, 3));
  dummyChest.put("y", nbt::Tag::makeIntKind(3, 64));
  dummyChest.put("z", nbt::Tag::makeIntKind(3, 3));
  dummyChest.put("id", nbt::Tag::makeString("DUMMY"));
  auto loaded = loadBlockEntityFromNbt(dummyChest, BlockState("minecraft:chest"));
  require(loaded != nullptr && loaded->type == BlockEntityType::Chest,
          "DUMMY BE tag must materialize ChestBlockEntity");

  // 2. Blender fast-path vs active Blender on BlendAlpha / BlendOffset / BlendDensity
  auto nAlpha = density_functions::blendAlpha();
  auto nOffset = density_functions::blendOffset();
  auto nDensity =
      density_functions::blendDensity(density_functions::constant(0.5));
  std::array<DensityNodePtr, 3> roots{nAlpha, nOffset, nDensity};
  auto flat = FlatDensityFunction::compile(roots);
  require(flat != nullptr, "FlatDensityFunction compile failed");

  DensityFunctionContext noBlendCtx{12, 8, 12, nullptr, nullptr, nullptr};
  require(nAlpha->compute(noBlendCtx) == 1.0 &&
              nOffset->compute(noBlendCtx) == 0.0 &&
              nDensity->compute(noBlendCtx) == 0.5,
          "blender==nullptr must evaluate to 1.0 / 0.0 / pass-through");
  double flatOut[3]{};
  flat->evaluate(noBlendCtx, flatOut);
  require(flatOut[0] == 1.0 && flatOut[1] == 0.0 && flatOut[2] == 0.5,
          "flat blender==nullptr fast-path mismatch");

  auto bdata = std::make_shared<BlendingData>(-4, 24);
  for (int q = 0; q < 4; ++q) {
    bdata->setColumnHeight(0, q, 64.0);
    bdata->setColumnHeight(q, 0, 64.0);
    std::vector<double> col(48, 0.0);
    // cellY = 1 -> yIndex = 1 - (-8 + 1) = 8; value 2.0 * 0.1 = 0.2
    col[8] = 2.0;
    bdata->setColumnDensities(0, q, col);
    bdata->setColumnDensities(q, 0, col);
  }
  Blender blender;
  blender.addChunkData(0, 0, bdata, true);

  // Exact column at (0, 8, 0): alpha=0.0, offset=heightToOffset(64.0), density=0.2
  DensityFunctionContext exactCtx{0, 8, 0, nullptr, nullptr, &blender};
  require(std::abs(nAlpha->compute(exactCtx) - 0.0) < 1e-12 &&
              std::abs(nOffset->compute(exactCtx) -
                       Blender::heightToOffset(64.0)) < 1e-12 &&
              std::abs(nDensity->compute(exactCtx) - 0.2) < 1e-12,
          "exact Blender column evaluation mismatch");

  // Neighbor column at (4, 8, 4) (distance 1.414 <= 2): blended toward 0.2, 0 < alpha < 1
  DensityFunctionContext nearCtx{4, 8, 4, nullptr, nullptr, &blender};
  const double alphaVal = nAlpha->compute(nearCtx);
  const double offsetVal = nOffset->compute(nearCtx);
  const double densVal = nDensity->compute(nearCtx);
  require(alphaVal > 0.0 && alphaVal < 1.0,
          "nearby BlendAlpha must be strictly between 0 and 1");
  require(std::abs(offsetVal - Blender::heightToOffset(64.0)) < 1e-12,
          "nearby BlendOffset must match heightToOffset(64.0)");
  require(densVal > 0.2 && densVal < 0.5,
          "nearby BlendDensity must interpolate between 0.2 and raw 0.5");

  flat->evaluate(nearCtx, flatOut);
  require(std::bit_cast<std::uint64_t>(flatOut[0]) ==
                  std::bit_cast<std::uint64_t>(alphaVal) &&
              std::bit_cast<std::uint64_t>(flatOut[1]) ==
                  std::bit_cast<std::uint64_t>(offsetVal) &&
              std::bit_cast<std::uint64_t>(flatOut[2]) ==
                  std::bit_cast<std::uint64_t>(densVal),
          "FlatDensityFunction with Blender must match DensityNode bit-for-bit");
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path lootDir =
      argc > 1 ? std::filesystem::path(argv[1]) : discoverDefaultLootDirectory();
  testFunctionMacrosAndExecute();
  testItemModifyAndNewCommands();
  testLootConditionsFunctionsEntriesAndEnvAttr(lootDir);
  testLockCodeComponentSubPredicates();
  testWorldGenRegionBeAndBlender();
  std::cout << "batch6_cmds_loot_worldgen_test: all assertions passed\n";
  return 0;
}
