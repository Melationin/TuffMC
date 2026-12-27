#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"

#ifdef TUFF_HAVE_PROTOCOL
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#endif

#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::command;

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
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

void ensureFlatFloor(World &world, int chunkMin, int chunkMax, int floorY = 63) {
  const BlockState stone = BlockState("minecraft:stone");
  for (int cx = chunkMin; cx <= chunkMax; ++cx) {
    for (int cz = chunkMin; cz <= chunkMax; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock(Pos{cx * 16 + lx, floorY, cz * 16 + lz}, stone, 0);
        }
      }
    }
  }
}

void testClearAndItem41Slots(const Dispatcher &d) {
  World world;
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 65.0, 2.5}, "Alice");
  world.addEntity(player);

  // Fill slots across hotbar (0..8), main inventory (9..35), armor (36..39), offhand (40).
  player->setInventoryItem(0, makeStack("minecraft:stone", 4));
  player->setInventoryItem(15, makeStack("minecraft:stone", 10));
  player->setInventoryItem(27, makeStack("minecraft:diamond", 2));
  player->setInventoryItem(36, makeStack("minecraft:iron_boots", 1));
  player->setInventoryItem(39, makeStack("minecraft:stone", 2));
  player->setInventoryItem(40, makeStack("minecraft:stone", 3));
  require(player->getItemBySlot(EquipmentSlot::MainHand).count == 4,
          "hotbar slot 0 should mirror MainHand");
  require(player->getItemBySlot(EquipmentSlot::Head).count == 2,
          "slot 39 should mirror Head");
  require(player->getItemBySlot(EquipmentSlot::OffHand).count == 3,
          "slot 40 should mirror OffHand");

  Context ctx;
  ctx.world = &world;
  Source src = makeAdminSource(world, player.get());

  // Dry-run count across ALL 41 slots: 4 + 10 + 2 + 3 = 19 stone.
  require(d.run("clear Alice minecraft:stone 0", src, ctx) == 19,
          "/clear dry-run should count across all 41 slots");
  require(player->getInventoryItem(15).count == 10,
          "dry-run must not mutate inventory");

  // Partial clear of 6 stone (4 from slot 0, 2 from slot 15).
  require(d.run("clear Alice minecraft:stone 6", src, ctx) == 6,
          "/clear partial should remove 6 stone");
  require(player->getInventoryItem(0).empty(), "slot 0 should be cleared");
  require(player->getInventoryItem(15).count == 8,
          "slot 15 should have 8 remaining");
  require(player->getInventoryItem(39).count == 2,
          "slot 39 should still remain");

  // Unfiltered /clear wipes ALL remaining 41 slots (8 + 2 + 1 + 2 + 3 = 16).
  require(d.run("clear Alice", src, ctx) == 16,
          "/clear all should wipe remaining slots across full 41 slots");
  for (int i = 0; i < 41; ++i)
    require(player->getInventoryItem(i).empty(), "all 41 slots must be empty");
  require(player->getItemBySlot(EquipmentSlot::Feet).empty(),
          "armor feet must be empty");

  // Place a chest block entity for /item replace block <-> entity tests.
  world.setBlock(Pos{4, 65, 4}, BlockState("minecraft:chest"), 3);
  require(d.run("item replace block 4 65 4 container.0 with minecraft:emerald 12",
                src, ctx) == 1,
          "/item replace block with should succeed");
  require(d.run("item replace entity Alice hotbar.2 with minecraft:iron_ingot 7",
                src, ctx) == 1,
          "/item replace entity hotbar.2 with should succeed");
  require(d.run("item replace entity Alice armor.head with minecraft:diamond_helmet",
                src, ctx) == 1,
          "/item replace armor.head with should succeed");
  require(d.run("item replace entity Alice weapon.offhand with minecraft:shield",
                src, ctx) == 1,
          "/item replace weapon.offhand with should succeed");
  require(d.run("item replace entity Alice enderchest.5 with minecraft:ender_pearl 4",
                src, ctx) == 1,
          "/item replace enderchest.5 with should succeed");
  require(d.run("item replace entity Alice inventory.4 from block 4 65 4 container.0",
                src, ctx) == 1,
          "/item replace entity from block should copy stack");
  require(d.run("item replace block 4 65 4 container.3 from entity Alice armor.head",
                src, ctx) == 1,
          "/item replace block from entity should copy stack");

  require(player->getInventoryItem(2).is(itemByName("minecraft:iron_ingot")) &&
              player->getInventoryItem(2).count == 7,
          "hotbar.2 item mismatch");
  require(player->getInventoryItem(9 + 4).is(itemByName("minecraft:emerald")) &&
              player->getInventoryItem(9 + 4).count == 12,
          "inventory.4 copied from chest mismatch");
  require(player->getItemBySlot(EquipmentSlot::Head)
              .is(itemByName("minecraft:diamond_helmet")),
          "armor.head mismatch");
  require(player->getItemBySlot(EquipmentSlot::OffHand)
              .is(itemByName("minecraft:shield")),
          "weapon.offhand mismatch");
  require(player->getEnderChestItem(5).is(itemByName("minecraft:ender_pearl")) &&
              player->getEnderChestItem(5).count == 4,
          "enderchest.5 mismatch");

  auto chestBe = world.getBlockEntity(Pos{4, 65, 4});
  auto *chest = blockEntityCast<ContainerBlockEntity>(chestBe.get());
  require(chest != nullptr, "chest block entity missing");
  require(chest->getItem(3).is(itemByName("minecraft:diamond_helmet")),
          "chest container.3 should contain diamond_helmet from armor.head");

  auto dropEnt = std::make_shared<ItemEntity>(world, Vec3{1.5, 65.0, 1.5},
                                              makeStack("minecraft:stick", 1));
  world.addEntity(dropEnt);
  require(d.run("item replace entity @e[type=minecraft:item,limit=1] contents with minecraft:gold_ingot 3",
                src, ctx) == 1,
          "/item replace contents on ItemEntity should succeed");
  require(dropEnt->item.is(itemByName("minecraft:gold_ingot")) &&
              dropEnt->item.count == 3,
          "ItemEntity contents not updated");
}

void testScoreboardTeamAndExecute(const Dispatcher &d) {
  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{1.0, 64.0, 1.0}, "Alice");
  auto bob =
      std::make_shared<ServerPlayer>(world, Vec3{2.0, 64.0, 2.0}, "Bob");
  world.addEntity(alice);
  world.addEntity(bob);

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  Source src = makeAdminSource(world, alice.get());

  require(d.run("scoreboard objectives add kills dummy {\"text\":\"Kills\"}",
                src, ctx) == 1,
          "add dummy objective");
  require(d.run("scoreboard objectives add hp health", src, ctx) == 2,
          "add health objective");
  require(d.run("scoreboard objectives add trig trigger", src, ctx) == 3,
          "add trigger objective");
  require(d.run("scoreboard objectives list", src, ctx) == 3,
          "list 3 objectives");
  require(world.scoreboard().getObjective("hp")->renderType ==
              ScoreRenderType::Hearts,
          "health objective defaults to hearts");
  require(d.run("scoreboard objectives setdisplay sidebar kills", src, ctx) == 0,
          "setdisplay sidebar");
  require(world.scoreboard().getDisplayObjective(DisplaySlot::Sidebar)->name ==
              "kills",
          "sidebar display slot mismatch");
  require(d.run("scoreboard objectives modify kills rendertype hearts", src,
                ctx) == 0,
          "modify rendertype");
  require(d.run("scoreboard objectives modify kills displayname \"Frags\"", src,
                ctx) == 0,
          "modify displayname");
  require(d.run("scoreboard objectives modify kills displayautoupdate true",
                src, ctx) == 0,
          "modify displayautoupdate");
  require(d.run("scoreboard objectives modify kills numberformat blank", src,
                ctx) == 0,
          "modify numberformat");

  require(d.run("scoreboard players set Alice kills 10", src, ctx) == 10,
          "players set Alice");
  require(d.run("scoreboard players add Alice kills 5", src, ctx) == 15,
          "players add Alice");
  require(d.run("scoreboard players remove Alice kills 3", src, ctx) == 12,
          "players remove Alice");
  require(d.run("scoreboard players get Alice kills", src, ctx) == 12,
          "players get Alice");
  require(d.run("scoreboard players set Bob kills 4", src, ctx) == 4,
          "players set Bob");

  require(d.run("scoreboard players operation Alice kills += Bob kills", src,
                ctx) == 16,
          "op +=");
  require(d.run("scoreboard players operation Alice kills /= Bob kills", src,
                ctx) == 4,
          "op /=");
  require(d.run("scoreboard players operation Bob kills *= Alice kills", src,
                ctx) == 16,
          "op *=");
  require(d.run("scoreboard players operation Alice kills >< Bob kills", src,
                ctx) == 16,
          "op >< swap");
  require(world.scoreboard().getPlayerScoreInfo("Alice", "kills")->value == 16 &&
              world.scoreboard().getPlayerScoreInfo("Bob", "kills")->value == 4,
          "swap values check");

  require(d.run("scoreboard players enable Alice trig", src, ctx) == 1,
          "enable trigger");
  require(!world.scoreboard().getPlayerScoreInfo("Alice", "trig")->locked,
          "trigger unlocked");

  // /team
  require(d.run("team add red \"Red Team\"", src, ctx) == 1, "team add");
  require(d.run("team modify red color red", src, ctx) == 0, "team color");
  require(d.run("team modify red friendlyFire false", src, ctx) == 0,
          "team friendlyFire");
  require(d.run("team modify red seeFriendlyInvisibles false", src, ctx) == 0,
          "team seeFriendlyInvisibles");
  require(d.run("team modify red nametagVisibility hideForOtherTeams", src,
                ctx) == 0,
          "team nametagVisibility");
  require(d.run("team modify red collisionRule pushOwnTeam", src, ctx) == 0,
          "team collisionRule");
  require(d.run("team modify red prefix \"[R] \"", src, ctx) == 0,
          "team prefix");
  require(d.run("team modify red suffix \"!\"", src, ctx) == 0, "team suffix");
  require(d.run("team join red Alice", src, ctx) == 1, "team join");
  require(d.run("team list red", src, ctx) == 1, "team list members");
  const PlayerTeam *red = world.scoreboard().getPlayerTeam("red");
  require(red != nullptr && red->color == "red" && !red->allowFriendlyFire &&
              red->collisionRule == TeamCollisionRule::PushOwnTeam &&
              red->formattedName("Alice") == "[R] Alice!",
          "team fields mismatch");

  // Selectors team= and scores=
  require(d.run("execute if entity @a[team=red,scores={kills=16}] run scoreboard players set #sel kills 1",
                src, ctx) == 1,
          "team= & scores= selector filter");
  require(world.scoreboard().getPlayerScoreInfo("#sel", "kills")->value == 1,
          "#sel score missing");
  require(d.run("execute if entity @a[team=!red,name=Alice]", src, ctx) == 0,
          "team=!red must exclude Alice");

  // /execute if|unless score & store result|success
  require(d.run("execute if score Alice kills > Bob kills run scoreboard players set #cmp kills 77",
                src, ctx) == 77,
          "execute if score > failed");
  require(world.scoreboard().getPlayerScoreInfo("#cmp", "kills")->value == 77,
          "#cmp score not 77");
  require(d.run("execute unless score Bob kills matches 1..5 run scoreboard players set #cmp kills 99",
                src, ctx) == 0,
          "execute unless score matches should skip");
  require(world.scoreboard().getPlayerScoreInfo("#cmp", "kills")->value == 77,
          "#cmp should stay 77");

  // /execute store result score on empty fork stores 0
  require(d.run("scoreboard players set #zero kills 55", src, ctx) == 55,
          "seed #zero");
  d.run("execute store result score #zero kills if entity @e[type=minecraft:pig]",
        src, ctx);
  require(world.scoreboard().getPlayerScoreInfo("#zero", "kills")->value == 0,
          "failed conditional after store result must store 0");

  // /execute store result & success storage + block + entity
  d.run("data merge storage test:store {}", src, ctx);
  require(d.run("execute store success storage test:store ok byte 1 run clear Alice minecraft:nether_star 0",
                src, ctx) == 0,
          "expected dry-run failure");
  const nbt::Tag *okTag = world.commandStorage["test:store"].get("ok");
  require(okTag && okTag->isByte() && okTag->asNumber() == 0,
          "store success on failure must write 0b");
  require(d.run("execute store result storage test:store doubled int 2 run scoreboard players get Alice kills",
                src, ctx) == 16,
          "store result storage run get");
  const nbt::Tag *doubledTag =
      world.commandStorage["test:store"].get("doubled");
  require(doubledTag && doubledTag->isInt() && doubledTag->asNumber() == 32,
          "store result storage doubled must equal 32");

  // Store result into block & entity
  world.setBlock(Pos{6, 65, 6}, BlockState("minecraft:hopper"), 3);
  require(d.run("execute store result block 6 65 6 TransferCooldown int 1 run scoreboard players get Bob kills",
                src, ctx) == 4,
          "execute store result block");
  require(d.run("data get block 6 65 6 TransferCooldown", src, ctx) == 4,
          "hopper TransferCooldown should equal 4");

  auto zombie = createEntityById(world, "minecraft:zombie", Vec3{5.0, 64.0, 5.0});
  require(zombie != nullptr, "create zombie failed");
  world.addEntity(zombie);
  require(d.run("execute store result entity @e[type=minecraft:zombie,limit=1] Health float 1 run scoreboard players get Alice kills",
                src, ctx) == 16,
          "execute store result entity Health");
  auto *zombieLiving = dynamic_cast<LivingEntity *>(zombie.get());
  require(zombieLiving != nullptr &&
              std::abs(zombieLiving->health() - 16.0f) < 1e-4f,
          "zombie Health not updated by execute store");

  require(d.run("team leave Alice", src, ctx) == 1, "team leave");
  require(d.run("team join red Bob", src, ctx) == 1, "team join Bob");
  require(d.run("team empty red", src, ctx) == 1, "team empty");
  require(d.run("team remove red", src, ctx) == 0, "team remove");
  require(d.run("scoreboard players reset * kills", src, ctx) >= 2,
          "wildcard reset");
  require(d.run("scoreboard objectives remove kills", src, ctx) == 2,
          "remove objective");
}

