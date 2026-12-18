#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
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
  src.hadFailure = false;
  require(d.run("function test:macro_give {item:\"diamond\",cnt:5}", src,
                ctx) == 0 && !src.hadFailure,
          "/function inline compound macro should succeed");
  require(alice->getInventoryItem(0).is(itemByName("minecraft:diamond")) &&
              alice->getInventoryItem(0).count == 5,
          "inline macro should give 5 diamonds to hotbar.0");

  // 2. Macro `with storage <id> [<path>]`
  require(d.run("data merge storage test:args {sub:{item:\"emerald\",cnt:9}}",
                src, ctx) >= 0,
          "data merge storage setup");
  src.hadFailure = false;
  require(d.run("function test:macro_give with storage test:args sub", src,
                ctx) == 0 && !src.hadFailure,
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
  src.hadFailure = false;
  require(d.run("function test:macro_score with block 4 65 4 Items[0]", src,
                ctx) == 0 && !src.hadFailure,
          "/function with block path should succeed");
  const Score *sBlock =
      world.scoreboard().getPlayerScoreInfo("Alice", "macro_val");
  require(sBlock != nullptr && sBlock->value == 14,
          "block macro should read Items[0].count == 14");

  src.hadFailure = false;
  require(d.run("function test:macro_score with entity Alice Inventory[0]", src,
                ctx) == 0 && !src.hadFailure,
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
              chestStack.components->customNamePlain() == std::string("Golden Gift"),
          "/item modify block set_count + set_name failed");
  require(chestStack.components->hasExtra("minecraft:lore") &&
chestStack.components->hasExtra("minecraft:custom_data") &&
chestStack.components->hasExtra("minecraft:enchantment_glint_override"),
          "/item modify block set_lore/set_custom_data/set_components missing");

  // /item modify entity with registered modifier + inline enchant_randomly
  alice->setInventoryItem(0, makeStack("minecraft:diamond_sword", 1));
  require(d.run("item modify entity Alice weapon.mainhand test:enhance_sword",
                src, ctx) == 1,
          "/item modify entity registered modifier should succeed");
  ItemStack held = alice->getItemBySlot(EquipmentSlot::MainHand);
  require(held.components && held.components->customNamePlain() == std::string("Blade") &&
held.components->damageOrZero() > 0 &&
held.components->hasExtra("minecraft:custom_data"),
          "/item modify registered modifier effects missing");
  require(d.run(R"(item modify entity Alice weapon.mainhand {"function":"minecraft:enchant_randomly","options":["minecraft:sharpness"]})",
                src, ctx) == 1,
          "/item modify inline enchant_randomly should succeed");
  held = alice->getItemBySlot(EquipmentSlot::MainHand);
  require(held.components && held.components->get<ComponentId::Enchantments>() && held.components->get<ComponentId::Enchantments>()->contains("minecraft:sharpness"),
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
                  compDrops[i].components->customNamePlain() == std::string("Architect") &&
compDrops[i].components->hasExtra("minecraft:lore"),
              "set_item + copy_name + set_lore mismatch");
    } else if (compDrops[i].is(itemByName("minecraft:player_head"))) {
      sawHead = true;
      require(compDrops[i].components &&
                  compDrops[i].components->hasExtra("minecraft:profile"),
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
              compDrops[11].components->get<ComponentId::Container>() &&
!compDrops[11].components->get<ComponentId::Container>()->empty() &&
(*compDrops[11].components->get<ComponentId::Container>())[0].is(
                  itemByName("minecraft:iron_ingot")) &&
              (*compDrops[11].components->get<ComponentId::Container>())[0].count == 3 &&
compDrops[11].components->hasExtra("minecraft:container_loot") &&
compDrops[11].components->hasExtra("minecraft:attribute_modifiers"),
          "chest set_contents + set_loot_table + set_attributes mismatch");
  require(compDrops[12].is(itemByName("minecraft:firework_rocket")) &&
              compDrops[12].components &&
              compDrops[12].components->get<ComponentId::Fireworks>() &&
compDrops[12].components->get<ComponentId::Fireworks>()->flightDuration == 2 &&
compDrops[12].components->get<ComponentId::Fireworks>()->explosions.size() == 1 &&
compDrops[12].components->get<ComponentId::Fireworks>()->explosions[0].hasTwinkle,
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
  require(chestOut.components && chestOut.components->get<ComponentId::Container>() && !chestOut.components->get<ComponentId::Container>()->empty() &&
(*chestOut.components->get<ComponentId::Container>())[0].is(
                  itemByName("minecraft:iron_ingot")),
          "set_contents must populate containerItems");

  LootFunctionNode fnLoot;
  fnLoot.kind = LootFunctionNode::Kind::SetLootTable;
  fnLoot.id = "minecraft:chests/simple_dungeon";
  fnLoot.lootTableSeed = 12345;
  chestOut = applyLootFunction(fnLoot, std::move(chestOut), lctx);
  require(chestOut.components->hasExtra("minecraft:container_loot"),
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
  require(rocket.components && rocket.components->get<ComponentId::Fireworks>() &&
rocket.components->get<ComponentId::Fireworks>()->flightDuration == 2 &&
rocket.components->get<ComponentId::Fireworks>()->explosions.size() == 1 &&
rocket.components->get<ComponentId::Fireworks>()->explosions[0].hasTwinkle,
          "set_fireworks mismatch");
}

void testLockCodeComponentSubPredicates() {
  // 1. damage sub-predicate + enchantments + custom_data + potion_contents + container + written_book + fireworks + attributes
  ItemStack sword = makeStack("minecraft:diamond_sword", 1);
  ItemComponentData comp;
  comp.set<ComponentId::Damage>(25);
comp.getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 4;
  nbt::Tag custom = nbt::Tag::makeCompound();
  nbt::Tag quest = nbt::Tag::makeCompound();
  quest.put("stage", nbt::Tag::makeIntKind(3, 2));
  quest.put("extra", nbt::Tag::makeString("ignored"));
  custom.put("quest", std::move(quest));
  custom.put("owner", nbt::Tag::makeString("Tester"));
  comp.setExtra("minecraft:custom_data", std::move(custom));

  nbt::Tag attrMod = nbt::Tag::makeCompound();
  attrMod.put("type", nbt::Tag::makeString("minecraft:attack_damage"));
  attrMod.put("id", nbt::Tag::makeString("test:dmg"));
  attrMod.put("amount", nbt::Tag::makeDouble(7.5));
  attrMod.put("operation", nbt::Tag::makeString("add_value"));
  attrMod.put("slot", nbt::Tag::makeString("mainhand"));
  nbt::Tag attrList = nbt::Tag::makeList(10, {std::move(attrMod)});
  comp.setExtra("minecraft:attribute_modifiers", std::move(attrList));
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
  brokenComp.set<ComponentId::Damage>(1500);
  ItemStack brokenSword =
      withItemComponents(makeStack("minecraft:diamond_sword", 1), brokenComp);
  require(!canUnlockContainer(lock, brokenSword),
          "LockCode predicates must reject out-of-range damage/durability");

  // Potion, container, written_book_content, fireworks sub-predicates
  ItemStack box = makeStack("minecraft:shulker_box", 1);
  ItemComponentData boxComp;
  ItemStack inner = makeStack("minecraft:potion", 1);
  ItemComponentData potComp;
  potComp.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:healing";
  inner = withItemComponents(std::move(inner), std::move(potComp));
  boxComp.set<ComponentId::Container>(ItemStackList{inner});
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
  bookComp.set<ComponentId::WrittenBookContent>(
WrittenBookContent{"Diary", "Notch", 0, {"p1", "p2"}, true});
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

void testBlenderWiredIntoNoiseChunkGenerator() {
  WorldgenRegistries reg;
  NoiseGeneratorSettings settings;
  settings.id = "custom:blender_test";
  settings.minY = -64;
  settings.height = 128;
  settings.sizeHorizontal = 1;
  settings.sizeVertical = 2;
  settings.seaLevel = -100;
  settings.defaultBlockName = "minecraft:stone";
  settings.defaultFluidName = "minecraft:air";
  settings.defaultBlockState = Blocks::STONE.defaultState();
  settings.defaultFluidState = Blocks::AIR.defaultState();
  settings.aquifersEnabled = false;
  settings.oreVeinsEnabled = false;
  settings.disableMobGeneration = true;
  settings.noiseRouter.barrierNoise = density_functions::constant(0.0);
  settings.noiseRouter.fluidLevelFloodednessNoise =
      density_functions::constant(0.0);
  settings.noiseRouter.fluidLevelSpreadNoise = density_functions::constant(0.0);
  settings.noiseRouter.lavaNoise = density_functions::constant(0.0);
  // Temperature uses blendAlpha(): 1.0 when unblended -> desert, <0.5 near border -> snowy_plains
  settings.noiseRouter.temperature = density_functions::blendAlpha();
  settings.noiseRouter.vegetation = density_functions::constant(0.0);
  settings.noiseRouter.continents = density_functions::constant(0.0);
  settings.noiseRouter.erosion = density_functions::constant(0.0);
  settings.noiseRouter.depth = density_functions::constant(0.0);
  settings.noiseRouter.ridges = density_functions::constant(0.0);
  settings.noiseRouter.preliminarySurfaceLevel =
      density_functions::constant(0.0);
  // finalDensity blends constant -1.0 (air) with neighbor positive density -> solid stone near seam
  settings.noiseRouter.finalDensity =
      density_functions::blendDensity(density_functions::constant(-1.0));
  settings.noiseRouter.veinToggle = density_functions::constant(0.0);
  settings.noiseRouter.veinRidged = density_functions::constant(0.0);
  settings.noiseRouter.veinGap = density_functions::constant(0.0);

  auto paramZero = ClimateParameter::point(0.0f);
  std::vector<std::pair<ClimateParameterPoint, std::string>> biomeEntries = {
      {ClimateParameterPoint::make(ClimateParameter::span(-1.0f, 0.5f),
                                   paramZero, paramZero, paramZero, paramZero,
                                   paramZero, 0.0f),
       "minecraft:snowy_plains"},
      {ClimateParameterPoint::make(ClimateParameter::span(0.51f, 1.5f),
                                   paramZero, paramZero, paramZero, paramZero,
                                   paramZero, 0.0f),
       "minecraft:desert"},
  };
  auto biomeSource = std::make_shared<MultiNoiseBiomeSource>(
      MultiNoiseBiomeSource::createFromList(std::move(biomeEntries)));
  NoiseBasedChunkGenerator gen(reg, settings, biomeSource, -64, 128);

  const ChunkStep &biomeStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Biomes);
  const ChunkStep &noiseStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);

  // Build 3x3 region centered at (0, 0) where neighbor (-1, 0) carries BlendingData
  auto runCase = [&](bool withOldNeighbor, int &outSolidCount,
                     std::string &outBorderBiome) {
    std::vector<std::unique_ptr<ProtoChunk>> chunks;
    std::vector<BaseChunk *> grid(9, nullptr);
    ProtoChunk *centerPtr = nullptr;
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto c = std::make_unique<ProtoChunk>(ChunkTicketPos{dx, dz}, -64, 128,
                                              "minecraft:plains");
        c->setPersistedStatus(ChunkStatusId::StructureReferences);
        if (withOldNeighbor && dx == -1 && dz == 0) {
          auto bdata = std::make_shared<BlendingData>(-4, 8);
          // Populate outside eastern border (localCellX = 4) of chunk (-1, 0),
          // which touches chunk (0, 0) at x = 0 (world cellX = 0)!
          for (int qz = 0; qz <= 4; ++qz) {
            bdata->setColumnHeight(4, qz, 16.0);
            std::vector<double> col(16, 10.0); // 10.0 * 0.1 = +1.0 solid density
            bdata->setColumnDensities(4, qz, col);
          }
          c->setBlendingDataRaw(std::move(bdata));
        }
        grid[static_cast<std::size_t>((dz + 1) * 3 + (dx + 1))] = c.get();
        if (dx == 0 && dz == 0)
          centerPtr = c.get();
        chunks.push_back(std::move(c));
      }
    }
    WorldGenRegion biomeRegion(biomeStep, *centerPtr, grid, 1, 12345LL);
    gen.createBiomes(biomeRegion, *centerPtr, 12345LL);
    centerPtr->setPersistedStatus(ChunkStatusId::Biomes);

    WorldGenRegion noiseRegion(noiseStep, *centerPtr, grid, 1, 12345LL);
    gen.fillFromNoise(noiseRegion, *centerPtr, 12345LL);

    outBorderBiome = std::string(centerPtr->getNoiseBiome(0, 0, 0));
    outSolidCount = 0;
    for (int y = -56; y < 48; ++y) {
      if (centerPtr->getBlockState(0, y, 0) == Blocks::STONE.defaultState())
        ++outSolidCount;
    }
  };

  int unblendedSolid = 0;
  std::string unblendedBiome;
  runCase(false, unblendedSolid, unblendedBiome);
  require(unblendedSolid == 0,
          "unblended chunk must remain all-air on negative constant density");
  require(unblendedBiome == "minecraft:desert",
          "unblended chunk must see blendAlpha()==1.0 -> desert");

  int blendedSolid = 0;
  std::string blendedBiome;
  runCase(true, blendedSolid, blendedBiome);
  require(blendedSolid > 0,
          "chunk adjacent to BlendingData neighbor must blend positive stone density");
  require(blendedBiome == "minecraft:snowy_plains",
          "chunk adjacent to BlendingData neighbor must blend blendAlpha()<0.5 -> snowy_plains");
}

