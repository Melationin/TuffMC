// Network, Protocol 775, Security, Container Menu & Metadata Audit Fixes Tests
// Covers repo_audit_report.md #1, #2, #9, #10, #11, #12, #13, #16.

#include "tuff/core/nbt.hpp"
#include "tuff/network/command_block_packet.hpp"
#include "tuff/network/jigsaw_packet.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/network/structure_block_packet.hpp"
#include "tuff/network/test_block_packets.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world.hpp"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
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
    throw std::runtime_error("audit_fixes_net_tests failed: " + msg);
}

template <typename Fn> bool throwsAny(Fn &&fn) {
  try {
    fn();
    return false;
  } catch (...) {
    return true;
  }
}

void buildFloor(World &world) {
  for (int cx = -1; cx <= 2; ++cx) {
    for (int cz = -1; cz <= 2; ++cz) {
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

std::vector<std::pair<int, int>> loadedChunks() {
  std::vector<std::pair<int, int>> chunks;
  for (int cx = -1; cx <= 2; ++cx)
    for (int cz = -1; cz <= 2; ++cz)
      chunks.emplace_back(cx, cz);
  return chunks;
}

void joinPlayer(Session &session, const ProtocolData &data,
                const std::string &name = "Auditor") {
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
  (void)session.takeOutput();

  session.receive(frame(3, {}));
  (void)session.takeOutput();

  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  (void)session.takeOutput();

  session.receive(frame(3, {}));
  (void)session.takeOutput();

  require(session.phase() == Phase::Play,
          "session reached Play phase (" + name + "): " + session.error());
  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)session.takeOutput();
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face = Direction::Up, int sequence = 1) {
  Writer w;
  w.varInt(0);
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
  (void)session.takeOutput();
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
  (void)session.takeOutput();
}

void sendCreativeSlotRaw(Session &session, const ProtocolData &data, int slot,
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
  (void)session.takeOutput();
}

// ---------------------------------------------------------------------------
// Audit #1: Network NBT format, depth/quota/list guards, TestInstanceBlock clamp
// ---------------------------------------------------------------------------
void testAudit1_NetworkNbtAndTestInstanceBlock() {
  // 1a. Verify 2-byte big-endian uint16 lengths in TestInstanceBlock wire NBT.
  ServerboundTestInstanceBlockActionPacket action;
  action.pos = {1, 2, 3};
  action.action = TestInstanceBlockAction::Run;
  action.data.test = "test:audit";
  action.data.size = {-5, 100, 12};
  action.data.errorMessage = makeLiteralComponent("hi");
  Writer wireOut;
  writeServerboundTestInstanceBlockActionPacket(wireOut, action);

  // Locate exact end-of-packet anonymous TAG_Compound: 0x0a 0x08 0x00 0x04 "text"
  // 0x08.. wait: compound starts with 0x0a, key "text" uses uint16 BE (0x00 0x04).
  const std::vector<std::uint8_t> expectedNbtSuffix{
      0x0a,                   // TAG_Compound
      0x08,                   // TAG_String
      0x00, 0x04,             // 2-byte BE uint16 name length = 4 ("text")
      't',  'e',  'x',  't',  // name
      0x00, 0x02,             // 2-byte BE uint16 value length = 2 ("hi")
      'h',  'i',              // value
      0x00                    // TAG_End
  };
  require(wireOut.data.size() >= expectedNbtSuffix.size(),
          "packet contains serialized network NBT suffix");
  const auto suffixBegin =
      wireOut.data.end() - static_cast<std::ptrdiff_t>(expectedNbtSuffix.size());
  require(std::equal(suffixBegin, wireOut.data.end(), expectedNbtSuffix.begin()),
          "TestInstanceBlock uses 2-byte uint16 BE NBT lengths (not VarInt)");

  Reader actionIn(wireOut.data);
  const auto decodedAction = readServerboundTestInstanceBlockActionPacket(actionIn);
  require(decodedAction.data.size == Pos{0, 48, 12},
          "readTestInstanceData clamps size to [0, 48]");

  // 1b. Depth > 512 rejected in readNetworkAny, depth == 512 succeeds.
  std::vector<std::uint8_t> deep512;
  for (int i = 0; i < 512; ++i) {
    if (i > 0) {
      deep512.push_back(0x0a); // field TAG_Compound
      deep512.push_back(0x00);
      deep512.push_back(0x01);
      deep512.push_back('a');
    } else {
      deep512.push_back(0x0a); // anonymous root TAG_Compound
    }
  }
  for (int i = 0; i < 512; ++i)
    deep512.push_back(0x00);
  const nbt::Tag parsed512 = nbt::readNetworkAny(deep512);
  require(parsed512.isCompound(), "depth 512 network NBT accepted");

  std::vector<std::uint8_t> deep513;
  deep513.push_back(0x0a);
  for (int i = 0; i < 513; ++i) {
    deep513.push_back(0x0a);
    deep513.push_back(0x00);
    deep513.push_back(0x01);
    deep513.push_back('a');
  }
  for (int i = 0; i < 514; ++i)
    deep513.push_back(0x00);
  require(throwsAny([&]() { (void)nbt::readNetworkAny(deep513); }),
          "depth > 512 network NBT rejected");

  // 1c. Malicious TAG_List payloads rejected before reserve().
  // Case i: elemType = TAG_End (0), size = 5.
  const std::vector<std::uint8_t> badEndList{0x09, 0x00, 0x00, 0x00, 0x00, 0x05};
  require(throwsAny([&]() { (void)nbt::readNetworkAny(badEndList); }),
          "TAG_List elemType == 0 && size > 0 rejected");
  // Case ii: 6-byte TAG_List claiming INT32_MAX Byte entries.
  const std::vector<std::uint8_t> oomList{0x09, 0x01, 0x7f, 0xff, 0xff, 0xff};
  require(throwsAny([&]() { (void)nbt::readNetworkAny(oomList); }),
          "TAG_List size > remaining rejected before reserve()");
  // Case iii: byte quota enforced.
  const nbt::Tag smallTag = makeLiteralComponent("hello world");
  const auto smallBytes = nbt::writeNetworkAny(smallTag);
  require(throwsAny([&]() { (void)nbt::readNetworkAny(smallBytes, nullptr, 8); }),
          "network NBT byte quota enforced");

  // 1d. TestInstanceBlockEntity load clamping + int64 structureMax() safety.
  World world;
  buildFloor(world);
  world.setBlock({4, 64, 4}, Blocks::TEST_INSTANCE_BLOCK.defaultState(), 3);
  auto be = testInstanceBlockEntityAt(world, {4, 64, 4});
  require(be != nullptr, "TestInstanceBlockEntity created");

  nbt::Tag dataTag = nbt::Tag::makeCompound();
  dataTag.asCompound().emplace("test", nbt::Tag::makeString("test:big"));
  dataTag.asCompound().emplace("size", nbt::Tag::makeIntArray({-10, 99, 7}));
  dataTag.asCompound().emplace("rotation", nbt::Tag::makeString("NONE"));
  dataTag.asCompound().emplace("ignore_entities", nbt::Tag::makeByte(1));
  dataTag.asCompound().emplace("status", nbt::Tag::makeString("cleared"));
  nbt::Tag oversizedNbt = nbt::Tag::makeCompound();
  oversizedNbt.asCompound().emplace("data", std::move(dataTag));
  test_block_detail::testInstanceBlockLoad(*be, oversizedNbt);
  require(be->data.size == Pos{0, 48, 7},
          "testInstanceBlockLoad clamps size to [0, 48]");

  be->data.size = {2000, 2000, 2000};
  const Pos maxP = be->structureMax();
  require(maxP.x == 4 + 47 && maxP.y == 65 + 47 && maxP.z == 5 + 47,
          "structureMax clamps axis sizes to [0, 48]");
  be->pos = {std::numeric_limits<int>::max() - 10, 64, 4};
  be->data.size = {48, 1, 1};
  const Pos satMax = be->structureMax();
  require(satMax.x == std::numeric_limits<int>::max(),
          "structureMax uses int64_t and saturates safely without UB overflow");
}

// ---------------------------------------------------------------------------
// Audit #2: Item wire codec & creativeSlot hardening
// ---------------------------------------------------------------------------
void testAudit2_ItemWireAndCreativeSlot(const ProtocolData &data) {
  const auto customNameId = dataComponentIdByName("minecraft:custom_name");
  require(customNameId.has_value(), "custom_name component id resolved");

  // Craft ItemStack with malicious 6-byte TAG_List inside minecraft:custom_name.
  Writer malicious;
  malicious.varInt(1); // count
  malicious.varInt(data.registry.itemId(&Items::STONE));
  malicious.varInt(1); // added count
  malicious.varInt(0); // removed count
  malicious.varInt(*customNameId);
  const std::vector<std::uint8_t> maliciousTag{0x09, 0x01, 0x7f, 0xff, 0xff, 0xff};
  malicious.raw(maliciousTag);

  {
    Reader r(malicious.data);
    require(throwsAny([&]() { (void)readItemStack(r, data.registry); }),
            "readItemStack rejects malicious 6-byte TAG_List");
  }
  {
    Reader r(malicious.data);
    const auto res = StreamCodec<ItemStack>::read(r, data.registry);
    require(!res.hasValue(), "StreamCodec<ItemStack>::read rejects malicious TAG_List");
  }

  // Survival creativeSlot ignores malformed packet early without closing session.
  World world;
  buildFloor(world);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 8101;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "CreativeTester");
  sendCreativeSlotRaw(session, data, 36, {});
  session.setGameMode(0);
  (void)session.takeOutput();

  Writer malCreative;
  malCreative.i16(36);
  malCreative.raw(malicious.data);
  session.receive(frame(
      data.packet("play", "serverbound", "set_creative_mode_slot"),
      malCreative.data));
  (void)session.takeOutput();
  require(!session.closed() && session.inventory()[0].empty(),
          "survival player ignores set_creative_mode_slot before parsing");

  // Creative player: count=80 with max_stack_size=99 succeeds; count=100 fails.
  session.setGameMode(1);
  (void)session.takeOutput();

  ItemComponentData comp99;
  comp99.set<ComponentId::MaxStackSize>(99);
  ItemStack stack80 = withItemComponents(itemStack(Items::STONE, 80), comp99);
  sendCreativeSlotRaw(session, data, 36, stack80);
  require(!session.closed() && session.inventory()[0].is(Items::STONE) &&
              session.inventory()[0].count == 80,
          "creativeSlot accepts count=80 when max_stack_size=99");

  Writer over99;
  over99.i16(36);
  over99.varInt(100);
  over99.varInt(data.registry.itemId(&Items::STONE));
  over99.varInt(0);
  over99.varInt(0);
  session.receive(frame(
      data.packet("play", "serverbound", "set_creative_mode_slot"),
      over99.data));
  (void)session.takeOutput();
  require(session.closed(), "creativeSlot rejects count > 99");
}

// ---------------------------------------------------------------------------
// Audit #9: canUseGameMasterBlocks() across all 6 operator block handlers
// ---------------------------------------------------------------------------
void testAudit9_CanUseGameMasterBlocks(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos cmdPos{2, 64, 2};
  const Pos structPos{3, 64, 2};
  const Pos jigsawPos{4, 64, 2};
  const Pos testPos{5, 64, 2};
  const Pos instancePos{6, 64, 2};
  world.setBlock(cmdPos, Blocks::COMMAND_BLOCK.defaultState(), 3);
  world.setBlock(structPos, Blocks::STRUCTURE_BLOCK.defaultState(), 3);
  world.setBlock(jigsawPos, Blocks::JIGSAW.defaultState(), 3);
  world.setBlock(testPos, Blocks::TEST_BLOCK.defaultState(), 3);
  world.setBlock(instancePos, Blocks::TEST_INSTANCE_BLOCK.defaultState(), 3);

  ServerOptions opOpts;
  opOpts.spawn = {4.5, 64.0, 5.5};
  opOpts.chunks = loadedChunks();
  opOpts.playerId = 8201;
  opOpts.spawnPlayerEntity = true;
  opOpts.commandPermissionLevel = 2;
  Session opSession(world, data, opOpts);
  joinPlayer(opSession, data, "SurvivalOp");

  // Creative op initially true.
  require(opSession.canUseGameMasterBlocks(),
          "creative op can use game master blocks");

  // Switch op to Survival: must reject all 6 handlers!
  opSession.setGameMode(0);
  (void)opSession.takeOutput();
  require(!opSession.canUseGameMasterBlocks(),
          "survival op cannot use game master blocks");

  {
    ServerboundSetCommandBlockPacket p;
    p.pos = cmdPos;
    p.command = "say hacked";
    Writer w;
    writeServerboundSetCommandBlockPacket(w, p);
    opSession.receive(
        frame(data.packet("play", "serverbound", "set_command_block"), w.data));
    (void)opSession.takeOutput();
    auto be = commandBlockEntityAt(world, cmdPos);
    require(be && be->command.empty(),
            "survival op rejected on set_command_block");
  }
  {
    ServerboundSetStructureBlockPacket p;
    p.pos = structPos;
    p.name = "minecraft:hacked";
    p.size = {2, 2, 2};
    Writer w;
    writeServerboundSetStructureBlockPacket(w, p);
    opSession.receive(frame(
        data.packet("play", "serverbound", "set_structure_block"), w.data));
    (void)opSession.takeOutput();
    auto be = structureBlockEntityAt(world, structPos);
    require(be && be->structureName.empty(),
            "survival op rejected on set_structure_block");
  }
  {
    ServerboundSetJigsawBlockPacket p;
    p.pos = jigsawPos;
    p.target = "minecraft:hacked";
    Writer w;
    writeServerboundSetJigsawBlockPacket(w, p);
    opSession.receive(
        frame(data.packet("play", "serverbound", "set_jigsaw_block"), w.data));
    (void)opSession.takeOutput();
    auto be = jigsawEntityAt(world, jigsawPos);
    require(be && be->target == "minecraft:empty",
            "survival op rejected on set_jigsaw_block");
  }
  {
    ServerboundJigsawGeneratePacket p;
    p.pos = jigsawPos;
    p.levels = 1;
    p.keepJigsaws = true;
    Writer w;
    writeServerboundJigsawGeneratePacket(w, p);
    opSession.receive(
        frame(data.packet("play", "serverbound", "jigsaw_generate"), w.data));
    (void)opSession.takeOutput();
    // Should still cleanly no-op with valid jigsaw unchanged.
    require(world.getBlock(jigsawPos).is(Blocks::JIGSAW),
            "survival op rejected on jigsaw_generate");
  }
  {
    ServerboundSetTestBlockPacket p;
    p.pos = testPos;
    p.mode = TestBlockMode::Fail;
    p.message = "hacked";
    Writer w;
    writeServerboundSetTestBlockPacket(w, p);
    opSession.receive(
        frame(data.packet("play", "serverbound", "set_test_block"), w.data));
    (void)opSession.takeOutput();
    auto be = testBlockEntityAt(world, testPos);
    require(be && be->message.empty(),
            "survival op rejected on set_test_block");
  }
  {
    ServerboundTestInstanceBlockActionPacket p;
    p.pos = instancePos;
    p.action = TestInstanceBlockAction::Set;
    p.data.test = "test:hacked";
    Writer w;
    writeServerboundTestInstanceBlockActionPacket(w, p);
    opSession.receive(frame(
        data.packet("play", "serverbound", "test_instance_block_action"),
        w.data));
    (void)opSession.takeOutput();
    auto be = testInstanceBlockEntityAt(world, instancePos);
    require(be && !be->data.test.has_value(),
            "survival op rejected on test_instance_block_action");
  }

  // Creative non-op rejected too.
  ServerOptions nonOpOpts = opOpts;
  nonOpOpts.commandPermissionLevel = 1;
  nonOpOpts.playerId = 8202;
  Session nonOpSession(world, data, nonOpOpts);
  joinPlayer(nonOpSession, data, "CreativeNonOp");
  require(!nonOpSession.canUseGameMasterBlocks(),
          "creative non-op cannot use game master blocks");

  // Re-enabling creative on op permits mutation.
  opSession.setGameMode(1);
  (void)opSession.takeOutput();
  {
    ServerboundSetCommandBlockPacket p;
    p.pos = cmdPos;
    p.command = "say allowed";
    Writer w;
    writeServerboundSetCommandBlockPacket(w, p);
    opSession.receive(
        frame(data.packet("play", "serverbound", "set_command_block"), w.data));
    (void)opSession.takeOutput();
    auto be = commandBlockEntityAt(world, cmdPos);
    require(be && be->command == "say allowed",
            "creative op allowed on set_command_block");
  }
}

// ---------------------------------------------------------------------------
// Audit #10: bundle_item_selected bounds and bundle-item validation
// ---------------------------------------------------------------------------
void testAudit10_BundleItemSelectedBounds(const ProtocolData &data) {
  World world;
  buildFloor(world);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 8301;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "BundleSelector");

  const int pktId = data.packet("play", "serverbound", "bundle_item_selected");
  auto sendSelect = [&](int slotId, int idx) {
    Writer w;
    w.varInt(slotId);
    w.varInt(idx);
    session.receive(frame(pktId, w.data));
    (void)session.takeOutput();
  };

  // OOB negative & high slot ids and non-bundle slot must be ignored cleanly.
  sendSelect(-1, 1);
  sendSelect(50000, 1);
  sendCreativeSlotRaw(session, data, 36, itemStack(Items::STONE, 1));
  sendSelect(36, 1);
  require(!session.closed(), "OOB/non-bundle bundle_item_selected ignored cleanly");

  // Put bundle [apple (idx 1), stick (idx 0)] in slot 36 without pre-seeded bogus idx=1.
  ItemStack bundle = withItemBundleContents(
      itemStack(Items::BUNDLE, 1),
      {itemStack(Items::STICK, 1), itemStack(Items::APPLE, 1)});
  sendCreativeSlotRaw(session, data, 36, bundle);
  // Right click slot 36 -> should extract idx 0 (STICK), NOT stale idx 1 (APPLE)!
  sendContainerClick(session, data, 0, 36, 1, 0);
  require(session.carriedItem().is(Items::STICK),
          "non-bundle prior selection on slot 36 was NOT retained");
  // Left click slot 36 to re-insert STICK at idx 0 -> bundle has [STICK, APPLE];
  // then select idx 1 and right click slot 36 to extract APPLE.
  sendContainerClick(session, data, 0, 36, 0, 0);
  require(session.carriedItem().empty(), "STICK re-inserted into bundle");
  sendSelect(36, 1);
  sendContainerClick(session, data, 0, 36, 1, 0);
  require(session.carriedItem().is(Items::APPLE),
          "valid bundle_item_selected on bundle slot selects index 1");
}

