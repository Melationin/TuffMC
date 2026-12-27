#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/level_effects.hpp"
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
    throw std::runtime_error("StationMenusStage1 test failed: " + msg);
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

std::vector<CapturedPacket> joinPlayer(Session &session, const ProtocolData &data,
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
  if (session.phase() != Phase::Play) {
    throw std::runtime_error("StationMenusStage1 test failed: session reached Play phase (" +
                             name + "): " + session.error());
  }
  auto joinPkts = drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  auto ackPkts = drainPackets(session);
  joinPkts.insert(joinPkts.end(), ackPkts.begin(), ackPkts.end());
  return joinPkts;
}

void movePlayer(Session &session, const ProtocolData &data, Vec3 pos) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.u8(1);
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

void sendContainerButtonClick(Session &session, const ProtocolData &data,
                              int cid, int buttonId) {
  Writer w;
  w.varInt(cid);
  w.varInt(buttonId);
  session.receive(frame(
      data.packet("play", "serverbound", "container_button_click"), w.data));
}

void sendContainerClose(Session &session, const ProtocolData &data, int cid) {
  Writer w;
  w.varInt(cid);
  session.receive(
      frame(data.packet("play", "serverbound", "container_close"), w.data));
}

void sendRenameItem(Session &session, const ProtocolData &data,
                    std::string_view name) {
  Writer w;
  w.string(name);
  session.receive(
      frame(data.packet("play", "serverbound", "rename_item"), w.data));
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

void buildFloor(World &world, int minCx = -1, int maxCx = 3, int minCz = -1,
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

std::vector<std::pair<int, int>> allLoadedChunks(int minCx = -1, int maxCx = 3,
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

bool containsCloseContainer(const std::vector<CapturedPacket> &pkts,
                            const ProtocolData &data, int expectedCid) {
  const int pktId = data.packet("play", "clientbound", "container_close");
  for (const auto &p : pkts) {
    if (p.id == pktId) {
      Reader r(p.payload);
      if (r.varInt() == expectedCid && r.empty())
        return true;
    }
  }
  return false;
}

ItemStack makeEnchantedBook(std::initializer_list<std::pair<std::string, int>> enchs,
                            std::optional<int> repairCost = std::nullopt) {
  ItemComponentData comp;
  for (const auto &[id, lvl] : enchs)
    comp.getOrEmplace<ComponentId::StoredEnchantments>()[id] = lvl;
  if (repairCost) comp.set<ComponentId::RepairCost>(*repairCost);
  return withItemComponents(itemStack(Items::ENCHANTED_BOOK, 1), std::move(comp));
}

void testAnvilMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<LevelEventBroadcast> levelEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };

  const Pos anvilPos{4, 64, 4};
  world.setBlock(anvilPos,
                 Blocks::ANVIL.defaultState().with("facing", "north"), 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5101;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "AnvilTester");

  session.setGameMode(0);
  session.playerEntity()->experienceLevel = 20;

  // 1. Open anvil -> open_screen MenuType::ANVIL (8), 3+36 slots, prop 0 = 0
  sendUseItemOn(session, data, anvilPos);
  const int cid = session.openContainerId();
  require(cid > 0, "anvil menu opened");
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 8,
          "anvil open_screen type == 8");
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots.size() == 39, "anvil has 3 + 36 slots");
  require(collectContainerData(pkts, data, cid)[0] == 0,
          "anvil initial cost == 0");

  // 2. Rename-only + text sanitization (§ stripped, >50 rejected)
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::DIAMOND_SWORD, 1));
  setCreativeSlot(session, data, 37, itemStack(Items::IRON_INGOT, 4));
  setCreativeSlot(session, data, 38,
                  withItemDamage(itemStack(Items::IRON_PICKAXE, 1), 200));
  session.setGameMode(0);
  (void)drainPackets(session);

  // Move diamond_sword from hotbar slot 0 (menu slot 30) to anvil slot 0
  sendContainerClick(session, data, cid, 30, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  (void)drainPackets(session);

  // Over-50 char rename ignored
  sendRenameItem(session, data, std::string(51, 'A'));
  pkts = drainPackets(session);
  require(!lastContainerContent(pkts, data, cid).has_value(),
          "over-50 char rename ignored");

  // Rename with § formatting character stripped
  sendRenameItem(session, data, "\xC2\xA7" "6Excalibur");
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::DIAMOND_SWORD),
          "renamed sword in result slot");
  require(content->slots[2].components &&
              content->slots[2].components->customNamePlain() == "6Excalibur",
          "section sign stripped from customName");
  require(!content->slots[2].components->has(ComponentId::RepairCost),
          "rename-only does not bump repairCost");
  require(collectContainerData(pkts, data, cid)[0] == 1,
          "rename-only cost == 1");

  // Take renamed sword -> XP deducted 20 -> 19, slot 0 cleared
  levelEvents.clear();
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 30, 0, 0);
  pkts = drainPackets(session);
  require(session.playerEntity()->experienceLevel == 19,
          "rename deducted 1 XP level");
  require(session.inventory()[0].components &&
              session.inventory()[0].components->customNamePlain() == "6Excalibur",
          "renamed sword placed in inventory");
  require(!levelEvents.empty() &&
              (levelEvents.back().type == LevelEvents::SOUND_ANVIL_USED ||
               levelEvents.back().type == LevelEvents::SOUND_ANVIL_BROKEN),
          "anvil levelEvent emitted");

  // Clear rename on custom-named sword (send "")
  if (!isAnvilBlock(world.getBlock(anvilPos)))
    world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  sendContainerClick(session, data, cid, 30, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  sendRenameItem(session, data, "");
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::DIAMOND_SWORD),
          "clear-rename result present");
  require(!content->slots[2].components ||
              !content->slots[2].components->has(ComponentId::CustomName),
          "empty rename clears customName");
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 30, 0, 0);
  require(session.playerEntity()->experienceLevel == 18,
          "clear-rename deducted 1 XP level");

  // 3. Unit material repair: iron_pickaxe (200/250 dmg) + 4 iron_ingot -> 250/4=62 per ingot -> 4 ingots needed? Wait 200 -> 138 -> 76 -> 14 -> 0 (4 ingots!)
  if (!isAnvilBlock(world.getBlock(anvilPos)))
    world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  sendContainerClick(session, data, cid, 32, 0, 0); // pickaxe
  sendContainerClick(session, data, cid, 0, 0, 0);
  sendContainerClick(session, data, cid, 31, 0, 0); // 4 ingots
  sendContainerClick(session, data, cid, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::IRON_PICKAXE) &&
              content->slots[2].damageValue() == 0,
          "4 iron ingots fully repair 200 damage pickaxe");
  require(collectContainerData(pkts, data, cid)[0] == 4,
          "unit repair cost == 4");
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 32, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[1].empty(),
          "all 4 repair ingots consumed");
  require(session.playerEntity()->experienceLevel == 14,
          "unit repair deducted 4 XP levels");

  // 4. Item + EnchantedBook combine + Prior work penalty + Incompatible penalty
  if (!isAnvilBlock(world.getBlock(anvilPos)))
    world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  session.setGameMode(1);
  ItemStack sharpSword = withItemEnchantment(
      itemStack(Items::DIAMOND_SWORD, 1), "minecraft:sharpness", 3);
  ItemStack bookSharp3 = makeEnchantedBook({{"minecraft:sharpness", 3}});
  ItemStack bookSmiteOnly = makeEnchantedBook({{"minecraft:smite", 5}});
  ItemStack bookUnbreakSmite = makeEnchantedBook(
      {{"minecraft:unbreaking", 1}, {"minecraft:smite", 2}}, 3);
  setCreativeSlot(session, data, 39, sharpSword);      // hotbar 3 -> menu 33
  setCreativeSlot(session, data, 40, bookSharp3);      // hotbar 4 -> menu 34
  setCreativeSlot(session, data, 41, bookSmiteOnly);   // hotbar 5 -> menu 35
  setCreativeSlot(session, data, 42, bookUnbreakSmite);// hotbar 6 -> menu 36
  session.setGameMode(0);
  session.playerEntity()->experienceLevel = 30;
  (void)drainPackets(session);

  // Put sharp3 sword in slot 0 and smite5 book in slot 1 -> incompatible, empty result
  sendContainerClick(session, data, cid, 33, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  sendContainerClick(session, data, cid, 35, 0, 0);
  sendContainerClick(session, data, cid, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].empty(),
          "purely incompatible book yields empty result");

  // Replace slot 1 with sharp3 book -> Sharpness IV (fee 1*4=4), repairCost=1
  sendContainerClick(session, data, cid, 34, 0, 0);
  sendContainerClick(session, data, cid, 1, 0, 0);
  sendContainerClick(session, data, cid, 35, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::DIAMOND_SWORD) &&
              content->slots[2].enchantmentLevel("minecraft:sharpness") == 4,
          "sharpness 3 + sharpness 3 merges to sharpness 4");
  require(content->slots[2].components &&
              content->slots[2].components->get<ComponentId::RepairCost>() && *content->slots[2].components->get<ComponentId::RepairCost>() == 1,
          "result repairCost updated to 1");
  require(collectContainerData(pkts, data, cid)[0] == 4,
          "book merge cost == 4");

  // Take Sharpness IV sword (repairCost=1) and combine with bookUnbreakSmite (repairCost=3)
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0); // put back in slot 0
  sendContainerClick(session, data, cid, 36, 0, 0);
  sendContainerClick(session, data, cid, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  // tax = 1 + 3 = 4; unbreaking 1 from book: fee=max(1, 2/2)=1 * 1 = 1; smite incompatible +1 => total 6
  // new repairCost = max(1, 3)*2 + 1 = 7
  require(content && content->slots[2].is(Items::DIAMOND_SWORD) &&
              content->slots[2].enchantmentLevel("minecraft:unbreaking") == 1 &&
              content->slots[2].enchantmentLevel("minecraft:smite") == 0,
          "compatible unbreaking added while incompatible smite rejected");
  require(content->slots[2].components &&
              content->slots[2].components->get<ComponentId::RepairCost>() && *content->slots[2].components->get<ComponentId::RepairCost>() == 7,
          "prior work penalty updated to max(1,3)*2+1 = 7");
  require(collectContainerData(pkts, data, cid)[0] == 6,
          "combined tax + unbreaking + incompatible penalty == 6");

  // 5. >= 40 Too Expensive in survival vs allowed in creative; insufficient XP blocks pickup
  sendContainerClose(session, data, cid);
  (void)drainPackets(session);

  ItemComponentData expComp;
  expComp.set<ComponentId::RepairCost>(39);
  expComp.getOrEmplace<ComponentId::Enchantments>()["minecraft:sharpness"] = 1;
  ItemStack expensiveSword =
      withItemComponents(itemStack(Items::DIAMOND_SWORD, 1), expComp);
  session.setGameMode(1);
  setCreativeSlot(session, data, 43, expensiveSword); // hotbar 7 -> menu 37
  setCreativeSlot(session, data, 40, bookSharp3);     // hotbar 4 -> menu 34
  session.setGameMode(0);
  session.playerEntity()->experienceLevel = 2;

  if (!isAnvilBlock(world.getBlock(anvilPos)))
    world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  sendUseItemOn(session, data, anvilPos);
  const int cid2 = session.openContainerId();
  sendContainerClick(session, data, cid2, 37, 0, 0);
  sendContainerClick(session, data, cid2, 0, 0, 0);
  sendContainerClick(session, data, cid2, 34, 0, 0); // sharp3 book (from earlier)
  sendContainerClick(session, data, cid2, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && content->slots[2].empty() &&
              collectContainerData(pkts, data, cid2)[0] >= 40,
          "cost >= 40 yields empty result in survival");

  // Rename-only on repairCost=39 sword caps at 39 and succeeds in survival!
  sendContainerClick(session, data, cid2, 1, 0, 0);
  sendContainerClick(session, data, cid2, 34, 0, 0); // remove book
  sendRenameItem(session, data, "Cap39");
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && !content->slots[2].empty() &&
              collectContainerData(pkts, data, cid2)[0] == 39,
          "rename-only caps cost at 39 in survival");
  // Level 2 < 39 -> cannot take!
  sendContainerClick(session, data, cid2, 2, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && content->carried.empty() && !content->slots[2].empty(),
          "insufficient XP level blocks pickup");

  // In creative, cost >= 40 succeeds and takes without XP
  session.setGameMode(1);
  sendContainerClick(session, data, cid2, 34, 0, 0);
  sendContainerClick(session, data, cid2, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && !content->slots[2].empty(),
          "creative allows cost >= 40");
  sendContainerClick(session, data, cid2, 2, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid2);
  require(content && content->carried.is(Items::DIAMOND_SWORD),
          "creative takes >=40 result");
  sendContainerClose(session, data, cid2);
  (void)drainPackets(session);

  // 6. Anvil chipping (survival 12% per take): 150 renames guaranteed to break anvil
  session.setGameMode(0);
  session.playerEntity()->experienceLevel = 500;
  world.setBlock(anvilPos, Blocks::ANVIL.defaultState().with("facing", "east"),
                 3);
  bool sawChipped = false;
  bool sawDamaged = false;
  bool sawBroken = false;
  for (int i = 0; i < 150; ++i) {
    if (!isAnvilBlock(world.getBlock(anvilPos)))
      break;
    session.setGameMode(1);
    setCreativeSlot(session, data, 36, itemStack(Items::IRON_SWORD, 1));
    session.setGameMode(0);
    sendUseItemOn(session, data, anvilPos);
    const int loopCid = session.openContainerId();
    sendContainerClick(session, data, loopCid, 30, 0, 0);
    sendContainerClick(session, data, loopCid, 0, 0, 0);
    sendRenameItem(session, data, "ChipTest");
    levelEvents.clear();
    sendContainerClick(session, data, loopCid, 2, 0, 0);
    sendContainerClick(session, data, loopCid, 30, 0, 0);
    sendContainerClose(session, data, loopCid);
    (void)drainPackets(session);
    const BlockState st = world.getBlock(anvilPos);
    if (st.is(Blocks::CHIPPED_ANVIL)) {
      sawChipped = true;
      require(st.getView("facing") == "east", "chipped anvil keeps facing");
    } else if (st.is(Blocks::DAMAGED_ANVIL)) {
      sawDamaged = true;
      require(st.getView("facing") == "east", "damaged anvil keeps facing");
    } else if (st.isAir()) {
      sawBroken = true;
      require(!levelEvents.empty() &&
                  levelEvents.back().type == LevelEvents::SOUND_ANVIL_BROKEN,
              "anvil break emitted SOUND_ANVIL_BROKEN");
      break;
    }
  }
  require(sawChipped && sawDamaged && sawBroken,
          "survival anvil chipped -> damaged -> broken");
}

void testGrindstoneMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<LevelEventBroadcast> levelEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };

  const Pos gsPos{6, 64, 4};
  world.setBlock(gsPos, Blocks::GRINDSTONE.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {6.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5201;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "GrindTester");

  // 1. Disenchant sword with Sharpness 3 + Unbreaking 2 + Vanishing Curse + repairCost=7
  ItemComponentData swordComp;
  auto &se = swordComp.getOrEmplace<ComponentId::Enchantments>();
  se["minecraft:sharpness"] = 3;
  se["minecraft:unbreaking"] = 2;
  se["minecraft:vanishing_curse"] = 1;
  swordComp.set<ComponentId::RepairCost>(7);
  ItemStack cursedSword =
      withItemComponents(itemStack(Items::DIAMOND_SWORD, 1), swordComp);

  session.setGameMode(1);
  setCreativeSlot(session, data, 36, cursedSword);
  setCreativeSlot(session, data, 37,
                  withItemDamage(itemStack(Items::IRON_PICKAXE, 1), 200));
  setCreativeSlot(session, data, 38,
                  withItemDamage(itemStack(Items::IRON_PICKAXE, 1), 200));
  setCreativeSlot(session, data, 39,
                  makeEnchantedBook({{"minecraft:efficiency", 4}}));
  setCreativeSlot(session, data, 40, itemStack(Items::COBBLESTONE, 1));
  session.setGameMode(0);

  sendUseItemOn(session, data, gsPos);
  const int cid = session.openContainerId();
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 15,
          "grindstone open_screen type == 15");

  // Cobblestone rejected by grindstone input slot 0
  sendContainerClick(session, data, cid, 34, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty() &&
              !content->carried.empty(),
          "grindstone rejects plain cobblestone");
  sendContainerClick(session, data, cid, 34, 0, 0); // return cobble

  // Put cursedSword in slot 0
  sendContainerClick(session, data, cid, 30, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::DIAMOND_SWORD) &&
              content->slots[2].enchantmentLevel("minecraft:sharpness") == 0 &&
              content->slots[2].enchantmentLevel("minecraft:unbreaking") == 0 &&
              content->slots[2].enchantmentLevel("minecraft:vanishing_curse") == 1 &&
              content->slots[2].components->get<ComponentId::RepairCost>() && *content->slots[2].components->get<ComponentId::RepairCost>() == 1,
          "grindstone strips non-curses, preserves curse, sets repairCost=1");

  levelEvents.clear();
  const std::size_t beforeEntities = world.entities.size();
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 30, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty() && content->slots[2].empty(),
          "grindstone take clears input and result");
  require(!levelEvents.empty() &&
              levelEvents.back().type == LevelEvents::SOUND_GRINDSTONE_USED,
          "grindstone emitted SOUND_GRINDSTONE_USED");
  int orbXp = 0;
  for (std::size_t i = beforeEntities; i < world.entities.size(); ++i) {
    if (auto *orb = dynamic_cast<const ExperienceOrb *>(world.entities[i].get()))
      orbXp += orb->xpValue * orb->count;
  }
  // minCost(sharpness 3)=23 + minCost(unbreaking 2)=13 => 36 => [18, 35]
  require(orbXp >= 18 && orbXp <= 35,
          "grindstone spawned disenchantment XP orbs in expected range");

  // 2. Two-item durability combine: 200 dmg + 200 dmg out of 250 -> rem = 50+50+12 = 112 -> dmg 138
  sendContainerClick(session, data, cid, 31, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  sendContainerClick(session, data, cid, 32, 0, 0);
  sendContainerClick(session, data, cid, 1, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::IRON_PICKAXE) &&
              content->slots[2].damageValue() == 138,
          "two iron pickaxes combine with +5% durability bonus");
  sendContainerClick(session, data, cid, 2, 0, 0);
  sendContainerClick(session, data, cid, 31, 0, 0);

  // 3. Enchanted book without curses -> plain book with repairCost cleared
  sendContainerClick(session, data, cid, 33, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[2].is(Items::BOOK) &&
              !EnchantmentHelper::hasAnyEnchantments(content->slots[2]) &&
              (!content->slots[2].components ||
               !content->slots[2].components->has(ComponentId::RepairCost)),
          "curse-free enchanted_book disenchants into plain book");
  sendContainerClose(session, data, cid);
  (void)drainPackets(session);
}

void testStonecutterMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };

  const Pos scPos{8, 64, 4};
  world.setBlock(scPos, Blocks::STONECUTTER.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {8.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5301;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  auto joinPkts = joinPlayer(session, data, "StoneTester");

  // Verify update_recipes was sent on Play join with non-empty stonecutterRecipes
  const int updateRecipesId =
      data.packet("play", "clientbound", "update_recipes");
  bool foundUpdateRecipes = false;
  for (const auto &p : joinPkts) {
    if (p.id != updateRecipesId)
      continue;
    Reader r(p.payload);
    const int setCount = r.varInt();
    require(setCount == 7, "update_recipes contains 7 RecipePropertySets");
    for (int i = 0; i < setCount; ++i) {
      (void)r.string();
      const int itemCount = r.varInt();
      for (int j = 0; j < itemCount; ++j)
        (void)r.varInt();
    }
    const int scCount = r.varInt();
    require(scCount > 100,
            "update_recipes populates stonecutter selectable recipes");
    foundUpdateRecipes = true;
  }
  require(foundUpdateRecipes, "update_recipes sent on Play join");

  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::STONE, 10));
  session.setGameMode(0);

  sendUseItemOn(session, data, scPos);
  const int cid = session.openContainerId();
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 24,
          "stonecutter open_screen type == 24");
  require(collectContainerData(pkts, data, cid)[0] == -1,
          "stonecutter initial selectedRecipeIndex == -1");

  // Shift-click stone x10 from hotbar slot 0 (menu slot 29) into input slot 0
  sendContainerClick(session, data, cid, 29, 0, 1);
  pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].is(Items::STONE) &&
              content->slots[0].count == 10 && content->slots[1].empty(),
          "stone moved to slot 0 with empty result before selection");

  const auto matches =
      defaultRecipeRegistry().matchStonecutting(itemStack(Items::STONE, 1));
  require(matches.size() >= 2, "stone has multiple stonecutting recipes");
  const ItemStack expectedFirstResult = matches[0]->result;

  // Select recipe 0
  sendContainerButtonClick(session, data, cid, 0);
  pkts = drainPackets(session);
  require(collectContainerData(pkts, data, cid)[0] == 0,
          "stonecutter selectedRecipeIndex == 0");
  content = lastContainerContent(pkts, data, cid);
  require(content &&
              content->slots[1].isSameItemSameComponents(expectedFirstResult),
          "stonecutter result matches recipe 0");

  // Single PICKUP takes 1 craft, keeps recipe selected & plays sound
  sounds.clear();
  sendContainerClick(session, data, cid, 1, 0, 0);
  sendContainerClick(session, data, cid, 30, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].count == 9 &&
              content->slots[1].isSameItemSameComponents(expectedFirstResult),
          "single stonecutter take consumes 1 stone and keeps recipe selected");
  require(!sounds.empty() &&
              sounds.back().soundId == "minecraft:ui.stonecutter.take_result",
          "stonecutter take played ui.stonecutter.take_result");

  // Shift-click QUICK_MOVE on result slot crafts all 9 remaining stones
  sendContainerClick(session, data, cid, 1, 0, 1);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty() && content->slots[1].empty(),
          "shift-click multi-craft consumed all 9 remaining stones");
  require(collectContainerData(pkts, data, cid)[0] == -1,
          "selectedRecipeIndex reset to -1 when input exhausted");

  int totalCrafted = 0;
  for (int i = 0; i <= 35; ++i) {
    if (session.inventory()[i].isSameItem(expectedFirstResult))
      totalCrafted += session.inventory()[i].count;
  }
  require(totalCrafted == 10 * expectedFirstResult.count,
          "total crafted items == 10x recipe output count");
  sendContainerClose(session, data, cid);
  (void)drainPackets(session);
}

