// JigsawBlockEntity / JigsawBlock / ServerboundSetJigsawBlockPacket /
// ServerboundJigsawGeneratePacket 行为断言。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/JigsawBlockEntity.java
//   * net/minecraft/world/level/block/JigsawBlock.java
//   * net/minecraft/world/level/levelgen/structure/templatesystem/StructureTemplate.java
//   * net/minecraft/network/protocol/game/ServerboundSetJigsawBlockPacket.java
//   * net/minecraft/network/protocol/game/ServerboundJigsawGeneratePacket.java
#include "tuff/network/jigsaw_packet.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/level/world.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

using namespace tuff;
using namespace tuff::net;

static_assert(!std::is_polymorphic_v<JigsawBlockEntity>,
              "JigsawBlockEntity must stay non-polymorphic");
static_assert(static_cast<int>(JigsawJointType::Rollable) == 0);
static_assert(static_cast<int>(JigsawJointType::Aligned) == 1);

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("jigsaw test failed: " + msg);
}

BlockState airState() { return Blocks::AIR.defaultState(); }

BlockState jigsawState(std::string_view orientation = "north_up") {
  return Blocks::JIGSAW.defaultState().with("orientation", orientation);
}

bool nbtEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asStringView() == b.asStringView();
  case 9: {
    if (a.listElementType() != b.listElementType() ||
        a.asList().size() != b.asList().size())
      return false;
    for (std::size_t i = 0; i < a.asList().size(); ++i)
      if (!nbtEqual(a.asList()[i], b.asList()[i]))
        return false;
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    auto ai = ca.begin();
    auto bi = cb.begin();
    for (; ai != ca.end(); ++ai, ++bi) {
      if (ai->first != bi->first || !nbtEqual(ai->second, bi->second))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return true;
  }
}

void loadArea(World &world) {
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);
}

std::shared_ptr<JigsawBlockEntity> placeJigsaw(World &world, Pos pos,
                                                std::string_view orientation) {
  world.setBlock(pos, jigsawState(orientation), 2);
  auto be = jigsawEntityAt(world, pos);
  require(be != nullptr, "jigsaw block entity created");
  be->cachedState = world.getBlock(pos);
  return be;
}

