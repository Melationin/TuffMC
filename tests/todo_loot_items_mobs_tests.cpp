#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/neutral_mob.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/loot/number_provider.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "todo_loot_items_mobs_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define CHECK(cond) require((cond), #cond, __LINE__)

void loadFlatFloor(World &world, int minX = -32, int maxX = 32, int y = 63,
                   int minZ = -32, int maxZ = 32) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
  const BlockState stone = Blocks::STONE.defaultState();
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, stone, 18);
    }
  }
}

void setChunkBiomeAll(World &world, int chunkX, int chunkZ,
                      std::string_view biomeId) {
  world.loadChunk(chunkX, chunkZ);
  WorldChunk *chunk = world.chunkMap().findWorldChunk(chunkX, chunkZ);
  CHECK(chunk != nullptr);
  for (int sec = 0; sec < chunk->sectionCount(); ++sec) {
    chunk->biomes(sec, chunk->defaultBiome()).fill(biomeId);
  }
}

std::shared_ptr<ServerPlayer> makePlayer(World &world, Vec3 pos,
                                         bool creative = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, "Tester");
  player->creative = creative;
  world.addEntity(player);
  return player;
}

void testExperienceOrbTryMergeToExisting() {
  World world;
  loadFlatFloor(world);

  // Place 40 value-7 orbs covering all 40 congruence classes `(orb->id % 40)` inside
  // the 1x1x1 search box, so ONE award deterministically hits the matching throttle slot.
  std::vector<std::shared_ptr<ExperienceOrb>> orbs;
  orbs.reserve(40);
  for (int i = 0; i < 40; ++i) {
    auto orb = std::make_shared<ExperienceOrb>(world, Vec3{4.5, 64.0, 4.5}, 7);
    orb->age = 123;
    world.addEntity(orb);
    orbs.push_back(std::move(orb));
  }

  // Different xpValue in the same box must not absorb subsequent matching award.
  auto otherVal =
      std::make_shared<ExperienceOrb>(world, Vec3{4.5, 64.0, 4.5}, 3);
  otherVal->age = 55;
  world.addEntity(otherVal);

  // Value-7 orb outside the 1x1x1 search box must remain untouched.
  auto farOrb = std::make_shared<ExperienceOrb>(world, Vec3{8.5, 64.0, 4.5}, 7);
  farOrb->age = 77;
  world.addEntity(farOrb);

  ExperienceOrb::awardWithDirection(world, Vec3{4.6, 64.0, 4.6}, Vec3{}, 7);

  int mergedCount = 0;
  int unmergedAge123Count = 0;
  for (const auto &orb : orbs) {
    if (orb->count == 2) {
      CHECK(orb->age == 0);
      ++mergedCount;
    } else {
      CHECK(orb->count == 1);
      CHECK(orb->age == 123);
      ++unmergedAge123Count;
    }
  }
  CHECK(mergedCount == 1);
  CHECK(unmergedAge123Count == 39);
  CHECK(otherVal->count == 1);
  CHECK(otherVal->age == 55);
  CHECK(farOrb->count == 1);
  CHECK(farOrb->age == 77);

  int totalVal7Orbs = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (const auto *orb = dynamic_cast<const ExperienceOrb *>(e.get())) {
        if (orb->xpValue == 7)
          ++totalVal7Orbs;
      }
    }
  }
  // Merged into existing orb; no 42nd value-7 orb spawned.
  CHECK(totalVal7Orbs == 41);
}

void testItemEntityContainerAndBundleSpill() {
  World world;
  loadFlatFloor(world);

  // 1. Shulker box item entity destroyed by damage spills containerItems.
  ItemComponentData shulkerComp;
  shulkerComp.getOrEmplace<ComponentId::Container>().push_back(itemStack(Items::DIAMOND, 3));
  shulkerComp.getOrEmplace<ComponentId::Container>().push_back(itemStack(Items::EMERALD, 2));
  ItemStack shulkerStack =
      withItemComponents(itemStack("minecraft:shulker_box", 1), shulkerComp);
  auto shulkerEnt = std::make_shared<ItemEntity>(world, Vec3{5.5, 64.5, 5.5},
                                                 std::move(shulkerStack));
  world.addEntity(shulkerEnt);

  CHECK(shulkerEnt->hurt(world, DamageKind::Generic, 10.0f));
  CHECK(shulkerEnt->isRemoved());

  int diamonds = 0;
  int emeralds = 0;
  for (const auto &e : world.entities) {
    if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
      if (!ie->isRemoved() && ie->item.id() == "minecraft:diamond")
        diamonds += ie->item.count;
      if (!ie->isRemoved() && ie->item.id() == "minecraft:emerald")
        emeralds += ie->item.count;
    }
  }
  CHECK(diamonds == 3);
  CHECK(emeralds == 2);

  // 2. Bundle item entity destroyed spills bundleContents.
  ItemStack bundleStack = withItemBundleContents(
      itemStack("minecraft:bundle", 1), {itemStack(Items::APPLE, 4)});
  auto bundleEnt = std::make_shared<ItemEntity>(world, Vec3{7.5, 64.5, 5.5},
                                                std::move(bundleStack));
  world.addEntity(bundleEnt);
  CHECK(bundleEnt->hurt(world, DamageKind::Explosion, 10.0f));
  CHECK(bundleEnt->isRemoved());

  int apples = 0;
  for (const auto &e : world.entities) {
    if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
      if (!ie->isRemoved() && ie->item.id() == "minecraft:apple")
        apples += ie->item.count;
    }
  }
  CHECK(apples == 4);
}