void testDataBlockEntityStorage(const Dispatcher &d) {
  World world;
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 65.0, 0.5}, "Reader");
  player->setInventoryItem(18, makeStack("minecraft:apple", 5));
  world.addEntity(player);

  Context ctx;
  ctx.world = &world;
  Source src = makeAdminSource(world, player.get());

  // Storage get / merge / modify / remove
  require(d.run("data merge storage test:data {nested:{v:10},arr:[1,2,3]}",
                src, ctx) == 1,
          "data merge storage");
  require(d.run("data get storage test:data nested.v", src, ctx) == 10,
          "data get storage nested.v");
  require(d.run("data get storage test:data nested.v 0.5", src, ctx) == 5,
          "data get storage scaled");
  require(d.run("data get storage test:data arr[1]", src, ctx) == 2,
          "data get storage list index");
  require(d.run("data modify storage test:data arr append value 4", src, ctx) ==
              1,
          "data modify append");
  require(d.run("data modify storage test:data arr prepend value 0", src,
                ctx) == 1,
          "data modify prepend");
  require(d.run("data modify storage test:data arr insert 2 value 99", src,
                ctx) == 1,
          "data modify insert");
  require(d.run("data get storage test:data arr[2]", src, ctx) == 99,
          "data get inserted arr[2]");
  require(d.run("data modify storage test:data copy set from storage test:data arr[2]",
                src, ctx) == 1,
          "data modify set from storage");
  require(d.run("data get storage test:data copy", src, ctx) == 99,
          "data get copied value");
  require(d.run("data remove storage test:data arr[2]", src, ctx) == 1,
          "data remove arr[2]");
  require(d.run("data get storage test:data arr[2]", src, ctx) == 2,
          "arr[2] after remove should be 2");

  // Block entity data
  world.setBlock(Pos{4, 65, 4}, BlockState("minecraft:chest"), 3);
  require(d.run("item replace block 4 65 4 container.0 with minecraft:coal 10",
                src, ctx) == 1,
          "put coal in chest");
  require(d.run("data modify block 4 65 4 Items[0].count set value 32", src,
                ctx) == 1,
          "data modify chest Items[0].count");
  require(d.run("data get block 4 65 4 Items[0].count", src, ctx) == 32,
          "chest Items[0].count should be 32");
  require(d.run("data merge block 4 65 4 {CustomName:\"Stash\"}", src, ctx) ==
              1,
          "data merge block CustomName");
  require(d.run("data remove block 4 65 4 CustomName", src, ctx) == 1,
          "data remove block CustomName");

  // Entity data: read-only on player, full read/write on mob
  require(d.run("data get entity Reader Inventory[0].count", src, ctx) == 5,
          "data get on player should read Inventory");
  Source mutFailSrc = makeAdminSource(world, player.get());
  require(d.run("data merge entity Reader {CustomTag:1}", mutFailSrc, ctx) == 0 &&
              mutFailSrc.hadFailure,
          "data merge on player must fail");

  auto zombie = createEntityById(world, "minecraft:zombie", Vec3{5.0, 64.0, 5.0});
  world.addEntity(zombie);
  require(d.run("data merge entity @e[type=minecraft:zombie,limit=1] {NoGravity:1b,Health:7.0f,CustomData:{flag:42}}",
                src, ctx) == 1,
          "data merge zombie");
  require(zombie->isNoGravity(), "zombie NoGravity should be true");
  auto *zombieLiving = dynamic_cast<LivingEntity *>(zombie.get());
  require(zombieLiving != nullptr &&
              std::abs(zombieLiving->health() - 7.0f) < 1e-4f,
          "zombie Health should be 7");
  require(d.run("data get entity @e[type=minecraft:zombie,limit=1] CustomData.flag",
                src, ctx) == 42,
          "data get zombie CustomData.flag");
  require(d.run("data remove entity @e[type=minecraft:zombie,limit=1] CustomData.flag",
                src, ctx) == 1,
          "data remove zombie CustomData.flag");
  require(d.run("execute if data entity @e[type=minecraft:zombie,limit=1] CustomData.flag",
                src, ctx) == 0,
          "CustomData.flag should be gone");
}

void testFunctionsAndSchedule(const Dispatcher &d) {
  World world;
  world.loadChunk(0, 0);
  world.registerFunction("test:inc", {
                                         "# comment line",
                                         "scoreboard players add #tick counter 1",
                                         "scoreboard players add #extra counter 2",
                                     });
  world.registerFunction("test:other",
                         {"scoreboard players add #tick counter 10"});
  world.registerFunctionTag("test:batch", {"test:inc", "test:other"});

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  Source src = makeAdminSource(world);

  d.run("scoreboard objectives add counter dummy", src, ctx);
  src.messages.clear();
  src.hadFailure = false;
  require(d.run("function test:inc", src, ctx) == 0 && !src.hadFailure,
          "/function test:inc without /return returns 0 and succeeds");
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value == 1,
          "#tick counter after function");
  src.messages.clear();
  src.hadFailure = false;
  require(d.run("function #test:batch", src, ctx) == 0 && !src.hadFailure,
          "/function #tag without /return returns 0 and succeeds");
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              12,
          "#tick counter after tag");

  // /schedule function <name> 3t (default replace) + append + clear
  require(d.run("schedule function test:inc 3t", src, ctx) == 3,
          "schedule test:inc at tick 3");
  world.tick(); // time = 1
  world.tick(); // time = 2
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              12,
          "scheduled function must not run early");
  world.tick(); // time = 3 -> runs test:inc!
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              13,
          "scheduled function must fire on tick 3");

  // Java 26.1 TimerQueue.schedule deduplicates same (id, triggerTime), while
  // appending at a second distinct tick schedules a second trigger.
  d.run("schedule function test:inc 2t", src, ctx);
  d.run("schedule function test:inc 2t append", src, ctx);
  d.run("schedule function test:inc 3t append", src, ctx);
  world.tick(); // 4
  world.tick(); // 5 -> fires once (+1, duplicate at tick 5 deduplicated)
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              14,
          "append schedule for same tick deduplicates to one trigger");
  world.tick(); // 6 -> fires second distinct appended tick (+1)
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              15,
          "append schedule for distinct ticks triggers twice");

  d.run("schedule function test:inc 5t", src, ctx);
  require(d.run("schedule clear test:inc", src, ctx) == 1,
          "schedule clear should remove 1 entry");
  for (int i = 0; i < 6; ++i)
    world.tick();
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value ==
              15,
          "cleared schedule must not fire");

  // Java 26.1 ScheduleCommand.schedule (ScheduleCommand.java:107):
  // return value is Math.floorMod(tickTime, Integer.MAX_VALUE), so 2147483647 -> 0.
  world.setGameTime(2147483646LL);
  require(d.run("schedule function test:inc 1t", src, ctx) == 0,
          "schedule return value at triggerTick == INT_MAX wraps to 0 via floorMod");
  require(d.run("schedule function test:inc 2t", src, ctx) == 1,
          "schedule return value at triggerTick == INT_MAX + 1 wraps to 1 via floorMod");
  require(d.run("schedule clear test:inc", src, ctx) == 1,
          "clear floorMod test schedule");

  // Track 4-C P1: /spawnpoint sets respawnForced=true with yaw & pitch;
  // respawn anchor interaction resets yaw=0, pitch=0, respawnForced=false.
  {
    World nether(netherDimensionType(), 100000, "minecraft:the_nether");
    nether.loadChunk(0, 0);
    auto player = std::make_shared<ServerPlayer>(nether, Vec3{4.5, 65.0, 4.5},
                                                 "RespawnTester");
    nether.addEntity(player);
    Context nctx;
    nctx.world = &nether;
    nctx.scoreboard = &nether.scoreboard();
    Source nsrc = makeAdminSource(nether, player.get());
    require(d.run("spawnpoint RespawnTester 4 65 4 90 35", nsrc, nctx) == 1,
            "/spawnpoint with rotation succeeded");
    require(player->respawnPos == std::optional<Pos>{Pos{4, 65, 4}} &&
                player->respawnDimensionId == "minecraft:the_nether" &&
                std::abs(player->respawnYaw - 90.0f) < 1e-4f &&
                std::abs(player->respawnPitch - 35.0f) < 1e-4f &&
                player->respawnForced,
            "/spawnpoint records pos, dimension, yaw, pitch, and respawnForced=true");

    const Pos anchorPos{6, 65, 6};
    const BlockState chargedAnchor =
        Blocks::RESPAWN_ANCHOR.defaultState().with(PropertyKind::Charges, 2);
    nether.setBlock(anchorPos, chargedAnchor, 3);
    BlockUseContext useCtx;
    useCtx.sourceEntity = player.get();
    require(chargedAnchor.block().useWithoutItem(nether, anchorPos, chargedAnchor,
                                                 useCtx),
            "charged respawn anchor useWithoutItem succeeds in Nether");
    require(player->respawnPos == std::optional<Pos>{anchorPos} &&
                player->respawnDimensionId == "minecraft:the_nether" &&
                std::abs(player->respawnYaw - 0.0f) < 1e-4f &&
                std::abs(player->respawnPitch - 0.0f) < 1e-4f &&
                !player->respawnForced,
            "respawn anchor sets yaw=0, pitch=0, respawnForced=false without retaining prior pitch");
  }
}

