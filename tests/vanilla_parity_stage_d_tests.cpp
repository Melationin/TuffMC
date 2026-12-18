#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("Stage D test failed: " + msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    require(body.has_value() && bytes.empty(), "valid framed output packet");
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                  body->end());
    out.push_back({id, std::move(payload)});
  }
  return out;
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
  require(session.phase() == Phase::Play, "session reached Play phase");
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)drainPackets(session);
}

void movePlayer(Session &session, const ProtocolData &data, Vec3 pos) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.u8(1); // onGround
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos"), w.data));
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face = Direction::Up, int hand = 0,
                   int sequence = 1) {
  Writer w;
  w.varInt(hand);
  w.position(pos);
  w.varInt(static_cast<int>(face));
  w.f32(0.5f);
  w.f32(0.5f);
  w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(sequence);
  session.receive(
      frame(data.packet("play", "serverbound", "use_item_on"), w.data));
}

void sendContainerClick(Session &session, const ProtocolData &data, int cid,
                        int slot, int button, int mode) {
  Writer w;
  w.varInt(cid);
  w.varInt(1);
  w.i16(static_cast<std::int16_t>(slot));
  w.u8(static_cast<std::uint8_t>(button));
  w.varInt(mode);
  w.varInt(0);
  w.bool_(false);
  session.receive(
      frame(data.packet("play", "serverbound", "container_click"), w.data));
}

void sendPlayerAction(Session &session, const ProtocolData &data, int action,
                      Pos pos, int sequence = 1) {
  Writer w;
  w.varInt(action);
  w.position(pos);
  w.u8(1);
  w.varInt(sequence);
  session.receive(
      frame(data.packet("play", "serverbound", "player_action"), w.data));
}

void setCreativeSlot(Session &session, const ProtocolData &data, int slot,
                     const ItemStack &stack) {
  Writer w;
  w.i16(static_cast<std::int16_t>(slot));
  if (stack.empty()) {
    w.varInt(0);
  } else {
    w.varInt(stack.count);
    w.varInt(data.registry.itemId(stack.item()));
    if (stack.components) {
      std::vector<std::pair<int, Writer>> encoded;
      encodeItemComponents(data.registry, *stack.components, encoded);
      w.varInt(static_cast<int>(encoded.size()));
      w.varInt(0);
      for (const auto &[cid, cw] : encoded) {
        w.varInt(cid);
        w.varInt(static_cast<int>(cw.data.size()));
        w.raw(cw.data);
      }
    } else {
      w.varInt(0);
      w.varInt(0);
    }
  }
  session.receive(
      frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
            w.data));
}

void buildFloor(World &world, int minCx = -1, int maxCx = 4, int minCz = -1,
                int maxCz = 2) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.rawSetBlock({cx * 16 + lx, 63, cz * 16 + lz},
                            Blocks::STONE.defaultState());
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

std::vector<std::pair<int, int>> allLoadedChunks(int minCx = -1, int maxCx = 4,
                                                 int minCz = -1,
                                                 int maxCz = 2) {
  std::vector<std::pair<int, int>> chunks;
  for (int cx = minCx; cx <= maxCx; ++cx)
    for (int cz = minCz; cz <= maxCz; ++cz)
      chunks.emplace_back(cx, cz);
  return chunks;
}

