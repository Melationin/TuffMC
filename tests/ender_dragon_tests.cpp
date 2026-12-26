#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "ender_dragon_tests failed at line %d: %s\n", line,
                 expr);
    std::exit(1);
  }
}

#define ED_CHECK(cond) require((cond), #cond, __LINE__)

void loadArenaArea(World &world, int minChunk, int maxChunk) {
  for (int cx = minChunk; cx <= maxChunk; ++cx) {
    for (int cz = minChunk; cz <= maxChunk; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillEndFloor(World &world, int minX, int maxX, int y, int minZ, int maxZ) {
  loadArenaArea(world, (minX >> 4) - 1, (maxX >> 4) + 1);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, Blocks::END_STONE.defaultState(), 18);
    }
  }
  world.primeHeightmaps();
}

std::shared_ptr<ServerPlayer> makeSurvivalPlayer(World &world, Vec3 pos) {
  auto sp = std::make_shared<ServerPlayer>(world, pos);
  sp->creative = false;
  sp->spectator = false;
  return sp;
}

void testAll88MobsSupportedAndBaseTraits() {
  ED_CHECK(supportedMobTypeIds().size() == 89);
  ED_CHECK(isSupportedMobType("minecraft:ender_dragon"));

  World world;
  world.rules.spawnMobs = false;
  auto mob = createMob(world, "minecraft:ender_dragon");
  auto dragon = std::dynamic_pointer_cast<EnderDragon>(mob);
  ED_CHECK(dragon != nullptr);
  ED_CHECK(dragon->maxHealth() == 200.0f);
  ED_CHECK(dragon->health() == 200.0f);
  ED_CHECK(dragon->noPhysics);
  ED_CHECK(!dragon->isPickable());
  ED_CHECK(dragon->fireImmune());
  ED_CHECK(!dragon->canUsePortal(false));
  ED_CHECK(!dragon->removeWhenFarAway(100000.0));
  ED_CHECK(!dragon->addEffect(MobEffectInstance{MobEffectId::Poison, 200, 1}));
  ED_CHECK(!dragon->hasEffect(MobEffectId::Poison));
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::Hovering);
}

void testPartsDamageScalingAndSittingDefense() {
  World world;
  world.rules.spawnMobs = false;
  fillEndFloor(world, -32, 32, 63, -32, 32);

  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 20.5});
  world.addEntity(player);

  auto dragon = std::dynamic_pointer_cast<EnderDragon>(
      createMob(world, "minecraft:ender_dragon"));
  ED_CHECK(dragon != nullptr);
  dragon->setPos(0.5, 70.0, 0.5);
  dragon->phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
  world.addEntity(dragon);

  // Ticking updates 64-entry latency ring buffer and positions all 8 sub-parts.
  for (int t = 0; t < 5; ++t)
    world.tick();
  for (EnderDragonPart *part : dragon->subEntities()) {
    ED_CHECK(part != nullptr);
    ED_CHECK(part->id > 0);
    ED_CHECK(part->isPickable());
    ED_CHECK(part->is(*dragon));
  }
  ED_CHECK(!world.entitiesIn(dragon->head().boundingBox().inflate(0.5)).empty());

  // Non-player, non-explosion damage is ignored.
  dragon->setHealth(200.0f);
  dragon->invulnerableTime = 0;
  dragon->hurt(world, dragon->head(),
             DamageSource::fromKind(DamageKind::Magic), 20.0f);
  ED_CHECK(dragon->health() == 200.0f);

  // Head takes full damage from player.
  const DamageSource playerSrc = DamageSource::fromKind(
      DamageKind::PlayerAttack, player.get(), player.get());
  ED_CHECK(dragon->head().hurtServer(world, playerSrc, 20.0f));
  ED_CHECK(std::abs(dragon->health() - 180.0f) < 1.0e-4f);

  // Non-head part takes dmg / 4 + min(dmg, 1) -> 20 / 4 + 1 = 6.0f.
  dragon->invulnerableTime = 0;
  ED_CHECK(dragon->body().hurtServer(world, playerSrc, 20.0f));
  ED_CHECK(std::abs(dragon->health() - 174.0f) < 1.0e-4f);

  // Sitting phase deflects/ignites arrows and triggers Takeoff above 50 dmg.
  dragon->phaseManager().setPhase(EnderDragonPhaseId::SittingFlaming);
  auto arrow = std::make_shared<Arrow>();
  arrow->setOwner(player.get());
  arrow->setPos(dragon->head().position);
  world.addEntity(arrow);
  const DamageSource arrowSrc =
      DamageSource::fromKind(DamageKind::Projectile, player.get(), arrow.get());
  dragon->invulnerableTime = 0;
  ED_CHECK(!dragon->head().hurtServer(world, arrowSrc, 12.0f));
  ED_CHECK(std::abs(dragon->health() - 174.0f) < 1.0e-4f);
  ED_CHECK(arrow->remainingFireTicks > 0);

  // Sitting phase spawns AreaEffectCloud at flameTicks == 10.
  for (int t = 0; t < 12; ++t)
    world.tick();
  bool sawBreathCloud = false;
  for (const auto &ent : world.entities) {
    if (auto *cloud = dynamic_cast<AreaEffectCloud *>(ent.get())) {
      if (cloud->radius() >= 4.5f && cloud->duration() >= 180)
        sawBreathCloud = true;
    }
  }
  ED_CHECK(sawBreathCloud);

  // Accumulate > 50 dmg (0.25 * 200) across sitting hits -> Takeoff!
  dragon->invulnerableTime = 0;
  dragon->head().hurtServer(world, playerSrc, 30.0f);
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::SittingFlaming);
  dragon->invulnerableTime = 0;
  dragon->head().hurtServer(world, playerSrc, 25.0f);
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::Takeoff);
}

