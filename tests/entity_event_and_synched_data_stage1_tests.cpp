#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#ifdef TUFF_HAVE_PROTOCOL
#include "tuff/network/session.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr,
                 "entity_event_and_synched_data_stage1_tests failed at line %d: %s\n",
                 line, expr);
    std::abort();
  }
}

#define CHECK(cond) require((cond), #cond, __LINE__)

struct RecordedEvent {
  int entityId = 0;
  std::uint8_t eventId = 0;
  EntityEventScope scope = EntityEventScope::TrackingAndSelf;
};

void installEventLog(World &world, std::vector<RecordedEvent> &out) {
  world.observers().entityEventObserver = [&out](int id, std::uint8_t ev) {
    out.push_back({id, ev, EntityEventScope::TrackingAndSelf});
  };
  world.observers().entityEventTrackingOnlyObserver =
      [&out](int id, std::uint8_t ev) {
        out.push_back({id, ev, EntityEventScope::TrackingOnly});
      };
  world.observers().entityEventSelfOnlyObserver =
      [&out](int id, std::uint8_t ev) {
        out.push_back({id, ev, EntityEventScope::SelfOnly});
      };
}

bool containsEvent(const std::vector<RecordedEvent> &events, int entityId,
                   std::uint8_t eventId,
                   std::optional<EntityEventScope> scope = std::nullopt) {
  for (const auto &e : events) {
    if (e.entityId == entityId && e.eventId == eventId &&
        (!scope.has_value() || e.scope == *scope)) {
      return true;
    }
  }
  return false;
}

void loadArea(World &world, int minCx, int maxCx, int minCz, int maxCz) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void testEntityEventConstantsAndHelpers() {
  // Verify every 26.1 EntityEvent constant + ArrowTippedParticles (0).
  struct Expected {
    std::uint8_t actual;
    std::uint8_t expected;
  };
  const std::array<Expected, 62> table{{
      {EntityEvent::ArrowTippedParticles, 0},
      {EntityEvent::Jump, 1},
      {EntityEvent::KineticHit, 2},
      {EntityEvent::Death, 3},
      {EntityEvent::StartAttacking, 4},
      {EntityEvent::StopAttacking, 5},
      {EntityEvent::TamingFailed, 6},
      {EntityEvent::TamingSucceeded, 7},
      {EntityEvent::ShakeWetness, 8},
      {EntityEvent::UseItemComplete, 9},
      {EntityEvent::EatGrass, 10},
      {EntityEvent::OfferFlower, 11},
      {EntityEvent::LoveHearts, 12},
      {EntityEvent::VillagerAngry, 13},
      {EntityEvent::VillagerHappy, 14},
      {EntityEvent::WitchHatMagic, 15},
      {EntityEvent::ZombieConverting, 16},
      {EntityEvent::FireworksExplode, 17},
      {EntityEvent::InLoveHearts, 18},
      {EntityEvent::SquidAnimSynch, 19},
      {EntityEvent::SilverfishMergeAnim, 20},
      {EntityEvent::GuardianAttackSound, 21},
      {EntityEvent::ReducedDebugInfo, 22},
      {EntityEvent::FullDebugInfo, 23},
      {EntityEvent::PermissionLevelAll, 24},
      {EntityEvent::PermissionLevelModerators, 25},
      {EntityEvent::PermissionLevelGamemasters, 26},
      {EntityEvent::PermissionLevelAdmins, 27},
      {EntityEvent::PermissionLevelOwners, 28},
      {EntityEvent::FishingRodReelIn, 31},
      {EntityEvent::ArmorstandWobble, 32},
      {EntityEvent::StopOfferFlower, 34},
      {EntityEvent::ProtectedFromDeath, 35},
      {EntityEvent::DolphinLookingForTreasure, 38},
      {EntityEvent::RavagerStunned, 39},
      {EntityEvent::TrustingFailed, 40},
      {EntityEvent::TrustingSucceeded, 41},
      {EntityEvent::VillagerSweat, 42},
      {EntityEvent::FoxEat, 45},
      {EntityEvent::Teleport, 46},
      {EntityEvent::MainhandBreak, 47},
      {EntityEvent::OffhandBreak, 48},
      {EntityEvent::HeadBreak, 49},
      {EntityEvent::ChestBreak, 50},
      {EntityEvent::LegsBreak, 51},
      {EntityEvent::FeetBreak, 52},
      {EntityEvent::HoneySlide, 53},
      {EntityEvent::HoneyJump, 54},
      {EntityEvent::SwapHands, 55},
      {EntityEvent::CancelShakeWetness, 56},
      {EntityEvent::StartRam, 58},
      {EntityEvent::EndRam, 59},
      {EntityEvent::Poof, 60},
      {EntityEvent::TendrilsShiver, 61},
      {EntityEvent::SonicCharge, 62},
      {EntityEvent::SnifferDiggingSound, 63},
      {EntityEvent::ArmadilloPeek, 64},
      {EntityEvent::BodyBreak, 65},
      {EntityEvent::Shake, 66},
      {EntityEvent::DrownParticles, 67},
      {EntityEvent::SaddleBreak, 68},
      {EntityEvent::RavagerRoared, 69},
  }};
  for (const auto &entry : table) {
    CHECK(entry.actual == entry.expected);
    CHECK(isKnownEntityEvent(entry.actual));
    CHECK(entityEventName(entry.actual) != "UNKNOWN");
  }
  CHECK(!isKnownEntityEvent(70));
  CHECK(entityEventName(70) == "UNKNOWN");

  CHECK(entityEventForEquipmentBreak(EquipmentSlot::MainHand) == 47);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::OffHand) == 48);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Head) == 49);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Chest) == 50);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Legs) == 51);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Feet) == 52);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Body) == 65);
  CHECK(entityEventForEquipmentBreak(EquipmentSlot::Saddle) == 68);

  CHECK(permissionLevelEntityEvent(-1) == 24);
  CHECK(permissionLevelEntityEvent(0) == 24);
  CHECK(permissionLevelEntityEvent(1) == 25);
  CHECK(permissionLevelEntityEvent(2) == 26);
  CHECK(permissionLevelEntityEvent(3) == 27);
  CHECK(permissionLevelEntityEvent(4) == 28);
  CHECK(permissionLevelEntityEvent(9) == 28);
}