// ---------------------------------------------------------------------------
// Audit #11: bundle click maxStack clamping + non-empty slot validation + enchant count==1
// ---------------------------------------------------------------------------
void testAudit11_BundleMenuClickClampAndEnchantCount(const ProtocolData &data) {
  World world;
  buildFloor(world);
  const Pos enchantPos{4, 64, 4};
  const Pos crafterPos{6, 64, 4};
  world.setBlock(enchantPos, Blocks::ENCHANTING_TABLE.defaultState(), 3);
  world.setBlock(crafterPos, Blocks::CRAFTER.defaultState(), 3);
  auto crafter = world.getBlockEntity<CrafterBlockEntity>(crafterPos);
  require(crafter != nullptr, "CrafterBlockEntity created");
  crafter->setSlotDisabled(0, true);

  ServerOptions opts;
  opts.spawn = {5.0, 64.0, 5.5};
  opts.chunks = loadedChunks();
  opts.playerId = 8401;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "BundleEnchant");
  for (int i = 0; i < 9; ++i)
    sendCreativeSlotRaw(session, data, 36 + i, {});

  ItemStack bookBundle = withItemBundleContents(
      itemStack(Items::BUNDLE, 1), {itemStack(Items::BOOK, 64)});
  ItemStack pumpkinBundle = withItemBundleContents(
      itemStack(Items::BUNDLE, 1), {itemStack(Items::CARVED_PUMPKIN, 64)});
  sendCreativeSlotRaw(session, data, 36, bookBundle);
  sendCreativeSlotRaw(session, data, 37, pumpkinBundle);
  session.setGameMode(0);
  session.playerEntity()->experienceLevel = 30;
  (void)session.takeOutput();

  // 11a. Right-click helmet slot (player inv slot 5) with 64-pumpkin bundle: clamped to 1!
  sendContainerClick(session, data, 0, 37, 0, 0); // pick up pumpkinBundle
  sendContainerClick(session, data, 0, 5, 1, 0);  // right-click armor head slot 5
  require(session.inventory()[39].is(Items::CARVED_PUMPKIN) &&
              session.inventory()[39].count == 1,
          "armor slot 5 clamped bundle extract to count 1");
  require(isBundleItem(session.carriedItem()) &&
              session.carriedItem().components &&
              session.carriedItem().components->get<ComponentId::BundleContents>() &&
              session.carriedItem().components->get<ComponentId::BundleContents>()->size() == 1 &&
              (*session.carriedItem().components->get<ComponentId::BundleContents>())[0].count == 63,
          "excess 63 pumpkins returned to bundle");
  sendContainerClick(session, data, 0, 37, 0, 0); // put pumpkinBundle back

  // 11b. Right-click Enchanting slot 0 with 64-book bundle: clamped to 1 book (no 64-book dupe)!
  sendUseItemOn(session, data, enchantPos);
  const int enchantCid = session.openContainerId();
  require(enchantCid > 0, "opened Enchanting Table menu");
  // Enchanting Table has 2 external slots -> hotbar 0 (inv 0) is menu slot 2 + 27 = 29.
  sendContainerClick(session, data, enchantCid, 29, 0, 0); // pick up bookBundle
  sendContainerClick(session, data, enchantCid, 0, 1, 0);  // right-click slot 0
  // Note bundle should now have 63 books remaining, slot 0 should have 1 book.
  require(isBundleItem(session.carriedItem()) &&
              session.carriedItem().components &&
              session.carriedItem().components->get<ComponentId::BundleContents>() &&
              session.carriedItem().components->get<ComponentId::BundleContents>()->size() == 1 &&
              (*session.carriedItem().components->get<ComponentId::BundleContents>())[0].count == 63,
          "enchanting slot 0 clamped bundle extraction: 63 books stay in bundle");

  // Pick enchanted/inserted book out of slot 0? Enchant it with lapis?
  // First put bundle back cleanly into empty hotbar slot 31 (hotbar 2).
  sendContainerClick(session, data, enchantCid, 31, 0, 0);
  // Give lapis + click button 0 to confirm only 1 enchanted book is produced.
  session.setGameMode(1);
  sendCreativeSlotRaw(session, data, 38, itemStack(Items::LAPIS_LAZULI, 10));
  session.setGameMode(0);
  sendContainerClick(session, data, enchantCid, 31 + 0, 0, 0); // nop? slot 2+27+2=31
  // Hotbar slot 2 (inv 2) is menu slot 2+27+2 = 31 (we put bundle there), hotbar 2 was index 38 -> inv 2!
  // Let's take lapis directly from slot 2+27+2... wait slot 38 == inv 2 == menu slot 31; let's check slot 0 directly via button click after placing lapis at menu slot 1!
  sendContainerClick(session, data, enchantCid, 29, 0, 0); // pick up slot 29 (empty/not lapis) -> let's use creative give to inv 3 (menu slot 32):
  session.setGameMode(1);
  sendCreativeSlotRaw(session, data, 39, itemStack(Items::LAPIS_LAZULI, 3));
  session.setGameMode(0);
  // Clear cursor first if non-empty, then place lapis (menu 32) into enchant slot 1.
  if (!session.carriedItem().empty())
    sendContainerClick(session, data, enchantCid, 33, 0, 0);
  sendContainerClick(session, data, enchantCid, 32, 0, 0);
  sendContainerClick(session, data, enchantCid, 1, 0, 0);
  {
    Writer btn;
    btn.varInt(enchantCid);
    btn.varInt(0);
    session.receive(frame(
        data.packet("play", "serverbound", "container_button_click"), btn.data));
    (void)session.takeOutput();
  }
  sendContainerClick(session, data, enchantCid, 0, 0, 0);
  require(session.carriedItem().is(Items::ENCHANTED_BOOK) &&
              session.carriedItem().count == 1,
          "enchanting table yields count == 1 enchanted book (no 64-book dupe)");
  sendContainerClick(session, data, enchantCid, 33, 0, 0);

  // Close Enchanting Table and verify disabled Crafter slot 0 rejects bundle drop-in.
  {
    Writer cls;
    cls.varInt(enchantCid);
    session.receive(
        frame(data.packet("play", "serverbound", "container_close"), cls.data));
    (void)session.takeOutput();
  }
  sendUseItemOn(session, data, crafterPos);
  const int crafterCid = session.openContainerId();
  require(crafterCid > 0, "opened Crafter menu");
  // Crafter has externalCount=9 -> hotbar 0 (inv 0) is 9 + 27 = 36, hotbar 1 (pumpkinBundle? wait where is bundle?)
  // Find bundle slot in inventory.
  int bundleInvIdx = -1;
  for (int i = 0; i <= 8; ++i) {
    if (isBundleItem(session.inventory()[i])) {
      bundleInvIdx = i;
      break;
    }
  }
  require(bundleInvIdx >= 0, "bundle present in hotbar");
  const int crafterBundleMenuSlot = 9 + 27 + bundleInvIdx;
  sendContainerClick(session, data, crafterCid, crafterBundleMenuSlot, 0, 0);
  sendContainerClick(session, data, crafterCid, 0, 1, 0); // disabled slot 0!
  require(crafter->getItem(0).empty() && isBundleItem(session.carriedItem()),
          "disabled crafter slot rejects right-click bundle extraction");
}

