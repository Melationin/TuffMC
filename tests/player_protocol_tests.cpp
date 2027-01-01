#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/network/outbox.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;
using namespace tuff::net;

namespace {

void lpVector(Writer &out, Vec3 value) {
  auto clean = [](double n) {
    return std::isnan(n) ? 0.0
                         : std::clamp(n, -1.7179869183E10, 1.7179869183E10);
  };
  const double x = clean(value.x), y = clean(value.y), z = clean(value.z);
  const double length = std::max({std::abs(x), std::abs(y), std::abs(z)});
  if (length < 3.051944088384301E-5) {
    out.u8(0);
    return;
  }
  const auto scale = static_cast<std::uint64_t>(std::ceil(length));
  const auto pack = [scale](double n) {
    return static_cast<std::uint64_t>(
        std::floor((n / scale * 0.5 + 0.5) * 32766.0 + 0.5));
  };
  const bool partial = scale > 3;
  auto bits = (scale & 3) | (partial ? 4 : 0) | (pack(x) << 3) |
              (pack(y) << 18) | (pack(z) << 33);
  out.u8(static_cast<std::uint8_t>(bits));
  out.u8(static_cast<std::uint8_t>(bits >> 8));
  out.i32(static_cast<std::int32_t>(bits >> 16));
  if (partial)
    out.varInt(static_cast<std::int32_t>(scale >> 2));
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> packets;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader in(*body);
    const int id = in.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(in.pos),
                  body->end());
    packets.push_back({id, std::move(payload)});
  }
  return packets;
}

void joinPlayer(Session &session, const ProtocolData &data,
                const std::string &name) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(frame(0, out.data));

  out = {};
  out.string(name);
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Play);
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
}

void wireObservers(World &world, std::vector<Session *> &sessions) {
  world.observers().entityAddedObserver = [&](const Entity &entity) {
    for (Session *s : sessions)
      if (!s->closed())
        s->entityAdded(entity);
  };
  world.observers().entityRemovedObserver = [&](int entityId) {
    for (Session *s : sessions)
      if (!s->closed())
        s->entityRemoved(entityId);
  };
  world.observers().entityTrackingBroadcastObserver = [&]() {
    for (Session *s : sessions)
      if (!s->closed())
        s->broadcastEntities();
  };
  world.observers().entityTakenObserver = [&](int collectorId, int targetId, int amount) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendTakeItemEntity(collectorId, targetId, amount);
  };
  world.observers().hurtAnimationObserver = [&](int entityId, float hurtDir) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendHurtAnimation(entityId, hurtDir);
  };
  world.observers().entityAnimateObserver = [&](int entityId, std::uint8_t action) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendAnimate(entityId, action);
  };
  world.observers().entityEventObserver = [&](int entityId, std::uint8_t eventId) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendEntityEvent(entityId, eventId);
  };
}

void setCreativeSlotHelper(Session &session, const ProtocolData &data, int slot,
                           const std::string &itemId, int count = 1) {
  Writer w;
  w.i16(static_cast<std::int16_t>(slot));
  w.varInt(count);
  if (count > 0) {
    w.varInt(data.registry.itemId(itemId));
    w.varInt(0);
    w.varInt(0);
  }
  session.receive(
      frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
            w.data));
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face, int hand = 0, int seq = 1) {
  Writer w;
  w.varInt(hand);
  w.position(pos);
  w.varInt(static_cast<int>(face));
  w.f32(0.5f);
  w.f32(0.5f);
  w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(seq);
  session.receive(
      frame(data.packet("play", "serverbound", "use_item_on"), w.data));
}

void sendUseItemAir(Session &session, const ProtocolData &data, int hand = 0,
                    int seq = 1, float yaw = 0.0f, float pitch = 0.0f) {
  Writer w;
  w.varInt(hand);
  w.varInt(seq);
  w.f32(yaw);
  w.f32(pitch);
  session.receive(
      frame(data.packet("play", "serverbound", "use_item"), w.data));
}

void sendPlayerAction(Session &session, const ProtocolData &data, int action,
                      Pos pos, Direction face = Direction::Up, int seq = 1) {
  Writer w;
  w.varInt(action);
  w.position(pos);
  w.u8(static_cast<std::uint8_t>(face));
  w.varInt(seq);
  session.receive(
      frame(data.packet("play", "serverbound", "player_action"), w.data));
}

void sendMove(Session &session, const ProtocolData &data, Vec3 pos, float yaw,
              float pitch, bool onGround) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.f32(yaw);
  w.f32(pitch);
  w.u8(onGround ? 1 : 0);
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos_rot"), w.data));
}

void testAuthoritativePlayer(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  const Pos target{4, 63, 4};
  world.setBlock(target, Blocks::STONE.defaultState(), 2);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  opts.playerId = 2091;
  std::shared_ptr<ServerPlayer> player;
  World nether(netherDimensionType(), 1000000, "minecraft:the_nether");
  nether.loadChunk(0, 0);
  nether.setBlock(target, Blocks::STONE.defaultState(), 2);
  SessionProgression progression;
  {
    Session session(world, data, opts);
    session.setProgression(&progression);
    joinPlayer(session, data, "Authority");
    session.setGameMode(0);
    player = session.playerEntity();
    assert(player && &session.inventory() == &player->inventory);
    assert(player->menus && &session.carriedItem() == &player->menus->carriedItem);
    assert(player->progression && &player->progression->stats == &progression.stats());
    player->setPos({4.25, 64.0, 4.5});
    assert(session.playerPosition().x == 4.25);
    player->applyGameMode(2);
    assert(session.gameMode() == 2);
    session.setGameMode(1);
    setCreativeSlotHelper(session, data, 36, "minecraft:stone");
    assert(player->getInventoryItem(0).id() == "minecraft:stone");
    player->setSelectedSlot(1);
    (void)drainPackets(session);
    player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:apple", 2));
    assert(session.inventory()[1].count == 2);
    const int slotPacket = data.packet("play", "clientbound", "set_player_inventory");
    int sent = 0;
    for (const auto &packet : drainPackets(session))
      if (packet.id == slotPacket) {
        Reader in(packet.payload);
        assert(in.varInt() == 1);
        ++sent;
      }
    assert(sent == 1);
    session.setGameMode(0);
    auto &mode = player->gameModeController(world);
    sendPlayerAction(session, data, 0, target);
    assert(mode.breaking().current == target);
    sendPlayerAction(session, data, 2, target);
    assert(mode.breaking().delayed == target);
    assert(&mode == &player->gameModeController(world));
    // No connection or level-clock progress should complete the dig.
    for (int i = 0; i < 4; ++i)
      session.tick();
    assert(mode.breaking().delayed == target);
    DimensionStem stem{"minecraft:the_nether", "minecraft:the_nether", netherDimensionType()};
    session.switchDimension(nether, stem, opts.spawn);
    assert(&mode == &player->gameModeController(nether));
    assert(&mode.world() == &nether && !mode.breaking().active());
    assert(&player->progression->stats == &progression.stats());
    assert(&session.inventory() == &player->inventory && session.inventory()[1].count == 2);
    assert(!nether.getBlock(target).isAir());
  }
  auto &mode = player->gameModeController(nether);
  assert(!mode.breaking().active() && !mode.mined && !mode.refresh);
  player->setInventoryItem(1, {});
  assert(player->getInventoryItem(1).empty());
}

void testPearlTeleport(const ProtocolData &data) {
  for (const int wallZ : {8, 15}) {
    World world;
    world.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z)
        world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 2);
      for (int y = 64; y < 68; ++y)
        world.setBlock({x, y, wallZ}, Blocks::STONE.defaultState(), 2);
    }
    std::vector<Session *> sessions;
    wireObservers(world, sessions);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 2.5};
    opts.chunks = {{0, 0}};
    opts.playerId = 2101;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    sessions.push_back(&session);
    joinPlayer(session, data, "PearlPlayer");
    session.setGameMode(1);
    setCreativeSlotHelper(session, data, 36, "minecraft:ender_pearl");
    sendMove(session, data, opts.spawn, 0, 0, true);
    (void)drainPackets(session);
    sendUseItemAir(session, data);
    const int positionId = data.packet("play", "clientbound", "player_position");
    int id = -1;
    Vec3 dest{};
    for (int i = 0; i < 16 && id < 0; ++i) {
      world.tick();
      session.tick();
      for (const auto &pkt : drainPackets(session)) {
        if (pkt.id != positionId)
          continue;
        assert(id < 0);
        Reader r(pkt.payload);
        id = r.varInt();
        dest = {r.f64(), r.f64(), r.f64()};
        assert(r.f64() == 0 && r.f64() == 0 && r.f64() == 0);
        assert(r.f32() == 0 && r.f32() == 0);
        assert(r.i32() == 0x1f8 && r.empty());
      }
    }
    assert(id > 1 && dest.z >= wallZ - 2 && dest.z < wallZ);
    auto ack = [&](int token) {
      Writer w;
      w.varInt(token);
      session.receive(frame(data.packet("play", "serverbound",
                                        "accept_teleportation"), w.data));
    };
    ack(id - 1);
    sendMove(session, data, opts.spawn, 0, 0, true);
    assert((session.playerEntity()->position - dest).lengthSqr() < 1e-10);
    ack(id);
    dest.x += 0.1;
    sendMove(session, data, dest, 0, 0, false);
    assert((session.playerEntity()->position - dest).lengthSqr() < 1e-10);
  }
}

void testBatch2SyncAndCombat(const ProtocolData &data) {
  const int setHealthId = data.packet("play", "clientbound", "set_health");
  const int setEntityDataId =
      data.packet("play", "clientbound", "set_entity_data");
  const int cooldownId = data.packet("play", "clientbound", "cooldown");
  const int hurtAnimId = data.packet("play", "clientbound", "hurt_animation");
  const int animateId = data.packet("play", "clientbound", "animate");

  World world;
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         defaultState("stone"), 2);
    }
  }
  std::vector<Session *> sessions;
  wireObservers(world, sessions);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 2001;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  sessions.push_back(&session);
  joinPlayer(session, data, "CombatPlayer");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  assert(sp != nullptr);
  (void)drainPackets(session);

  // HUD set_health sync + cooldown + hurt_animation + self set_entity_data.
  sp->foodData.foodLevel = 14;
  sp->setSprinting(true);
  session.tick();
  bool sawHealth14 = false;
  bool sawSelfData = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == setHealthId) {
      Reader r(p.payload);
      assert(std::abs(r.f32() - 20.0f) < 1e-4f);
      assert(r.varInt() == 14);
      sawHealth14 = true;
    } else if (p.id == setEntityDataId) {
      Reader r(p.payload);
      if (r.varInt() == sp->id)
        sawSelfData = true;
    }
  }
  assert(sawHealth14 && sawSelfData);
  sp->setSprinting(false);
  sp->foodData.foodLevel = 20;

  sp->cooldowns.addCooldown("ender_pearl", 20);
  bool sawCdStart = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == cooldownId) {
      Reader r(p.payload);
      assert(r.string() == "minecraft:ender_pearl");
      assert(r.varInt() == 20);
      sawCdStart = true;
    }
  }
  assert(sawCdStart);
  for (int i = 0; i < 20; ++i)
    sp->cooldowns.tick();
  bool sawCdEnd = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == cooldownId) {
      Reader r(p.payload);
      assert(r.string() == "minecraft:ender_pearl");
      assert(r.varInt() == 0);
      sawCdEnd = true;
    }
  }
  assert(sawCdEnd);

  // hurt_animation packet sent on non-blocked damage.
  auto attacker = std::make_shared<Zombie>("minecraft:zombie");
  attacker->setPos({6.5, 64.0, 4.5});
  world.addEntity(attacker);
  DamageSource src =
      DamageSource::fromKind(DamageKind::MobAttack, attacker.get(), attacker.get());
  assert(sp->hurtServer(world, src, 2.0f));
  bool sawHurtAnim = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == hurtAnimId) {
      Reader r(p.payload);
      assert(r.varInt() == sp->id);
      (void)r.f32();
      sawHurtAnim = true;
    }
  }
  assert(sawHurtAnim);
  attacker->discard();
  sp->invulnerableTime = 0;

  // Equip diamond_sword in slot 0 via creative slot then back to survival.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:diamond_sword", 1);
  session.setGameMode(0);
  assert(std::abs(sp->attributeValue(AttributeId::AttackSpeed) - 1.6) < 1e-4);

  auto spawnTarget = [&](Vec3 pos, float hp = 40.0f) {
    auto z = std::make_shared<Zombie>("minecraft:zombie");
    z->setPos(pos);
    z->setNoAi(true);
    z->attributes().ensure(AttributeId::Armor).setBaseValue(0.0);
    z->attributes().setBaseValue(AttributeId::MaxHealth, hp);
    z->setHealth(hp);
    world.addEntity(z);
    world.tick();
    session.tick();
    (void)drainPackets(session);
    return z;
  };
  auto sendAttack = [&](int targetId) {
    Writer w;
    w.varInt(targetId);
    session.receive(frame(data.packet("play", "serverbound", "attack"), w.data));
  };

  // Uncharged attack (ticker == 0): weak scaled damage.
  auto weakTarget = spawnTarget({5.5, 64.0, 4.5});
  sp->resetAttackStrengthTicker();
  sendAttack(weakTarget->id);
  assert(weakTarget->health() > 37.0f && weakTarget->health() < 40.0f);

  // Full-charge critical hit: 1.5x damage + animate(action=4) + exhaustion.
  auto critTarget = spawnTarget({5.5, 64.0, 4.5});
  for (int t = 0; t < 15; ++t)
    world.tick();
  sendMove(session, data, {4.5, 65.0, 4.5}, 0.0f, 0.0f, false);
  sendMove(session, data, {4.5, 64.6, 4.5}, 0.0f, 0.0f, false);
  (void)drainPackets(session);
  const float exBefore = sp->foodData.exhaustionLevel;
  sendAttack(critTarget->id);
  assert(std::abs((40.0f - critTarget->health()) - 10.5f) < 0.1f);
  assert(sp->foodData.exhaustionLevel >= exBefore + 0.1f);
  bool sawCritAnimate = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == animateId) {
      Reader r(p.payload);
      if (r.varInt() == critTarget->id && r.u8() == 4)
        sawCritAnimate = true;
    }
  }
  assert(sawCritAnimate);

  // Return to ground and test sprint knockback (clears sprint).
  sendMove(session, data, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  auto sprintTarget = spawnTarget({5.5, 64.0, 4.5});
  for (int t = 0; t < 15; ++t)
    world.tick();
  {
    Writer pc;
    pc.varInt(sp->id);
    pc.varInt(1); // START_SPRINTING
    pc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "player_command"), pc.data));
  }
  assert(sp->isSprinting());
  sendAttack(sprintTarget->id);
  assert(!sp->isSprinting());
  assert(std::hypot(sprintTarget->deltaMovement.x,
                    sprintTarget->deltaMovement.z) > 0.3);

  // Sweeping edge on ground with Sword: damages nearby mob within 3 blocks.
  weakTarget->discard();
  critTarget->discard();
  sprintTarget->discard();
  sp->setItemSlot(
      EquipmentSlot::MainHand,
      withItemEnchantment(itemStack("minecraft:diamond_sword", 1),
                          "minecraft:sweeping_edge", 1));
  auto mainTarget = spawnTarget({5.5, 64.0, 4.5});
  auto sideTarget = spawnTarget({5.5, 64.0, 5.4});
  for (int t = 0; t < 15; ++t)
    world.tick();
  sendAttack(mainTarget->id);
  assert(mainTarget->health() < 34.0f);
  assert(sideTarget->health() < 40.0f);
}