void testWaypointNoStaticLeakAndCleanup() {
  Dispatcher d;
  registerVanillaCommands(d);

  const std::array<std::int32_t, 4> sharedUuid{11, 22, 33, 44};
  Context::WaypointIcon lastObserved;

  {
    World world1;
    world1.loadChunk(0, 0);
    auto alice =
        std::make_shared<ServerPlayer>(world1, Vec3{0.5, 64.0, 0.5}, "Alice");
    alice->uuid = sharedUuid;
    world1.addEntity(alice);

    // Run without external ctx.waypointIcons: must store on entity + ctx.ownedWaypointIcons,
    // never in a process-static global map!
    Context ctx1;
    ctx1.world = &world1;
    ctx1.waypointChanged = [&](Entity &, const Context::WaypointIcon &ic) {
      lastObserved = ic;
    };
    Source src1 = makeAdminSource(world1, alice.get());

    require(d.run("waypoint modify Alice color hex 112233", src1, ctx1) == 0,
            "waypoint color modify without external map should succeed");
    require(lastObserved.color == std::optional<std::uint32_t>(0x112233u),
            "waypoint color callback mismatch");
    require(ctx1.ownedWaypointIcons &&
                ctx1.ownedWaypointIcons->size() == 1 &&
                ctx1.ownedWaypointIcons->at(sharedUuid).color ==
                    std::optional<std::uint32_t>(0x112233u),
            "ownedWaypointIcons must record Alice");

    // A separate Context on the same live entity must preserve color from entity NBT
    Context ctx2;
    ctx2.world = &world1;
    ctx2.waypointChanged = [&](Entity &, const Context::WaypointIcon &ic) {
      lastObserved = ic;
    };
    require(d.run("waypoint modify Alice style set minecraft:bowtie", src1,
                  ctx2) == 0,
            "waypoint style modify on second Context should succeed");
    require(lastObserved.color == std::optional<std::uint32_t>(0x112233u) &&
                lastObserved.style == "minecraft:bowtie",
            "entity-backed waypoint icon must preserve color across Contexts");

    // Removing the entity must prune ctx1.ownedWaypointIcons on next command
    alice->discard();
    world1.entities.clear();
    require(d.run("waypoint list", src1, ctx1) == 0,
            "waypoint list on empty world should return 0");
    require(ctx1.ownedWaypointIcons && ctx1.ownedWaypointIcons->empty(),
            "ownedWaypointIcons must prune destroyed entities");
  }

  // Fresh world & fresh entity with the exact same UUID must NOT inherit stale static state!
  {
    World world2;
    world2.loadChunk(0, 0);
    auto freshAlice =
        std::make_shared<ServerPlayer>(world2, Vec3{0.5, 64.0, 0.5}, "Alice");
    freshAlice->uuid = sharedUuid;
    world2.addEntity(freshAlice);

    Context ctxFresh;
    ctxFresh.world = &world2;
    ctxFresh.waypointChanged = [&](Entity &, const Context::WaypointIcon &ic) {
      lastObserved = ic;
    };
    Source src2 = makeAdminSource(world2, freshAlice.get());
    require(d.run("waypoint modify Alice style set minecraft:default", src2,
                  ctxFresh) == 0,
            "waypoint modify in fresh world should succeed");
    require(!lastObserved.color.has_value() &&
                lastObserved.style == "minecraft:default",
            "fresh world entity must NOT inherit leaked static waypoint color/style");
  }
}