// ---------------------------------------------------------------------------
// Audit #12: handlePlayerDied keepInventory=true & Loom/Cartography/Beacon vanish/drop
// ---------------------------------------------------------------------------
void testAudit12_DeathKeepInventoryAndTransientDrops(const ProtocolData &data) {
  auto countDroppedItem = [](const World &w, const Item &it) {
    int total = 0;
    for (const auto &ent : w.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(ent.get())) {
        if (ie->item.is(it))
          total += ie->item.count;
      }
    }
    return total;
  };
  auto countInvItem = [](const Session &s, const Item &it) {
    int total = 0;
    for (const ItemStack &st : s.inventory()) {
      if (st.is(it))
        total += st.count;
    }
    return total;
  };

  // Part A: keepInventory = true preserves crafting/loom/beacon/carried items!
  {
    World world;
    buildFloor(world);
    world.rules.keepInventory = true;
    const Pos craftingPos{4, 64, 4};
    const Pos loomPos{5, 64, 4};
    const Pos cartoPos{6, 64, 4};
    const Pos beaconPos{7, 64, 4};
    world.setBlock(craftingPos, Blocks::CRAFTING_TABLE.defaultState(), 3);
    world.setBlock(loomPos, Blocks::LOOM.defaultState(), 3);
    world.setBlock(cartoPos, Blocks::CARTOGRAPHY_TABLE.defaultState(), 3);
    world.setBlock(beaconPos, Blocks::BEACON.defaultState(), 3);

    ServerOptions opts;
    opts.spawn = {5.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8501;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "KeepInvVictim");

    sendCreativeSlotRaw(session, data, 36, itemStack(Items::WHITE_BANNER, 1));
    sendCreativeSlotRaw(session, data, 37, itemStack(Items::BLACK_DYE, 2));
    sendCreativeSlotRaw(session, data, 38, itemStack(Items::GOLD_INGOT, 4));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Open Loom (3 external + 1 preview = 4 slots? No, externalCount=4: slots 0..2 inputs, 3 result, inv 9..35 -> 4..30, hotbar -> 31..39).
    sendUseItemOn(session, data, loomPos);
    const int loomCid = session.openContainerId();
    require(loomCid > 0, "opened Loom");
    sendContainerClick(session, data, loomCid, 31, 0, 0); // pick banner (hotbar 0)
    sendContainerClick(session, data, loomCid, 0, 0, 0);  // place in loom slot 0
    sendContainerClick(session, data, loomCid, 32, 0, 0); // pick black_dye (hotbar 1)
    sendContainerClick(session, data, loomCid, 1, 0, 0);  // place in loom slot 1
    sendContainerClick(session, data, loomCid, 33, 0, 0); // gold_ingot held on cursor

    require(session.playerEntity()->hurtServer(
                world, DamageSource::fromKind(DamageKind::Generic), 100.0f),
            "player killed");
    require(countDroppedItem(world, Items::WHITE_BANNER) == 0 &&
                countDroppedItem(world, Items::BLACK_DYE) == 0 &&
                countDroppedItem(world, Items::GOLD_INGOT) == 0,
            "keepInventory=true does not drop transient Loom or carried items");
    require(countInvItem(session, Items::WHITE_BANNER) == 1 &&
                countInvItem(session, Items::BLACK_DYE) == 2 &&
                countInvItem(session, Items::GOLD_INGOT) == 4,
            "keepInventory=true returns transient Loom and carried items to inventory");

    // Verify Crafting Table + Beacon under keepInventory=true too via respawn + detach test.
    session.detachFromWorld();
  }

  // Also test Crafting Table + Beacon keepInventory=true on death in fresh session.
  {
    World world;
    buildFloor(world);
    world.rules.keepInventory = true;
    const Pos craftPos{4, 64, 4};
    world.setBlock(craftPos, Blocks::CRAFTING_TABLE.defaultState(), 3);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8502;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "KeepInvCraft");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::DIAMOND, 3));
    session.setGameMode(0);
    sendUseItemOn(session, data, craftPos);
    const int craftCid = session.openContainerId();
    // Crafting Table has 10 external slots (0 result, 1..9 grid), hotbar 0 = 10+27 = 37.
    sendContainerClick(session, data, craftCid, 37, 0, 0);
    sendContainerClick(session, data, craftCid, 1, 0, 0);
    require(session.playerEntity()->hurtServer(
                world, DamageSource::fromKind(DamageKind::Generic), 100.0f),
            "craft keepInventory player killed");
    require(countInvItem(session, Items::DIAMOND) == 3 &&
                countDroppedItem(world, Items::DIAMOND) == 0,
            "keepInventory=true returns Crafting Table items to inventory");
  }

  // Part B: keepInventory = false drops Loom/Cartography/Beacon items unless Curse of Vanishing.
  {
    World world;
    buildFloor(world);
    world.rules.keepInventory = false;
    const Pos loomPos{4, 64, 4};
    const Pos cartoPos{5, 64, 4};
    const Pos beaconPos{6, 64, 4};
    world.setBlock(loomPos, Blocks::LOOM.defaultState(), 3);
    world.setBlock(cartoPos, Blocks::CARTOGRAPHY_TABLE.defaultState(), 3);
    world.setBlock(beaconPos, Blocks::BEACON.defaultState(), 3);

    // Subcase B1: Loom with normal black_dye (dropped) + vanishing_curse paper? (white_banner doesn't normally take vanishing unless custom enchant component added).
    ItemStack vanishBanner = withItemEnchantment(
        itemStack(Items::WHITE_BANNER, 1), "minecraft:vanishing_curse", 1);
    {
      ServerOptions opts;
      opts.spawn = {4.5, 64.0, 5.5};
      opts.chunks = loadedChunks();
      opts.playerId = 8503;
      opts.spawnPlayerEntity = true;
      Session session(world, data, opts);
      joinPlayer(session, data, "DropLoom");
      sendCreativeSlotRaw(session, data, 36, vanishBanner);
      sendCreativeSlotRaw(session, data, 37, itemStack(Items::BLACK_DYE, 2));
      session.setGameMode(0);
      sendUseItemOn(session, data, loomPos);
      const int cid = session.openContainerId();
      sendContainerClick(session, data, cid, 31, 0, 0);
      sendContainerClick(session, data, cid, 0, 0, 0);
      sendContainerClick(session, data, cid, 32, 0, 0);
      sendContainerClick(session, data, cid, 1, 0, 0);
      require(session.playerEntity()->hurtServer(
                  world, DamageSource::fromKind(DamageKind::Generic), 100.0f),
              "loom victim killed");
      require(countDroppedItem(world, Items::BLACK_DYE) == 2,
              "keepInventory=false drops Loom normal item");
      require(countDroppedItem(world, Items::WHITE_BANNER) == 0 &&
                  countInvItem(session, Items::WHITE_BANNER) == 0,
              "keepInventory=false vanishes Loom Curse of Vanishing item");
    }

    // Subcase B2: Cartography Table with normal PAPER (slot 1) and Beacon with EMERALD (slot 0).
    {
      World worldB2;
      buildFloor(worldB2);
      worldB2.rules.keepInventory = false;
      worldB2.setBlock(cartoPos, Blocks::CARTOGRAPHY_TABLE.defaultState(), 3);
      ServerOptions opts;
      opts.spawn = {5.5, 64.0, 5.5};
      opts.chunks = loadedChunks();
      opts.playerId = 8504;
      opts.spawnPlayerEntity = true;
      Session session(worldB2, data, opts);
      joinPlayer(session, data, "DropCarto");
      sendCreativeSlotRaw(session, data, 36, itemStack(Items::PAPER, 5));
      session.setGameMode(0);
      sendUseItemOn(session, data, cartoPos);
      const int cid = session.openContainerId();
      // Cartography external=3 -> hotbar 0 = 3+27 = 30.
      sendContainerClick(session, data, cid, 30, 0, 0);
      sendContainerClick(session, data, cid, 1, 0, 0);
      require(session.playerEntity()->hurtServer(
                  worldB2, DamageSource::fromKind(DamageKind::Generic), 100.0f),
              "carto victim killed");
      require(countDroppedItem(worldB2, Items::PAPER) == 5,
              "keepInventory=false drops Cartography transient item");
    }
    {
      World worldB3;
      buildFloor(worldB3);
      worldB3.rules.keepInventory = false;
      worldB3.setBlock(beaconPos, Blocks::BEACON.defaultState(), 3);
      ServerOptions opts;
      opts.spawn = {6.5, 64.0, 5.5};
      opts.chunks = loadedChunks();
      opts.playerId = 8505;
      opts.spawnPlayerEntity = true;
      Session session(worldB3, data, opts);
      joinPlayer(session, data, "DropBeacon");
      sendCreativeSlotRaw(session, data, 36, itemStack(Items::EMERALD, 1));
      session.setGameMode(0);
      sendUseItemOn(session, data, beaconPos);
      const int cid = session.openContainerId();
      // Beacon external=1 -> hotbar 0 = 1+27 = 28.
      sendContainerClick(session, data, cid, 28, 0, 0);
      sendContainerClick(session, data, cid, 0, 0, 0);
      require(session.playerEntity()->hurtServer(
                  worldB3, DamageSource::fromKind(DamageKind::Generic), 100.0f),
              "beacon victim killed");
      require(countDroppedItem(worldB3, Items::EMERALD) == 1,
              "keepInventory=false drops Beacon payment item");
    }
  }

  // Part C: Alive disconnect (`detachFromWorld`) returns Crafting Table item before player detach.
  {
    World world;
    buildFloor(world);
    const Pos craftPos{4, 64, 4};
    world.setBlock(craftPos, Blocks::CRAFTING_TABLE.defaultState(), 3);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8506;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "DisconnectAlive");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::DIAMOND, 2));
    session.setGameMode(0);
    sendUseItemOn(session, data, craftPos);
    const int cid = session.openContainerId();
    sendContainerClick(session, data, cid, 37, 0, 0);
    sendContainerClick(session, data, cid, 1, 0, 0);
    session.detachFromWorld();
    require(countInvItem(session, Items::DIAMOND) == 2 &&
                countDroppedItem(world, Items::DIAMOND) == 0,
            "alive detachFromWorld returns Crafting Table items before detaching player");
  }
}