void testBatch2DeathKeepInventoryAndRespawn(const ProtocolData &data) {
  const int setHealthId = data.packet("play", "clientbound", "set_health");
  const int combatKillId =
      data.packet("play", "clientbound", "player_combat_kill");
  const int respawnId = data.packet("play", "clientbound", "respawn");
  const int gameEventId = data.packet("play", "clientbound", "game_event");

  World world;
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         defaultState("stone"), 2);
    }
  }
  // Place a bed at (8, 64, 5) facing North -> head at (8, 64, 4).
  world.setBlock(
      {8, 64, 5},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "foot"),
      3);
  world.setBlock(
      {8, 64, 4},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "head"),
      3);

  ServerOptions opts;
  opts.spawn = {2.5, 64.0, 2.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 2002;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "DeathPlayer");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  assert(sp != nullptr);

  // Give normal item + vanishing_curse helmet + XP level 5 + bed respawn.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:diamond_sword", 1);
  session.setGameMode(0);
  sp->setItemSlot(
      EquipmentSlot::Head,
      withItemEnchantment(itemStack("minecraft:iron_helmet", 1),
                          "minecraft:vanishing_curse", 1));
  sp->giveExperienceLevels(5);
  sp->respawnPos = Pos{8, 64, 4};
  sp->respawnDimensionId = "minecraft:overworld";
  (void)drainPackets(session);

  DamageSource lethal = DamageSource::fromKind(DamageKind::Generic);
  lethal.bypassesArmor = true;
  lethal.bypassesInvulnerability = true;
  assert(sp->hurtServer(world, lethal, 100.0f));
  assert(!sp->isAlive());
  assert(session.inventory()[0].empty());

  bool sawZeroHealth = false, sawCombatKill = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == setHealthId) {
      Reader r(p.payload);
      if (r.f32() == 0.0f)
        sawZeroHealth = true;
    } else if (p.id == combatKillId) {
      Reader r(p.payload);
      if (r.varInt() == sp->id)
        sawCombatKill = true;
    }
  }
  assert(sawZeroHealth && sawCombatKill);

  bool foundDroppedSword = false, foundHelmet = false;
  int droppedXpTotal = 0;
  int droppedXpOrbs = 0;
  for (const auto &e : world.entities) {
    if (const auto *itemEnt = dynamic_cast<const ItemEntity *>(e.get())) {
      if (itemEnt->item.id() == "minecraft:diamond_sword") {
        foundDroppedSword = true;
        assert(itemEnt->pickupDelay == 40);
        assert(std::abs(itemEnt->position.y - (sp->eyePosition().y - 0.3)) <
               1e-6);
      }
      if (itemEnt->item.id() == "minecraft:iron_helmet")
        foundHelmet = true;
    } else if (const auto *orb =
                   dynamic_cast<const ExperienceOrb *>(e.get())) {
      droppedXpTotal += orb->xpValue * orb->count;
      ++droppedXpOrbs;
    }
  }
  assert(foundDroppedSword && !foundHelmet && droppedXpTotal == 35 &&
         droppedXpOrbs > 1);

  // Respawn to valid bed.
  {
    Writer cc;
    cc.varInt(0); // PERFORM_RESPAWN
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
  }
  assert(sp->isAlive());
  assert(sp->health() == sp->maxHealth());
  assert(std::abs(sp->position.x - 8.5) < 3.0 &&
         std::abs(sp->position.z - 4.5) < 3.0);
  bool sawRespawnNoKeep = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == respawnId) {
      Reader r(p.payload);
      (void)r.varInt();
      (void)r.string();
      (void)r.i64();
      (void)r.u8();
      (void)r.u8();
      (void)r.bool_();
      (void)r.bool_();
      if (r.bool_()) { // lastDeathLocation (S5A-P1-17)
        (void)r.string();
        (void)r.position();
      }
      (void)r.varInt();
      (void)r.varInt();
      assert(r.u8() == 0); // dataToKeep = 0
      sawRespawnNoKeep = true;
    }
  }
  assert(sawRespawnNoKeep);

  // Break bed -> missing respawn block falls back to options_.spawn + game_event(0).
  world.removeBlock({8, 64, 4});
  world.removeBlock({8, 64, 5});
  sp->invulnerableTime = 0;
  assert(sp->hurtServer(world, lethal, 100.0f));
  {
    Writer cc;
    cc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
  }
  assert((sp->position - opts.spawn).lengthSqr() < 0.01);
  bool sawNoRespawnBlock = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == gameEventId) {
      Reader r(p.payload);
      if (r.u8() == 0)
        sawNoRespawnBlock = true;
    }
  }
  assert(sawNoRespawnBlock);

  // keep_inventory = true preserves items & XP; death respawn still sets dataToKeep = 0 per Vanilla 26.1 (S5A-P1-17).
  world.rules.keepInventory = true;
  sp->respawnPos.reset();
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:golden_apple", 2);
  session.setGameMode(0);
  sp->giveExperienceLevels(4);
  sp->invulnerableTime = 0;
  assert(sp->hurtServer(world, lethal, 100.0f));
  assert(session.inventory()[0].id() == "minecraft:golden_apple" &&
         session.inventory()[0].count == 2);
  {
    Writer cc;
    cc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
  }
  assert(session.inventory()[0].id() == "minecraft:golden_apple");
  assert(sp->experienceLevel == 4);
  bool sawRespawnKeep = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == respawnId) {
      Reader r(p.payload);
      (void)r.varInt();
      (void)r.string();
      (void)r.i64();
      (void)r.u8();
      (void)r.u8();
      (void)r.bool_();
      (void)r.bool_();
      if (r.bool_()) { // lastDeathLocation (S5A-P1-17)
        (void)r.string();
        (void)r.position();
      }
      (void)r.varInt();
      (void)r.varInt();
      assert(r.u8() == 0);
      sawRespawnKeep = true;
    }
  }
  assert(sawRespawnKeep);
}

void testDragonTrackingAndAttack(const ProtocolData &data) {
  World world;
  for (int x = -9; x <= 9; ++x)
    for (int z = -9; z <= 9; ++z)
      world.loadChunk(x, z);
  std::vector<Session *> sessions;
  wireObservers(world, sessions);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.playerId = world.allocateEntityId();
  opts.spawnPlayerEntity = true;
  opts.chunks.clear();
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z)
      opts.chunks.push_back({x, z});
  Session session(world, data, opts);
  sessions.push_back(&session);
  joinPlayer(session, data, "DragonTester");
  session.setGameMode(0);
  (void)drainPackets(session);
  const int add = data.packet("play", "clientbound", "add_entity");
  const int dragonType = data.registry.entityTypeId("minecraft:ender_dragon");
  auto spawns = [&] {
    std::vector<int> ids;
    session.broadcastEntities();
    for (const auto &packet : drainPackets(session)) {
      if (packet.id != add)
        continue;
      Reader r(packet.payload);
      const int id = r.varInt();
      (void)r.raw(16);
      if (r.varInt() == dragonType)
        ids.push_back(id);
    }
    return ids;
  };
  auto &fight = world.ensureDragonFight();
  fight.tick(world);
  std::shared_ptr<EnderDragon> dragon;
  for (const auto &entity : world.entities)
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(entity))
      dragon = d;
  assert(dragon && dragon->spawnReason() == EntitySpawnReason::Event);
  assert(dragon->yaw == dragon->getYHeadRot() && dragon->yaw == dragon->oldYaw);
  assert(dragon->currentPhaseId() == EnderDragonPhaseId::HoldingPattern);
  assert(spawns() == std::vector<int>{dragon->id});
  world.tick();
  assert(spawns().empty());
  int next = dragon->id;
  for (auto *part : dragon->subEntities()) {
    assert(part->id == ++next);
    session.entityAdded(*part);
  }
  assert(spawns().empty());
  auto attack = [&](int id) {
    Writer out;
    out.varInt(id);
    session.receive(frame(data.packet("play", "serverbound", "attack"), out.data));
  };
  const auto hp = dragon->health();
  attack(dragon->head().id);
  assert(dragon->health() == hp); // Out of reach.
  dragon->head().setPos(session.playerEntity()->eyePosition());
  attack(dragon->head().id);
  assert(dragon->health() < hp);
  auto second = std::make_shared<EnderDragon>();
  second->setPos(5, 90, 5);
  world.addEntity(second);
  assert(spawns() == std::vector<int>{second->id});
  sessions.clear();
}