void testSmithingTableMenu(const ProtocolData &data) {
  World world;
  buildFloor(world);
  std::vector<LevelEventBroadcast> levelEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };

  const Pos smPos{10, 64, 4};
  world.setBlock(smPos, Blocks::SMITHING_TABLE.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {10.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5401;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "SmithTester");

  ItemStack baseChest = withItemDamage(
      withItemCustomName(
          withItemEnchantment(itemStack(Items::DIAMOND_CHESTPLATE, 1),
                              "minecraft:protection", 4),
          "Aegis"),
      25);

  session.setGameMode(1);
  setCreativeSlot(
      session, data, 36,
      itemStack(Items::BOLT_ARMOR_TRIM_SMITHING_TEMPLATE, 2)); // slot 31
  setCreativeSlot(session, data, 37, baseChest);               // slot 32
  setCreativeSlot(session, data, 38, itemStack(Items::EMERALD, 2)); // slot 33
  setCreativeSlot(
      session, data, 39,
      itemStack(Items::NETHERITE_UPGRADE_SMITHING_TEMPLATE, 1)); // slot 34
  setCreativeSlot(session, data, 40,
                  itemStack(Items::NETHERITE_INGOT, 1)); // slot 35
  session.setGameMode(0);

  sendUseItemOn(session, data, smPos);
  const int cid = session.openContainerId();
  auto pkts = drainPackets(session);
  require(lastOpenScreenType(pkts, data, cid) == 21,
          "smithing open_screen type == 21");

  // Placement validation: emerald cannot go into template slot 0
  sendContainerClick(session, data, cid, 33, 0, 0);
  sendContainerClick(session, data, cid, 0, 0, 0);
  pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].empty() && !content->carried.empty(),
          "template slot rejects non-template addition item");
  sendContainerClick(session, data, cid, 33, 0, 0); // put emerald back

  // Quick-move routing into template (0), base (1), addition (2)
  sendContainerClick(session, data, cid, 31, 0, 1); // bolt trim template
  sendContainerClick(session, data, cid, 32, 0, 1); // diamond chestplate
  sendContainerClick(session, data, cid, 33, 0, 1); // emerald
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content &&
              content->slots[0].is(Items::BOLT_ARMOR_TRIM_SMITHING_TEMPLATE) &&
              content->slots[1].is(Items::DIAMOND_CHESTPLATE) &&
              content->slots[2].is(Items::EMERALD),
          "quick_move routed template/base/addition into slots 0/1/2");
  require(content->slots[3].is(Items::DIAMOND_CHESTPLATE) &&
              content->slots[3].components &&
              content->slots[3].components->hasExtra(
                  "minecraft:trim"),
          "smithing trim result populated with minecraft:trim (wire round-tripped)");

  // Take trimmed chestplate -> consumes 1 from each input slot + emits 1044
  levelEvents.clear();
  sendContainerClick(session, data, cid, 3, 0, 0);
  sendContainerClick(session, data, cid, 32, 0, 0);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[0].count == 1 &&
              content->slots[1].empty() && content->slots[2].count == 1,
          "taking smithing result consumed 1 from each input slot");
  require(!levelEvents.empty() &&
              levelEvents.back().type == LevelEvents::SOUND_SMITHING_TABLE_USED,
          "smithing emitted SOUND_SMITHING_TABLE_USED");

  // Clear remaining trim inputs and do Netherite Upgrade preserving enchant/name/damage/trim
  sendContainerClick(session, data, cid, 0, 0, 1);
  sendContainerClick(session, data, cid, 2, 0, 1);
  sendContainerClick(session, data, cid, 34, 0, 1); // netherite template
  sendContainerClick(session, data, cid, 32, 0, 1); // trimmed diamond chestplate
  sendContainerClick(session, data, cid, 35, 0, 1); // netherite ingot
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, cid);
  require(content && content->slots[3].is(Items::NETHERITE_CHESTPLATE) &&
              content->slots[3].enchantmentLevel("minecraft:protection") == 4 &&
              content->slots[3].damageValue() == 25 &&
              content->slots[3].components &&
              content->slots[3].components->customNamePlain() == "Aegis" &&
              content->slots[3].components->hasExtra(
                  "minecraft:trim"),
          "netherite upgrade preserved enchants, customName, damage, and trim");
  sendContainerClose(session, data, cid);
  (void)drainPackets(session);
}