void testCrossbowFireworkRocket() {
  World world;
  loadFlatFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);

  ItemComponentData comp;
  comp.getOrEmplace<ComponentId::ChargedProjectiles>().push_back(
      withItemFireworks(itemStack(Items::FIREWORK_ROCKET, 1), FireworksData{2, {}}));
  ItemStack crossbow = withItemComponents(itemStack(Items::CROSSBOW, 1), comp);

  ItemUseParams up;
  up.player = player.get();
  up.creative = false;
  up.mainHand = true;
  up.eyePos = {4.5, 65.62, 4.5};
  up.yaw = 0.0f;   // facing +Z
  up.pitch = 0.0f; // level horizon

  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  const ItemUseResult res = useItemInAir(world, crossbow, up);
  CHECK(res.outcome == InteractionOutcome::Consume);
  CHECK(!crossbow.components || !crossbow.components->get<ComponentId::ChargedProjectiles>() || crossbow.components->get<ComponentId::ChargedProjectiles>()->empty());
  CHECK(crossbow.damageValue() == 3);

  auto *rocket = dynamic_cast<FireworkRocketEntity *>(world.entities.back().get());
  CHECK(rocket != nullptr);
  CHECK(rocket->shotAtAngle == true);
  CHECK(rocket->deltaMovement.z > 1.0);
  CHECK(std::abs(rocket->deltaMovement.length() - 1.6) < 0.2);

  const Vec3 beforeTickVel = rocket->deltaMovement;
  rocket->tick(world);
  // shotAtAngle rockets maintain their shot vector instead of accelerating +Y upward.
  CHECK(std::abs(rocket->deltaMovement.y - beforeTickVel.y) < 1.0e-6);

  bool sawCrossbowShoot = false;
  bool sawFireworkLaunch = false;
  for (const auto &s : sounds) {
    if (s.soundId == "minecraft:item.crossbow.shoot")
      sawCrossbowShoot = true;
    if (s.soundId == "minecraft:entity.firework_rocket.launch")
      sawFireworkLaunch = true;
  }
  CHECK(sawCrossbowShoot);
  CHECK(sawFireworkLaunch);
}

