#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"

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
    std::fprintf(stderr, "boss_and_warden_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define BW_CHECK(cond) require((cond), #cond, __LINE__)

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
}

std::vector<std::shared_ptr<Entity>> findByType(World &world,
                                                std::string_view typeId) {
  std::vector<std::shared_ptr<Entity>> out;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->typeName() == typeId)
      out.push_back(e);
  }
  return out;
}

// ===========================================================================
// 1. ElderGuardian
// ===========================================================================
void testGuardianThorns() {
  World world;
  loadArea(world, -2, 2, -2, 2);
  for (const char *type : {"minecraft:guardian", "minecraft:elder_guardian"}) {
    for (auto kind : {DamageKind::MobAttack, DamageKind::Thorns,
                      DamageKind::Magic, DamageKind::Explosion}) {
      for (bool moving : {false, true}) {
        auto guardian = std::dynamic_pointer_cast<Guardian>(createMob(world, type));
        auto attacker = createMob(world, "minecraft:pig");
        BW_CHECK(guardian && attacker);
        guardian->setPos(0.5, 64.0, 0.5);
        attacker->setPos(1.5, 64.0, 0.5);
        world.addEntity(guardian);
        world.addEntity(attacker);
        guardian->setMoving(moving);
        const float hp = attacker->health();
        const float targetHp = guardian->health();
        BW_CHECK(guardian->hurtServer(
            world, DamageSource::fromKind(kind, attacker.get()), 1.0f));
        BW_CHECK(guardian->health() < targetHp);
        const auto *hit = attacker->getLastDamageSource(world);
        if (!moving && kind == DamageKind::MobAttack) {
          BW_CHECK(attacker->health() == hp - 2.0f);
          BW_CHECK(hit && hit->kind == DamageKind::Thorns);
          BW_CHECK(hit->directEntity == guardian.get());
          BW_CHECK(hit->causingEntity == guardian.get());
        } else {
          BW_CHECK(attacker->health() == hp && !hit);
        }
        guardian->discard();
        attacker->discard();
      }
    }
  }
}