// ---------------------------------------------------------------------------
// 1. NBT：7 个字段 + 空状态字节恒等 + extraNbt + buildUpdateTag。
// ---------------------------------------------------------------------------
void testNbtRoundTrip() {
  const auto &desc = blockEntityTypeDesc(BlockEntityType::Jigsaw);
  require(desc.knownNbtFields.size() == 7, "seven jigsaw NBT fields");
  const Pos pos{3, 64, 7};
  const BlockState state = jigsawState("north_up");

  auto created = blockEntityCast<JigsawBlockEntity>(desc.create(pos, state));
  require(created != nullptr, "descriptor creates JigsawBlockEntity");
  require(created->type == BlockEntityType::Jigsaw, "type tag");
  require(created->name == "minecraft:empty" &&
              created->target == "minecraft:empty" &&
              created->pool == "minecraft:empty",
          "identifier defaults are minecraft:empty");
  require(created->finalState == "minecraft:air", "final_state default");
  require(created->joint == JigsawJointType::Rollable,
          "constructor joint default matches Java field init");
  require(created->placementPriority == 0 && created->selectionPriority == 0,
          "priority defaults");

  created->name = "test:name";
  created->target = "test:target";
  created->pool = "test:pool";
  created->finalState = "minecraft:diamond_block";
  created->joint = JigsawJointType::Aligned;
  created->placementPriority = -3;
  created->selectionPriority = 17;
  created->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  created->extraNbt->put("CustomUnknown", nbt::Tag::makeString("keep"));

  const nbt::Tag first = saveBlockEntityWithId(*created);
  for (std::string_view field : desc.knownNbtFields)
    require(first.get(std::string(field)) != nullptr,
            "field written: " + std::string(field));
  require(first.get("name")->asStringView() == "test:name", "name string");
  require(first.get("target")->asStringView() == "test:target", "target string");
  require(first.get("pool")->asStringView() == "test:pool", "pool string");
  require(first.get("final_state")->asStringView() == "minecraft:diamond_block",
          "final_state string");
  require(first.get("joint")->asStringView() == "aligned", "joint name");
  require(first.get("placement_priority")->isInteger() &&
              first.get("placement_priority")->asNumber() == -3,
          "placement priority int");
  require(first.get("selection_priority")->asNumber() == 17,
          "selection priority int");

  auto loaded = blockEntityCast<JigsawBlockEntity>(
      loadBlockEntityFromNbt(first, state));
  require(loaded != nullptr, "roundtrip reloads concrete entity");
  require(loaded->name == "test:name" && loaded->target == "test:target" &&
              loaded->pool == "test:pool" &&
              loaded->finalState == "minecraft:diamond_block",
          "strings roundtrip");
  require(loaded->joint == JigsawJointType::Aligned, "joint roundtrips");
  require(loaded->placementPriority == -3 && loaded->selectionPriority == 17,
          "priorities roundtrip");
  require(loaded->extraNbt && loaded->extraNbt->get("CustomUnknown") &&
              loaded->extraNbt->get("CustomUnknown")->asStringView() == "keep",
          "extraNbt preserved");
  require(nbtEqual(first, saveBlockEntityWithId(*loaded)),
          "save/load/save byte identity");

  // 空状态（airState，无 orientation 属性）：7 个键始终写出，往返恒等。
  auto empty = desc.create(pos, airState());
  auto emptyJigsaw = blockEntityCast<JigsawBlockEntity>(empty);
  require(emptyJigsaw != nullptr, "empty state is JigsawBlockEntity");
  const nbt::Tag emptyFirst = saveBlockEntityWithId(*empty);
  for (std::string_view field : desc.knownNbtFields)
    require(emptyFirst.get(std::string(field)) != nullptr,
            "empty state writes: " + std::string(field));
  require(emptyFirst.get("joint")->asStringView() == "rollable",
          "empty state joint default rollable");
  require(emptyFirst.get("placement_priority")->asNumber() == 0,
          "empty placement priority");
  const nbt::Tag emptySecond =
      saveBlockEntityWithId(*loadBlockEntityFromNbt(emptyFirst, Blocks::JIGSAW.defaultState()));
  require(nbtEqual(emptyFirst, emptySecond), "empty state byte identity");

  // 缺少 joint 时按 `getDefaultJointType(state)` 兜底：
  // 水平 front（north_up）-> ALIGNED；垂直 front（up_north）-> ROLLABLE。
  nbt::Tag withoutJoint = emptyFirst;
  withoutJoint.erase("joint");
  auto horizontal =
      blockEntityCast<JigsawBlockEntity>(
          loadBlockEntityFromNbt(withoutJoint, jigsawState("north_up")));
  require(horizontal->joint == JigsawJointType::Aligned,
          "missing joint defaults ALIGNED for horizontal front");
  auto vertical = blockEntityCast<JigsawBlockEntity>(
      loadBlockEntityFromNbt(withoutJoint, jigsawState("up_north")));
  require(vertical->joint == JigsawJointType::Rollable,
          "missing joint defaults ROLLABLE for vertical front");

  // getUpdateTag = saveCustomOnly。
  nbt::Tag updateTag = nbt::Tag::makeCompound();
  require(desc.buildUpdateTag(*loaded, updateTag),
          "buildUpdateTag returns true");
  for (std::string_view field : desc.knownNbtFields)
    require(updateTag.get(std::string(field)) != nullptr,
            "update tag carries: " + std::string(field));
  require(desc.clientSynced(), "jigsaw is client synced");

  // joint 名称映射。
  require(jigsawJointTypeName(JigsawJointType::Rollable) == "rollable" &&
              jigsawJointTypeName(JigsawJointType::Aligned) == "aligned",
          "joint serialized names");
  require(jigsawJointTypeFromName("unknown", JigsawJointType::Aligned) ==
              JigsawJointType::Aligned,
          "unknown joint falls back");

  // final_state 解析（含属性）与未知方块回退 air。
  require(blockStateFromString("minecraft:stone").is(Blocks::STONE),
          "blockStateFromString plain");
  require(blockStateFromString("minecraft:oak_stairs[facing=north]")
              .is(Blocks::OAK_STAIRS),
          "blockStateFromString with properties");
  require(blockStateFromString("test:not_a_block").is(Blocks::AIR),
          "unknown block falls back to air");
}