void testCrystalHealingDestructionAndWallBreaking() {
  World world;
  world.rules.spawnMobs = false;
  fillEndFloor(world, -32, 32, 63, -32, 32);

  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 24.5});
  world.addEntity(player);

  auto dragon = std::dynamic_pointer_cast<EnderDragon>(
      createMob(world, "minecraft:ender_dragon"));
  dragon->setPos(0.5, 70.0, 0.5);
  dragon->phaseManager().setPhase(EnderDragonPhaseId::Hovering);
  dragon->setHealth(150.0f);
  world.addEntity(dragon);

  auto crystal = std::make_shared<EndCrystal>(world, Vec3{20.5, 70.0, 0.5});
  world.addEntity(crystal);
  dragon->setNearestCrystal(crystal);

  // Heals +1 HP every 10 ticks while linked crystal survives.
  const float beforeHeal = dragon->health();
  for (int t = 0; t < 20; ++t)
    world.tick();
  ED_CHECK(dragon->health() > beforeHeal);

  // Destroying linked crystal deals 10.0f explosion damage to head.
  const float beforeDestroy = dragon->health();
  dragon->invulnerableTime = 0;
  const DamageSource pSrc = DamageSource::fromKind(
      DamageKind::PlayerAttack, player.get(), player.get());
  ED_CHECK(crystal->hurtServer(world, pSrc, 1.0f));
  ED_CHECK(crystal->isRemoved());
  ED_CHECK(std::abs((beforeDestroy - dragon->health()) - 10.0f) < 1.0e-4f);

  // checkWalls: destroys stone/planks under mobGriefing, spares obsidian/bedrock/end_stone.
  dragon->setPos(0.5, 64.0, 0.5);
  const Pos breakPos{0, 65, 0};
  const Pos immunePos{1, 65, 0};
  world.setBlock(breakPos, Blocks::OAK_PLANKS.defaultState(), 3);
  world.setBlock(immunePos, Blocks::OBSIDIAN.defaultState(), 3);
  world.rules.mobGriefing = false;
  world.tick();
  ED_CHECK(world.getBlock(breakPos).is(Blocks::OAK_PLANKS));
  ED_CHECK(world.getBlock(immunePos).is(Blocks::OBSIDIAN));

  world.rules.mobGriefing = true;
  world.tick();
  ED_CHECK(isAirState(world.getBlock(breakPos)));
  ED_CHECK(world.getBlock(immunePos).is(Blocks::OBSIDIAN));
}