void testEntityEventCallSites() {
  World world;
  loadArea(world, -2, 2, -2, 2);
  for (int x = -16; x <= 16; ++x) {
    for (int z = -16; z <= 16; ++z) {
      world.setBlock(Pos{x, 63, z}, Blocks::STONE.defaultState(), 18);
    }
  }
  std::vector<RecordedEvent> events;
  installEventLog(world, events);

  // 1. ArmorStand wobble (32) on non-fatal hit.
  for (int i = 0; i < 6; ++i)
    world.tick();
  auto stand = std::make_shared<ArmorStand>(world, Vec3{2.5, 64.0, 2.5});
  world.addEntity(stand);
  DamageSource punch = DamageSource::fromKind(DamageKind::PlayerAttack);
  punch.canBreakArmorStand = true;
  CHECK(stand->hurtServer(world, punch, 1.0f));
  CHECK(containsEvent(events, stand->id, EntityEvent::ArmorstandWobble,
                      EntityEventScope::TrackingAndSelf));

  // 2. LivingEntity DrownParticles (67), Poof (60), break events (47..68), randomTeleport (46), Death (3).
  events.clear();
  auto zombie = std::dynamic_pointer_cast<LivingEntity>(
      createMob(world, "minecraft:zombie"));
  CHECK(zombie != nullptr);
  zombie->setPos(5.5, 64.0, 5.5);
  world.addEntity(zombie);
  for (EquipmentSlot slot : {EquipmentSlot::MainHand, EquipmentSlot::OffHand,
                             EquipmentSlot::Head, EquipmentSlot::Chest,
                             EquipmentSlot::Legs, EquipmentSlot::Feet,
                             EquipmentSlot::Body, EquipmentSlot::Saddle}) {
    zombie->broadcastBreakEvent(world, slot);
    CHECK(containsEvent(events, zombie->id, entityEventForEquipmentBreak(slot)));
  }
  CHECK(zombie->randomTeleport(world, 6.5, 65.0, 6.5, true));
  CHECK(containsEvent(events, zombie->id, EntityEvent::Teleport));

  // The same water drowns a cow but not an undead zombie.
  const Pos eyePos = Pos{6, 66, 6};
  world.setBlock(eyePos, Blocks::WATER.defaultState(), 18);
  world.setBlock(Pos{6, 65, 6}, Blocks::WATER.defaultState(), 18);
  zombie->setPos(6.5, 65.0, 6.5);
  zombie->setAirSupply(-19);
  zombie->baseTick(world);
  CHECK(!containsEvent(events, zombie->id, EntityEvent::DrownParticles));
  auto cow = createMob(world, "minecraft:cow");
  cow->setPos(6.5, 65.0, 6.5);
  world.addEntity(cow);
  cow->setAirSupply(-19);
  cow->baseTick(world);
  CHECK(containsEvent(events, cow->id, EntityEvent::DrownParticles));

  // Death (3) + Poof (60) after 20 deathTicks.
  CHECK(zombie->hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill),
                           100.0f));
  CHECK(containsEvent(events, zombie->id, EntityEvent::Death));
  for (int i = 0; i < 19; ++i)
    zombie->baseTick(world);
  CHECK(!zombie->isRemoved());
  zombie->baseTick(world);
  CHECK(containsEvent(events, zombie->id, EntityEvent::Poof));
  CHECK(zombie->isRemoved());

  world.immediateMobRemoval = true;
  auto piglin = createMob(world, "minecraft:zombified_piglin");
  CHECK(piglin != nullptr);
  piglin->setPos(4.5, 64.0, 4.5);
  world.addEntity(piglin);
  events.clear();
  CHECK(piglin->hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill),
                           100.0f));
  CHECK(containsEvent(events, piglin->id, EntityEvent::Death));
  CHECK(containsEvent(events, piglin->id, EntityEvent::Poof));
  CHECK(piglin->isRemoved());

  // 3. ServerPlayer::die (3) & completeUsingItem (9, SelfOnly).
  events.clear();
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Tester");
  world.addEntity(player);
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::APPLE, 1));
  player->startUsingItem(EquipmentSlot::MainHand, itemStack(Items::APPLE, 1),
                         2);
  player->tick(world);
  player->tick(world);
  CHECK(containsEvent(events, player->id, EntityEvent::UseItemComplete,
                      EntityEventScope::SelfOnly));
  player->die(world, DamageSource::fromKind(DamageKind::Generic));
  CHECK(containsEvent(events, player->id, EntityEvent::Death,
                      EntityEventScope::TrackingAndSelf));

  CHECK(!player->isRemoved());
  world.immediateMobRemoval = false;

  // 4. Mob::spawnAnim & SilverfishMergeWithStone (20).
  events.clear();
  auto silverfish = createMob(world, "minecraft:silverfish");
  CHECK(silverfish != nullptr);
  silverfish->setPos(10.5, 64.0, 10.5);
  world.addEntity(silverfish);
  silverfish->spawnAnim(world);
  CHECK(containsEvent(events, silverfish->id, EntityEvent::SilverfishMergeAnim));

  // 5. Wolf wetness shake (8) and cancel shake (56).
  events.clear();
  auto wolf = std::dynamic_pointer_cast<Wolf>(createMob(world, "minecraft:wolf"));
  CHECK(wolf != nullptr);
  world.setBlock(Pos{12, 64, 12}, Blocks::WATER.defaultState(), 18);
  wolf->setPos(12.5, 64.0, 12.5);
  wolf->onGround = true;
  world.addEntity(wolf);
  wolf->tick(world);
  CHECK(wolf->isWet());
  // Move out of water onto dry stone and let wolf land so aiStep starts shaking.
  world.setBlock(Pos{12, 64, 12}, Blocks::AIR.defaultState(), 18);
  wolf->updateFluidInteraction(world);
  for (int i = 0; i < 10 && !containsEvent(events, wolf->id, EntityEvent::ShakeWetness); ++i) {
    wolf->tick(world);
  }
  CHECK(containsEvent(events, wolf->id, EntityEvent::ShakeWetness));
  // Re-enter water -> CancelShakeWetness (56).
  world.setBlock(Pos{12, 64, 12}, Blocks::WATER.defaultState(), 18);
  wolf->tick(world);
  CHECK(containsEvent(events, wolf->id, EntityEvent::CancelShakeWetness));

  // 6. IronGolem OfferFlower (11) & StopOfferFlower (34).
  events.clear();
  auto golem =
      std::dynamic_pointer_cast<IronGolem>(createMob(world, "minecraft:iron_golem"));
  CHECK(golem != nullptr);
  world.addEntity(golem);
  golem->offerFlower(world, true);
  golem->offerFlower(world, false);
  CHECK(containsEvent(events, golem->id, EntityEvent::OfferFlower));
  CHECK(containsEvent(events, golem->id, EntityEvent::StopOfferFlower));

  // 7. Villager sweat (42) during active raid.
  events.clear();
  auto villager =
      std::dynamic_pointer_cast<Villager>(createMob(world, "minecraft:villager"));
  CHECK(villager != nullptr);
  villager->setPos(0.5, 64.0, 0.5);
  world.addEntity(villager);
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  auto raidPlayer =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "RaidTrigger");
  raidPlayer->spectator = false;
  world.addEntity(raidPlayer);
  raidPlayer->addEffect(MobEffectInstance{MobEffectId::RaidOmen, 1, 0});
  Raid *activeRaid =
      world.raids().createOrExtendRaid(world, *raidPlayer, Pos{0, 64, 0});
  CHECK(activeRaid != nullptr && activeRaid->isActive() && !activeRaid->isOver());
  bool sawSweat = false;
  for (int i = 0; i < 400; ++i) {
    villager->customServerAiStep(world);
    if (containsEvent(events, villager->id, EntityEvent::VillagerSweat)) {
      sawSweat = true;
      break;
    }
  }
  CHECK(sawSweat);

  // 8. Witch hat magic (15).
  events.clear();
  auto witch = createMob(world, "minecraft:witch");
  CHECK(witch != nullptr);
  witch->setPos(1.5, 64.0, 1.5);
  world.addEntity(witch);
  bool sawWitchHat = false;
  for (int i = 0; i < 15000; ++i) {
    witch->aiStep(world);
    if (containsEvent(events, witch->id, EntityEvent::WitchHatMagic)) {
      sawWitchHat = true;
      break;
    }
  }
  CHECK(sawWitchHat);

  // 9. Dolphin treasure (38), Fox eat (45) + InLoveHearts (18), Parrot tame (6/7), Goat ram (58/59), Armadillo peek (64).
  events.clear();
  auto dolphin =
      std::dynamic_pointer_cast<Dolphin>(createMob(world, "minecraft:dolphin"));
  CHECK(dolphin != nullptr);
  dolphin->setPos(2.5, 64.0, 2.5);
  world.addEntity(dolphin);
  dolphin->setGotFish(true);
  dolphin->setTreasurePos(Pos{20, 64, 20});
  dolphin->setAirSupply(300);
  dolphin->aiStep(world);
  dolphin->serverAiStep(world);
  CHECK(containsEvent(events, dolphin->id, EntityEvent::DolphinLookingForTreasure));

  auto fox = std::dynamic_pointer_cast<Fox>(createMob(world, "minecraft:fox"));
  CHECK(fox != nullptr);
  fox->setPos(3.5, 64.0, 3.5);
  world.addEntity(fox);
  fox->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::SWEET_BERRIES, 1));
  bool sawFoxEat = false;
  for (int i = 0; i < 60; ++i) {
    fox->setTicksSinceEaten(570);
    fox->aiStep(world);
    if (containsEvent(events, fox->id, EntityEvent::FoxEat)) {
      sawFoxEat = true;
      break;
    }
  }
  CHECK(sawFoxEat);
  fox->setInLove(world, player.get());
  fox->aiStep(world);
  CHECK(containsEvent(events, fox->id, EntityEvent::InLoveHearts));

  auto parrot =
      std::dynamic_pointer_cast<Parrot>(createMob(world, "minecraft:parrot"));
  CHECK(parrot != nullptr);
  parrot->setPos(4.5, 64.0, 4.5);
  world.addEntity(parrot);
  bool sawParrotFail = false;
  bool sawParrotSuccess = false;
  for (int i = 0; i < 100 && (!sawParrotFail || !sawParrotSuccess); ++i) {
    auto p = std::dynamic_pointer_cast<Parrot>(createMob(world, "minecraft:parrot"));
    p->setPos(4.5, 64.0, 4.5);
    world.addEntity(p);
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack(Items::WHEAT_SEEDS, 1));
    CHECK(p->interact(world, *player));
    sawParrotFail |= containsEvent(events, p->id, EntityEvent::TamingFailed);
    sawParrotSuccess |=
        containsEvent(events, p->id, EntityEvent::TamingSucceeded);
  }
  CHECK(sawParrotFail);
  CHECK(sawParrotSuccess);

  auto goat = std::dynamic_pointer_cast<Goat>(createMob(world, "minecraft:goat"));
  CHECK(goat != nullptr);
  world.addEntity(goat);
  goat->startRam(world);
  goat->endRam(world);
  CHECK(containsEvent(events, goat->id, EntityEvent::StartRam));
  CHECK(containsEvent(events, goat->id, EntityEvent::EndRam));

  auto armadillo = std::dynamic_pointer_cast<Armadillo>(
      createMob(world, "minecraft:armadillo"));
  CHECK(armadillo != nullptr);
  armadillo->onGround = true;
  world.addEntity(armadillo);
  armadillo->switchToState(Armadillo::ArmadilloState::Scared);
  armadillo->setDangerDetected(true);
  armadillo->setNextPeekTimer(1);
  armadillo->aiStep(world);
  CHECK(containsEvent(events, armadillo->id, EntityEvent::ArmadilloPeek));

  // 10. Snowball & ThrownEgg impact Death (3).
  events.clear();
  auto snowball = std::make_shared<Snowball>();
  snowball->setPos(0.5, 64.2, 0.5);
  snowball->setDeltaMovement(0.0, -1.0, 0.0);
  world.addEntity(snowball);
  snowball->tick(world);
  CHECK(containsEvent(events, snowball->id, EntityEvent::Death));

  auto egg = std::make_shared<ThrownEgg>();
  egg->setPos(1.5, 64.2, 1.5);
  egg->setDeltaMovement(0.0, -1.0, 0.0);
  world.addEntity(egg);
  egg->tick(world);
  CHECK(containsEvent(events, egg->id, EntityEvent::Death));

  // 11. Tipped Arrow burst (0) after inGroundTime >= 600.
  events.clear();
  auto arrow = std::make_shared<Arrow>();
  arrow->effectColor = 0xFF336699;
  arrow->setPos(14.5, 64.05, 14.5);
  arrow->setDeltaMovement(0.0, -0.5, 0.0);
  world.addEntity(arrow);
  bool sawArrowBurst = false;
  for (int i = 0; i < 610; ++i) {
    arrow->tick(world);
    if (containsEvent(events, arrow->id, EntityEvent::ArrowTippedParticles)) {
      sawArrowBurst = true;
      break;
    }
  }
  CHECK(!arrow->isRemoved());
  CHECK(sawArrowBurst);
  CHECK(arrow->effectColor == -1);

  // 12. MinecartTNT primeFuse (10).
  events.clear();
  auto tntCart = std::make_shared<MinecartTNT>(world, Vec3{7.5, 64.0, 7.5});
  world.addEntity(tntCart);
  tntCart->primeFuse(world);
  CHECK(containsEvent(events, tntCart->id, EntityEvent::EatGrass));

  // 13. HoneyBlock HoneyJump (54) & HoneySlide (53).
  events.clear();
  const Pos honeyPos{9, 64, 9};
  world.setBlock(honeyPos, Blocks::HONEY_BLOCK.defaultState(), 18);
  auto *honeyBlock = Blocks::HONEY_BLOCK.entityBehaviours().fallOn;
  CHECK(honeyBlock != nullptr);
  honeyBlock(world, honeyPos, Blocks::HONEY_BLOCK.defaultState(), *goat, 5.0);
  CHECK(containsEvent(events, goat->id, EntityEvent::HoneyJump));

  auto *honeyInside = Blocks::HONEY_BLOCK.entityBehaviours().entityInside;
  CHECK(honeyInside != nullptr);
  StepBasedInsideBlockEffectApplier applier;
  goat->onGround = false;
  goat->setPos(9.5, 64.2, 8.6124);
  bool sawHoneySlide = false;
  for (int i = 0; i < 64; ++i) {
    goat->deltaMovement = {0.0, -0.3, 0.0};
    honeyInside(world, honeyPos, Blocks::HONEY_BLOCK.defaultState(), *goat,
                applier, false);
    if (containsEvent(events, goat->id, EntityEvent::HoneySlide)) {
      sawHoneySlide = true;
      break;
    }
  }
  CHECK(sawHoneySlide);
}