void testCustomWorldClocksIterationAndSync() {
  const std::filesystem::path tmpDir =
      std::filesystem::temp_directory_path() / "tuff_batch6_custom_clocks_test";
  std::error_code ec;
  std::filesystem::remove_all(tmpDir, ec);
  std::filesystem::create_directories(tmpDir);

  // 1. Load, tick, save, and reload custom clocks while preserving unknown fields
  const auto clocksPath = tmpDir / "data" / "minecraft" / "world_clocks.dat";
  {
    nbt::RootTag root;
    root.value = nbt::Tag::makeCompound();
    root.value.put("DataVersion", nbt::Tag::makeInt(4786));
    nbt::Tag data = nbt::Tag::makeCompound();
    nbt::Tag ow = nbt::Tag::makeCompound();
    ow.put("total_ticks", nbt::Tag::makeLong(100));
    nbt::Tag lunar = nbt::Tag::makeCompound();
    lunar.put("total_ticks", nbt::Tag::makeLong(1000));
    lunar.put("rate", nbt::Tag::makeFloat(2.0f));
    lunar.put("custom_meta", nbt::Tag::makeByte(1));
    data.put("minecraft:overworld", std::move(ow));
    data.put("custom:lunar", std::move(lunar));
    root.value.put("data", std::move(data));
    saved_data::writeGzipNbtAtomic(clocksPath, root);
  }

  WorldClocks clocks = WorldClocks::load(clocksPath);
  const WorldClockState *lunarState = clocks.findClock("custom:lunar");
  require(lunarState != nullptr && lunarState->totalTicks == 1000 &&
              lunarState->rate == 2.0f && !lunarState->paused,
          "custom:lunar must load from world_clocks.dat");
  require(!clocks.dirty(), "freshly loaded clocks must be clean");

  // Tick 3 times -> overworld 100->103, custom:lunar 1000->1006
  for (int i = 0; i < 3; ++i)
    clocks.tick(true, true);
  require(clocks.state(BuiltinWorldClock::Overworld).totalTicks == 103,
          "overworld clock must advance by 3");
  require(clocks.findClock("custom:lunar")->totalTicks == 1006,
          "custom:lunar must advance by 6 (rate 2.0)");

  // Add another custom clock dynamically and persist both
  require(clocks.setClock("custom:solar", WorldClockState{6000, 0.0f, 1.5f, false}),
          "setClock for custom:solar must mark dirty");
  require(clocks.saveIfDirty(clocksPath), "saveIfDirty must write custom clocks");

  WorldClocks reloaded = WorldClocks::load(clocksPath);
  require(reloaded.findClock("custom:lunar") != nullptr &&
              reloaded.findClock("custom:lunar")->totalTicks == 1006 &&
              reloaded.findClock("custom:lunar")->rate == 2.0f,
          "custom:lunar must round-trip across save/load");
  require(reloaded.findClock("custom:solar") != nullptr &&
              reloaded.findClock("custom:solar")->totalTicks == 6000 &&
              reloaded.findClock("custom:solar")->rate == 1.5f,
          "custom:solar must round-trip across save/load");

  // Verify unknown custom_meta field inside custom:lunar was preserved
  const auto savedDoc = saved_data::readGzipNbt(clocksPath);
  require(savedDoc.has_value(), "saved world_clocks.dat must exist");
  const nbt::Tag *savedLunar =
      savedDoc->value.get("data") ? savedDoc->value.get("data")->get("custom:lunar")
                                  : nullptr;
  require(savedLunar != nullptr && savedLunar->get("custom_meta") != nullptr &&
              savedLunar->get("custom_meta")->asNumber() == 1,
          "unknown subfield on custom clock must be preserved");

  // 2. ServerWorldSet syncs a custom dimension's dayTime from its custom default_clock
  const auto worldDir = tmpDir / "world_custom_clock_dim";
  require(ensureWorldDirectory(worldDir, 26100), "ensureWorldDirectory failed");
  {
    nbt::Tag customDimType = nbt::Tag::makeCompound();
    customDimType.put("has_fixed_time", nbt::Tag::makeByte(0));
    customDimType.put("has_skylight", nbt::Tag::makeByte(1));
    customDimType.put("has_ceiling", nbt::Tag::makeByte(0));
    customDimType.put("has_ender_dragon_fight", nbt::Tag::makeByte(0));
    customDimType.put("coordinate_scale", nbt::Tag::makeDouble(1.0));
    customDimType.put("min_y", nbt::Tag::makeInt(0));
    customDimType.put("height", nbt::Tag::makeInt(128));
    customDimType.put("logical_height", nbt::Tag::makeInt(128));
    customDimType.put("infiniburn",
                      nbt::Tag::makeString("#minecraft:infiniburn_overworld"));
    customDimType.put("ambient_light", nbt::Tag::makeFloat(0.0f));
    customDimType.put("default_clock", nbt::Tag::makeString("custom:lunar"));

    nbt::Tag dims = nbt::Tag::makeCompound();
    nbt::Tag owEntry = nbt::Tag::makeCompound();
    owEntry.put("type", nbt::Tag::makeString("minecraft:overworld"));
    dims.put("minecraft:overworld", std::move(owEntry));
    nbt::Tag customEntry = nbt::Tag::makeCompound();
    customEntry.put("type", std::move(customDimType));
    dims.put("custom:moon", std::move(customEntry));

    nbt::Tag wgsData = nbt::Tag::makeCompound();
    wgsData.put("seed", nbt::Tag::makeLong(26100));
    wgsData.put("dimensions", std::move(dims));
    nbt::Tag wgsRoot = nbt::Tag::makeCompound();
    wgsRoot.put("DataVersion", nbt::Tag::makeInt(4786));
    wgsRoot.put("data", std::move(wgsData));
    saved_data::writeGzipNbtAtomic(
        worldDir / "data" / "minecraft" / "world_gen_settings.dat",
        nbt::RootTag{"", std::move(wgsRoot)});
  }
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet sws = ServerWorldSet::open(worldDir, opts);
    auto *moon = sws.find("custom:moon");
    require(moon != nullptr && moon->world != nullptr,
            "custom:moon dimension must load");
    sws.metadata().worldClocks.setClock(
        "custom:lunar", WorldClockState{18000, 0.0f, 3.0f, false});
    sws.tick(true, false);
    require(moon->world->dayTime() == 18003,
            "custom:moon dayTime must sync from custom:lunar clock (18000+3)");
    require(moon->world->skyDarken >= 10,
            "custom:moon skyDarken at 18003 must reflect night");
  }

  std::filesystem::remove_all(tmpDir, ec);
}