void testTitleTellrawSpreadAndAdvancements(const Dispatcher &d) {
  World world;
  ensureFlatFloor(world, -2, 2, 63);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
  auto bob =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Bob");
  world.addEntity(alice);
  world.addEntity(bob);

  std::vector<TitleBroadcast> seenTitles;
  std::vector<SystemChatBroadcast> seenChats;
  world.observers().titleObserver = [&](const TitleBroadcast &t) {
    seenTitles.push_back(t);
  };
  world.observers().systemChatObserver = [&](const SystemChatBroadcast &m) {
    seenChats.push_back(m);
  };

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  Source src = makeAdminSource(world, alice.get());

  // /title & /tellraw
  require(d.run("title Alice times 5t 2s 10t", src, ctx) == 1, "title times");
  require(d.run("title Alice subtitle {\"text\":\"Sub\"}", src, ctx) == 1,
          "title subtitle");
  require(d.run("title Alice title {\"text\":\"Win\",\"color\":\"gold\"}", src,
                ctx) == 1,
          "title title");
  require(d.run("title Alice actionbar \"Go!\"", src, ctx) == 1,
          "title actionbar");
  require(d.run("title Alice clear", src, ctx) == 1, "title clear");
  require(d.run("title Alice reset", src, ctx) == 1, "title reset");
  require(seenTitles.size() == 6, "expected 6 title observer events");
  require(seenTitles[0].action == TitleAction::Times &&
              seenTitles[0].fadeIn == 5 && seenTitles[0].stay == 40 &&
              seenTitles[0].fadeOut == 10,
          "title times payload mismatch");
  require(seenTitles[2].action == TitleAction::Title &&
              seenTitles[2].component.isCompound(),
          "title component payload mismatch");

  require(d.run("tellraw @a {\"text\":\"Hi\",\"bold\":true}", src, ctx) == 2,
          "tellraw @a");
  require(seenChats.size() == 2 && seenChats[0].component.isCompound(),
          "tellraw observer events missing");

  // /advancement & @a[advancements=...]
  require(d.run("advancement grant Alice only minecraft:story/root", src,
                ctx) == 1,
          "advancement grant only");
  require(alice->advancements["minecraft:story/root"].done,
          "story/root should be done");
  require(d.run("advancement grant Alice from minecraft:story/mine_stone", src,
                ctx) > 1,
          "advancement grant from");
  // Sibling branches of smelt_iron must all survive growth of the BFS queue.
  for (const char *id : {"minecraft:story/iron_tools",
                         "minecraft:story/obtain_armor",
                         "minecraft:story/lava_bucket"})
    require(alice->advancements.at(id).done, "missing advancement branch");
  require(alice->advancements["minecraft:story/enter_the_end"].done,
          "from mine_stone must grant descendant enter_the_end");
  require(d.run("execute if entity @a[advancements={minecraft:story/root=true}]",
                src, ctx) == 1,
          "advancements selector filter");
  require(d.run("advancement revoke Alice until minecraft:story/mine_stone",
                src, ctx) == 2,
          "advancement revoke until mine_stone");
  require(!alice->advancements.contains("minecraft:story/root") &&
              !alice->advancements.contains("minecraft:story/mine_stone"),
          "revoked advancements should be cleared");
  require(d.run("advancement grant Bob everything", src, ctx) >= 10,
          "advancement grant everything");

  {
    auto registry = AdvancementRegistry::createBuiltinVanilla();
    PlayerAdvancements progress;
    auto online = ctx;
    online.advancementRegistry = &registry;
    online.playerAdvancements = [&](const ServerPlayer &p) {
      return &p == alice.get() ? &progress : nullptr;
    };
    constexpr auto id = "minecraft:husbandry/allay_deliver_item_to_player";
    TriggerContext event;
    event.entityType = "minecraft:allay";
    event.item = itemStack(Items::APPLE, 1);
    CriteriaTriggerEngine::dispatch(CriteriaTriggerId::ThrownItemPickedUpByPlayer,
                                    registry, progress, event);
    require(d.run("execute if entity @a[advancements={minecraft:husbandry/"
                  "allay_deliver_item_to_player=true}]", src, online) == 1,
            "selector reads live pickup progress");
    require(d.run("advancement revoke Alice only minecraft:husbandry/"
                  "allay_deliver_item_to_player", src, online) == 1 &&
                !progress.isDone(id),
            "revoke updates the same live advancement");
    require(d.run("advancement grant Alice only minecraft:husbandry/"
                  "allay_deliver_item_to_player allay_deliver_item_to_player",
                  src, online) == 1 && progress.isDone(id),
            "criterion grant updates live advancement");
    require(d.run("execute if entity @a[advancements={minecraft:husbandry/"
                  "allay_deliver_item_to_player={allay_deliver_item_to_player=true}}]",
                  src, online) == 1,
            "criterion selector matches the granted advancement");
  }

  // /spreadplayers (independent & team-grouped)
  std::vector<std::shared_ptr<Entity>> zombies;
  for (int i = 0; i < 4; ++i) {
    auto z = createEntityById(world, "minecraft:zombie", Vec3{0.5, 64.0, 0.5});
    world.addEntity(z);
    zombies.push_back(z);
  }
  require(d.run("spreadplayers 0 0 8 24 under 80 false @e[type=minecraft:zombie]",
                src, ctx) == 4,
          "spreadplayers 4 zombies");
  for (std::size_t i = 0; i < zombies.size(); ++i) {
    const Vec3 pi = zombies[i]->position;
    require(std::abs(pi.y - 64.0) < 0.01, "spreadplayers landing y must be 64");
    require(pi.x >= -25.0 && pi.x <= 25.0 && pi.z >= -25.0 && pi.z <= 25.0,
            "spreadplayers out of range");
    for (std::size_t j = i + 1; j < zombies.size(); ++j) {
      const Vec3 pj = zombies[j]->position;
      const double dist = std::hypot(pi.x - pj.x, pi.z - pj.z);
      require(dist >= 7.5, "spreadplayers min distance violated");
    }
  }

  require(d.run("team add duo", src, ctx) == 1, "team add duo");
  require(d.run("team join duo @a", src, ctx) == 2, "team join duo @a");
  require(d.run("spreadplayers 0 0 6 20 true @a", src, ctx) == 2,
          "spreadplayers respectTeams");
  require(std::abs(alice->position.x - bob->position.x) < 1e-6 &&
              std::abs(alice->position.z - bob->position.z) < 1e-6,
          "same-team players must share spreadplayers spot");
}