#ifdef TUFF_HAVE_PROTOCOL
using namespace tuff::net;

struct DecodedEntityEvent {
  int entityId = 0;
  std::uint8_t eventId = 0;
};

void helloJoinPlay(Session &session, const ProtocolData &data,
                   std::string_view playerName,
                   std::vector<Bytes> &playPackets) {
  auto drain = [&](bool collect) {
    std::vector<int> ids;
    for (auto &bytes : session.takeOutput()) {
      auto body = popFrame(bytes);
      CHECK(body && bytes.empty());
      Reader in(*body);
      ids.push_back(in.varInt());
      if (collect)
        playPackets.push_back(std::move(*body));
    }
    return ids;
  };
  Writer hs;
  hs.varInt(775);
  hs.string("localhost");
  hs.i16(25565);
  hs.varInt(2);
  session.receive(frame(0, hs.data));
  CHECK(session.phase() == Phase::Login);

  Writer login;
  login.string(std::string(playerName));
  login.raw(Uuid{});
  session.receive(frame(0, login.data));
  (void)drain(false);
  CHECK(session.phase() == Phase::Login);
  session.receive(frame(3, {}));
  CHECK(session.phase() == Phase::Configuration);
  (void)drain(false);

  Writer knownPacks;
  knownPacks.varInt(0);
  session.receive(frame(
      data.packet("configuration", "serverbound", "select_known_packs"),
      knownPacks.data));
  CHECK(session.phase() == Phase::Configuration);
  (void)drain(false);
  session.receive(frame(3, {}));
  if (session.phase() != Phase::Play) {
    std::fprintf(stderr, "join failed for %.*s: phase=%d err=%s\n",
                 static_cast<int>(playerName.size()), playerName.data(),
                 static_cast<int>(session.phase()), session.error().c_str());
  }
  CHECK(session.phase() == Phase::Play);
  (void)drain(true);
  Writer acceptTp;
  acceptTp.varInt(1);
  session.receive(frame(
      data.packet("play", "serverbound", "accept_teleportation"), acceptTp.data));
}