void testMobBucketUseAllSixAquaticMobs() {
  struct BucketCase {
    std::string bucketId;
    std::string mobId;
    std::string expectedSound;
  };
  const std::vector<BucketCase> cases{
      {"minecraft:tadpole_bucket", "minecraft:tadpole",
       "minecraft:item.bucket.empty_tadpole"},
      {"minecraft:axolotl_bucket", "minecraft:axolotl",
       "minecraft:item.bucket.empty_axolotl"},
      {"minecraft:cod_bucket", "minecraft:cod",
       "minecraft:item.bucket.empty_fish"},
      {"minecraft:salmon_bucket", "minecraft:salmon",
       "minecraft:item.bucket.empty_fish"},
      {"minecraft:pufferfish_bucket", "minecraft:pufferfish",
       "minecraft:item.bucket.empty_fish"},
      {"minecraft:tropical_fish_bucket", "minecraft:tropical_fish",
       "minecraft:item.bucket.empty_fish"},
  };

  for (std::size_t idx = 0; idx < cases.size(); ++idx) {
    World world;
    loadFlatFloor(world);
    auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);

    std::vector<SoundBroadcast> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &ev) {
      sounds.push_back(ev);
    };

    ItemStack bucket = itemStack(cases[idx].bucketId, 1);
    if (cases[idx].mobId == "minecraft:salmon") {
      ItemComponentData data;
      data.setExtra("minecraft:salmon/size", nbt::Tag::makeString("large"));
      bucket = withItemComponents(std::move(bucket), std::move(data));
    } else if (cases[idx].mobId == "minecraft:tropical_fish") {
      ItemComponentData data;
      data.setExtra("minecraft:tropical_fish/pattern",
          nbt::Tag::makeString("minecraft:glitter"));
      data.setExtra("minecraft:tropical_fish/base_color",
          nbt::Tag::makeString("cyan"));
      data.setExtra("minecraft:tropical_fish/pattern_color",
          nbt::Tag::makeString("yellow"));
      bucket = withItemComponents(std::move(bucket), std::move(data));
    } else if (cases[idx].mobId == "minecraft:tadpole") {
      ItemComponentData data;
      nbt::Tag bdata = nbt::Tag::makeCompound();
      bdata.put("Age", nbt::Tag::makeInt(5000));
      bdata.put("AgeLocked", nbt::Tag::makeByte(1));
      data.setExtra("minecraft:bucket_entity_data", std::move(bdata));
      bucket = withItemComponents(std::move(bucket), std::move(data));
    }

    ItemUseParams params;
    params.eyePos = {8.5, 66.0, 8.5};
    params.yaw = 0.0f;
    params.pitch = 90.0f; // looking straight down at stone block {8, 63, 8}
    params.reach = 5.0;
    params.player = player.get();
    params.creative = false;

    const ItemUseResult res =
        useItemInAir(world, bucket, params);
    CHECK(res.outcome == InteractionOutcome::Success);
    CHECK(bucket.id() == "minecraft:bucket");
    CHECK(world.getBlock(Pos{8, 64, 8}).name() == "minecraft:water");

    bool sawMob = false;
    for (const auto &e : world.entities) {
      if (!e || e->isRemoved() || e->typeName() != cases[idx].mobId)
        continue;
      sawMob = true;
      if (const auto *fish = dynamic_cast<const AbstractFish *>(e.get())) {
        CHECK(fish->fromBucket());
      }
      if (const auto *salmon = dynamic_cast<const Salmon *>(e.get())) {
        CHECK(salmon->variantId() == 2);
      }
      if (const auto *tf = dynamic_cast<const TropicalFish *>(e.get())) {
        const int packed = tf->getPackedVariant();
        // glitter = LARGE(1) | (2 << 8) = 513; cyan = 9; yellow = 4
        CHECK((packed & 0xFFFF) == (1 | (2 << 8)));
        CHECK(((packed >> 16) & 0xFF) == 9);
        CHECK(((packed >> 24) & 0xFF) == 4);
      }
      if (const auto *tad = dynamic_cast<const Tadpole *>(e.get())) {
        CHECK(tad->tadpoleAge() == 5000);
        CHECK(tad->isAgeLocked());
      }
    }
    CHECK(sawMob);
    CHECK(std::any_of(sounds.begin(), sounds.end(), [&](const SoundBroadcast &s) {
      return s.soundId == cases[idx].expectedSound;
    }));
  }
}

void testMinecartCommandBlockAndDetectorOutput() {
  World world;
  loadFlatFloor(world);

  // Place rails at y=64 along x=2..6, detector rail at x=4, activator rail at x=5.
  const Pos detPos{4, 64, 4};
  const Pos actPos{5, 64, 4};
  world.setBlock(Pos{3, 64, 4}, Blocks::RAIL.defaultState(), 3);
  world.setBlock(detPos, Blocks::DETECTOR_RAIL.defaultState(), 3);
  world.setBlock(actPos.relative(Direction::Down),
                 Blocks::REDSTONE_BLOCK.defaultState(), 3);
  world.setBlock(
      actPos,
      Blocks::ACTIVATOR_RAIL.defaultState().with(PropertyKind::Powered,
                                                 std::uint8_t{1}),
      3);

  auto player = makePlayer(world, {2.5, 64.0, 2.5}, false);
  ItemStack cartStack = itemStack("minecraft:command_block_minecart", 1);
  ItemUseOnParams up;
  up.clickedPos = detPos;
  up.clickedFace = Direction::Up;
  up.player = player.get();
  up.creative = false;
  CHECK(cartStack.item()->useOn(world, cartStack, up).outcome ==
        InteractionOutcome::Success);
  CHECK(cartStack.empty());

  MinecartCommandBlock *cmdCart = nullptr;
  for (const auto &e : world.entities) {
    if (auto *mc = dynamic_cast<MinecartCommandBlock *>(e.get())) {
      cmdCart = mc;
      break;
    }
  }
  CHECK(cmdCart != nullptr);

  // Searge easter egg sets successCount=1 and #itzlipofutzli.
  cmdCart->command = "Searge";
  cmdCart->tickCount = 4;
  cmdCart->setPos({actPos.x + 0.5, actPos.y + 0.0625, actPos.z + 0.5});
  cmdCart->tick(world);
  CHECK(cmdCart->successCount == 1);

  // Custom executor producing successCount = 19: vanilla 26.1
  // DetectorRailBlock.getAnalogOutputSignal returns raw successCount (19);
  // ComparatorBlock clamps to [0, 15] when reading.
  world.commandBlockExecutor = [](World &, Vec3, float, std::string_view cmd,
                                  int, CommandBlockExecution &out) -> bool {
    if (cmd == "test_19") {
      out.successCount = 19;
      out.hasLastOutput = true;
      out.lastOutput = "ok19";
      return true;
    }
    return false;
  };
  cmdCart->command = "test_19";
  for (int i = 0; i < 6; ++i)
    world.tick(); // advances gameTime & entity tickCount past 4-tick cooldown on powered activator rail
  CHECK(cmdCart->successCount == 19);

  // Move onto detector rail & set powered detector state (flag 18 preserves Powered=1).
  cmdCart->setPos({detPos.x + 0.5, detPos.y + 0.0625, detPos.z + 0.5});
  world.setBlock(
      detPos,
      Blocks::DETECTOR_RAIL.defaultState().with(PropertyKind::Powered,
                                                std::uint8_t{1}),
      18);
  CHECK(Blocks::DETECTOR_RAIL.getAnalogOutputSignal(
            world, detPos, world.getBlock(detPos), Direction::Down) == 19);

  cmdCart->successCount = 6;
  CHECK(Blocks::DETECTOR_RAIL.getAnalogOutputSignal(
            world, detPos, world.getBlock(detPos), Direction::Down) == 6);

  // Codec save & restore roundtrip.
  std::string err;
  const nbt::Tag encoded = entity_codec::encodeEntityNbt(*cmdCart, err);
  CHECK(err.empty());
  const auto restoredBase = entity_codec::decodeEntityNbt(world, encoded);
  CHECK(restoredBase.status == entity_codec::DecodeStatus::Ok);
  auto *restored = dynamic_cast<MinecartCommandBlock *>(restoredBase.entity.get());
  CHECK(restored != nullptr);
  CHECK(restored->command == "test_19");
  CHECK(restored->successCount == 6);
}