// ---------------------------------------------------------------------------
// 2. generate()：内存模板放置、keepJigsaws 与 final_state 替换。
// ---------------------------------------------------------------------------
void testGenerate() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  auto be = placeJigsaw(world, pos, "north_up");
  be->name = "test:name";
  be->target = "test:target";
  be->joint = JigsawJointType::Aligned;

  // pool 为空 / minecraft:empty / levels < 0：不生成（levels == 0 在 Java 允许放置起始件）。
  require(!be->generate(world, pos, 3, true), "empty pool returns false");
  be->pool = "";
  require(!be->generate(world, pos, 3, true), "blank pool returns false");
  be->pool = "test:missing";
  require(!be->generate(world, pos, 3, true), "missing template returns false");
  be->pool = "test:pool";
  require(!be->generate(world, pos, -2, true), "negative levels returns false");

  SavedStructureTemplate tpl;
  tpl.size = {2, 1, 1};
  tpl.blocks.push_back({Pos{0, 0, 0}, Blocks::STONE.defaultState()});
  tpl.blocks.push_back({Pos{1, 0, 0}, Blocks::GLASS.defaultState()});
  tpl.blocks.push_back({Pos{0, 1, 0}, Blocks::STRUCTURE_VOID.defaultState()});
  world.savedStructureTemplates["test:pool"] = tpl;

  // levels == 0 也放置起始模板。
  require(be->generate(world, pos, 0, true), "levels 0 places start template");
  require(world.getBlock(Pos{0, 64, -1}).is(Blocks::STONE),
          "levels 0 placed stone in front");

  // keepJigsaws = true：模板放在 front（north = -Z），jigsaw 方块保留。
  be->finalState = "minecraft:diamond_block";
  require(be->generate(world, pos, 2, true), "generate places template");
  require(world.getBlock(Pos{0, 64, -1}).is(Blocks::STONE),
          "template origin placed in front");
  require(world.getBlock(Pos{1, 64, -1}).is(Blocks::GLASS),
          "template second block placed");
  require(world.getBlock(Pos{0, 65, -1}).is(Blocks::AIR),
          "structure void skipped");
  require(world.getBlock(pos).is(Blocks::JIGSAW), "keepJigsaws keeps block");
  auto stillThere = jigsawEntityAt(world, pos);
  require(stillThere != nullptr, "keepJigsaws keeps block entity");

  // S3D-P1-38: keepJigsaws = false 仅替换生成模板件内的 jigsaw，不替换操作者自身的 jigsaw 方块。
  require(be->generate(world, pos, 2, false), "generate with keepJigsaws=false");
  require(world.getBlock(pos).is(Blocks::JIGSAW),
          "operator jigsaw block is preserved even when keepJigsaws=false");
  require(jigsawEntityAt(world, pos) != nullptr,
          "operator jigsaw block entity is preserved");

  // 垂直 front（up_north）在 +Y 方向放置。
  const Pos upPos{10, 64, 0};
  auto upBe = placeJigsaw(world, upPos, "up_north");
  upBe->pool = "test:pool";
  require(upBe->generate(world, upPos, 1, true), "vertical generate");
  require(world.getBlock(Pos{10, 65, 0}).is(Blocks::STONE),
          "vertical template placed above");
}