std::vector<DecodedEntityEvent>
takeEntityEvents(Session &session, const ProtocolData &data) {
  std::vector<DecodedEntityEvent> result;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    CHECK(body && bytes.empty());
    Reader in(*body);
    const int pktId = in.varInt();
    if (pktId == data.playClientbound.entityEvent) {
      const int eid = in.i32();
      const std::uint8_t ev = in.u8();
      CHECK(in.empty());
      result.push_back({eid, ev});
    }
  }
  return result;
}

std::vector<int> takeSetEntityDataSerializers(Session &session,
                                              const ProtocolData &data,
                                              int expectedEntityId) {
  std::vector<int> seenSerializers;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    CHECK(body && bytes.empty());
    Reader in(*body);
    const int pktId = in.varInt();
    if (pktId == data.playClientbound.setEntityData) {
      const int eid = in.varInt();
      if (eid != expectedEntityId)
        continue;
      while (!in.empty()) {
        const std::uint8_t idx = in.u8();
        if (idx == 255)
          break;
        const int serializer = in.varInt();
        seenSerializers.push_back(serializer);
        // Consume remainder carefully only when testing single-entry or read full packet cleanly:
        break;
      }
    }
  }
  return seenSerializers;
}

class All43SerializersEntity final : public Entity {
public:
  void tick(World &) override {}
  All43SerializersEntity() : Entity("minecraft:armor_stand") {
    entityData_.define(100, EntityDataSerializer::Byte, std::int8_t{1});
    entityData_.define(101, EntityDataSerializer::Int, 42);
    entityData_.define(102, EntityDataSerializer::Long, std::int64_t{1234567});
    entityData_.define(103, EntityDataSerializer::Float, 3.25f);
    entityData_.define(104, EntityDataSerializer::String, std::string("hello"));
    entityData_.define(105, EntityDataSerializer::Component,
                       std::string(R"({"text":"hi"})"));
    entityData_.define(106, EntityDataSerializer::OptionalComponent,
                       std::optional<std::string>{R"({"text":"opt"})"});
    entityData_.define(107, EntityDataSerializer::ItemStack,
                       itemStack(Items::APPLE, 2));
    entityData_.define(108, EntityDataSerializer::Boolean, true);
    entityData_.define(109, EntityDataSerializer::Rotations,
                       Rotations3f{1.0f, 2.0f, 3.0f});
    entityData_.define(110, EntityDataSerializer::BlockPos, Pos{1, 64, 2});
    entityData_.define(111, EntityDataSerializer::OptionalBlockPos,
                       std::optional<Pos>{Pos{3, 65, 4}});
    entityData_.define(112, EntityDataSerializer::Direction, Direction::North);
    entityData_.define(113, EntityDataSerializer::OptionalLivingEntityReference,
                       std::optional<EntityUuid>{EntityUuid{1, 2, 3, 4}});
    entityData_.define(114, EntityDataSerializer::BlockState,
                       Blocks::STONE.defaultState());
    entityData_.define(115, EntityDataSerializer::OptionalBlockState,
                       std::optional<BlockState>{Blocks::GRASS_BLOCK.defaultState()});
    entityData_.define(116, EntityDataSerializer::Particle,
                       ParticleOptionValue{21, static_cast<std::int32_t>(0xFF112233), 1.0f});
    entityData_.define(
        117, EntityDataSerializer::Particles,
        std::vector<ParticleOptionValue>{
            ParticleOptionValue{21, static_cast<std::int32_t>(0xFF445566), 1.0f},
            ParticleOptionValue{8, -1, 1.5f},
            ParticleOptionValue{14, 0x00FF0000, 1.0f},
            ParticleOptionValue{15, 0x00FF0000, 1.0f, 0x0000FF00},
            ParticleOptionValue{1, -1, 1.0f, -1, Blocks::STONE.defaultState()},
            ParticleOptionValue{47, -1, 1.0f, -1, {}, itemStack(Items::APPLE, 1)},
            ParticleOptionValue{114},
        });
    entityData_.define(118, EntityDataSerializer::VillagerData,
                       VillagerDataValue{0, 1, 2});
    entityData_.define(119, EntityDataSerializer::OptionalUnsignedInt,
                       std::optional<std::uint32_t>{7u});
    entityData_.define(120, EntityDataSerializer::Pose, Pose::Crouching);
    entityData_.define(121, EntityDataSerializer::CatVariant, 1);
    entityData_.define(122, EntityDataSerializer::CatSoundVariant, 1);
    entityData_.define(123, EntityDataSerializer::CowVariant, 1);
    entityData_.define(124, EntityDataSerializer::CowSoundVariant, 1);
    entityData_.define(125, EntityDataSerializer::WolfVariant, 1);
    entityData_.define(126, EntityDataSerializer::WolfSoundVariant, 1);
    entityData_.define(127, EntityDataSerializer::FrogVariant, 1);
    entityData_.define(128, EntityDataSerializer::PigVariant, 1);
    entityData_.define(129, EntityDataSerializer::PigSoundVariant, 1);
    entityData_.define(130, EntityDataSerializer::ChickenVariant, 1);
    entityData_.define(131, EntityDataSerializer::ChickenSoundVariant, 1);
    entityData_.define(132, EntityDataSerializer::ZombieNautilusVariant, 1);
    entityData_.define(133, EntityDataSerializer::OptionalGlobalPos,
                       std::optional<GlobalPosValue>{GlobalPosValue{0, Pos{5, 66, 6}}});
    entityData_.define(134, EntityDataSerializer::PaintingVariant, 1);
    entityData_.define(135, EntityDataSerializer::SnifferState, 2);
    entityData_.define(136, EntityDataSerializer::ArmadilloState, 2);
    entityData_.define(137, EntityDataSerializer::CopperGolemState, 1);
    entityData_.define(138, EntityDataSerializer::WeatheringCopperState, 1);
    entityData_.define(139, EntityDataSerializer::Vector3,
                       Vector3f{0.5f, 1.0f, -0.5f});
    entityData_.define(140, EntityDataSerializer::Quaternion,
                       Quaternionf{0.0f, 0.5f, 0.0f, 0.866f});
    entityData_.define(141, EntityDataSerializer::ResolvableProfile,
                       ProfileValue{std::string("Alex"), EntityUuid{1, 2, 3, 4}});
    entityData_.define(142, EntityDataSerializer::HumanoidArm, 1);
  }
};