void testDragonFireballAndStrafePhase() {
  World world;
  world.rules.spawnMobs = false;
  fillEndFloor(world, -32, 32, 63, -32, 32);

  auto dragon = std::dynamic_pointer_cast<EnderDragon>(
      createMob(world, "minecraft:ender_dragon"));
  dragon->setPos(0.5, 75.0, 0.5);
  world.addEntity(dragon);

  // Direct DragonFireball properties & impact -> AreaEffectCloud (3->7 over 600t).
  auto fb = std::make_shared<DragonFireball>(world, *dragon,
                                             Vec3{0.0, -1.0, 0.0});
  fb->setPos(0.5, 66.0, 0.5);
  fb->oldPosition = fb->position;
  ED_CHECK(!fb->shouldBurn());
  ED_CHECK(!fb->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack), 5.0f));
  world.addEntity(fb);

  for (int t = 0; t < 15 && !fb->isRemoved(); ++t)
    world.tick();
  ED_CHECK(fb->isRemoved());

  std::shared_ptr<AreaEffectCloud> cloud;
  for (const auto &ent : world.entities) {
    if (auto c = std::dynamic_pointer_cast<AreaEffectCloud>(ent)) {
      cloud = c;
      break;
    }
  }
  ED_CHECK(cloud != nullptr);
  ED_CHECK(std::abs(cloud->radius() - 3.0f) < 0.05f);
  ED_CHECK(cloud->duration() == 600);
  ED_CHECK(std::abs(cloud->radiusPerTick() - (4.0f / 600.0f)) < 1.0e-5f);
  ED_CHECK(std::abs(cloud->potionDurationScale() - 0.25f) < 1.0e-5f);

  // StrafePlayer phase fires a DragonFireball toward a visible player target.
  auto strafeTarget = makeSurvivalPlayer(world, Vec3{0.5, 75.0, -25.0});
  world.addEntity(strafeTarget);
  dragon->setPos(0.5, 75.0, 0.5);
  dragon->yaw = 0.0f;
  dragon->phaseManager().setPhase(EnderDragonPhaseId::StrafePlayer);
  dragon->phaseManager().setStrafeTarget(world, strafeTarget.get());
  bool firedDragonFireball = false;
  for (int t = 0; t < 20; ++t) {
    world.tick();
    for (const auto &ent : world.entities) {
      if (dynamic_cast<DragonFireball *>(ent.get()) != nullptr) {
        firedDragonFireball = true;
        break;
      }
    }
    if (firedDragonFireball)
      break;
  }
  ED_CHECK(firedDragonFireball);
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::HoldingPattern);

  // NBT round-trip for DragonFireball and EnderDragon.
  dragon->phaseManager().setPhase(EnderDragonPhaseId::SittingScanning);
  dragon->setDragonDeathTime(42);
  std::string err;
  const nbt::Tag fbTag = entity_codec::encodeEntityNbt(*fb, err);
  ED_CHECK(err.empty());
  auto fbDec = entity_codec::decodeEntityNbt(world, fbTag);
  ED_CHECK(fbDec.status == entity_codec::DecodeStatus::Ok &&
           dynamic_cast<DragonFireball *>(fbDec.entity.get()) != nullptr);

  const nbt::Tag edTag = entity_codec::encodeEntityNbt(*dragon, err);
  ED_CHECK(err.empty());
  auto edDec = entity_codec::decodeEntityNbt(world, edTag);
  auto *d2 = dynamic_cast<EnderDragon *>(edDec.entity.get());
  ED_CHECK(edDec.status == entity_codec::DecodeStatus::Ok && d2 != nullptr);
  ED_CHECK(d2->currentPhaseId() == EnderDragonPhaseId::SittingScanning);
  ED_CHECK(d2->dragonDeathTime() == 42);
}