// ---------------------------------------------------------------------------
// Audit #13: >65535B NBT UTF-8 guards, depth 512 pass / 513 reject, NbtArena alignment
// ---------------------------------------------------------------------------
void testAudit13_NbtStringsArenaAndDepth512(const ProtocolData &data) {
  const std::string over65k(65536, 'z');
  const std::string max65k(65535, 'y');

  // nbt::writeNetworkAny & writeRoot reject > 65535 strings, accept 65535.
  require(throwsAny([&]() {
            (void)nbt::writeNetworkAny(nbt::Tag::makeString(over65k));
          }),
          "writeNetworkAny rejects 65536-byte TAG_String");
  require(nbt::writeNetworkAny(nbt::Tag::makeString(max65k)).size() == 65538,
          "writeNetworkAny encodes 65535-byte TAG_String cleanly");

  // Session nbtText / nbtTranslate & item writeWireTextComponent reject > 65535.
  World world;
  buildFloor(world);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = loadedChunks();
  opts.playerId = 8601;
  Session session(world, data, opts);
  joinPlayer(session, data, "StringGuard");
  require(throwsAny([&]() { session.sendSystemChat(over65k); }),
          "nbtText rejects >65535B string");
  require(throwsAny([&]() {
            session.sendCommandMessage(command::Message{"chat.type.text", {over65k}});
          }),
          "nbtTranslate rejects >65535B arg");

  ItemComponentData overNameComp;
  overNameComp.setCustomName(over65k);
  std::vector<std::pair<int, Writer>> encoded;
  require(throwsAny([&]() {
            encodeItemComponents(data.registry, overNameComp, encoded);
          }),
          "writeWireTextComponent rejects >65535B customName");

  // Depth 512 passes vs 513 rejected in nbt::writeRoot / nbt::parseRoot.
  auto makeNested = [](int depth) {
    nbt::Tag cur = nbt::Tag::makeInt(42);
    for (int i = 0; i < depth; ++i) {
      nbt::Tag parent = nbt::Tag::makeCompound();
      parent.asCompound().emplace("c", std::move(cur));
      cur = std::move(parent);
    }
    nbt::RootTag root{"Root", std::move(cur)};
    return root;
  };
  const auto bytes511 = nbt::writeRoot(makeNested(511));
  const auto parsed511 = nbt::parseRoot(bytes511);
  require(parsed511.value.isCompound(), "writeRoot/parseRoot 512 total depth passes");
  require(throwsAny([&]() { (void)nbt::writeRoot(makeNested(513)); }),
          "writeRoot rejects depth > 512");

  // Arena stress via parseRoot over hundreds of varied-length keys & nested slabs.
  {
    nbt::Tag bigCompound = nbt::Tag::makeCompound();
    for (int i = 0; i < 400; ++i) {
      std::string key = "k_" + std::to_string(i) + "_" +
                        std::string(static_cast<std::size_t>(i % 29), 'a');
      nbt::Tag sub = nbt::Tag::makeCompound();
      sub.asCompound().emplace("val", nbt::Tag::makeInt(i));
      bigCompound.asCompound().emplace(std::move(key), std::move(sub));
    }
    const auto bytes = nbt::writeRoot(nbt::RootTag{"ArenaStress", bigCompound});
    const auto parsed = nbt::parseRoot(bytes);
    require(parsed.value.isCompound() && parsed.value.asCompound().size() == 400,
            "NbtArena compound slab parsing preserves all 400 entries");
  }
}