// ---------------------------------------------------------------------------
// 3. 数据包线格式（ID 58 / 27）。
// ---------------------------------------------------------------------------
void testPacketWire(const ProtocolData &data) {
  require(data.packet("play", "serverbound", "set_jigsaw_block") == 58,
          "set_jigsaw_block id is 58");
  require(data.packet("play", "serverbound", "jigsaw_generate") == 27,
          "jigsaw_generate id is 27");

  ServerboundSetJigsawBlockPacket packet;
  packet.pos = {-12, 70, 33};
  packet.name = "ns:name";
  packet.target = "ns:target";
  packet.pool = "ns:pool";
  packet.finalState = "minecraft:oak_stairs[facing=north]";
  packet.joint = JigsawJointType::Rollable;
  packet.selectionPriority = -7;
  packet.placementPriority = 123456;

  Writer out;
  writeServerboundSetJigsawBlockPacket(out, packet);
  Reader in(out.data);
  const auto decoded = readServerboundSetJigsawBlockPacket(in);
  require(decoded.pos == packet.pos, "packet pos");
  require(decoded.name == packet.name && decoded.target == packet.target &&
              decoded.pool == packet.pool,
          "packet identifiers");
  require(decoded.finalState == packet.finalState, "packet final state");
  require(decoded.joint == packet.joint, "packet joint");
  require(decoded.selectionPriority == packet.selectionPriority &&
              decoded.placementPriority == packet.placementPriority,
          "packet priorities");
  require(in.empty(), "set packet fully consumed");

  // 未知 joint 回退 ALIGNED（byName 缺省）。
  Writer raw;
  raw.position(Pos{1, 2, 3});
  raw.string("a:b");
  raw.string("a:c");
  raw.string("a:d");
  raw.string("minecraft:air");
  raw.string("bogus");
  raw.varInt(0);
  raw.varInt(0);
  Reader rawIn(raw.data);
  const auto fallback = readServerboundSetJigsawBlockPacket(rawIn);
  require(fallback.joint == JigsawJointType::Aligned,
          "unknown joint decodes to ALIGNED");

  // 尾部多余字节必须拒绝。
  Writer trailing = raw;
  trailing.u8(0);
  Reader trailingIn(trailing.data);
  bool threw = false;
  try {
    (void)readServerboundSetJigsawBlockPacket(trailingIn);
  } catch (const ProtocolError &) {
    threw = true;
  }
  require(threw, "trailing bytes rejected");

  ServerboundJigsawGeneratePacket generate;
  generate.pos = {-4, 12, 8};
  generate.levels = 20;
  generate.keepJigsaws = true;
  Writer generateOut;
  writeServerboundJigsawGeneratePacket(generateOut, generate);
  Reader generateIn(generateOut.data);
  const auto decodedGenerate = readServerboundJigsawGeneratePacket(generateIn);
  require(decodedGenerate.pos == generate.pos, "generate packet pos");
  require(decodedGenerate.levels == 20, "generate packet levels");
  require(decodedGenerate.keepJigsaws, "generate packet keepJigsaws");
  require(generateIn.empty(), "generate packet fully consumed");
}

// ---------------------------------------------------------------------------
// 4. Session 处理器（含权限检查）。
// ---------------------------------------------------------------------------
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

void joinPlayer(Session &session, const ProtocolData &data) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(frame(0, out.data));
  out = {};
  out.string("JigsawTester");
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
  (void)drainPackets(session);
  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)drainPackets(session);
}

ServerOptions defaultOptions() {
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 9301;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  opts.commandPermissionLevel = 2;
  return opts;
}