void testElderGuardian() {
  World world;
  world.difficulty = Difficulty::Normal;
  loadArea(world, -64, 64, -64, 64);

  auto mob = createMob(world, "minecraft:elder_guardian");
  auto elder = std::dynamic_pointer_cast<ElderGuardian>(mob);
  BW_CHECK(elder != nullptr);
  BW_CHECK(elder->typeName() == "minecraft:elder_guardian");
  BW_CHECK(elder->maxHealth() == 80.0f);
  BW_CHECK(elder->health() == 80.0f);
  BW_CHECK(std::abs(elder->attributeValue(AttributeId::MovementSpeed) - 0.3) <
           1e-6);
  BW_CHECK(std::abs(elder->attributeValue(AttributeId::AttackDamage) - 8.0) <
           1e-6);
  BW_CHECK(std::abs(elder->attributeValue(AttributeId::FollowRange) - 16.0) <
           1e-6);
  BW_CHECK(elder->isPersistenceRequired());
  BW_CHECK(elder->getAttackDuration() == 60);

  auto guard = std::dynamic_pointer_cast<Guardian>(
      createMob(world, "minecraft:guardian"));
  BW_CHECK(guard != nullptr && guard->getAttackDuration() == 80);

  elder->setPos(0.5, 64.0, 0.5);
  world.addEntity(elder);

  auto nearSurvival = std::make_shared<ServerPlayer>(world);
  nearSurvival->creative = false;
  nearSurvival->setPos(20.5, 64.0, 0.5);
  world.addEntity(nearSurvival);

  auto nearCreative = std::make_shared<ServerPlayer>(world);
  nearCreative->creative = true;
  nearCreative->setPos(10.5, 64.0, 0.5);
  world.addEntity(nearCreative);

  auto farSurvival = std::make_shared<ServerPlayer>(world);
  farSurvival->creative = false;
  farSurvival->setPos(55.0, 64.0, 0.5);
  world.addEntity(farSurvival);

  auto keptSurvival = std::make_shared<ServerPlayer>(world);
  keptSurvival->creative = false;
  keptSurvival->setPos(15.5, 64.0, 0.5);
  keptSurvival->addEffect(
      MobEffectInstance(MobEffectId::MiningFatigue, 1500, 2, false, false));
  world.addEntity(keptSurvival);

  // Advance to `(tickCount + id) % 1200 == 0`.
  elder->tickCount = 1200 - (elder->id % 1200);
  elder->customServerAiStep(world);

  const MobEffectInstance *mf =
      nearSurvival->getEffect(MobEffectId::MiningFatigue);
  BW_CHECK(mf != nullptr);
  BW_CHECK(mf->amplifier == 2); // Mining Fatigue III
  BW_CHECK(mf->duration == 6000);
  BW_CHECK(!nearCreative->hasEffect(MobEffectId::MiningFatigue));
  BW_CHECK(!farSurvival->hasEffect(MobEffectId::MiningFatigue));
  const MobEffectInstance *keptMf =
      keptSurvival->getEffect(MobEffectId::MiningFatigue);
  BW_CHECK(keptMf != nullptr && keptMf->duration == 1500);

  // Short Mining Fatigue III (<= 1199t) IS refreshed to 6000t.
  nearSurvival->addEffect(
      MobEffectInstance(MobEffectId::MiningFatigue, 900, 2, false, false));
  elder->customServerAiStep(world);
  BW_CHECK(nearSurvival->getEffect(MobEffectId::MiningFatigue)->duration ==
           6000);

  // Thorns recoil when spikes are extended (not moving) on direct hit.
  elder->setMoving(false);
  const float beforeAttackerHp = nearSurvival->health();
  DamageSource melee =
      DamageSource::fromKind(DamageKind::PlayerAttack, nearSurvival.get());
  BW_CHECK(elder->hurtServer(world, melee, 1.0f));
  BW_CHECK(nearSurvival->health() < beforeAttackerHp);

  // NBT round-trip preserves ElderGuardian state.
  elder->setHealth(42.0f);
  std::string err;
  const nbt::Tag saved = entity_codec::encodeEntityNbt(*elder, err);
  BW_CHECK(err.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, saved);
  BW_CHECK(decoded.status == entity_codec::DecodeStatus::Ok &&
           decoded.entity != nullptr);
  auto elder2 = std::dynamic_pointer_cast<ElderGuardian>(decoded.entity);
  BW_CHECK(elder2 != nullptr);
  BW_CHECK(elder2->maxHealth() == 80.0f);
  BW_CHECK(std::abs(elder2->health() - 42.0f) < 0.01f);
  BW_CHECK(elder2->getAttackDuration() == 60);

  // Killed by player -> drops wet sponge.
  DamageSource lethal =
      DamageSource::fromKind(DamageKind::PlayerAttack, nearSurvival.get());
  elder->hurtServer(world, lethal, 500.0f);
  for (int i = 0; i < 25; ++i)
    elder->tick(world);
  bool foundWetSponge = false;
  for (const auto &e : world.entities) {
    if (auto *item = dynamic_cast<ItemEntity *>(e.get())) {
      if (item->item.id() == "minecraft:wet_sponge")
        foundWetSponge = true;
    }
  }
  BW_CHECK(foundWetSponge);
}