void testFlightNodeSelectionAndPaths() {
  World world;
  loadArenaArea(world, -6, 6);
  EndDragonFight fight;
  EnderDragon dragon;
  dragon.setDragonFight(&fight);
  ED_CHECK(dragon.findClosestNode(world, 60, 73, 0) == 12);
  ED_CHECK(!dragon.findPath(world, 12, 0, std::nullopt));
  ED_CHECK(!dragon.findPath(world, 12, 0, Pos{1, 64, 2}));
  auto same = dragon.findPath(world, 12, 12, std::nullopt);
  ED_CHECK(same && same->nodes.size() == 1);
  const Pos podium{0, 65, 0};
  auto landing = dragon.findPath(world, 12, 12, podium);
  ED_CHECK(landing && landing->nodes.size() == 2 && landing->nodes.back() == podium);

  const auto spike = endSpikesForSeed(world.randomSequenceSeed()).front();
  auto crystal = std::make_shared<EndCrystal>(
      world, Vec3{spike.centerX + 0.5, spike.height + 1.0, spike.centerZ + 0.5});
  world.addEntity(crystal);
  fight.updateCrystalCount(world);
  ED_CHECK(fight.aliveCrystals() == 1);
  ED_CHECK(dragon.findClosestNode(world, 60, 73, 0) == 0);
  auto outward = dragon.findPath(world, 12, 0, std::nullopt);
  ED_CHECK(outward && outward->nodes.back().x == 60);
  crystal->discard();
  fight.updateCrystalCount(world);
  ED_CHECK(dragon.findClosestNode(world, 60, 73, 0) == 12);
}

void testLandingApproachTargeting() {
  World world;
  world.rules.spawnMobs = false;
  loadArenaArea(world, -10, 10);
  world.setBlock({0, 64, 0}, Blocks::BEDROCK.defaultState(), 18);
  world.primeHeightmaps();
  auto dragon = std::make_shared<EnderDragon>();
  dragon->setPos(-40, 73, 0);
  world.addEntity(dragon);
  auto player = makeSurvivalPlayer(world, {140, 65, 0});
  world.addEntity(player);
  // A distant player east of the podium makes the dragon approach from
  // the west, where it already is. The only remaining waypoint is the egg.
  auto approach = [&] {
    dragon->phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
    dragon->phaseManager().setPhase(EnderDragonPhaseId::LandingApproach);
    dragon->phaseManager().currentPhase().doServerTick(world);
    return dragon->currentPhaseId();
  };
  ED_CHECK(approach() == EnderDragonPhaseId::Landing);
  player->setPos(10, 65, 0);
  for (int y = 60; y < 90; ++y)
    world.setBlock({-10, y, 0}, Blocks::OBSIDIAN.defaultState(), 18);
  ED_CHECK(!dragon->hasLineOfSight(world, *player));
  ED_CHECK(approach() == EnderDragonPhaseId::Landing);
  player->creative = true;
  ED_CHECK(approach() == EnderDragonPhaseId::LandingApproach);
}