void testShapesChestCatAndRedstoneSounds() {
  World world;
  loadFlatFloor(world);

  // 1. ShulkerBox open/closed isSuffocating check.
  const Pos shulkerPos{4, 64, 4};
  const BlockState shulkerState = Blocks::SHULKER_BOX.defaultState();
  world.setBlock(shulkerPos, shulkerState, 3);
  auto shulkerBe = std::make_shared<ShulkerBoxBlockEntity>(shulkerPos);
  shulkerBe->animationStatus = ShulkerAnimationStatus::Closed;
  world.setBlockEntity(shulkerBe);
  CHECK(isSuffocating(world, shulkerPos, shulkerState));
  shulkerBe->animationStatus = ShulkerAnimationStatus::Opened;
  CHECK(!isSuffocating(world, shulkerPos, shulkerState));

  // 2. Sitting cat on chest blocks chest opening; standing cat does not.
  const Pos chestPos{6, 64, 6};
  const BlockState chestState = Blocks::CHEST.defaultState();
  world.setBlock(chestPos, chestState, 3);
  ensureContainerBlockEntity(world, chestPos, chestState);
  CHECK(resolveContainerView(world, chestPos, false).valid());
  auto catMob = createMob(world, "minecraft:cat");
  auto cat = std::dynamic_pointer_cast<Cat>(catMob);
  CHECK(cat != nullptr);
  cat->setPos({6.5, 65.0, 6.5});
  cat->setInSittingPose(false);
  world.addEntity(cat);
  CHECK(resolveContainerView(world, chestPos, false).valid());
  cat->setInSittingPose(true);
  CHECK(!resolveContainerView(world, chestPos, false).valid());

  // 3. Copper bulb & comparator sound events.
  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  const Pos bulbPos{8, 64, 8};
  world.setBlock(bulbPos, Blocks::COPPER_BULB.defaultState(), 3);
  world.setBlock(Pos{9, 64, 8}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  CHECK(std::any_of(sounds.begin(), sounds.end(), [](const SoundBroadcast &s) {
    return s.soundId == "minecraft:block.copper_bulb.turn_on";
  }));

  sounds.clear();
  world.setBlock(Pos{9, 64, 8}, Blocks::AIR.defaultState(), 3);
  world.setBlock(Pos{9, 64, 8}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  CHECK(std::any_of(sounds.begin(), sounds.end(), [](const SoundBroadcast &s) {
    return s.soundId == "minecraft:block.copper_bulb.turn_off";
  }));

  sounds.clear();
  const Pos compPos{10, 64, 10};
  world.setBlock(compPos, Blocks::COMPARATOR.defaultState(), 3);
  CHECK(comparatorUse(world, compPos, world.getBlock(compPos)));
  CHECK(sounds.size() == 1);
  CHECK(sounds[0].soundId == "minecraft:block.comparator.click");
  CHECK(std::abs(sounds[0].volume - 0.3f) < 1.0e-5f);
  CHECK(std::abs(sounds[0].pitch - 0.55f) < 1.0e-5f);

  sounds.clear();
  CHECK(comparatorUse(world, compPos, world.getBlock(compPos)));
  CHECK(sounds.size() == 1);
  CHECK(sounds[0].soundId == "minecraft:block.comparator.click");
  CHECK(std::abs(sounds[0].pitch - 0.5f) < 1.0e-5f);
}

void testWorldBorderDismountNeutralRulesSlimeAndFrog() {
  // 1. WorldBorder check in findSafeDismountLocation
  {
    World world;
    loadFlatFloor(world, -32, 32, 63, -32, 32);
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(16.0); // [-8, +8]

    auto player = makePlayer(world, {7.5, 64.0, 0.5}, false);
    const auto inside = findBedStandUpPosition(
        player->type(), world, Pos{7, 64, 0}, Direction::North, 0.0f);
    CHECK(inside.has_value());
    CHECK(world.worldBorder().isWithinBounds(
        player->type().dimensions().makeBoundingBox(*inside)));

    world.worldBorder().setSize(4.0); // [-2, +2]: all standup offsets around x=7 are outside!
    const auto blocked = findBedStandUpPosition(
        player->type(), world, Pos{7, 64, 0}, Direction::North, 0.0f);
    CHECK(!blocked.has_value());
  }

  // 2. NeutralMob universalAnger & forgiveDeadPlayers + WorldGameRules
  {
    World world;
    loadFlatFloor(world);
    CHECK(world.rules.universalAnger == false);
    CHECK(world.rules.forgiveDeadPlayers == true);

    auto wolf = std::dynamic_pointer_cast<Mob>(createMob(world, "minecraft:wolf"));
    auto player1 = makePlayer(world, {4.5, 64.0, 4.5}, false);
    auto player2 = makePlayer(world, {6.5, 64.0, 4.5}, false);
    world.addEntity(wolf);

    NeutralMobState anger;
    anger.startPersistentAngerTimer(world.random, 200, 200);
    CHECK(!anger.isAngryAt(*player2, world));
    world.rules.universalAnger = true;
    CHECK(anger.isAngryAt(*player2, world));

    // Forgive dead players enabled -> clears anger on player death.
    anger.persistentAngerTarget = player1->uuid;
    wolf->setTarget(player1);
    player1->setHealth(0.0f);
    anger.updatePersistentAnger(*wolf, world, true);
    CHECK(!anger.persistentAngerTarget.has_value());
    CHECK(!anger.isAngry());

    // Forgive dead players disabled -> preserves anger when player dies.
    world.rules.forgiveDeadPlayers = false;
    auto player3 = makePlayer(world, {8.5, 64.0, 4.5}, false);
    anger.persistentAngerTarget = player3->uuid;
    anger.startPersistentAngerTimer(world.random, 200, 200);
    wolf->setTarget(player3);
    player3->setHealth(0.0f);
    anger.updatePersistentAnger(*wolf, world, true);
    CHECK(anger.persistentAngerTarget.has_value());
    CHECK(*anger.persistentAngerTarget == player3->uuid);

    // /gamerule command wires universal_anger and forgive_dead_players cleanly.
    command::Dispatcher dispatcher;
    command::registerVanillaCommands(dispatcher);
    command::Context ctx;
    ctx.world = &world;
    ctx.gameRules = &world.rules;
    command::Source src;
    src.permissionLevel = 2;
    src.name = "Tester";
    src.world = &world;
    CHECK(dispatcher.run("gamerule universal_anger false", src, ctx) == 0);
    CHECK(world.rules.universalAnger == false);
    CHECK(dispatcher.run("gamerule forgive_dead_players true", src, ctx) == 1);
    CHECK(world.rules.forgiveDeadPlayers == true);
  }

  // 3. Slime NearestAttackableTargetGoal for IronGolem
  {
    World world;
    loadFlatFloor(world);
    auto slimeMob = createMob(world, "minecraft:slime");
    auto golemMob = createMob(world, "minecraft:iron_golem");
    auto *slime = dynamic_cast<Slime *>(slimeMob.get());
    CHECK(slime != nullptr && golemMob != nullptr);
    slime->setSize(2, true);
    slime->setPos({4.5, 64.0, 4.5});
    golemMob->setPos({7.5, 64.0, 4.5});
    world.addEntity(slimeMob);
    world.addEntity(golemMob);

    for (int t = 0; t < 20 && slime->getTarget() == nullptr; ++t) {
      slime->tick(world);
    }
    CHECK(slime->getTarget().get() == golemMob.get());
  }

  // 4. Tadpole growing up into Frog sets biome-determined FrogVariant
  {
    struct BiomeVarCase {
      std::string biomeId;
      int expectedId;
      std::string expectedName;
    };
    const std::vector<BiomeVarCase> cases{
        {"minecraft:snowy_plains", Frog::kVariantCold, "minecraft:cold"},
        {"minecraft:desert", Frog::kVariantWarm, "minecraft:warm"},
        {"minecraft:plains", Frog::kVariantTemperate, "minecraft:temperate"},
    };
    for (const auto &c : cases) {
      World world;
      setChunkBiomeAll(world, 0, 0, c.biomeId);
      auto tadMob = createMob(world, "minecraft:tadpole");
      auto *tad = dynamic_cast<Tadpole *>(tadMob.get());
      CHECK(tad != nullptr);
      tad->setPos({4.5, 64.0, 4.5});
      world.addEntity(tadMob);
      tad->setTadpoleAge(&world, Tadpole::kTicksToBeFrog);

      Frog *frog = nullptr;
      for (const auto &e : world.entities) {
        if (!e->isRemoved()) {
          if (auto *f = dynamic_cast<Frog *>(e.get())) {
            frog = f;
            break;
          }
        }
      }
      CHECK(frog != nullptr);
      CHECK(frog->variantId() == c.expectedId);
      CHECK(frog->variantName() == c.expectedName);

      nbt::Tag nbt = nbt::Tag::makeCompound();
      frog->addAdditionalSaveData(nbt);
      CHECK(nbt.get("variant") &&
            nbt.get("variant")->asStringView() == c.expectedName);
    }
  }
}

void testMooshroomAndBoggedShearing() {
  World world;
  loadFlatFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);

  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  // 1. Red Mooshroom shearing -> 5 red mushrooms + cow conversion
  auto redMob = createMob(world, "minecraft:mooshroom");
  auto *redMooshroom = dynamic_cast<Mooshroom *>(redMob.get());
  CHECK(redMooshroom != nullptr);
  CHECK(dynamic_cast<Cow *>(redMob.get()) != nullptr);
  redMooshroom->setPos({6.5, 64.0, 6.5});
  redMooshroom->setCustomName("Bessie");
  world.addEntity(redMob);

  ItemStack shears = itemStack(Items::SHEARS, 1);
  CHECK(shears.item()
            ->interactLivingEntity(world, shears, *player, *redMooshroom, false)
            .outcome == InteractionOutcome::Success);
  CHECK(redMooshroom->isRemoved());
  CHECK(shears.damageValue() == 1);

  int redMushrooms = 0;
  int cows = 0;
  for (const auto &e : world.entities) {
    if (e->isRemoved())
      continue;
    if (e->typeName() == "minecraft:cow") {
      ++cows;
      CHECK(e->customName().has_value() && *e->customName() == "Bessie");
    }
    if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
      if (ie->item.id() == "minecraft:red_mushroom")
        redMushrooms += ie->item.count;
    }
  }
  CHECK(cows == 1);
  CHECK(redMushrooms == 5);
  CHECK(std::any_of(sounds.begin(), sounds.end(), [](const SoundBroadcast &s) {
    return s.soundId == "minecraft:entity.mooshroom.shear";
  }));

  // 2. Brown Mooshroom shearing -> 5 brown mushrooms
  auto brownMob = createMob(world, "minecraft:mooshroom");
  auto *brownMooshroom = dynamic_cast<Mooshroom *>(brownMob.get());
  CHECK(brownMooshroom != nullptr);
  brownMooshroom->setVariant(Mooshroom::Variant::Brown);
  brownMooshroom->setPos({8.5, 64.0, 8.5});
  world.addEntity(brownMob);
  CHECK(shears.item()
            ->interactLivingEntity(world, shears, *player, *brownMooshroom,
                                   false)
            .outcome == InteractionOutcome::Success);
  int brownMushrooms = 0;
  for (const auto &e : world.entities) {
    if (!e->isRemoved()) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.id() == "minecraft:brown_mushroom")
          brownMushrooms += ie->item.count;
      }
    }
  }
  CHECK(brownMushrooms == 5);

  // 3. Bogged shearing -> mushrooms from minecraft:shearing/bogged + setSheared(true)
  sounds.clear();
  auto boggedMob = createMob(world, "minecraft:bogged");
  auto *bogged = dynamic_cast<Bogged *>(boggedMob.get());
  CHECK(bogged != nullptr);
  bogged->setPos({10.5, 64.0, 10.5});
  world.addEntity(boggedMob);
  const std::size_t beforeCount = world.entities.size();
  CHECK(shears.item()
            ->interactLivingEntity(world, shears, *player, *bogged, false)
            .outcome == InteractionOutcome::Success);
  CHECK(bogged->isSheared());
  CHECK(!bogged->readyForShearing());
  CHECK(world.entities.size() > beforeCount);
  CHECK(std::any_of(sounds.begin(), sounds.end(), [](const SoundBroadcast &s) {
    return s.soundId == "minecraft:entity.bogged.shear";
  }));
  // Second shear attempt does nothing.
  CHECK(shears.item()
            ->interactLivingEntity(world, shears, *player, *bogged, false)
            .outcome == InteractionOutcome::Pass);
}