void testBatch2AdventureBedAndConsumables(const ProtocolData &data) {
  const int entityEventId = data.packet("play", "clientbound", "entity_event");
  const int explosionId = data.packet("play", "clientbound", "explode");

  World world;
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         defaultState("stone"), 2);
    }
  }
  world.setBlock({6, 64, 5}, Blocks::STONE.defaultState(), 3);
  world.setBlock({7, 64, 5}, Blocks::CHEST.defaultState(), 3);
  world.setBlock(
      {5, 64, 6},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "foot"),
      3);
  world.setBlock(
      {5, 64, 5},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "head"),
      3);

  std::vector<Session *> sessions;
  wireObservers(world, sessions);
  world.observers().explosionObserver = [&](Vec3 c, float r, int bc) {
    for (Session *s : sessions)
      if (!s->closed())
        s->explosion(c, r, bc);
  };

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 2003;
  opts.spawnPlayerEntity = true;
  opts.commandPermissionLevel = 2;
  opts.grantDebugRedstoneKit = true;
  Session session(world, data, opts);
  sessions.push_back(&session);
  joinPlayer(session, data, "AdventurePlayer");
  auto sp = session.playerEntity();
  assert(sp != nullptr);

  // Switch to Adventure via change_game_mode packet; blocks break/place, allows chest.
  {
    Writer gm;
    gm.varInt(2);
    session.receive(
        frame(data.packet("play", "serverbound", "change_game_mode"), gm.data));
  }
  assert(session.gameMode() == 2);
  assert(!sp->mayBuild);
  sendPlayerAction(session, data, 0, {6, 64, 5});
  assert(world.getBlock({6, 64, 5}).is(Blocks::STONE));
  sendUseItemOn(session, data, {6, 63, 5}, Direction::Up, 0, 2);
  assert(world.getBlock({6, 64, 5}).is(Blocks::STONE)); // hotbar 0 smooth_stone not placed at 6,64,6?
  sendUseItemOn(session, data, {6, 64, 5}, Direction::Up, 0, 3);
  assert(world.getBlock({6, 65, 5}).isAir());
  sendUseItemOn(session, data, {7, 64, 5}, Direction::Up, 0, 4);
  assert(session.openContainerId() > 0);
  {
    Writer cc;
    cc.varInt(session.openContainerId());
    session.receive(
        frame(data.packet("play", "serverbound", "container_close"), cc.data));
  }

  // player_abilities flying ignored in Survival, honored in Creative.
  session.setGameMode(0);
  {
    Writer ab;
    ab.u8(0x02);
    session.receive(
        frame(data.packet("play", "serverbound", "player_abilities"), ab.data));
    assert(!sp->flying);
    session.setGameMode(1);
    session.receive(
        frame(data.packet("play", "serverbound", "player_abilities"), ab.data));
    assert(sp->flying);
  }
  session.setGameMode(0);

  // Bed validation: day -> set_spawn + no_sleep; night w/ monster -> not_safe; safe night -> sleep + wake.
  world.setDayTime(6000);
  (void)drainPackets(session);
  sendUseItemOn(session, data, {5, 64, 6}, Direction::Up, 0, 5);
  assert(sp->respawnPos == std::optional<Pos>(Pos{5, 64, 5}));
  assert(!sp->isSleeping());

  world.setDayTime(13000);
  auto monster = std::make_shared<Zombie>("minecraft:zombie");
  monster->setPos({8.5, 64.0, 5.5});
  world.addEntity(monster);
  sendUseItemOn(session, data, {5, 64, 6}, Direction::Up, 0, 6);
  assert(!sp->isSleeping());
  world.removeEntity(monster);

  sendUseItemOn(session, data, {5, 64, 6}, Direction::Up, 0, 7);
  assert(sp->isSleeping());
  assert(sp->sleepingPos() == std::optional<Pos>(Pos{5, 64, 5}));
  assert(propertyValue(world.getBlock({5, 64, 5}), PropertyKind::Occupied, 0) ==
         1);
  {
    (void)drainPackets(session);
    Writer wake;
    wake.varInt(sp->id);
    wake.varInt(0); // STOP_SLEEPING
    wake.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "player_command"), wake.data));
    const int playerPosId = data.packet("play", "clientbound", "player_position");
    int wakeTpId = -1;
    for (const auto &p : drainPackets(session)) {
      if (p.id == playerPosId) {
        Reader r(p.payload);
        wakeTpId = r.varInt();
      }
    }
    assert(wakeTpId > 0);
    Writer ack;
    ack.varInt(wakeTpId);
    session.receive(
        frame(data.packet("play", "serverbound", "accept_teleportation"),
              ack.data));
  }
  assert(!sp->isSleeping());
  assert(propertyValue(world.getBlock({5, 64, 5}), PropertyKind::Occupied, 0) ==
         0);

  // Timed Food, Drinkable Potion, Milk Bucket.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:cooked_beef", 2);
  setCreativeSlotHelper(session, data, 37, "minecraft:dried_kelp", 1);
  setCreativeSlotHelper(session, data, 38, "minecraft:milk_bucket", 1);
  session.setGameMode(0);
  sp->foodData.foodLevel = 10;
  sp->foodData.saturationLevel = 0.0f;

  // Start eating cooked_beef, then release early -> NOT consumed!
  sendUseItemAir(session, data, 0, 8);
  assert((sp->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) != 0);
  for (int t = 0; t < 10; ++t) {
    world.tick();
    session.tick();
  }
  assert(session.inventory()[0].count == 2);
  sendPlayerAction(session, data, 5, {0, 0, 0}); // RELEASE_USE_ITEM
  assert((sp->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) == 0);
  assert(session.inventory()[0].count == 2);
  assert(sp->foodData.foodLevel == 10);

  // Complete full 32 ticks -> consumed + entity_event(9).
  sendUseItemAir(session, data, 0, 9);
  (void)drainPackets(session);
  for (int t = 0; t < 32; ++t) {
    world.tick();
    session.tick();
  }
  assert(session.inventory()[0].count == 1);
  assert(sp->foodData.foodLevel == 18);
  bool sawFinishUse = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == entityEventId) {
      Reader r(p.payload);
      if (r.i32() == sp->id && r.u8() == 9)
        sawFinishUse = true;
    }
  }
  assert(sawFinishUse);

  // Drink potion (slot 3) -> glass_bottle + effect, then milk_bucket (slot 2) -> bucket + effects cleared.
  session.setGameMode(1);
  // Select slot 1 (dried_kelp) first -> 16 ticks.
  {
    Writer s1;
    s1.i16(1);
    session.receive(
        frame(data.packet("play", "serverbound", "set_carried_item"), s1.data));
  }
  session.setGameMode(0);
  sendUseItemAir(session, data, 0, 10);
  for (int t = 0; t < 16; ++t) {
    world.tick();
    session.tick();
  }
  assert(session.inventory()[1].empty());
  assert(sp->foodData.foodLevel == 19);

  // Give drinkable minecraft:potion (swiftness) via set_creative_mode_slot in slot 3.
  session.setGameMode(1);
  {
    Writer cw;
    cw.i16(static_cast<std::int16_t>(36 + 3));
    cw.varInt(1);
    cw.varInt(data.registry.itemId("minecraft:potion"));
    cw.varInt(1); // added component count
    cw.varInt(0); // removed component count
    Writer c51;
    c51.bool_(true);
    c51.varInt(potionByName("minecraft:swiftness")->registryId);
    c51.bool_(false); // no custom_color
    c51.varInt(0);    // 0 custom_effects
    c51.bool_(false); // no custom_name
    cw.varInt(51);
    cw.varInt(static_cast<int>(c51.data.size()));
    cw.raw(c51.data);
    session.receive(
        frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
              cw.data));
    Writer s3;
    s3.i16(3);
    session.receive(
        frame(data.packet("play", "serverbound", "set_carried_item"), s3.data));
  }
  session.setGameMode(0);
  sendUseItemAir(session, data, 0, 11);
  for (int t = 0; t < 32; ++t) {
    world.tick();
    session.tick();
  }
  assert(session.inventory()[3].id() == "minecraft:glass_bottle");
  assert(sp->hasEffect(MobEffectId::Speed));

  // Drink milk_bucket in slot 2 -> bucket + clears Speed effect.
  {
    Writer s2;
    s2.i16(2);
    session.receive(
        frame(data.packet("play", "serverbound", "set_carried_item"), s2.data));
  }
  sendUseItemAir(session, data, 0, 12);
  for (int t = 0; t < 32; ++t) {
    world.tick();
    session.tick();
  }
  assert(session.inventory()[2].id() == "minecraft:bucket");
  assert(!sp->hasEffect(MobEffectId::Speed));

  // Nether bed explodes!
  World netherWorld(netherDimensionType(), 1000, "minecraft:the_nether");
  netherWorld.loadChunk(0, 0);
  netherWorld.setBlock(
      {5, 64, 6},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "foot"),
      3);
  netherWorld.setBlock(
      {5, 64, 5},
      Blocks::RED_BED.defaultState()
          .with("facing", "north")
          .with("part", "head"),
      3);
  bool netherExploded = false;
  netherWorld.observers().explosionObserver = [&](Vec3, float radius, int) {
    if (std::abs(radius - 5.0f) < 1e-4f)
      netherExploded = true;
  };
  Session netherSession(netherWorld, data, opts);
  joinPlayer(netherSession, data, "NetherBed");
  (void)drainPackets(netherSession);
  sendUseItemOn(netherSession, data, {5, 64, 6}, Direction::Up, 0, 12);
  assert(netherExploded);
  assert(netherWorld.getBlock({5, 64, 5}).isAir());
  assert(netherWorld.getBlock({5, 64, 6}).isAir());
  (void)explosionId;
}

void testSessionWorldDetachmentAndThreadAffinity(const ProtocolData &data) {
  const std::thread::id worldThreadId = std::this_thread::get_id();

  struct TransportStub {
    OutboundQueue<> outbox;
    std::atomic<bool> dead{false};
    std::atomic<bool> closing{false};
    std::atomic<bool> flushed{false};
  };

  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.rawSetBlock({x, 63, z}, defaultState("stone"));

  struct RemovalRecord {
    int entityId = 0;
    std::thread::id threadId;
  };
  std::vector<RemovalRecord> removals;
  std::vector<std::unique_ptr<Session>> ownedSessions;

  world.observers().entityAddedObserver = [&](const Entity &entity) {
    assert(std::this_thread::get_id() == worldThreadId);
    for (auto &s : ownedSessions)
      if (s && !s->closed() && !s->isWorldDetached())
        s->entityAdded(entity);
  };
  world.observers().entityRemovedObserver = [&](int entityId) {
    assert(std::this_thread::get_id() == worldThreadId);
    removals.push_back({entityId, std::this_thread::get_id()});
    for (auto &s : ownedSessions)
      if (s && !s->closed() && !s->isWorldDetached())
        s->entityRemoved(entityId);
  };

  auto makeOpts = [&](int pid, Vec3 spawn) {
    ServerOptions opts;
    opts.spawn = spawn;
    opts.chunks = {{0, 0}};
    opts.playerId = pid;
    opts.spawnPlayerEntity = true;
    return opts;
  };

  // Part 1: Normal disconnect + observer + idempotent detachFromWorld while
  // writer thread still holds TransportStub handle until after ~Session().
  auto aliceTransport = std::make_shared<TransportStub>();
  auto bobTransport = std::make_shared<TransportStub>();

  std::mutex writerMutex;
  std::condition_variable writerCv;
  std::vector<std::shared_ptr<TransportStub>> writerActive{aliceTransport,
                                                           bobTransport};
  bool writerStop = false;
  std::atomic<std::thread::id> writerThreadId{};
  std::thread writerThread([&] {
    writerThreadId.store(std::this_thread::get_id(), std::memory_order_release);
    OutboundQueue<>::Batch batch;
    for (;;) {
      std::vector<std::shared_ptr<TransportStub>> snapshot;
      {
        std::unique_lock lock(writerMutex);
        writerCv.wait(lock, [&] {
          return writerStop ||
                 std::any_of(writerActive.begin(), writerActive.end(),
                             [](const auto &t) {
                               return t && !t->outbox.empty();
                             });
        });
        snapshot = writerActive;
        if (writerStop &&
            std::all_of(snapshot.begin(), snapshot.end(), [](const auto &t) {
              return !t || t->outbox.empty();
            })) {
          break;
        }
      }
      for (auto &t : snapshot) {
        if (!t)
          continue;
        while (t->outbox.tryPop(batch)) {
          for (auto &pkt : batch.packets) {
            if (pkt.stillValid && !pkt.stillValid())
              continue;
            if (pkt.deferred)
              (void)pkt.deferred();
          }
          t->outbox.complete(batch);
        }
        if (t->closing.load(std::memory_order_acquire))
          t->flushed.store(true, std::memory_order_release);
      }
    }
  });

  const int aliceId = world.allocateEntityId();
  const int bobId = world.allocateEntityId();
  ownedSessions.push_back(
      std::make_unique<Session>(world, data, makeOpts(aliceId, {4.5, 64.0, 4.5})));
  ownedSessions.push_back(
      std::make_unique<Session>(world, data, makeOpts(bobId, {6.5, 64.0, 6.5})));

  joinPlayer(*ownedSessions[0], data, "Alice");
  joinPlayer(*ownedSessions[1], data, "Bob");
  world.tick();
  ownedSessions[0]->tick();
  ownedSessions[1]->tick();

  // Hand output items to the writer thread via OutboundQueue SPSC producer.
  {
    auto items = ownedSessions[0]->takeOutputItems();
    assert(aliceTransport->outbox.tryPush(items, false));
    auto bobItems = ownedSessions[1]->takeOutputItems();
    assert(bobTransport->outbox.tryPush(bobItems, false));
    writerCv.notify_one();
  }

  assert(world.entities.size() == 2);
  assert(ownedSessions[0]->playerEntity() != nullptr);
  assert(ownedSessions[1]->playerEntity() != nullptr);

  // Simulate transport disconnect (EOF / write error) on Alice while
  // writerThread still retains aliceTransport: detachFromWorld() must run on
  // worldThreadId, be idempotent, and destroy Session on worldThreadId before
  // writerThread drops aliceTransport.
  aliceTransport->dead.store(true, std::memory_order_release);
  auto aliceEntity = ownedSessions[0]->playerEntity();
  assert(aliceEntity != nullptr);
  ownedSessions[0]->detachFromWorld();
  assert(ownedSessions[0]->isWorldDetached());
  assert(ownedSessions[0]->playerEntity() == nullptr);
  assert(aliceEntity->isRemoved());
  ownedSessions[0]->detachFromWorld(); // Idempotent second call.
  assert(removals.size() == 1 && removals[0].entityId == aliceId &&
         removals[0].threadId == worldThreadId);

  // Destroy Alice's Session on world thread while writerThread still holds
  // aliceTransport.
  ownedSessions[0].reset();
  world.tick();
  assert(world.entities.size() == 1);
  assert(world.entities[0]->id == bobId);

  // Only now allow writerThread to drop aliceTransport off-thread.
  {
    std::lock_guard lock(writerMutex);
    writerActive[0].reset();
    writerCv.notify_one();
  }
  aliceTransport.reset();

  // Part 2: Output backlog overflow detaches immediately on worldThreadId.
  const int charlieId = world.allocateEntityId();
  auto charlieSession =
      std::make_unique<Session>(world, data, makeOpts(charlieId, {8.5, 64.0, 8.5}));
  joinPlayer(*charlieSession, data, "Charlie");
  auto charlieEntity = charlieSession->playerEntity();
  assert(charlieEntity != nullptr);
  assert(world.entities.size() == 2);
  const std::string bigChat(65535, 'x');
  for (int i = 0; i < 300 && !charlieSession->closed(); ++i)
    charlieSession->sendSystemChat(bigChat);
  assert(charlieSession->closed());
  assert(charlieSession->isWorldDetached());
  assert(charlieSession->playerEntity() == nullptr);
  assert(charlieEntity->isRemoved());
  assert(removals.size() == 2 && removals[1].entityId == charlieId &&
         removals[1].threadId == worldThreadId);
  charlieSession.reset();
  world.tick();
  assert(world.entities.size() == 1);

  // Part 3: Server shutdown handoff detaches remaining active sessions (Bob) on
  // worldThreadId BEFORE writerThread stops and drops bobTransport.
  auto bobEntity = ownedSessions[1]->playerEntity();
  assert(bobEntity != nullptr);
  ownedSessions[1]->detachFromWorld();
  assert(ownedSessions[1]->isWorldDetached());
  assert(ownedSessions[1]->playerEntity() == nullptr);
  assert(bobEntity->isRemoved());
  ownedSessions[1].reset();
  ownedSessions.clear();
  world.tick();
  assert(world.entities.empty());
  assert(removals.size() == 3 && removals[2].entityId == bobId &&
         removals[2].threadId == worldThreadId);

  {
    std::lock_guard lock(writerMutex);
    writerStop = true;
    writerCv.notify_all();
  }
  writerThread.join();
  assert(writerThreadId.load(std::memory_order_acquire) != std::thread::id{});
  assert(writerThreadId.load(std::memory_order_acquire) != worldThreadId);
}

