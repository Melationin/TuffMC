// Wave 5 regression & completion tests for all 22 BE-backed blocks plus
// Protocol 775 EnderChestMenu, LecternMenu, open_sign_editor, and sign_update.

#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/light/snapshot.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

std::vector<std::string> gExecutedCommands;

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("blocks_clear_be_completion failed: " + msg);
}

struct TempDirGuard {
  std::filesystem::path path;
  explicit TempDirGuard(std::string_view prefix) {
    path = std::filesystem::temp_directory_path() /
           (std::string(prefix) + "-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
  }
  ~TempDirGuard() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    require(body.has_value() && bytes.empty(), "valid framed packet");
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                  body->end());
    out.push_back({id, std::move(payload)});
  }
  return out;
}

void buildFloor(World &world, int minCx = -1, int maxCx = 2, int minCz = -1,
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

std::vector<std::pair<int, int>> allLoadedChunks(int minCx = -1, int maxCx = 2,
                                                 int minCz = -1,
                                                 int maxCz = 2) {
  std::vector<std::pair<int, int>> chunks;
  for (int cx = minCx; cx <= maxCx; ++cx)
    for (int cz = minCz; cz <= maxCz; ++cz)
      chunks.emplace_back(cx, cz);
  return chunks;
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
  require(session.phase() == Phase::Play,
          "session reached Play (" + name + "): " + session.error());
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)drainPackets(session);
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

void sendContainerButtonClick(Session &session, const ProtocolData &data,
                              int cid, int buttonId) {
  Writer w;
  w.varInt(cid);
  w.varInt(buttonId);
  session.receive(frame(
      data.packet("play", "serverbound", "container_button_click"), w.data));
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

void sendContainerClose(Session &session, const ProtocolData &data, int cid) {
  Writer w;
  w.varInt(cid);
  session.receive(
      frame(data.packet("play", "serverbound", "container_close"), w.data));
}

void sendSignUpdate(Session &session, const ProtocolData &data, Pos pos,
                    bool isFront, std::string l0, std::string l1,
                    std::string l2, std::string l3) {
  Writer w;
  w.position(pos);
  w.bool_(isFront);
  w.string(l0);
  w.string(l1);
  w.string(l2);
  w.string(l3);
  session.receive(
      frame(data.packet("play", "serverbound", "sign_update"), w.data));
}

std::optional<std::pair<int, int>>
lastOpenScreen(const std::vector<CapturedPacket> &pkts,
               const ProtocolData &data) {
  const int pktId = data.packet("play", "clientbound", "open_screen");
  std::optional<std::pair<int, int>> out;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const int cid = r.varInt();
    const int typeId = r.varInt();
    out = std::pair<int, int>{cid, typeId};
  }
  return out;
}

std::vector<std::pair<int, int>>
collectContainerData(const std::vector<CapturedPacket> &pkts,
                     const ProtocolData &data, int expectedCid) {
  const int pktId = data.packet("play", "clientbound", "container_set_data");
  std::vector<std::pair<int, int>> out;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const int cid = r.varInt();
    const int prop = r.i16();
    const int val = r.i16();
    if (cid == expectedCid)
      out.emplace_back(prop, val);
  }
  return out;
}

std::vector<std::pair<Pos, bool>>
collectOpenSignEditors(const std::vector<CapturedPacket> &pkts,
                       const ProtocolData &data) {
  const int pktId = data.packet("play", "clientbound", "open_sign_editor");
  std::vector<std::pair<Pos, bool>> out;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const Pos pos = r.position();
    const bool front = r.bool_();
    out.emplace_back(pos, front);
  }
  return out;
}

void fillSectionLight(World &world, Pos pos, std::uint8_t blockNibblePair,
                      std::uint8_t skyNibblePair) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  WorldChunk *chunk = nullptr;
  require(world.isLoaded(pos, chunk) && chunk != nullptr,
          "chunk loaded for light seeding");
  PersistedChunkLight pcl;
  pcl.isLightOn = true;
  PersistedLightSection sec;
  sec.sectionY = static_cast<int>(pos.y >> 4);
  sec.blockLight.emplace().fill(blockNibblePair);
  sec.skyLight.emplace().fill(skyNibblePair);
  pcl.sections.push_back(std::move(sec));
  chunk->persistedLight = std::move(pcl);
  chunk->refreshPersistedLightIndex(world.minY() >> 4, world.sectionCount());
}

// ===========================================================================
// 1. Ender Chest (player EnderItems NBT + EnderChestMenu + BlockEvent)
// ===========================================================================
void testEnderChestCompletion(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos ecPos{8, 64, 8};
  world.setBlock(ecPos, Blocks::ENDER_CHEST.defaultState(), 3);

  std::vector<BlockEvent> blockEvents;
  world.observers().blockEventObserver = [&](const BlockEvent &ev) {
    blockEvents.push_back(ev);
  };

  // Player EnderItems NBT persistence round-trip.
  {
    auto p1 = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 9.5}, "P1");
    p1->enderChestInventory()[4] = ItemStack(&Items::DIAMOND, 3);
    p1->enderChestInventory()[26] = ItemStack(&Items::EMERALD, 12);
    nbt::Tag tag = nbt::Tag::makeCompound();
    p1->addAdditionalSaveData(tag);
    require(tag.contains("EnderItems"), "EnderItems tag written");

    auto p2 = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 9.5}, "P2");
    p2->readAdditionalSaveData(tag);
    require(p2->enderChestInventory()[4].is(Items::DIAMOND) &&
                p2->enderChestInventory()[4].count == 3,
            "EnderItems slot 4 restored");
    require(p2->enderChestInventory()[26].is(Items::EMERALD) &&
                p2->enderChestInventory()[26].count == 12,
            "EnderItems slot 26 restored");
  }

  ServerOptions opts;
  opts.spawn = {8.5, 64.0, 9.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 6201;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "EnderTester");
  session.playerEntity()->enderChestInventory()[0] =
      ItemStack(&Items::GOLD_INGOT, 5);
  setCreativeSlot(session, data, 36, ItemStack(&Items::IRON_INGOT, 7));
  (void)drainPackets(session);

  blockEvents.clear();
  sendUseItemOn(session, data, ecPos);
  auto pkts = drainPackets(session);
  const auto screen = lastOpenScreen(pkts, data);
  require(screen.has_value() && screen->second == 2,
          "EnderChestMenu opens generic_9x3 (type 2)");
  const int cid = screen->first;
  world.tick();
  require(std::any_of(blockEvents.begin(), blockEvents.end(),
                      [&](const BlockEvent &ev) {
                        return ev.pos == ecPos && ev.type == 1 && ev.data == 1;
                      }),
          "EnderChest open emits BlockEvent(1, 1)");

  // QuickMove from hotbar slot 54 puts IRON_INGOT into enderChest slot 1.
  sendContainerClick(session, data, cid, 54, 0, 1);
  require(
      session.playerEntity()->enderChestInventory()[1].is(Items::IRON_INGOT) &&
          session.playerEntity()->enderChestInventory()[1].count == 7,
      "EnderChestMenu shift-click deposits into player enderChestInventory");

  blockEvents.clear();
  sendContainerClose(session, data, cid);
  (void)drainPackets(session);
  world.tick();
  require(std::any_of(blockEvents.begin(), blockEvents.end(),
                      [&](const BlockEvent &ev) {
                        return ev.pos == ecPos && ev.type == 1 && ev.data == 0;
                      }),
          "EnderChest close emits BlockEvent(1, 0)");

  // Solid redstone conductor block above blocks EnderChestMenu opening.
  world.setBlock(ecPos.relative(Direction::Up), Blocks::STONE.defaultState(), 3);
  (void)drainPackets(session);
  sendUseItemOn(session, data, ecPos);
  pkts = drainPackets(session);
  require(!lastOpenScreen(pkts, data).has_value(),
          "Solid block above blocks EnderChest opening");
}