void testSessionHandlers(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 5};
  auto be = placeJigsaw(world, pos, "north_up");
  require(be != nullptr, "session fixture entity");

  ServerOptions opts = defaultOptions();
  Session session(world, data, opts);
  joinPlayer(session, data);

  ServerboundSetJigsawBlockPacket set;
  set.pos = pos;
  set.name = "test:session_name";
  set.target = "test:session_target";
  set.pool = "test:session_pool";
  set.finalState = "minecraft:gold_block";
  set.joint = JigsawJointType::Aligned;
  set.selectionPriority = 5;
  set.placementPriority = 9;
  Writer out;
  writeServerboundSetJigsawBlockPacket(out, set);
  session.receive(frame(data.packet("play", "serverbound", "set_jigsaw_block"),
                        out.data));
  (void)drainPackets(session);

  auto updated = jigsawEntityAt(world, pos);
  require(updated != nullptr, "handler keeps entity");
  require(updated->name == "test:session_name", "handler name");
  require(updated->target == "test:session_target", "handler target");
  require(updated->pool == "test:session_pool", "handler pool");
  require(updated->finalState == "minecraft:gold_block", "handler final state");
  require(updated->joint == JigsawJointType::Aligned, "handler joint");
  require(updated->selectionPriority == 5 &&
              updated->placementPriority == 9,
          "handler priorities");

  // jigsaw_generate：levels clamp + final_state 替换。
  SavedStructureTemplate tpl;
  tpl.size = {1, 1, 1};
  tpl.blocks.push_back({Pos{0, 0, 0}, Blocks::STONE.defaultState()});
  world.savedStructureTemplates["test:session_pool"] = tpl;

  ServerboundJigsawGeneratePacket generate;
  generate.pos = pos;
  generate.levels = 99; // clamp 到 20
  generate.keepJigsaws = false;
  Writer generateOut;
  writeServerboundJigsawGeneratePacket(generateOut, generate);
  session.receive(
      frame(data.packet("play", "serverbound", "jigsaw_generate"),
            generateOut.data));
  (void)drainPackets(session);
  require(world.getBlock(Pos{4, 64, 4}).is(Blocks::STONE),
          "handler places template in front");
  require(world.getBlock(pos).is(Blocks::JIGSAW),
          "handler preserves operator jigsaw block");
  require(jigsawEntityAt(world, pos) != nullptr,
          "handler keeps operator jigsaw entity");

  // 权限不足：两个包都被忽略。
  World otherWorld;
  otherWorld.loadChunk(0, 0);
  auto otherBe = placeJigsaw(otherWorld, pos, "north_up");
  otherBe->name = "test:untouched";
  otherBe->pool = "test:session_pool";
  ServerOptions low = defaultOptions();
  low.commandPermissionLevel = 1;
  low.playerId = 9302;
  Session lowSession(otherWorld, data, low);
  joinPlayer(lowSession, data);

  ServerboundSetJigsawBlockPacket lowSet = set;
  lowSet.name = "test:changed";
  Writer lowOut;
  writeServerboundSetJigsawBlockPacket(lowOut, lowSet);
  lowSession.receive(
      frame(data.packet("play", "serverbound", "set_jigsaw_block"),
            lowOut.data));
  (void)drainPackets(lowSession);
  auto untouched = jigsawEntityAt(otherWorld, pos);
  require(untouched != nullptr && untouched->name == "test:untouched",
          "low permission ignores set_jigsaw_block");

  Writer lowGenerateOut;
  writeServerboundJigsawGeneratePacket(lowGenerateOut, generate);
  lowSession.receive(
      frame(data.packet("play", "serverbound", "jigsaw_generate"),
            lowGenerateOut.data));
  (void)drainPackets(lowSession);
  require(!otherWorld.getBlock(Pos{4, 64, 4}).is(Blocks::STONE),
          "low permission ignores jigsaw_generate");
  require(otherWorld.getBlock(pos).is(Blocks::JIGSAW),
          "low permission keeps jigsaw block");
}