void testLootPredicatesAndNumberProviders() {
  World world;
  loadFlatFloor(world);

  // 1. LocationCheck smokey: Beehive over lit campfire
  {
    const Pos campfirePos{4, 64, 4};
    world.setBlock(
        campfirePos,
        Blocks::CAMPFIRE.defaultState().with(PropertyKind::Lit, std::uint8_t{1}),
        3);

    LootTableRegistry tmpReg;
    std::string err;
    CHECK(tmpReg.loadSingleJson("test:smokey", R"({
      "pools": [{
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:honeycomb",
          "conditions": [{
            "condition": "minecraft:location_check",
            "predicate": { "smokey": true }
          }]
        }]
      }]
    })", err));
    const LootTable *tbl = tmpReg.find("test:smokey");
    CHECK(tbl != nullptr);

    LootParams p;
    p.world = &world;
    p.origin = Vec3{4.5, 67.0, 4.5};
    CHECK(tbl->getRandomItems(p).size() == 1);

    // Block smoke immediately below checkPos (with air between stone and campfire).
    world.setBlock(Pos{4, 66, 4}, Blocks::STONE.defaultState(), 3);
    CHECK(tbl->getRandomItems(p).empty());
  }

  // 2. FishingHookPredicate (`in_open_water`)
  {
    auto player = makePlayer(world, {8.5, 64.0, 8.5}, false);
    auto hook = std::make_shared<FishingHook>(world, *player, 0, 0);
    // Surround bobber with 5x5x4 water for open water, then verify predicate.
    for (int x = 6; x <= 10; ++x)
      for (int z = 6; z <= 10; ++z)
        for (int y = 63; y <= 65; ++y)
          world.setBlock(Pos{x, y, z}, Blocks::WATER.defaultState(), 18);
    hook->setPos({8.5, 65.0, 8.5});
    world.addEntity(hook);
    for (int t = 0; t < 5; ++t)
      hook->tick(world);
    CHECK(hook->isOpenWaterFishing());

    LootTableRegistry tmpReg;
    std::string err;
    CHECK(tmpReg.loadSingleJson("test:fish_open", R"({
      "pools": [{
        "rolls": 1,
        "entries": [{
          "type": "minecraft:item",
          "name": "minecraft:cod",
          "conditions": [{
            "condition": "minecraft:entity_properties",
            "entity": "this",
            "predicate": {
              "type_specific": {
                "type": "minecraft:fishing_hook",
                "in_open_water": true
              }
            }
          }]
        }]
      }]
    })", err));
    const LootTable *tbl = tmpReg.find("test:fish_open");
    CHECK(tbl != nullptr);

    LootParams p;
    p.world = &world;
    p.thisEntity = hook.get();
    CHECK(tbl->getRandomItems(p).size() == 1);
  }

  // 3. NumberProviders: score, storage, enchantment_level, sum
  {
    auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
    world.scoreboard().addObjective("kills", "dummy", "Kills");
    Score *sc = world.scoreboard().getOrCreatePlayerScore(
        entityScoreboardName(*player), "kills");
    sc->value = 12;

    nbt::Tag storageRoot = nbt::Tag::makeCompound();
    nbt::Tag nested = nbt::Tag::makeCompound();
    nested.put("bonus", nbt::Tag::makeInt(7));
    storageRoot.put("cfg", std::move(nested));
    world.commandStorage["minecraft:test_ns"] = std::move(storageRoot);

    auto evalCount = [&](const std::string &tableId,
                         const std::string &providerJson) -> int {
      const std::string tableJson = std::string(R"({
        "pools": [{
          "rolls": 1,
          "entries": [{
            "type": "minecraft:item",
            "name": "minecraft:stick",
            "functions": [{
              "function": "minecraft:set_count",
              "count": )") + providerJson + R"(
            }]
          }]
        }]
      })";
      LootTableRegistry tmpReg;
      std::string err;
      CHECK(tmpReg.loadSingleJson(tableId, tableJson, err));
      const LootTable *tbl = tmpReg.find(tableId);
      CHECK(tbl != nullptr);
      LootParams p;
      p.world = &world;
      p.thisEntity = player.get();
      p.enchantmentLevel = 3; // 2 + 3 * (3 - 1) = 8
      int total = 0;
      for (const auto &st : tbl->getRandomItems(p))
        total += st.count;
      return total;
    };

    CHECK(evalCount("test:score_np", R"({
      "type": "minecraft:score",
      "target": "this",
      "score": "kills",
      "scale": 0.5
    })") == 6);
    CHECK(evalCount("test:storage_np", R"({
      "type": "minecraft:storage",
      "storage": "minecraft:test_ns",
      "path": "cfg.bonus"
    })") == 7);
    CHECK(evalCount("test:ench_np", R"({
      "type": "minecraft:enchantment_level",
      "amount": {
        "type": "minecraft:linear",
        "base": 2.0,
        "per_level_above_first": 3.0
      }
    })") == 8);
    CHECK(evalCount("test:sum_np", R"({
      "type": "minecraft:sum",
      "summands": [
        { "type": "minecraft:score", "target": "this", "score": "kills", "scale": 0.5 },
        { "type": "minecraft:storage", "storage": "minecraft:test_ns", "path": "cfg.bonus" }
      ]
    })") == 13);
  }
}