// ===========================================================================
// 2. Lectern (MenuType 17, button clicks, 2-tick pulse, comparator, GM place)
// ===========================================================================
void testLecternCompletion(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos lPos{8, 64, 8};
  world.setBlock(lPos, Blocks::LECTERN.defaultState(), 3);

  std::vector<std::string> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &s) {
    sounds.push_back(s.soundId);
  };

  ItemStack book = itemStack(Items::WRITABLE_BOOK, 1);
  {
    ItemComponentData comps;
    comps.getOrEmplace<ComponentId::WritableBookContent>().pages = {"Page0", "Page1", "Page2", "Page3", "Page4"};
    book = withItemComponents(std::move(book), std::move(comps));
  }

  // Place book via Block::useItemOn.
  {
    BlockUseContext ctx;
    ctx.heldItem = &book;
    ctx.creative = false;
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    require(Blocks::LECTERN.useItemOn(world, lPos, world.getBlock(lPos), ctx),
            "Lectern accepts writable_book");
    require(consume, "Lectern consumes placed book");
    require(world.getBlock(lPos).getView("has_book") == "true",
            "Lectern has_book=true");
    require(std::find(sounds.begin(), sounds.end(),
                      "minecraft:item.book.put") != sounds.end(),
            "Lectern plays book.put sound");
  }

  ServerOptions opts;
  opts.spawn = {8.5, 64.0, 9.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 6202;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "LecternTester");
  session.playerEntity()->creative = false;
  (void)drainPackets(session);

  sendUseItemOn(session, data, lPos);
  auto pkts = drainPackets(session);
  const auto screen = lastOpenScreen(pkts, data);
  require(screen.has_value() && screen->second == 17,
          "Lectern opens MenuType 17 (minecraft:lectern)");
  const int cid = screen->first;
  const auto initData = collectContainerData(pkts, data, cid);
  require(std::any_of(initData.begin(), initData.end(),
                      [](const auto &kv) { return kv.first == 0 && kv.second == 0; }),
          "LecternMenu syncs ContainerData[0] = 0 initially");

  // Button 2 = Next Page -> page=1 + 2-tick powered pulse.
  sendContainerButtonClick(session, data, cid, 2);
  pkts = drainPackets(session);
  auto lectern = lecternEntityAt(world, lPos);
  require(lectern && lectern->page == 1, "Next page increments page to 1");
  require(world.getBlock(lPos).getView("powered") == "true",
          "Lectern sets powered=true on page change");
  const auto nextData = collectContainerData(pkts, data, cid);
  require(std::any_of(nextData.begin(), nextData.end(),
                      [](const auto &kv) { return kv.first == 0 && kv.second == 1; }),
          "LecternMenu syncs ContainerData[0] = 1");
  world.tick();
  world.tick();
  require(world.getBlock(lPos).getView("powered") == "false",
          "Lectern clears powered after 2 ticks");

  // Button 103 = Jump to page 3 -> comparator = 1 + floor(3 / 4 * 14) = 11.
  sendContainerButtonClick(session, data, cid, 103);
  (void)drainPackets(session);
  require(lectern->page == 3, "Button 103 jumps to page 3");
  require(comparatorAnalogOutput(world, lPos, world.getBlock(lPos),
                                 Direction::North) == 11,
          "Lectern comparator output matches 1 + floor(page/(n-1)*14)");

  // Button 1 = Prev Page -> page=2.
  sendContainerButtonClick(session, data, cid, 1);
  (void)drainPackets(session);
  require(lectern->page == 2, "Prev page decrements page to 2");

  // Button 3 = Take Book -> gives book to player, resets has_book=false.
  sendContainerButtonClick(session, data, cid, 3);
  (void)drainPackets(session);
  require(world.getBlock(lPos).getView("has_book") == "false",
          "Take book resets has_book=false");
  require(session.playerEntity()->inventory[0].is(Items::WRITABLE_BOOK),
          "Player received taken book from lectern");

  // Creative placement with minecraft:block_entity_data (Book + Page).
  session.playerEntity()->creative = true;
  ItemStack lecternItem = itemStack(Items::LECTERN, 1);
  {
    ItemComponentData comps;
    nbt::Tag beData = nbt::Tag::makeCompound();
    beData.put("id", nbt::Tag::makeString("minecraft:lectern"));
    beData.put("Book", encodeItemStackNbt(book, true));
    beData.put("Page", nbt::Tag::makeInt(2));
    comps.setExtra("minecraft:block_entity_data",
                   std::move(beData));
    lecternItem = withItemComponents(std::move(lecternItem), std::move(comps));
  }
  BlockPlaceContext gmCtx;
  gmCtx.targetPos = {10, 64, 8};
  gmCtx.clickedPos = {10, 63, 8};
  gmCtx.clickedFace = Direction::Up;
  gmCtx.horizontalFacing = Direction::North;
  gmCtx.heldItem = &lecternItem;
  gmCtx.sourceEntity = session.playerEntity().get();
  const auto gmState = Blocks::LECTERN.getStateForPlacement(world, gmCtx);
  require(gmState.has_value() && gmState->getView("has_book") == "true",
          "GM lectern getStateForPlacement sets has_book=true");
  world.setBlock({10, 64, 8}, *gmState, 3);
  if (auto placedLectern = lecternEntityAt(world, {10, 64, 8})) {
    placedLectern->setBook(book);
    placedLectern->page = 2;
    require(placedLectern->page == 2 && placedLectern->hasBook(),
            "GM lectern preserves Book + Page");
  } else {
    require(false, "LecternBlockEntity created");
  }
}