void testLootEntityComponentPredicatesGeneric() {
  LootTableRegistry reg;
  std::string err;
  require(
      reg.loadSingleJson(
          "test:cold_chicken_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{"minecraft:chicken/variant":"minecraft:cold"}
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:feather"}]
            }]
          })",
          err),
      err);
  require(
      reg.loadSingleJson(
          "test:temperate_chicken_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{"minecraft:chicken/variant":"minecraft:temperate"}
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:egg"}]
            }]
          })",
          err),
      err);
  require(
      reg.loadSingleJson(
          "test:custom_entity_component_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{
                    "minecraft:custom_name":"Lucky",
                    "example:rank":"gold"
                  }
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:gold_nugget"}]
            }]
          })",
          err),
      err);

  World world;
  world.loadChunk(0, 0);
  auto chicken = std::make_shared<Chicken>();
  chicken->setPos(0.5, 64.0, 0.5);
  world.addEntity(chicken);
  auto pig = std::make_shared<Pig>();
  pig->setPos(2.5, 64.0, 0.5);
  world.addEntity(pig);

  const LootTable *coldTbl = reg.find("test:cold_chicken_table");
  const LootTable *tempTbl = reg.find("test:temperate_chicken_table");
  const LootTable *customTbl = reg.find("test:custom_entity_component_table");
  require(coldTbl && tempTbl && customTbl, "loot test tables missing");

  LootParams params;
  params.world = &world;
  params.origin = chicken->position;
  params.thisEntity = chicken.get();

  // Default chicken matches temperate, not cold
  require(tempTbl->getRandomItems(params, 7).size() == 1,
          "default chicken must match minecraft:temperate");
  require(coldTbl->getRandomItems(params, 7).empty(),
          "default chicken must not match minecraft:cold");

  // Pig must not match chicken/variant
  params.thisEntity = pig.get();
  require(tempTbl->getRandomItems(params, 7).empty(),
          "pig must not match minecraft:chicken/variant");

  // Chicken with extraNbt variant = minecraft:cold matches cold, not temperate
  params.thisEntity = chicken.get();
  chicken->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  chicken->extraNbt->put("variant", nbt::Tag::makeString("minecraft:cold"));
  require(coldTbl->getRandomItems(params, 7).size() == 1,
          "cold chicken via extraNbt must match minecraft:cold");
  require(tempTbl->getRandomItems(params, 7).empty(),
          "cold chicken must not match minecraft:temperate");

  // Generic custom_name + extraNbt.components entry
  chicken->setCustomName(std::string("Lucky"));
  nbt::Tag comps = nbt::Tag::makeCompound();
  comps.put("example:rank", nbt::Tag::makeString("gold"));
  chicken->extraNbt->put("components", std::move(comps));
  require(customTbl->getRandomItems(params, 7).size() == 1,
          "generic entity custom_name + extraNbt.components predicate must match");
}

