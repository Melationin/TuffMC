#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("StationMenusStage2 test failed: " + msg);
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
  require(session.phase() == Phase::Play,
          "session reached Play phase (" + name + "): " + session.error());
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)drainPackets(session);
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

void sendContainerButtonClick(Session &session, const ProtocolData &data,
                              int cid, int buttonId) {
  Writer w;
  w.varInt(cid);
  w.varInt(buttonId);
  session.receive(frame(
      data.packet("play", "serverbound", "container_button_click"), w.data));
}

void sendContainerSlotStateChanged(Session &session, const ProtocolData &data,
                                   int slotId, int cid, bool newState) {
  Writer w;
  w.varInt(slotId);
  w.varInt(cid);
  w.bool_(newState);
  session.receive(frame(
      data.packet("play", "serverbound", "container_slot_state_changed"),
      w.data));
}

void sendContainerClose(Session &session, const ProtocolData &data, int cid) {
  Writer w;
  w.varInt(cid);
  session.receive(
      frame(data.packet("play", "serverbound", "container_close"), w.data));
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

struct DecodedContent {
  int containerId = 0;
  int stateId = 0;
  std::vector<ItemStack> slots;
  ItemStack carried;
};

std::optional<DecodedContent>
lastContainerContent(const std::vector<CapturedPacket> &pkts,
                     const ProtocolData &data, int expectedCid) {
  const int pktId = data.packet("play", "clientbound", "container_set_content");
  std::optional<DecodedContent> result;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const int cid = r.varInt();
    const int stateId = r.varInt();
    const int count = r.varInt();
    if (cid != expectedCid)
      continue;
    DecodedContent dc;
    dc.containerId = cid;
    dc.stateId = stateId;
    dc.slots.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
      dc.slots.push_back(readItemStack(r, data.registry));
    dc.carried = readItemStack(r, data.registry);
    require(r.empty(), "container_set_content fully consumed");
    result = std::move(dc);
  }
  return result;
}

std::optional<int> lastOpenScreenType(const std::vector<CapturedPacket> &pkts,
                                      const ProtocolData &data,
                                      int expectedCid) {
  const int pktId = data.packet("play", "clientbound", "open_screen");
  std::optional<int> result;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const int cid = r.varInt();
    const int menuType = r.varInt();
    if (cid == expectedCid)
      result = menuType;
  }
  return result;
}

std::map<int, int> collectContainerData(const std::vector<CapturedPacket> &pkts,
                                        const ProtocolData &data,
                                        int expectedCid) {
  const int pktId = data.packet("play", "clientbound", "container_set_data");
  std::map<int, int> props;
  for (const auto &p : pkts) {
    if (p.id != pktId)
      continue;
    Reader r(p.payload);
    const int cid = r.varInt();
    const int prop = r.i16();
    const int val = r.i16();
    require(r.empty(), "container_set_data fully consumed");
    if (cid == expectedCid)
      props[prop] = val;
  }
  return props;
}

std::vector<std::string>
extractBannerPatterns(const ItemStack &stack) {
  std::vector<std::string> out;
  if (stack.empty() || !stack.components)
    return out;
  auto it = stack.components->extraComponents.find("minecraft:banner_patterns");
  if (it == stack.components->extraComponents.end() || !it->second.isList())
    return out;
  for (const nbt::Tag &entry : it->second.asList()) {
    if (!entry.isCompound())
      continue;
    const auto pat = nbt_util::getString(entry, "pattern");
    const auto col = nbt_util::getString(entry, "color");
    if (pat && col)
      out.push_back(std::string(*pat) + "|" + std::string(*col));
  }
  return out;
}

int analogSignalOf(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  return state.block().getAnalogOutputSignal(world, pos, state,
                                             Direction::North);
}