void testProtocolRoutingAndAll43Serializers(const std::filesystem::path &assetsDir) {
  ProtocolData data(assetsDir);
  World world;
  loadArea(world, -2, 2, -2, 2);
  for (int x = -16; x <= 16; ++x)
    for (int z = -16; z <= 16; ++z)
      world.setBlock(Pos{x, 63, z}, Blocks::STONE.defaultState(), 18);

  ServerOptions optsA;
  optsA.spawn = Vec3{0.5, 64.0, 0.5};
  optsA.playerId = 1001;
  optsA.commandPermissionLevel = 2; // gamemaster -> event 26
  optsA.spawnPlayerEntity = true;
  optsA.unlimitedNetwork = true;
  optsA.chunks = {{0, 0}};

  ServerOptions optsB = optsA;
  optsB.spawn = Vec3{2.5, 64.0, 2.5};
  optsB.playerId = 1002;
  optsB.commandPermissionLevel = 4; // owner -> event 28
  optsB.chunks = {{0, 0}};

  Session sessionA(world, data, optsA);
  Session sessionB(world, data, optsB);
  world.observers().entityEventObserver = [&](int eid, std::uint8_t ev) {
    sessionA.sendEntityEvent(eid, ev, EntityEventScope::TrackingAndSelf);
    sessionB.sendEntityEvent(eid, ev, EntityEventScope::TrackingAndSelf);
  };
  world.observers().entityEventTrackingOnlyObserver = [&](int eid,
                                                          std::uint8_t ev) {
    sessionA.sendEntityEvent(eid, ev, EntityEventScope::TrackingOnly);
    sessionB.sendEntityEvent(eid, ev, EntityEventScope::TrackingOnly);
  };
  world.observers().entityEventSelfOnlyObserver = [&](int eid,
                                                      std::uint8_t ev) {
    sessionA.sendEntityEvent(eid, ev, EntityEventScope::SelfOnly);
    sessionB.sendEntityEvent(eid, ev, EntityEventScope::SelfOnly);
  };

  std::vector<Bytes> joinPlayA, joinPlayB;
  helloJoinPlay(sessionA, data, "TesterA", joinPlayA);
  helloJoinPlay(sessionB, data, "TesterB", joinPlayB);

  // Verify login permission level & debug info entity events on join.
  auto hasEntityEventIn = [&](const std::vector<Bytes> &pkts, int entityId,
                              std::uint8_t evId) {
    for (const auto &body : pkts) {
      Reader r(body);
      if (r.varInt() == data.playClientbound.entityEvent && r.i32() == entityId &&
          r.u8() == evId) {
        return true;
      }
    }
    return false;
  };
  CHECK(hasEntityEventIn(joinPlayA, 1001, EntityEvent::PermissionLevelGamemasters));
  CHECK(hasEntityEventIn(joinPlayA, 1001, EntityEvent::FullDebugInfo));
  CHECK(hasEntityEventIn(joinPlayB, 1002, EntityEvent::PermissionLevelOwners));
  CHECK(hasEntityEventIn(joinPlayB, 1002, EntityEvent::FullDebugInfo));

  // Sync entity tracking so sessionA and sessionB track each other.
  sessionA.broadcastEntities();
  sessionB.broadcastEntities();
  (void)sessionA.takeOutput();
  (void)sessionB.takeOutput();

  // 1. TrackingOnly scope: player A swaps hands -> B receives SwapHands(55), A does NOT!
  sessionA.playerEntity()->setItemSlot(EquipmentSlot::MainHand,
                                       itemStack(Items::STONE, 1));
  // Set via serverbound SET_CARRIED_ITEM / direct slot isn't enough if Session::inventory_ is empty,
  // so test TrackingOnly directly AND via Session SWAP_ITEM_WITH_OFFHAND using Session::sendEntityEvent & creative slot.
  Writer creativeSlot;
  creativeSlot.i16(36);
  tuff::net::writeItemStack(creativeSlot, data.registry, itemStack(Items::STONE, 1));
  sessionA.receive(
      frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
            creativeSlot.data));
  Writer swapHands;
  swapHands.varInt(6);
  swapHands.position(Pos{});
  swapHands.u8(0);
  swapHands.varInt(1);
  sessionA.receive(
      frame(data.packet("play", "serverbound", "player_action"), swapHands.data));

  auto evA = takeEntityEvents(sessionA, data);
  auto evB = takeEntityEvents(sessionB, data);
  CHECK(std::none_of(evA.begin(), evA.end(), [](const DecodedEntityEvent &e) {
    return e.eventId == EntityEvent::SwapHands;
  }));
  CHECK(std::any_of(evB.begin(), evB.end(), [](const DecodedEntityEvent &e) {
    return e.entityId == 1001 && e.eventId == EntityEvent::SwapHands;
  }));

  // 2. SelfOnly scope: player A completes using item -> ONLY A receives UseItemComplete(9).
  world.sendEntityEventToSelf(*sessionA.playerEntity(),
                              EntityEvent::UseItemComplete);
  evA = takeEntityEvents(sessionA, data);
  evB = takeEntityEvents(sessionB, data);
  CHECK(std::any_of(evA.begin(), evA.end(), [](const DecodedEntityEvent &e) {
    return e.entityId == 1001 && e.eventId == EntityEvent::UseItemComplete;
  }));
  CHECK(evB.empty());

  // 3. ReducedDebugInfo / FullDebugInfo via /gamerule reduced_debug_info.
  command::Dispatcher dispatcher;
  command::registerGameRuleCommand(dispatcher);
  command::Context cmdCtx;
  cmdCtx.world = &world;
  cmdCtx.gameRules = &world.rules;
  cmdCtx.gameRulesChanged = [&]() {
    sessionA.sendReducedDebugInfo(world.rules.reducedDebugInfo);
    sessionB.sendReducedDebugInfo(world.rules.reducedDebugInfo);
  };
  command::Source cmdSrc;
  cmdSrc.permissionLevel = 2;
  cmdSrc.world = &world;
  CHECK(dispatcher.run("gamerule reduced_debug_info true", cmdSrc, cmdCtx) == 1);
  CHECK(world.rules.reducedDebugInfo);
  evA = takeEntityEvents(sessionA, data);
  evB = takeEntityEvents(sessionB, data);
  CHECK(std::any_of(evA.begin(), evA.end(), [](const DecodedEntityEvent &e) {
    return e.entityId == 1001 && e.eventId == EntityEvent::ReducedDebugInfo;
  }));
  CHECK(std::any_of(evB.begin(), evB.end(), [](const DecodedEntityEvent &e) {
    return e.entityId == 1002 && e.eventId == EntityEvent::ReducedDebugInfo;
  }));
  CHECK(dispatcher.run("gamerule reduced_debug_info false", cmdSrc, cmdCtx) == 0);
  CHECK(!world.rules.reducedDebugInfo);
  evA = takeEntityEvents(sessionA, data);
  CHECK(std::any_of(evA.begin(), evA.end(), [](const DecodedEntityEvent &e) {
    return e.entityId == 1001 && e.eventId == EntityEvent::FullDebugInfo;
  }));

  // 4. All 43 EntityDataSerializer IDs (0..42) encode cleanly on spawn & dirty update!
  auto allEnt = std::make_shared<All43SerializersEntity>();
  allEnt->entityData().set(100, std::int8_t{7});
  allEnt->entityData().set(
      117,
      std::vector<ParticleOptionValue>{
          ParticleOptionValue{21, static_cast<std::int32_t>(0xFF123456), 1.0f}});
  allEnt->setPos(1.5, 64.0, 1.5);
  world.addEntity(allEnt);
  sessionA.broadcastEntities();
  CHECK(!sessionA.closed());
  std::vector<Bytes> allEntPackets = sessionA.takeOutput();
  bool sawAll43Packet = false;
  for (auto &bytes : allEntPackets) {
    auto body = popFrame(bytes);
    CHECK(body && bytes.empty());
    Reader r(*body);
    if (r.varInt() == data.playClientbound.setEntityData &&
        r.varInt() == allEnt->id) {
      sawAll43Packet = true;
    }
  }
  CHECK(sawAll43Packet);

  // Modify slot 100..142 so all 43 serializers are emitted in dirtySince!
  allEnt->entityData().set(100, std::int8_t{2}, true);
  allEnt->entityData().set(101, 99, true);
  allEnt->entityData().set(102, std::int64_t{9876543}, true);
  allEnt->entityData().set(103, 4.5f, true);
  allEnt->entityData().set(104, std::string("world"), true);
  allEnt->entityData().set(105, std::string(R"({"text":"changed"})"), true);
  allEnt->entityData().set(106, std::optional<std::string>{}, true);
  allEnt->entityData().set(107, itemStack(Items::BREAD, 1), true);
  allEnt->entityData().set(108, false, true);
  allEnt->entityData().set(109, Rotations3f{4.0f, 5.0f, 6.0f}, true);
  allEnt->entityData().set(110, Pos{2, 65, 3}, true);
  allEnt->entityData().set(111, std::optional<Pos>{}, true);
  allEnt->entityData().set(112, Direction::East, true);
  allEnt->entityData().set(113, std::optional<EntityUuid>{}, true);
  allEnt->entityData().set(114, Blocks::DIRT.defaultState(), true);
  allEnt->entityData().set(115, std::optional<BlockState>{}, true);
  allEnt->entityData().set(116, ParticleOptionValue{8, -1, 2.0f}, true);
  allEnt->entityData().set(
      117,
      std::vector<ParticleOptionValue>{
          ParticleOptionValue{21, static_cast<std::int32_t>(0x26AABBCC), 1.0f}},
      true);
  allEnt->entityData().set(118, VillagerDataValue{1, 2, 3}, true);
  allEnt->entityData().set(119, std::optional<std::uint32_t>{}, true);
  allEnt->entityData().set(120, Pose::Standing, true);
  for (std::uint8_t id = 121; id <= 132; ++id)
    allEnt->entityData().set(id, 2, true);
  allEnt->entityData().set(133, std::optional<GlobalPosValue>{}, true);
  for (std::uint8_t id = 134; id <= 138; ++id)
    allEnt->entityData().set(id, 0, true);
  allEnt->entityData().set(139, Vector3f{1.0f, 2.0f, 3.0f}, true);
  allEnt->entityData().set(140, Quaternionf{0.0f, 0.0f, 0.0f, 1.0f}, true);
  allEnt->entityData().set(141, ProfileValue{std::string("Steve"), std::nullopt},
                           true);
  allEnt->entityData().set(142, 0, true);

  sessionA.broadcastEntities();
  CHECK(!sessionA.closed());
  bool sawDirty43 = false;
  for (auto &bytes : sessionA.takeOutput()) {
    auto body = popFrame(bytes);
    CHECK(body && bytes.empty());
    Reader r(*body);
    if (r.varInt() == data.playClientbound.setEntityData &&
        r.varInt() == allEnt->id) {
      sawDirty43 = true;
    }
  }
  CHECK(sawDirty43);

  // 5. LivingEntity DATA_EFFECT_PARTICLES (10) & DATA_EFFECT_AMBIENCE_ID (11) live wire encoding.
  auto pig = createMob(world, "minecraft:pig");
  pig->setPos(1.5, 64.0, 1.5);
  world.addEntity(pig);
  sessionA.broadcastEntities();
  (void)sessionA.takeOutput();

  pig->addEffect(MobEffectInstance{MobEffectId::Speed, 200, 0, false, true});
  pig->addEffect(MobEffectInstance{MobEffectId::TrialOmen, 200, 0, true, true});
  pig->syncDataFields();
  const auto &particles =
      pig->entityData().get<std::vector<ParticleOptionValue>>(
          LivingEntity::kDataEffectParticlesId);
  CHECK(particles.size() == 2);
  CHECK(particles[0].typeId == 21);
  CHECK(particles[1].typeId == 114);
  CHECK(!pig->entityData().get<bool>(LivingEntity::kDataEffectAmbienceId));

  sessionA.broadcastEntities();
  CHECK(!sessionA.closed());
  auto pigSers = takeSetEntityDataSerializers(sessionA, data, pig->id);
  CHECK(!pigSers.empty());

  pig->removeEffect(MobEffectId::Speed);
  pig->syncDataFields();
  CHECK(pig->entityData().get<bool>(LivingEntity::kDataEffectAmbienceId));
  pig->removeAllEffects();
  pig->syncDataFields();
  CHECK(pig->entityData().get<std::vector<ParticleOptionValue>>(
            LivingEntity::kDataEffectParticlesId)
            .empty());
  CHECK(!pig->entityData().get<bool>(LivingEntity::kDataEffectAmbienceId));
}
#endif

} // namespace

int main(int argc, char **argv) {
  testEntityEventConstantsAndHelpers();
  testEntityEventCallSites();
#ifdef TUFF_HAVE_PROTOCOL
  CHECK(argc >= 2);
  testProtocolRoutingAndAll43Serializers(argv[1]);
#else
  (void)argc;
  (void)argv;
#endif
  return 0;
}