void testWave2BlenderEndToEndAndProtoSkyLight() {
  // 1. ProtoChunk blending_data + explicit-zero SkyLight NBT round-trip.
  auto oldChunk = std::make_shared<ProtoChunk>(ChunkTicketPos{-1, 0}, -64, 128,
                                               "minecraft:desert");
  oldChunk->setPersistedStatus(ChunkStatusId::Full);
  const BlockState stone = Blocks::STONE.defaultState();
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      for (int y = -64; y <= 40; ++y) {
        oldChunk->setBlockState(x, y, z, stone);
      }
    }
  }
  for (int si = 0; si < oldChunk->sectionCount(); ++si) {
    auto &sec = oldChunk->section(si);
    sec.skyLight.emplace().fill(0);
  }
  auto packedBlend = std::make_shared<BlendingData>(-4, 4);
  packedBlend->hasCalculatedData = false;
  oldChunk->setBlendingDataRaw(packedBlend);

  const nbt::RootTag encoded = encodeProtoChunkToNbt(*oldChunk, 42);
  require(encoded.value.get("blending_data") != nullptr &&
              encoded.value.get("blending_data")->isCompound(),
          "encodeProtoChunkToNbt must serialize blending_data compound");
  const nbt::Tag *sectionsTag = encoded.value.get("sections");
  require(sectionsTag != nullptr && sectionsTag->isList() &&
              !sectionsTag->asList().empty(),
          "encoded ProtoChunk must have sections list");
  bool sawZeroSkyLight = false;
  for (const auto &secTag : sectionsTag->asList()) {
    if (const nbt::Tag *sky = secTag.get("SkyLight");
        sky && sky->isByteArray() && sky->asBytes().size() == 2048) {
      sawZeroSkyLight = true;
      break;
    }
  }
  require(sawZeroSkyLight,
          "encodeProtoChunkToNbt must preserve explicit all-zero SkyLight");

  const std::vector<std::uint8_t> rawBytes = nbt::writeRoot(encoded);
  std::string decodeErr;
  auto decodedOpt = decodeProtoChunkNbt(rawBytes, -64, 128, decodeErr);
  require(decodedOpt.has_value(),
          "decodeProtoChunkNbt failed: " + decodeErr);
  auto decodedNeighbor = std::make_shared<ProtoChunk>(std::move(*decodedOpt));
  require(decodedNeighbor->blendingDataRaw() != nullptr,
          "decoded ProtoChunk must preserve blending_data payload");
  require(decodedNeighbor->section(0).skyLight.has_value() &&
              (*decodedNeighbor->section(0).skyLight)[0] == 0,
          "decoded ProtoChunk must preserve explicit zero SkyLight layer");

  // 2. End-to-end NoiseBasedChunkGenerator createBiomes + fillFromNoise
  //    adjacent to decoded blending_data neighbor on FixedBiomeSource AND
  //    MultiNoiseBiomeSource.
  WorldgenRegistries reg;
  NoiseGeneratorSettings settings;
  settings.minY = -64;
  settings.height = 128;
  settings.sizeHorizontal = 1;
  settings.sizeVertical = 2;
  settings.seaLevel = -100;
  settings.defaultBlockName = "minecraft:stone";
  settings.defaultFluidName = "minecraft:air";
  settings.defaultBlockState = Blocks::STONE.defaultState();
  settings.defaultFluidState = Blocks::AIR.defaultState();
  settings.aquifersEnabled = false;
  settings.oreVeinsEnabled = false;
  settings.disableMobGeneration = true;
  settings.noiseRouter.barrierNoise = density_functions::constant(0.0);
  settings.noiseRouter.fluidLevelFloodednessNoise =
      density_functions::constant(0.0);
  settings.noiseRouter.fluidLevelSpreadNoise = density_functions::constant(0.0);
  settings.noiseRouter.lavaNoise = density_functions::constant(0.0);
  settings.noiseRouter.temperature = density_functions::constant(0.0);
  settings.noiseRouter.vegetation = density_functions::constant(0.0);
  settings.noiseRouter.continents = density_functions::constant(0.0);
  settings.noiseRouter.erosion = density_functions::constant(0.0);
  settings.noiseRouter.depth = density_functions::constant(0.0);
  settings.noiseRouter.ridges = density_functions::constant(0.0);
  settings.noiseRouter.preliminarySurfaceLevel =
      density_functions::constant(0.0);
  settings.noiseRouter.finalDensity =
      density_functions::blendDensity(density_functions::constant(-1.0));
  settings.noiseRouter.veinToggle = density_functions::constant(0.0);
  settings.noiseRouter.veinRidged = density_functions::constant(0.0);
  settings.noiseRouter.veinGap = density_functions::constant(0.0);

  const ChunkStep &biomeStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Biomes);
  const ChunkStep &noiseStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Noise);

  auto runBiomeAndNoise = [&](std::shared_ptr<const BiomeSource> src,
                              bool &outBlendedDesert, int &outSolidCount) {
    NoiseBasedChunkGenerator gen(reg, settings, std::move(src), -64, 128);
    std::vector<std::unique_ptr<ProtoChunk>> owned;
    std::vector<BaseChunk *> grid(9, nullptr);
    ProtoChunk *centerPtr = nullptr;
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        if (dx == -1 && dz == 0) {
          grid[static_cast<std::size_t>((dz + 1) * 3 + (dx + 1))] =
              decodedNeighbor.get();
          continue;
        }
        auto c = std::make_unique<ProtoChunk>(ChunkTicketPos{dx, dz}, -64, 128,
                                              "minecraft:plains");
        c->setPersistedStatus(ChunkStatusId::StructureReferences);
        grid[static_cast<std::size_t>((dz + 1) * 3 + (dx + 1))] = c.get();
        if (dx == 0 && dz == 0)
          centerPtr = c.get();
        owned.push_back(std::move(c));
      }
    }
    WorldGenRegion biomeRegion(biomeStep, *centerPtr, grid, 1, 12345LL);
    gen.createBiomes(biomeRegion, *centerPtr, 12345LL);
    centerPtr->setPersistedStatus(ChunkStatusId::Biomes);

    WorldGenRegion noiseRegion(noiseStep, *centerPtr, grid, 1, 12345LL);
    gen.fillFromNoise(noiseRegion, *centerPtr, 12345LL);

    outBlendedDesert = false;
    for (int qy = -16; qy < 16; ++qy) {
      for (int qz = 0; qz < 4; ++qz) {
        if (centerPtr->getNoiseBiome(0, qy, qz) == "minecraft:desert") {
          outBlendedDesert = true;
          break;
        }
      }
      if (outBlendedDesert)
        break;
    }
    outSolidCount = 0;
    for (int y = -56; y < 32; ++y) {
      if (centerPtr->getBlockState(0, y, 0) == Blocks::STONE.defaultState())
        ++outSolidCount;
    }
  };

  {
    bool blendedDesert = false;
    int solidCount = 0;
    runBiomeAndNoise(std::make_shared<FixedBiomeSource>("minecraft:plains"),
                     blendedDesert, solidCount);
    require(blendedDesert,
            "Blender::blendBiome must blend decoded neighbor desert biome into FixedBiomeSource chunk");
    require(solidCount > 0,
            "decoded blending_data neighbor must lazily calculate densities and blend solid terrain");
  }

  {
    ClimateParameter full = ClimateParameter::span(-2.0f, 2.0f);
    std::vector<std::pair<ClimateParameterPoint, std::string>> entries{
        {ClimateParameterPoint::make(full, full, full, full, full, full, 0.0f),
         "minecraft:plains"},
    };
    auto multiSource = std::make_shared<MultiNoiseBiomeSource>(
        MultiNoiseBiomeSource::createFromList(std::move(entries)));
    bool blendedDesert = false;
    int solidCount = 0;
    runBiomeAndNoise(multiSource, blendedDesert, solidCount);
    require(blendedDesert,
            "Blender::blendBiome must blend decoded neighbor desert biome into MultiNoiseBiomeSource chunk");
    require(solidCount > 0,
            "decoded blending_data neighbor must blend solid terrain on MultiNoiseBiomeSource");
  }
}