// ===========================================================================
// 2. WitherBoss + WitherSkull + WitherSkullBlock
// ===========================================================================
void testWitherBossAndSkull() {
  World world;
  world.difficulty = Difficulty::Hard;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  // Summon pattern: 4 SOUL_SAND in T-shape + 3 WITHER_SKELETON_SKULL on top.
  world.setBlock(Pos{0, 64, 0}, Blocks::SOUL_SAND.defaultState(), 3);
  world.setBlock(Pos{0, 65, 0}, Blocks::SOUL_SAND.defaultState(), 3);
  world.setBlock(Pos{-1, 65, 0}, Blocks::SOUL_SAND.defaultState(), 3);
  world.setBlock(Pos{1, 65, 0}, Blocks::SOUL_SAND.defaultState(), 3);
  world.setBlock(Pos{-1, 66, 0}, Blocks::WITHER_SKELETON_SKULL.defaultState(), 3);
  world.setBlock(Pos{0, 66, 0}, Blocks::WITHER_SKELETON_SKULL.defaultState(), 3);
  world.setBlock(Pos{1, 66, 0}, Blocks::WITHER_SKELETON_SKULL.defaultState(), 3);

  auto withers = findByType(world, "minecraft:wither");
  BW_CHECK(withers.size() == 1);
  auto wither = std::dynamic_pointer_cast<WitherBoss>(withers[0]);
  BW_CHECK(wither != nullptr);
  BW_CHECK(world.getBlock(Pos{0, 64, 0}).isAir());
  BW_CHECK(world.getBlock(Pos{0, 66, 0}).isAir());
  BW_CHECK(wither->maxHealth() == 300.0f);
  BW_CHECK(wither->getInvulnerableTicks() == 220);
  BW_CHECK(std::abs(wither->health() - 100.0f) < 0.01f);
  BW_CHECK(wither->isInvertedHealAndHarm());

  // Cannot take normal damage while invulnerable.
  BW_CHECK(!wither->hurtServer(world, DamageSource::fromKind(DamageKind::Attack),
                              25.0f));
  BW_CHECK(std::abs(wither->health() - 100.0f) < 0.01f);

  // Immune to regular mob effects (Poison / Wither / Regeneration).
  BW_CHECK(!wither->addEffect(MobEffectInstance(MobEffectId::Poison, 200, 1)));
  BW_CHECK(!wither->addEffect(MobEffectInstance(MobEffectId::Wither, 200, 1)));

  // Track SOUND_WITHER_BOSS_SPAWN (1023) at end of 220-tick invuln countdown.
  int spawnSoundCount = 0;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    if (ev.type == LevelEvents::SOUND_WITHER_BOSS_SPAWN)
      ++spawnSoundCount;
  };

  wither->setNoGravity(true);
  for (int i = 0; i < 220; ++i)
    world.tick();
  BW_CHECK(wither->getInvulnerableTicks() == 0);
  BW_CHECK(spawnSoundCount == 1);
  BW_CHECK(wither->health() == 300.0f);
  BW_CHECK(world.getBlock(Pos{0, 63, 0}).isAir());

  // Reset Wither position cleanly to (0.5, 64, 0.5), surround with stone + bedrock.
  wither->setPos(0.5, 64.0, 0.5);
  wither->setDeltaMovement(0.0, 0.0, 0.0);
  for (int x = -3; x <= 3; ++x)
    for (int z = -3; z <= 3; ++z)
      world.setBlock(Pos{x, 65, z}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{0, 64, 1}, Blocks::BEDROCK.defaultState(), 3);

  // Half-HP armored phase: hurt down to ~142 HP -> isPowered() -> immune to arrows.
  wither->setHealth(200.0f);
  auto arrowBefore = std::make_shared<Arrow>();
  arrowBefore->setPos(wither->position);
  DamageSource arrowSrc =
      DamageSource::fromKind(DamageKind::Projectile, nullptr, arrowBefore.get());
  arrowSrc.isProjectile = true;
  arrowSrc.noKnockback = true;
  BW_CHECK(wither->hurtServer(world, arrowSrc, 60.0f));
  BW_CHECK(wither->isPowered());
  BW_CHECK(wither->destroyBlocksTick() == 20);

  std::vector<Pos> breaks;
  world.observers().gameEventObserver =
      [&](GameEventId event, Vec3 pos, const GameEventContext &ctx) {
        if (event != GameEventId::BlockDestroy || ctx.sourceEntity != wither.get())
          return;
        BW_CHECK(ctx.affectedState && ctx.affectedState->is(Blocks::STONE));
        const Pos p{static_cast<int>(std::floor(pos.x)),
                    static_cast<int>(std::floor(pos.y)),
                    static_cast<int>(std::floor(pos.z))};
        BW_CHECK(world.getBlock(p).isAir());
        breaks.push_back(p);
      };
  for (int i = 0; i < 20; ++i)
    world.tick();
  world.observers().gameEventObserver = {};
  BW_CHECK(wither->destroyBlocksTick() == 0);
  BW_CHECK(breaks.size() == 9);
  for (int i = 0; i < 9; ++i)
    BW_CHECK((breaks[i] == Pos{i % 3 - 1, 65, i / 3 - 1}));
  const Pos breakPos = wither->blockPosition();
  BW_CHECK(world.getBlock(Pos{breakPos.x, 65, breakPos.z}).isAir());
  BW_CHECK(world.getBlock(Pos{0, 64, 1}).is(Blocks::BEDROCK));

  // While powered (<= 150 HP), arrows & WindCharge deal no damage!
  const float hpPowered = wither->health();
  auto arrowAfter = std::make_shared<Arrow>();
  DamageSource arrowSrc2 =
      DamageSource::fromKind(DamageKind::Projectile, nullptr, arrowAfter.get());
  arrowSrc2.isProjectile = true;
  BW_CHECK(!wither->hurtServer(world, arrowSrc2, 20.0f));
  BW_CHECK(wither->health() == hpPowered);

  auto windCharge = std::make_shared<WindCharge>();
  DamageSource windSrc =
      DamageSource::fromKind(DamageKind::Projectile, nullptr, windCharge.get());
  windSrc.isProjectile = true;
  BW_CHECK(!wither->hurtServer(world, windSrc, 20.0f));

  // WitherSkull firing + Wither II effect on Hard + dangerous skull block break.
  auto strongMob = std::make_shared<IronGolem>("minecraft:iron_golem");
  strongMob->setPos(12.5, 64.0, 5.5);
  world.addEntity(strongMob);
  wither->performRangedAttack(world, 0, strongMob->position.x,
                              strongMob->position.y + 1.0,
                              strongMob->position.z, false);
  auto skulls = findByType(world, "minecraft:wither_skull");
  BW_CHECK(!skulls.empty());
  auto skull = std::dynamic_pointer_cast<WitherSkull>(skulls.back());
  BW_CHECK(skull != nullptr && !skull->isDangerous());
  // Place skull just outside the 1.4-wide IronGolem's -X face for entry-face AABB.clip.
  skull->setPos(strongMob->position + Vec3{-1.0, 1.0, 0.0});
  skull->deltaMovement = Vec3{0.5, 0.0, 0.0};
  for (int i = 0; i < 4 && !skull->isRemoved(); ++i)
    skull->tick(world);
  const MobEffectInstance *wEff = strongMob->getEffect(MobEffectId::Wither);
  BW_CHECK(wEff != nullptr && wEff->amplifier == 1 && wEff->duration == 800);

  // Dangerous skull breaks high blast-resistance END_STONE whereas normal skull does not.
  loadArea(world, -32, 32, -32, 32);
  world.setBlock(Pos{25, 64, 25}, Blocks::END_STONE.defaultState(), 3);
  world.setBlock(Pos{-25, 64, -25}, Blocks::END_STONE.defaultState(), 3);
  auto normalSkull = std::make_shared<WitherSkull>();
  normalSkull->setDangerous(false);
  normalSkull->setPos(25.5, 65.2, 25.5);
  normalSkull->deltaMovement = Vec3{0.0, -0.5, 0.0};
  world.addEntity(normalSkull);
  for (int i = 0; i < 4 && !normalSkull->isRemoved(); ++i)
    normalSkull->tick(world);
  BW_CHECK(world.getBlock(Pos{25, 64, 25}).is(Blocks::END_STONE));

  auto blueSkull = std::make_shared<WitherSkull>();
  blueSkull->setDangerous(true);
  blueSkull->setPos(-24.5, 65.2, -24.5);
  blueSkull->deltaMovement = Vec3{0.0, -0.5, 0.0};
  world.addEntity(blueSkull);
  for (int i = 0; i < 4 && !blueSkull->isRemoved(); ++i)
    blueSkull->tick(world);
  BW_CHECK(blueSkull->isRemoved());
  BW_CHECK(world.getBlock(Pos{-25, 64, -25}).isAir());

  // NBT round-trip for WitherBoss (Invul) & WitherSkull (dangerous).
  wither->setInvulnerableTicks(77);
  std::string wErr;
  const nbt::Tag wTag = entity_codec::encodeEntityNbt(*wither, wErr);
  BW_CHECK(wErr.empty());
  auto wDecoded = entity_codec::decodeEntityNbt(world, wTag);
  BW_CHECK(wDecoded.status == entity_codec::DecodeStatus::Ok &&
           wDecoded.entity != nullptr);
  auto w2 = std::dynamic_pointer_cast<WitherBoss>(wDecoded.entity);
  BW_CHECK(w2 != nullptr && w2->getInvulnerableTicks() == 77);

  auto sForNbt = std::make_shared<WitherSkull>();
  sForNbt->setDangerous(true);
  std::string sErr;
  const nbt::Tag sTag = entity_codec::encodeEntityNbt(*sForNbt, sErr);
  BW_CHECK(sErr.empty());
  auto sDecoded = entity_codec::decodeEntityNbt(world, sTag);
  BW_CHECK(sDecoded.status == entity_codec::DecodeStatus::Ok &&
           sDecoded.entity != nullptr);
  auto s2 = std::dynamic_pointer_cast<WitherSkull>(sDecoded.entity);
  BW_CHECK(s2 != nullptr && s2->isDangerous());

  // Nether Star drop on death.
  wither->setInvulnerableTicks(0);
  wither->hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill),
                     1000.0f);
  for (int i = 0; i < 25; ++i)
    wither->tick(world);
  bool foundNetherStar = false;
  for (const auto &e : world.entities) {
    if (auto *item = dynamic_cast<ItemEntity *>(e.get())) {
      if (item->item.id() == "minecraft:nether_star") {
        BW_CHECK(item->age == -6000);
        foundNetherStar = true;
      }
    }
  }
  BW_CHECK(foundNetherStar);
}