bool containsCloseContainer(const std::vector<CapturedPacket> &pkts, int closeId,
                            int expectedCid) {
  for (const auto &p : pkts) {
    if (p.id == closeId) {
      Reader r(p.payload);
      if (r.varInt() == expectedCid && r.empty())
        return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// 3.4: Block container menu continuous distance validity check
// ---------------------------------------------------------------------------
void testContainerDistanceValidity(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos chestPos{4, 64, 4};
  const Pos craftPos{6, 64, 4};
  const Pos enchPos{8, 64, 4};
  const Pos dChestA{10, 64, 4};
  const Pos dChestB{11, 64, 4};
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  world.setBlock(craftPos, Blocks::CRAFTING_TABLE.defaultState(), 3);
  world.setBlock(enchPos, Blocks::ENCHANTING_TABLE.defaultState(), 3);
  world.setBlock(
      dChestA,
      Blocks::CHEST.defaultState().with("facing", "north").with("type", "left"),
      3);
  world.setBlock(dChestB,
                 Blocks::CHEST.defaultState()
                     .with("facing", "north")
                     .with("type", "right"),
                 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 3401;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "DistChecker");
  session.setGameMode(0);
  // testContainerDistanceValidity moves along z=4.5 straight past blocks placed at z=4.
  session.playerEntity()->noPhysics = true;

  const int closeId = data.packet("play", "clientbound", "container_close");

  // 1. Chest: within 4.5 + 4.0 = 8.5 blocks from eye to [4,5]x[64,65]x[4,5]
  sendUseItemOn(session, data, chestPos, Direction::Up, 0, 2);
  const int chestCid = session.openContainerId();
  require(chestCid > 0, "chest opened");
  (void)drainPackets(session);

  // Move to x=12.5 -> dx = 12.5 - 5.0 = 7.5, dy = 0.62 -> distSq = 56.6344 < 72.25
  movePlayer(session, data, {12.5, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == chestCid,
          "chest stays open within blockInteractionRange + 4.0");
  require(!containsCloseContainer(drainPackets(session), closeId, chestCid),
          "no container_close sent while within range");

  // Move to x=13.55 -> dx = 8.55 -> distSq > 72.25 -> auto-closes on tick
  movePlayer(session, data, {13.55, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == 0,
          "chest auto-closes when walking past 8.5 blocks");
  require(containsCloseContainer(drainPackets(session), closeId, chestCid),
          "container_close packet sent on auto-close");

  // 2. Click validation: moving past threshold before tick rejects click & closes
  movePlayer(session, data, {4.5, 64.0, 4.5});
  sendUseItemOn(session, data, chestPos, Direction::Up, 0, 3);
  const int chestCid2 = session.openContainerId();
  require(chestCid2 > 0, "chest reopened");
  (void)drainPackets(session);

  movePlayer(session, data, {14.0, 64.0, 4.5});
  sendContainerClick(session, data, chestCid2, 0, 0, 0);
  require(session.openContainerId() == 0,
          "container_click past distance closes menu");
  require(containsCloseContainer(drainPackets(session), closeId, chestCid2),
          "container_close sent when clicking out of range");

  // 3. Crafting table & Enchanting table continuous check
  movePlayer(session, data, {6.5, 64.0, 4.5});
  sendUseItemOn(session, data, craftPos, Direction::Up, 0, 4);
  const int craftCid = session.openContainerId();
  require(craftCid > 0, "crafting table opened");
  (void)drainPackets(session);
  movePlayer(session, data, {16.0, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == 0 &&
              containsCloseContainer(drainPackets(session), closeId, craftCid),
          "crafting table auto-closes past 8.5 blocks");

  movePlayer(session, data, {8.5, 64.0, 4.5});
  sendUseItemOn(session, data, enchPos, Direction::Up, 0, 5);
  const int enchCid = session.openContainerId();
  require(enchCid > 0, "enchanting table opened");
  (void)drainPackets(session);
  movePlayer(session, data, {18.0, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == 0 &&
              containsCloseContainer(drainPackets(session), closeId, enchCid),
          "enchanting table auto-closes past 8.5 blocks");

  // 4. Double chest: must remain within 8.5 of BOTH halves
  movePlayer(session, data, {10.5, 64.0, 4.5});
  world.tick();
  session.tick();
  sendUseItemOn(session, data, dChestA, Direction::Up, 0, 6);
  const int dCid = session.openContainerId();
  require(dCid > 0, "double chest opened");
  (void)drainPackets(session);
  // x=2.6: dx to [10,11] is 7.4 (<8.5), dx to [11,12] is 8.4 (<8.5) -> stays open
  movePlayer(session, data, {2.6, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == dCid,
          "double chest stays open when both halves within 8.5");
  // x=2.4: dx to [10,11] is 7.6 (<8.5), dx to [11,12] is 8.6 (>8.5) -> closes!
  movePlayer(session, data, {2.4, 64.0, 4.5});
  world.tick();
  session.tick();
  require(session.openContainerId() == 0 &&
              containsCloseContainer(drainPackets(session), closeId, dCid),
          "double chest closes when far half exceeds 8.5 blocks");
}

// ---------------------------------------------------------------------------
// 3.5: Double-click PICKUP_ALL
// ---------------------------------------------------------------------------
void testPickupAllBehavior(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos craftPos{5, 64, 5};
  world.setBlock(craftPos, Blocks::CRAFTING_TABLE.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 3501;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "PickAllTester");

  // 1. Refused when clicked slot has a normal pickupable stack
  setCreativeSlot(session, data, 9, itemStack("minecraft:cobblestone", 10));
  setCreativeSlot(session, data, 10, itemStack("minecraft:cobblestone", 10));
  setCreativeSlot(session, data, 11, itemStack("minecraft:cobblestone", 10));
  sendContainerClick(session, data, 0, 9, 0, 0); // PICKUP slot 9 -> cursor=10
  require(session.carriedItem().count == 10, "carried 10 cobblestone");
  sendContainerClick(session, data, 0, 10, 0, 6); // PICKUP_ALL on non-empty slot 10
  require(session.carriedItem().count == 10 &&
              session.inventory()[10].count == 10 &&
              session.inventory()[11].count == 10,
          "PICKUP_ALL refused when clicked slot has pickupable item");
  // Put cursor back into slot 9 and clear
  sendContainerClick(session, data, 0, 9, 0, 0);
  setCreativeSlot(session, data, 9, {});
  setCreativeSlot(session, data, 10, {});
  setCreativeSlot(session, data, 11, {});

  // 2. Ascending (button == 0) vs Descending (button == 1), partial-first two-pass
  // Place: slot 10 = 20 dirt (partial), slot 11 = 64 dirt (full), slot 12 = 25 dirt (partial)
  // Pick 32 dirt from slot 13 -> slot 13 empty, cursor = 32
  setCreativeSlot(session, data, 10, itemStack("minecraft:dirt", 20));
  setCreativeSlot(session, data, 11, itemStack("minecraft:dirt", 64));
  setCreativeSlot(session, data, 12, itemStack("minecraft:dirt", 25));
  setCreativeSlot(session, data, 13, itemStack("minecraft:dirt", 32));
  sendContainerClick(session, data, 0, 13, 0, 0); // PICKUP 32 from slot 13
  sendContainerClick(session, data, 0, 13, 0, 6); // PICKUP_ALL button=0 (ascending)
  require(session.carriedItem().count == 64, "ascending PICKUP_ALL fills to 64");
  require(session.inventory()[10].empty(),
          "ascending PICKUP_ALL took partial slot 10 first");
  require(session.inventory()[11].count == 64,
          "ascending PICKUP_ALL skipped full slot 11 in pass 0");
  require(session.inventory()[12].count == 13,
          "ascending PICKUP_ALL took remainder 12 from slot 12 (25->13)");
  // Drop/clear carried and test button == 1 (descending)
  sendContainerClick(session, data, 0, 13, 0, 0);
  setCreativeSlot(session, data, 13, {});

  setCreativeSlot(session, data, 10, itemStack("minecraft:dirt", 20));
  setCreativeSlot(session, data, 11, itemStack("minecraft:dirt", 64));
  setCreativeSlot(session, data, 12, itemStack("minecraft:dirt", 25));
  setCreativeSlot(session, data, 13, itemStack("minecraft:dirt", 32));
  sendContainerClick(session, data, 0, 13, 0, 0); // PICKUP 32 from slot 13
  sendContainerClick(session, data, 0, 13, 1, 6); // PICKUP_ALL button=1 (descending)
  require(session.carriedItem().count == 64, "descending PICKUP_ALL fills to 64");
  require(session.inventory()[12].empty(),
          "descending PICKUP_ALL took partial slot 12 first");
  require(session.inventory()[11].count == 64,
          "descending PICKUP_ALL skipped full slot 11 in pass 0");
  require(session.inventory()[10].count == 13,
          "descending PICKUP_ALL took remainder 7 from slot 10 (20->13)");
  sendContainerClick(session, data, 0, 13, 0, 0);
  setCreativeSlot(session, data, 10, {});
  setCreativeSlot(session, data, 11, {});
  setCreativeSlot(session, data, 13, {});

  // Verify pass 1 collects full stacks after partial stacks
  setCreativeSlot(session, data, 10, itemStack("minecraft:dirt", 64));
  setCreativeSlot(session, data, 11, itemStack("minecraft:dirt", 10));
  setCreativeSlot(session, data, 12, itemStack("minecraft:dirt", 1));
  sendContainerClick(session, data, 0, 12, 0, 0); // cursor=1
  sendContainerClick(session, data, 0, 12, 0, 6);
  require(session.carriedItem().count == 64 &&
              session.inventory()[11].empty() &&
              session.inventory()[10].count == 11,
          "pass 0 takes partial slot 11, pass 1 takes 53 from full slot 10");
  sendContainerClick(session, data, 0, 12, 0, 0);
  setCreativeSlot(session, data, 10, {});
  setCreativeSlot(session, data, 12, {});

  // 3. Survival Curse of Binding slot (!mayPickup) allows PICKUP_ALL click
  session.setGameMode(0);
  session.playerEntity()->setItemSlot(
      EquipmentSlot::Head,
      withItemEnchantment(itemStack("minecraft:diamond_helmet", 1),
                          "minecraft:binding_curse", 1));
  session.setGameMode(1);
  setCreativeSlot(session, data, 9, itemStack("minecraft:stone", 1));
  setCreativeSlot(session, data, 10, itemStack("minecraft:stone", 5));
  session.setGameMode(0);
  sendContainerClick(session, data, 0, 9, 0, 0); // cursor=1 stone
  sendContainerClick(session, data, 0, 5, 0, 6); // click cursed head slot 5 (!mayPickup)
  require(session.carriedItem().count == 6 && session.inventory()[10].empty(),
          "PICKUP_ALL succeeds when clicked slot cannot be picked up");
  sendContainerClick(session, data, 0, 9, 0, 0);
  session.setGameMode(1);
  setCreativeSlot(session, data, 9, {});

  // 4. CraftingMenu excludes crafting result slot (slot 0)
  setCreativeSlot(session, data, 36, itemStack("minecraft:oak_log", 1));
  setCreativeSlot(session, data, 37, itemStack("minecraft:oak_planks", 1));
  sendUseItemOn(session, data, craftPos, Direction::Up, 0, 10);
  const int craftCid = session.openContainerId();
  require(craftCid > 0, "crafting table opened for PICKUP_ALL test");
  // Move oak_log (menu slot 10 + 27 + 0 = 37) to crafting grid slot 1 -> slot 0 has 4 oak_planks
  sendContainerClick(session, data, craftCid, 37, 0, 0);
  sendContainerClick(session, data, craftCid, 1, 0, 0);
  // Pick up 1 oak_planks from hotbar slot 1 (menu slot 38) -> slot 38 empty, cursor=1 oak_planks
  sendContainerClick(session, data, craftCid, 38, 0, 0);
  sendContainerClick(session, data, craftCid, 38, 0, 6); // PICKUP_ALL
  require(session.carriedItem().count == 1 &&
              session.carriedItem().id() == "minecraft:oak_planks",
          "CraftingMenu PICKUP_ALL excludes crafting result slot 0");
}

// ---------------------------------------------------------------------------
// 3.9: ClientboundExplodePacket optional player knockback
// ---------------------------------------------------------------------------
void testExplosionPacketKnockback(const ProtocolData &data) {
  World world;
  buildFloor(world);

  std::vector<Session *> sessions;
  world.observers().explosionObserver = [&](Vec3 center, float radius,
                                            int blockCount) {
    for (Session *s : sessions)
      if (!s->closed())
        s->explosion(center, radius, blockCount);
  };

  ServerOptions opts1;
  opts1.spawn = {4.5, 64.0, 5.5};
  opts1.chunks = allLoadedChunks();
  opts1.playerId = 3901;
  opts1.spawnPlayerEntity = true;
  Session survivalNear(world, data, opts1);
  sessions.push_back(&survivalNear);
  joinPlayer(survivalNear, data, "SurvNear");
  survivalNear.setGameMode(0);

  ServerOptions opts2 = opts1;
  opts2.spawn = {4.5, 65.0, 5.5};
  opts2.playerId = 3902;
  Session creativeFlyer(world, data, opts2);
  sessions.push_back(&creativeFlyer);
  joinPlayer(creativeFlyer, data, "Flyer");
  creativeFlyer.setGameMode(1);
  creativeFlyer.playerEntity()->flying = true;

  ServerOptions opts3 = opts1;
  opts3.spawn = {50.5, 64.0, 4.5};
  opts3.playerId = 3903;
  Session survivalFar(world, data, opts3);
  sessions.push_back(&survivalFar);
  joinPlayer(survivalFar, data, "SurvFar");
  survivalFar.setGameMode(0);

  (void)drainPackets(survivalNear);
  (void)drainPackets(creativeFlyer);
  (void)drainPackets(survivalFar);

  const int explodeId = data.packet("play", "clientbound", "explode");
  const ExplosionResult res =
      world.explode(nullptr, {4.5, 64.5, 4.5}, 4.0f, false, nullptr,
                    ExplosionInteraction::Tnt);
  require(res.hitPlayers.size() == 1 &&
              res.hitPlayers[0].entityId == survivalNear.playerEntity()->id,
          "hitPlayers contains only survivalNear");
  const Vec3 expectedKb = res.hitPlayers[0].knockback;
  require(expectedKb.lengthSqr() > 0.01, "expected explosion knockback non-zero");

  auto readExplodeKnockback = [&](Session &s) -> std::optional<Vec3> {
    for (const auto &p : drainPackets(s)) {
      if (p.id != explodeId)
        continue;
      Reader r(p.payload);
      (void)r.f64();
      (void)r.f64();
      (void)r.f64();
      (void)r.f32();
      (void)r.i32();
      if (!r.bool_())
        return std::nullopt;
      return Vec3{r.f64(), r.f64(), r.f64()};
    }
    throw std::runtime_error("missing ClientboundExplodePacket");
  };

  const auto kbNear = readExplodeKnockback(survivalNear);
  const auto kbFlyer = readExplodeKnockback(creativeFlyer);
  const auto kbFar = readExplodeKnockback(survivalFar);

  require(kbNear.has_value() &&
              (*kbNear - expectedKb).lengthSqr() < 1.0e-12,
          "survivalNear received exact playerKnockback in ClientboundExplodePacket");
  require(!kbFlyer.has_value(),
          "creative-flying player received empty optional knockback");
  require(!kbFar.has_value(),
          "out-of-range player received empty optional knockback");
}

// ---------------------------------------------------------------------------
// 3.18: ClientboundBlockDestructionPacket broadcast
// ---------------------------------------------------------------------------
void testBlockDestructionBroadcast(const ProtocolData &data) {
  const int destructionId =
      data.packet("play", "clientbound", "block_destruction");
  require(destructionId == 5,
          "minecraft:block_destruction packet ID is 5 per packet_ids.tsv");

  World world;
  buildFloor(world);
  const Pos obsidian1{6, 64, 6};
  const Pos obsidian2{6, 64, 7};
  const Pos obsidian3{6, 64, 8};
  world.setBlock(obsidian1, Blocks::OBSIDIAN.defaultState(), 3);
  world.setBlock(obsidian2, Blocks::OBSIDIAN.defaultState(), 3);
  world.setBlock(obsidian3, Blocks::OBSIDIAN.defaultState(), 3);

  std::vector<Session *> sessions;
  world.observers().blockDestructionObserver =
      [&](int breakerEntityId, Pos pos, int progress) {
        for (Session *s : sessions)
          if (!s->closed())
            s->sendBlockDestruction(breakerEntityId, pos, progress);
      };

  ServerOptions optsMiner;
  optsMiner.spawn = {4.5, 64.0, 6.5};
  optsMiner.chunks = allLoadedChunks();
  optsMiner.playerId = 31801;
  optsMiner.spawnPlayerEntity = true;
  Session miner(world, data, optsMiner);
  sessions.push_back(&miner);
  joinPlayer(miner, data, "Miner");
  setCreativeSlot(miner, data, 36, itemStack("minecraft:diamond_pickaxe", 1));
  miner.setGameMode(0);
  miner.playerEntity()->onGround = true;

  ServerOptions optsNear = optsMiner;
  optsNear.spawn = {8.5, 64.0, 6.5};
  optsNear.playerId = 31802;
  Session watcherNear(world, data, optsNear);
  sessions.push_back(&watcherNear);
  joinPlayer(watcherNear, data, "NearWatcher");

  ServerOptions optsFar = optsMiner;
  optsFar.spawn = {45.5, 64.0, 6.5};
  optsFar.playerId = 31803;
  Session watcherFar(world, data, optsFar);
  sessions.push_back(&watcherFar);
  joinPlayer(watcherFar, data, "FarWatcher");

  (void)drainPackets(miner);
  (void)drainPackets(watcherNear);
  (void)drainPackets(watcherFar);

  struct DestructionEvent {
    int breakerId;
    Pos pos;
    std::uint8_t progress;
  };
  auto collectDestruction = [&](Session &s) {
    std::vector<DestructionEvent> evs;
    for (const auto &p : drainPackets(s)) {
      if (p.id == destructionId) {
        Reader r(p.payload);
        const int bid = r.varInt();
        const Pos bpos = r.position();
        const std::uint8_t prog = r.u8();
        require(r.empty(), "block_destruction packet has no trailing bytes");
        evs.push_back({bid, bpos, prog});
      }
    }
    return evs;
  };

  // Start mining obsidian1
  sendPlayerAction(miner, data, 0, obsidian1, 1);
  require(collectDestruction(miner).empty(),
          "breaker never receives own block_destruction");
  require(collectDestruction(watcherFar).empty(),
          "player >= 32 blocks away never receives block_destruction");
  {
    const auto evs = collectDestruction(watcherNear);
    require(evs.size() == 1 && evs[0].breakerId == 31801 &&
                evs[0].pos == obsidian1 && evs[0].progress == 0,
            "nearby watcher receives initial stage 0 block_destruction");
  }

  // Advance ticks to progress through stages 1..9
  std::vector<std::uint8_t> observedStages{0};
  for (int t = 0; t < 185; ++t) {
    world.tick();
    miner.tick();
    watcherNear.tick();
    watcherFar.tick();
    for (const auto &ev : collectDestruction(watcherNear)) {
      require(ev.breakerId == 31801 && ev.pos == obsidian1,
              "stage update matches breaker and position");
      observedStages.push_back(ev.progress);
    }
    require(collectDestruction(miner).empty(),
            "miner still receives no self block_destruction");
    require(collectDestruction(watcherFar).empty(),
            "far watcher still receives no block_destruction");
  }
  for (std::uint8_t st = 0; st <= 9; ++st) {
    require(std::find(observedStages.begin(), observedStages.end(), st) !=
                observedStages.end(),
            "observed block_destruction crack stage " + std::to_string(st));
  }

  // STOP_DESTROY_BLOCK breaks obsidian1 and sends -1 (255) clear
  sendPlayerAction(miner, data, 2, obsidian1, 2);
  require(world.getBlock(obsidian1).isAir(), "obsidian1 broken on STOP");
  {
    const auto evs = collectDestruction(watcherNear);
    require(evs.size() == 1 && evs[0].pos == obsidian1 &&
                evs[0].progress == 255,
            "STOP_DESTROY_BLOCK clears crack overlay with -1 (255)");
  }

  // ABORT_DESTROY_BLOCK sends -1 (255) clear
  sendPlayerAction(miner, data, 0, obsidian2, 3);
  (void)collectDestruction(watcherNear);
  sendPlayerAction(miner, data, 1, obsidian2, 4);
  {
    const auto evs = collectDestruction(watcherNear);
    require(evs.size() == 1 && evs[0].pos == obsidian2 &&
                evs[0].progress == 255,
            "ABORT_DESTROY_BLOCK clears crack overlay with -1 (255)");
  }

  // Disconnect clears active crack overlay with -1 (255)
  sendPlayerAction(miner, data, 0, obsidian3, 5);
  (void)collectDestruction(watcherNear);
  miner.detachFromWorld();
  {
    const auto evs = collectDestruction(watcherNear);
    require(evs.size() == 1 && evs[0].pos == obsidian3 &&
                evs[0].progress == 255,
            "disconnect clears active crack overlay with -1 (255)");
  }
}

// ---------------------------------------------------------------------------
// 3.19: Enforce use_cooldown on Item::useOn
// ---------------------------------------------------------------------------
void testUseCooldownOnUseOn(const ProtocolData &data) {
  // 1. Core Item::useOn + NBT + Wire round-trip
  {
    ItemStack axe =
        withItemUseCooldown(itemStack(Items::IRON_AXE, 1), 1.0f, "minecraft:axe_cd");
    const nbt::Tag tag = encodeItemStackNbt(axe, true);
    const auto nbtBack = decodeItemStackNbt(tag);
    require(nbtBack.has_value() && nbtBack->components &&
                nbtBack->components->get<ComponentId::UseCooldown>() != nullptr &&
                nbtBack->components->get<ComponentId::UseCooldown>()->seconds == 1.0f &&
                nbtBack->components->get<ComponentId::UseCooldown>()->cooldownGroup ==
                    std::optional<std::string>("minecraft:axe_cd"),
            "use_cooldown NBT codec round-trip");

    Writer wireW;
    writeItemStack(wireW, data.registry, axe);
    Reader wireR(wireW.data);
    const ItemStack wireBack = readItemStack(wireR, data.registry);
    require(wireR.empty() && wireBack == axe,
            "use_cooldown wire codec (ID 26) round-trip");

    World world;
    buildFloor(world);
    world.setBlock({4, 64, 4}, Blocks::OAK_LOG.defaultState(), 3);
    world.setBlock({5, 64, 4}, Blocks::OAK_LOG.defaultState(), 3);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 2.5}, "P");
    player->creative = false;
    world.addEntity(player);

    ItemUseOnParams params;
    params.clickedPos = {4, 64, 4};
    params.clickedFace = Direction::Up;
    params.player = player.get();
    params.creative = false;
    const ItemUseResult first = useItemOnBlock(world, axe, params);
    require(first.outcome == InteractionOutcome::Success &&
                world.getBlock({4, 64, 4}).is(Blocks::STRIPPED_OAK_LOG),
            "first axe useOn strips oak log");
    // Java ItemStack.useOn does NOT apply use_cooldown (only use / finishUsing do).
    require(!player->isItemOnCooldown(axe),
            "axe does not enter cooldown after useOn");
    applyItemUseCooldown(axe, player.get());
    require(player->isItemOnCooldown(axe),
            "axe enters 20-tick cooldown when use_cooldown is applied");

    params.clickedPos = {5, 64, 4};
    const ItemUseResult second = useItemOnBlock(world, axe, params);
    require(!second.consumesAction() &&
                world.getBlock({5, 64, 4}).is(Blocks::OAK_LOG),
            "second axe useOn blocked while cooldown active");

    for (int t = 0; t < 19; ++t)
      player->cooldowns.tick();
    require(player->isItemOnCooldown(axe), "cooldown still active at 19 ticks");
    require(!useItemOnBlock(world, axe, params).consumesAction(),
            "still blocked at 19 ticks");

    player->cooldowns.tick();
    require(!player->isItemOnCooldown(axe), "cooldown expired at 20 ticks");
    const ItemUseResult third = useItemOnBlock(world, axe, params);
    require(third.outcome == InteractionOutcome::Success &&
                world.getBlock({5, 64, 4}).is(Blocks::STRIPPED_OAK_LOG),
            "axe useOn succeeds once cooldown expires");
  }

  // 2. Session::useItemOn integration + shared cooldown_group + cooldown packet
  {
    World world;
    buildFloor(world);
    world.setBlock({4, 64, 4}, Blocks::OAK_LOG.defaultState(), 3);
    world.setBlock({5, 64, 4}, Blocks::OAK_LOG.defaultState(), 3);

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 2.5};
    opts.chunks = allLoadedChunks();
    opts.playerId = 31901;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "CooldownPlayer");

    ItemStack snowball = withItemUseCooldown(itemStack(Items::SNOWBALL, 2), 0.5f,
                                             "minecraft:shared_strip");
    ItemStack axeB = withItemUseCooldown(itemStack(Items::DIAMOND_AXE, 1), 0.5f,
                                         "minecraft:shared_strip");
    setCreativeSlot(session, data, 36, snowball);
    setCreativeSlot(session, data, 37, axeB);
    session.setGameMode(0);
    (void)drainPackets(session);

    const int cooldownPktId = data.packet("play", "clientbound", "cooldown");
    Writer useAir;
    useAir.varInt(0); // main hand
    useAir.varInt(1); // sequence
    useAir.f32(0.0f);
    useAir.f32(0.0f);
    session.receive(
        frame(data.packet("play", "serverbound", "use_item"), useAir.data));
    bool sawCooldownPkt = false;
    for (const auto &p : drainPackets(session)) {
      if (p.id == cooldownPktId) {
        Reader r(p.payload);
        if (r.string() == "minecraft:shared_strip" && r.varInt() == 10 &&
            r.empty()) {
          sawCooldownPkt = true;
        }
      }
    }
    require(sawCooldownPkt,
            "session sent ClientboundCooldownPacket for cooldown_group");

    // Switch to slot 1 (axeB sharing cooldown_group) -> must be blocked!
    Writer held;
    held.i16(1);
    session.receive(
        frame(data.packet("play", "serverbound", "set_carried_item"), held.data));
    sendUseItemOn(session, data, {5, 64, 4}, Direction::Up, 0, 2);
    require(world.getBlock({5, 64, 4}).is(Blocks::OAK_LOG),
            "shared cooldown_group blocks second axe useItemOn");

    for (int t = 0; t < 10; ++t) {
      world.tick();
      session.tick();
    }
    sendUseItemOn(session, data, {5, 64, 4}, Direction::Up, 0, 3);
    require(world.getBlock({5, 64, 4}).is(Blocks::STRIPPED_OAK_LOG),
            "second axe succeeds once 10-tick cooldown expires");
  }
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path assets =
      argc > 1 ? std::filesystem::path(argv[1])
               : std::filesystem::path("assets/protocol775");
  ProtocolData data(assets);

  testContainerDistanceValidity(data);
  testPickupAllBehavior(data);
  testExplosionPacketKnockback(data);
  testBlockDestructionBroadcast(data);
  testUseCooldownOnUseOn(data);
  return 0;
}