void testWave2CustomClocksCommandAndSleepMarker() {
  Dispatcher d;
  registerVanillaCommands(d);

  WorldClocks clocks;
  clocks.ensureClock("custom:lunar", WorldClockState{1000, 0.0f, 1.0f, false});

  std::vector<std::string> changedById;
  Context ctx;
  ctx.worldClocks = &clocks;
  ctx.worldClockChangedById = [&](std::string_view id) {
    changedById.emplace_back(id);
  };

  DimensionTypeSpec lunarDim = overworldDimensionType();
  lunarDim.id = "custom:moon";
  lunarDim.defaultClock = "custom:lunar";
  World lunarWorld(lunarDim);
  Source src = makeAdminSource(lunarWorld);

  // Explicit `/time of custom:lunar ...`
  require(d.run("time of custom:lunar set 1200", src, ctx) == 1200,
          "/time of custom:lunar set must succeed");
  require(d.run("time of custom:lunar add 300", src, ctx) == 1500,
          "/time of custom:lunar add must succeed");
  require(d.run("time of custom:lunar query time", src, ctx) == 1500,
          "/time of custom:lunar query time must return 1500");
  require(d.run("time of custom:lunar rate 2.5", src, ctx) == 1,
          "/time of custom:lunar rate must succeed");
  require(d.run("time of custom:lunar pause", src, ctx) == 1,
          "/time of custom:lunar pause must succeed");
  require(d.run("time of custom:lunar resume", src, ctx) == 1,
          "/time of custom:lunar resume must succeed");
  require(changedById.size() == 5 && changedById.front() == "custom:lunar",
          "worldClockChangedById must fire for custom:lunar mutations");

  // Unknown clock rejected with -1
  require(d.run("time of custom:missing set 10", src, ctx) == -1,
          "unknown custom clock must be rejected with -1");

  // Default clock resolved from executing dimension (`custom:lunar`)
  require(d.run("time query time", src, ctx) == 1500,
          "/time without `of` must resolve executing dimension defaultClock");

  // Dimension without defaultClock fails with commands.time.no_default_clock
  World netherWorld(netherDimensionType());
  Source netherSrc = makeAdminSource(netherWorld);
  require(d.run("time query time", netherSrc, ctx) == 0,
          "/time in dimension without defaultClock must fail");
  bool sawNoDefaultClock = false;
  for (const auto &m : netherSrc.messages) {
    if (m.failure && m.key == "commands.time.no_default_clock")
      sawNoDefaultClock = true;
  }
  require(sawNoDefaultClock,
          "/time in dimension without defaultClock must report commands.time.no_default_clock");

  // Sleep wake-up marker check (26.1 ServerLevel.java:360 / ServerClockManager.java:88)
  require(!clocks.skipToWakeUpFromSleep("custom:lunar"),
          "clock without wake_up_from_sleep marker must remain unchanged on sleep");
  require(clocks.findClock("custom:lunar")->totalTicks == 1500,
          "custom:lunar ticks must remain 1500 without wake-up marker");
  require(!clocks.skipToWakeUpFromSleep("minecraft:the_end"),
          "minecraft:the_end has no wake-up marker and must remain unchanged");

  clocks.registerWakeUpMarker("custom:lunar", ClockTimeMarkerSpec{0, 12000});
  require(clocks.skipToWakeUpFromSleep("custom:lunar"),
          "clock with registered wake-up marker must advance on sleep");
  require(clocks.findClock("custom:lunar")->totalTicks == 12000,
          "custom:lunar with period 12000 must jump from 1500 to 12000");

  clocks.setClock(BuiltinWorldClock::Overworld,
                  WorldClockState{13000, 0.5f, 1.0f, false});
  require(clocks.skipToWakeUpFromSleep(BuiltinWorldClock::Overworld),
          "Overworld default wake-up marker must advance on sleep");
  require(clocks.state(BuiltinWorldClock::Overworld).totalTicks == 24000 &&
              clocks.state(BuiltinWorldClock::Overworld).partialTick == 0.0f,
          "Overworld must advance 13000 -> 24000 with partialTick cleared");
}