void testTrack5CP0Regressions(const Dispatcher &d) {
  auto hasErrorKey = [](const Source &s, std::string_view key) {
    for (const Message &m : s.messages) {
      if (m.failure && m.key == key)
        return true;
    }
    return false;
  };

  // 1. S5C-P0-3: Function max_command_sequence_length budget across commands & recursion
  {
    World world;
    world.loadChunk(0, 0);
    world.rules.maxCommandChainLength = 5;
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    ctx.gameRules = &world.rules;
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add seq dummy", src, ctx);

    std::vector<std::string> tenLines(10, "scoreboard players add #seq seq 1");
    world.registerFunction("test:ten", tenLines);
    d.run("function test:ten", src, ctx);
    const Score *seqScore = world.scoreboard().getPlayerScoreInfo("#seq", "seq");
    // 1 CallFunction + 4 ExecuteCommand = 5 budget total
    require(seqScore != nullptr && seqScore->value == 4,
            "S5C-P0-3: max_command_sequence_length=5 stops after 4 inner commands");

    world.rules.maxCommandChainLength = 6;
    world.registerFunction("test:rec", {"scoreboard players add #rec seq 1",
                                        "function test:rec"});
    d.run("function test:rec", src, ctx);
    const Score *recScore = world.scoreboard().getPlayerScoreInfo("#rec", "seq");
    require(recScore != nullptr && recScore->value > 0 && recScore->value <= 3,
            "S5C-P0-3: recursive function stops cleanly under shared budget");
  }

  // 2. S5C-P0-5: /execute store Java truncation toward zero & narrowing conversions
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add vals dummy", src, ctx);
    d.run("scoreboard players set #neg3 vals -3", src, ctx);
    d.run("scoreboard players set #neg1 vals -1", src, ctx);
    d.run("scoreboard players set #big vals 40000", src, ctx);
    d.run("scoreboard players set #b200 vals 200", src, ctx);
    d.run("data merge storage test:trunc {}", src, ctx);

    d.run("execute store result storage test:trunc i int 0.5 run scoreboard players get #neg3 vals",
          src, ctx);
    d.run("execute store result storage test:trunc b byte 0.5 run scoreboard players get #neg3 vals",
          src, ctx);
    d.run("execute store result storage test:trunc s short 0.5 run scoreboard players get #neg3 vals",
          src, ctx);
    d.run("execute store result storage test:trunc l long 0.5 run scoreboard players get #neg3 vals",
          src, ctx);
    d.run("execute store result storage test:trunc z int 0.5 run scoreboard players get #neg1 vals",
          src, ctx);
    d.run("execute store result storage test:trunc bn byte 1 run scoreboard players get #b200 vals",
          src, ctx);
    d.run("execute store result storage test:trunc sn short 1 run scoreboard players get #big vals",
          src, ctx);

    const nbt::Tag &st = world.commandStorage["test:trunc"];
    require(st.get("i") && st.get("i")->asNumber() == -1,
            "S5C-P0-5: (int)(-1.5) == -1 (truncation toward zero)");
    require(st.get("b") && st.get("b")->asNumber() == -1,
            "S5C-P0-5: (byte)(-1.5) == -1");
    require(st.get("s") && st.get("s")->asNumber() == -1,
            "S5C-P0-5: (short)(-1.5) == -1");
    require(st.get("l") && st.get("l")->asNumber() == -1,
            "S5C-P0-5: (long)(-1.5) == -1");
    require(st.get("z") && st.get("z")->asNumber() == 0,
            "S5C-P0-5: (int)(-0.5) == 0");
    require(st.get("bn") && st.get("bn")->asNumber() == -56,
            "S5C-P0-5: (byte)(200) wraps via int narrowing to -56");
    require(st.get("sn") && st.get("sn")->asNumber() == -25536,
            "S5C-P0-5: (short)(40000) wraps via int narrowing to -25536");
  }

  // 3. S5C-P0-6: /execute store (result|success) bossbar <id> (value|max)
  {
    World world;
    world.loadChunk(0, 0);
    std::vector<std::uint8_t> observedOps;
    world.observers().bossBarObserver = [&](const CustomBossBar &,
                                            std::uint8_t op) {
      observedOps.push_back(op);
    };
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add bb dummy", src, ctx);
    d.run("scoreboard players set #v bb 42", src, ctx);
    d.run("scoreboard players set #m bb 250", src, ctx);
    d.run("scoreboard players set #neg bb -5", src, ctx);
    require(d.run("bossbar add test:hp \"HP\"", src, ctx) == 1,
            "S5C-P0-6: create test:hp bossbar");
    require(observedOps.empty(),
            "B2-R6: bossbar add with empty players must NOT fire op=0 Add");

    observedOps.clear();
    require(d.run("execute store result bossbar test:hp value run scoreboard players get #v bb",
                  src, ctx) == 42,
            "S5C-P0-6: execute store result bossbar value");
    const CustomBossBar *bar = BossBarManager::forWorld(world).get("test:hp");
    require(bar != nullptr && bar->value == 42, "S5C-P0-6: bossbar value == 42");
    require(!observedOps.empty() && observedOps.back() == 2,
            "S5C-P0-6: bossBarObserver fired with UpdateProgress(2)");

    require(d.run("execute store result bossbar test:hp max run scoreboard players get #m bb",
                  src, ctx) == 250,
            "S5C-P0-6: execute store result bossbar max");
    require(bar->max == 250, "S5C-P0-6: bossbar max == 250");

    // S5C-P0-6 + F2-R4: /execute store bossbar max passes integer directly
    // without clamping to >= 1; CustomBossBar::progress() matches Java 26.1
    // CustomBossEvent (`Mth.clamp((float)value / max, 0.0F, 1.0F)`), with 0/0
    // guarded to 0.0f.
    d.run("execute store result bossbar test:hp max run scoreboard players get #neg bb",
          src, ctx);
    require(bar->max == -5 && bar->progress() == 0.0f,
            "S5C-P0-6: value=42, max=-5 -> negative ratio clamped to 0.0f");
    d.run("scoreboard players set #zero bb 0", src, ctx);
    d.run("execute store result bossbar test:hp max run scoreboard players get #zero bb",
          src, ctx);
    require(bar->max == 0 && bar->progress() == 1.0f,
            "F2-R4: value=42, max=0 -> +Inf clamped to 1.0f (full bar)");

    d.run("execute store success bossbar test:hp value run scoreboard players get #v bb",
          src, ctx);
    require(bar->value == 1 && bar->progress() == 1.0f,
            "F2-R4: value=1, max=0 -> full bar (1.0f)");

    d.run("execute store result bossbar test:hp value run scoreboard players get #zero bb",
          src, ctx);
    require(bar->value == 0 && bar->max == 0 && bar->progress() == 0.0f,
            "F2-R4: value=0, max=0 -> safe 0.0f (no NaN)");

    d.run("execute store result bossbar test:hp value run scoreboard players get #neg bb",
          src, ctx);
    require(bar->value == -5 && bar->max == 0 && bar->progress() == 0.0f,
            "F2-R4: value=-5, max=0 -> -Inf clamped to 0.0f");

    d.run("scoreboard players set #neg10 bb -10", src, ctx);
    d.run("execute store result bossbar test:hp max run scoreboard players get #neg10 bb",
          src, ctx);
    require(bar->value == -5 && bar->max == -10 &&
                std::fabs(bar->progress() - 0.5f) < 1e-6f,
            "F2-R4: value=-5, max=-10 -> 0.5f");

    require(d.run("execute store result bossbar test:missing value run scoreboard players get #v bb",
                  src, ctx) == 0,
            "S5C-P0-6: missing bossbar fails execute store cleanly");
    BossBarManager::clearWorld(world);
  }

  // 4. S5C-P0-7: /function explicit signed return vs command count
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add fn dummy", src, ctx);

    world.registerFunction("test:no_ret",
                           {"scoreboard players add #a fn 1",
                            "scoreboard players add #b fn 1"});
    world.registerFunction("test:ret_neg", {"return -5"});
    world.registerFunction("test:ret_neg2", {"return -3"});
    world.registerFunctionTag("test:neg_tag",
                              {"test:no_ret", "test:ret_neg", "test:ret_neg2"});

    d.run("execute if function test:no_ret run scoreboard players set #if_no_ret fn 1",
          src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#if_no_ret", "fn") == nullptr,
            "S5C-P0-7: void function must not pass execute if function");
    d.run("execute unless function test:no_ret run scoreboard players set #unless_no_ret fn 1",
          src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#unless_no_ret", "fn") !=
                nullptr &&
                world.scoreboard().getPlayerScoreInfo("#unless_no_ret", "fn")
                        ->value == 1,
            "S5C-P0-7: void function passes execute unless function");

    d.run("scoreboard players set #keep fn 77", src, ctx);
    d.run("execute store result score #keep fn run function test:no_ret", src,
          ctx);
    require(world.scoreboard().getPlayerScoreInfo("#keep", "fn")->value == 77,
            "S5C-P0-7: void function must not overwrite execute store result");
    d.run("execute store success score #keep fn run function test:no_ret", src,
          ctx);
    require(world.scoreboard().getPlayerScoreInfo("#keep", "fn")->value == 77,
            "S5C-P0-7: void function must not overwrite execute store success");

    src.messages.clear();
    src.hadFailure = false;
    require(d.run("function test:ret_neg", src, ctx) == -5 && !src.hadFailure,
            "S5C-P0-7: /return -5 preserved as signed -5 without unknown error");
    require(d.run("execute store result score #neg_out fn run function test:ret_neg",
                  src, ctx) == -5 &&
                world.scoreboard().getPlayerScoreInfo("#neg_out", "fn")->value ==
                    -5,
            "S5C-P0-7: execute store result receives -5");
    d.run("execute if function test:ret_neg run scoreboard players set #neg_if fn 1",
          src, ctx);
    require(world.scoreboard().getPlayerScoreInfo("#neg_if", "fn") != nullptr &&
                world.scoreboard().getPlayerScoreInfo("#neg_if", "fn")->value ==
                    1,
            "S5C-P0-7: negative return passes execute if function (-5 != 0)");

    require(d.run("execute store result score #tag_sum fn run function #test:neg_tag",
                  src, ctx) == -8 &&
                world.scoreboard().getPlayerScoreInfo("#tag_sum", "fn")->value ==
                    -8,
            "S5C-P0-7: function tag sums negative return values (-5 + -3 = -8)");

    // S5C-P0-8: Nested `/function` returning negative values (-5, -1) must be
    // counted in the caller's executed command count.
    world.registerFunction("test:ret_neg1", {"return -1"});
    world.registerFunction("test:call_neg_children",
                           {"function test:ret_neg", "function test:ret_neg1"});
    src.messages.clear();
    src.hadFailure = false;
    d.run("function test:call_neg_children", src, ctx);
    bool sawCount2 = false;
    for (const auto &m : src.messages) {
      if (!m.failure && m.key == "commands.function.success.single" &&
          !m.args.empty() && m.args[0] == "2") {
        sawCount2 = true;
      }
    }
    require(sawCount2,
            "S5C-P0-8: nested functions returning -5 and -1 are both counted in commandsRun");
  }

  // 5. S5C-P0-9 & B2-R5: Macro pre-parsing verbatim & function tag partial execution
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add mac dummy", src, ctx);

    world.registerFunction("test:macro_bad_second",
                           {"$scoreboard players set #side mac $(v)",
                            "$totally_invalid_cmd $(bad)"});
    src.messages.clear();
    src.hadFailure = false;
    const int res = d.run(
        "function test:macro_bad_second {v:123,bad:\"oops\"}", src, ctx);
    require(res == 0 && src.hadFailure &&
                hasErrorKey(src, "commands.function.error.parse"),
            "S5C-P0-9: invalid second macro line fails instantiation");
    require(world.scoreboard().getPlayerScoreInfo("#side", "mac") == nullptr,
            "S5C-P0-9: line 0 must NOT execute when line 1 fails pre-parse");

    // S5C-P0-9: Expanded macro lines starting with `/` or `#` MUST fail
    // pre-parse (MacroFunction.java:138-183) with zero side effects.
    world.registerFunction("test:macro_raw_cmd",
                           {"scoreboard players set #raw_side mac 1",
                            "$$(cmd)"});
    for (const char *badArg : {R"({cmd:"/say hi"})", R"({cmd:"#bad"})"}) {
      src.messages.clear();
      src.hadFailure = false;
      const int r = d.run(std::string("function test:macro_raw_cmd ") + badArg,
                          src, ctx);
      require(r == 0 && src.hadFailure &&
                  hasErrorKey(src, "commands.function.error.parse"),
              "S5C-P0-9: macro expansion starting with / or # fails pre-parse");
      require(world.scoreboard().getPlayerScoreInfo("#raw_side", "mac") ==
                  nullptr,
              "S5C-P0-9: failed / or # macro expansion produces zero side effects");
    }

    // B2-R5: In a function tag, a later bad macro function stops queuing
    // further members and reports error, while earlier valid queued functions
    // STILL execute (FunctionCommand.java:127-142).
    world.registerFunction("test:tag_good1",
                           {"$scoreboard players set #tag_g1 mac $(v)"});
    world.registerFunction("test:tag_bad2",
                           {"$scoreboard players set #tag_b2 mac $(v)",
                            "$not_a_command $(v)"});
    world.registerFunction("test:tag_good3",
                           {"$scoreboard players set #tag_g3 mac $(v)"});
    world.registerFunctionTag("test:macro_partial_tag",
                              {"test:tag_good1", "test:tag_bad2",
                               "test:tag_good3"});
    src.messages.clear();
    src.hadFailure = false;
    const int tagRes =
        d.run("function #test:macro_partial_tag {v:42}", src, ctx);
    require(tagRes == 0 && src.hadFailure &&
                hasErrorKey(src, "commands.function.error.parse"),
            "B2-R5: bad later macro in function tag reports parse error");
    require(world.scoreboard().getPlayerScoreInfo("#tag_g1", "mac") !=
                    nullptr &&
                world.scoreboard().getPlayerScoreInfo("#tag_g1", "mac")->value ==
                    42,
            "B2-R5: earlier valid function in tag STILL executes");
    require(world.scoreboard().getPlayerScoreInfo("#tag_b2", "mac") == nullptr,
            "B2-R5: failing macro function itself executes 0 lines atomically");
    require(world.scoreboard().getPlayerScoreInfo("#tag_g3", "mac") == nullptr,
            "B2-R5: functions queued after failing member do NOT execute");
  }

  // 6. S5C-P0-10: /msg (/tell, /w) selector permission guard
  {
    World world;
    world.loadChunk(0, 0);
    auto alice =
        std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
    auto bob =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "Bob");
    world.addEntity(alice);
    world.addEntity(bob);
    Context ctx;
    ctx.world = &world;

    Source lowSrc = makeAdminSource(world, alice.get());
    lowSrc.permissionLevel = 0;
    for (const char *cmd : {"msg @a hi", "tell @a hi", "w @p hi"}) {
      lowSrc.messages.clear();
      lowSrc.hadFailure = false;
      const int r = d.run(cmd, lowSrc, ctx);
      require(r <= 0 && (r < 0 || lowSrc.hadFailure),
              "S5C-P0-10: perm 0 cannot use selector in /msg, /tell, /w");
    }
    lowSrc.messages.clear();
    lowSrc.hadFailure = false;
    require(d.run("msg Bob hi", lowSrc, ctx) == 1 && !lowSrc.hadFailure,
            "S5C-P0-10: perm 0 can still /msg literal username");

    Source opSrc = makeAdminSource(world, alice.get());
    opSrc.permissionLevel = 2;
    require(d.run("msg @a hi", opSrc, ctx) == 2 && !opSrc.hadFailure,
            "S5C-P0-10: perm 2 can use selector in /msg");
  }

  // 7. S5C-P0-17: /data modify multi-match source, merge target validation, affected count
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    Source src = makeAdminSource(world);

    d.run("data merge storage test:dm {srcList:[10,20,30],patches:[{a:1,b:2},{b:9,c:3}],targets:[{x:1},{x:2}],mixed:[{a:1},42],nums:[1,2,3]}",
          src, ctx);
    require(d.run("data modify storage test:dm out set from storage test:dm srcList[]",
                  src, ctx) == 1,
            "S5C-P0-17: set from multi-match source succeeds");
    require(d.run("data get storage test:dm out", src, ctx) == 30,
            "S5C-P0-17: set from multi-match uses last tag (Iterables.getLast)");

    require(d.run("data modify storage test:dm targets[] merge from storage test:dm patches[]",
                  src, ctx) == 2,
            "S5C-P0-17: merge returns actual modified target count (2)");
    require(d.run("data get storage test:dm targets[0].b", src, ctx) == 9 &&
                d.run("data get storage test:dm targets[1].c", src, ctx) == 3,
            "S5C-P0-17: combined source compounds merged in order into all targets");

    src.messages.clear();
    src.hadFailure = false;
    require(d.run("data modify storage test:dm mixed[] merge value {k:1}", src,
                  ctx) == 0 &&
                src.hadFailure &&
                hasErrorKey(src, "commands.data.modify.expected_object"),
            "S5C-P0-17: merge rejects non-compound target with expected_object");
    require(d.run("execute if data storage test:dm mixed[0].k", src, ctx) == 0,
            "S5C-P0-17: failed merge must not partially mutate earlier targets");

    require(d.run("data modify storage test:dm nums[] set value 7", src, ctx) ==
                3,
            "S5C-P0-17: set on 3-element list returns affected count 3");
  }

  // 8 & 9. S5C-P0-19 & S5C-P0-20: Server-wide BossBar across dimensions + UUID persistence & online viewer tracking
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = DimensionStem{"minecraft:overworld", "minecraft:overworld",
                                  overworldDimensionType()};
    owLevel->world = std::make_unique<World>(overworldDimensionType(), 100000,
                                             "minecraft:overworld");
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = DimensionStem{
        "minecraft:the_nether", "minecraft:the_nether", netherDimensionType()};
    netherLevel->world = std::make_unique<World>(netherDimensionType(), 100000,
                                                 "minecraft:the_nether");
    netherLevel->world->loadChunk(0, 0);

    World *owPtr = owLevel->world.get();
    World *netherPtr = netherLevel->world.get();
    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    auto alice =
        std::make_shared<ServerPlayer>(*owPtr, Vec3{1.0, 64.0, 1.0}, "Alice");
    auto bob =
        std::make_shared<ServerPlayer>(*netherPtr, Vec3{2.0, 64.0, 2.0}, "Bob");
    owPtr->addEntity(alice);
    netherPtr->addEntity(bob);
    const std::string aliceUuid = formatBossBarUuid(alice->uuid);
    const std::string bobUuid = formatBossBarUuid(bob->uuid);
    require(aliceUuid != bobUuid, "test players have distinct UUIDs");

    Context ctx;
    ctx.worlds = &worlds;
    ctx.world = owPtr;
    Source owSrc = makeAdminSource(*owPtr, alice.get());
    Source netherSrc = makeAdminSource(*netherPtr, bob.get());

    std::vector<std::uint8_t> owBossOps;
    std::vector<std::uint8_t> netherBossOps;
    owPtr->observers().bossBarObserver = [&](const CustomBossBar &,
                                             std::uint8_t op) {
      owBossOps.push_back(op);
    };
    netherPtr->observers().bossBarObserver = [&](const CustomBossBar &,
                                                 std::uint8_t op) {
      netherBossOps.push_back(op);
    };

    require(d.run("bossbar add test:global \"Global Boss\"", owSrc, ctx) == 1,
            "S5C-P0-19: add bossbar in overworld");
    require(owBossOps.empty() && netherBossOps.empty(),
            "B2-R6: bossbar add does not fire op=0 while players is empty");
    require(d.run("bossbar list", netherSrc, ctx) == 1,
            "S5C-P0-19: bossbar visible from nether");
    require(d.run("bossbar set test:global value 33", netherSrc, ctx) == 33,
            "S5C-P0-19: mutate bossbar from nether");
    require(d.run("bossbar get test:global value", owSrc, ctx) == 33,
            "S5C-P0-19: overworld observes nether bossbar update");

    owBossOps.clear();
    netherBossOps.clear();
    require(d.run("bossbar set test:global players @a", owSrc, ctx) == 2,
            "S5C-P0-20: set players across dimensions");
    require(owBossOps.size() == 1 &&
                owBossOps[0] == BossBarManager::kOpSyncPlayers &&
                netherBossOps.size() == 1 &&
                netherBossOps[0] == BossBarManager::kOpSyncPlayers,
            "B2-R6: bossbar set players notifies each unique observer once with op=6");
    const CustomBossBar *globalBar =
        BossBarManager::forWorld(*owPtr).get("test:global");
    require(globalBar != nullptr && globalBar->players.contains(aliceUuid) &&
                globalBar->players.contains(bobUuid) &&
                !globalBar->players.contains("Alice"),
            "S5C-P0-20: bossbar stores canonical UUIDs, not usernames");
    require(d.run("bossbar get test:global players", owSrc, ctx) == 2,
            "S5C-P0-20: both online players reported");

    // Persist & reload custom_boss_events.dat via WorldUpgrader
    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / "tuff-s5c-p0-20-bossbar-test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    const storage::WorldLayout layout(tmpDir, storage::LayoutKind::Modern26_1);
    require(storage::saveCustomBossEventsSavedData(
                layout, BossBarManager::forWorld(*owPtr)),
            "S5C-P0-20: saveCustomBossEventsSavedData writes file");
    BossBarManager::forWorld(*owPtr).clear();
    require(storage::loadCustomBossEventsSavedData(
                layout, BossBarManager::forWorld(*owPtr)),
            "S5C-P0-20: loadCustomBossEventsSavedData reloads file");
    const CustomBossBar *reloadedBar =
        BossBarManager::forWorld(*owPtr).get("test:global");
    require(reloadedBar != nullptr &&
                reloadedBar->players.contains(aliceUuid) &&
                reloadedBar->players.contains(bobUuid),
            "S5C-P0-20: persisted player UUIDs survive save/reload");

    // Simulate Bob disconnecting: get players reports only online Alice (1),
    // while Bob's UUID remains persisted until reconnected.
    bob->discard();
    require(d.run("bossbar get test:global players", owSrc, ctx) == 1,
            "S5C-P0-20: disconnected player excluded from get players");
    require(reloadedBar->players.contains(bobUuid),
            "S5C-P0-20: disconnected player's UUID remains persisted");

    auto bobReconnect = std::make_shared<ServerPlayer>(
        *netherPtr, Vec3{2.0, 64.0, 2.0}, "Bob");
    bobReconnect->uuid = bob->uuid;
    netherPtr->addEntity(bobReconnect);
    require(d.run("bossbar get test:global players", owSrc, ctx) == 2,
            "S5C-P0-20: reconnected player with same UUID reported again");
    std::filesystem::remove_all(tmpDir, ec);
  }

  // 10. S5C-P0-21: /scoreboard players set/add/remove/operation reject read-only objectives
  {
    World world;
    world.loadChunk(0, 0);
    Context ctx;
    ctx.world = &world;
    ctx.scoreboard = &world.scoreboard();
    Source src = makeAdminSource(world);
    d.run("scoreboard objectives add hp health", src, ctx);
    d.run("scoreboard objectives add pts dummy", src, ctx);
    d.run("scoreboard players set Alice pts 10", src, ctx);

    for (const char *cmd : {"scoreboard players set Alice hp 20",
                            "scoreboard players add Alice hp 5",
                            "scoreboard players remove Alice hp 2",
                            "scoreboard players operation Alice hp = Alice pts",
                            "scoreboard players operation Alice pts >< Alice hp"}) {
      src.messages.clear();
      src.hadFailure = false;
      require(d.run(cmd, src, ctx) == 0 && src.hadFailure &&
                  hasErrorKey(src, "arguments.objective.readonly"),
              "S5C-P0-21: read-only objective mutation rejected with arguments.objective.readonly");
    }
    require(world.scoreboard().getPlayerScoreInfo("Alice", "hp") == nullptr,
            "S5C-P0-21: rejected mutations must not create read-only score");

    // Reading from a read-only source into a writable target is allowed.
    world.scoreboard().setScore("Alice", "hp", 18);
    src.messages.clear();
    src.hadFailure = false;
    require(d.run("scoreboard players operation Alice pts = Alice hp", src,
                  ctx) == 18 &&
                !src.hadFailure &&
                world.scoreboard().getPlayerScoreInfo("Alice", "pts")->value ==
                    18,
            "S5C-P0-21: non-swap read from read-only source into dummy succeeds");

    // B2-R1 + S5C-P0-21: Verify all 6 Java ObjectiveCriteria read-only criteria
    // (health, food, air, armor, xp, level) are rejected, while deathCount,
    // playerKillCount, totalKillCount, teamkill.*, killedByTeam.*, and stat
    // criteria are WRITABLE (ObjectiveCriteria.java:25-35,76-95).
    for (const char *roCrit : {"food", "air", "armor", "xp", "level"}) {
      const std::string objName = std::string("ro_") + roCrit;
      require(d.run("scoreboard objectives add " + objName + " " + roCrit, src,
                    ctx) > 0,
              "B2-R1: add read-only objective");
      src.messages.clear();
      src.hadFailure = false;
      require(d.run("scoreboard players set Alice " + objName + " 5", src,
                    ctx) == 0 &&
                  src.hadFailure &&
                  hasErrorKey(src, "arguments.objective.readonly"),
              "B2-R1: read-only criteria rejected by scoreboard players set");
    }
    const std::pair<const char *, const char *> writableCriteria[] = {
        {"deaths", "deathCount"},
        {"pkills", "playerKillCount"},
        {"tkills", "totalKillCount"},
        {"teamk", "teamkill.red"},
        {"kbt", "killedByTeam.blue"},
        {"stat_jump", "minecraft.custom:minecraft.jump"},
    };
    for (const auto &[objName, crit] : writableCriteria) {
      require(d.run(std::string("scoreboard objectives add ") + objName + " " +
                        crit,
                    src, ctx) > 0,
              "B2-R1: add writable criteria objective");
      src.messages.clear();
      src.hadFailure = false;
      require(d.run(std::string("scoreboard players set Alice ") + objName +
                        " 7",
                    src, ctx) == 7 &&
                  !src.hadFailure &&
                  world.scoreboard().getPlayerScoreInfo("Alice", objName) !=
                      nullptr &&
                  world.scoreboard()
                          .getPlayerScoreInfo("Alice", objName)
                          ->value == 7,
              "B2-R1: death/kill/teamkill/stat objective criteria are writable");
    }
  }

  // 11. S5C-P0-22 & S5C-P0-23: Scoreboard Locked load default & styled NumberFormat flat layout
  {
    // P0-22: missing Locked field defaults to false (even on trigger objective!)
    nbt::Tag rawData = nbt::Tag::makeCompound();
    {
      nbt::Tag obj = nbt::Tag::makeCompound();
      obj.put("Name", nbt::Tag::makeString("my_trig"));
      obj.put("CriteriaName", nbt::Tag::makeString("trigger"));
      obj.put("DisplayName", nbt::Tag::makeString("MyTrig"));
      obj.put("RenderType", nbt::Tag::makeString("integer"));
      rawData.put("Objectives", nbt::Tag::makeList(10, {obj}));

      nbt::Tag scUnlocked = nbt::Tag::makeCompound();
      scUnlocked.put("Name", nbt::Tag::makeString("Alice"));
      scUnlocked.put("Objective", nbt::Tag::makeString("my_trig"));
      scUnlocked.put("Score", nbt::Tag::makeInt(7));

      nbt::Tag scLocked = nbt::Tag::makeCompound();
      scLocked.put("Name", nbt::Tag::makeString("Bob"));
      scLocked.put("Objective", nbt::Tag::makeString("my_trig"));
      scLocked.put("Score", nbt::Tag::makeInt(3));
      scLocked.put("Locked", nbt::Tag::makeByte(1));

      rawData.put("PlayerScores", nbt::Tag::makeList(10, {scUnlocked, scLocked}));
    }
    Scoreboard sb;
    sb.loadNbt(rawData);
    const Score *aliceSc = sb.getPlayerScoreInfo("Alice", "my_trig");
    const Score *bobSc = sb.getPlayerScoreInfo("Bob", "my_trig");
    require(aliceSc != nullptr && aliceSc->value == 7 && !aliceSc->locked,
            "S5C-P0-22: missing Locked field in PlayerScores defaults to false");
    require(bobSc != nullptr && bobSc->value == 3 && bobSc->locked,
            "S5C-P0-22: explicit Locked:1b stays locked");

    // P0-23: styled NumberFormat encodes flat alongside type, decodes flat & legacy nested
    nbt::Tag styleTag = nbt::Tag::makeCompound();
    styleTag.put("color", nbt::Tag::makeString("gold"));
    styleTag.put("bold", nbt::Tag::makeByte(1));
    ScoreNumberFormat styledFmt{ScoreNumberFormat::Kind::Styled, styleTag};
    Objective *obj = sb.addObjective("styled_obj", "dummy", "Styled",
                                     ScoreRenderType::Integer, false, styledFmt);
    require(obj != nullptr, "add styled_obj");
    Score *s = sb.setScore("Alice", "styled_obj", 42);
    s->numberFormat = styledFmt;

    const nbt::Tag saved = sb.saveNbt();
    const nbt::Tag *savedObjs = saved.get("Objectives");
    require(savedObjs && savedObjs->isList(), "saved Objectives list");
    bool checkedFlat = false;
    for (const nbt::Tag &entry : savedObjs->asList()) {
      if (entry.get("Name") && entry.get("Name")->asStringView() == "styled_obj") {
        const nbt::Tag *fmt = entry.get("format");
        require(fmt && fmt->isCompound(), "styled_obj format present");
        require(fmt->get("type") &&
                    fmt->get("type")->asStringView() == "minecraft:styled",
                "S5C-P0-23: format type is minecraft:styled");
        require(fmt->get("color") && fmt->get("color")->asStringView() == "gold",
                "S5C-P0-23: color written flat in format compound");
        require(fmt->get("bold") && fmt->get("bold")->asNumber() == 1,
                "S5C-P0-23: bold written flat in format compound");
        require(fmt->get("style") == nullptr,
                "S5C-P0-23: must NOT wrap style fields under nested 'style' key");
        checkedFlat = true;
      }
    }
    require(checkedFlat, "S5C-P0-23: verified flat styled format");

    Scoreboard reloaded;
    reloaded.loadNbt(saved);
    const Objective *reObj = reloaded.getObjective("styled_obj");
    require(reObj != nullptr &&
                reObj->numberFormat.kind == ScoreNumberFormat::Kind::Styled &&
                reObj->numberFormat.payload.get("color") &&
                reObj->numberFormat.payload.get("color")->asStringView() ==
                    "gold" &&
                reObj->numberFormat.payload.get("bold") &&
                reObj->numberFormat.payload.get("bold")->asNumber() == 1,
            "S5C-P0-23: flat styled format round-trips cleanly");

    // Legacy nested "style" fallback compatibility
    nbt::Tag legacyData = nbt::Tag::makeCompound();
    nbt::Tag legacyObj = nbt::Tag::makeCompound();
    legacyObj.put("Name", nbt::Tag::makeString("legacy_styled"));
    legacyObj.put("CriteriaName", nbt::Tag::makeString("dummy"));
    nbt::Tag legacyFmt = nbt::Tag::makeCompound();
    legacyFmt.put("type", nbt::Tag::makeString("minecraft:styled"));
    nbt::Tag legacyInner = nbt::Tag::makeCompound();
    legacyInner.put("color", nbt::Tag::makeString("aqua"));
    legacyInner.put("italic", nbt::Tag::makeByte(1));
    legacyFmt.put("style", std::move(legacyInner));
    legacyObj.put("format", std::move(legacyFmt));
    legacyData.put("Objectives", nbt::Tag::makeList(10, {legacyObj}));
    Scoreboard legacySb;
    legacySb.loadNbt(legacyData);
    const Objective *legObj = legacySb.getObjective("legacy_styled");
    require(legObj != nullptr &&
                legObj->numberFormat.kind == ScoreNumberFormat::Kind::Styled &&
                legObj->numberFormat.payload.get("color") &&
                legObj->numberFormat.payload.get("color")->asStringView() ==
                    "aqua" &&
                legObj->numberFormat.payload.get("italic") &&
                legObj->numberFormat.payload.get("italic")->asNumber() == 1,
            "S5C-P0-23: legacy nested 'style' format still decodes cleanly");
  }
}