void testExplorationMapFunctionAndCartographer() {
  World world;
  loadFlatFloor(world, -64, 64, 63, -64, 64);

  // Attach structure starts onto loaded chunks (2, 1) and (-2, 3) for fallback locator.
  world.loadChunk(2, 1);
  WorldChunk *treasureChunk = world.chunkMap().findWorldChunk(2, 1);
  CHECK(treasureChunk != nullptr);
  worldgen::StructureStart treasureStart;
  treasureStart.structureId = "minecraft:buried_treasure";
  treasureStart.chunkPos = ChunkTicketPos{2, 1};
  treasureStart.pieces.push_back(worldgen::StructurePiece{});
  worldgen::chunkStructureData(*treasureChunk)
      .starts.emplace("minecraft:buried_treasure", std::move(treasureStart));

  world.loadChunk(-2, 3);
  WorldChunk *villageChunk = world.chunkMap().findWorldChunk(-2, 3);
  CHECK(villageChunk != nullptr);
  worldgen::StructureStart villageStart;
  villageStart.structureId = "minecraft:village_plains";
  villageStart.chunkPos = ChunkTicketPos{-2, 3};
  villageStart.pieces.push_back(worldgen::StructurePiece{});
  worldgen::chunkStructureData(*villageChunk)
      .starts.emplace("minecraft:village_plains", std::move(villageStart));

  // 1. ExplorationMapFunction with live World allocates MapItemSavedData + decorations.
  const auto &reg = defaultLootTableRegistry();
  const LootTable *tbl = reg.find("minecraft:chests/shipwreck_map");
  CHECK(tbl != nullptr);

  bool sawFilledMap = false;
  for (int seed = 1; seed <= 30 && !sawFilledMap; ++seed) {
    LootParams p;
    p.world = &world;
    p.origin = Vec3{0.5, 64.0, 0.5};
    LootContext ctx(p, LootRng(&world.random), &reg);
    for (const auto &st : tbl->getRandomItems(ctx)) {
      if (st.id() == "minecraft:filled_map") {
        sawFilledMap = true;
        CHECK(st.components && st.components->has(ComponentId::MapId));
        const MapItemSavedData *md = world.getMapData(*st.components->get<ComponentId::MapId>());
        CHECK(md != nullptr);
        CHECK(!md->decorations.empty());
        CHECK(md->decorations.front().type == 26); // red_x
        const auto *decTag =
            st.components->getExtra("minecraft:map_decorations");
        CHECK(decTag != nullptr);
        const nbt::Tag *plus = decTag->get("+");
        CHECK(plus != nullptr);
        CHECK(plus->get("x") && static_cast<int>(plus->get("x")->asReal()) == 32);
        CHECK(plus->get("z") && static_cast<int>(plus->get("z")->asReal()) == 16);
      }
    }
  }
  CHECK(sawFilledMap);

  // 2. Cartographer ExplorerMap offers allocate real MapItemSavedData when World is provided.
  MerchantOffers offers;
  populateVillagerOffersForLevel(VillagerProfessionId::Cartographer,
                                 VillagerTypeId::Taiga, 2, offers, world.random,
                                 &world, Pos{0, 64, 0});
  bool sawPlainsVillageMap = false;
  for (const auto &offer : offers.offers) {
    if (offer.result.id() == "minecraft:filled_map" &&
        offer.result.components && offer.result.components->has(ComponentId::MapId)) {
      const MapItemSavedData *md =
          world.getMapData(*offer.result.components->get<ComponentId::MapId>());
      CHECK(md != nullptr && !md->decorations.empty());
      if (md->decorations.front().type == 28) // village_plains
        sawPlainsVillageMap = true;
    }
  }
  CHECK(sawPlainsVillageMap);
}

} // namespace

int main() {
  testExperienceOrbTryMergeToExisting();
  testItemEntityContainerAndBundleSpill();
  testCrossbowFireworkRocket();
  testMobBucketUseAllSixAquaticMobs();
  testMinecartCommandBlockAndDetectorOutput();
  testShapesChestCatAndRedstoneSounds();
  testWorldBorderDismountNeutralRulesSlimeAndFrog();
  testMooshroomAndBoggedShearing();
  testLootPredicatesAndNumberProviders();
  testExplorationMapFunctionAndCartographer();
  std::cout << "todo_loot_items_mobs: all tests passed\n";
  return 0;
}