void testWave2LootEntityComponentTypedPredicates() {
  LootTableRegistry reg;
  std::string err;
  require(
      reg.loadSingleJson(
          "test:brown_rabbit_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{"minecraft:rabbit/variant":"brown"}
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:rabbit_foot"}]
            }]
          })",
          err),
      err);
  require(
      reg.loadSingleJson(
          "test:json_custom_name_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{
                    "minecraft:custom_name":{"text":"Lucky","color":"gold"}
                  }
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:emerald"}]
            }]
          })",
          err),
      err);
  require(
      reg.loadSingleJson(
          "test:typed_float_and_bool_table",
          R"({
            "pools":[{
              "rolls":1,
              "conditions":[{
                "condition":"minecraft:entity_properties",
                "entity":"this",
                "predicate":{
                  "components":{
                    "example:flag":true,
                    "example:score":1.5
                  }
                }
              }],
              "entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]
            }]
          })",
          err),
      err);

  World world;
  world.loadChunk(0, 0);
  auto rabbit = std::make_shared<Rabbit>();
  rabbit->setPos(0.5, 64.0, 0.5);
  rabbit->setRabbitVariant(Rabbit::kVariantBrown);
  world.addEntity(rabbit);

  const LootTable *brownTbl = reg.find("test:brown_rabbit_table");
  const LootTable *nameTbl = reg.find("test:json_custom_name_table");
  const LootTable *typedTbl = reg.find("test:typed_float_and_bool_table");
  require(brownTbl && nameTbl && typedTbl, "wave2 loot test tables missing");

  LootParams params;
  params.world = &world;
  params.origin = rabbit->position;
  params.thisEntity = rabbit.get();

  require(brownTbl->getRandomItems(params, 11).size() == 1,
          "brown Rabbit (RabbitType=0) must match minecraft:rabbit/variant == \"brown\"");
  rabbit->setRabbitVariant(Rabbit::kVariantWhite);
  require(brownTbl->getRandomItems(params, 11).empty(),
          "white Rabbit (RabbitType=1) must not match \"brown\"");

  // JSON object custom_name predicate
  require(nameTbl->getRandomItems(params, 11).empty(),
          "unnamed rabbit must not match JSON object custom_name");
  rabbit->setCustomName(std::string("Lucky"));
  require(nameTbl->getRandomItems(params, 11).size() == 1,
          "rabbit named Lucky must match JSON object custom_name {\"text\":\"Lucky\"}");

  // Typed bool + non-integer float must preserve precision and type
  rabbit->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  nbt::Tag comps = nbt::Tag::makeCompound();
  comps.put("example:flag", nbt::Tag::makeString("true"));
  comps.put("example:score", nbt::Tag::makeDouble(1.0));
  rabbit->extraNbt->put("components", std::move(comps));
  require(typedTbl->getRandomItems(params, 11).empty(),
          "string \"true\" and score 1.0 must NOT match bool true and float 1.5");

  nbt::Tag comps2 = nbt::Tag::makeCompound();
  comps2.put("example:flag", nbt::Tag::makeByte(1));
  comps2.put("example:score", nbt::Tag::makeDouble(1.5));
  rabbit->extraNbt->put("components", std::move(comps2));
  require(typedTbl->getRandomItems(params, 11).size() == 1,
          "byte 1 and double 1.5 must match bool true and float 1.5");
}