#ifdef TUFF_HAVE_PROTOCOL
void testProtocolSessionSyncAndPackets(const std::filesystem::path &protocolDir) {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(0, 1);
  World netherWorld(netherDimensionType(), 100000, "minecraft:the_nether");
  netherWorld.loadChunk(0, 0);
  DimensionStem netherStem{"minecraft:the_nether", "minecraft:the_nether",
                           netherDimensionType()};

  net::ProtocolData data(protocolDir);
  net::ServerOptions opts;
  opts.spawn = {8.5, 65.0, 8.5};
  opts.chunks = {{0, 0}, {1, 0}, {0, 1}};
  opts.viewDistance = 1;
  opts.spawnPlayerEntity = true;
  opts.commandPermissionLevel = 2;

  net::Session session(world, data, opts);
  // Handshake -> Login -> Configuration -> Play.
  auto pushPacket = [&](int id, const net::Writer &w) {
    session.receive(net::frame(id, w.data));
  };

  {
    net::Writer hs;
    hs.varInt(775);
    hs.string("127.0.0.1");
    hs.i16(25565);
    hs.varInt(2); // login
    pushPacket(0, hs);
  }
  {
    net::Writer login;
    login.string("ProtoPlayer");
    net::Uuid u = net::offlineUuid("ProtoPlayer");
    login.raw(u);
    pushPacket(data.packet("login", "serverbound", "hello"), login);
  }
  pushPacket(data.packet("login", "serverbound", "login_acknowledged"), {});
  {
    net::Writer kp;
    kp.varInt(0);
    pushPacket(data.packet("configuration", "serverbound", "select_known_packs"),
               kp);
  }
  pushPacket(data.packet("configuration", "serverbound", "finish_configuration"),
             {});
  require(session.phase() == net::Phase::Play, "session must reach Play phase");
  auto sp = session.playerEntity();
  require(sp != nullptr, "ServerPlayer must be attached");
  (void)session.takeOutput(); // drain join packets

  Dispatcher d;
  registerVanillaCommands(d);
  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  Source src = makeAdminSource(world, sp.get());

  // Set slot 20 on ServerPlayer via /item -> must sync Session::inventory()[20] & packet
  require(d.run("item replace entity ProtoPlayer inventory.11 with minecraft:emerald 6",
                src, ctx) == 1,
          "/item entity inventory.11 failed");
  require(session.inventory()[20].is(itemByName("minecraft:emerald")) &&
              session.inventory()[20].count == 6,
          "Session::inventory()[20] not synced from ServerPlayer");

  // Run /clear via ServerPlayer -> must wipe Session::inventory_ hotbar + slot 20
  require(d.run("clear ProtoPlayer", src, ctx) > 0, "/clear via session failed");
  for (int i = 0; i < 41; ++i)
    require(session.inventory()[i].empty(), "Session inventory must be cleared");
  const auto out = session.takeOutput();
  bool sawInvPacket = false;
  for (net::Bytes pkt : out) {
    if (auto body = net::popFrame(pkt)) {
      net::Reader r(*body);
      if (r.varInt() == data.playClientbound.setPlayerInventory)
        sawInvPacket = true;
    }
  }
  require(sawInvPacket, "expected set_player_inventory sync packets");

  // Wire command observers for title + tellraw packet checks
  world.observers().titleObserver = [&](const TitleBroadcast &t) {
    if (t.targetEntityId == sp->id)
      session.sendTitle(t);
  };
  world.observers().systemChatObserver = [&](const SystemChatBroadcast &m) {
    if (m.targetEntityId == sp->id)
      session.sendSystemComponent(m.component, m.overlay);
  };
  require(d.run("title ProtoPlayer title \"Hello\"", src, ctx) == 1,
          "protocol /title title");
  require(d.run("tellraw ProtoPlayer {\"text\":\"Ping\"}", src, ctx) == 1,
          "protocol /tellraw");
  const auto msgPkts = session.takeOutput();
  bool sawTitle = false, sawChat = false;
  for (net::Bytes pkt : msgPkts) {
    if (auto body = net::popFrame(pkt)) {
      net::Reader r(*body);
      const int pid = r.varInt();
      if (pid == data.packet("play", "clientbound", "set_title_text"))
        sawTitle = true;
      if (pid == data.playClientbound.systemChat)
        sawChat = true;
    }
  }
  require(sawTitle && sawChat, "missing title/tellraw protocol packets");

  // Full command tree wire encoding validation
  const net::Bytes treeBytes = net::encodeCommandTree(d.root());
  require(!treeBytes.empty(), "encodeCommandTree must produce non-empty bytes");

  // S4C-P1-5: Spectator (noPhysics) crosses world border without network clamp/teleport,
  // while non-spectator movement across border is clamped back inside.
  {
    auto ackTeleport = [&](int tpId) {
      net::Writer ack;
      ack.varInt(tpId);
      pushPacket(data.packet("play", "serverbound", "accept_teleportation"), ack);
    };
    auto sendMovePos = [&](double x, double y, double z) {
      net::Writer mv;
      mv.f64(x);
      mv.f64(y);
      mv.f64(z);
      mv.u8(0);
      pushPacket(data.packet("play", "serverbound", "move_player_pos"), mv);
    };
    ackTeleport(1); // confirm initial join teleport
    world.worldBorder().setCenter(8.5, 8.5);
    world.worldBorder().setSize(10.0); // [3.5, 13.5]

    session.setGameMode(0);
    (void)session.takeOutput();
    sendMovePos(20.0, 65.0, 8.5);
    require(sp->position.x <= 13.51,
            "non-spectator crossing border is clamped inside border");
    const auto clampedOut = session.takeOutput();
    bool sawTeleportClamp = false;
    for (net::Bytes pkt : clampedOut) {
      if (auto body = net::popFrame(pkt)) {
        net::Reader r(*body);
        if (r.varInt() == data.playClientbound.playerPosition)
          sawTeleportClamp = true;
      }
    }
    require(sawTeleportClamp,
            "non-spectator border clamp emits player_position teleport");
    ackTeleport(2);

    session.setGameMode(3); // spectator -> noPhysics = true
    (void)session.takeOutput();
    sendMovePos(20.0, 65.0, 8.5);
    require(std::abs(sp->position.x - 20.0) < 1e-6,
            "spectator (noPhysics) can cross world border without clamping");
    const auto specOut = session.takeOutput();
    bool sawSpecTeleport = false;
    for (net::Bytes pkt : specOut) {
      if (auto body = net::popFrame(pkt)) {
        net::Reader r(*body);
        if (r.varInt() == data.playClientbound.playerPosition)
          sawSpecTeleport = true;
      }
    }
    require(!sawSpecTeleport,
            "spectator crossing world border emits no clamp teleport");
    world.worldBorder().setSize(59999968.0);
    session.setGameMode(0);
    (void)session.takeOutput();
  }

  // Track 4-C P1: Session::performRespawn forced-spawn, bed facing/pitch=0,
  // and world-spawn fallback dimension + yaw/pitch.
  {
    auto sendPerformRespawn = [&]() {
      net::Writer cc;
      cc.varInt(0);
      pushPacket(data.packet("play", "serverbound", "client_command"), cc);
    };
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.setBlock(Pos{x, 64, z}, Blocks::STONE.defaultState(), 0);

    // 1) Forced /spawnpoint respawns in open 2-block space with saved yaw & pitch
    //    even with no bed/anchor block present.
    require(d.run("spawnpoint ProtoPlayer 6 65 6 45 20", src, ctx) == 1,
            "/spawnpoint for forced respawn test");
    sp->setHealth(0.0f);
    sendPerformRespawn();
    require(sp->isAlive() &&
                std::abs(sp->position.x - 6.5) < 1e-4 &&
                std::abs(sp->position.y - 65.1) < 1e-4 &&
                std::abs(sp->position.z - 6.5) < 1e-4 &&
                std::abs(sp->yaw - 45.0f) < 1e-4f &&
                std::abs(sp->pitch - 20.0f) < 1e-4f,
            "forced /spawnpoint respawns at saved pos/yaw/pitch without bed/anchor");

    // 2) Bed respawn faces the bed with pitch = 0.0f (ignoring saved non-zero pitch).
    const Pos bedPos{10, 65, 10};
    const BlockState bedHead = Blocks::RED_BED.defaultState()
                                   .with("facing", "north")
                                   .with("part", "head");
    const BlockState bedFoot = Blocks::RED_BED.defaultState()
                                   .with("facing", "north")
                                   .with("part", "foot");
    world.setBlock(bedPos, bedHead, 0);
    world.setBlock(Pos{10, 65, 11}, bedFoot, 0);
    sp->respawnPos = bedPos;
    sp->respawnDimensionId = "minecraft:overworld";
    sp->respawnYaw = 123.0f;
    sp->respawnPitch = 40.0f;
    sp->respawnForced = false;
    sp->setHealth(0.0f);
    sendPerformRespawn();
    require(sp->isAlive() && std::abs(sp->pitch - 0.0f) < 1e-4f,
            "bed respawn resets pitch to 0.0f");
    {
      const Vec3 lookDir{10.5 - sp->position.x, 0.0, 10.5 - sp->position.z};
      double expectedYaw = std::atan2(lookDir.z, lookDir.x) *
                               (180.0 / 3.14159265358979323846) -
                           90.0;
      while (expectedYaw >= 180.0)
        expectedYaw -= 360.0;
      while (expectedYaw < -180.0)
        expectedYaw += 360.0;
      require(std::abs(sp->yaw - static_cast<float>(expectedYaw)) < 1e-2f,
              "bed respawn yaw faces the bed block");
    }

    // 3) Fallback world spawn resolves worldSpawnDimension and applies worldSpawnYaw/Pitch.
    netherWorld.setWorldSpawn(Pos{4, 70, 5});
    netherWorld.setWorldSpawnDimension("minecraft:the_nether");
    netherWorld.setWorldSpawnRotation(135.0f, -15.0f);
    world.setWorldSpawnDimension("minecraft:the_nether");
    session.setRespawnDimensionResolver(
        [&](std::string_view dimId)
            -> std::optional<net::Session::RespawnDimensionTarget> {
          if (dimId == "minecraft:the_nether") {
            return net::Session::RespawnDimensionTarget{&netherWorld,
                                                        &netherStem, {}};
          }
          return std::nullopt;
        });
    sp->respawnPos.reset();
    sp->respawnForced = false;
    sp->setHealth(0.0f);
    sendPerformRespawn();
    require(session.currentDimensionId() == "minecraft:the_nether" &&
                std::abs(sp->position.x - 4.5) < 1e-4 &&
                std::abs(sp->position.y - 70.0) < 1e-4 &&
                std::abs(sp->position.z - 5.5) < 1e-4 &&
                std::abs(sp->yaw - 135.0f) < 1e-4f &&
                std::abs(sp->pitch - (-15.0f)) < 1e-4f,
            "fallback world respawn resolves worldSpawnDimension and applies worldSpawnYaw/Pitch");
    session.setRespawnDimensionResolver({});
  }
}
#endif