void testStage3AAdvancedItemProtocol(const ProtocolData &data) {
  const int openBookId = data.packet("play", "clientbound", "open_book");
  const int mapItemDataId =
      data.packet("play", "clientbound", "map_item_data");

  World world;
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         defaultState("grass_block"), 2);
        }
      }
    }
  }
  std::vector<Session *> sessions;
  wireObservers(world, sessions);
  std::vector<std::string> playedSounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    playedSounds.push_back(ev.soundId);
  };

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 3001;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  sessions.push_back(&session);
  joinPlayer(session, data, "Stage3Player");
  auto sp = session.playerEntity();
  assert(sp != nullptr);
  (void)drainPackets(session);

  auto sendInvClick = [&](int slot, int btn, int mode = 0) {
    Writer w;
    w.varInt(0);
    w.varInt(1);
    w.i16(static_cast<std::int16_t>(slot));
    w.u8(static_cast<std::uint8_t>(btn));
    w.varInt(mode);
    w.varInt(0);
    w.bool_(false);
    session.receive(
        frame(data.packet("play", "serverbound", "container_click"), w.data));
  };
  auto sendBundleSelect = [&](int slotId, int selectedIdx) {
    Writer w;
    w.varInt(slotId);
    w.varInt(selectedIdx);
    session.receive(frame(
        data.packet("play", "serverbound", "bundle_item_selected"), w.data));
  };
  auto selectHotbar = [&](int slot) {
    Writer w;
    w.i16(static_cast<std::int16_t>(slot));
    session.receive(
        frame(data.packet("play", "serverbound", "set_carried_item"), w.data));
  };

  // 1. Bundle: bundle_item_selected + container_click insert & extract.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:bundle", 1);
  setCreativeSlotHelper(session, data, 37, "minecraft:diamond", 3);
  setCreativeSlotHelper(session, data, 38, "minecraft:emerald", 2);
  setCreativeSlotHelper(session, data, 39, "minecraft:air", 0);
  session.setGameMode(0);

  // Pick up diamonds (slot 37) and insert into bundle (slot 36) via left click.
  sendInvClick(37, 0);
  assert(session.carriedItem().id() == "minecraft:diamond" &&
         session.carriedItem().count == 3);
  sendInvClick(36, 0);
  assert(session.carriedItem().empty());
  assert(session.inventory()[1].empty());

  // Pick up emeralds (slot 38) and insert into bundle (slot 36) via left click.
  sendInvClick(38, 0);
  assert(session.carriedItem().id() == "minecraft:emerald" &&
         session.carriedItem().count == 2);
  sendInvClick(36, 0);
  assert(session.carriedItem().empty());
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->get<ComponentId::BundleContents>() && session.inventory()[0].components->get<ComponentId::BundleContents>()->size() == 2);
  assert((*session.inventory()[0].components->get<ComponentId::BundleContents>())[0].id() ==
         "minecraft:emerald");
  assert((*session.inventory()[0].components->get<ComponentId::BundleContents>())[1].id() ==
         "minecraft:diamond");

  // Select index 1 (diamond) via bundle_item_selected, then right-click extract.
  sendBundleSelect(36, 1);
  sendInvClick(36, 1);
  assert(session.carriedItem().id() == "minecraft:diamond" &&
         session.carriedItem().count == 3);
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->get<ComponentId::BundleContents>() && session.inventory()[0].components->get<ComponentId::BundleContents>()->size() == 1);
  assert((*session.inventory()[0].components->get<ComponentId::BundleContents>())[0].id() ==
         "minecraft:emerald");
  // Place diamonds in slot 37.
  sendInvClick(37, 0);
  assert(session.carriedItem().empty());
  assert(session.inventory()[1].id() == "minecraft:diamond" &&
         session.inventory()[1].count == 3);

  // Pick up bundle with left click, insert diamonds from slot 37, extract to slot 39.
  sendInvClick(36, 0);
  assert(session.carriedItem().id() == "minecraft:bundle");
  sendInvClick(37, 0);
  assert(session.inventory()[1].empty());
  assert(session.carriedItem().components &&
         session.carriedItem().components->get<ComponentId::BundleContents>() && session.carriedItem().components->get<ComponentId::BundleContents>()->size() == 2);
  sendBundleSelect(39, -1); // reset selection should be accepted cleanly
  sendInvClick(39, 1);      // right-click empty slot extracts top item (diamond)
  assert(session.inventory()[3].id() == "minecraft:diamond" &&
         session.inventory()[3].count == 3);
  sendInvClick(36, 0); // put bundle back in slot 36
  assert(session.carriedItem().empty());

  // 2. Writable Book -> open_book -> edit_book draft -> sign to written_book.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:writable_book", 1);
  session.setGameMode(0);
  selectHotbar(0);
  (void)drainPackets(session);

  sendUseItemAir(session, data, 0, 1);
  bool sawOpenBook = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == openBookId) {
      Reader r(p.payload);
      assert(r.varInt() == 0);
      assert(r.empty());
      sawOpenBook = true;
    }
  }
  assert(sawOpenBook);

  // Draft update via edit_book (no title).
  {
    Writer w;
    w.varInt(0); // slot 0
    w.varInt(2); // 2 pages
    w.string("Draft Page 1");
    w.string("Draft Page 2");
    w.bool_(false); // no title
    session.receive(
        frame(data.packet("play", "serverbound", "edit_book"), w.data));
  }
  assert(session.inventory()[0].id() == "minecraft:writable_book");
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->get<ComponentId::WritableBookContent>() && session.inventory()[0].components->get<ComponentId::WritableBookContent>()->pages.size() == 2);
  assert(session.inventory()[0].components->get<ComponentId::WritableBookContent>()->pages[0] ==
         "Draft Page 1");

  // Sign book via edit_book (with title).
  {
    Writer w;
    w.varInt(0);
    w.varInt(2);
    w.string("Chapter 1");
    w.string("The End");
    w.bool_(true);
    w.string("Tuff Book");
    session.receive(
        frame(data.packet("play", "serverbound", "edit_book"), w.data));
  }
  assert(session.inventory()[0].id() == "minecraft:written_book");
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->has(ComponentId::WrittenBookContent));
  assert(session.inventory()[0].components->get<ComponentId::WrittenBookContent>()->title ==
         "Tuff Book");
  assert(session.inventory()[0].components->get<ComponentId::WrittenBookContent>()->author ==
         "Stage3Player");
  assert(session.inventory()[0].components->get<ComponentId::WrittenBookContent>()->generation == 0);
  assert(session.inventory()[0].components->get<ComponentId::WrittenBookContent>()->pages.size() ==
         2);

  // Use signed written_book -> receives open_book and resolves content.
  (void)drainPackets(session);
  sendUseItemAir(session, data, 0, 2);
  bool sawSignedOpenBook = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == openBookId) {
      Reader r(p.payload);
      assert(r.varInt() == 0);
      assert(r.empty());
      sawSignedOpenBook = true;
    }
  }
  assert(sawSignedOpenBook);
  assert(session.inventory()[0].components->get<ComponentId::WrittenBookContent>()->resolved);

  // 3. Map: use_item on minecraft:map -> filled_map + valid map_item_data packet.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:map", 1);
  session.setGameMode(0);
  (void)drainPackets(session);

  sendUseItemAir(session, data, 0, 3);
  assert(session.inventory()[0].id() == "minecraft:filled_map");
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->has(ComponentId::MapId));
  const int createdMapId = *session.inventory()[0].components->get<ComponentId::MapId>();

  auto assertValidMapPacket = [&](const std::vector<CapturedPacket> &pkts) {
    bool sawMapData = false;
    for (const auto &p : pkts) {
      if (p.id != mapItemDataId)
        continue;
      Reader r(p.payload);
      assert(r.varInt() == createdMapId);
      assert(r.u8() == 0); // scale 0
      assert(!r.bool_());   // not locked
      if (r.bool_()) {
        const int decCount = r.varInt();
        for (int i = 0; i < decCount; ++i) {
          (void)r.varInt();
          (void)r.u8();
          (void)r.u8();
          (void)r.u8();
          if (r.bool_()) {
            const std::uint8_t tag = r.u8();
            assert(tag == 8);
            const std::int16_t len = r.i16();
            (void)r.raw(static_cast<std::size_t>(len));
          }
        }
      }
      assert(r.u8() == 128);
      assert(r.u8() == 128);
      assert(r.u8() == 0);
      assert(r.u8() == 0);
      const int byteLen = r.varInt();
      assert(byteLen == 128 * 128);
      const auto pixels = r.raw(static_cast<std::size_t>(byteLen));
      assert(r.empty());
      bool hasNonZeroColor = false;
      for (std::uint8_t c : pixels) {
        if (c != 0) {
          hasNonZeroColor = true;
          break;
        }
      }
      assert(hasNonZeroColor);
      sawMapData = true;
    }
    assert(sawMapData);
  };
  assertValidMapPacket(drainPackets(session));

  // Periodic tick updates held map every 10 game ticks.
  while (world.gameTime() % 10 != 9)
    world.tick();
  (void)drainPackets(session);
  world.tick();
  session.tick();
  assertValidMapPacket(drainPackets(session));

  // 4. Shield continuous-use & RELEASE_USE_ITEM.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:shield", 1);
  session.setGameMode(0);
  sendUseItemAir(session, data, 0, 4);
  assert((sp->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) != 0);
  assert(sp->isUsingItem());
  for (int t = 0; t < 6; ++t) {
    world.tick();
    session.tick();
  }
  assert(sp->isBlocking());
  sendPlayerAction(session, data, 5, {0, 0, 0}); // RELEASE_USE_ITEM
  assert((sp->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) == 0);
  assert(!sp->isUsingItem());
  assert(!sp->isBlocking());

  // 5. Spyglass continuous-use & RELEASE_USE_ITEM sound.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:spyglass", 1);
  session.setGameMode(0);
  playedSounds.clear();
  sendUseItemAir(session, data, 0, 5);
  assert(sp->isUsingItem());
  assert(std::find(playedSounds.begin(), playedSounds.end(),
                   "minecraft:item.spyglass.use") != playedSounds.end());
  sendPlayerAction(session, data, 5, {0, 0, 0});
  assert(!sp->isUsingItem());
  assert(std::find(playedSounds.begin(), playedSounds.end(),
                   "minecraft:item.spyglass.stop_using") !=
         playedSounds.end());

  // 6. Brush use_item_on + tick progression to completion.
  const Pos susPos{4, 64, 2};
  world.setBlock(susPos, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
  if (auto be = brushableEntityAt(world, susPos)) {
    be->item = itemStack("minecraft:diamond", 1);
  }
  // Aim player view directly at susPos so per-tick BrushItem raycast stays on target.
  {
    const Vec3 eye = sp->position + Vec3{0.0, 1.62, 0.0};
    const Vec3 delta = Vec3{susPos.x + 0.5, susPos.y + 0.5, susPos.z + 0.5} - eye;
    const double horiz = std::sqrt(delta.x * delta.x + delta.z * delta.z);
    const float aimYaw = static_cast<float>(std::atan2(-delta.x, delta.z) * 180.0 / 3.14159265358979323846);
    const float aimPitch = static_cast<float>(std::atan2(-delta.y, horiz) * 180.0 / 3.14159265358979323846);
    Writer rot;
    rot.f32(aimYaw);
    rot.f32(aimPitch);
    rot.u8(1); // onGround
    session.receive(frame(data.packet("play", "serverbound", "move_player_rot"), rot.data));
  }
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:brush", 1);
  session.setGameMode(0);
  sendUseItemOn(session, data, susPos, Direction::Up, 0, 6);
  assert((sp->entityData().get<std::int8_t>(LivingEntity::kDataLivingFlagsId) &
          LivingEntity::kLivingFlagIsUsing) != 0);
  for (int t = 0; t < 100; ++t) {
    world.tick();
    session.tick();
  }
  assert(world.getBlock(susPos).is(Blocks::SAND));
  assert(session.inventory()[0].damageValue() == 1);
  sendPlayerAction(session, data, 5, {0, 0, 0});
  assert(!sp->isUsingItem());

  // 7. Elytra START_FALL_FLYING via player_command.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 6, "minecraft:elytra", 1);
  session.setGameMode(0);
  sendMove(session, data, {4.5, 68.0, 4.5}, 0.0f, 0.0f, false);
  {
    Writer pc;
    pc.varInt(sp->id);
    pc.varInt(6); // START_FALL_FLYING
    pc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "player_command"), pc.data));
  }
  assert(sp->isFallFlying());
  sendMove(session, data, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);

  // 8. Offhand book open & edit_book (slot 40), Goat Horn auto-end (140 ticks),
  //    and Lodestone Compass tick sync.
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 45, "minecraft:writable_book", 1);
  session.setGameMode(0);
  (void)drainPackets(session);
  sendUseItemAir(session, data, 1, 7);
  {
    bool sawOffhandOpenBook = false;
    for (const auto &p : drainPackets(session)) {
      if (p.id == openBookId) {
        Reader r(p.payload);
        assert(r.varInt() == 1);
        assert(r.empty());
        sawOffhandOpenBook = true;
      }
    }
    assert(sawOffhandOpenBook);
  }
  {
    Writer w;
    w.varInt(40); // offhand
    w.varInt(1);
    w.string("Offhand Page");
    w.bool_(true);
    w.string("Offhand Title");
    session.receive(
        frame(data.packet("play", "serverbound", "edit_book"), w.data));
  }
  assert(session.inventory()[40].id() == "minecraft:written_book");
  assert(session.inventory()[40].components &&
         session.inventory()[40].components->get<ComponentId::WrittenBookContent>() &&
         session.inventory()[40].components->get<ComponentId::WrittenBookContent>()->title ==
             "Offhand Title");

  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:goat_horn", 1);
  session.setGameMode(0);
  playedSounds.clear();
  sendUseItemAir(session, data, 0, 8);
  assert(sp->isUsingItem());
  assert(std::find(playedSounds.begin(), playedSounds.end(),
                   "minecraft:item.goat_horn.sound.0") != playedSounds.end());
  for (int t = 0; t < 140; ++t) {
    world.tick();
    session.tick();
  }
  assert(!sp->isUsingItem());

  // Wait out goat_horn cooldown if needed, then test lodestone compass tickLodestoneCompass.
  const Pos lodePos{5, 64, 2};
  world.setBlock(lodePos, Blocks::LODESTONE.defaultState(), 3);
  session.setGameMode(1);
  setCreativeSlotHelper(session, data, 36, "minecraft:compass", 1);
  session.setGameMode(0);
  sendUseItemOn(session, data, lodePos, Direction::Up, 0, 9);
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->get<ComponentId::LodestoneTracker>() &&
         session.inventory()[0].components->get<ComponentId::LodestoneTracker>()->target.has_value());
  world.removeBlock(lodePos);
  (void)drainPackets(session);
  session.tick();
  assert(session.inventory()[0].components &&
         session.inventory()[0].components->get<ComponentId::LodestoneTracker>() &&
         !session.inventory()[0].components->get<ComponentId::LodestoneTracker>()->target.has_value());
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "missing assets directory argument\n";
    return 1;
  }
  const ProtocolData data(argv[1]);
  const int addEntityId = data.packet("play", "clientbound", "add_entity");
  const int playerInfoUpdateId =
      data.packet("play", "clientbound", "player_info_update");
  const int playerInfoRemoveId =
      data.packet("play", "clientbound", "player_info_remove");
  const int takeItemId = data.packet("play", "clientbound", "take_item_entity");
  const int setPassengersId =
      data.packet("play", "clientbound", "set_passengers");
  const int setInventoryId =
      data.packet("play", "clientbound", "set_player_inventory");

  World world;
  for (int cx = -1; cx <= 1; ++cx) {
    for (int cz = -1; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx)
        for (int lz = 0; lz < 16; ++lz)
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         defaultState("stone"), 2);
    }
  }
  world.setBlock({6, 64, 6}, defaultState("oak_pressure_plate"), 3);

  std::vector<Session *> activeSessions;
  wireObservers(world, activeSessions);

  ServerOptions optsA;
  optsA.spawn = {4.5, 64.0, 4.5};
  optsA.chunks = {{0, 0}};
  optsA.playerId = world.allocateEntityId();
  optsA.spawnPlayerEntity = true;

  ServerOptions optsB = optsA;
  optsB.playerId = world.allocateEntityId();
  optsB.spawn = {5.5, 64.0, 4.5};

  Session sessionA(world, data, optsA);
  Session sessionB(world, data, optsB);
  activeSessions = {&sessionA, &sessionB};

  joinPlayer(sessionA, data, "Alice");
  assert(sessionA.playerEntity() != nullptr);
  assert(sessionA.playerEntity()->id == optsA.playerId);

  joinPlayer(sessionB, data, "Bob");
  assert(sessionB.playerEntity() != nullptr);
  assert(sessionB.playerEntity()->id == optsB.playerId);

  world.tick();
  sessionA.tick();
  sessionB.tick();

  // Alice must receive player_info_update + add_entity for Bob (NOT Alice).
  auto pktsA = drainPackets(sessionA);
  bool aliceSawBobInfo = false;
  bool aliceSawBobSpawn = false;
  bool aliceSawSelfSpawn = false;
  for (const auto &p : pktsA) {
    if (p.id == playerInfoUpdateId)
      aliceSawBobInfo = true;
    if (p.id == addEntityId) {
      Reader r(p.payload);
      const int eid = r.varInt();
      if (eid == optsB.playerId)
        aliceSawBobSpawn = true;
      if (eid == optsA.playerId)
        aliceSawSelfSpawn = true;
    }
  }
  assert(aliceSawBobInfo && aliceSawBobSpawn && !aliceSawSelfSpawn);

  // Move Alice onto oak pressure plate via move_player_pos_rot.
  {
    Writer mv;
    mv.f64(6.5);
    mv.f64(64.0);
    mv.f64(6.5);
    mv.f32(0.0f);
    mv.f32(0.0f);
    mv.u8(1); // onGround = true
    sessionA.receive(
        frame(data.packet("play", "serverbound", "move_player_pos_rot"), mv.data));
    assert(world.getBlock({6, 64, 6}).getView("powered") == "true");
  }

  // Spawn an ItemEntity near Alice and verify take_item_entity + inventory update.
  {
    auto item = std::make_shared<ItemEntity>(
        world, Vec3{6.5, 64.0, 6.5}, itemStack("minecraft:redstone", 5));
    item->pickupDelay = 0;
    world.addEntity(item);
    const int droppedId = item->id;
    world.tick();
    sessionA.tick();
    auto pkts = drainPackets(sessionA);
    bool gotTake = false;
    bool gotSlot = false;
    for (const auto &p : pkts) {
      if (p.id == takeItemId) {
        Reader r(p.payload);
        assert(r.varInt() == droppedId);
        assert(r.varInt() == optsA.playerId);
        assert(r.varInt() == 5);
        assert(r.empty());
        gotTake = true;
      }
      if (p.id == setInventoryId)
        gotSlot = true;
    }
    assert(gotTake && gotSlot);
  }

  // Interact with a Minecart to ride, verify set_passengers, then sneak to dismount.
  {
    auto cart = std::make_shared<Minecart>(world, Vec3{6.5, 64.0625, 7.5});
    world.addEntity(cart);
    world.tick();
    (void)drainPackets(sessionA);
    (void)drainPackets(sessionB);

    Writer interact;
    interact.varInt(cart->id);
    interact.varInt(0);
    lpVector(interact, Vec3{0.0, 0.5, 0.0});
    interact.bool_(false);
    sessionA.receive(
        frame(data.packet("play", "serverbound", "interact"), interact.data));
    assert(sessionA.playerEntity()->isPassenger());

    world.tick();
    sessionA.tick();
    sessionB.tick();
    auto pktsB = drainPackets(sessionB);
    bool bobSawRider = false;
    for (const auto &p : pktsB) {
      if (p.id == setPassengersId) {
        Reader r(p.payload);
        if (r.varInt() == cart->id && r.varInt() == 1 &&
            r.varInt() == optsA.playerId)
          bobSawRider = true;
      }
    }
    assert(bobSawRider);

    Writer sneak;
    sneak.u8(32); // sneaking bit
    sessionA.receive(
        frame(data.packet("play", "serverbound", "player_input"), sneak.data));
    assert(!sessionA.playerEntity()->isPassenger());
  }

  // Test switchDimension re-attaches playerEntity to targetWorld cleanly.
  {
    World netherWorld(netherDimensionType(), 1000000, "minecraft:the_nether");
    netherWorld.loadChunk(0, 0);
    DimensionStem netherStem{"minecraft:the_nether", "minecraft:the_nether",
                           netherDimensionType()};
    sessionA.switchDimension(netherWorld, netherStem, {8.5, 65.0, 8.5});
    assert(&sessionA.world() == &netherWorld);
    bool inNether = false;
    for (const auto &e : netherWorld.entities)
      if (e.get() == sessionA.playerEntity().get())
        inNether = true;
    assert(inNether);
    // The destination world is local to this block. Detach while its
    // observers and entity manager are still alive.
    sessionA.detachFromWorld();
    assert(!sessionA.playerEntity());
  }

  // Disconnecting Bob removes Bob's ServerPlayer and notifies sessions tracking Bob.
  {
    World closeWorld;
    closeWorld.loadChunk(0, 0);
    std::vector<Session *> two;
    wireObservers(closeWorld, two);
    ServerOptions s1, s2;
    s1.chunks = s2.chunks = {{0, 0}};
    s1.spawn = s2.spawn = {4.5, 64.0, 4.5};
    s1.playerId = closeWorld.allocateEntityId();
    s2.playerId = closeWorld.allocateEntityId();
    s1.spawnPlayerEntity = s2.spawnPlayerEntity = true;
    Session sa(closeWorld, data, s1);
    Session sb(closeWorld, data, s2);
    two = {&sa, &sb};
    joinPlayer(sa, data, "Observer");
    joinPlayer(sb, data, "Leaver");
    closeWorld.tick();
    (void)drainPackets(sa);

    two.pop_back();
    closeWorld.removeEntity(sb.playerEntity());
    closeWorld.tick();
    auto pkts = drainPackets(sa);
    bool gotInfoRemove = false;
    for (const auto &p : pkts) {
      if (p.id == playerInfoRemoveId)
        gotInfoRemove = true;
    }
    assert(gotInfoRemove);
  }

  // End-to-end Protocol 775 Session Nether Portal transfer (Overworld <-> Nether)
  // with WorldChunkManager residency + Portal ticket + survival delay + respawn packets.
  {
    auto makeAirChunkNbt = [](const ChunkTicketPos &position) {
      auto add = [](nbt::Tag &parent, const std::string &k, nbt::Tag val) {
        parent.put(k, std::move(val));
      };
      auto number = [](int type, std::int64_t v) {
        return nbt::Tag::makeIntKind(static_cast<std::uint8_t>(type), v);
      };
      auto str = [](const std::string &s) {
        return nbt::Tag::makeString(s);
      };
      nbt::RootTag root;
      root.name = "Level";
      root.value = nbt::Tag::makeCompound();
      add(root.value, "DataVersion", number(3, 4786));
      add(root.value, "xPos", number(3, position.x));
      add(root.value, "zPos", number(3, position.z));
      add(root.value, "Status", str("minecraft:full"));
      add(root.value, "isLightOn", number(1, 1));
      nbt::Tag air = nbt::Tag::makeCompound();
      add(air, "Name", str("minecraft:air"));
      nbt::Tag palette = nbt::Tag::makeList(10);
      palette.asList().push_back(std::move(air));
      nbt::Tag states = nbt::Tag::makeCompound();
      add(states, "palette", std::move(palette));
      nbt::Tag section = nbt::Tag::makeCompound();
      add(section, "Y", number(1, 4));
      add(section, "block_states", std::move(states));
      nbt::Tag sections = nbt::Tag::makeList(10);
      sections.asList().push_back(std::move(section));
      add(root.value, "sections", std::move(sections));
      return nbt::writeRoot(root);
    };

    struct PortalMemStore final : RawChunkStore {
      std::function<std::vector<std::uint8_t>(const ChunkTicketPos &)> make;
      int minC = -3, maxC = 3;
      StoreReadResult readChunk(const ChunkTicketPos &position) override {
        if (position.x >= minC && position.x <= maxC && position.z >= minC &&
            position.z <= maxC) {
          return {StoreReadStatus::Found, make(position), {}, std::nullopt};
        }
        return {StoreReadStatus::Missing, {}, "not generated", std::nullopt};
      }
      StoreWriteResult writeChunk(const ChunkTicketPos &,
                                  std::span<const std::uint8_t>,
                                  int) override {
        return {true, false, {}};
      }
    };

    auto buildObsidianPortal = [](World &w, Pos bottomLeft, PortalAxis axis) {
      const BlockState obs = Blocks::OBSIDIAN.defaultState();
      const int dx = axis == PortalAxis::X ? -1 : 0;
      const int dz = axis == PortalAxis::X ? 0 : 1;
      for (int i = -1; i <= 2; ++i) {
        w.setBlock({bottomLeft.x + dx * i, bottomLeft.y - 1, bottomLeft.z + dz * i},
                   obs, 3);
        w.setBlock({bottomLeft.x + dx * i, bottomLeft.y + 3, bottomLeft.z + dz * i},
                   obs, 3);
      }
      for (int h = 0; h < 3; ++h) {
        w.setBlock({bottomLeft.x - dx, bottomLeft.y + h, bottomLeft.z - dz},
                   obs, 3);
        w.setBlock({bottomLeft.x + dx * 2, bottomLeft.y + h, bottomLeft.z + dz * 2},
                   obs, 3);
      }
      assert(w.setBlock(bottomLeft, Blocks::FIRE.defaultState(), 3));
    };

    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->setSeaLevel(63);
    auto owStore = std::make_shared<PortalMemStore>();
    owStore->make = makeAirChunkNbt;
    owLevel->chunkManager = std::make_unique<WorldChunkManager>(
        *owLevel->world, owStore, 3, 10,
        [](const ChunkTicketPos &) -> EntityChunkDataResult {
          return {EntityChunkDataResult::Status::Empty, {}};
        });

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type,
                                     netherLevel->stem.id);
    netherLevel->world->setSeaLevel(32);
    auto netherStore = std::make_shared<PortalMemStore>();
    netherStore->make = makeAirChunkNbt;
    netherLevel->chunkManager = std::make_unique<WorldChunkManager>(
        *netherLevel->world, netherStore, 3, 10,
        [](const ChunkTicketPos &) -> EntityChunkDataResult {
          return {EntityChunkDataResult::Status::Empty, {}};
        });

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;
    WorldChunkManager *owMgr = owLevel->chunkManager.get();
    WorldChunkManager *netherMgr = netherLevel->chunkManager.get();

    // Pre-seed Nether exit portal (axis=z at (1, 70, 1)) and flush so Nether starts cold,
    // or keep loaded via temporary forced ticket then release before player transfer.
    for (int cx = -2; cx <= 2; ++cx)
      for (int cz = -2; cz <= 2; ++cz)
        netherMgr->setForced({cx, cz}, true);
    bool netherLoaded = false;
    for (int iter = 0; iter < 1000; ++iter) {
      netherMgr->pump();
      netherLoaded = true;
      for (int cx = -2; cx <= 2 && netherLoaded; ++cx)
        for (int cz = -2; cz <= 2 && netherLoaded; ++cz)
          if (!nether.isChunkLoaded(cx, cz))
            netherLoaded = false;
      if (netherLoaded)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(netherLoaded);
    for (int x = -1; x <= 4; ++x)
      for (int z = -1; z <= 4; ++z)
        nether.setBlock({x, 69, z}, Blocks::OBSIDIAN.defaultState(), 3);
    buildObsidianPortal(nether, {1, 70, 1}, PortalAxis::Z);

    // Load Overworld 5x5 around (0, 0) via player ticket and build Overworld X-axis portal at (8, 70, 8).
    ServerOptions opts;
    opts.spawn = {5.5, 70.0, 5.5};
    opts.playerId = 4242;
    opts.viewDistance = 3;
    opts.ticketViewDistance = 3;
    opts.dimensionId = "minecraft:overworld";
    opts.dimensionTypeId = "minecraft:overworld";
    opts.availableDimensions = {"minecraft:overworld", "minecraft:the_nether"};
    opts.spawnPlayerEntity = true;
    opts.unlimitedNetwork = true;

    Session portalSession(ow, data, opts);
    portalSession.setManagedResidencyProvider(
        [owMgr](int x, int z) { return owMgr->isManaged({x, z}); },
        [owMgr]() { return owMgr->managedChunks(); });
    (void)owMgr->setPlayer(static_cast<std::uint64_t>(opts.playerId), true,
                           {0, 0});
    bool owLoaded = false;
    for (int iter = 0; iter < 1000; ++iter) {
      owMgr->pump();
      owLoaded = true;
      for (int cx = -2; cx <= 2 && owLoaded; ++cx)
        for (int cz = -2; cz <= 2 && owLoaded; ++cz)
          if (!ow.isChunkLoaded(cx, cz))
            owLoaded = false;
      if (owLoaded)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(owLoaded);
    for (int x = 5; x <= 11; ++x)
      for (int z = 5; z <= 11; ++z)
        ow.setBlock({x, 69, z}, Blocks::OBSIDIAN.defaultState(), 3);
    buildObsidianPortal(ow, {8, 70, 8}, PortalAxis::X);

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    worlds.setPlayerPortalTransferHandler(
        [&](const PlayerPortalTransferRequest &req) -> bool {
          if (req.playerEntity.get() != portalSession.playerEntity().get())
            return false;
          DimensionLevel *targetLevel =
              worlds.find(req.transition.targetDimensionId);
          assert(targetLevel && targetLevel->world);
          const auto pid =
              static_cast<std::uint64_t>(portalSession.playerId());
          if (req.sourceChunkManager)
            (void)req.sourceChunkManager->removePlayer(pid);
          if (req.targetChunkManager) {
            const Pos ticketBlockPos =
                req.transition.createdPortal
                    ? Pos{static_cast<int>(
                              std::floor(req.transition.position.x)),
                          static_cast<int>(
                              std::floor(req.transition.position.y)),
                          static_cast<int>(
                              std::floor(req.transition.position.z))}
                    : req.transition.exitPortalPos;
            if (req.transition.addPortalTicket)
              req.targetChunkManager->addPortalTicket(
                  ChunkTicketPos{ticketBlockPos.x >> 4, ticketBlockPos.z >> 4},
                  PortalForcer::kTicketRadius);
            const ChunkTicketPos targetCenter{
                static_cast<int>(std::floor(req.transition.position.x)) >> 4,
                static_cast<int>(std::floor(req.transition.position.z)) >> 4};
            (void)req.targetChunkManager->setPlayer(pid, true, targetCenter);
            (void)req.targetChunkManager->pump();
            auto *targetMgr = req.targetChunkManager;
            portalSession.setManagedResidencyProvider(
                [targetMgr](int x, int z) {
                  return targetMgr->isManaged({x, z});
                },
                [targetMgr]() { return targetMgr->managedChunks(); }, false);
          }
          const float newYaw = std::fmod(
              req.playerEntity->yaw + req.transition.yawDelta, 360.0f);
          const float clampedPitch =
              std::clamp(req.playerEntity->pitch, -90.0f, 90.0f);
          portalSession.switchDimension(
              *targetLevel->world, targetLevel->stem, req.transition.position,
              newYaw, clampedPitch, req.transition.deltaMovement);
          return true;
        });

    joinPlayer(portalSession, data, "Traveler");
    portalSession.setGameMode(0); // survival: default 80-tick portal delay
    assert(portalSession.playerEntity() != nullptr);
    assert(!portalSession.playerEntity()->creative);
    (void)drainPackets(portalSession);

    // Walk around the (6,70,8) obsidian frame pillar into the Overworld X-axis portal opening at (7.5, 70.0, 8.5).
    {
      Writer pre;
      pre.f64(7.5);
      pre.f64(70.0);
      pre.f64(7.5);
      pre.f32(15.0f);
      pre.f32(-10.0f);
      pre.u8(1);
      portalSession.receive(
          frame(data.packet("play", "serverbound", "move_player_pos_rot"),
                pre.data));

      Writer mv;
      mv.f64(7.5);
      mv.f64(70.0);
      mv.f64(8.5);
      mv.f32(15.0f);
      mv.f32(-10.0f);
      mv.u8(1);
      portalSession.receive(
          frame(data.packet("play", "serverbound", "move_player_pos_rot"),
                mv.data));
    }
    assert(portalSession.playerEntity()->portalProcess().active);

    // 80 ticks: must NOT transfer yet!
    for (int t = 1; t <= 80; ++t) {
      worlds.tick(true, true);
      portalSession.tick();
      assert(&portalSession.world() == &ow);
      assert(portalSession.currentDimensionId() == "minecraft:overworld");
      (void)drainPackets(portalSession);
    }

    // 81st tick: transfers via playerTransferHandler + Session::switchDimension!
    worlds.tick(true, true);
    portalSession.tick();

    assert(&portalSession.world() == &nether);
    assert(portalSession.currentDimensionId() == "minecraft:the_nether");
    assert(portalSession.playerEntity() != nullptr);
    assert(portalSession.playerEntity()->id == 4242);
    assert(portalSession.playerEntity()->portalCooldown == 10);
    assert(portalSession.playerEntity()->isChangingDimension());
    assert(!portalSession.playerEntity()->portalProcess().active);
    assert(ow.entities.empty());
    bool foundTravelerInNether = false;
    for (const auto &e : nether.entities)
      if (e.get() == portalSession.playerEntity().get())
        foundTravelerInNether = true;
    assert(foundTravelerInNether);

    // Non-EnderPearl damage is ignored while changingDimension is true.
    {
      auto fireDmg = DamageSource::fromKind(DamageKind::Generic);
      assert(!portalSession.playerEntity()->hurtServer(nether, fireDmg, 2.0f));
    }

    // Check Old-world player residency released & Target-world Portal + player tickets active.
    assert(!owMgr->ticketSources().players().contains(4242));
    assert(netherMgr->ticketSources().players().contains(4242));
    bool hasTargetPortalTicket = false;
    for (const Ticket &t :
         netherMgr->ticketSources().tickets().storage().getTickets({0, 0})) {
      if (t.type() == ticket_types::Portal &&
          t.level() == ticket_levels::FullChunkLevel - PortalForcer::kTicketRadius) {
        hasTargetPortalTicket = true;
      }
    }
    assert(hasTargetPortalTicket);

    // Inspect Protocol 775 packets emitted during dimension switch.
    const int respawnPktId = data.packet("play", "clientbound", "respawn");
    const int diffPktId =
        data.packet("play", "clientbound", "change_difficulty");
    const int spawnPosPktId =
        data.packet("play", "clientbound", "set_default_spawn_position");
    const int abilitiesPktId =
        data.packet("play", "clientbound", "player_abilities");
    const int setTimePktId = data.packet("play", "clientbound", "set_time");
    const int chunkRadiusPktId =
        data.packet("play", "clientbound", "set_chunk_cache_radius");
    const int chunkPktId =
        data.packet("play", "clientbound", "level_chunk_with_light");
    const int playerPosPktId =
        data.packet("play", "clientbound", "player_position");

    bool sawRespawn = false, sawDiff = false, sawSpawnPos = false,
         sawAbilities = false, sawTime = false, sawRadius = false,
         sawChunk = false, sawPlayerPos = false;
    double posX = 0.0, posY = 0.0, posZ = 0.0;
    float posYaw = 0.0f, posPitch = 0.0f;
    int tpIdSent = -1;
    for (const auto &p : drainPackets(portalSession)) {
      if (p.id == respawnPktId) {
        Reader r(p.payload);
        assert(r.varInt() == data.dimensionTypeId("minecraft:the_nether"));
        assert(r.string() == "minecraft:the_nether");
        (void)r.i64();      // hashedSeed
        assert(r.u8() == 0); // survival gameMode
        (void)r.u8();       // prevGameMode
        (void)r.bool_();    // isDebug
        (void)r.bool_();    // isFlat
        assert(!r.bool_()); // no death location
        assert(r.varInt() == 10); // portalCooldown
        assert(r.varInt() == 32); // nether seaLevel
        assert(r.u8() == 3);      // KEEP_ALL_DATA
        assert(r.empty());
        sawRespawn = true;
      } else if (p.id == diffPktId) {
        sawDiff = true;
      } else if (p.id == spawnPosPktId) {
        Reader r(p.payload);
        assert(r.string() == "minecraft:overworld");
        sawSpawnPos = true;
      } else if (p.id == abilitiesPktId) {
        Reader r(p.payload);
        assert(r.u8() == 0x00); // survival abilities flags
        sawAbilities = true;
      } else if (p.id == setTimePktId) {
        sawTime = true;
      } else if (p.id == chunkRadiusPktId) {
        Reader r(p.payload);
        assert(r.varInt() == 3);
        sawRadius = true;
      } else if (p.id == chunkPktId) {
        sawChunk = true;
      } else if (p.id == playerPosPktId) {
        Reader r(p.payload);
        tpIdSent = r.varInt();
        posX = r.f64();
        posY = r.f64();
        posZ = r.f64();
        (void)r.f64();
        (void)r.f64();
        (void)r.f64();
        posYaw = r.f32();
        posPitch = r.f32();
        (void)r.i32();
        assert(r.empty());
        sawPlayerPos = true;
      }
    }
    assert(sawRespawn && sawDiff && sawSpawnPos && sawAbilities && sawTime &&
           sawRadius && sawChunk && sawPlayerPos);
    assert(std::abs(posX - 1.5) <= 2.0 && std::abs(posY - 70.0) <= 2.0 &&
           std::abs(posZ - 1.5) <= 2.0);
    // Overworld portal axis=x -> Nether portal axis=z => yaw rotated +90 (15 -> 105), pitch preserved (-10).
    assert(std::abs(posYaw - 105.0f) < 1e-4f);
    assert(std::abs(posPitch - (-10.0f)) < 1e-4f);

    // portalCooldown stays paused while changingDimension is true, and stays refreshed
    // at 10 while still standing inside the exit portal after accept_teleportation.
    worlds.tick(true, true);
    assert(portalSession.playerEntity()->portalCooldown == 10);
    Writer tpAck;
    tpAck.varInt(tpIdSent);
    portalSession.receive(
        frame(data.packet("play", "serverbound", "accept_teleportation"),
              tpAck.data));
    assert(!portalSession.playerEntity()->isChangingDimension());
    worlds.tick(true, true);
    assert(portalSession.playerEntity()->portalCooldown == 10);

    // Return trip (Nether -> Overworld) in creative mode (1-tick delay):
    // step out of Nether exit portal, verify cooldown decrements 10 -> 9 -> 0, switch to creative, walk back in.
    {
      Writer mvOut;
      mvOut.f64(3.5);
      mvOut.f64(70.0);
      mvOut.f64(1.5);
      mvOut.u8(1);
      portalSession.receive(
          frame(data.packet("play", "serverbound", "move_player_pos"),
                mvOut.data));
    }
    worlds.tick(true, true);
    assert(portalSession.playerEntity()->portalCooldown == 9);
    for (int t = 0; t < 9; ++t)
      worlds.tick(true, true);
    assert(portalSession.playerEntity()->portalCooldown == 0);
    portalSession.setGameMode(1);
    assert(portalSession.playerEntity()->creative);
    (void)drainPackets(portalSession);

    {
      Writer mvBack;
      mvBack.f64(1.5);
      mvBack.f64(70.0);
      mvBack.f64(2.0);
      mvBack.f32(105.0f);
      mvBack.f32(5.0f);
      mvBack.u8(1);
      portalSession.receive(
          frame(data.packet("play", "serverbound", "move_player_pos_rot"),
                mvBack.data));
    }
    worlds.tick(true, true);
    portalSession.tick();

    assert(&portalSession.world() == &ow);
    assert(portalSession.currentDimensionId() == "minecraft:overworld");
    assert(portalSession.playerEntity()->id == 4242);
    assert(portalSession.playerEntity()->portalCooldown == 10);
    assert(!netherMgr->ticketSources().players().contains(4242));
    assert(owMgr->ticketSources().players().contains(4242));
    bool sawBackRespawn = false, sawBackCreativeAbilities = false,
         sawBackPos = false;
    for (const auto &p : drainPackets(portalSession)) {
      if (p.id == respawnPktId) {
        Reader r(p.payload);
        assert(r.varInt() == data.dimensionTypeId("minecraft:overworld"));
        assert(r.string() == "minecraft:overworld");
        (void)r.i64();
        assert(r.u8() == 1); // creative
        (void)r.u8();
        (void)r.bool_();
        (void)r.bool_();
        assert(!r.bool_());
        assert(r.varInt() == 10);
        assert(r.varInt() == 63);
        assert(r.u8() == 3);
        sawBackRespawn = true;
      } else if (p.id == abilitiesPktId) {
        Reader r(p.payload);
        assert(r.u8() == 0x0F);
        sawBackCreativeAbilities = true;
      } else if (p.id == playerPosPktId) {
        Reader r(p.payload);
        tpIdSent = r.varInt();
        (void)r.f64();
        (void)r.f64();
        (void)r.f64();
        (void)r.f64();
        (void)r.f64();
        (void)r.f64();
        assert(std::abs(r.f32() - 195.0f) < 1e-4f);
        assert(std::abs(r.f32() - 5.0f) < 1e-4f);
        sawBackPos = true;
      }
    }
    assert(sawBackRespawn && sawBackCreativeAbilities && sawBackPos);

    // A pearl left in the Nether must move the session, not just the entity.
    Writer backAck;
    backAck.varInt(tpIdSent);
    portalSession.receive(frame(data.packet("play", "serverbound",
                                          "accept_teleportation"), backAck.data));
    portalSession.setGameMode(0);
    auto traveler = portalSession.playerEntity();
    traveler->setDeltaMovement(0.25, 0.125, -0.25);
    const float hp = traveler->health();
    auto pearl = std::make_shared<ThrownEnderpearl>();
    pearl->setOwnerUuid(traveler->uuid);
    pearl->setPos(3.5, 70.0, 1.5);
    pearl->setOldPosAndRot();
    nether.addEntity(pearl);
    pearl->hitTargetOrDeflectSelf(nether, BlockHitResult{});
    assert(&portalSession.world() == &nether);
    assert(portalSession.playerEntity() == traveler && traveler->id == 4242);
    assert(traveler->health() == hp - 5 && traveler->deltaMovement.y == 0.125);
    assert(!owMgr->ticketSources().players().contains(4242));
    assert(netherMgr->ticketSources().players().contains(4242));
    bool pearlRespawn = false;
    for (const auto &packet : drainPackets(portalSession))
      if (packet.id == respawnPktId) {
        Reader reader(packet.payload);
        (void)reader.varInt();
        pearlRespawn = reader.string() == "minecraft:the_nether";
      }
    assert(pearlRespawn);
  }

  testAuthoritativePlayer(data);
  testPearlTeleport(data);
  testBatch2SyncAndCombat(data);
  testBatch2DeathKeepInventoryAndRespawn(data);
  testBatch2AdventureBedAndConsumables(data);
  testDragonTrackingAndAttack(data);

  // Batch 3: Vehicles (move_vehicle, paddle_boat, pick_item_from_entity),
  // arm swing broadcast, Villager trading, 2x2/3x3 CraftingMenu, and FurnaceMenu.
  {
    const int animateId = data.packet("play", "clientbound", "animate");
    const int moveVehicleS2CId =
        data.packet("play", "clientbound", "move_vehicle");
    const int openScreenId = data.packet("play", "clientbound", "open_screen");
    const int merchantOffersId =
        data.packet("play", "clientbound", "merchant_offers");
    const int containerDataId =
        data.packet("play", "clientbound", "container_set_data");
    const int containerContentId =
        data.packet("play", "clientbound", "container_set_content");

    World world;
    for (int cx = -1; cx <= 1; ++cx) {
      for (int cz = -1; cz <= 1; ++cz) {
        world.loadChunk(cx, cz);
        for (int lx = 0; lx < 16; ++lx)
          for (int lz = 0; lz < 16; ++lz)
            world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                           defaultState("stone"), 2);
      }
    }
    std::vector<Session *> sessions;
    wireObservers(world, sessions);

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 4.5};
    opts.chunks = {{0, 0}};
    opts.playerId = 7001;
    opts.spawnPlayerEntity = true;
    Session sessionA(world, data, opts);
    sessions.push_back(&sessionA);
    joinPlayer(sessionA, data, "Batch3A");
    sessionA.tick();
    (void)drainPackets(sessionA);

    ServerOptions optsB = opts;
    optsB.spawn = {6.5, 64.0, 4.5};
    optsB.chunks = {{0, 0}};
    optsB.playerId = 7002;
    optsB.spawnPlayerEntity = true;
    Session sessionB(world, data, optsB);
    sessions.push_back(&sessionB);
    joinPlayer(sessionB, data, "Batch3B");
    sessionB.tick();
    sessionA.tick();
    (void)drainPackets(sessionA);
    (void)drainPackets(sessionB);

    auto sendClick = [&](Session &s, int cid, int slot, int btn, int mode) {
      Writer w;
      w.varInt(cid);
      w.varInt(1);
      w.i16(static_cast<std::int16_t>(slot));
      w.u8(static_cast<std::uint8_t>(btn));
      w.varInt(mode);
      w.varInt(0);
      w.bool_(false);
      s.receive(
          frame(data.packet("play", "serverbound", "container_click"), w.data));
    };

    // 1. Arm swing broadcast (other tracking session receives animate 0/3; self does not).
    {
      Writer w;
      w.varInt(0);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "swing"), w.data));
      Writer wOff;
      wOff.varInt(1);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "swing"), wOff.data));

      for (const auto &p : drainPackets(sessionA))
        assert(p.id != animateId);
      bool sawMain = false, sawOff = false;
      for (const auto &p : drainPackets(sessionB)) {
        if (p.id == animateId) {
          Reader r(p.payload);
          if (r.varInt() == 7001) {
            const int act = r.u8();
            if (act == 0)
              sawMain = true;
            if (act == 3)
              sawOff = true;
          }
        }
      }
      assert(sawMain && sawOff);
    }

    // 2. Boat mount, move_vehicle, paddle_boat, and anti-cheat move rejection.
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 6.5});
    world.addEntity(boat);
    assert(sessionA.playerEntity()->startRiding(*boat, true));
    assert(boat->getControllingPassenger().get() == sessionA.playerEntity().get());
    (void)drainPackets(sessionA);

    {
      Writer pad;
      pad.bool_(true);
      pad.bool_(false);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "paddle_boat"), pad.data));
      assert(boat->paddleLeft && !boat->paddleRight);

      Writer mv;
      mv.f64(7.5);
      mv.f64(64.0);
      mv.f64(6.5);
      mv.f32(90.0f);
      mv.f32(0.0f);
      mv.bool_(true);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "move_vehicle"), mv.data));
      assert(std::abs(boat->position.x - 7.5) < 1e-4);
      assert(std::abs(sessionA.playerPosition().x - 7.5) < 1e-4);

      // In survival, jumping >10 blocks (>100 sq dist) in one move_vehicle must reject & correct back.
      sessionA.setGameMode(0);
      Writer badMv;
      badMv.f64(50.0);
      badMv.f64(64.0);
      badMv.f64(6.5);
      badMv.f32(90.0f);
      badMv.f32(0.0f);
      badMv.bool_(true);
      sessionA.receive(frame(data.packet("play", "serverbound", "move_vehicle"),
                             badMv.data));
      assert(std::abs(boat->position.x - 7.5) < 1e-4);
      bool sawCorrection = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == moveVehicleS2CId)
          sawCorrection = true;
      }
      assert(sawCorrection);
      sessionA.playerEntity()->stopRiding();
      sessionA.setGameMode(1);
    }

    // 3. pick_item_from_entity on Boat and ItemEntity.
    {
      boat->position = {5.5, 64.0, 5.5};
      sessionA.playerEntity()->position = {4.5, 64.0, 4.5};
      Writer pk;
      pk.varInt(boat->id);
      pk.bool_(false);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "pick_item_from_entity"),
                pk.data));
      bool hasOakBoat = false;
      for (const auto &st : sessionA.inventory()) {
        if (st.id() == "minecraft:oak_boat")
          hasOakBoat = true;
      }
      assert(hasOakBoat);

      auto dropped = std::make_shared<ItemEntity>(
          world, Vec3{5.0, 64.0, 5.0}, itemStack("minecraft:diamond_block", 4));
      dropped->pickupDelay = 32767;
      world.addEntity(dropped);
      Writer pkItem;
      pkItem.varInt(dropped->id);
      pkItem.bool_(false);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "pick_item_from_entity"),
                pkItem.data));
      bool hasDiamondBlock = false;
      for (const auto &st : sessionA.inventory()) {
        if (st.id() == "minecraft:diamond_block")
          hasDiamondBlock = true;
      }
      assert(hasDiamondBlock);
    }

    // 4. Villager trading protocol (open_screen 19, merchant_offers, select_trade, trade, level-up, close).
    {
      auto villager = std::make_shared<Villager>();
      villager->setPos({5.5, 64.0, 4.5});
      VillagerDataValue vdata = villager->getVillagerData();
      vdata.profession = static_cast<int>(VillagerProfessionId::Farmer);
      vdata.level = 1;
      villager->setVillagerData(vdata);
      MerchantOffers customOffers;
      MerchantOffer o;
      o.baseCostA = itemStack("minecraft:emerald", 2);
      o.result = itemStack("minecraft:bread", 6);
      o.maxUses = 16;
      o.xp = 10; // enough to trigger villager level 2 threshold (10 xp)
      customOffers.offers.push_back(o);
      villager->setOffers(customOffers);
      world.addEntity(villager);
      (void)drainPackets(sessionA);

      Writer inter;
      inter.varInt(villager->id);
      inter.varInt(0);
      inter.u8(0);
      inter.bool_(false);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "interact"), inter.data));
      assert(sessionA.openContainerId() > 0);
      const int cid = sessionA.openContainerId();

      bool sawMerchantOpen = false, sawOffers = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == openScreenId) {
          Reader r(p.payload);
          assert(r.varInt() == cid);
          assert(r.varInt() == 19);
          sawMerchantOpen = true;
        } else if (p.id == merchantOffersId) {
          Reader r(p.payload);
          assert(r.varInt() == cid);
          assert(r.varInt() == 1);
          sawOffers = true;
        }
      }
      assert(sawMerchantOpen && sawOffers);

      // Put 5 emeralds into hotbar slot 0 (menu slot 3 + 27 = 30), then QUICK_MOVE into trade slot 0.
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:emerald", 5);
      sendClick(sessionA, cid, 30, 0, 1); // shift-click hotbar[0] -> merchant slot 0
      Writer sel;
      sel.varInt(0);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "select_trade"), sel.data));
      // PICKUP trade result (slot 2)
      sendClick(sessionA, cid, 2, 0, 0);
      assert(sessionA.carriedItem().id() == "minecraft:bread" &&
             sessionA.carriedItem().count == 6);
      assert(villager->getVillagerXp() >= 10);
      // Put bread into hotbar slot 1 (menu slot 31), and test syncOpenContainer offer refresh.
      sendClick(sessionA, cid, 31, 0, 0);
      (void)drainPackets(sessionA);
      {
        MerchantOffers extra = villager->offers();
        MerchantOffer o2;
        o2.baseCostA = itemStack("minecraft:emerald", 1);
        o2.result = itemStack("minecraft:apple", 4);
        o2.maxUses = 12;
        extra.offers.push_back(o2);
        villager->setOffers(extra);
      }
      sessionA.tick();
      bool sawRefreshedOffers = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == merchantOffersId)
          sawRefreshedOffers = true;
      }
      assert(sawRefreshedOffers);

      // Close returns leftover 3 emeralds in slot 0 back to inventory & clears tradingPlayer.
      Writer closeW;
      closeW.varInt(cid);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "container_close"),
                closeW.data));
      assert(sessionA.openContainerId() == 0);
      assert(villager->getTradingPlayer() == nullptr);
      int emeraldCount = 0;
      for (const auto &st : sessionA.inventory())
        if (st.id() == "minecraft:emerald")
          emeraldCount += st.count;
      assert(emeraldCount == 3);
      for (int t = 0; t < 40; ++t)
        world.tick();
      assert(villager->getVillagerData().level == 2);
    }

    // 5. 2x2 inventory crafting & 3x3 CraftingMenu protocol.
    {
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:oak_log", 2);
      // Click hotbar[0] (slot 36) -> cursor, place 2 logs into 2x2 slot 1, shift-click slot 0!
      sendClick(sessionA, 0, 36, 0, 0);
      sendClick(sessionA, 0, 1, 0, 0);
      sendClick(sessionA, 0, 0, 0, 1); // QUICK_MOVE crafts all 8 planks
      int plankCount = 0;
      for (const auto &st : sessionA.inventory())
        if (st.id() == "minecraft:oak_planks")
          plankCount += st.count;
      assert(plankCount >= 8);

      // 3x3 Crafting Table open & craft crafting_table
      const Pos tablePos{5, 64, 5};
      world.setBlock(tablePos, Blocks::CRAFTING_TABLE.defaultState(), 3);
      sendUseItemOn(sessionA, data, tablePos, Direction::Up);
      const int cid = sessionA.openContainerId();
      assert(cid > 0);
      bool sawCraftingScreen = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == openScreenId) {
          Reader r(p.payload);
          (void)r.varInt();
          if (r.varInt() == 12)
            sawCraftingScreen = true;
        }
      }
      assert(sawCraftingScreen);
      // Put 8 oak_planks in hotbar slot 0 (menu slot 10+27 = 37) and place into 1,2,4,5.
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:oak_planks", 8);
      sendClick(sessionA, cid, 37, 0, 0);
      for (int s : {1, 2, 4, 5})
        sendClick(sessionA, cid, s, 1, 0); // right click places 1 plank per slot
      sendClick(sessionA, cid, 37, 0, 0); // drop remaining planks back to hotbar[0]
      sendClick(sessionA, cid, 0, 0, 0);  // PICKUP result from slot 0
      assert(sessionA.carriedItem().id() == "minecraft:crafting_table" &&
             sessionA.carriedItem().count == 1);
      sendClick(sessionA, cid, 38, 0, 0); // place in hotbar[1]
      Writer closeW;
      closeW.varInt(cid);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "container_close"),
                closeW.data));
      assert(sessionA.openContainerId() == 0);
    }

    // 6. FurnaceMenu protocol: open_screen(14), container_set_data(0..3), tick, take output + XP orb.
    {
      const Pos furPos{3, 64, 5};
      world.setBlock(furPos, Blocks::FURNACE.defaultState(), 3);
      (void)drainPackets(sessionA);
      sendUseItemOn(sessionA, data, furPos, Direction::Up);
      const int cid = sessionA.openContainerId();
      assert(cid > 0);
      bool sawFurnaceScreen = false, sawSetData = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == openScreenId) {
          Reader r(p.payload);
          (void)r.varInt();
          if (r.varInt() == 14)
            sawFurnaceScreen = true;
        } else if (p.id == containerDataId) {
          sawSetData = true;
        }
      }
      assert(sawFurnaceScreen && sawSetData);

      auto furnace = furnaceEntityAt(world, furPos);
      assert(furnace != nullptr);
      // Place 2 raw_iron (ensures deterministic >= 1 XP) & coal via inventory quick-move.
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:raw_iron", 2);
      setCreativeSlotHelper(sessionA, data, 37, "minecraft:coal", 1);
      sendClick(sessionA, cid, 30, 0, 1);
      sendClick(sessionA, cid, 31, 0, 1);
      assert(furnace->getItem(0).id() == "minecraft:raw_iron" &&
             furnace->getItem(0).count == 2);
      assert(furnace->getItem(1).id() == "minecraft:coal");

      for (int t = 0; t < 400; ++t) {
        world.tick();
        sessionA.tick();
      }
      assert(furnace->getItem(2).id() == "minecraft:iron_ingot" &&
             furnace->getItem(2).count == 2);
      bool sawProgressOrContent = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == containerDataId || p.id == containerContentId)
          sawProgressOrContent = true;
      }
      assert(sawProgressOrContent);

      // Take smelted iron_ingot from slot 2 -> awards XP orb
      sendClick(sessionA, cid, 2, 0, 0);
      assert(sessionA.carriedItem().id() == "minecraft:iron_ingot" &&
             sessionA.carriedItem().count == 2);
      bool sawOrb = false;
      for (const auto &e : world.entities) {
        if (!e->isRemoved() && e->typeName() == "minecraft:experience_orb")
          sawOrb = true;
      }
      assert(sawOrb);
      Writer closeW;
      closeW.varInt(cid);
      sessionA.receive(
          frame(data.packet("play", "serverbound", "container_close"),
                closeW.data));
    }
    // Survival useItemOn on DecoratedPot & Jukebox consumes 1 held item (no duplication).
    {
      const Vec3 ppos = sessionA.playerPosition();
      const Pos potPos{static_cast<int>(std::floor(ppos.x)) + 1,
                       static_cast<int>(std::floor(ppos.y)),
                       static_cast<int>(std::floor(ppos.z))};
      const Pos jukePos{potPos.x, potPos.y, potPos.z + 1};
      world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
      world.setBlock(jukePos, Blocks::JUKEBOX.defaultState(), 3);

      sessionA.setGameMode(1);
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:stone", 3);
      {
        Writer sw;
        sw.i16(0);
        sessionA.receive(
            frame(data.packet("play", "serverbound", "set_carried_item"),
                  sw.data));
      }
      sessionA.setGameMode(0);
      sendUseItemOn(sessionA, data, potPos, Direction::Up, 0, 50);
      assert(sessionA.inventory()[0].id() == "minecraft:stone");
      assert(sessionA.inventory()[0].count == 2);
      auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(potPos);
      assert(pot != nullptr && pot->item.id() == "minecraft:stone" &&
             pot->item.count == 1);

      sessionA.setGameMode(1);
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:music_disc_cat", 1);
      sessionA.setGameMode(0);
      sendUseItemOn(sessionA, data, jukePos, Direction::Up, 0, 51);
      assert(sessionA.inventory()[0].empty());
      auto juke = world.getBlockEntity<JukeboxBlockEntity>(jukePos);
      assert(juke != nullptr && juke->item.id() == "minecraft:music_disc_cat" &&
             juke->isPlaying());
    }

    // 7. ClientboundBlockEventPacket emission for Chest, ShulkerBox, DecoratedPot, and Bell.
    {
      // Flush any block events queued by earlier subtests in this world.
      world.tick();
      const int blockEventId =
          data.packet("play", "clientbound", "block_event");
      world.observers().blockEventObserver = [&](const BlockEvent &event) {
        for (Session *s : sessions)
          if (!s->closed())
            s->blockEvent(event);
      };

      auto collectBlockEvents = [&](Session &s) {
        struct DecodedEvent {
          Pos pos;
          int type = 0;
          int data = 0;
          int blockId = -1;
        };
        std::vector<DecodedEvent> out;
        for (const auto &p : drainPackets(s)) {
          if (p.id != blockEventId)
            continue;
          Reader r(p.payload);
          DecodedEvent ev;
          ev.pos = r.position();
          ev.type = r.u8();
          ev.data = r.u8();
          ev.blockId = r.varInt();
          assert(r.pos == p.payload.size());
          out.push_back(ev);
        }
        return out;
      };

      const Vec3 ppos = sessionA.playerPosition();
      const Pos chestPos{static_cast<int>(std::floor(ppos.x)),
                         static_cast<int>(std::floor(ppos.y)),
                         static_cast<int>(std::floor(ppos.z)) - 2};
      const Pos shulkerPos{chestPos.x + 2, chestPos.y, chestPos.z};
      const Pos potPos{chestPos.x + 3, chestPos.y, chestPos.z};
      const Pos bellPos{chestPos.x - 1, chestPos.y, chestPos.z};

      world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
      world.setBlock(shulkerPos, Blocks::SHULKER_BOX.defaultState(), 3);
      world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
      world.setBlock(
          bellPos,
          Blocks::BELL.defaultState()
              .with("attachment", "floor")
              .with("facing", "north"),
          3);
      (void)drainPackets(sessionA);

      // Chest open -> block_event(1, 1); close -> block_event(1, 0).
      sendUseItemOn(sessionA, data, chestPos, Direction::Up, 0, 60);
      const int chestCid = sessionA.openContainerId();
      assert(chestCid > 0);
      world.tick();
      auto events = collectBlockEvents(sessionA);
      assert(events.size() == 1);
      assert(events[0].pos == chestPos);
      assert(events[0].type == 1);
      assert(events[0].data == 1);
      assert(events[0].blockId == data.blockIds.at("minecraft:chest"));

      {
        Writer closeW;
        closeW.varInt(chestCid);
        sessionA.receive(
            frame(data.packet("play", "serverbound", "container_close"),
                  closeW.data));
      }
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == chestPos &&
             events[0].type == 1 && events[0].data == 0 &&
             events[0].blockId == data.blockIds.at("minecraft:chest"));

      // Drain ChestBlock.tick (ContainerOpenersCounter 5-tick recheckOpeners).
      for (int i = 0; i < 4; ++i)
        world.tick();
      (void)collectBlockEvents(sessionA);

      // ShulkerBox open -> block_event(1, 1); close -> block_event(1, 0).
      sendUseItemOn(sessionA, data, shulkerPos, Direction::Up, 0, 61);
      const int shulkerCid = sessionA.openContainerId();
      assert(shulkerCid > 0);
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == shulkerPos &&
             events[0].type == 1 && events[0].data == 1 &&
             events[0].blockId == data.blockIds.at("minecraft:shulker_box"));

      {
        Writer closeW;
        closeW.varInt(shulkerCid);
        sessionA.receive(
            frame(data.packet("play", "serverbound", "container_close"),
                  closeW.data));
      }
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == shulkerPos &&
             events[0].type == 1 && events[0].data == 0 &&
             events[0].blockId == data.blockIds.at("minecraft:shulker_box"));

      // DecoratedPot insert -> wobble Positive (0); empty click -> wobble Negative (1).
      sessionA.setGameMode(1);
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:stone", 2);
      {
        Writer sw;
        sw.i16(0);
        sessionA.receive(
            frame(data.packet("play", "serverbound", "set_carried_item"),
                  sw.data));
      }
      sessionA.setGameMode(0);
      sendUseItemOn(sessionA, data, potPos, Direction::Up, 0, 62);
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == potPos &&
             events[0].type == 1 && events[0].data == 0 &&
             events[0].blockId == data.blockIds.at("minecraft:decorated_pot"));

      // Clear hand so useWithoutItem runs on DecoratedPot & Bell.
      sessionA.setGameMode(1);
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:air", 0);
      sessionA.setGameMode(0);
      sendUseItemOn(sessionA, data, potPos, Direction::Up, 0, 63);
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == potPos &&
             events[0].type == 1 && events[0].data == 1 &&
             events[0].blockId == data.blockIds.at("minecraft:decorated_pot"));

      // Bell click on South face -> block_event(1, Direction::South).
      sendUseItemOn(sessionA, data, bellPos, Direction::South, 0, 64);
      world.tick();
      events = collectBlockEvents(sessionA);
      assert(events.size() == 1 && events[0].pos == bellPos &&
             events[0].type == 1 &&
             events[0].data == static_cast<int>(Direction::South) &&
             events[0].blockId == data.blockIds.at("minecraft:bell"));

      world.observers().blockEventObserver = nullptr;
    }

    // 8. S3D-P1-1: client_information textFilteringEnabled stored on Session &
    // ServerPlayer and plumbed to sign editability + sign_update style selection.
    {
      auto sendClientInfo = [&](bool textFiltering) {
        Writer info;
        info.string("en_us");
        info.u8(8);
        info.varInt(0);
        info.bool_(true);
        info.u8(0x7F);
        info.varInt(1);
        info.bool_(textFiltering);
        info.bool_(true);
        info.varInt(0);
        sessionA.receive(
            frame(data.packet("play", "serverbound", "client_information"),
                  info.data));
      };

      const int openSignEditorId =
          data.packet("play", "clientbound", "open_sign_editor");
      const int signUpdateId =
          data.packet("play", "serverbound", "sign_update");
      const Vec3 ppos = sessionA.playerPosition();
      const Pos signPos{static_cast<int>(std::floor(ppos.x)),
                        static_cast<int>(std::floor(ppos.y)),
                        static_cast<int>(std::floor(ppos.z)) - 1};
      // rotation=0 faces +Z (toward the player at z = signPos.z + 1).
      world.setBlock(
          signPos, Blocks::OAK_SIGN.defaultState().with("rotation", "0"), 3);
      auto sign = world.getBlockEntity<SignBlockEntity>(signPos);
      assert(sign != nullptr);

      // Raw line is non-plain (translate), filtered line is plain text with aqua style.
      nbt::Tag rawNonPlain = nbt::Tag::makeCompound();
      rawNonPlain.put("translate", nbt::Tag::makeString("demo.locked"));
      nbt::Tag filteredPlain = nbt::Tag::makeCompound();
      filteredPlain.put("text", nbt::Tag::makeString("Visible"));
      filteredPlain.put("color", nbt::Tag::makeString("aqua"));
      sign->frontText.messages[0] = rawNonPlain;
      sign->frontText.filteredMessages[0] = filteredPlain;

      // Empty hand, creative mode.
      sessionA.setGameMode(1);
      setCreativeSlotHelper(sessionA, data, 36, "minecraft:air", 0);

      // With textFilteringEnabled=false, raw non-plain text blocks opening the editor.
      sendClientInfo(false);
      assert(!sessionA.textFilteringEnabled());
      assert(!sessionA.playerEntity()->isTextFilteringEnabled());
      (void)drainPackets(sessionA);
      sendUseItemOn(sessionA, data, signPos, Direction::South, 0, 65);
      bool sawOpenEditor = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == openSignEditorId)
          sawOpenEditor = true;
      }
      assert(!sawOpenEditor);

      // With textFilteringEnabled=true, filtered plain text allows opening the editor
      // and sign_update preserves the filtered line's style ("aqua").
      sendClientInfo(true);
      assert(sessionA.textFilteringEnabled());
      assert(sessionA.playerEntity()->isTextFilteringEnabled());
      (void)drainPackets(sessionA);
      sendUseItemOn(sessionA, data, signPos, Direction::South, 0, 66);
      sawOpenEditor = false;
      for (const auto &p : drainPackets(sessionA)) {
        if (p.id == openSignEditorId)
          sawOpenEditor = true;
      }
      assert(sawOpenEditor);
      assert(sign->playerWhoMayEdit.has_value());

      Writer upd;
      upd.position(signPos);
      upd.bool_(true);
      upd.string("FilteredEdit");
      upd.string("");
      upd.string("");
      upd.string("");
      sessionA.receive(frame(signUpdateId, upd.data));
      assert(!sign->playerWhoMayEdit.has_value());
      assert(sign->frontText.messages[0].isCompound());
      assert(sign->frontText.messages[0].get("text")->asStringView() ==
             "FilteredEdit");
      assert(sign->frontText.messages[0].get("color")->asStringView() == "aqua");
      assert(sign->frontText.filteredMessages[0] == sign->frontText.messages[0]);

      // Reset client_information back to false.
      sendClientInfo(false);
      assert(!sessionA.textFilteringEnabled());
      assert(!sessionA.playerEntity()->isTextFilteringEnabled());
      world.setBlock(signPos, Blocks::AIR.defaultState(), 3);
    }
    sessions.clear();
  }

  testStage3AAdvancedItemProtocol(data);
  testSessionWorldDetachmentAndThreadAffinity(data);

  // F1-R1 (End credits exit preserves health/hunger/effects) &
  // F1-R7 (Placing against edge of spawn protection from outside is allowed).
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        world.loadChunk(cx, cz);
    world.worldSpawn = Pos{0, 64, 0};
    // Place support block just outside spawnProtectionRadius=2 at (3, 64, 0),
    // with target air block inside spawn protection at (2, 64, 0).
    world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 2);
    world.setBlock({2, 64, 0}, Blocks::AIR.defaultState(), 2);
    world.setBlock({1, 64, 0}, Blocks::STONE.defaultState(), 2);
    world.setBlock({1, 65, 0}, Blocks::AIR.defaultState(), 2);

    ServerOptions opts;
    opts.spawn = {5.5, 64.0, 0.5};
    opts.chunks = {{-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {0, 1}, {1, 1}};
    opts.playerId = 8810;
    opts.spawnPlayerEntity = true;
    opts.commandPermissionLevel = 0;
    opts.spawnProtectionRadius = 2;
    opts.hasOperators = []() { return true; };
    opts.isOperatorSession = [](const Session &) { return false; };

    Session session(world, data, opts);
    joinPlayer(session, data, "EdgeRespawnTest");
    session.setGameMode(1);
    setCreativeSlotHelper(session, data, 36, "minecraft:cobblestone", 16);
    session.setGameMode(0);
    (void)drainPackets(session);

    // F1-R7: clicking West face of (3,64,0) (outside spawn protection) places
    // cobblestone at (2,64,0) (inside spawn protection), matching Vanilla 26.1
    // ServerGamePacketListenerImpl.handleUseItemOn (checks clicked pos only).
    sendUseItemOn(session, data, Pos{3, 64, 0}, Direction::West, 0, 1);
    assert(world.getBlock({2, 64, 0}).is(Blocks::COBBLESTONE));

    // Clicking Top face of (1,64,0) (inside spawn protection) is still blocked.
    sendUseItemOn(session, data, Pos{1, 64, 0}, Direction::Up, 0, 2);
    assert(world.getBlock({1, 65, 0}).isAir());

    // F1-R1: End credits exit (wonGame=true) preserves health, foodData, and
    // active status effects instead of calling resetForRespawn().
    auto sp = session.playerEntity();
    assert(sp != nullptr);
    sp->setHealth(11.5f);
    sp->foodData.foodLevel = 13;
    sp->foodData.saturationLevel = 2.5f;
    sp->foodData.exhaustionLevel = 1.25f;
    sp->addEffect(MobEffectInstance{MobEffectId::Speed, 400, 1});
    sp->addEffect(MobEffectInstance{MobEffectId::NightVision, 600, 0});
    sp->wonGame = true;
    (void)drainPackets(session);

    Writer cc;
    cc.varInt(0); // PERFORM_RESPAWN
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));

    assert(!sp->wonGame);
    assert(std::abs(sp->health() - 11.5f) < 1e-4f);
    assert(sp->foodData.foodLevel == 13);
    assert(std::abs(sp->foodData.saturationLevel - 2.5f) < 1e-4f);
    assert(std::abs(sp->foodData.exhaustionLevel - 1.25f) < 1e-4f);
    assert(sp->hasEffect(MobEffectId::Speed));
    assert(sp->hasEffect(MobEffectId::NightVision));

    // Contrast: death respawn (wonGame=false, dead player) still resets them.
    sp->hurt(world, DamageKind::GenericKill, 100.0f);
    assert(!sp->isAlive());
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
    assert(sp->isAlive());
    assert(std::abs(sp->health() - sp->maxHealth()) < 1e-4f);
    assert(sp->foodData.foodLevel == 20);
    assert(!sp->hasEffect(MobEffectId::Speed));
    assert(!sp->hasEffect(MobEffectId::NightVision));
  }

  return 0;
}