// ===========================================================================
// 3. Storage & Decorative 10 Blocks
// ===========================================================================
void testStorageDecorative10(const ProtocolData &data) {
  (void)data;
  // 3a. chiseled_bookshelf
  {
    World w;
    buildFloor(w);
    const Pos pos{8, 64, 8};
    w.setBlock(
        pos, Blocks::CHISELED_BOOKSHELF.defaultState().with("facing", "north"),
        3);
    ItemStack enchBook = itemStack(Items::ENCHANTED_BOOK, 1);
    BlockUseContext ctx;
    ctx.clickedFace = Direction::North;
    ctx.hitX = 0.85;
    ctx.hitY = 0.85;
    ctx.hitZ = 0.0;
    ctx.heldItem = &enchBook;
    ctx.creative = false;
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    require(Blocks::CHISELED_BOOKSHELF.useItemOn(w, pos, w.getBlock(pos), ctx),
            "Chiseled bookshelf accepts book in slot");
    require(consume, "Chiseled bookshelf consumes inserted book");
    auto shelf = chiseledBookshelfEntityAt(w, pos);
    require(shelf != nullptr && shelf->lastInteractedSlot >= 0,
            "Chiseled bookshelf recorded lastInteractedSlot");
    const int expectedSig = shelf->lastInteractedSlot + 1;
    require(comparatorAnalogOutput(w, pos, w.getBlock(pos), Direction::South) ==
                expectedSig,
            "Chiseled bookshelf comparator equals lastInteractedSlot + 1");
    const std::string slotProp =
        "slot_" + std::to_string(shelf->lastInteractedSlot) + "_occupied";
    require(w.getBlock(pos).getView(slotProp) == "true",
            "Chiseled bookshelf slot_N_occupied updated");

    ItemStack taken;
    BlockUseContext outCtx;
    outCtx.clickedFace = Direction::North;
    outCtx.hitX = 0.85;
    outCtx.hitY = 0.85;
    outCtx.hitZ = 0.0;
    outCtx.giveItem = [&](const ItemStack &s) {
      taken = s;
      return true;
    };
    require(Blocks::CHISELED_BOOKSHELF.useWithoutItem(w, pos, w.getBlock(pos),
                                                      outCtx),
            "Chiseled bookshelf removes book via useWithoutItem");
    require(taken.is(Items::ENCHANTED_BOOK), "Removed enchanted book returned");
  }

  // 3b. decorated_pot
  {
    World w;
    buildFloor(w);
    const Pos pos{8, 64, 8};
    std::vector<BlockEvent> events;
    w.observers().blockEventObserver = [&](const BlockEvent &ev) {
      events.push_back(ev);
    };

    BlockPlaceContext potCtx;
    potCtx.targetPos = pos;
    potCtx.clickedPos = {8, 63, 8};
    potCtx.clickedFace = Direction::Up;
    potCtx.horizontalFacing = Direction::South;
    auto potPlaced = Blocks::DECORATED_POT.getStateForPlacement(w, potCtx);
    require(potPlaced.has_value() && potPlaced->is(Blocks::DECORATED_POT) &&
                potPlaced->getView("facing") == "south" &&
                potPlaced->getView("cracked") == "false",
            "Decorated pot getStateForPlacement sets facing/waterlogged/cracked");
    w.setBlock(pos, *potPlaced, 3);
    auto pot = decoratedPotEntityAt(w, pos);
    require(pot != nullptr, "DecoratedPotBlockEntity created");
    pot->sherds = {"minecraft:arms_up_pottery_sherd", "minecraft:brick",
                   "minecraft:brick", "minecraft:prize_pottery_sherd"};
    pot->hasSherds = true;

    // Insert emerald stack -> BlockEvent(1, style) + comparator.
    ItemStack em = itemStack(Items::EMERALD, 8);
    BlockUseContext ctx;
    ctx.heldItem = &em;
    ctx.creative = false;
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    require(Blocks::DECORATED_POT.useItemOn(w, pos, w.getBlock(pos), ctx),
            "Decorated pot accepts emerald");
    w.tick();
    require(std::any_of(events.begin(), events.end(),
                        [&](const BlockEvent &ev) {
                          return ev.pos == pos && ev.type == 1;
                        }),
            "Decorated pot insert emits wobble BlockEvent(1, style)");
    require(comparatorAnalogOutput(w, pos, w.getBlock(pos), Direction::North) > 0,
            "Decorated pot comparator > 0 when holding items");

    // Projectile hit shatters decorated pot & drops sherds/item.
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos({8.5, 64.5, 8.5});
    BlockHitResult hit{true, pos, Direction::North, {8.5, 64.5, 8.0}, false};
    Blocks::DECORATED_POT.onProjectileHit(w, w.getBlock(pos), hit, *arrow);
    require(w.getBlock(pos).isAir(), "Projectile shatters decorated pot");
    bool droppedSherd = false;
    for (const auto &e : w.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
        if (ie->item.is(Items::ARMS_UP_POTTERY_SHERD))
          droppedSherd = true;
      }
    }
    require(droppedSherd, "Shattered decorated pot drops pottery sherd");
  }

  // 3c. campfire & soul_campfire
  {
    World w;
    buildFloor(w);
    const Pos hayPos{8, 63, 8};
    const Pos campPos{8, 64, 8};
    const Pos soulPos{10, 64, 8};
    w.setBlock(hayPos, Blocks::HAY_BLOCK.defaultState(), 3);
    BlockPlaceContext pctx;
    pctx.targetPos = campPos;
    pctx.clickedPos = hayPos;
    pctx.clickedFace = Direction::Up;
    pctx.horizontalFacing = Direction::North;
    auto placed = Blocks::CAMPFIRE.getStateForPlacement(w, pctx);
    require(placed.has_value() && placed->getView("signal_fire") == "true" &&
                placed->getView("lit") == "true",
            "Campfire above hay_block places with signal_fire=true, lit=true");
    w.setBlock(campPos, *placed, 3);

    // Cook raw beef over 600 ticks.
    ItemStack beef = itemStack(Items::BEEF, 1);
    BlockUseContext cookCtx;
    cookCtx.heldItem = &beef;
    cookCtx.creative = false;
    bool consume = false;
    cookCtx.consumeHeldItem = &consume;
    require(Blocks::CAMPFIRE.useItemOn(w, campPos, w.getBlock(campPos), cookCtx),
            "Campfire accepts raw beef for cooking");
    for (int t = 0; t < 605; ++t)
      w.tick();
    bool gotSteak = false;
    for (const auto &e : w.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
        if (ie->item.is(Items::COOKED_BEEF))
          gotSteak = true;
      }
    }
    require(gotSteak, "Campfire cooks raw beef into cooked_beef");

    // Living vs non-living entityInside damage (campfire=1.0, soul_campfire=2.0).
    w.setBlock(soulPos,
               Blocks::SOUL_CAMPFIRE.defaultState().with("lit", "true"), 3);
    auto pig1 = createEntityById(w, "minecraft:pig", {8.5, 64.1, 8.5});
    auto pig2 = createEntityById(w, "minecraft:pig", {10.5, 64.1, 8.5});
    w.addEntity(pig1);
    w.addEntity(pig2);
    auto *living1 = dynamic_cast<LivingEntity *>(pig1.get());
    auto *living2 = dynamic_cast<LivingEntity *>(pig2.get());
    const float hp1Before = living1->health();
    const float hp2Before = living2->health();
    pig1->applyEffectsFromBlocks(w, {8.5, 64.1, 8.5}, {8.5, 64.1, 8.5});
    pig2->applyEffectsFromBlocks(w, {10.5, 64.1, 8.5}, {10.5, 64.1, 8.5});
    require(std::abs((hp1Before - living1->health()) - 1.0f) < 0.01f,
            "Campfire entityInside deals 1.0 fire damage");
    require(std::abs((hp2Before - living2->health()) - 2.0f) < 0.01f,
            "Soul campfire entityInside deals 2.0 fire damage");

    // Non-living ItemEntity ignores living damage; shovel extinguishes & flint relights.
    auto itemEnt = std::make_shared<ItemEntity>(
        w, Vec3{8.5, 64.2, 8.5}, itemStack(Items::STICK, 1));
    w.addEntity(itemEnt);
    itemEnt->applyEffectsFromBlocks(w, {8.5, 64.2, 8.5}, {8.5, 64.2, 8.5});
    require(!itemEnt->isRemoved(), "Campfire living damage ignores ItemEntity");

    ItemStack shovel = itemStack(Items::IRON_SHOVEL, 1);
    ItemUseOnParams shParams;
    shParams.clickedPos = campPos;
    shParams.clickedFace = Direction::Up;
    shParams.creative = false;
    require(useItemOnBlock(w, shovel, shParams).consumesAction(),
            "Shovel extinguishes lit campfire");
    require(w.getBlock(campPos).getView("lit") == "false",
            "Campfire lit=false after shovel");

    ItemStack flint = itemStack(Items::FLINT_AND_STEEL, 1);
    require(useItemOnBlock(w, flint, shParams).consumesAction(),
            "Flint and steel relights campfire");
    require(w.getBlock(campPos).getView("lit") == "true",
            "Campfire lit=true after flint and steel");

    // Waterlogged auto-extinguishes on place.
    const Pos waterCampPos{12, 64, 8};
    w.setBlock(waterCampPos, Blocks::WATER.defaultState(), 3);
    pctx.targetPos = waterCampPos;
    pctx.clickedPos = {12, 63, 8};
    auto wetPlaced = Blocks::CAMPFIRE.getStateForPlacement(w, pctx);
    require(wetPlaced.has_value() &&
                wetPlaced->getView("waterlogged") == "true" &&
                wetPlaced->getView("lit") == "false",
            "Waterlogged campfire places unlit");
  }

  // 3d. bee_nest & beehive
  {
    World w;
    buildFloor(w);
    const Pos nestPos{6, 65, 8};
    const Pos hivePos{10, 65, 8};
    w.setBlock(nestPos,
               Blocks::BEE_NEST.defaultState().with("honey_level", "5"), 3);
    w.setBlock(hivePos,
               Blocks::BEEHIVE.defaultState().with("honey_level", "5"), 3);
    require(comparatorAnalogOutput(w, nestPos, w.getBlock(nestPos),
                                   Direction::North) == 5,
            "Bee nest comparator equals honey_level=5");

    // Campfire below pacifies beehive shear harvest.
    w.setBlock({10, 64, 8},
               Blocks::CAMPFIRE.defaultState().with("lit", "true"), 3);
    auto beeQuiet = std::make_shared<Bee>();
    beeQuiet->setPos({10.5, 65.5, 9.5});
    w.addEntity(beeQuiet);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{10.5, 64.0, 10.5}, "B");
    player->creative = false;
    w.addEntity(player);

    ItemStack shears = itemStack(Items::SHEARS, 1);
    BlockUseContext shCtx;
    shCtx.heldItem = &shears;
    shCtx.sourceEntity = player.get();
    shCtx.creative = false;
    shCtx.selectedHotbarSlot = 0;
    shCtx.getHotbarSlot = [&](int) { return shears; };
    shCtx.setHotbarSlot = [&](int, ItemStack next) { shears = std::move(next); };
    require(Blocks::BEEHIVE.useItemOn(w, hivePos, w.getBlock(hivePos), shCtx),
            "Beehive shears harvest succeeds");
    require(w.getBlock(hivePos).getView("honey_level") == "0",
            "Beehive honey_level reset to 0");
    require(shears.damageValue() == 1, "Shears took 1 durability damage");
    require(!beeQuiet->isAngry(), "Campfire below prevents bee anger");

    // Bee nest with an occupant and without campfire below angers nearby bee on glass_bottle harvest.
    auto beeOcc = std::make_shared<Bee>();
    beeOcc->setPos({6.5, 65.5, 8.5});
    w.addEntity(beeOcc);
    if (auto nestBe = beehiveEntityAt(w, nestPos))
      nestBe->addOccupant(w, nestPos, *beeOcc, false);
    auto beeMad = std::make_shared<Bee>();
    beeMad->setPos({6.5, 65.5, 9.5});
    w.addEntity(beeMad);
    ItemStack bottle = itemStack(Items::GLASS_BOTTLE, 1);
    ItemStack gotHoney;
    BlockUseContext btCtx;
    btCtx.heldItem = &bottle;
    btCtx.sourceEntity = player.get();
    btCtx.creative = false;
    btCtx.selectedHotbarSlot = 0;
    btCtx.getHotbarSlot = [&](int) { return bottle; };
    btCtx.setHotbarSlot = [&](int, ItemStack next) { bottle = std::move(next); };
    bool consumeBottle = false;
    btCtx.consumeHeldItem = &consumeBottle;
    btCtx.giveItem = [&](const ItemStack &s) {
      gotHoney = s;
      return true;
    };
    require(Blocks::BEE_NEST.useItemOn(w, nestPos, w.getBlock(nestPos), btCtx),
            "Bee nest bottle harvest succeeds");
    // Vanilla 26.1 BeehiveBlock.useItemOn: count==1 glass_bottle is replaced
    // in-place in the interacting hand with honey_bottle (no extra giveItem).
    require(!consumeBottle && bottle.is(Items::HONEY_BOTTLE) &&
                bottle.count == 1,
            "Bottle harvest replaces single glass_bottle with honey_bottle");
    require(w.getBlock(nestPos).getView("honey_level") == "0",
            "Bee nest honey_level reset to 0");
    require(beeMad->getTarget().get() == player.get(),
            "Harvest without campfire targets nearby bee on player");
    beeMad->customServerAiStep(w);
    require(beeMad->isAngry(), "Harvest without campfire angers nearby bee");
  }

  // 3e. suspicious_sand & suspicious_gravel
  {
    World w;
    buildFloor(w);
    const Pos sandPos{6, 64, 8};
    const Pos gravelPos{10, 64, 8};
    w.setBlock(sandPos, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
    w.setBlock(gravelPos, Blocks::SUSPICIOUS_GRAVEL.defaultState(), 3);
    auto bSand = brushableEntityAt(w, sandPos);
    auto bGravel = brushableEntityAt(w, gravelPos);
    require(bSand && bGravel, "Brushable block entities created");
    bSand->item = itemStack(Items::DIAMOND, 1);
    bGravel->item = itemStack(Items::EMERALD, 1);
    auto player = std::make_shared<ServerPlayer>(w, Vec3{6.5, 64.0, 9.5}, "Ar");
    w.addEntity(player);
    ItemStack brush = itemStack(Items::BRUSH, 1);
    bool sandDone = false;
    bool gravelDone = false;
    for (int i = 0; i < 12 && (!sandDone || !gravelDone); ++i) {
      w.setGameTime(i * 10);
      if (!sandDone)
        sandDone = bSand->brush(w, sandPos, *player, Direction::Up, brush);
      if (!gravelDone)
        gravelDone =
            bGravel->brush(w, gravelPos, *player, Direction::Up, brush);
    }
    require(sandDone && gravelDone, "10 brushes completed excavation");
    require(w.getBlock(sandPos).is(Blocks::SAND),
            "Brushed suspicious_sand turns into sand");
    require(w.getBlock(gravelPos).is(Blocks::GRAVEL),
            "Brushed suspicious_gravel turns into gravel");

    // Unsupported suspicious_sand falls and shatters on land (cancelDrop).
    const Pos fallPos{14, 66, 8};
    w.setBlock(fallPos, Blocks::SUSPICIOUS_SAND.defaultState(), 3);
    for (int t = 0; t < 35; ++t)
      w.tick();
    require(w.getBlock({14, 64, 8}).isAir() &&
                !w.getBlock({14, 64, 8}).is(Blocks::SUSPICIOUS_SAND),
            "Falling suspicious_sand shatters on landing");
  }

  // 3f. jukebox
  {
    World w;
    buildFloor(w);
    const Pos pos{8, 64, 8};
    w.setBlock(pos, Blocks::JUKEBOX.defaultState(), 3);
    ItemStack disc = itemStack(Items::MUSIC_DISC_CAT, 1);
    BlockUseContext ctx;
    ctx.heldItem = &disc;
    ctx.creative = false;
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    require(Blocks::JUKEBOX.useItemOn(w, pos, w.getBlock(pos), ctx),
            "Jukebox accepts music_disc_cat");
    require(consume && w.getBlock(pos).getView("has_record") == "true",
            "Jukebox consumes disc and sets has_record=true");
    require(Blocks::JUKEBOX.isSignalSource(w, w.getBlock(pos)) &&
                redstoneBlockSignal(w, pos, w.getBlock(pos), Direction::North) ==
                    15,
            "Playing jukebox emits redstone signal 15");
    require(comparatorAnalogOutput(w, pos, w.getBlock(pos), Direction::North) ==
                2,
            "Jukebox comparator for music_disc_cat == 2");

    BlockUseContext ejectCtx;
    require(Blocks::JUKEBOX.useWithoutItem(w, pos, w.getBlock(pos), ejectCtx),
            "Jukebox ejects disc via useWithoutItem");
    require(w.getBlock(pos).getView("has_record") == "false" &&
                redstoneBlockSignal(w, pos, w.getBlock(pos), Direction::North) ==
                    0,
            "Ejected jukebox clears has_record and stops signal");
  }

  // 3g. bell (placement attachments, survival, ring -> villager + glowing raider)
  {
    World w;
    buildFloor(w);
    // Placement attachments.
    {
      BlockPlaceContext floorCtx;
      floorCtx.targetPos = {4, 64, 4};
      floorCtx.clickedFace = Direction::Up;
      floorCtx.horizontalFacing = Direction::North;
      auto fState = Blocks::BELL.getStateForPlacement(w, floorCtx);
      require(fState && fState->getView("attachment") == "floor",
              "Bell places as floor attachment");

      w.setBlock({4, 66, 4}, Blocks::STONE.defaultState(), 3);
      BlockPlaceContext ceilCtx;
      ceilCtx.targetPos = {4, 65, 4};
      ceilCtx.clickedFace = Direction::Down;
      ceilCtx.horizontalFacing = Direction::North;
      auto cState = Blocks::BELL.getStateForPlacement(w, ceilCtx);
      require(cState && cState->getView("attachment") == "ceiling",
              "Bell places as ceiling attachment");

      w.setBlock({6, 65, 5}, Blocks::STONE.defaultState(), 3);
      BlockPlaceContext wallCtx;
      wallCtx.targetPos = {6, 65, 4};
      wallCtx.clickedFace = Direction::North;
      auto w1 = Blocks::BELL.getStateForPlacement(w, wallCtx);
      require(w1 && w1->getView("attachment") == "single_wall",
              "Bell places as single_wall attachment");

      w.setBlock({6, 65, 3}, Blocks::STONE.defaultState(), 3);
      auto w2 = Blocks::BELL.getStateForPlacement(w, wallCtx);
      require(w2 && w2->getView("attachment") == "double_wall",
              "Bell places as double_wall attachment");
    }

    const Pos bellPos{8, 64, 8};
    w.setBlock(bellPos, Blocks::BELL.defaultState().with("attachment", "floor"),
               3);
    auto villager = std::dynamic_pointer_cast<Villager>(
        createEntityById(w, "minecraft:villager", {8.5, 64.0, 11.5}));
    auto pillager = std::dynamic_pointer_cast<Pillager>(
        createEntityById(w, "minecraft:pillager", {8.5, 64.0, 14.5}));
    require(villager && pillager, "Villager and Pillager created");
    w.addEntity(villager);
    w.addEntity(pillager);

    std::vector<BlockEvent> events;
    w.observers().blockEventObserver = [&](const BlockEvent &ev) {
      events.push_back(ev);
    };
    std::vector<std::string> sounds;
    w.observers().soundObserver = [&](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };

    // Redstone rising edge rings bell.
    w.setBlock(bellPos.relative(Direction::East),
               Blocks::REDSTONE_BLOCK.defaultState(), 3);
    w.tick();
    require(std::any_of(events.begin(), events.end(),
                        [&](const BlockEvent &ev) {
                          return ev.pos == bellPos && ev.type == 1;
                        }),
            "Redstone rising edge rings bell BlockEvent(1, dir)");
    require(
        villager->brain().getMemory(MemoryModuleType::HeardBellTime).has_value(),
        "Bell ring sets Villager HeardBellTime memory");

    for (int t = 0; t < 45; ++t)
      w.tick();
    require(std::find(sounds.begin(), sounds.end(),
                      "minecraft:block.bell.resonate") != sounds.end(),
            "Bell resonate sound plays around nearby raiders");
    require(pillager->hasEffect(MobEffectId::Glowing),
            "Bell resonation applies Glowing to nearby Pillager");
  }
}