// ---------------------------------------------------------------------------
// Audit #16: Non-player synchronizeEntityAfterMove + cross-dim transfer + metadata/rules null safety
// ---------------------------------------------------------------------------
void testAudit16_TeleportSyncAndMetadataPersistence() {
  World srcWorld;
  World dstWorld;
  buildFloor(srcWorld);
  buildFloor(dstWorld);

  auto pig = std::make_shared<LivingEntity>("minecraft:pig");
  pig->setPos(Vec3{4.5, 64.0, 4.5});
  pig->setOldPosAndRot();
  srcWorld.addEntity(pig);
  require(srcWorld.entities.size() == 1 && dstWorld.entities.empty(),
          "pig spawned in srcWorld");

  require(srcWorld.detachEntityForDimensionTransfer(pig),
          "detachEntityForDimensionTransfer succeeds for non-player");
  dstWorld.addEntity(pig);
  const Vec3 prevPos = pig->position;
  const Vec3 targetPos{20.5, 64.0, 20.5};
  pig->setPos(targetPos);
  pig->yaw = 90.0f;
  pig->pitch = 10.0f;
  pig->setYHeadRot(90.0f);
  pig->setOldPosAndRot();
  dstWorld.synchronizeEntityAfterMove(*pig, prevPos);
  require(srcWorld.entities.empty() && dstWorld.entities.size() == 1 &&
              pig->position.x == targetPos.x &&
              pig->position.y == targetPos.y &&
              pig->position.z == targetPos.z &&
              pig->boundingBox().minX < targetPos.x &&
              pig->boundingBox().maxX > targetPos.x,
          "non-player cross-dimension transfer updates AABB and chunk tracking");

  // Null/type-safe Data/Time inspection + metadata/gamerules persistence roundtrip.
  nbt::Tag emptyRoot = nbt::Tag::makeCompound();
  const nbt::Tag *missingData = emptyRoot.get("Data");
  require(missingData == nullptr, "missing Data tag is safely null");

  const auto tmpDir =
      std::filesystem::temp_directory_path() / "tuff_audit16_meta_test";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);

  require(ensureWorldDirectory(tmpDir, 42), "ensureWorldDirectory creates level.dat");
  WorldMetadata meta = loadWorldMetadata(tmpDir);
  setWorldMetadataTime(meta, 12345);
  setWorldMetadataWeather(meta, 0, 500, 200, true, false);
  setWorldMetadataDifficulty(meta, Difficulty::Hard);
  setWorldMetadataSpawn(meta, Pos{10, 70, -5});
  saveWorldMetadata(tmpDir, meta);

  WorldGameRules rules;
  rules.keepInventory = true;
  rules.advanceTime = false;
  saveWorldGameRules(tmpDir, rules);

  const WorldMetadata loadedMeta = loadWorldMetadata(tmpDir);
  const WorldGameRules loadedRules = loadWorldGameRules(gameRulesPath(tmpDir));
  require(loadedMeta.gameTime == 12345 && loadedMeta.raining &&
              loadedMeta.rainTime == 500 &&
              loadedMeta.difficulty == Difficulty::Hard &&
              loadedMeta.spawnPos == Pos{10, 70, -5},
          "level.dat metadata persists time/weather/difficulty/spawn");
  require(loadedRules.keepInventory && !loadedRules.advanceTime,
          "game_rules.dat roundtrip persists keepInventory and advanceTime");

  std::filesystem::remove_all(tmpDir);
}