void testTrack5CP1AndP2Regressions(Dispatcher &d) {
  auto hasMsgKey = [](const Source &s, std::string_view key) {
    for (const auto &m : s.messages) {
      if (m.key == key)
        return true;
    }
    return false;
  };
  auto findMsg = [](const Source &s, std::string_view key) -> const Message * {
    for (const auto &m : s.messages) {
      if (m.key == key)
        return &m;
    }
    return nullptr;
  };

  World world;
  world.loadChunk(0, 0);
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Alice");
  auto bob =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 0.5}, "Bob");
  world.addEntity(alice);
  world.addEntity(bob);

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  ctx.gameRules = &world.rules;
  ctx.dispatcher = &d;

  Source src = makeAdminSource(world, alice.get());

  // S5C-P1-1: terminal /execute if data returns actual match count; intermediate acts as boolean gate
  {
    require(d.run("data merge storage test:cnt {items:[{id:1},{id:2},{id:3}]}",
                  src, ctx) == 1,
            "S5C-P1-1: seed storage list");
    src.messages.clear();
    require(d.run("execute if data storage test:cnt items[]", src, ctx) == 3,
            "S5C-P1-1: terminal if data returns match count 3");
    const Message *passMsg = findMsg(src, "commands.execute.conditional.pass_count");
    require(passMsg && passMsg->args.size() == 1 && passMsg->args[0] == "3",
            "S5C-P1-1: terminal if data emits pass_count=3");

    src.messages.clear();
    require(d.run("execute unless data storage test:cnt items[]", src, ctx) == 0,
            "S5C-P1-1: terminal unless data fails when count == 3");
    const Message *failMsg = findMsg(src, "commands.execute.conditional.fail_count");
    require(failMsg && failMsg->args.size() == 1 && failMsg->args[0] == "3",
            "S5C-P1-1: terminal unless data emits fail_count=3");

    require(d.run("scoreboard objectives add cnt_obj dummy", src, ctx) == 1,
            "S5C-P1-1: add dummy objective");
    require(d.run("scoreboard players set Gate cnt_obj 0", src, ctx) == 0,
            "S5C-P1-1: init Gate score");
    require(d.run("execute if data storage test:cnt items[] run scoreboard players add Gate cnt_obj 1",
                  src, ctx) == 1,
            "S5C-P1-1: intermediate if data ... run executes once");
    require(d.run("scoreboard players get Gate cnt_obj", src, ctx) == 1,
            "S5C-P1-1: intermediate if data acts as boolean gate (not 3x)");
  }

  // S5C-P1-4: /scoreboard players operation /= and %= with 0 fails with div0 while preserving prior edits
  {
    auto e1 = createMob("minecraft:pig");
    e1->setPos({0.5, 64.0, 1.5});
    e1->commandTags.insert("div_src");
    auto e2 = createMob("minecraft:pig");
    e2->setPos({0.5, 64.0, 2.5});
    e2->commandTags.insert("div_src");
    world.addEntity(e1);
    world.addEntity(e2);

    require(d.run("scoreboard objectives add div_obj dummy", src, ctx) >= 1,
            "S5C-P1-4: add objective");
    require(d.run("scoreboard players set Numer div_obj 20", src, ctx) == 20,
            "S5C-P1-4: set Numer=20");
    require(d.run("scoreboard players set @e[tag=div_src,sort=nearest,limit=1] div_obj 2",
                  src, ctx) == 2,
            "S5C-P1-4: set first divisor=2");
    require(d.run("scoreboard players set @e[tag=div_src,sort=furthest,limit=1] div_obj 0",
                  src, ctx) == 0,
            "S5C-P1-4: set second divisor=0");

    src.messages.clear();
    require(d.run("scoreboard players operation Numer div_obj /= @e[tag=div_src,sort=nearest] div_obj",
                  src, ctx) == 0 &&
                hasMsgKey(src, "arguments.operation.div0"),
            "S5C-P1-4: /= by 0 fails with arguments.operation.div0");
    require(d.run("scoreboard players get Numer div_obj", src, ctx) == 10,
            "S5C-P1-4: change from earlier non-zero operand (20/2=10) preserved");

    require(d.run("scoreboard players set Zero div_obj 0", src, ctx) == 0,
            "S5C-P1-4: set Zero=0");
    src.messages.clear();
    require(d.run("scoreboard players operation Numer div_obj %= Zero div_obj",
                  src, ctx) == 0 &&
                hasMsgKey(src, "arguments.operation.div0"),
            "S5C-P1-4: %= by 0 fails with arguments.operation.div0");
  }

  // S5C-P1-5: /team leave returns members.size() even when some members aren't in a team
  {
    require(d.run("team add alpha", src, ctx) >= 1, "S5C-P1-5: add team");
    require(d.run("team join alpha Alice", src, ctx) == 1,
            "S5C-P1-5: Alice joins team");
    require(d.run("team leave @a", src, ctx) == 2,
            "S5C-P1-5: /team leave @a returns 2 even though Bob was not on a team");
    require(d.run("team leave Bob", src, ctx) == 1,
            "S5C-P1-5: /team leave Bob returns 1 even though Bob is not on a team");
  }

  // S5C-P1-7: /attribute base reset resets to entity type's default base value
  {
    auto ghast = createMob("minecraft:ghast");
    ghast->setPos({4.5, 70.0, 4.5});
    world.addEntity(ghast);
    require(std::abs(ghast->maxHealth() - 10.0f) < 1e-4f,
            "S5C-P1-7: ghast starts with default max_health=10");
    require(d.run("attribute @e[type=minecraft:ghast,limit=1] minecraft:max_health base set 50",
                  src, ctx) == 1,
            "S5C-P1-7: set ghast max_health=50");
    require(std::abs(ghast->maxHealth() - 50.0f) < 1e-4f,
            "S5C-P1-7: ghast max_health mutated to 50");
    require(d.run("attribute @e[type=minecraft:ghast,limit=1] minecraft:max_health base reset",
                  src, ctx) == 1,
            "S5C-P1-7: reset ghast max_health");
    require(std::abs(ghast->maxHealth() - 10.0f) < 1e-4f,
            "S5C-P1-7: ghast max_health reset to entity-type default 10.0 (not 20.0)");

    require(d.run("attribute Alice minecraft:movement_speed base set 0.5", src, ctx) == 1,
            "S5C-P1-7: set player movement_speed=0.5");
    require(d.run("attribute Alice minecraft:movement_speed base reset", src, ctx) == 1,
            "S5C-P1-7: reset player movement_speed");
    require(std::abs(alice->attributes().getBaseValue(AttributeId::MovementSpeed) - 0.1) < 1e-6,
            "S5C-P1-7: player movement_speed reset to 0.1 (not generic 0.7)");
  }

  // S5C-P1-8: /item replace ... with <item> [count] allows up to 99 and rejects overstacked
  {
    src.messages.clear();
    require(d.run("item replace entity Alice hotbar.0 with minecraft:diamond_sword 2",
                  src, ctx) == 0 &&
                hasMsgKey(src, "arguments.item.overstacked"),
            "S5C-P1-8: 2 diamond_sword fails with arguments.item.overstacked");
    src.messages.clear();
    require(d.run("item replace entity Alice hotbar.0 with minecraft:ender_pearl 17",
                  src, ctx) == 0 &&
                hasMsgKey(src, "arguments.item.overstacked"),
            "S5C-P1-8: 17 ender_pearl fails with arguments.item.overstacked");
    require(d.run("item replace entity Alice hotbar.0 with minecraft:ender_pearl 16",
                  src, ctx) == 1 &&
                alice->getInventoryItem(0).count == 16,
            "S5C-P1-8: 16 ender_pearl succeeds");
    require(d.run("item replace entity Alice hotbar.1 with minecraft:stone[minecraft:max_stack_size=99] 99",
                  src, ctx) == 1 &&
                alice->getInventoryItem(1).count == 99,
            "S5C-P1-8: count 99 succeeds with max_stack_size=99");

    world.setBlock({5, 64, 5}, Blocks::CHEST.defaultState(), 3);
    world.ensureBlockEntity({5, 64, 5}, Blocks::CHEST.defaultState());
    src.messages.clear();
    require(d.run("item replace block 5 64 5 container.0 with minecraft:diamond_sword 2",
                  src, ctx) == 0 &&
                hasMsgKey(src, "arguments.item.overstacked"),
            "S5C-P1-8: block replace with 2 diamond_sword fails overstacked");
  }

  // S5C-P1-10: /schedule function rejects macro function BEFORE mutating existing entry
  {
    world.registerFunction("test:sched_target", {"say hello"});
    require(d.run("schedule function test:sched_target 10t replace", src, ctx) == 10,
            "S5C-P1-10: schedule non-macro function");
    require(world.activeScheduledFunctions().size() == 1,
            "S5C-P1-10: 1 scheduled entry exists");

    // Re-register the same ID with a macro command and attempt replace:
    // must fail with commands.schedule.macro and leave the existing entry intact.
    world.registerFunction("test:sched_target", {"$say $(msg)"});
    src.messages.clear();
    require(d.run("schedule function test:sched_target 5t replace", src, ctx) == 0 &&
                hasMsgKey(src, "commands.schedule.macro"),
            "S5C-P1-10: macro function rejected with commands.schedule.macro");
    require(world.activeScheduledFunctions().size() == 1 &&
                world.activeScheduledFunctions().front().triggerTime == 10,
            "S5C-P1-10: existing scheduled entry preserved when macro rejected");
  }

  // S5C-P1-14: /advancement grant evaluates OR-groups in requirements and grants rewards once
  {
    require(d.run("advancement grant Alice only minecraft:story/obtain_armor iron_helmet",
                  src, ctx) == 1,
            "S5C-P1-14: grant 1 OR-alternative criterion of story/obtain_armor");
    require(alice->advancements["minecraft:story/obtain_armor"].done,
            "S5C-P1-14: story/obtain_armor completes with any 1 armor piece");

    adv::AdvancementRegistry customReg = adv::AdvancementRegistry::createBuiltinVanilla();
    adv::AdvancementDefinition customAdv;
    customAdv.id = "test:or_reward";
    customAdv.criteria["a1"] = {"a1", adv::CriteriaTriggerId::Impossible, {}};
    customAdv.criteria["a2"] = {"a2", adv::CriteriaTriggerId::Impossible, {}};
    customAdv.criteria["b1"] = {"b1", adv::CriteriaTriggerId::Impossible, {}};
    customAdv.criteria["b2"] = {"b2", adv::CriteriaTriggerId::Impossible, {}};
    customAdv.requirements = {{"a1", "a2"}, {"b1", "b2"}};
    customAdv.rewards.experience = 50;
    customAdv.rewards.recipes = {"minecraft:stick"};
    customAdv.rewards.function = "test:adv_reward_fn";
    require(customReg.add(customAdv), "S5C-P1-14: add custom advancement");

    world.registerFunction("test:adv_reward_fn",
                           {"scoreboard players add RewardRan cnt_obj 1"});
    std::vector<std::string> grantedRecipes;
    ctx.advancementRegistry = &customReg;
    ctx.modifyRecipes = [&](ServerPlayer &, std::string_view id, bool give) {
      if (give)
        grantedRecipes.emplace_back(id);
      return 1;
    };

    alice->totalExperience = 0;
    alice->experienceLevel = 0;
    alice->experienceProgress = 0.0f;

    require(d.run("advancement grant Alice only test:or_reward a1", src, ctx) == 1,
            "S5C-P1-14: grant first OR-group");
    require(!alice->advancements["test:or_reward"].done &&
                alice->totalExperience == 0 && grantedRecipes.empty(),
            "S5C-P1-14: not complete until both AND clauses satisfied");

    require(d.run("advancement grant Alice only test:or_reward b2", src, ctx) == 1,
            "S5C-P1-14: grant second OR-group completes advancement");
    require(alice->advancements["test:or_reward"].done &&
                alice->totalExperience == 50 &&
                grantedRecipes.size() == 1 &&
                grantedRecipes[0] == "minecraft:stick" &&
                d.run("scoreboard players get RewardRan cnt_obj", src, ctx) == 1,
            "S5C-P1-14: XP, recipe, and function rewards granted on completion");

    // Granting another alternative criterion on an already-done advancement must NOT re-grant rewards
    require(d.run("advancement grant Alice only test:or_reward a2", src, ctx) == 1,
            "S5C-P1-14: grant additional criterion a2");
    require(alice->totalExperience == 50 && grantedRecipes.size() == 1 &&
                d.run("scoreboard players get RewardRan cnt_obj", src, ctx) == 1,
            "S5C-P1-14: rewards not granted twice");

    ctx.advancementRegistry = nullptr;
    ctx.modifyRecipes = {};
  }

  // S5C-P2-4: /data get on TAG_String returns UTF-16 code-unit length
  {
    nbt::Tag storageRoot = nbt::Tag::makeCompound();
    storageRoot.put("ascii", nbt::Tag::makeString("hello"));
    storageRoot.put("accented", nbt::Tag::makeString("\xC3\xA9")); // é (U+00E9, 2 UTF-8 bytes, 1 UTF-16 unit)
    storageRoot.put("emoji", nbt::Tag::makeString("\xF0\x9F\x98\x80")); // 😀 (U+1F600, 4 UTF-8 bytes, 2 UTF-16 units)
    storageRoot.put("mixed", nbt::Tag::makeString("a\xC3\xA9\xF0\x9F\x98\x80")); // 1+1+2 = 4 UTF-16 units
    world.commandStorage["test:utf16"] = std::move(storageRoot);

    require(d.run("data get storage test:utf16 ascii", src, ctx) == 5,
            "S5C-P2-4: ASCII string length == 5");
    require(d.run("data get storage test:utf16 accented", src, ctx) == 1,
            "S5C-P2-4: accented é UTF-16 length == 1 (not 2 UTF-8 bytes)");
    require(d.run("data get storage test:utf16 emoji", src, ctx) == 2,
            "S5C-P2-4: emoji UTF-16 surrogate-pair length == 2 (not 4 UTF-8 bytes)");
    require(d.run("data get storage test:utf16 mixed", src, ctx) == 4,
            "S5C-P2-4: mixed UTF-16 length == 4");
  }

  // F2-R5: /attribute <armor_stand> minecraft:step_height base reset -> 0.0
  {
    auto stand = createEntityById(world, "minecraft:armor_stand", {3.5, 64.0, 3.5});
    require(stand != nullptr, "F2-R5: create armor_stand");
    stand->setCustomName("AttrStand");
    world.addEntity(stand);
    require(d.run("attribute @e[type=minecraft:armor_stand,name=AttrStand,limit=1] "
                  "minecraft:step_height base set 1.5",
                  src, ctx) == 1,
            "F2-R5: set armor_stand step_height base to 1.5");
    require(d.run("attribute @e[type=minecraft:armor_stand,name=AttrStand,limit=1] "
                  "minecraft:step_height base get 10",
                  src, ctx) == 15,
            "F2-R5: armor_stand step_height base is 1.5 before reset");
    require(d.run("attribute @e[type=minecraft:armor_stand,name=AttrStand,limit=1] "
                  "minecraft:step_height base reset",
                  src, ctx) == 1,
            "F2-R5: reset armor_stand step_height base");
    require(d.run("attribute @e[type=minecraft:armor_stand,name=AttrStand,limit=1] "
                  "minecraft:step_height base get 10",
                  src, ctx) == 0,
            "F2-R5: armor_stand step_height resets to 0.0 (not 0.6)");
  }
}

} // namespace

int main(int argc, char **argv) {
  Dispatcher d;
  registerVanillaCommands(d);

  testClearAndItem41Slots(d);
  testScoreboardTeamAndExecute(d);
  testDataBlockEntityStorage(d);
  testFunctionsAndSchedule(d);
  testTitleTellrawSpreadAndAdvancements(d);
  testTrack5CP0Regressions(d);
  testTrack5CP1AndP2Regressions(d);

#ifdef TUFF_HAVE_PROTOCOL
  if (argc >= 2)
    testProtocolSessionSyncAndPackets(argv[1]);
#else
  (void)argc;
  (void)argv;
#endif
  return 0;
}