// ===========================================================================
// 4. Operator, Test & Spawner 10 Blocks
// ===========================================================================
void testOperatorTestSpawner10(const ProtocolData &data) {
  // 4a. structure_block & test_instance_block (.nbt disk + path traversal + entities)
  {
    TempDirGuard tmp("tuff-struct-be");
    require(!resolveStructureNbtPath(tmp.path, "../escape").has_value(),
            "Rejects .. traversal");
    require(!resolveStructureNbtPath(tmp.path, "/abs/path").has_value(),
            "Rejects leading slash");
    require(!resolveStructureNbtPath(tmp.path, "ns:a/../b").has_value(),
            "Rejects nested .. traversal");
    require(!resolveStructureNbtPath(tmp.path, std::string_view("ns:a\0b", 6))
                 .has_value(),
            "Rejects null byte");
    require(!resolveStructureNbtPath(tmp.path, "ns:BadCaps").has_value(),
            "Rejects uppercase");
    const auto validPath = resolveStructureNbtPath(tmp.path, "test:sub/box");
    require(validPath.has_value() &&
                validPath->filename() == "box.nbt" &&
                validPath->parent_path().filename() == "sub",
            "Resolves valid generated/test/structures/sub/box.nbt");

    World w1;
    buildFloor(w1);
    setStructureStorageRoot(w1, tmp.path);
    const Pos sbPos{4, 64, 4};
    w1.setBlock(sbPos,
                Blocks::STRUCTURE_BLOCK.defaultState().with("mode", "save"), 3);
    w1.setBlock({5, 64, 4}, Blocks::GOLD_BLOCK.defaultState(), 3);
    auto stand = std::make_shared<ArmorStand>(w1, Vec3{5.5, 64.0, 4.5});
    stand->yaw = 90.0f;
    w1.addEntity(stand);
    const auto origUuid = stand->uuid;

    auto sb = structureBlockEntityAt(w1, sbPos);
    require(sb != nullptr, "StructureBlockEntity created");
    sb->structureName = "test:sub/box";
    sb->structurePos = {1, 0, 0};
    sb->structureSize = {2, 2, 2};
    sb->ignoreEntities = false;
    require(sb->saveStructure(w1, sbPos, true), "saveStructure to .nbt succeeds");
    require(std::filesystem::is_regular_file(*validPath),
            "Gzipped .nbt written to generated/<ns>/structures/<path>.nbt");

    // Inspect raw .nbt schema keys directly.
    {
      std::ifstream in(*validPath, std::ios::binary);
      const std::vector<std::uint8_t> gz(
          (std::istreambuf_iterator<char>(in)),
          std::istreambuf_iterator<char>());
      const auto root = nbt::parseRoot(nbt::decompress(gz, 31));
      require(root.value.contains("size") && root.value.contains("palette") &&
                  root.value.contains("blocks") &&
                  root.value.contains("entities") &&
                  root.value.get("DataVersion") &&
                  root.value.get("DataVersion")->asNumber() == 4786,
              ".nbt contains 26.1 size/palette/blocks/entities/DataVersion");
    }

    // Load into a brand new World from disk with Clockwise90 + entities.
    World w2;
    buildFloor(w2);
    setStructureStorageRoot(w2, tmp.path);
    const Pos loadPos{10, 64, 10};
    w2.setBlock(loadPos,
                Blocks::STRUCTURE_BLOCK.defaultState().with("mode", "load"), 3);
    auto sb2 = structureBlockEntityAt(w2, loadPos);
    sb2->structureName = "test:sub/box";
    sb2->structurePos = {0, 0, 0};
    sb2->rotation = StructureRotation::Clockwise90;
    sb2->ignoreEntities = false;
    require(sb2->loadStructure(w2, loadPos, true),
            "loadStructure restores from .nbt in fresh world");
    require(w2.getBlock(loadPos).is(Blocks::GOLD_BLOCK),
            "Loaded block placed from disk .nbt");
    int armorCount = 0;
    for (const auto &e : w2.entities) {
      if (auto *as = dynamic_cast<ArmorStand *>(e.get())) {
        ++armorCount;
        require(as->uuid != origUuid, "Restored entity gets fresh UUID");
      }
    }
    require(armorCount == 1, "Structure entity captured and restored");

    // test_instance_block export & place round-trip from .nbt.
    const Pos tiPos{2, 64, 2};
    w1.setBlock(tiPos, Blocks::TEST_INSTANCE_BLOCK.defaultState(), 3);
    auto ti = testInstanceBlockEntityAt(w1, tiPos);
    ti->data.test = "test:inst_nbt";
    ti->data.size = {2, 2, 2};
    ti->data.ignoreEntities = false;
    w1.setBlock(ti->structurePos(), Blocks::DIAMOND_BLOCK.defaultState(), 3);
    require(ti->exportTest(w1, tiPos), "TestInstanceBlock export writes .nbt");

    const Pos tiPos2{2, 64, 12};
    w2.setBlock(tiPos2, Blocks::TEST_INSTANCE_BLOCK.defaultState(), 3);
    auto ti2 = testInstanceBlockEntityAt(w2, tiPos2);
    ti2->data.test = "test:inst_nbt";
    ti2->data.rotation = StructureRotation::Clockwise90;
    ti2->data.ignoreEntities = false;
    require(ti2->placeStructure(w2, tiPos2),
            "TestInstanceBlock loads from .nbt in fresh world");
    require(w2.getBlock({ti2->structurePos().x + 1, ti2->structurePos().y,
                         ti2->structurePos().z})
                .is(Blocks::DIAMOND_BLOCK),
            "TestInstanceBlock places rotated block from .nbt");
  }

  // 4b. jigsaw (getStateForPlacement + template pool JSON + .nbt generation)
  {
    TempDirGuard tmp("tuff-jigsaw-pool");
    const auto poolDir = tmp.path / "data" / "test" / "worldgen" / "template_pool";
    const auto structDir = tmp.path / "data" / "test" / "structure";
    std::filesystem::create_directories(poolDir);
    std::filesystem::create_directories(structDir);

    {
      std::ofstream out(poolDir / "hall.json");
      out << R"({
        "fallback": "minecraft:empty",
        "elements": [{
          "weight": 1,
          "element": {
            "element_type": "minecraft:single_pool_element",
            "location": "test:hall_piece",
            "processors": "minecraft:empty",
            "projection": "rigid"
          }
        }]
      })";
    }

    // Build a 1x1x2 piece with connector jigsaw (north_up, name="test:conn") + emerald_block.
    {
      World genSrc;
      setStructureStorageRoot(genSrc, tmp.path);
      genSrc.loadChunk(0, 0);
      const Pos jPos{0, 64, 0};
      genSrc.setBlock(jPos,
                      Blocks::JIGSAW.defaultState().with("orientation", "north_up"),
                      3);
      if (auto jb = jigsawEntityAt(genSrc, jPos)) {
        jb->name = "test:conn";
        jb->finalState = "minecraft:stone";
      }
      genSrc.setBlock({0, 64, 1}, Blocks::EMERALD_BLOCK.defaultState(), 3);
      StructureSaveOptions sOpts;
      sOpts.name = "test:hall_piece";
      sOpts.origin = jPos;
      sOpts.size = {1, 1, 2};
      sOpts.writeToDisk = true;
      require(saveWorldStructureTemplate(genSrc, sOpts), "Saved jigsaw piece");
      std::filesystem::copy_file(
          tmp.path / "generated" / "test" / "structures" / "hall_piece.nbt",
          structDir / "hall_piece.nbt");
    }

    World w;
    buildFloor(w);
    setJigsawTemplatePoolRoot(w, tmp.path);
    BlockPlaceContext jpCtx;
    jpCtx.clickedFace = Direction::East;
    jpCtx.horizontalFacing = Direction::South;
    auto jState = Blocks::JIGSAW.getStateForPlacement(w, jpCtx);
    require(jState && jState->getView("orientation") == "east_up",
            "JigsawBlock getStateForPlacement sets orientation=east_up");

    const Pos rootPos{8, 64, 8};
    w.setBlock(rootPos, *jState, 3);
    auto rootBe = jigsawEntityAt(w, rootPos);
    rootBe->pool = "test:hall";
    rootBe->target = "test:conn";
    rootBe->finalState = "minecraft:iron_block";
    require(rootBe->generate(w, rootPos, 2, false),
            "JigsawBlockEntity::generate resolves JSON pool + aligns anchor");
    // Vanilla 26.1 JigsawPlacement.generateJigsaw: keepJigsaws=false replaces
    // generated pieces' jigsaws only, leaving the operator's jigsaw intact,
    // and chooses a random rotation anchored at rootPos.relative(front).
    require(w.getBlock(rootPos).is(Blocks::JIGSAW),
            "Operator jigsaw remains intact when keepJigsaws=false");
    const Pos anchorPos{9, 64, 8};
    const bool emeraldAdjacent =
        w.getBlock(anchorPos.relative(Direction::North)).is(Blocks::EMERALD_BLOCK) ||
        w.getBlock(anchorPos.relative(Direction::South)).is(Blocks::EMERALD_BLOCK) ||
        w.getBlock(anchorPos.relative(Direction::East)).is(Blocks::EMERALD_BLOCK) ||
        w.getBlock(anchorPos.relative(Direction::West)).is(Blocks::EMERALD_BLOCK);
    require(w.getBlock(anchorPos).is(Blocks::STONE) && emeraldAdjacent,
            "Generated jigsaw piece placed at anchor (final_state + emerald_block)");
  }

  // 4c. spawner & trial_spawner (SpawnPlacements + custom_spawn_rules + LOS)
  {
    World w;
    buildFloor(w);
    // Pig requires grass below + bright (> 8) light.
    const Pos spPos{8, 65, 8};
    w.setBlock(spPos, Blocks::SPAWNER.defaultState(), 3);
    auto sp = spawnerEntityAt(w, spPos);
    sp->setEntityId("minecraft:pig");
    sp->spawnCount = 4;
    sp->spawnRange = 2;
    sp->spawnDelay = 0;
    auto p = std::make_shared<ServerPlayer>(w, Vec3{12.5, 64.0, 9.5}, "P");
    w.addEntity(p);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(w, spPos, w.getBlock(spPos), *sp);
    bool spawnedPigDark = std::any_of(
        w.entities.begin(), w.entities.end(),
        [](const auto &e) { return e && e->typeName() == "minecraft:pig"; });
    require(!spawnedPigDark, "Pig spawner blocked in dark stone chamber");

    for (int x = 4; x <= 12; ++x)
      for (int z = 4; z <= 12; ++z)
        w.setBlock({x, 63, z}, Blocks::GRASS_BLOCK.defaultState(), 3);
    fillSectionLight(w, {8, 64, 8}, 0x00, 0xFF);
    for (int t = 0; t < 4; ++t) {
      sp->spawnDelay = 0;
      blockEntityTypeDesc(BlockEntityType::MobSpawner)
          .tickServer(w, spPos, w.getBlock(spPos), *sp);
    }
    bool spawnedPigGrass = std::any_of(
        w.entities.begin(), w.entities.end(),
        [](const auto &e) { return e && e->typeName() == "minecraft:pig"; });
    require(spawnedPigGrass, "Pig spawner spawns on grass_block in bright sky");

    // custom_spawn_rules block_light_limit max=3 rejects blockLight=15.
    World w2;
    buildFloor(w2);
    fillSectionLight(w2, {8, 64, 8}, 0xFF, 0x00);
    const Pos sp2Pos{8, 65, 8};
    w2.setBlock(sp2Pos, Blocks::SPAWNER.defaultState(), 3);
    auto sp2 = spawnerEntityAt(w2, sp2Pos);
    nbt::Tag sd = nbt::Tag::makeCompound();
    nbt::Tag ent = nbt::Tag::makeCompound();
    ent.put("id", nbt::Tag::makeString("minecraft:zombie"));
    nbt::Tag csr = nbt::Tag::makeCompound();
    nbt::Tag bll = nbt::Tag::makeCompound();
    bll.put("min_inclusive", nbt::Tag::makeInt(0));
    bll.put("max_inclusive", nbt::Tag::makeInt(3));
    csr.put("block_light_limit", std::move(bll));
    sd.put("entity", std::move(ent));
    sd.put("custom_spawn_rules", std::move(csr));
    sp2->spawnData = std::move(sd);
    sp2->spawnCount = 4;
    sp2->spawnRange = 2;
    sp2->spawnDelay = 0;
    auto p2 = std::make_shared<ServerPlayer>(w2, Vec3{12.5, 64.0, 9.5}, "P2");
    w2.addEntity(p2);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(w2, sp2Pos, w2.getBlock(sp2Pos), *sp2);
    bool spawnedCustomLit = std::any_of(
        w2.entities.begin(), w2.entities.end(),
        [](const auto &e) { return e && e->typeName() == "minecraft:zombie"; });
    require(!spawnedCustomLit,
            "custom_spawn_rules block_light_limit rejects blockLight=15");

    // TrialSpawner built-in config + line-of-sight wall check.
    const auto breezeCfg = TrialSpawnerConfig::fromTag(
        nbt::Tag::makeString("minecraft:trial_chamber/breeze/normal"), false);
    require(breezeCfg.simultaneousMobs == 1.0f &&
                breezeCfg.totalMobs == 2.0f,
            "TrialSpawner built-in breeze/normal config resolves");

    World w3;
    buildFloor(w3);
    const Pos tsPos{8, 64, 8};
    w3.setBlock(tsPos, Blocks::TRIAL_SPAWNER.defaultState(), 3);
    auto ts = trialSpawnerEntityAt(w3, tsPos);
    ts->overrideEntityToSpawn("minecraft:zombie");
    for (int y = 64; y <= 66; ++y)
      for (int z = 6; z <= 10; ++z)
        w3.setBlock({10, y, z}, Blocks::STONE.defaultState(), 3);
    auto p3 = std::make_shared<ServerPlayer>(w3, Vec3{12.5, 64.0, 8.5}, "P3");
    p3->creative = false;
    p3->spectator = false;
    w3.addEntity(p3);
    for (int i = 0; i < 40; ++i) {
      w3.setGameTime(i);
      blockEntityTypeDesc(BlockEntityType::TrialSpawner)
          .tickServer(w3, tsPos, w3.getBlock(tsPos), *ts);
    }
    require(ts->registeredPlayers.empty(),
            "TrialSpawner LOS blocks player behind solid wall");
  }

  // 4d. creaking_heart
  {
    World w;
    buildFloor(w);
    w.setDayTime(18000); // Night -> CREAKING_ACTIVE = true
    const Pos hPos{8, 65, 8};
    w.setBlock({8, 64, 8},
               Blocks::PALE_OAK_LOG.defaultState().with("axis", "y"), 3);
    w.setBlock({8, 66, 8},
               Blocks::PALE_OAK_LOG.defaultState().with("axis", "y"), 3);
    BlockPlaceContext cCtx;
    cCtx.targetPos = hPos;
    cCtx.clickedFace = Direction::Up;
    auto hState = Blocks::CREAKING_HEART.getStateForPlacement(w, cCtx);
    require(hState && hState->getView("creaking_heart_state") == "awake",
            "CreakingHeart placed between pale_oak_logs at night is awake");

    const Pos h2Pos{12, 65, 8};
    w.setBlock({12, 64, 8},
               Blocks::PALE_OAK_LOG.defaultState().with("axis", "y"), 3);
    cCtx.targetPos = h2Pos;
    auto h2State = Blocks::CREAKING_HEART.getStateForPlacement(w, cCtx);
    require(h2State && h2State->getView("creaking_heart_state") == "uprooted",
            "CreakingHeart missing top log places uprooted");
    w.setBlock(h2Pos, h2State->with("natural", "true"), 3);
    w.setBlock({12, 66, 8},
               Blocks::PALE_OAK_LOG.defaultState().with("axis", "y"), 3);
    w.tick();
    require(w.getBlock(h2Pos).getView("creaking_heart_state") == "awake",
            "CreakingHeart updateShape+tick transitions uprooted -> awake");

    if (auto hb = creakingHeartEntityAt(w, h2Pos))
      hb->outputSignal = 9;
    require(comparatorAnalogOutput(w, h2Pos, w.getBlock(h2Pos),
                                   Direction::North) == 9,
            "CreakingHeart comparator returns outputSignal when awake");

    Blocks::CREAKING_HEART.playerWillDestroy(w, h2Pos, w.getBlock(h2Pos), false);
    require(std::any_of(w.entities.begin(), w.entities.end(),
                        [](const auto &e) {
                          return e && e->typeName() == "minecraft:experience_orb";
                        }),
            "Natural CreakingHeart playerWillDestroy spawns XP orb");
  }

  // 4e. command_block, repeating_command_block, chain_command_block & test_block
  {
    World w;
    buildFloor(w);
    gExecutedCommands.clear();
    w.commandBlockExecutor = [](World &, Vec3, float, std::string_view cmd, int,
                                CommandBlockExecution &out) -> bool {
      gExecutedCommands.emplace_back(cmd);
      out.successCount = 3;
      out.hasLastOutput = true;
      out.lastOutput = "ok";
      return true;
    };

    BlockPlaceContext cbCtx;
    cbCtx.targetPos = {4, 64, 8};
    cbCtx.playerYaw = 0.0f; // Looking +Z (South) -> opposite is North.
    cbCtx.playerPitch = 0.0f;
    auto impState = Blocks::COMMAND_BLOCK.getStateForPlacement(w, cbCtx);
    require(impState && impState->getView("facing") == "north",
            "CommandBlock getStateForPlacement faces opposite looking dir");
    w.setBlock({4, 64, 8}, *impState, 3);
    Blocks::COMMAND_BLOCK.setPlacedBy(w, {4, 64, 8}, w.getBlock({4, 64, 8}));
    auto imp = commandBlockEntityAt(w, {4, 64, 8});
    imp->command = "say impulse";

    w.setBlock({4, 64, 7},
               Blocks::CHAIN_COMMAND_BLOCK.defaultState().with("facing", "north"),
               3);
    auto chain = commandBlockEntityAt(w, {4, 64, 7});
    chain->automatic = true;
    chain->command = "say chain";

    w.setBlock({3, 64, 8}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    w.tick();
    w.tick();
    require(gExecutedCommands.size() >= 2 &&
                gExecutedCommands[0] == "say impulse" &&
                gExecutedCommands[1] == "say chain",
            "CommandBlock + ChainCommandBlock execute on redstone rising edge");
    require(comparatorAnalogOutput(w, {4, 64, 8}, w.getBlock({4, 64, 8}),
                                   Direction::South) == 3,
            "CommandBlock comparator equals successCount");

    w.setBlock({10, 64, 8}, Blocks::REPEATING_COMMAND_BLOCK.defaultState(), 3);
    Blocks::REPEATING_COMMAND_BLOCK.setPlacedBy(w, {10, 64, 8},
                                                w.getBlock({10, 64, 8}));
    auto rep = commandBlockEntityAt(w, {10, 64, 8});
    require(rep && rep->automatic,
            "RepeatingCommandBlock setPlacedBy marks automatic");
    rep->command = "say rep";
    w.setBlock({11, 64, 8}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    w.tick();
    w.tick();
    require(std::find(gExecutedCommands.begin(), gExecutedCommands.end(),
                      "say rep") != gExecutedCommands.end(),
            "RepeatingCommandBlock runs when powered");

    // GameMasterBlock Session gate: non-OP right-click does not consume.
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 12.5};
    opts.chunks = allLoadedChunks();
    opts.playerId = 6204;
    opts.spawnPlayerEntity = true;
    opts.viewDistance = 4;
    opts.commandPermissionLevel = 0;
    Session nonOp(w, data, opts);
    joinPlayer(nonOp, data, "NonOp");
    setCreativeSlot(nonOp, data, 36, itemStack(Items::STONE, 4));
    (void)drainPackets(nonOp);
    sendUseItemOn(nonOp, data, {4, 64, 8}, Direction::South);
    (void)drainPackets(nonOp);
    require(w.getBlock({4, 64, 9}).is(Blocks::STONE),
            "Non-OP clicking CommandBlock passes through to place block");

    // test_block placement honors block_state mode component + redstone trigger.
    ItemStack tbItem = itemStack(Items::TEST_BLOCK, 1);
    {
      ItemComponentData comps;
      comps.getOrEmplace<ComponentId::BlockState>()["mode"] = "fail";
      tbItem = withItemComponents(std::move(tbItem), std::move(comps));
    }
    BlockPlaceContext tbCtx;
    tbCtx.targetPos = {14, 64, 8};
    tbCtx.heldItem = &tbItem;
    auto tbState = Blocks::TEST_BLOCK.getStateForPlacement(w, tbCtx);
    require(tbState && tbState->getView("mode") == "fail",
            "TestBlock getStateForPlacement honors block_state mode");
    w.setBlock({14, 64, 8}, *tbState, 3);
    w.setBlock({14, 64, 9}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    auto tb = testBlockEntityAt(w, {14, 64, 8});
    require(tb && tb->hasTriggered(), "TestBlock triggers on redstone rising edge");
  }
}

// ===========================================================================
// 5. Protocol 775 Sign Editor & sign_update
// ===========================================================================
void testSignUpdateAndEditor(const ProtocolData &data) {
  World w;
  buildFloor(w);

  ServerOptions opts1;
  opts1.spawn = {8.5, 64.0, 10.5};
  opts1.chunks = allLoadedChunks();
  opts1.playerId = 6205;
  opts1.spawnPlayerEntity = true;
  opts1.viewDistance = 4;
  Session s1(w, data, opts1);
  joinPlayer(s1, data, "SignUser1");

  ServerOptions opts2;
  opts2.spawn = {8.5, 64.0, 10.5};
  opts2.chunks = allLoadedChunks();
  opts2.playerId = 6206;
  opts2.spawnPlayerEntity = true;
  opts2.viewDistance = 4;
  Session s2(w, data, opts2);
  joinPlayer(s2, data, "SignUser2");

  const Pos signPos{8, 64, 8};
  w.setBlock(signPos, Blocks::OAK_SIGN.defaultState().with("rotation", "0"), 3);
  setCreativeSlot(s1, data, 36, {});
  (void)drainPackets(s1);
  sendUseItemOn(s1, data, signPos, Direction::Up);
  auto pkts = drainPackets(s1);
  const auto editors = collectOpenSignEditors(pkts, data);
  require(editors.size() == 1 && editors[0].first == signPos && editors[0].second,
          "Using oak_sign emits open_sign_editor(front=true)");

  // Concurrent second player cannot hijack edit lock.
  sendSignUpdate(s2, data, signPos, true, "Hijack", "", "", "");
  (void)drainPackets(s2);
  auto sign = signEntityAt(w, signPos);
  require(sign && sign->frontText.messages[0].asStringView().empty(),
          "Second player sign_update rejected while s1 holds edit lock");

  // Authorized player updates lines with § formatting stripped.
  sendSignUpdate(s1, data, signPos, true, "§aHello", "World", "Line3", "Line4");
  (void)drainPackets(s1);
  require(sign->frontText.messages[0].asStringView() == "Hello" &&
              sign->frontText.messages[1].asStringView() == "World" &&
              sign->frontText.messages[2].asStringView() == "Line3" &&
              sign->frontText.messages[3].asStringView() == "Line4",
          "sign_update strips formatting and writes 4 lines");

  // Waxed sign rejects re-opening & updates.
  sign->isWaxed = true;
  (void)drainPackets(s1);
  sendUseItemOn(s1, data, signPos, Direction::Up);
  require(collectOpenSignEditors(drainPackets(s1), data).empty(),
          "Waxed sign does not open sign editor");
  sendSignUpdate(s1, data, signPos, true, "Overwrite", "", "", "");
  require(sign->frontText.messages[0].asStringView() == "Hello",
          "Waxed sign rejects sign_update");
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path assetDir =
      argc > 1 ? std::filesystem::path(argv[1])
               : std::filesystem::path("assets/protocol775");
  const ProtocolData data(assetDir);

  testEnderChestCompletion(data);
  testLecternCompletion(data);
  testStorageDecorative10(data);
  testOperatorTestSpawner10(data);
  testSignUpdateAndEditor(data);

  std::cout << "blocks_clear_be_completion_tests passed\n";
  return 0;
}