void testBannerPatternsWireRoundTrip(const ProtocolData &data) {
  ItemComponentData comp;
  nbt::Tag list = nbt::Tag::makeList(10);
  nbt::Tag l0 = nbt_util::compoundTag();
  nbt_util::putTag(l0, "pattern", nbt_util::strTag("minecraft:creeper"));
  nbt_util::putTag(l0, "color", nbt_util::strTag("red"));
  nbt::Tag l1 = nbt_util::compoundTag();
  nbt_util::putTag(l1, "pattern", nbt_util::strTag("minecraft:border"));
  nbt_util::putTag(l1, "color", nbt_util::strTag("black"));
  list.asList().push_back(std::move(l0));
  list.asList().push_back(std::move(l1));
  comp.extraComponents["minecraft:banner_patterns"] = std::move(list);
  ItemStack banner =
      withItemComponents(itemStack(Items::WHITE_BANNER, 1), std::move(comp));

  Writer w;
  writeItemStack(w, data.registry, banner);
  Reader r(w.data);
  ItemStack decoded = readItemStack(r, data.registry);
  require(r.empty(), "banner wire decode consumed all bytes");
  require(decoded.is(Items::WHITE_BANNER) && decoded.count == 1,
          "decoded banner item/count");
  const auto patterns = extractBannerPatterns(decoded);
  require(patterns.size() == 2 && patterns[0] == "minecraft:creeper|red" &&
              patterns[1] == "minecraft:border|black",
          "banner_patterns wire round-trip preserved layers");
}

void testLoomMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  const Pos loomPos{4, 64, 4};
  world.setBlock(loomPos, Blocks::LOOM.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 6101;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "LoomTester");

  // Prepare inputs in hotbar: 2 banners, 8 red dye, 1 creeper banner pattern, 1 stick
  setCreativeSlot(session, data, 36, itemStack(Items::WHITE_BANNER, 2));
  setCreativeSlot(session, data, 37, itemStack(Items::RED_DYE, 8));
  setCreativeSlot(session, data, 38,
                  itemStack(Items::CREEPER_BANNER_PATTERN, 1));
  setCreativeSlot(session, data, 39, itemStack(Items::STICK, 1));
  (void)drainPackets(session);

  // Open loom -> MenuType::LOOM (18), 4+36 = 40 slots, prop 0 = -1
  sendUseItemOn(session, data, loomPos);
  const int cid = session.openContainerId();
  require(cid > 0, "loom opened");
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 18,
          "open_screen MenuType::LOOM (18)");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots.size() == 40, "loom has 40 slots");
  auto props = collectContainerData(pkts, data, cid);
  require(props.contains(0) && props[0] == -1,
          "loom initial selected pattern is -1");

  // Slot validation: stick cannot go into banner (0), dye (1), or pattern (2)
  sendContainerClick(session, data, cid, 34, 0, 0); // pick up stick from hotbar 3 (4+27+3=34)
  sendContainerClick(session, data, cid, 0, 0, 0);
  sendContainerClick(session, data, cid, 1, 0, 0);
  sendContainerClick(session, data, cid, 2, 0, 0);
  require(session.carriedItem().is(Items::STICK),
          "stick rejected from all loom input slots");
  sendContainerClick(session, data, cid, 34, 0, 0);
  (void)drainPackets(session);

  // Quick-move banner (slot 31) and red dye (slot 32) into loom
  sendContainerClick(session, data, cid, 31, 0, 1);
  sendContainerClick(session, data, cid, 32, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].is(Items::WHITE_BANNER) &&
              content->slots[0].count == 2,
          "banner moved to slot 0");
  require(content->slots[1].is(Items::RED_DYE) && content->slots[1].count == 8,
          "dye moved to slot 1");
  require(content->slots[3].empty(), "no pattern selected yet");

  // Select pattern 0 (square_bottom_left) via container_button_click (17)
  sounds.clear();
  sendContainerButtonClick(session, data, cid, 0);
  pkts = drainPackets(session);
  props = collectContainerData(pkts, data, cid);
  require(props.contains(0) && props[0] == 0,
          "button click updated selectedBannerPatternIndex to 0");
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[3].is(Items::WHITE_BANNER),
          "loom result populated");
  auto resPats = extractBannerPatterns(content->slots[3]);
  require(resPats.size() == 1 &&
              resPats[0] == "minecraft:square_bottom_left|red",
          "loom appended square_bottom_left|red and wire round-tripped");
  require(std::any_of(sounds.begin(), sounds.end(),
                      [](const SoundBroadcast &s) {
                        return s.soundId == "minecraft:ui.loom.select_pattern";
                      }),
          "ui.loom.select_pattern sound emitted");

  // Insert creeper_banner_pattern (hotbar slot 2 -> menu slot 33) -> auto-selects index 0 (creeper)
  sendContainerClick(session, data, cid, 33, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content &&
              content->slots[2].is(Items::CREEPER_BANNER_PATTERN),
          "pattern item placed in slot 2");
  resPats = extractBannerPatterns(content->slots[3]);
  require(resPats.size() == 1 && resPats[0] == "minecraft:creeper|red",
          "creeper pattern item auto-selected creeper pattern");

  // Take result (slot 3 -> pickup to carried, then put in hotbar slot 4 / menu slot 35)
  sounds.clear();
  sendContainerClick(session, data, cid, 3, 0, 0);
  pkts = drainPackets(session);
  require(session.carriedItem().is(Items::WHITE_BANNER) &&
              extractBannerPatterns(session.carriedItem()).size() == 1,
          "player received patterned banner");
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].count == 1 &&
              content->slots[1].count == 7 &&
              content->slots[2].is(Items::CREEPER_BANNER_PATTERN) &&
              content->slots[2].count == 1,
          "loom consumed 1 banner & 1 dye, did NOT consume pattern item");
  require(std::any_of(sounds.begin(), sounds.end(),
                      [](const SoundBroadcast &s) {
                        return s.soundId == "minecraft:ui.loom.take_result";
                      }),
          "ui.loom.take_result sound emitted");

  // Place carried patterned banner back in inventory, close, and test max 6 layers cap
  sendContainerClick(session, data, cid, 35, 0, 0);
  sendContainerClose(session, data, cid);
  require(session.openContainerId() == 0, "loom closed");
  require(session.inventory()[0].is(Items::WHITE_BANNER) &&
              session.inventory()[0].count == 1,
          "banner returned on close");
  require(session.inventory()[2].is(Items::CREEPER_BANNER_PATTERN),
          "pattern item returned on close");

  // Create a 6-layer banner and verify loom rejects adding a 7th layer
  ItemComponentData sixComp;
  nbt::Tag sixList = nbt::Tag::makeList(10);
  for (int i = 0; i < 6; ++i) {
    nbt::Tag layer = nbt_util::compoundTag();
    nbt_util::putTag(layer, "pattern", nbt_util::strTag("minecraft:border"));
    nbt_util::putTag(layer, "color", nbt_util::strTag("blue"));
    sixList.asList().push_back(std::move(layer));
  }
  sixComp.extraComponents["minecraft:banner_patterns"] = std::move(sixList);
  setCreativeSlot(
      session, data, 40,
      withItemComponents(itemStack(Items::WHITE_BANNER, 1), std::move(sixComp)));
  (void)drainPackets(session);
  sendUseItemOn(session, data, loomPos);
  const int cid2 = session.openContainerId();
  sendContainerClick(session, data, cid2, 35, 0, 1); // 6-layer banner
  sendContainerClick(session, data, cid2, 32, 0, 1); // dye
  sendContainerClick(session, data, cid2, 33, 0, 1); // creeper pattern
  sendContainerButtonClick(session, data, cid2, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  props = collectContainerData(pkts, data, cid2);
  require(content && content->slots[3].empty(),
          "loom blocks 7th layer on banner with 6 layers");
  require(props.contains(0) && props[0] == -1,
          "selected pattern reset to -1 at max 6 layers");
  sendContainerClose(session, data, cid2);
}

void testCartographyTableMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  const Pos tablePos{4, 64, 4};
  world.setBlock(tablePos, Blocks::CARTOGRAPHY_TABLE.defaultState(), 3);

  MapItemSavedData baseMap =
      MapItemSavedData::createFresh(0.0, 0.0, 0, true, false);
  baseMap.colors[0] = 42;
  const int mapId0 = world.allocateMapId(baseMap);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 6102;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "CartoTester");

  setCreativeSlot(session, data, 36,
                  withItemMapId(itemStack(Items::FILLED_MAP, 1), mapId0));
  setCreativeSlot(session, data, 37, itemStack(Items::PAPER, 5));
  setCreativeSlot(session, data, 38, itemStack(Items::MAP, 1));
  setCreativeSlot(session, data, 39, itemStack(Items::GLASS_PANE, 1));
  (void)drainPackets(session);

  // Open Cartography Table -> MenuType::CARTOGRAPHY_TABLE (23), 3+36 = 39 slots
  sendUseItemOn(session, data, tablePos);
  const int cid = session.openContainerId();
  require(cid > 0, "cartography table opened");
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 23,
          "open_screen MenuType::CARTOGRAPHY_TABLE (23)");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots.size() == 39,
          "cartography table has 39 slots");

  // 1. Zoom out: filled_map (slot 30) + paper (slot 31) -> 0 -> 1 -> 2 -> 3 -> 4, stops at 4
  sendContainerClick(session, data, cid, 30, 0, 1); // move map to slot 0
  sendContainerClick(session, data, cid, 31, 0, 1); // move paper to slot 1
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::FILLED_MAP) &&
              content->slots[2].components &&
              content->slots[2].components->extraComponents.contains(
                  "minecraft:map_post_processing") &&
              content->slots[2]
                      .components->extraComponents.at(
                          "minecraft:map_post_processing")
                      .asNumber() == 1,
          "zoom preview has map_post_processing=1 (SCALE)");

  // Take zoomed map 4 times (scale 0->1->2->3->4)
  int curMapId = mapId0;
  for (int expectedScale = 1; expectedScale <= 4; ++expectedScale) {
    world.tick();
    sounds.clear();
    sendContainerClick(session, data, cid, 2, 0, 0); // pickup result
    require(session.carriedItem().is(Items::FILLED_MAP) &&
                session.carriedItem().components &&
                session.carriedItem().components->mapId.has_value(),
            "zoomed map returned");
    const int newId = *session.carriedItem().components->mapId;
    require(newId != curMapId, "zoom allocated new map ID");
    require(!session.carriedItem().components->extraComponents.contains(
                "minecraft:map_post_processing"),
            "post processing tag cleared after craft");
    const MapItemSavedData *md = world.getMapData(newId);
    require(md && md->scale == expectedScale,
            "zoomed map scale incremented");
    require(std::any_of(sounds.begin(), sounds.end(),
                        [](const SoundBroadcast &s) {
                          return s.soundId ==
                                 "minecraft:ui.cartography_table.take_result";
                        }),
            "cartography take_result sound emitted");
    curMapId = newId;
    if (expectedScale < 4) {
      // Put zoomed map back into slot 0 for next zoom
      sendContainerClick(session, data, cid, 0, 0, 0);
    }
  }
  // Verify scale == 4 map + remaining paper produces empty result
  sendContainerClick(session, data, cid, 0, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].empty(),
          "map at scale 4 cannot zoom further");
  // Take remaining paper out of slot 1
  sendContainerClick(session, data, cid, 1, 0, 1);

  // 2. Clone map: filled_map (slot 0) + empty map (slot 32) -> count=2, same mapId
  sendContainerClick(session, data, cid, 32, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::FILLED_MAP) &&
              content->slots[2].count == 2 && content->slots[2].components &&
              content->slots[2].components->mapId == curMapId,
          "clone preview has count=2 and same map_id");
  sendContainerClick(session, data, cid, 2, 0, 0);
  require(session.carriedItem().is(Items::FILLED_MAP) &&
              session.carriedItem().count == 2 &&
              session.carriedItem().components->mapId == curMapId,
          "cloned 2 maps with same map_id");
  // Split 1 back into slot 0 (right-click) and stash the other in empty main inv slot 15
  sendContainerClick(session, data, cid, 0, 1, 0);
  sendContainerClick(session, data, cid, 15, 0, 0);

  // 3. Lock map: mark explored pixel on curMapId, then filled_map (slot 0) + glass_pane (slot 33)
  if (MapItemSavedData *curMd = world.getMapData(curMapId))
    curMd->colors[0] = 42;
  sendContainerClick(session, data, cid, 33, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::FILLED_MAP) &&
              content->slots[2].components &&
              content->slots[2]
                      .components->extraComponents.at(
                          "minecraft:map_post_processing")
                      .asNumber() == 0,
          "lock preview has map_post_processing=0 (LOCK)");
  sendContainerClick(session, data, cid, 2, 0, 0);
  require(session.carriedItem().is(Items::FILLED_MAP) &&
              session.carriedItem().components &&
              session.carriedItem().components->mapId.has_value(),
          "locked map obtained");
  const int lockedId = *session.carriedItem().components->mapId;
  const MapItemSavedData *lockedData = world.getMapData(lockedId);
  require(lockedData && lockedData->locked && lockedData->colors[0] == 42,
          "locked MapItemSavedData has locked=true and copied pixels");

  // Put a fresh scale=0 map (locked=true) + paper -> must produce empty result
  MapItemSavedData lockedScale0 = baseMap;
  lockedScale0.locked = true;
  const int lockedScale0Id = world.allocateMapId(lockedScale0);
  sendContainerClick(session, data, cid, 16, 0, 0); // drop carried into empty slot 16
  sendContainerClose(session, data, cid);
  setCreativeSlot(session, data, 36,
                  withItemMapId(itemStack(Items::FILLED_MAP, 1), lockedScale0Id));
  setCreativeSlot(session, data, 37, itemStack(Items::PAPER, 1));
  sendUseItemOn(session, data, tablePos);
  const int cid2 = session.openContainerId();
  sendContainerClick(session, data, cid2, 30, 0, 1);
  sendContainerClick(session, data, cid2, 31, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && content->slots[2].empty(),
          "locked map cannot zoom with paper");
  sendContainerClose(session, data, cid2);
}