void testWave2WaypointSingleSourceOfTruth() {
  Dispatcher d;
  registerVanillaCommands(d);

  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
  alice->uuid = {40, 41, 42, 43};
  world.addEntity(alice);

  Source src = makeAdminSource(world, alice.get());
  Context ctxA;
  ctxA.world = &world;
  Context ctxB;
  ctxB.world = &world;

  // Context A sets color
  require(d.run("waypoint modify Alice color hex 112233", src, ctxA) == 0,
          "ctxA color hex must succeed");
  require(ctxA.ownedWaypointIcons->at(alice->uuid).color ==
              std::optional<std::uint32_t>(0x112233u),
          "ctxA mirror must reflect 0x112233");

  // Context B resets color (leaving ctxA's mirror stale!)
  require(d.run("waypoint modify Alice color reset", src, ctxB) == 0,
          "ctxB color reset must succeed");

  // Context A now modifies style: must read from entity NBT (color=nullopt),
  // NOT resurrect stale 0x112233 from ctxA.ownedWaypointIcons!
  require(d.run("waypoint modify Alice style set minecraft:bowtie", src, ctxA) == 0,
          "ctxA style set must succeed");
  require(!ctxA.ownedWaypointIcons->at(alice->uuid).color.has_value() &&
              ctxA.ownedWaypointIcons->at(alice->uuid).style == "minecraft:bowtie",
          "ctxA must NOT resurrect color reset by ctxB");

  // External map pre-populated with stale entry must NEVER overwrite entity state
  Context::WaypointIconMap extMap;
  extMap[alice->uuid] = Context::WaypointIcon{0xAABBCCu, "minecraft:stale"};
  Context ctxExt;
  ctxExt.world = &world;
  ctxExt.waypointIcons = &extMap;
  require(d.run("waypoint modify Alice style reset", src, ctxExt) == 0,
          "ctxExt style reset must succeed");
  require(extMap.find(alice->uuid) == extMap.end(),
          "resetting entity with no color must erase stale external map entry instead of resurrecting 0xAABBCC");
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
  testBlenderWiredIntoNoiseChunkGenerator();
  testWaypointNoStaticLeakAndCleanup();
  testCustomWorldClocksIterationAndSync();
  testLootEntityComponentPredicatesGeneric();
  testWave2BlenderEndToEndAndProtoSkyLight();
  testWave2CustomClocksCommandAndSleepMarker();
  testWave2LootEntityComponentTypedPredicates();
  testWave2WaypointSingleSourceOfTruth();
  std::cout << "batch6_cmds_loot_worldgen_test: all assertions passed\n";
  return 0;
}