void testFightFirstKillSecondKillRespawnAndPersistence() {
  World world(endDimensionType(), 65536, "minecraft:the_end");
  world.rules.spawnMobs = false;
  world.setSeed(123456789ULL);
  fillEndFloor(world, -32, 32, 63, -32, 32);

  EndDragonFight *fight = world.dragonFight();
  ED_CHECK(fight != nullptr);
  fight->skipArenaLoadedCheck(true);
  ED_CHECK(fight->gateways().size() == 20);

  auto player = makeSurvivalPlayer(world, Vec3{0.5, 64.0, 20.5});
  world.addEntity(player);

  // Tick once so fight scans state, builds exit podium, and spawns EnderDragon at (0, 128, 0).
  for (int t = 0; t < 5; ++t)
    world.tick();
  ED_CHECK(!fight->isDragonKilled());
  ED_CHECK(fight->dragonUuid().has_value());
  ED_CHECK(fight->exitPortalLocation().has_value());

  std::shared_ptr<EnderDragon> dragon;
  for (const auto &ent : world.entities) {
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(ent)) {
      if (d->uuid == *fight->dragonUuid()) {
        dragon = d;
        break;
      }
    }
  }
  ED_CHECK(dragon != nullptr);
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::HoldingPattern);

  // Kill the dragon via head damage -> Dying phase -> reaches podium -> 200t death -> 12000 XP, portal, egg, gateway.
  dragon->setPos(0.5, 68.0, 0.5);
  const DamageSource pSrc = DamageSource::fromKind(
      DamageKind::PlayerAttack, player.get(), player.get());
  dragon->hurt(world, dragon->head(), pSrc, 250.0f);
  ED_CHECK(dragon->currentPhaseId() == EnderDragonPhaseId::Dying);

  for (int t = 0; t < 240 && !fight->isDragonKilled(); ++t)
    world.tick();
  ED_CHECK(fight->isDragonKilled());
  ED_CHECK(fight->hasPreviouslyKilledDragon());
  ED_CHECK(fight->gateways().size() == 19);

  int firstKillXp = 0;
  for (const auto &ent : world.entities) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(ent.get()))
      firstKillXp += orb->xpValue * orb->count;
  }
  ED_CHECK(firstKillXp == 12000);

  // Verify exit portal blocks + Dragon Egg placed on first kill.
  const Pos portalPos = *fight->exitPortalLocation();
  ED_CHECK(world.getBlock(Pos{portalPos.x + 1, portalPos.y, portalPos.z})
               .is(Blocks::END_PORTAL));
  bool foundEgg = false;
  Pos eggPos{};
  for (int y = portalPos.y; y <= portalPos.y + 8; ++y) {
    const Pos p{portalPos.x, y, portalPos.z};
    if (world.getBlock(p).is(Blocks::DRAGON_EGG)) {
      foundEgg = true;
      eggPos = p;
      break;
    }
  }
  ED_CHECK(foundEgg);

  // Remove the egg, clear XP orbs, and place 4 EndCrystals via item use on cardinal podium rim sides.
  world.setBlock(eggPos, Blocks::AIR.defaultState(), 3);
  for (const auto &ent : world.entities) {
    if (dynamic_cast<ExperienceOrb *>(ent.get()) != nullptr)
      ent->discard();
  }

  const Pos center{portalPos.x, portalPos.y + 1, portalPos.z};
  for (Direction dir :
       {Direction::North, Direction::East, Direction::South, Direction::West}) {
    const Pos c = center.relative(dir).relative(dir).relative(dir);
    const Pos rim{c.x, c.y - 1, c.z};
    ItemStack crystalItem = itemStack(Items::END_CRYSTAL, 1);
    ItemUseOnParams up;
    up.clickedPos = rim;
    up.clickedFace = Direction::Up;
    up.player = player.get();
    up.creative = false;
    const auto res = useItemOnBlock(world, crystalItem, up);
    ED_CHECK(res.outcome == InteractionOutcome::Success);
  }
  ED_CHECK(fight->isRespawning());
  ED_CHECK(fight->respawnStage() == DragonRespawnStage::Start);
  world.tick();
  ED_CHECK(fight->respawnStage() ==
           DragonRespawnStage::PreparingToSummonPillars);

  // Tick through full 4-crystal respawn animation (100t prep + 400t 10 pillars + 100t summon = ~605t).
  for (int t = 0; t < 700 && fight->isRespawning(); ++t)
    world.tick();
  ED_CHECK(!fight->isRespawning());
  ED_CHECK(!fight->isDragonKilled());
  ED_CHECK(fight->dragonUuid().has_value());

  std::shared_ptr<EnderDragon> dragon2;
  for (const auto &ent : world.entities) {
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(ent)) {
      if (d->uuid == *fight->dragonUuid()) {
        dragon2 = d;
        break;
      }
    }
  }
  ED_CHECK(dragon2 != nullptr);

  // Second kill gives 500 XP, consumes another gateway, and does NOT place another Dragon Egg.
  dragon2->setPos(0.5, 68.0, 0.5);
  dragon2->hurt(world, dragon2->head(), pSrc, 250.0f);
  for (int t = 0; t < 240 && !fight->isDragonKilled(); ++t)
    world.tick();
  ED_CHECK(fight->isDragonKilled());
  ED_CHECK(fight->gateways().size() == 18);
  ED_CHECK(!world.getBlock(eggPos).is(Blocks::DRAGON_EGG));

  int secondKillXp = 0;
  for (const auto &ent : world.entities) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(ent.get()))
      secondKillXp += orb->xpValue * orb->count;
  }
  ED_CHECK(secondKillXp == 500);

  // EndDragonFight NBT & level.dat DragonFight round-trip.
  const nbt::Tag dfTag = fight->saveNbt();
  EndDragonFight restored;
  restored.loadNbt(dfTag);
  ED_CHECK(restored.isDragonKilled() == fight->isDragonKilled());
  ED_CHECK(restored.hasPreviouslyKilledDragon() ==
           fight->hasPreviouslyKilledDragon());
  ED_CHECK(restored.gateways() == fight->gateways());
  ED_CHECK(restored.exitPortalLocation() == fight->exitPortalLocation());
  ED_CHECK(restored.dragonUuid() == fight->dragonUuid());

  const std::filesystem::path tmpWorld =
      std::filesystem::temp_directory_path() / "tuff_dragon_fight_leveldat";
  std::filesystem::remove_all(tmpWorld);
  ED_CHECK(ensureWorldDirectory(tmpWorld, 123456789LL));
  WorldMetadata meta = loadWorldMetadata(tmpWorld);
  setWorldMetadataDragonFight(meta, dfTag);
  saveWorldMetadata(tmpWorld, meta);
  const WorldMetadata meta2 = loadWorldMetadata(tmpWorld);
  ED_CHECK(meta2.dragonFight.has_value());
  EndDragonFight restoredFromLevel;
  restoredFromLevel.loadNbt(*meta2.dragonFight);
  ED_CHECK(restoredFromLevel.isDragonKilled() == fight->isDragonKilled());
  ED_CHECK(restoredFromLevel.hasPreviouslyKilledDragon() ==
           fight->hasPreviouslyKilledDragon());
  ED_CHECK(restoredFromLevel.gateways() == fight->gateways());
  std::filesystem::remove_all(tmpWorld);
}