void testCrafterMenuAndAutocraft(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<LevelEventBroadcast> levelEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };

  // Place Crafter facing East into a Chest at {6, 64, 4}
  const Pos crafterPos{5, 64, 4};
  const Pos chestPos{6, 64, 4};
  const Pos leverPos{4, 64, 4};
  world.setBlock(
      crafterPos,
      Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3);
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "false"),
                 3);

  auto crafter = crafterEntityAt(world, crafterPos);
  auto chest = chestEntityAt(world, chestPos);
  require(crafter != nullptr && chest != nullptr,
          "crafter and chest block entities created");

  ServerOptions opts;
  opts.spawn = {5.5, 64.0, 6.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 6103;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "CrafterTester");

  setCreativeSlot(session, data, 36, itemStack(Items::IRON_INGOT, 4));
  (void)drainPackets(session);

  // Open Crafter -> MenuType::CRAFTER_3x3 (7), 46 slots, data props 0..9
  sendUseItemOn(session, data, crafterPos);
  const int cid = session.openContainerId();
  require(cid > 0, "crafter opened");
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 7,
          "open_screen MenuType::CRAFTER_3x3 (7)");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots.size() == 46, "crafter has 46 slots");
  auto props = collectContainerData(pkts, data, cid);
  for (int i = 0; i < 10; ++i)
    require(props.contains(i) && props[i] == 0, "crafter data slot init 0");

  // Toggle empty slots 4..8 disabled via container_slot_state_changed (packet 20)
  for (int s = 4; s <= 8; ++s)
    sendContainerSlotStateChanged(session, data, s, cid, false);
  pkts = drainPackets(session);
  props = collectContainerData(pkts, data, cid);
  for (int s = 4; s <= 8; ++s) {
    require(crafter->isSlotDisabled(s), "slot disabled on CrafterBlockEntity");
    require(props.contains(s) && props[s] == 1,
            "container_set_data synced disabled state 1");
  }
  require(analogSignalOf(world, crafterPos) == 5,
          "comparator analog signal reflects 5 disabled slots");

  // Re-enable slot 4 -> signal drops to 4, then disable slot 2
  sendContainerSlotStateChanged(session, data, 4, cid, true);
  require(!crafter->isSlotDisabled(4), "slot 4 re-enabled");
  require(analogSignalOf(world, crafterPos) == 4,
          "comparator analog signal drops to 4");
  sendContainerSlotStateChanged(session, data, 2, cid, false);
  require(analogSignalOf(world, crafterPos) == 5,
          "comparator analog signal is 5");

  // Place 1 iron ingot in slot 0 and 1 in slot 1 (Wait: iron nugget? No, 1 iron ingot in slot 0 -> 9 nuggets! Wait: 3 iron ingots -> bucket? No, iron trapdoor is 2x2!)
  // Let's use 2 iron ingots in slots 0,1 -> heavy weighted pressure plate!
  // Hotbar slot 0 is menu slot 36 in CrafterMenu (0..8 crafter, 9..35 main, 36..44 hotbar, 45 result).
  sendContainerClick(session, data, cid, 36, 0, 0); // pick up 4 ingots
  sendContainerClick(session, data, cid, 0, 1, 0);  // right-click 1 into slot 0
  sendContainerClick(session, data, cid, 1, 1, 0);  // right-click 1 into slot 1
  // Trying to place into disabled slot 2 via click is blocked by CrafterSlot::mayPlace;
  // CrafterBlockEntity::setItem on a disabled slot re-enables it.
  sendContainerClick(session, data, cid, 2, 1, 0);
  require(crafter->getItem(2).empty(),
          "CrafterSlot::mayPlace prevents placing into disabled slot 2");
  sendContainerClick(session, data, cid, 36, 0, 0); // return remaining 2 ingots

  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content &&
              content->slots[45].is(Items::HEAVY_WEIGHTED_PRESSURE_PLATE),
          "preview result slot 45 shows heavy_weighted_pressure_plate");
  require(analogSignalOf(world, crafterPos) == 7,
          "comparator signal = 2 occupied + 5 disabled = 7");

  // Attempting to disable non-empty slot 0 must be ignored
  sendContainerSlotStateChanged(session, data, 0, cid, false);
  require(!crafter->isSlotDisabled(0), "non-empty slot 0 cannot be disabled");

  // Attempting to pick up / quick-move / swap / throw slot 45 (NonInteractiveResultSlot) must do nothing
  sendContainerClick(session, data, cid, 45, 0, 0);
  require(session.carriedItem().empty(), "slot 45 rejects pickup");
  sendContainerClick(session, data, cid, 45, 0, 1);
  sendContainerClick(session, data, cid, 45, 1, 2);
  sendContainerClick(session, data, cid, 45, 0, 4);
  require(!crafter->getItem(0).empty() && !crafter->getItem(1).empty() &&
              chest->isEmpty(),
          "non-interactive result slot 45 did not craft or move items");
  sendContainerClose(session, data, cid);

  // Trigger Crafter via Lever rising edge -> 4 ticks -> autocrafts into facing Chest!
  // Switch lever powered via player useWithoutItem (or world setBlock + neighborChanged)
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "true"),
                 3);
  require(world.getBlock(crafterPos).getView("triggered") == "true",
          "crafter triggered=true on rising edge");
  for (int t = 0; t < 4; ++t)
    world.tick();
  require(world.getBlock(crafterPos).getView("crafting") == "true",
          "crafter crafting=true after 4-tick craft");
  require(chest->getItem(0).is(Items::HEAVY_WEIGHTED_PRESSURE_PLATE) &&
              chest->getItem(0).count == 1,
          "crafted heavy_weighted_pressure_plate inserted into facing chest");
  require(crafter->getItem(0).empty() && crafter->getItem(1).empty(),
          "crafter consumed inputs");
  for (int t = 0; t < 6; ++t)
    world.tick();
  require(world.getBlock(crafterPos).getView("crafting") == "false",
          "crafter crafting cleared to false after 6 ticks");

  // Turn lever off -> clears triggered
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "false"),
                 3);
  require(world.getBlock(crafterPos).getView("triggered") == "false",
          "crafter triggered=false on falling edge");

  // Re-test dispensing into open air + container remainders (Cake recipe: 3 milk_bucket + 2 sugar + 1 egg + 3 wheat)
  world.setBlock(chestPos, Blocks::AIR.defaultState(), 3);
  for (int i = 0; i < 9; ++i) {
    crafter->setSlotDisabled(i, false);
    crafter->setItem(i, {});
  }
  crafter->setItem(0, itemStack(Items::MILK_BUCKET, 1));
  crafter->setItem(1, itemStack(Items::MILK_BUCKET, 1));
  crafter->setItem(2, itemStack(Items::MILK_BUCKET, 1));
  crafter->setItem(3, itemStack(Items::SUGAR, 1));
  crafter->setItem(4, itemStack(Items::EGG, 1));
  crafter->setItem(5, itemStack(Items::SUGAR, 1));
  crafter->setItem(6, itemStack(Items::WHEAT, 1));
  crafter->setItem(7, itemStack(Items::WHEAT, 1));
  crafter->setItem(8, itemStack(Items::WHEAT, 1));
  crafter->setChanged(world);

  levelEvents.clear();
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "true"),
                 3);
  for (int t = 0; t < 4; ++t)
    world.tick();

  int cakesSpawned = 0;
  int bucketsSpawned = 0;
  for (const auto &entPtr : world.entities) {
    if (!entPtr || !entPtr->isItemEntity() || entPtr->isRemoved())
      continue;
    const auto &ie = static_cast<const ItemEntity &>(*entPtr);
    if (ie.item.is(Items::CAKE))
      cakesSpawned += ie.item.count;
    else if (ie.item.is(Items::BUCKET))
      bucketsSpawned += ie.item.count;
  }
  require(cakesSpawned == 1 && bucketsSpawned == 3,
          "cake + 3 empty bucket remainders dispensed out front face");
  require(std::any_of(levelEvents.begin(), levelEvents.end(),
                      [](const LevelEventBroadcast &ev) {
                        return ev.type == LevelEvents::SOUND_CRAFTER_CRAFT;
                      }),
          "SOUND_CRAFTER_CRAFT (1049) emitted");

  // Trigger with empty grid (no recipe) -> SOUND_CRAFTER_FAIL (1050)
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "false"),
                 3);
  levelEvents.clear();
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "east")
                     .with("powered", "true"),
                 3);
  for (int t = 0; t < 4; ++t)
    world.tick();
  require(std::any_of(levelEvents.begin(), levelEvents.end(),
                      [](const LevelEventBroadcast &ev) {
                        return ev.type == LevelEvents::SOUND_CRAFTER_FAIL;
                      }),
          "SOUND_CRAFTER_FAIL (1050) emitted when no recipe matches");

  // Test CrafterBlockEntity::setItem re-enables disabled slot + hopper round-robin canPlaceItem
  crafter->setSlotDisabled(3, true);
  require(crafter->isSlotDisabled(3), "slot 3 disabled");
  crafter->setItem(3, itemStack(Items::STONE, 1));
  require(!crafter->isSlotDisabled(3),
          "CrafterBlockEntity::setItem re-enabled disabled slot 3");
  // Empty slots 0..2 enabled, slot 3 has 1 stone: canPlaceItem(3, stone) must be false (smallerStackExist at 4..8)
  require(!crafter->canPlaceItem(3, itemStack(Items::STONE, 1)),
          "CrafterBlockEntity::canPlaceItem distributes round-robin");
  require(crafter->canPlaceItem(0, itemStack(Items::STONE, 1)),
          "CrafterBlockEntity::canPlaceItem allows empty enabled slot 0");

  // Test CrafterBlockEntity NBT round-trip (Items, disabled_slots, crafting_ticks_remaining, triggered)
  crafter->setItem(3, {});
  crafter->setSlotDisabled(3, true);
  crafter->setSlotDisabled(7, true);
  crafter->craftingTicksRemaining = 5;
  crafter->triggered = true;
  crafter->setItem(0, itemStack(Items::DIAMOND, 2));
  const nbt::Tag saved = saveBlockEntityWithId(*crafter);
  require(saved.get("crafting_ticks_remaining") &&
              saved.get("crafting_ticks_remaining")->asNumber() == 5,
          "saved crafting_ticks_remaining");
  require(saved.get("triggered") && saved.get("triggered")->asNumber() == 1,
          "saved triggered");
  require(saved.get("disabled_slots") &&
              saved.get("disabled_slots")->isIntArray() &&
              saved.get("disabled_slots")->asInts() ==
                  (std::vector<std::int32_t>{3, 7}),
          "saved disabled_slots int array");
  auto reloaded = blockEntityCast<CrafterBlockEntity>(
      loadBlockEntityFromNbt(saved, world.getBlock(crafterPos)));
  require(reloaded != nullptr, "reloaded CrafterBlockEntity");
  require(reloaded->craftingTicksRemaining == 5 && reloaded->triggered &&
              reloaded->isSlotDisabled(3) && reloaded->isSlotDisabled(7) &&
              !reloaded->isSlotDisabled(0) &&
              reloaded->getItem(0).is(Items::DIAMOND) &&
              reloaded->getItem(0).count == 2,
          "CrafterBlockEntity NBT round-trip preserved all fields");
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path protocolDir = "assets/protocol775";
  if (argc > 1)
    protocolDir = argv[1];
  const ProtocolData data(protocolDir);

  testBannerPatternsWireRoundTrip(data);
  testLoomMenu(data);
  testCartographyTableMenu(data);
  testCrafterMenuAndAutocraft(data);
  return 0;
}