// ===========================================================================
// 3. Warden + SculkShrieker
// ===========================================================================
void testWardenAndShrieker() {
  World world;
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = false;
  fillFloor(world, Blocks::DEEPSLATE.defaultState(), -48, 48, 63, -48, 48);

  const Pos shriekerPos{0, 64, 0};
  world.setBlock(
      shriekerPos,
      Blocks::SCULK_SHRIEKER.defaultState().with("can_summon", "true"), 3);
  auto shriekerBe = world.getBlockEntity<SculkShriekerBlockEntity>(shriekerPos);
  BW_CHECK(shriekerBe != nullptr);

  auto player = std::make_shared<ServerPlayer>(world);
  player->creative = false;
  player->setPos(2.5, 64.0, 0.5);
  world.addEntity(player);
  player->wardenSpawnTracker.warningLevel = 3;

  shriekerBe->tryShriek(world, player.get());
  BW_CHECK(shriekerBe->warningLevel == 4);
  for (int i = 0; i < 90; ++i)
    world.tick();

  auto wardens = findByType(world, "minecraft:warden");
  BW_CHECK(wardens.size() == 1);
  auto warden = std::dynamic_pointer_cast<Warden>(wardens[0]);
  BW_CHECK(warden != nullptr);
  BW_CHECK(warden->maxHealth() == 500.0f);
  BW_CHECK(std::abs(warden->attributeValue(AttributeId::AttackDamage) - 30.0) <
           1e-6);
  BW_CHECK(std::abs(warden->attributeValue(AttributeId::KnockbackResistance) -
                    1.0) < 1e-6);
  BW_CHECK(warden->dampensVibrations());
  BW_CHECK(warden->pose() == Pose::Emerging);

  // While a Warden is within 48x48x48 box, WardenSpawnTracker::tryWarn suppresses!
  player->wardenSpawnTracker.cooldownTicks = 0;
  BW_CHECK(
      !WardenSpawnTracker::tryWarn(world, shriekerPos, *player).has_value());

  // Emerging invulnerability (134 ticks total): immune while emerging!
  BW_CHECK(!warden->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      20.0f));
  BW_CHECK(warden->health() == 500.0f);

  bool sawStandingAfterEmerge = false;
  for (int i = 0; i < 140; ++i) {
    world.tick();
    if (warden->pose() == Pose::Standing)
      sawStandingAfterEmerge = true;
  }
  BW_CHECK(sawStandingAfterEmerge);
  BW_CHECK(!warden->brain().hasMemoryValue(MemoryModuleType::IsEmerging));

  // Darkness pulse check.
  warden->tickCount = 120 - (warden->id % 120);
  player->removeEffect(MobEffectId::Darkness);
  warden->customServerAiStep(world);
  BW_CHECK(player->hasEffect(MobEffectId::Darkness));

  // Vibration anger boost + cooldown + entity event 61 + SonicBoom particles/event 62.
  int event61Count = 0;
  int sonicBoomEvent62Count = 0;
  int sonicBoomParticles = 0;
  world.observers().entityEventObserver = [&](int entityId, std::uint8_t ev) {
    if (entityId == warden->id && ev == 61)
      ++event61Count;
    if (entityId == warden->id && ev == 62)
      ++sonicBoomEvent62Count;
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &pb) {
    if (pb.particleId == "minecraft:sonic_boom")
      ++sonicBoomParticles;
  };

  player->setPos(warden->position.x + 6.0, warden->position.y,
                 warden->position.z);
  world.gameEvent(GameEventId::Step, player->blockPosition(),
                  GameEventContext::of(player.get()));
  for (int i = 0; i < 10; ++i)
    world.tick();
  BW_CHECK(event61Count == 1);
  BW_CHECK(warden->getActiveAnger() >= 34);

  const int angerAfterVib = warden->getActiveAnger();
  world.gameEvent(GameEventId::Step, player->blockPosition(),
                  GameEventContext::of(player.get()));
  for (int i = 0; i < 10; ++i)
    world.tick();
  BW_CHECK(event61Count == 1);
  BW_CHECK(warden->getActiveAnger() <= angerAfterVib);

  // Anger level thresholds: Calm (<40), Agitated (40..79), Angry (>=80), cap 150, decay -1 / 20t.
  warden->clearAnger(*player);
  BW_CHECK(warden->getAngerLevel() == AngerLevel::Calm);
  warden->increaseAngerAt(&world, player.get(), 45, false);
  BW_CHECK(warden->getAngerLevel() == AngerLevel::Agitated);
  BW_CHECK(warden->getClientAngerLevel() == 45);
  warden->increaseAngerAt(&world, player.get(), 200, false);
  BW_CHECK(warden->getAngerLevel() == AngerLevel::Angry);
  BW_CHECK(warden->getClientAngerLevel() == 150);

  warden->tickCount = 20;
  warden->customServerAiStep(world);
  BW_CHECK(warden->getClientAngerLevel() == 149);

  // Transition through Roar (84t) -> Fight -> SonicBoom!
  player->setPos(warden->position.x + 10.0, warden->position.y,
                 warden->position.z);
  bool sawRoar = false;
  for (int i = 0; i < 95; ++i) {
    world.tick();
    if (warden->pose() == Pose::Roaring)
      sawRoar = true;
    player->setPos(warden->position.x + 10.0, warden->position.y,
                   warden->position.z);
  }
  BW_CHECK(sawRoar);
  BW_CHECK(warden->brain().hasMemoryValue(MemoryModuleType::AttackTarget));

  ItemStack chest = withItemEnchantment(
      itemStack("minecraft:diamond_chestplate"), "minecraft:protection", 4);
  player->setItemSlot(EquipmentSlot::Chest, chest);
  player->startUsingItem(EquipmentSlot::OffHand, ItemStack(Items::SHIELD), 200);

  warden->brain().eraseMemory(MemoryModuleType::SonicBoomCooldown);
  const float hpBeforeSonic = player->health();
  player->setDeltaMovement(0.0, 0.0, 0.0);
  double maxSonicKbSqr = 0.0;
  for (int i = 0; i < 45; ++i) {
    player->setPos(warden->position.x + 10.0, warden->position.y,
                   warden->position.z);
    world.tick();
    maxSonicKbSqr =
        std::max(maxSonicKbSqr, player->deltaMovement.lengthSqr());
  }
  BW_CHECK(sonicBoomEvent62Count >= 1);
  BW_CHECK(sonicBoomParticles > 0);
  BW_CHECK(std::abs((hpBeforeSonic - player->health()) - 10.0f) < 0.01f);
  BW_CHECK(maxSonicKbSqr > 1.0);
  warden->discard();

  // Calm Digging despawn vs Persistent exemption.
  auto tempWarden = std::make_shared<Warden>();
  tempWarden->setPos(30.5, 64.0, 30.5);
  tempWarden->onGround = true;
  world.addEntity(tempWarden);
  tempWarden->brain().eraseMemory(MemoryModuleType::DigCooldown);
  bool sawDigging = false;
  for (int i = 0; i < 110 && !tempWarden->isRemoved(); ++i) {
    world.tick();
    if (tempWarden->pose() == Pose::Digging)
      sawDigging = true;
  }
  BW_CHECK(sawDigging);
  BW_CHECK(tempWarden->isRemoved());

  auto persistentWarden = std::make_shared<Warden>();
  persistentWarden->setPersistenceRequired();
  persistentWarden->setPos(-30.5, 64.0, -30.5);
  persistentWarden->onGround = true;
  world.addEntity(persistentWarden);
  persistentWarden->brain().eraseMemory(MemoryModuleType::DigCooldown);
  for (int i = 0; i < 50; ++i)
    world.tick();
  BW_CHECK(!persistentWarden->isRemoved());
  BW_CHECK(persistentWarden->pose() != Pose::Digging);

  // Warden NBT round-trip (`anger.suspects` + `listener`).
  persistentWarden->increaseAngerAt(&world, player.get(), 95, false);
  persistentWarden->vibrationData().travelTimeInTicks = 4;
  std::string wErr;
  const nbt::Tag wardenTag =
      entity_codec::encodeEntityNbt(*persistentWarden, wErr);
  BW_CHECK(wErr.empty());
  auto decoded = entity_codec::decodeEntityNbt(world, wardenTag);
  BW_CHECK(decoded.status == entity_codec::DecodeStatus::Ok &&
           decoded.entity != nullptr);
  auto w2 = std::dynamic_pointer_cast<Warden>(decoded.entity);
  BW_CHECK(w2 != nullptr);
  BW_CHECK(w2->vibrationData().travelTimeInTicks == 4);
  BW_CHECK(w2->angerManagement().angerByUuid().size() == 1);
  w2->angerManagement().tick(world);
  w2->angerManagement().tick(world);
  BW_CHECK(w2->angerManagement().getAngerFor(*player) > 0);
}