// ---------------------------------------------------------------------------
// Audit P0-5: Disconnect / backpressure / normal quit save & menu return order
// ---------------------------------------------------------------------------
void testAuditP05_DisconnectSaveAndPlayerMenuReturnOrder(
    const ProtocolData &data) {
  auto countPlayerInv = [](const ServerPlayer &player, const Item &item) {
    int total = 0;
    for (const auto &st : player.inventory) {
      if (st.is(item))
        total += st.count;
    }
    return total;
  };
  auto countDropped = [](const World &world, const Item &item) {
    int total = 0;
    for (const auto &e : world.entities) {
      if (!e || e->isRemoved())
        continue;
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        if (ie->item.is(item))
          total += ie->item.count;
      }
    }
    return total;
  };

  const auto tmpDir =
      std::filesystem::temp_directory_path() / "tuff_audit_p05_leave_test";
  std::filesystem::remove_all(tmpDir);
  std::filesystem::create_directories(tmpDir);
  const PlayerDataStorage storage(tmpDir);

  // Subcase A: Server-initiated disconnect() returns open container + cursor items,
  // persists PlayerDataStorage & SessionProgression ONCE while playerEntity_ is
  // still valid, and subsequent detachFromWorld() is an idempotent no-op.
  {
    World world;
    buildFloor(world);
    const Pos craftPos{4, 64, 4};
    world.setBlock(craftPos, Blocks::CRAFTING_TABLE.defaultState(), 3);

    SessionProgression prog;
    prog.stats().increment(StatCategory::Mined, "minecraft:stone", 7);
    prog.recipeBook().add("minecraft:crafting_table");

    int leaveHookCalls = 0;
    int saveCalls = 0;
    bool playerSavedOnDisconnect = false;
    std::string savedUuid;

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8701;
    opts.spawnPlayerEntity = true;
    opts.onSessionLeave = [&](Session &s) {
      ++leaveHookCalls;
      if (playerSavedOnDisconnect)
        return;
      playerSavedOnDisconnect = true;
      ++saveCalls;
      auto p = s.playerEntity();
      require(p != nullptr,
              "P0-5 disconnect: playerEntity_ must still be bound during leave save");
      require(s.openContainerId() == 0 && s.carriedItem().empty(),
              "P0-5 disconnect: active container & cursor drained before leave save");
      savedUuid = PlayerDataStorage::formatUuid(p->uuid);
      const nbt::Tag recipeNbt = prog.saveRecipeBookNbt();
      storage.save(savedUuid, *p, s.currentDimensionId(), false, nullptr,
                   &recipeNbt);
      prog.saveForPlayer(tmpDir, savedUuid);
    };

    Session session(world, data, opts);
    joinPlayer(session, data, "P05Disconnect");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::DIAMOND, 4));
    sendCreativeSlotRaw(session, data, 37, itemStack(Items::EMERALD, 2));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Open Crafting Table: place emerald x2 in grid slot 1, pick diamond x4 onto cursor.
    sendUseItemOn(session, data, craftPos);
    const int cid = session.openContainerId();
    require(cid > 0, "P0-5 disconnect: crafting table opened");
    sendContainerClick(session, data, cid, 38, 0, 0); // hotbar 1 -> cursor
    sendContainerClick(session, data, cid, 1, 0, 0);  // cursor -> craft slot 1
    sendContainerClick(session, data, cid, 37, 0, 0); // hotbar 0 -> cursor
    require(!session.carriedItem().empty(),
            "P0-5 disconnect: cursor holds diamond stack before kick");

    session.disconnect("Kicked by server");
    // Simulate subsequent transport-close detach call: must remain idempotent.
    session.detachFromWorld();

    require(session.closed(), "P0-5 disconnect: session closed");
    require(session.playerEntity() == nullptr,
            "P0-5 disconnect: playerEntity_ detached after save");
    require(leaveHookCalls == 1 && saveCalls == 1,
            "P0-5 disconnect: onSessionLeave & save invoked exactly once");
    require(countDropped(world, Items::DIAMOND) == 0 &&
                countDropped(world, Items::EMERALD) == 0,
            "P0-5 disconnect: alive kick returns items instead of dropping");

    ServerPlayer reloaded(world, {0.0, 64.0, 0.0}, "P05Disconnect");
    const auto loaded = storage.load(savedUuid, reloaded);
    require(loaded.has_value(),
            "P0-5 disconnect: saved player .dat exists and loads");
    require(countPlayerInv(reloaded, Items::DIAMOND) == 4 &&
                countPlayerInv(reloaded, Items::EMERALD) == 2,
            "P0-5 disconnect: saved player data contains cursor & crafting items");

    SessionProgression reloadedProg;
    reloadedProg.loadForPlayer(tmpDir, savedUuid, &loaded->rawDocument.value);
    require(reloadedProg.stats().getValue(StatCategory::Mined,
                                          "minecraft:stone") == 7,
            "P0-5 disconnect: stats persisted on server-initiated disconnect");
    require(reloadedProg.recipeBook().contains("minecraft:crafting_table"),
            "P0-5 disconnect: recipe book persisted on server-initiated disconnect");
  }

  // Subcase B: Outbound backpressure kick still returns cursor items and saves
  // player inventory & progression ONCE before detaching playerEntity_.
  {
    World world;
    buildFloor(world);

    SessionProgression prog;
    prog.stats().increment(StatCategory::Custom, "minecraft:jump", 11);

    int leaveHookCalls = 0;
    int saveCalls = 0;
    bool playerSavedOnDisconnect = false;
    std::string savedUuid;

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8702;
    opts.spawnPlayerEntity = true;
    opts.unlimitedNetwork = false;
    opts.onSessionLeave = [&](Session &s) {
      ++leaveHookCalls;
      if (playerSavedOnDisconnect)
        return;
      playerSavedOnDisconnect = true;
      ++saveCalls;
      auto p = s.playerEntity();
      require(p != nullptr,
              "P0-5 backpressure: playerEntity_ still bound during leave save");
      savedUuid = PlayerDataStorage::formatUuid(p->uuid);
      const nbt::Tag recipeNbt = prog.saveRecipeBookNbt();
      storage.save(savedUuid, *p, s.currentDimensionId(), false, nullptr,
                   &recipeNbt);
      prog.saveForPlayer(tmpDir, savedUuid);
    };

    Session session(world, data, opts);
    joinPlayer(session, data, "P05Backpressure");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::NETHERITE_INGOT, 3));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Pick netherite_ingot onto cursor on player inventory (cid == 0).
    sendContainerClick(session, data, 0, 36, 0, 0);
    require(session.carriedItem().is(Items::NETHERITE_INGOT) &&
                session.carriedItem().count == 3,
            "P0-5 backpressure: cursor holds netherite_ingot x3");

    // Overflow outbound backlog (> maxQueuedOutputBytes = 16 MiB) without draining takeOutput().
    const std::string bigMsg(60000, 'b');
    const std::size_t maxIterations =
        (maxQueuedOutputBytes / bigMsg.size()) + 16;
    for (std::size_t i = 0; i < maxIterations && !session.closedByBackpressure();
         ++i)
      session.sendSystemChat(bigMsg);
    session.detachFromWorld();

    require(session.closedByBackpressure() && session.closed(),
            "P0-5 backpressure: outbound backlog triggered backpressure close");
    require(leaveHookCalls == 1 && saveCalls == 1,
            "P0-5 backpressure: onSessionLeave & save invoked exactly once");
    require(session.playerEntity() == nullptr,
            "P0-5 backpressure: playerEntity_ detached after save");

    ServerPlayer reloaded(world, {0.0, 64.0, 0.0}, "P05Backpressure");
    const auto loaded = storage.load(savedUuid, reloaded);
    require(loaded.has_value(),
            "P0-5 backpressure: saved player .dat loads cleanly");
    require(countPlayerInv(reloaded, Items::NETHERITE_INGOT) == 3,
            "P0-5 backpressure: cursor item returned & persisted before detach");
    SessionProgression reloadedProg;
    reloadedProg.loadForPlayer(tmpDir, savedUuid, &loaded->rawDocument.value);
    require(reloadedProg.stats().getValue(StatCategory::Custom,
                                          "minecraft:jump") == 11,
            "P0-5 backpressure: stats persisted before detach");
  }

  // Subcase C: Normal quit (transport EOF -> detachFromWorld) while holding BOTH
  // a cursor item AND a 2x2 crafting grid item on player inventory (cid == 0)
  // returns both into saved player data!
  {
    World world;
    buildFloor(world);

    int leaveHookCalls = 0;
    int saveCalls = 0;
    bool playerSavedOnDisconnect = false;
    std::string savedUuid;

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8703;
    opts.spawnPlayerEntity = true;
    opts.onSessionLeave = [&](Session &s) {
      ++leaveHookCalls;
      if (playerSavedOnDisconnect)
        return;
      playerSavedOnDisconnect = true;
      ++saveCalls;
      auto p = s.playerEntity();
      require(p != nullptr,
              "P0-5 normal quit: playerEntity_ bound during leave save");
      savedUuid = PlayerDataStorage::formatUuid(p->uuid);
      storage.save(savedUuid, *p, s.currentDimensionId(), false, nullptr,
                   nullptr);
    };

    Session session(world, data, opts);
    joinPlayer(session, data, "P05NormalQuit");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::GOLD_INGOT, 5));
    sendCreativeSlotRaw(session, data, 37, itemStack(Items::IRON_INGOT, 6));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Place gold_ingot x5 into 2x2 crafting grid slot 1, pick iron_ingot x6 onto cursor.
    sendContainerClick(session, data, 0, 36, 0, 0); // hotbar 0 -> cursor
    sendContainerClick(session, data, 0, 1, 0, 0);  // cursor -> 2x2 craft slot 1
    sendContainerClick(session, data, 0, 37, 0, 0); // hotbar 1 -> cursor
    require(session.openContainerId() == 0,
            "P0-5 normal quit: on player inventory (cid == 0)");
    require(session.carriedItem().is(Items::IRON_INGOT) &&
                session.carriedItem().count == 6,
            "P0-5 normal quit: cursor holds iron_ingot x6");
    require(session.inventory()[0].empty() && session.inventory()[1].empty(),
            "P0-5 normal quit: hotbar slots emptied into 2x2 grid & cursor");

    // Abrupt transport close without client sending container_close(0).
    session.detachFromWorld();
    session.detachFromWorld();

    require(leaveHookCalls == 1 && saveCalls == 1,
            "P0-5 normal quit: onSessionLeave & save invoked exactly once");
    require(session.carriedItem().empty(),
            "P0-5 normal quit: cursor drained on detach");
    require(countDropped(world, Items::GOLD_INGOT) == 0 &&
                countDropped(world, Items::IRON_INGOT) == 0,
            "P0-5 normal quit: items returned to inventory, not dropped");

    ServerPlayer reloaded(world, {0.0, 64.0, 0.0}, "P05NormalQuit");
    const auto loaded = storage.load(savedUuid, reloaded);
    require(loaded.has_value(), "P0-5 normal quit: saved player .dat loads");
    require(countPlayerInv(reloaded, Items::GOLD_INGOT) == 5 &&
                countPlayerInv(reloaded, Items::IRON_INGOT) == 6,
            "P0-5 normal quit: both 2x2 crafting grid and cursor items persisted");
  }

  // Subcase D (Wave 2 #1): Full inventory + unloaded chunk on disconnect must
  // NEVER silently clear cursor or 2x2 crafting grid items; leftovers are
  // preserved in unreturnedMenuItems() and survive save + restore.
  {
    World world;
    buildFloor(world);

    std::vector<ItemStack> savedLeftovers;
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8704;
    opts.spawnPlayerEntity = true;
    opts.onSessionLeave = [&](Session &s) {
      savedLeftovers = s.unreturnedMenuItems();
    };

    Session session(world, data, opts);
    joinPlayer(session, data, "P05UnloadedFull");

    // Put gold_ingot x5 in hotbar 0 -> 2x2 craft slot 1; iron_ingot x6 in hotbar 1 -> cursor.
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::GOLD_INGOT, 5));
    sendCreativeSlotRaw(session, data, 37, itemStack(Items::IRON_INGOT, 6));
    sendContainerClick(session, data, 0, 36, 0, 0);
    sendContainerClick(session, data, 0, 1, 0, 0);
    sendContainerClick(session, data, 0, 37, 0, 0);

    // Fill ALL 36 inventory slots (9..44 in player menu = 0..35 in inventory_) with STONE x64.
    for (int menuSlot = 9; menuSlot <= 44; ++menuSlot)
      sendCreativeSlotRaw(session, data, menuSlot, itemStack(Items::STONE, 64));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Teleport player into an UNLOADED chunk (chunk 25, 25) before disconnect!
    session.teleportPlayer({400.5, 64.0, 400.5}, 0.0f, 0.0f);
    require(!world.isChunkLoaded(25, 25),
            "Wave2 #1: destination chunk is unloaded");

    session.detachFromWorld();

    require(session.carriedItem().is(Items::IRON_INGOT) &&
                session.carriedItem().count == 6,
            "Wave2 #1: cursor stack preserved when inventory full & chunk unloaded");
    require(session.craftingGrid()[0].is(Items::GOLD_INGOT) &&
                session.craftingGrid()[0].count == 5,
            "Wave2 #1: 2x2 crafting stack preserved when inventory full & chunk unloaded");
    require(savedLeftovers.size() == 2,
            "Wave2 #1: onSessionLeave observes both unreturned leftovers");

    // Reconnect in loaded chunk with empty inventory and restore leftovers.
    ServerOptions opts2;
    opts2.spawn = {4.5, 64.0, 5.5};
    opts2.chunks = loadedChunks();
    opts2.playerId = 8705;
    opts2.spawnPlayerEntity = true;
    Session session2(world, data, opts2);
    joinPlayer(session2, data, "P05UnloadedFull");
    session2.restoreUnreturnedMenuItems(savedLeftovers);
    require(countPlayerInv(*session2.playerEntity(), Items::GOLD_INGOT) == 5 &&
                countPlayerInv(*session2.playerEntity(), Items::IRON_INGOT) == 6,
            "Wave2 #1: restoreUnreturnedMenuItems returns both persisted leftovers");
  }

  // Subcase E (Wave 2 #2): Inject a real player .dat write failure; verify
  // advancements & stats STILL save in separate try/catch blocks and the
  // failed .dat snapshot is retained for retry rather than dropped.
  {
    World world;
    buildFloor(world);

    SessionProgression prog;
    prog.stats().increment(StatCategory::Mined, "minecraft:diamond_ore", 9);

    bool datSaved = false;
    bool advSaved = false;
    bool statsSaved = false;
    std::shared_ptr<ServerPlayer> retainedSnapshot;
    std::string savedUuid;

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8706;
    opts.spawnPlayerEntity = true;
    opts.onSessionLeave = [&](Session &s) {
      auto p = s.playerEntity();
      require(p != nullptr, "Wave2 #2: player bound during leave save");
      savedUuid = PlayerDataStorage::formatUuid(p->uuid);
      try {
        const nbt::Tag recipeNbt = prog.saveRecipeBookNbt();
        storage.save(savedUuid, *p, s.currentDimensionId(), false, nullptr,
                     &recipeNbt);
        datSaved = true;
      } catch (...) {
        retainedSnapshot = p;
      }
      try {
        prog.advancements().saveToFile(
            PlayerAdvancements::advancementFilePath(tmpDir, savedUuid));
        advSaved = true;
      } catch (...) {
      }
      try {
        prog.stats().saveToFile(
            ServerStatsCounter::statsFilePath(tmpDir, savedUuid));
        statsSaved = true;
      } catch (...) {
      }
    };

    Session session(world, data, opts);
    joinPlayer(session, data, "P05SaveFailure");
    sendCreativeSlotRaw(session, data, 36, itemStack(Items::EMERALD, 12));
    session.setGameMode(0);
    (void)session.takeOutput();

    // Inject a real filesystem failure for `.dat` by creating a directory at the `.dat` path.
    const std::string preUuid =
        PlayerDataStorage::formatUuid(session.playerEntity()->uuid);
    const auto blockingPath = storage.playerFilePath(preUuid);
    std::filesystem::create_directories(blockingPath);

    session.disconnect("Save failure test");

    require(!datSaved && retainedSnapshot != nullptr,
            "Wave2 #2: .dat save failure caught and snapshot retained for retry");
    require(advSaved && statsSaved,
            "Wave2 #2: advancements & stats still saved despite .dat write failure");
    require(std::filesystem::exists(
                ServerStatsCounter::statsFilePath(tmpDir, preUuid)),
            "Wave2 #2: stats JSON exists on disk after .dat failure");

    // Clear the injected failure and retry saving the retained snapshot.
    std::filesystem::remove_all(blockingPath);
    storage.save(savedUuid, *retainedSnapshot, "minecraft:overworld", false,
                 nullptr, nullptr);
    ServerPlayer reloaded(world, {0.0, 64.0, 0.0}, "P05SaveFailure");
    const auto loaded = storage.load(savedUuid, reloaded);
    require(loaded.has_value() &&
                countPlayerInv(reloaded, Items::EMERALD) == 12,
            "Wave2 #2: retried .dat save persists full inventory cleanly");
  }

  std::filesystem::remove_all(tmpDir);
}