// ---------------------------------------------------------------------------
// 5. S3D-P1-38: 模板池按名称锚定起始件、支持 maxDepth==0、仅替换生成件内 jigsaw。
// ---------------------------------------------------------------------------
void testJigsawP1PoolGeneration() {
  const std::filesystem::path tempRoot =
      std::filesystem::temp_directory_path() / "tuff_jigsaw_p1_tests";
  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
  const auto poolDir =
      tempRoot / "data" / "test" / "worldgen" / "template_pool";
  const auto structDir = tempRoot / "data" / "test" / "structure";
  std::filesystem::create_directories(poolDir, ec);
  std::filesystem::create_directories(structDir, ec);

  {
    std::ofstream out(poolDir / "start.json");
    out << R"({
      "fallback": "minecraft:empty",
      "elements": [{
        "weight": 1,
        "element": {
          "element_type": "minecraft:single_pool_element",
          "location": "test:root_piece",
          "processors": "minecraft:empty",
          "projection": "rigid"
        }
      }]
    })";
  }
  {
    std::ofstream out(poolDir / "child.json");
    out << R"({
      "fallback": "minecraft:empty",
      "elements": [{
        "weight": 1,
        "element": {
          "element_type": "minecraft:single_pool_element",
          "location": "test:child_piece",
          "processors": "minecraft:empty",
          "projection": "rigid"
        }
      }]
    })";
  }

  // 构建 1x1x2 起始件：
  // (0,0,0): north_up jigsaw, name="test:anchor", final_state="minecraft:stone", pool="minecraft:empty"
  // (0,0,1): south_up jigsaw, name="test:out", target="test:in", pool="test:child", final_state="minecraft:gold_block"
  {
    World gen;
    setStructureStorageRoot(gen, tempRoot);
    gen.loadChunk(0, 0);
    auto a = placeJigsaw(gen, {0, 64, 0}, "north_up");
    a->name = "test:anchor";
    a->finalState = "minecraft:stone";
    a->pool = "minecraft:empty";
    auto b = placeJigsaw(gen, {0, 64, 1}, "south_up");
    b->name = "test:out";
    b->target = "test:in";
    b->pool = "test:child";
    b->finalState = "minecraft:gold_block";
    b->joint = JigsawJointType::Aligned;

    StructureSaveOptions sOpts;
    sOpts.name = "test:root_piece";
    sOpts.origin = {0, 64, 0};
    sOpts.size = {1, 1, 2};
    sOpts.writeToDisk = true;
    require(saveWorldStructureTemplate(gen, sOpts), "save root_piece");
    std::filesystem::copy_file(
        tempRoot / "generated" / "test" / "structures" / "root_piece.nbt",
        structDir / "root_piece.nbt",
        std::filesystem::copy_options::overwrite_existing, ec);
    setStructureStorageRoot(gen, std::nullopt);
  }
  // 构建 1x1x2 子件：
  // (0,0,0): north_up jigsaw, name="test:in", final_state="minecraft:emerald_block", pool="minecraft:empty"
  // (0,0,1): minecraft:diamond_block
  {
    World gen;
    setStructureStorageRoot(gen, tempRoot);
    gen.loadChunk(0, 0);
    auto c = placeJigsaw(gen, {0, 64, 0}, "north_up");
    c->name = "test:in";
    c->finalState = "minecraft:emerald_block";
    c->pool = "minecraft:empty";
    c->joint = JigsawJointType::Aligned;
    gen.setBlock({0, 64, 1}, Blocks::DIAMOND_BLOCK.defaultState(), 2);

    StructureSaveOptions sOpts;
    sOpts.name = "test:child_piece";
    sOpts.origin = {0, 64, 0};
    sOpts.size = {1, 1, 2};
    sOpts.writeToDisk = true;
    require(saveWorldStructureTemplate(gen, sOpts), "save child_piece");
    std::filesystem::copy_file(
        tempRoot / "generated" / "test" / "structures" / "child_piece.nbt",
        structDir / "child_piece.nbt",
        std::filesystem::copy_options::overwrite_existing, ec);
    setStructureStorageRoot(gen, std::nullopt);
  }

  // 1) levels == 0，操作者朝向 up_north（与起始锚点 north_up 并不反向）：
  // 仍按名称锚定到 pos.relative(Up)，不展开子件，且不替换操作者方块自身。
  {
    World w;
    loadArea(w);
    setJigsawTemplatePoolRoot(w, tempRoot);
    const Pos opPos{4, 64, 4};
    auto op = placeJigsaw(w, opPos, "up_north");
    op->pool = "test:start";
    op->target = "test:anchor";
    op->finalState = "minecraft:iron_block";
    require(op->generate(w, opPos, 0, false),
            "levels=0 places start piece anchored by target name");
    require(w.getBlock(opPos).is(Blocks::JIGSAW),
            "operator jigsaw is never replaced by keepJigsaws=false");
    require(w.getBlock(Pos{4, 65, 4}).is(Blocks::STONE),
            "anchor jigsaw inside root piece placed at pos.relative(front) and replaced with final_state");
    bool foundGold = false;
    bool foundDiamond = false;
    for (int x = 0; x <= 8; ++x)
      for (int z = 0; z <= 8; ++z) {
        if (w.getBlock({x, 65, z}).is(Blocks::GOLD_BLOCK))
          foundGold = true;
        if (w.getBlock({x, 65, z}).is(Blocks::DIAMOND_BLOCK))
          foundDiamond = true;
      }
    require(foundGold, "root piece second block replaced with final_state gold_block");
    require(!foundDiamond, "levels=0 does not expand child pool");
    setJigsawTemplatePoolRoot(w, std::nullopt);
  }

  // 2) levels == 1，keepJigsaws == false：展开子件，所有模板内 jigsaw 替换为 final_state，操作者保持不变。
  {
    World w;
    loadArea(w);
    setJigsawTemplatePoolRoot(w, tempRoot);
    const Pos opPos{4, 64, 4};
    auto op = placeJigsaw(w, opPos, "up_north");
    op->pool = "test:start";
    op->target = "test:anchor";
    op->finalState = "minecraft:iron_block";
    require(op->generate(w, opPos, 1, false),
            "levels=1 expands child piece from start piece");
    require(w.getBlock(opPos).is(Blocks::JIGSAW),
            "operator jigsaw preserved at levels=1");
    require(w.getBlock(Pos{4, 65, 4}).is(Blocks::STONE),
            "root anchor replaced with stone");
    bool foundGold = false;
    bool foundEmerald = false;
    bool foundDiamond = false;
    for (int x = 0; x <= 10; ++x)
      for (int z = 0; z <= 10; ++z) {
        const BlockState st = w.getBlock({x, 65, z});
        if (st.is(Blocks::GOLD_BLOCK))
          foundGold = true;
        if (st.is(Blocks::EMERALD_BLOCK))
          foundEmerald = true;
        if (st.is(Blocks::DIAMOND_BLOCK))
          foundDiamond = true;
      }
    require(foundGold && foundEmerald && foundDiamond,
            "child piece attached and all generated jigsaws replaced with final_state");
    setJigsawTemplatePoolRoot(w, std::nullopt);
  }

  std::filesystem::remove_all(tempRoot, ec);
}

void testSkeletonRemoval() {
  require(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Jigsaw),
          "jigsaw no longer skeleton");
  require(blockEntityCast<SkeletonBlockEntity>(
              blockEntityTypeDesc(BlockEntityType::Jigsaw)
                  .create({0, 0, 0}, airState())
                  .get()) == nullptr,
          "jigsaw descriptor creates concrete entity, not skeleton");
  const auto &desc = blockEntityTypeDesc(BlockEntityType::Jigsaw);
  require(desc.create != nullptr && desc.saveAdditional != nullptr &&
              desc.loadAdditional != nullptr,
          "storage descriptor callbacks installed");
  require(desc.clientSynced() && desc.buildUpdateTag != nullptr,
          "jigsaw binds buildUpdateTag");
}

} // namespace

int main(int argc, char **argv) {
  testNbtRoundTrip();
  testGenerate();
  testJigsawP1PoolGeneration();
  testSkeletonRemoval();
  if (argc >= 2) {
    const ProtocolData data{std::filesystem::path(argv[1])};
    testPacketWire(data);
    testSessionHandlers(data);
  }
  std::cout << "jigsaw tests passed\n";
  return 0;
}