void testS5DP0DragonRespawnSummonedPortalScanAndArenaReadiness() {
  // S5D-P0-10 + S5D-P0-11:
  // 1) findExitPortal discovers an off-center active exit portal via EndPortal BEs.
  // 2) respawnDragon repeatedly finds and clears ALL matching exit portal podiums.
  // 3) setRespawnStage(End) dispatches summonedEntityObserver for nearby players.
  {
    World world(0, 256);
    world.setDimension(endDimensionType(), "minecraft:the_end");
    loadArenaArea(world, -8, 8);
    fillEndFloor(world, -32, 32, 63, -32, 32);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 66.0, 12.5},
                                                 "DragonSummoner");
    world.addEntity(player);

    std::vector<std::pair<std::array<std::int32_t, 4>, std::string>> summoned;
    world.observers().summonedEntityObserver =
        [&](const std::array<std::int32_t, 4> &uuid, std::string_view typeId) {
          summoned.emplace_back(uuid, std::string(typeId));
        };

    // Off-center active portal at (20, 64, 16) discovered via EndPortal BE scan.
    const Pos offCenter{20, 64, 16};
    placeEndPodium(world, offCenter, true);
    {
      EndDragonFight offFight;
      offFight.init(world, 777LL, Pos{0, 0, 0});
      ED_CHECK(!offFight.exitPortalLocation().has_value());
      ED_CHECK(offFight.findExitPortal(world));
      ED_CHECK(offFight.exitPortalLocation().has_value() &&
               (*offFight.exitPortalLocation() == offCenter));
    }

    // Place a second active portal at (0, 64, 0) as well; respawnDragon must
    // clear BOTH podiums before rebuilding the single inactive portal at (0, 64, 0).
    const Pos centerPodium{0, 64, 0};
    placeEndPodium(world, centerPodium, true);

    EndDragonFight fight;
    fight.init(world, 777LL, Pos{0, 0, 0});
    fight.skipArenaLoadedCheck(true);
    fight.setNeedsStateScanning(false);
    fight.setDragonKilledFlag(true);
    fight.setPreviouslyKilledDragon(true);
    fight.setExitPortalLocation(centerPodium);

    // Place 4 respawn crystals around centerPodium.
    const Pos crystalCenter{centerPodium.x, centerPodium.y + 1, centerPodium.z};
    for (Direction dir :
         {Direction::North, Direction::East, Direction::South, Direction::West}) {
      const Pos c = crystalCenter.relative(dir).relative(dir).relative(dir);
      auto crystal = std::make_shared<EndCrystal>(
          world, Vec3{c.x + 0.5, static_cast<double>(c.y), c.z + 0.5});
      world.addEntity(crystal);
    }

    fight.tryRespawn(world);
    ED_CHECK(fight.isRespawning());
    // Off-center podium must have been cleared to end_stone!
    ED_CHECK(world.getBlock(offCenter).is(Blocks::END_STONE));
    ED_CHECK(world.getBlock(Pos{offCenter.x + 1, offCenter.y, offCenter.z})
                 .is(Blocks::END_STONE));
    // Primary podium rebuilt inactive (bedrock pillar, air interior).
    ED_CHECK(world.getBlock(centerPodium).is(Blocks::BEDROCK));
    ED_CHECK(world.getBlock(Pos{centerPodium.x + 1, centerPodium.y, centerPodium.z})
                 .isAir());

    // Complete respawn -> summonedEntityObserver fired for DragonSummoner.
    fight.setRespawnStage(world, DragonRespawnStage::End);
    ED_CHECK(!fight.isRespawning());
    ED_CHECK(summoned.size() == 1);
    ED_CHECK(summoned[0].first == player->uuid);
    ED_CHECK(summoned[0].second == "minecraft:ender_dragon");
  }

  // S5D-P0-12: isArenaLoaded gates on outer row z == 8 blockEventPositionReady
  // AND central 3x3 chunkEntitiesLoaded before scanning state / spawning dragon.
  {
    World world(0, 256);
    world.setDimension(endDimensionType(), "minecraft:the_end");
    loadArenaArea(world, -8, 8);
    fillEndFloor(world, -16, 16, 63, -16, 16);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 66.0, 10.5},
                                                 "ArenaWatcher");
    world.addEntity(player);

    bool outerRowReady = true;
    bool centerEntitiesReady = false;
    world.observers().blockEventPositionReady = [&](Pos pos) {
      if ((pos.z >> 4) == 8 && (pos.x >> 4) == 8)
        return outerRowReady;
      return true;
    };
    world.observers().chunkEntitiesLoaded = [&](int cx, int cz) {
      if (cx == 1 && cz == -1)
        return centerEntitiesReady;
      return true;
    };

    EndDragonFight fight;
    fight.init(world, 999LL, Pos{0, 0, 0});
    // Central 3x3 entity data not ready -> must NOT scan or spawn dragon.
    fight.tick(world);
    ED_CHECK(fight.needsStateScanning());
    ED_CHECK(!fight.dragonUuid().has_value());

    // Central 3x3 ready, but outer row (8, 8) not BLOCK_TICKING -> still blocked.
    centerEntitiesReady = true;
    outerRowReady = false;
    fight.tick(world);
    ED_CHECK(fight.needsStateScanning());
    ED_CHECK(!fight.dragonUuid().has_value());

    // Both ready -> scanState runs and spawns the dragon.
    outerRowReady = true;
    fight.tick(world);
    ED_CHECK(!fight.needsStateScanning());
    ED_CHECK(fight.dragonUuid().has_value());
  }
}

} // namespace

int main() {
  testFlightNodeSelectionAndPaths();
  testLandingApproachTargeting();
  testAll88MobsSupportedAndBaseTraits();
  testPartsDamageScalingAndSittingDefense();
  testCrystalHealingDestructionAndWallBreaking();
  testDragonFireballAndStrafePhase();
  testFightFirstKillSecondKillRespawnAndPersistence();
  testS5DP0DragonRespawnSummonedPortalScanAndArenaReadiness();
  std::cout << "ender_dragon_tests: all tests passed!\n";
  return 0;
}