void testCommonStationBehaviors(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos anvilPos{4, 64, 4};
  const Pos scPos{6, 64, 4};
  world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  world.setBlock(scPos, Blocks::STONECUTTER.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5501;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "CommonTester");

  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::STONE, 5));
  setCreativeSlot(session, data, 37, itemStack(Items::STONE_BRICKS, 1));
  session.setGameMode(0);

  // 1. PICKUP_ALL excludes result slot on Stonecutter
  sendUseItemOn(session, data, scPos);
  const int scCid = session.openContainerId();
  sendContainerClick(session, data, scCid, 29, 0, 0); // stone x5
  sendContainerClick(session, data, scCid, 0, 0, 0);
  sendContainerButtonClick(session, data, scCid, 0); // assume stone_bricks or pick matching
  const auto scMatches =
      defaultRecipeRegistry().matchStonecutting(itemStack(Items::STONE, 1));
  int brickBtn = -1;
  for (std::size_t i = 0; i < scMatches.size(); ++i) {
    if (scMatches[i]->result.is(Items::STONE_BRICKS) &&
        scMatches[i]->result.count == 1) {
      brickBtn = static_cast<int>(i);
      break;
    }
  }
  require(brickBtn >= 0, "stone -> stone_bricks stonecutting recipe exists");
  sendContainerButtonClick(session, data, scCid, brickBtn);
  (void)drainPackets(session);
  // Pick up stone_bricks from hotbar slot 1 (menu slot 30), then double-click empty slot 31 (PICKUP_ALL)
  sendContainerClick(session, data, scCid, 30, 0, 0);
  sendContainerClick(session, data, scCid, 31, 0, 6);
  auto pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, scCid);
  require(content && content->carried.count == 1 &&
              !content->slots[1].empty() && content->slots[0].count == 5,
          "PICKUP_ALL did not steal from stonecutter result slot");
  sendContainerClick(session, data, scCid, 30, 0, 0); // put back carried

  // 2. Closing returns transient input (stone x5) to player inventory
  sendContainerClose(session, data, scCid);
  (void)drainPackets(session);
  require(session.openContainerId() == 0, "stonecutter closed");
  require(session.inventory()[0].is(Items::STONE) &&
              session.inventory()[0].count == 5,
          "closing stonecutter returned input stone to inventory");

  // 3. Walking out of range auto-closes anvil and returns input
  sendUseItemOn(session, data, anvilPos);
  const int anCid = session.openContainerId();
  require(anCid > 0, "anvil opened");
  sendContainerClick(session, data, anCid, 30, 0, 0); // stone x5
  sendContainerClick(session, data, anCid, 0, 0, 0);
  (void)drainPackets(session);
  movePlayer(session, data, {14.0, 64.0, 4.5});
  world.tick();
  session.tick();
  pkts = drainPackets(session);
  require(session.openContainerId() == 0,
          "walking out of range auto-closed anvil");
  require(containsCloseContainer(pkts, data, anCid),
          "container_close sent on out-of-range");
  require(session.inventory()[0].is(Items::STONE) &&
              session.inventory()[0].count == 5,
          "out-of-range auto-close returned anvil input");

  // 4. Player death drops transient input slots and closes menu
  movePlayer(session, data, {4.5, 64.0, 5.5});
  sendUseItemOn(session, data, anvilPos);
  const int anCid2 = session.openContainerId();
  sendContainerClick(session, data, anCid2, 30, 0, 0);
  sendContainerClick(session, data, anCid2, 0, 0, 0);
  (void)drainPackets(session);
  session.playerEntity()->hurtServer(
      world, DamageSource::fromKind(DamageKind::GenericKill), 1000.0f);
  require(session.openContainerId() == 0, "death closed anvil menu");
  int droppedStone = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.is(Items::STONE))
          droppedStone += ie->item.count;
      }
    }
  }
  require(droppedStone == 5, "death dropped anvil transient input item");
}