// ---------------------------------------------------------------------------
// Wave 2 #3 & #6: Separate `!food` / `!consumable` enforcement + MaceSmash
// death message + custom WorldClocks sync
// ---------------------------------------------------------------------------
void testAuditWave2_ConsumableFoodAndCrossCuttingHooks(
    const ProtocolData &data) {
  auto sendUseItem = [&](Session &session, int hand, int seq) {
    Writer w;
    w.varInt(hand);
    w.varInt(seq);
    w.f32(0.0f);
    w.f32(0.0f);
    session.receive(
        frame(data.packet("play", "serverbound", "use_item"), w.data));
    (void)session.takeOutput();
  };

  // Part A: `!minecraft:consumable` blocks eating start & completion;
  //         `!minecraft:food` keeps item consumable (even at full hunger!) without
  //         restoring hunger/saturation.
  {
    World world;
    buildFloor(world);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8710;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "ConsumableTester");
    session.setGameMode(0);
    (void)session.takeOutput();

    // 1. Apple with `!minecraft:consumable`: cannot start eating even when hungry.
    const ItemStack nonConsumableApple =
        withRemovedItemComponent(itemStack(Items::APPLE, 2),
                                 "minecraft:consumable");
    session.playerEntity()->setInventoryItem(0, nonConsumableApple);
    session.playerEntity()->foodData.foodLevel = 10;
    session.playerEntity()->foodData.saturationLevel = 0.0f;
    sendUseItem(session, 0, 1);
    require(!session.playerEntity()->isUsingItem(),
            "Wave2 #3: !minecraft:consumable prevents starting eat animation");
    for (int t = 0; t < 40; ++t) {
      world.tick();
      session.tick();
      (void)session.takeOutput();
    }
    require(session.inventory()[0].count == 2 &&
                session.playerEntity()->foodData.foodLevel == 10,
            "Wave2 #3: !minecraft:consumable apple is neither consumed nor restores food");

    // 2. Apple with `!minecraft:food` (still has `minecraft:consumable`):
    //    consumable even at FULL hunger (foodLevel == 20), and at foodLevel == 10
    //    consumes stack without adding nutrition/saturation!
    const ItemStack nonFoodApple =
        withRemovedItemComponent(itemStack(Items::APPLE, 2), "minecraft:food");
    session.playerEntity()->setInventoryItem(0, nonFoodApple);
    session.playerEntity()->foodData.foodLevel = 20;
    session.playerEntity()->foodData.saturationLevel = 0.0f;
    sendUseItem(session, 0, 2);
    require(session.playerEntity()->isUsingItem(),
            "Wave2 #3: !minecraft:food apple is still consumable even at full hunger");
    for (int t = 0; t < 35; ++t) {
      world.tick();
      session.tick();
      (void)session.takeOutput();
    }
    require(session.inventory()[0].count == 1,
            "Wave2 #3: !minecraft:food apple finishes consuming and decrements count");

    session.playerEntity()->foodData.foodLevel = 10;
    session.playerEntity()->foodData.saturationLevel = 0.0f;
    sendUseItem(session, 0, 3);
    require(session.playerEntity()->isUsingItem(),
            "Wave2 #3: !minecraft:food apple starts consuming when hungry too");
    for (int t = 0; t < 35; ++t) {
      world.tick();
      session.tick();
      (void)session.takeOutput();
    }
    require(session.inventory()[0].empty() &&
                session.playerEntity()->foodData.foodLevel == 10 &&
                session.playerEntity()->foodData.saturationLevel == 0.0f,
            "Wave2 #3: !minecraft:food apple consumes stack without restoring hunger");

    // 3. Control: normal apple restores 4 food when hungry.
    session.playerEntity()->setInventoryItem(0, itemStack(Items::APPLE, 2));
    session.playerEntity()->foodData.foodLevel = 10;
    session.playerEntity()->foodData.saturationLevel = 0.0f;
    sendUseItem(session, 0, 4);
    require(session.playerEntity()->isUsingItem(),
            "Wave2 #3: normal apple starts consuming when hungry");
    for (int t = 0; t < 35; ++t) {
      world.tick();
      session.tick();
      (void)session.takeOutput();
    }
    require(session.inventory()[0].count == 1 &&
                session.playerEntity()->foodData.foodLevel == 14,
            "Wave2 #3: normal apple restores hunger cleanly");
  }

  // Part B (Wave 2 #6): DamageKind::MaceSmash maps to `death.attack.mace_smash`.
  {
    World world;
    buildFloor(world);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 5.5};
    opts.chunks = loadedChunks();
    opts.playerId = 8711;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinPlayer(session, data, "MaceVictim");
    session.setGameMode(0);
    (void)session.takeOutput();

    require(session.playerEntity()->hurtServer(
                world, DamageSource::fromKind(DamageKind::MaceSmash), 100.0f),
            "Wave2 #6: player killed by MaceSmash");
    const auto packets = session.takeOutput();
    const int killPid =
        data.packet("play", "clientbound", "player_combat_kill");
    bool foundMaceSmashKey = false;
    for (const Bytes &pkt : packets) {
      std::size_t off = 0;
      const auto body = popFrameView(pkt, off);
      if (!body)
        continue;
      Reader r(*body);
      if (r.varInt() != killPid)
        continue;
      (void)r.varInt(); // player entity id
      const nbt::Tag msg = nbt::readNetworkAny(r.data.subspan(r.pos));
      if (const nbt::Tag *tr = msg.get("translate");
          tr && tr->isString() &&
          tr->asStringView() == "death.attack.mace_smash") {
        foundMaceSmashKey = true;
      }
    }
    require(foundMaceSmashKey,
            "Wave2 #6: player_combat_kill emits death.attack.mace_smash");
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    throw std::runtime_error("usage: audit_fixes_net_tests <protocol775_dir>");
  const ProtocolData data{std::filesystem::path(argv[1])};
  testAudit1_NetworkNbtAndTestInstanceBlock();
  testAudit2_ItemWireAndCreativeSlot(data);
  testAudit9_CanUseGameMasterBlocks(data);
  testAudit10_BundleItemSelectedBounds(data);
  testAudit11_BundleMenuClickClampAndEnchantCount(data);
  testAudit12_DeathKeepInventoryAndTransientDrops(data);
  testAudit13_NbtStringsArenaAndDepth512(data);
  testAudit16_TeleportSyncAndMetadataPersistence();
  testAuditP05_DisconnectSaveAndPlayerMenuReturnOrder(data);
  testAuditWave2_ConsumableFoodAndCrossCuttingHooks(data);
  std::cout << "audit_fixes_net_tests passed" << '\n';
  return 0;
}
