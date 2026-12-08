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
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"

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
  require(d.run("function test:inc", src, ctx) == 2,
          "/function test:inc should execute 2 commands");
  require(world.scoreboard().getPlayerScoreInfo("#tick", "counter")->value == 1,
          "#tick counter after function");
  require(d.run("function #test:batch", src, ctx) == 3,
          "/function #tag should run 3 commands");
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

} // namespace

int main(int argc, char **argv) {
  Dispatcher d;
  registerVanillaCommands(d);

  testClearAndItem41Slots(d);
  testScoreboardTeamAndExecute(d);
  testDataBlockEntityStorage(d);
  testFunctionsAndSchedule(d);
  testTitleTellrawSpreadAndAdvancements(d);

#ifdef TUFF_HAVE_PROTOCOL
  if (argc >= 2)
    testProtocolSessionSyncAndPackets(argv[1]);
#else
  (void)argc;
  (void)argv;
#endif
  return 0;
}