void testWitherRejectsDamageBeforeRetaliation() {
  World world;
  WitherBoss wither;
  wither.setPos({0.5, 64.0, 0.5});
  wither.setHealth(wither.maxHealth() * 0.5f);
  wither.setInvulnerable(true);
  BW_CHECK(!wither.hurtServer(world, DamageSource::fromKind(DamageKind::Attack),
                             4.0f));
  BW_CHECK(wither.destroyBlocksTick() == 0);
  wither.setInvulnerable(false);

  WindCharge windCharge;
  BreezeWindCharge breezeCharge;
  BW_CHECK(!wither.hurtServer(
      world, DamageSource::fromKind(DamageKind::Projectile, nullptr, &windCharge),
      4.0f));
  BW_CHECK(wither.destroyBlocksTick() == 0);
  BW_CHECK(wither.hurtServer(
      world,
      DamageSource::fromKind(DamageKind::Projectile, nullptr, &breezeCharge),
      4.0f));
  BW_CHECK(wither.destroyBlocksTick() == 20);
}

void testShulkerPeekAndTeleportEvents() {
  World world;
  world.setSeed(8913);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);
  auto shulker = std::make_shared<Shulker>();
  shulker->setPos({0.5, 64.0, 0.5});
  world.addEntity(shulker);
  std::vector<GameEventId> events;
  std::optional<Vec3> teleportEventPos;
  std::optional<Vec3> teleportSoundPos;
  world.observers().gameEventObserver =
      [&](GameEventId event, Vec3 pos, const GameEventContext &ctx) {
        if (ctx.sourceEntity != shulker.get())
          return;
        events.push_back(event);
        if (event == GameEventId::Teleport)
          teleportEventPos = pos;
      };
  world.observers().soundObserver = [&](const SoundBroadcast &sound) {
    if (sound.soundId == "minecraft:entity.shulker.teleport")
      teleportSoundPos = sound.pos;
  };
  shulker->setPeekAmount(world, 30);
  shulker->setPeekAmount(world, 30);
  shulker->setPeekAmount(world, 0);
  // Shulker.setRawPeekAmount runs the open/close effects on every AI write.
  BW_CHECK((events == std::vector{GameEventId::ContainerOpen,
                                  GameEventId::ContainerOpen,
                                  GameEventId::ContainerClose}));

  shulker->setPeekAmount(world, 100);
  events.clear();
  const Pos previousBlock = shulker->blockPosition();
  const Vec3 previousPosition = shulker->position;
  bool teleported = false;
  for (int i = 0; i < 100 && !teleported; ++i)
    teleported = shulker->teleportSomewhere(world);
  BW_CHECK(teleported && shulker->isClosed());
  BW_CHECK(events == std::vector{GameEventId::Teleport});
  BW_CHECK(shulker->attributeValue(AttributeId::Armor) == 0.0);
  shulker->setPeekAmount(world, 0);
  BW_CHECK(shulker->attributeValue(AttributeId::Armor) == 20.0);
  BW_CHECK((events == std::vector{GameEventId::Teleport,
                                  GameEventId::ContainerClose}));
  const Vec3 previousCenter{previousBlock.x + 0.5, previousBlock.y + 0.5,
                            previousBlock.z + 0.5};
  BW_CHECK(teleportEventPos &&
           (*teleportEventPos - previousCenter).lengthSqr() == 0.0);
  BW_CHECK(teleportSoundPos &&
           (*teleportSoundPos - previousPosition).lengthSqr() == 0.0);
}