// S5B-P0-9 / S5B-P0-10 / S5B-P0-13 / S5B-P1-4 regression tests
void testStage1S5BRegressions(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos anvilPos{4, 64, 4};
  const Pos grindPos{6, 64, 4};
  const Pos scPos{8, 64, 4};
  const Pos smPos{10, 64, 4};
  world.setBlock(anvilPos, Blocks::ANVIL.defaultState(), 3);
  world.setBlock(grindPos, Blocks::GRINDSTONE.defaultState(), 3);
  world.setBlock(scPos, Blocks::STONECUTTER.defaultState(), 3);
  world.setBlock(smPos, Blocks::SMITHING_TABLE.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {6.5, 64.0, 5.5};
  opts.chunks = allLoadedChunks();
  opts.playerId = 5599;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  Session session(world, data, opts);
  joinPlayer(session, data, "Stage1S5BTester");
  session.playerEntity()->experienceLevel = 30;

  // 1. S5B-P1-4: Anvil default hover name ("Diamond Sword") does not trigger rename or +1 cost.
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::DIAMOND_SWORD, 1));
  setCreativeSlot(session, data, 37,
                  withItemDamage(itemStack(Items::DIAMOND_SWORD, 1), 500));
  setCreativeSlot(session, data, 38, itemStack(Items::DIAMOND, 1));
  setCreativeSlot(session, data, 9, itemStack(Items::COBBLESTONE, 3));
  session.setGameMode(0);
  (void)drainPackets(session);

  sendUseItemOn(session, data, anvilPos);
  const int anCid = session.openContainerId();
  require(anCid > 0, "anvil opened for S5B-P1-4 & S5B-P0-13");
  (void)drainPackets(session);

  // Place undamaged diamond sword in slot 0 and send its default display name.
  sendContainerClick(session, data, anCid, 30, 0, 0);
  sendContainerClick(session, data, anCid, 0, 0, 0);
  sendRenameItem(session, data, "Diamond Sword");
  auto pkts = drainPackets(session);
  auto content = lastContainerContent(pkts, data, anCid);
  require(content && content->slots[2].empty(),
          "S5B-P1-4: entering default name 'Diamond Sword' yields no rename result");
  require(collectContainerData(pkts, data, anCid)[0] == 0,
          "S5B-P1-4: entering default name 'Diamond Sword' has cost 0");

  // Take undamaged sword back, put damaged sword (slot 31) + 1 diamond (slot 32)
  // and send default name "Diamond Sword": repair costs 1 (NOT 2), and no customName added.
  sendContainerClick(session, data, anCid, 0, 0, 0);
  sendContainerClick(session, data, anCid, 30, 0, 0);
  sendContainerClick(session, data, anCid, 31, 0, 0);
  sendContainerClick(session, data, anCid, 0, 0, 0);
  sendContainerClick(session, data, anCid, 32, 0, 0);
  sendContainerClick(session, data, anCid, 1, 0, 0);
  sendRenameItem(session, data, "Diamond Sword");
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, anCid);
  require(content && content->slots[2].is(Items::DIAMOND_SWORD),
          "S5B-P1-4: damaged sword + diamond produces repaired result");
  require(collectContainerData(pkts, data, anCid)[0] == 1,
          "S5B-P1-4: default name does not add +1 naming cost to repair");
  require(!content->slots[2].components ||
              !content->slots[2].components->has(ComponentId::CustomName),
          "S5B-P1-4: default name does not attach customName component");

  // 2. S5B-P0-13 (Anvil): both input slots occupied -> shift-clicking cobblestone from
  // main inv (menu slot 3 = inv[9]) must NOT fall back to moving it into hotbar.
  sendContainerClick(session, data, anCid, 3, 0, 1);
  (void)drainPackets(session);
  require(session.inventory()[9].is(Items::COBBLESTONE) &&
              session.inventory()[9].count == 3,
          "S5B-P0-13: Anvil blocked input slots do not fall back to inv<->hotbar");
  sendContainerClose(session, data, anCid);
  (void)drainPackets(session);

  // 3. S5B-P0-13 (Grindstone):
  // - When at least one input slot is empty, shift-clicking non-repairable cobblestone from
  //   main inv (slot 3 = inv[9]) must NOT fall back to hotbar.
  // - When BOTH input slots are occupied, shift-clicking cobblestone DOES move to hotbar.
  sendUseItemOn(session, data, grindPos);
  const int grCid = session.openContainerId();
  require(grCid > 0, "grindstone opened for S5B-P0-13");
  sendContainerClick(session, data, grCid, 3, 0, 1);
  (void)drainPackets(session);
  require(session.inventory()[9].is(Items::COBBLESTONE) &&
              session.inventory()[9].count == 3,
          "S5B-P0-13: Grindstone with empty input does not fall back to inv<->hotbar");
  // Fill both grindstone slots with the two diamond swords (hotbar 0 & 1 -> menu 30 & 31).
  sendContainerClick(session, data, grCid, 30, 0, 1);
  sendContainerClick(session, data, grCid, 31, 0, 1);
  sendContainerClick(session, data, grCid, 3, 0, 1);
  (void)drainPackets(session);
  require(session.inventory()[9].empty() &&
              session.inventory()[0].is(Items::COBBLESTONE) &&
              session.inventory()[0].count == 3,
          "S5B-P0-13: Grindstone with both inputs full moves main inv -> hotbar");
  sendContainerClose(session, data, grCid);
  (void)drainPackets(session);

  // 4. S5B-P0-10 (Stonecutter Ctrl+Q) & S5B-P0-9 (Stonecutter partial fit + drop remainder):
  // Find a stone -> stone_slab (count == 2) stonecutting recipe.
  const auto scMatches =
      defaultRecipeRegistry().matchStonecutting(itemStack(Items::STONE, 1));
  int slabBtn = -1;
  for (std::size_t i = 0; i < scMatches.size(); ++i) {
    if (scMatches[i]->result.is(Items::STONE_SLAB) &&
        scMatches[i]->result.count == 2) {
      slabBtn = static_cast<int>(i);
      break;
    }
  }
  require(slabBtn >= 0, "stone -> stone_slab x2 stonecutter recipe exists");

  session.setGameMode(1);
  for (int s = 9; s <= 44; ++s)
    setCreativeSlot(session, data, s, {});
  setCreativeSlot(session, data, 36, itemStack(Items::STONE, 5));
  session.setGameMode(0);
  (void)drainPackets(session);

  sendUseItemOn(session, data, scPos);
  const int scCid = session.openContainerId();
  require(scCid > 0, "stonecutter opened for S5B-P0-9 & S5B-P0-10");
  // Move 5 stone into slot 0 and select stone_slab x2.
  sendContainerClick(session, data, scCid, 29, 0, 1);
  sendContainerButtonClick(session, data, scCid, slabBtn);
  (void)drainPackets(session);

  // S5B-P0-10: THROW with button 1 (Ctrl+Q) on result slot 1 crafts & drops all 5 batches (10 slabs).
  sendContainerClick(session, data, scCid, 1, 1, 4);
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, scCid);
  require(content && content->slots[0].empty() && content->slots[1].empty(),
          "S5B-P0-10: Stonecutter Ctrl+Q consumed all 5 input stones");
  int droppedSlabs = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
        if (ie->item.is(Items::STONE_SLAB)) {
          require(ie->pickupDelay == 40, "stonecutter Ctrl+Q uses hand delay");
          droppedSlabs += ie->item.count;
          ie->discard();
        }
      }
    }
  }
  require(droppedSlabs == 10,
          "S5B-P0-10: Stonecutter Ctrl+Q dropped all 10 stone slabs");

  // S5B-P0-9: Fill all 36 player slots (35 full cobblestone + 1 slot with 63 stone_slab -> 1 room),
  // put 2 stone in stonecutter input, shift-click output -> 1 slab fills inventory to 64,
  // 1 stone consumed (1 left), and 1 leftover slab dropped at player!
  session.setGameMode(1);
  for (int s = 9; s <= 43; ++s)
    setCreativeSlot(session, data, s, itemStack(Items::COBBLESTONE, 64));
  setCreativeSlot(session, data, 44, itemStack(Items::STONE_SLAB, 63));
  session.setGameMode(0);
  (void)drainPackets(session);
  // Put 2 stone into slot 0 via creative -> swap or direct pickup: temporarily put 2 stone in cursor?
  // Easier: close, set slot 36 = stone x2, open, move to slot 0, then fill slot 36 with cobble x64.
  sendContainerClose(session, data, scCid);
  (void)drainPackets(session);
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::STONE, 2));
  session.setGameMode(0);
  sendUseItemOn(session, data, scPos);
  const int scCid2 = session.openContainerId();
  sendContainerClick(session, data, scCid2, 29, 0, 1); // 2 stone -> slot 0
  session.setGameMode(1);
  setCreativeSlot(session, data, 36, itemStack(Items::COBBLESTONE, 64));
  session.setGameMode(0);
  sendContainerButtonClick(session, data, scCid2, slabBtn);
  (void)drainPackets(session);

  sendContainerClick(session, data, scCid2, 1, 0, 1); // shift-click result (2 slabs, only 1 fits)
  pkts = drainPackets(session);
  content = lastContainerContent(pkts, data, scCid2);
  require(content && content->slots[0].is(Items::STONE) &&
              content->slots[0].count == 1,
          "S5B-P0-9: Stonecutter partial-fit shift-click consumed 1 stone");
  require(session.inventory()[8].is(Items::STONE_SLAB) &&
              session.inventory()[8].count == 64,
          "S5B-P0-9: Stonecutter partial-fit filled remaining 1 slab space");
  int leftoverSlabs = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.is(Items::STONE_SLAB))
          leftoverSlabs += ie->item.count;
      }
    }
  }
  require(leftoverSlabs == 1,
          "S5B-P0-9: Stonecutter partial-fit dropped 1 leftover slab at player");
  sendContainerClose(session, data, scCid2);
  (void)drainPackets(session);
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  const std::filesystem::path protocolDir = argv[1];
  const ProtocolData data(protocolDir);

  testAnvilMenu(data);
  testGrindstoneMenu(data);
  testStonecutterMenu(data);
  testSmithingTableMenu(data);
  testCommonStationBehaviors(data);
  testStage1S5BRegressions(data);
  return 0;
}