void testWardenBorderAndAlliedDarkness() {
  World world;
  loadArea(world, -8, 8, -8, 8);
  world.worldBorder().setSize(8.0);
  auto warden = std::make_shared<Warden>();
  warden->setPos({0.5, 64.0, 0.5});
  world.addEntity(warden);

  const Pos outside{5, 64, 0};
  const Pos inside{3, 64, 0};
  BW_CHECK(!world.worldBorder().isWithinBounds(outside));
  world.gameEvent(GameEventId::Step, outside);
  BW_CHECK(!warden->vibrationData().selectionStrategy.currentVibrationData);
  world.gameEvent(GameEventId::Step, inside);
  BW_CHECK(warden->vibrationData().selectionStrategy.currentVibrationData.has_value());

  auto ally = std::make_shared<ServerPlayer>(world, Vec3{1.5, 64.0, 0.5}, "Ally");
  auto other =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 0.5}, "Other");
  ally->creative = other->creative = false;
  world.addEntity(ally);
  world.addEntity(other);
  auto &scoreboard = world.scoreboard();
  BW_CHECK(scoreboard.addPlayerTeam("allies") != nullptr);
  BW_CHECK(scoreboard.addPlayerToTeam(
      PlayerDataStorage::formatUuid(warden->uuid), "allies"));
  BW_CHECK(scoreboard.addPlayerToTeam(ally->username, "allies"));
  Warden::applyDarknessAround(world, warden->position, warden.get(), 20);
  BW_CHECK(!ally->hasEffect(MobEffectId::Darkness));
  BW_CHECK(other->hasEffect(MobEffectId::Darkness));
}

} // namespace

int main() {
  testGuardianThorns();
  testElderGuardian();
  testWitherBossAndSkull();
  testWardenAndShrieker();
  testWitherRejectsDamageBeforeRetaliation();
  testShulkerPeekAndTeleportEvents();
  testWardenBorderAndAlliedDarkness();
  std::cout << "boss_and_warden_tests: all tests passed!\n";
  return 0;
}
