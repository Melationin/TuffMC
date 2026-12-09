// StructureBlockEntity / StructureBlock / ServerboundSetStructureBlockPacket 行为断言。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/StructureBlockEntity.java
//   * net/minecraft/world/level/block/StructureBlock.java
//   * net/minecraft/world/level/block/state/properties/StructureMode.java
//   * net/minecraft/network/protocol/game/ServerboundSetStructureBlockPacket.java
#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/structure_block_packet.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <array>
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
#include <vector>

using namespace tuff;
using namespace tuff::net;

static_assert(!std::is_polymorphic_v<StructureBlockEntity>,
              "StructureBlockEntity must stay non-polymorphic");
static_assert(static_cast<int>(StructureMode::Save) == 0);
static_assert(static_cast<int>(StructureMode::Load) == 1);
static_assert(static_cast<int>(StructureMode::Corner) == 2);
static_assert(static_cast<int>(StructureMode::Data) == 3);
static_assert(static_cast<int>(StructureMirror::None) == 0);
static_assert(static_cast<int>(StructureMirror::LeftRight) == 1);
static_assert(static_cast<int>(StructureMirror::FrontBack) == 2);
static_assert(static_cast<int>(StructureRotation::None) == 0);
static_assert(static_cast<int>(StructureRotation::Clockwise90) == 1);
static_assert(static_cast<int>(StructureRotation::Clockwise180) == 2);
static_assert(static_cast<int>(StructureRotation::Counterclockwise90) == 3);

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("Structure block test failed: " + msg);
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

std::shared_ptr<StructureBlockEntity> placeStructureBlock(World &world, Pos pos,
                                                          StructureMode mode) {
  const char *modeName = mode == StructureMode::Save      ? "save"
                         : mode == StructureMode::Load    ? "load"
                         : mode == StructureMode::Corner  ? "corner"
                                                          : "data";
  world.setBlock(pos,
                 Blocks::STRUCTURE_BLOCK.defaultState().with("mode", modeName),
                 2);
  auto be = structureBlockEntityAt(world, pos);
  require(be != nullptr, "structure block entity created");
  be->mode = mode;
  be->cachedState = world.getBlock(pos);
  return be;
}

// ---------------------------------------------------------------------------
// 1. NBT：19 个字段 + 空状态字节恒等 + extraNbt + buildUpdateTag。
// ---------------------------------------------------------------------------
void testNbtRoundTrip() {
  const auto &desc = blockEntityTypeDesc(BlockEntityType::StructureBlock);
  const Pos pos{3, 64, 7};
  const BlockState structureState = Blocks::STRUCTURE_BLOCK.defaultState();

  auto created = blockEntityCast<StructureBlockEntity>(
      desc.create(pos, structureState));
  require(created != nullptr, "descriptor creates StructureBlockEntity");
  require(created->type == BlockEntityType::StructureBlock, "type tag");
  require(created->mode == StructureMode::Load,
          "constructor follows blockstate mode (LOAD)");
  require(created->structureName.empty() && created->author.empty() &&
              created->metadata.empty(),
          "string defaults");
  require(created->structurePos == Pos{0, 1, 0}, "structurePos default");
  require(created->structureSize == Pos{0, 0, 0}, "structureSize default");
  require(created->ignoreEntities && created->showBoundingBox &&
              !created->strict && !created->powered && !created->showAir,
          "boolean defaults");
  require(created->integrity == 1.0F && created->seed == 0, "number defaults");

  created->structureName = "test:demo";
  created->author = "Tester";
  created->metadata = "meta";
  created->structurePos = {-5, 2, 9};
  created->structureSize = {12, 7, 3};
  created->rotation = StructureRotation::Clockwise180;
  created->mirror = StructureMirror::FrontBack;
  created->mode = StructureMode::Save;
  created->ignoreEntities = false;
  created->strict = true;
  created->powered = true;
  created->showAir = true;
  created->showBoundingBox = false;
  created->integrity = 0.25F;
  created->seed = -1234567890123LL;
  created->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  created->extraNbt->put("CustomUnknown", nbt::Tag::makeString("keep"));

  const nbt::Tag first = saveBlockEntityWithId(*created);
  for (std::string_view field : desc.knownNbtFields)
    require(first.get(std::string(field)) != nullptr,
            "field written: " + std::string(field));
  require(first.get("mode")->asStringView() == "SAVE", "mode legacy name");
  require(first.get("rotation")->asStringView() == "CLOCKWISE_180",
          "rotation legacy name");
  require(first.get("mirror")->asStringView() == "FRONT_BACK",
          "mirror legacy name");

  auto loaded = blockEntityCast<StructureBlockEntity>(
      loadBlockEntityFromNbt(first, structureState));
  require(loaded != nullptr, "roundtrip reloads concrete entity");
  require(loaded->structureName == "test:demo" && loaded->author == "Tester" &&
              loaded->metadata == "meta",
          "strings roundtrip");
  require(loaded->structurePos == Pos{-5, 2, 9} &&
              loaded->structureSize == Pos{12, 7, 3},
          "positions/sizes roundtrip");
  require(loaded->rotation == StructureRotation::Clockwise180 &&
              loaded->mirror == StructureMirror::FrontBack &&
              loaded->mode == StructureMode::Save,
          "enums roundtrip");
  require(!loaded->ignoreEntities && loaded->strict && loaded->powered &&
              loaded->showAir && !loaded->showBoundingBox,
          "flags roundtrip");
  require(loaded->integrity == 0.25F &&
              loaded->seed == -1234567890123LL,
          "numbers roundtrip");
  require(loaded->extraNbt && loaded->extraNbt->get("CustomUnknown") &&
              loaded->extraNbt->get("CustomUnknown")->asStringView() == "keep",
          "extraNbt preserved");
  require(nbtEqual(first, saveBlockEntityWithId(*loaded)),
          "save/load/save byte identity");

  // 空状态（airState，无 mode 属性）默认 DATA，且 19 键全部写出的往返恒等。
  auto empty = desc.create(pos, airState());
  require(blockEntityCast<StructureBlockEntity>(empty) != nullptr,
          "empty state is StructureBlockEntity");
  require(blockEntityCast<StructureBlockEntity>(empty)->mode ==
              StructureMode::Data,
          "empty state defaults DATA");
  const nbt::Tag emptyFirst = saveBlockEntityWithId(*empty);
  auto emptyLoaded =
      loadBlockEntityFromNbt(emptyFirst, Blocks::STRUCTURE_BLOCK.defaultState());
  const nbt::Tag emptySecond = saveBlockEntityWithId(*emptyLoaded);
  require(nbtEqual(emptyFirst, emptySecond), "empty state byte identity");
  require(emptyFirst.get("name")->asStringView().empty(), "empty name");
  require(emptyFirst.get("posY")->asNumber() == 1, "default posY 1");
  require(emptyFirst.get("ignoreEntities")->asNumber() == 1,
          "default ignoreEntities");
  require(emptyFirst.get("showboundingbox")->asNumber() == 1,
          "default showboundingbox");
  require(emptyFirst.get("integrity")->asReal() == 1.0, "default integrity");

  // NBT 载入时的 clamp。
  nbt::Tag clamped = emptyFirst;
  clamped.put("posX", nbt::Tag::makeInt(999));
  clamped.put("sizeY", nbt::Tag::makeInt(-5));
  clamped.put("integrity", nbt::Tag::makeFloat(8.0F));
  auto clampedBe = blockEntityCast<StructureBlockEntity>(
      loadBlockEntityFromNbt(clamped, structureState));
  require(clampedBe->structurePos.x == 48, "pos clamp");
  require(clampedBe->structureSize.y == 0, "size clamp");
  require(clampedBe->integrity == 1.0F, "integrity clamp");

  // getUpdateTag = saveCustomOnly。
  nbt::Tag updateTag = nbt::Tag::makeCompound();
  require(desc.buildUpdateTag(*loaded, updateTag), "buildUpdateTag returns true");
  require(updateTag.get("name") && updateTag.get("mode") &&
              updateTag.get("seed"),
          "buildUpdateTag carries saveAdditional fields");
  require(desc.clientSynced(), "StructureBlock is client synced");
}

// ---------------------------------------------------------------------------
// 2. detectSize：两个同名 CORNER 方块。
// ---------------------------------------------------------------------------
void testDetectSize() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  auto be = placeStructureBlock(world, pos, StructureMode::Save);
  be->structureName = "test:corners";

  auto cornerA = placeStructureBlock(world, {-3, 64, -3}, StructureMode::Corner);
  cornerA->structureName = "test:corners";
  auto cornerB = placeStructureBlock(world, {3, 67, 3}, StructureMode::Corner);
  cornerB->structureName = "test:corners";
  // 不同名字的角落必须被忽略。
  auto foreign = placeStructureBlock(world, {10, 64, 10}, StructureMode::Corner);
  foreign->structureName = "test:other";

  require(be->detectSize(world, pos), "detectSize succeeds");
  require(be->structurePos == Pos{-2, 1, -2}, "detected offset");
  require(be->structureSize == Pos{5, 2, 5}, "detected size");

  // S3D-P1-35: 标准单角布局（SAVE 自身作为第二角点）与全高度垂直扫描（跨度 > 80）。
  auto another = placeStructureBlock(world, {0, 64, 0}, StructureMode::Save);
  another->structureName = "test:single";
  auto onlyFlat = placeStructureBlock(world, {10, 64, 10}, StructureMode::Corner);
  onlyFlat->structureName = "test:single";
  // 同高度 deltaY == 0 <= 1 仍应拒绝。
  require(!another->detectSize(world, {0, 64, 0}),
          "single corner on same Y plane has deltaY <= 1");
  world.setBlock({10, 64, 10}, Blocks::AIR.defaultState(), 2);

  auto only3d = placeStructureBlock(world, {6, 68, 5}, StructureMode::Corner);
  only3d->structureName = "test:single";
  require(another->detectSize(world, {0, 64, 0}),
          "standard one-corner layout uses SAVE position as second corner");
  require(another->structurePos == Pos{1, 1, 1}, "one-corner detected offset");
  require(another->structureSize == Pos{5, 3, 4}, "one-corner detected size");
  world.setBlock({6, 68, 5}, Blocks::AIR.defaultState(), 2);

  // 垂直距离 104 格（> 80）仍在世界构建高度内，必须被扫描到。
  auto deepCorner =
      placeStructureBlock(world, {4, -40, 4}, StructureMode::Corner);
  deepCorner->structureName = "test:single";
  require(another->detectSize(world, {0, 64, 0}),
          "detectSize scans full build height beyond +-80 vertically");
  require(another->structurePos == Pos{1, -103, 1},
          "full-height detected offset");
  require(another->structureSize == Pos{3, 103, 3},
          "full-height detected size");
  world.setBlock({4, -40, 4}, Blocks::AIR.defaultState(), 2);

  // 0 个匹配角落时失败。
  require(!another->detectSize(world, {0, 64, 0}),
          "detectSize fails with zero matching corners");

  // 非 SAVE 模式直接失败。
  auto loadBe = placeStructureBlock(world, {20, 64, 0}, StructureMode::Load);
  loadBe->structureName = "test:corners";
  require(!loadBe->detectSize(world, {20, 64, 0}),
          "detectSize requires SAVE mode");
}

// ---------------------------------------------------------------------------
// 3. saveStructure + loadStructure：STRUCTURE_VOID、Clockwise90、红石上升沿。
// ---------------------------------------------------------------------------
void testSaveAndLoad() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  auto be = placeStructureBlock(world, pos, StructureMode::Save);
  be->structureName = "test:template";
  be->author = "Author";
  be->structurePos = {1, 0, 1};
  be->structureSize = {2, 1, 2};

  const Pos origin{1, 64, 1};
  world.setBlock(origin, Blocks::STONE.defaultState(), 2);
  world.setBlock(Pos{origin.x + 1, origin.y, origin.z},
                 Blocks::STRUCTURE_VOID.defaultState(), 2);
  world.setBlock(Pos{origin.x, origin.y, origin.z + 1},
                 Blocks::GLASS.defaultState(), 2);
  world.setBlock(Pos{origin.x + 1, origin.y, origin.z + 1},
                 Blocks::DIRT.defaultState(), 2);

  require(be->saveStructure(world, pos), "saveStructure succeeds");
  auto it = world.savedStructureTemplates.find("test:template");
  require(it != world.savedStructureTemplates.end(), "template stored");
  require(it->second.size == Pos{2, 1, 2}, "template size");
  require(it->second.blocks.size() == 4, "template captures all blocks");
  require(it->second.author == "Author", "template author");

  // 放置：结构空位跳过，不覆盖目标位置原有方块。
  be->structurePos = {10, 0, 10};
  be->rotation = StructureRotation::None;
  const Pos placeOrigin{10, 64, 10};
  world.setBlock(Pos{placeOrigin.x + 1, placeOrigin.y, placeOrigin.z},
                 Blocks::DIAMOND_BLOCK.defaultState(), 2);
  require(be->loadStructure(world, pos, true), "loadStructure places blocks");
  require(world.getBlock(placeOrigin).is(Blocks::STONE), "stone placed");
  require(world.getBlock(Pos{placeOrigin.x + 1, placeOrigin.y, placeOrigin.z})
              .is(Blocks::DIAMOND_BLOCK),
          "STRUCTURE_VOID does not overwrite");
  require(world.getBlock(Pos{placeOrigin.x, placeOrigin.y, placeOrigin.z + 1})
              .is(Blocks::GLASS),
          "glass placed");
  require(world.getBlock(Pos{placeOrigin.x + 1, placeOrigin.y,
                             placeOrigin.z + 1})
              .is(Blocks::DIRT),
          "dirt placed");
  require(be->structureSize == Pos{2, 1, 2}, "load updates size");

  // Clockwise90：local (1,0,0) -> (0,0,1)。
  be->structurePos = {20, 0, 10};
  be->rotation = StructureRotation::Clockwise90;
  const Pos rotatedOrigin{20, 64, 10};
  require(be->loadStructure(world, pos, true), "rotated load succeeds");
  require(world.getBlock(rotatedOrigin).is(Blocks::STONE),
          "rotation keeps origin");
  require(world.getBlock(Pos{rotatedOrigin.x, rotatedOrigin.y,
                             rotatedOrigin.z + 1})
              .is(Blocks::STRUCTURE_VOID) == false,
          "structure void not placed under rotation");
  // 结构空位对应的旋转目标被跳过，玻璃从 (0,0,1) 旋转到 (-1,0,0)。
  require(world.getBlock(Pos{rotatedOrigin.x - 1, rotatedOrigin.y,
                             rotatedOrigin.z})
              .is(Blocks::GLASS),
          "clockwise90 rotates +Z to -X");
  require(world.getBlock(Pos{rotatedOrigin.x - 1, rotatedOrigin.y,
                             rotatedOrigin.z + 1})
              .is(Blocks::DIRT),
          "clockwise90 rotates (1,1) to (-1,1)");

  // loadStructure(false) 只更新尺寸。
  be->structurePos = {30, 0, 10};
  be->structureSize = {0, 0, 0};
  require(be->loadStructure(world, pos, false), "load info succeeds");
  require(be->structureSize == Pos{2, 1, 2}, "load info only updates size");
  require(!world.getBlock(Pos{30, 64, 10}).is(Blocks::STONE),
          "load info does not place blocks");

  be->structureName = "test:does_not_exist";
  require(!be->loadStructure(world, pos, true), "missing template is false");
  be->structureName = "test:template";
}

void testRedstoneTrigger() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  auto be = placeStructureBlock(world, pos, StructureMode::Save);
  be->structureName = "test:redstone";
  be->structurePos = {1, 0, 1};
  be->structureSize = {1, 1, 1};
  world.setBlock(Pos{1, 64, 1}, Blocks::STONE.defaultState(), 2);

  const BlockState state = world.getBlock(pos);
  const Block &block = Blocks::STRUCTURE_BLOCK;
  require(block.behaviours().neighborChanged != nullptr,
          "structure block binds neighborChanged");

  // 无信号：不保存。
  block.neighborChanged(world, pos, state, BlockRef(block), false);
  require(world.savedStructureTemplates.find("test:redstone") ==
              world.savedStructureTemplates.end(),
          "no signal no save");

  // 上升沿：保存一次并把 powered 置 true。
  world.rawSetBlock(pos.relative(Direction::Up),
                    Blocks::REDSTONE_BLOCK.defaultState());
  block.neighborChanged(world, pos, state, BlockRef(block), false);
  require(be->powered, "rising edge sets powered");
  require(world.savedStructureTemplates.find("test:redstone") !=
              world.savedStructureTemplates.end(),
          "rising edge triggers save");

  // 下降沿：清 powered，不再保存。
  world.rawSetBlock(pos.relative(Direction::Up), Blocks::AIR.defaultState());
  block.neighborChanged(world, pos, state, BlockRef(block), false);
  require(!be->powered, "falling edge clears powered");

  // LOAD 模式的上升沿执行放置。
  const Pos loadPos{10, 64, 0};
  auto loadBe = placeStructureBlock(world, loadPos, StructureMode::Load);
  loadBe->structureName = "test:redstone";
  loadBe->structurePos = {0, 0, 0};
  world.rawSetBlock(loadPos.relative(Direction::Up),
                    Blocks::REDSTONE_BLOCK.defaultState());
  const BlockState loadState = world.getBlock(loadPos);
  block.neighborChanged(world, loadPos, loadState, BlockRef(block), false);
  require(loadBe->powered, "load rising edge sets powered");
  require(world.getBlock(Pos{10, 64, 0}).is(Blocks::STONE),
          "load rising edge places structure");
}

// ---------------------------------------------------------------------------
// 4. 数据包线格式 + Session 处理器。
// ---------------------------------------------------------------------------
void testPacketWire() {
  ServerboundSetStructureBlockPacket packet;
  packet.pos = {-12, 70, 33};
  packet.updateType = StructureUpdateType::LoadArea;
  packet.mode = StructureMode::Corner;
  packet.name = "ns:path";
  packet.offset = {-48, 48, 7};
  packet.size = {0, 48, 9};
  packet.mirror = StructureMirror::FrontBack;
  packet.rotation = StructureRotation::Counterclockwise90;
  packet.data = "metadata";
  packet.ignoreEntities = false;
  packet.strict = true;
  packet.showAir = true;
  packet.showBoundingBox = false;
  packet.integrity = 0.5F;
  packet.seed = -9000000000LL;

  Writer out;
  writeServerboundSetStructureBlockPacket(out, packet);
  Reader in(out.data);
  const auto decoded = readServerboundSetStructureBlockPacket(in);
  require(decoded.pos == packet.pos, "packet pos");
  require(decoded.updateType == packet.updateType, "packet updateType");
  require(decoded.mode == packet.mode, "packet mode");
  require(decoded.name == packet.name, "packet name");
  require(decoded.offset == packet.offset, "packet offset");
  require(decoded.size == packet.size, "packet size");
  require(decoded.mirror == packet.mirror, "packet mirror");
  require(decoded.rotation == packet.rotation, "packet rotation");
  require(decoded.data == packet.data, "packet data");
  require(!decoded.ignoreEntities && decoded.strict && decoded.showAir &&
              !decoded.showBoundingBox,
          "packet flags");
  require(decoded.integrity == packet.integrity, "packet integrity");
  require(decoded.seed == packet.seed, "packet seed");
  require(in.empty(), "packet fully consumed");

  // 越界值在解码时 clamp。
  Writer raw;
  raw.position(Pos{0, 0, 0});
  raw.varInt(0);
  raw.varInt(0);
  raw.string("x");
  raw.u8(0xF0); // -16 as i8
  raw.u8(0xFF); // -1
  raw.u8(0x80); // -128
  raw.u8(0xFE); // -2
  raw.u8(0x7F); // 127
  raw.u8(0xFF); // -1
  raw.varInt(0);
  raw.varInt(0);
  raw.string("");
  raw.f32(5.0F);
  raw.varLong(0);
  raw.u8(0);
  Reader rawIn(raw.data);
  const auto clamped = readServerboundSetStructureBlockPacket(rawIn);
  require(clamped.offset == Pos{-16, -1, -48}, "offset clamp");
  require(clamped.size == Pos{0, 48, 0}, "size clamp");
  require(clamped.integrity == 1.0F, "integrity clamp");

  // 非法枚举值必须在解码阶段拒绝。
  for (int badValue : {4, 2}) {
    Writer bad;
    bad.position(Pos{0, 0, 0});
    bad.varInt(badValue == 4 ? 4 : 0);
    bad.varInt(badValue == 4 ? 0 : 4);
    bad.string("");
    bad.u8(0);
    bad.u8(0);
    bad.u8(0);
    bad.u8(0);
    bad.u8(0);
    bad.u8(0);
    bad.varInt(0);
    bad.varInt(0);
    bad.string("");
    bad.f32(1.0F);
    bad.varLong(0);
    bad.u8(0);
    Reader badIn(bad.data);
    bool threw = false;
    try {
      (void)readServerboundSetStructureBlockPacket(badIn);
    } catch (const ProtocolError &) {
      threw = true;
    }
    require(threw, "invalid enum rejected");
  }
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

void joinPlayer(Session &session, const ProtocolData &data) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(frame(0, out.data));
  out = {};
  out.string("StructureTester");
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

void testSessionHandler(const ProtocolData &data) {
  World world;
  const Pos pos{4, 64, 5};
  world.loadChunk(0, 0);
  auto be = placeStructureBlock(world, pos, StructureMode::Save);
  require(be != nullptr, "session fixture entity");
  const Pos origin{5, 64, 6};
  world.setBlock(origin, Blocks::STONE.defaultState(), 2);
  world.setBlock(Pos{origin.x + 1, origin.y, origin.z},
                 Blocks::GLASS.defaultState(), 2);
  world.setBlock(Pos{origin.x, origin.y, origin.z + 1},
                 Blocks::DIRT.defaultState(), 2);
  world.setBlock(Pos{origin.x + 1, origin.y, origin.z + 1},
                 Blocks::GOLD_BLOCK.defaultState(), 2);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 9201;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  opts.commandPermissionLevel = 2;
  Session session(world, data, opts);
  joinPlayer(session, data);

  ServerboundSetStructureBlockPacket packet;
  packet.pos = pos;
  packet.updateType = StructureUpdateType::SaveArea;
  packet.mode = StructureMode::Save;
  packet.name = "test:session";
  packet.offset = {1, 0, 1};
  packet.size = {2, 1, 2};
  packet.mirror = StructureMirror::None;
  packet.rotation = StructureRotation::None;
  packet.data = "session metadata";
  packet.ignoreEntities = true;
  packet.strict = false;
  packet.showAir = true;
  packet.showBoundingBox = false;
  packet.integrity = 0.75F;
  packet.seed = 4242;
  Writer out;
  writeServerboundSetStructureBlockPacket(out, packet);
  session.receive(
      frame(data.packet("play", "serverbound", "set_structure_block"),
            out.data));
  (void)drainPackets(session);

  require(world.getBlock(pos).getView("mode") == "save",
          "handler updates blockstate mode");
  auto updated = structureBlockEntityAt(world, pos);
  require(updated != nullptr, "handler keeps entity");
  require(updated->structureName == "test:session", "handler name");
  require(updated->structurePos == Pos{1, 0, 1}, "handler offset");
  require(updated->structureSize == Pos{2, 1, 2}, "handler size");
  require(updated->metadata == "session metadata", "handler metadata");
  require(updated->showAir && !updated->showBoundingBox, "handler flags");
  require(updated->integrity == 0.75F && updated->seed == 4242,
          "handler numbers");
  require(world.savedStructureTemplates.find("test:session") !=
              world.savedStructureTemplates.end(),
          "handler executes SAVE_AREA");

  // S3D-P0-12: LOAD_AREA 首次尺寸不一致时只更新 size/author 作为准备步骤，
  // 不覆盖目标方块；第二次尺寸一致时才执行放置。
  const Pos loadOrigin{8, 64, 6};
  world.setBlock(loadOrigin, Blocks::DIAMOND_BLOCK.defaultState(), 2);
  ServerboundSetStructureBlockPacket loadPacket = packet;
  loadPacket.updateType = StructureUpdateType::LoadArea;
  loadPacket.mode = StructureMode::Load;
  loadPacket.offset = {4, 0, 1};
  loadPacket.size = {0, 0, 0};
  loadPacket.integrity = 1.0F;
  {
    Writer loadOut;
    writeServerboundSetStructureBlockPacket(loadOut, loadPacket);
    session.receive(
        frame(data.packet("play", "serverbound", "set_structure_block"),
              loadOut.data));
    (void)drainPackets(session);
  }
  auto prepared = structureBlockEntityAt(world, pos);
  require(prepared != nullptr && prepared->structureSize == Pos{2, 1, 2},
          "LOAD_AREA preparation updates size");
  require(world.getBlock(loadOrigin).is(Blocks::DIAMOND_BLOCK),
          "LOAD_AREA preparation click must not overwrite destination blocks");

  loadPacket.size = {2, 1, 2};
  {
    Writer loadOut;
    writeServerboundSetStructureBlockPacket(loadOut, loadPacket);
    session.receive(
        frame(data.packet("play", "serverbound", "set_structure_block"),
              loadOut.data));
    (void)drainPackets(session);
  }
  require(world.getBlock(loadOrigin).is(Blocks::STONE),
          "LOAD_AREA places structure once size matches");

  // 权限不足时忽略。
  World otherWorld;
  otherWorld.loadChunk(0, 0);
  auto otherBe = placeStructureBlock(otherWorld, pos, StructureMode::Save);
  otherBe->structureName = "test:untouched";
  ServerOptions low = opts;
  low.commandPermissionLevel = 1;
  low.playerId = 9202;
  Session lowSession(otherWorld, data, low);
  joinPlayer(lowSession, data);
  Writer lowOut;
  writeServerboundSetStructureBlockPacket(lowOut, packet);
  lowSession.receive(
      frame(data.packet("play", "serverbound", "set_structure_block"),
            lowOut.data));
  (void)drainPackets(lowSession);
  auto untouched = structureBlockEntityAt(otherWorld, pos);
  require(untouched->structureName == "test:untouched",
          "low permission leaves entity untouched");
}

void testPlaceStructureSameSizeAndPlacementPasses() {
  // S3D-P0-12: placeStructureIfSameSize 门控 LOAD 模式与尺寸匹配。
  {
    World world;
    loadArea(world);
    const Pos savePos{0, 64, 0};
    auto saver = placeStructureBlock(world, savePos, StructureMode::Save);
    saver->structureName = "test:samesize";
    saver->author = "Builder";
    saver->structurePos = {1, 0, 1};
    saver->structureSize = {2, 1, 1};
    world.setBlock(Pos{1, 64, 1}, Blocks::STONE.defaultState(), 2);
    world.setBlock(Pos{2, 64, 1}, Blocks::GOLD_BLOCK.defaultState(), 2);
    require(saver->saveStructure(world, savePos), "save samesize template");

    const Pos loadPos{0, 64, 5};
    auto loader = placeStructureBlock(world, loadPos, StructureMode::Save);
    loader->structureName = "test:samesize";
    loader->structurePos = {1, 0, 1};
    loader->structureSize = {2, 1, 1};
    world.setBlock(Pos{1, 64, 6}, Blocks::EMERALD_BLOCK.defaultState(), 2);
    require(!loader->placeStructureIfSameSize(world, loadPos),
            "non-LOAD mode rejected");
    require(world.getBlock(Pos{1, 64, 6}).is(Blocks::EMERALD_BLOCK),
            "non-LOAD mode leaves blocks untouched");

    loader->mode = StructureMode::Load;
    loader->structureSize = {1, 1, 1};
    loader->author = "OldAuthor";
    require(!loader->placeStructureIfSameSize(world, loadPos),
            "size mismatch prepares without placing");
    require(loader->structureSize == Pos{2, 1, 1},
            "preparation updates structureSize");
    require(loader->author == "Builder", "preparation updates author");
    require(world.getBlock(Pos{1, 64, 6}).is(Blocks::EMERALD_BLOCK),
            "size mismatch leaves destination untouched");

    require(loader->placeStructureIfSameSize(world, loadPos),
            "matching size places structure");
    require(world.getBlock(Pos{1, 64, 6}).is(Blocks::STONE),
            "placed stone on second click");
    require(world.getBlock(Pos{2, 64, 6}).is(Blocks::GOLD_BLOCK),
            "placed gold on second click");
  }

  // S3D-P0-13: 覆盖已有容器时不撒落原容器内容且正确载入模板 NBT；
  // 非 strict 放置完成后执行边缘形状与邻居更新。
  {
    World world;
    loadArea(world);
    const Pos srcPos{1, 64, 1};
    world.setBlock(srcPos, Blocks::CHEST.defaultState(), 2);
    auto srcChest = world.getBlockEntity<ChestBlockEntity>(srcPos);
    require(srcChest != nullptr, "source chest created");
    srcChest->setItem(0, itemStack("minecraft:emerald", 3));

    const Pos savePos{0, 64, 0};
    auto saver = placeStructureBlock(world, savePos, StructureMode::Save);
    saver->structureName = "test:chest_tpl";
    saver->structurePos = {1, 0, 1};
    saver->structureSize = {1, 1, 1};
    require(saver->saveStructure(world, savePos, false), "save chest template");

    // 目标位置放同状态箱子并塞入钻石；覆盖时不得掉出钻石，且箱内应换成绿宝石。
    const Pos dstPos{5, 64, 5};
    world.setBlock(dstPos, Blocks::CHEST.defaultState(), 2);
    auto dstChest = world.getBlockEntity<ChestBlockEntity>(dstPos);
    require(dstChest != nullptr, "dest chest created");
    dstChest->setItem(0, itemStack("minecraft:diamond", 5));

    const Pos loadPos{4, 64, 4};
    auto loader = placeStructureBlock(world, loadPos, StructureMode::Load);
    loader->structureName = "test:chest_tpl";
    loader->structurePos = {1, 0, 1};
    loader->structureSize = {1, 1, 1};
    require(loader->loadStructure(world, loadPos, true),
            "load chest template over existing chest");

    int droppedItems = 0;
    for (const auto &ent : world.entities) {
      if (ent && !ent->isRemoved() && ent->isItemEntity())
        ++droppedItems;
    }
    require(droppedItems == 0,
            "barrier(820) pre-clear must suppress previous container drops");
    auto replacedChest = world.getBlockEntity<ChestBlockEntity>(dstPos);
    require(replacedChest != nullptr, "replaced chest exists");
    require(replacedChest->getItem(0).is(Items::EMERALD) &&
                replacedChest->getItem(0).count == 3,
            "replaced chest receives saved template NBT");

    // 非 strict 放置完成后执行边缘形状更新：放置单格栅栏紧邻石头时应自动连接。
    const Pos fenceSrc{1, 64, 3};
    world.setBlock(fenceSrc, Blocks::OAK_FENCE.defaultState(), 2);
    saver->structureName = "test:fence_tpl";
    saver->structurePos = {1, 0, 3};
    saver->structureSize = {1, 1, 1};
    require(saver->saveStructure(world, savePos, false), "save fence template");

    const Pos fenceDst{10, 64, 5};
    world.setBlock(fenceDst.relative(Direction::East),
                   Blocks::STONE.defaultState(), 2);
    loader->structureName = "test:fence_tpl";
    loader->structurePos = {6, 0, 1};
    loader->strict = false;
    require(loader->loadStructure(world, loadPos, true),
            "non-strict fence load");
    require(world.getBlock(fenceDst).getView("east", "false") == "true",
            "non-strict load runs edge/neighbor shape updates");

    // strict=true 跳过最终形状更新。
    const Pos strictFenceDst{10, 64, 8};
    world.setBlock(strictFenceDst.relative(Direction::East),
                   Blocks::STONE.defaultState(), 2);
    loader->structurePos = {6, 0, 4};
    loader->strict = true;
    require(loader->loadStructure(world, loadPos, true), "strict fence load");
    require(world.getBlock(strictFenceDst).getView("east", "false") == "false",
            "strict load skips final shape updates");
  }
}

void testStructureP1Fixes() {
  const std::filesystem::path tempRoot =
      std::filesystem::temp_directory_path() / "tuff_structure_p1_tests";
  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
  std::filesystem::create_directories(tempRoot, ec);

  // S3D-P1-36: CORNER 模式红石上升沿调用 unloadStructure 驱逐全部运行时缓存。
  {
    World world;
    loadArea(world);
    setStructureStorageRoot(world, tempRoot);

    const Pos savePos{0, 64, 0};
    auto saver = placeStructureBlock(world, savePos, StructureMode::Save);
    saver->structureName = "test:evict_tpl";
    saver->structurePos = {1, 0, 1};
    saver->structureSize = {1, 1, 1};
    world.setBlock(Pos{1, 64, 1}, Blocks::STONE.defaultState(), 2);
    require(saver->saveStructure(world, savePos, true),
            "save initial template to cache and disk");

    // 外部覆盖磁盘上的 .nbt 为 GOLD_BLOCK（模拟数据包/外部模板更新）。
    {
      World writer;
      loadArea(writer);
      setStructureStorageRoot(writer, tempRoot);
      writer.setBlock(Pos{1, 64, 1}, Blocks::GOLD_BLOCK.defaultState(), 2);
      StructureSaveOptions sOpts;
      sOpts.name = "test:evict_tpl";
      sOpts.origin = {1, 64, 1};
      sOpts.size = {1, 1, 1};
      sOpts.writeToDisk = true;
      require(saveWorldStructureTemplate(writer, sOpts),
              "overwrite disk template with gold_block");
      setStructureStorageRoot(writer, std::nullopt);
    }

    // 未卸载前，world 仍命中旧内存缓存（STONE）。
    const Pos loadPos{4, 64, 0};
    auto loader = placeStructureBlock(world, loadPos, StructureMode::Load);
    loader->structureName = "test:evict_tpl";
    loader->structurePos = {0, 0, 2};
    require(loader->loadStructure(world, loadPos, true),
            "cached load before corner trigger");
    require(world.getBlock(Pos{4, 64, 2}).is(Blocks::STONE),
            "stale cached template placed before CORNER unload");

    // 激活同名 CORNER 结构方块：必须驱逐内存缓存。
    const Pos cornerPos{8, 64, 0};
    auto corner = placeStructureBlock(world, cornerPos, StructureMode::Corner);
    corner->structureName = "test:evict_tpl";
    world.rawSetBlock(cornerPos.relative(Direction::Up),
                      Blocks::REDSTONE_BLOCK.defaultState());
    Blocks::STRUCTURE_BLOCK.neighborChanged(
        world, cornerPos, world.getBlock(cornerPos),
        BlockRef(Blocks::REDSTONE_BLOCK), false);
    require(corner->powered, "CORNER rising edge sets powered");
    require(world.savedStructureTemplates.find("test:evict_tpl") ==
                world.savedStructureTemplates.end(),
            "CORNER rising edge evicts savedStructureTemplates cache");

    // 再次加载应直接从磁盘读取新的 GOLD_BLOCK 模板。
    require(loader->loadStructure(world, loadPos, true),
            "reload from disk after CORNER eviction");
    require(world.getBlock(Pos{4, 64, 2}).is(Blocks::GOLD_BLOCK),
            "reloaded template reflects updated disk .nbt");
    setStructureStorageRoot(world, std::nullopt);
  }

  // S3D-P1-37: 多调色板模板保留全部变体并按 Java StructurePlaceSettings.getRandomPalette 选择。
  {
    nbt::Tag root = nbt::Tag::makeCompound();
    {
      std::vector<nbt::Tag> sz{nbt::Tag::makeInt(1), nbt::Tag::makeInt(1),
                               nbt::Tag::makeInt(1)};
      root.put("size", nbt::Tag::makeList(3, std::move(sz)));
    }
    auto makeSingleStatePalette = [](std::string_view blockName) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("Name", nbt::Tag::makeString(blockName));
      std::vector<nbt::Tag> list;
      list.push_back(std::move(entry));
      return nbt::Tag::makeList(10, std::move(list));
    };
    {
      std::vector<nbt::Tag> palettes;
      palettes.push_back(makeSingleStatePalette("minecraft:stone"));
      palettes.push_back(makeSingleStatePalette("minecraft:gold_block"));
      palettes.push_back(makeSingleStatePalette("minecraft:diamond_block"));
      root.put("palettes", nbt::Tag::makeList(9, std::move(palettes)));
    }
    {
      nbt::Tag blk = nbt::Tag::makeCompound();
      blk.put("pos", nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                            nbt::Tag::makeInt(0),
                                            nbt::Tag::makeInt(0)}));
      blk.put("state", nbt::Tag::makeInt(0));
      std::vector<nbt::Tag> blocks;
      blocks.push_back(std::move(blk));
      root.put("blocks", nbt::Tag::makeList(10, std::move(blocks)));
    }
    root.put("entities", nbt::Tag::makeList(0));
    root.put("DataVersion", nbt::Tag::makeInt(4786));

    const auto nbtPath = resolveStructureNbtPath(tempRoot, "test:multi_pal");
    require(nbtPath.has_value(), "resolve multi_pal path");
    std::filesystem::create_directories(nbtPath->parent_path(), ec);
    const std::vector<std::uint8_t> raw =
        nbt::writeRoot(nbt::RootTag{"", std::move(root)});
    const std::vector<std::uint8_t> gz = nbt::compress(raw, 31);
    {
      std::ofstream out(*nbtPath, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(gz.data()),
                static_cast<std::streamsize>(gz.size()));
      require(out.good(), "wrote multi-palette structure .nbt");
    }

    World world;
    loadArea(world);
    setStructureStorageRoot(world, tempRoot);

    std::array<bool, 3> seenPalette{false, false, false};
    const std::array<const Block *, 3> expectedBlocks{
        &Blocks::STONE, &Blocks::GOLD_BLOCK, &Blocks::DIAMOND_BLOCK};
    for (int x = 0; x < 16; ++x) {
      const Pos origin{x, 64, 5};
      StructureLoadOptions lOpts;
      lOpts.name = "test:multi_pal";
      lOpts.origin = origin;
      lOpts.integrity = 1.0F;
      require(loadWorldStructureTemplate(world, lOpts),
              "place multi-palette template at origin");
      worldgen::LegacyRandomSource expectedRng(
          worldgen::positionalSeedHash(origin.x, origin.y, origin.z));
      const int expectedIdx = expectedRng.nextInt(3);
      require(world.getBlock(origin).is(
                  *expectedBlocks[static_cast<std::size_t>(expectedIdx)]),
              "placed block matches Java positional palette selection");
      seenPalette[static_cast<std::size_t>(expectedIdx)] = true;
    }
    require(seenPalette[0] && seenPalette[1] && seenPalette[2],
            "all three palettes selected across origins (not stuck on palette 0)");

    // integrity < 1.0F 时使用 createRandom(seed) 选择调色板。
    for (std::int64_t seed = 1; seed <= 20; ++seed) {
      worldgen::LegacyRandomSource expectedRng(seed);
      const int expectedIdx = expectedRng.nextInt(3);
      if (expectedIdx == 0)
        continue;
      const Pos origin{2, 64, 10};
      world.setBlock(origin, Blocks::AIR.defaultState(), 2);
      StructureLoadOptions lOpts;
      lOpts.name = "test:multi_pal";
      lOpts.origin = origin;
      lOpts.integrity = 0.999999F;
      lOpts.seed = seed;
      require(loadWorldStructureTemplate(world, lOpts),
              "place multi-palette template with integrity < 1.0F");
      require(world.getBlock(origin).is(
                  *expectedBlocks[static_cast<std::size_t>(expectedIdx)]),
              "integrity < 1.0F selects palette from seeded random");
      break;
    }
    setStructureStorageRoot(world, std::nullopt);
  }

  std::filesystem::remove_all(tempRoot, ec);
}

void testStructureAndJigsawBatchR2Fixes() {
  const std::filesystem::path tempRoot =
      std::filesystem::temp_directory_path() / "tuff_structure_r2_tests";
  std::error_code ec;
  std::filesystem::remove_all(tempRoot, ec);
  std::filesystem::create_directories(tempRoot, ec);

  // 1. S3A-R-P0-3 & S3A-R-P0-4: cave_air/void_air preservation + per-property
  //    tolerant palette decoding.
  {
    World saverWorld;
    loadArea(saverWorld);
    setStructureStorageRoot(saverWorld, tempRoot);
    // Keep section Y=4 non-empty (mixed chunk section, matching Java LevelChunkSection.hasOnlyAir()).
    saverWorld.setBlock(Pos{0, 64, 0}, Blocks::STONE.defaultState(), 2);
    saverWorld.setBlock(Pos{1, 64, 1}, Blocks::CAVE_AIR.defaultState(), 2);
    saverWorld.setBlock(Pos{2, 64, 1}, Blocks::VOID_AIR.defaultState(), 2);
    StructureSaveOptions sOpts;
    sOpts.name = "test:air_variants";
    sOpts.origin = {1, 64, 1};
    sOpts.size = {2, 1, 1};
    sOpts.writeToDisk = true;
    require(saveWorldStructureTemplate(saverWorld, sOpts),
            "save cave_air and void_air template");
    setStructureStorageRoot(saverWorld, std::nullopt);

    World loaderWorld;
    loadArea(loaderWorld);
    setStructureStorageRoot(loaderWorld, tempRoot);
    loaderWorld.setBlock(Pos{0, 64, 0}, Blocks::STONE.defaultState(), 2);
    loaderWorld.setBlock(Pos{5, 64, 5}, Blocks::STONE.defaultState(), 2);
    loaderWorld.setBlock(Pos{6, 64, 5}, Blocks::STONE.defaultState(), 2);
    StructureLoadOptions lOpts;
    lOpts.name = "test:air_variants";
    lOpts.origin = {5, 64, 5};
    require(loadWorldStructureTemplate(loaderWorld, lOpts),
            "load cave_air and void_air template from disk");
    require(loaderWorld.getBlock(Pos{5, 64, 5}).is(Blocks::CAVE_AIR),
            "cave_air preserved through NBT round-trip");
    require(loaderWorld.getBlock(Pos{6, 64, 5}).is(Blocks::VOID_AIR),
            "void_air preserved through NBT round-trip");
    setStructureStorageRoot(loaderWorld, std::nullopt);

    // S3A-R-P0-4: Palette entry with valid + unknown + non-string + invalid-enum
    // properties retains all valid properties.
    nbt::Tag root = nbt::Tag::makeCompound();
    root.put("size", nbt::Tag::makeList(
                         3, {nbt::Tag::makeInt(1), nbt::Tag::makeInt(1),
                             nbt::Tag::makeInt(1)}));
    nbt::Tag props = nbt::Tag::makeCompound();
    props.put("facing", nbt::Tag::makeString("east"));
    props.put("half", nbt::Tag::makeString("top"));
    props.put("unknown_prop", nbt::Tag::makeString("ignored"));
    props.put("shape", nbt::Tag::makeInt(123));
    props.put("waterlogged", nbt::Tag::makeString("not_a_bool"));
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("Name", nbt::Tag::makeString("minecraft:oak_stairs"));
    entry.put("Properties", std::move(props));
    root.put("palette", nbt::Tag::makeList(10, {std::move(entry)}));
    nbt::Tag blk = nbt::Tag::makeCompound();
    blk.put("pos", nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                          nbt::Tag::makeInt(0),
                                          nbt::Tag::makeInt(0)}));
    blk.put("state", nbt::Tag::makeInt(0));
    root.put("blocks", nbt::Tag::makeList(10, {std::move(blk)}));
    root.put("entities", nbt::Tag::makeList(0));
    root.put("DataVersion", nbt::Tag::makeInt(4786));

    const auto nbtPath = resolveStructureNbtPath(tempRoot, "test:tolerant_pal");
    require(nbtPath.has_value(), "resolve tolerant_pal path");
    std::filesystem::create_directories(nbtPath->parent_path(), ec);
    const std::vector<std::uint8_t> gz = nbt::compress(
        nbt::writeRoot(nbt::RootTag{"", std::move(root)}), 31);
    {
      std::ofstream out(*nbtPath, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char *>(gz.data()),
                static_cast<std::streamsize>(gz.size()));
      require(out.good(), "wrote tolerant_pal.nbt");
    }

    World palWorld;
    loadArea(palWorld);
    setStructureStorageRoot(palWorld, tempRoot);
    StructureLoadOptions pOpts;
    pOpts.name = "test:tolerant_pal";
    pOpts.origin = {2, 64, 2};
    require(loadWorldStructureTemplate(palWorld, pOpts),
            "load tolerant palette template");
    const BlockState placed = palWorld.getBlock(Pos{2, 64, 2});
    require(placed.is(Blocks::OAK_STAIRS), "stairs block resolved");
    require(placed.getView("facing") == "east", "valid facing preserved");
    require(placed.getView("half") == "top", "valid half preserved");
    setStructureStorageRoot(palWorld, std::nullopt);
  }

  // 2. S3D-P1-20: Structure placement waterlogging (direct source + deferred
  //    neighbor pass respecting lockedFluids).
  {
    World world;
    loadArea(world);
    // Template A: single unwaterlogged oak_stairs.
    world.setBlock(Pos{1, 64, 1},
                   Blocks::OAK_STAIRS.defaultState().with("waterlogged",
                                                          "false"),
                   2);
    StructureSaveOptions sOpts;
    sOpts.name = "test:dry_stairs";
    sOpts.origin = {1, 64, 1};
    sOpts.size = {1, 1, 1};
    sOpts.writeToDisk = false;
    require(saveWorldStructureTemplate(world, sOpts), "save dry stairs");

    // Place over destination water source -> becomes waterlogged.
    const Pos directDst{5, 64, 5};
    world.setBlock(directDst, Blocks::WATER.defaultState(), 2);
    StructureLoadOptions lOpts;
    lOpts.name = "test:dry_stairs";
    lOpts.origin = directDst;
    lOpts.applyWaterlogging = true;
    require(loadWorldStructureTemplate(world, lOpts),
            "load dry stairs over source water");
    require(world.getBlock(directDst).getView("waterlogged") == "true",
            "destination source water waterlogs placed stairs");

    // Deferred neighbor pass: destination is air, adjacent pre-existing world
    // block is source water -> deferred pass waterlogs the stairs.
    const Pos deferredDst{8, 64, 5};
    world.setBlock(deferredDst, Blocks::AIR.defaultState(), 2);
    world.setBlock(deferredDst.relative(Direction::East),
                   Blocks::WATER.defaultState(), 2);
    lOpts.origin = deferredDst;
    require(loadWorldStructureTemplate(world, lOpts),
            "load dry stairs adjacent to world source water");
    require(world.getBlock(deferredDst).getView("waterlogged") == "true",
            "deferred fluid pass waterlogs stairs from pre-existing water");

    // Template B: template-internal water next to unwaterlogged stairs ->
    // template water is in lockedFluids, so stairs stays unwaterlogged.
    world.setBlock(Pos{1, 64, 8}, Blocks::WATER.defaultState(), 2);
    world.setBlock(Pos{2, 64, 8},
                   Blocks::OAK_STAIRS.defaultState().with("waterlogged",
                                                          "false"),
                   2);
    sOpts.name = "test:locked_water_stairs";
    sOpts.origin = {1, 64, 8};
    sOpts.size = {2, 1, 1};
    require(saveWorldStructureTemplate(world, sOpts),
            "save locked water + dry stairs template");
    const Pos lockedDst{10, 64, 8};
    lOpts.name = "test:locked_water_stairs";
    lOpts.origin = lockedDst;
    require(loadWorldStructureTemplate(world, lOpts),
            "load locked water + dry stairs template");
    require(world.getBlock(Pos{11, 64, 8}).getView("waterlogged") == "false",
            "template-internal water in lockedFluids must not flood adjacent stairs");
  }

  // 3. S3D-P1-21: Randomizable container gets fresh nextLong() LootTableSeed.
  {
    World world;
    loadArea(world);
    const Pos srcPos{1, 64, 1};
    world.setBlock(srcPos, Blocks::CHEST.defaultState(), 2);
    auto srcChest = world.getBlockEntity<ChestBlockEntity>(srcPos);
    require(srcChest != nullptr, "source loot chest exists");
    srcChest->lootTable = "minecraft:chests/simple_dungeon";
    srcChest->lootTableSeed = 0;

    StructureSaveOptions sOpts;
    sOpts.name = "test:loot_chest";
    sOpts.origin = srcPos;
    sOpts.size = {1, 1, 1};
    sOpts.writeToDisk = false;
    require(saveWorldStructureTemplate(world, sOpts), "save loot chest");

    const Pos dstPos{5, 64, 1};
    StructureLoadOptions lOpts;
    lOpts.name = "test:loot_chest";
    lOpts.origin = dstPos;
    lOpts.seed = 4242;
    require(loadWorldStructureTemplate(world, lOpts), "load loot chest");
    auto dstChest = world.getBlockEntity<ChestBlockEntity>(dstPos);
    require(dstChest != nullptr, "placed loot chest exists");
    require(dstChest->lootTable == "minecraft:chests/simple_dungeon",
            "placed chest keeps LootTable");
    require(dstChest->lootTableSeed != 0,
            "placed chest assigned non-zero LootTableSeed from placement random");
  }

  // 4. S3D-P0-1 & S3D-P1-22: Jigsaw replacement skips structure_void / invalid
  //    final_state, uses barrier-first NBT placement, and preserves ListPoolElement.
  {
    const auto poolDir =
        tempRoot / "data" / "test" / "worldgen" / "template_pool";
    const auto structDir = tempRoot / "data" / "test" / "structure";
    std::filesystem::create_directories(poolDir, ec);
    std::filesystem::create_directories(structDir, ec);

    // Piece 1 (1x3x1 at local x=0, z=0 so Y-rotation keeps every (0,dy,0) fixed):
    //   (0,0,0): connector jigsaw with final_state = minecraft:structure_void
    //   (0,1,0): secondary jigsaw with invalid final_state = test:not_a_block
    //   (0,2,0): chest holding emerald
    {
      World genSrc;
      loadArea(genSrc);
      setStructureStorageRoot(genSrc, tempRoot);
      const Pos p0{0, 64, 0};
      const Pos p1{0, 65, 0};
      const Pos p2{0, 66, 0};
      genSrc.setBlock(
          p0, Blocks::JIGSAW.defaultState().with("orientation", "north_up"), 3);
      if (auto jb = jigsawEntityAt(genSrc, p0)) {
        jb->name = "test:conn";
        jb->finalState = "minecraft:structure_void";
      }
      genSrc.setBlock(
          p1, Blocks::JIGSAW.defaultState().with("orientation", "up_north"), 3);
      if (auto jb = jigsawEntityAt(genSrc, p1)) {
        jb->name = "test:other";
        jb->finalState = "test:not_a_block";
      }
      genSrc.setBlock(p2, Blocks::CHEST.defaultState(), 3);
      if (auto chest = genSrc.getBlockEntity<ChestBlockEntity>(p2))
        chest->setItem(0, itemStack("minecraft:emerald", 4));

      StructureSaveOptions sOpts;
      sOpts.name = "test:replace_piece";
      sOpts.origin = p0;
      sOpts.size = {1, 3, 1};
      sOpts.writeToDisk = true;
      require(saveWorldStructureTemplate(genSrc, sOpts),
              "save jigsaw replace_piece");
      std::filesystem::copy_file(
          tempRoot / "generated" / "test" / "structures" / "replace_piece.nbt",
          structDir / "replace_piece.nbt",
          std::filesystem::copy_options::overwrite_existing);
      setStructureStorageRoot(genSrc, std::nullopt);
    }

    {
      std::ofstream out(poolDir / "replace_pool.json");
      out << R"({
        "fallback": "minecraft:empty",
        "elements": [{
          "weight": 1,
          "element": {
            "element_type": "minecraft:single_pool_element",
            "location": "test:replace_piece",
            "processors": "minecraft:empty",
            "projection": "rigid"
          }
        }]
      })";
    }

    {
      World w;
      loadArea(w);
      setJigsawTemplatePoolRoot(w, tempRoot);
      const Pos rootPos{4, 64, 4};
      const Pos anchorPos{5, 64, 4}; // east of rootPos
      w.setBlock(rootPos,
                 Blocks::JIGSAW.defaultState().with("orientation", "east_up"),
                 3);
      auto rootBe = jigsawEntityAt(w, rootPos);
      require(rootBe != nullptr, "root jigsaw exists");
      rootBe->pool = "test:replace_pool";
      rootBe->target = "test:conn";

      // Pre-populate destination blocks + existing container with iron_ingot.
      w.setBlock(anchorPos, Blocks::GOLD_BLOCK.defaultState(), 2);
      w.setBlock(Pos{5, 65, 4}, Blocks::DIAMOND_BLOCK.defaultState(), 2);
      w.setBlock(Pos{5, 66, 4}, Blocks::CHEST.defaultState(), 2);
      auto oldChest = w.getBlockEntity<ChestBlockEntity>(Pos{5, 66, 4});
      require(oldChest != nullptr, "existing destination chest exists");
      oldChest->setItem(0, itemStack("minecraft:iron_ingot", 9));

      require(rootBe->generate(w, rootPos, 2, false),
              "jigsaw generate with keepJigsaws=false succeeds");
      require(w.getBlock(anchorPos).is(Blocks::GOLD_BLOCK),
              "structure_void final_state skips destination block");
      require(w.getBlock(Pos{5, 65, 4}).is(Blocks::DIAMOND_BLOCK),
              "invalid final_state skips destination block");
      auto newChest = w.getBlockEntity<ChestBlockEntity>(Pos{5, 66, 4});
      require(newChest != nullptr &&
                  newChest->getItem(0).is(Items::EMERALD) &&
                  newChest->getItem(0).count == 4,
              "jigsaw chest template NBT installed");
      int droppedItems = 0;
      for (const auto &ent : w.entities) {
        if (ent && !ent->isRemoved() && ent->isItemEntity())
          ++droppedItems;
      }
      require(droppedItems == 0,
              "jigsaw barrier-first placement must not spill previous chest contents");
      setJigsawTemplatePoolRoot(w, std::nullopt);
    }

    // S3D-P1-22: ListPoolElement reads connectors from first child, combines
    // bounds, and places ALL children at the same anchor.
    {
      World genSrc;
      loadArea(genSrc);
      setStructureStorageRoot(genSrc, tempRoot);
      // Child 0: 1x1x1 connector jigsaw -> final_state = gold_block
      genSrc.setBlock(
          Pos{0, 64, 0},
          Blocks::JIGSAW.defaultState().with("orientation", "north_up"), 3);
      if (auto jb = jigsawEntityAt(genSrc, Pos{0, 64, 0})) {
        jb->name = "test:list_conn";
        jb->finalState = "minecraft:gold_block";
      }
      StructureSaveOptions sOpts;
      sOpts.name = "test:list_child0";
      sOpts.origin = {0, 64, 0};
      sOpts.size = {1, 1, 1};
      sOpts.writeToDisk = true;
      require(saveWorldStructureTemplate(genSrc, sOpts), "save list_child0");
      std::filesystem::copy_file(
          tempRoot / "generated" / "test" / "structures" / "list_child0.nbt",
          structDir / "list_child0.nbt",
          std::filesystem::copy_options::overwrite_existing);

      // Child 1: 1x2x1 with (0,0,0)=structure_void and (0,1,0)=emerald_block (no jigsaws!)
      genSrc.setBlock(Pos{4, 64, 0}, Blocks::STRUCTURE_VOID.defaultState(), 3);
      genSrc.setBlock(Pos{4, 65, 0}, Blocks::EMERALD_BLOCK.defaultState(), 3);
      sOpts.name = "test:list_child1";
      sOpts.origin = {4, 64, 0};
      sOpts.size = {1, 2, 1};
      require(saveWorldStructureTemplate(genSrc, sOpts), "save list_child1");
      std::filesystem::copy_file(
          tempRoot / "generated" / "test" / "structures" / "list_child1.nbt",
          structDir / "list_child1.nbt",
          std::filesystem::copy_options::overwrite_existing);
      setStructureStorageRoot(genSrc, std::nullopt);
    }

    {
      std::ofstream out(poolDir / "list_pool.json");
      out << R"({
        "fallback": "minecraft:empty",
        "elements": [{
          "weight": 1,
          "element": {
            "element_type": "minecraft:list_pool_element",
            "projection": "rigid",
            "elements": [
              {
                "element_type": "minecraft:single_pool_element",
                "location": "test:list_child0",
                "processors": "minecraft:empty",
                "projection": "rigid"
              },
              {
                "element_type": "minecraft:single_pool_element",
                "location": "test:list_child1",
                "processors": "minecraft:empty",
                "projection": "rigid"
              }
            ]
          }
        }]
      })";
    }

    {
      World w;
      loadArea(w);
      setJigsawTemplatePoolRoot(w, tempRoot);
      const Pos rootPos{4, 64, 10};
      const Pos anchorPos{5, 64, 10};
      w.setBlock(rootPos,
                 Blocks::JIGSAW.defaultState().with("orientation", "east_up"),
                 3);
      auto rootBe = jigsawEntityAt(w, rootPos);
      require(rootBe != nullptr, "list pool root jigsaw exists");
      rootBe->pool = "test:list_pool";
      rootBe->target = "test:list_conn";

      require(rootBe->generate(w, rootPos, 2, false),
              "ListPoolElement jigsaw generate succeeds");
      require(w.getBlock(anchorPos).is(Blocks::GOLD_BLOCK),
              "ListPoolElement child 0 placed and replaced with gold_block");
      require(w.getBlock(Pos{5, 65, 10}).is(Blocks::EMERALD_BLOCK),
              "ListPoolElement child 1 placed at same anchor despite having no connectors");
      setJigsawTemplatePoolRoot(w, std::nullopt);
    }
  }

  std::filesystem::remove_all(tempRoot, ec);
}

void testSkeletonRemoval() {
  require(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::StructureBlock),
          "structure block no longer skeleton");
  const auto &desc = blockEntityTypeDesc(BlockEntityType::StructureBlock);
  require(desc.create != nullptr && desc.saveAdditional != nullptr &&
              desc.loadAdditional != nullptr,
          "storage descriptor callbacks installed");
  require(desc.clientSynced() && desc.buildUpdateTag != nullptr,
          "structure block binds buildUpdateTag");
  require(Blocks::STRUCTURE_BLOCK.behaviours().neighborChanged != nullptr,
          "structure block binds neighborChanged");
}

void testStructureBlockFeedbackMessages(const ProtocolData &data) {
  // S5A-P1-22: validate/normalize structure name and send translated system_chat
  // feedback for Save, Load (not_found / prepare / success), Scan (size_success /
  // size_failure), and invalid names.
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 5};
  auto be = placeStructureBlock(world, pos, StructureMode::Save);
  require(be != nullptr, "structure block feedback fixture");
  world.setBlock(Pos{5, 64, 6}, Blocks::STONE.defaultState(), 2);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 9211;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  opts.commandPermissionLevel = 2;
  Session session(world, data, opts);
  joinPlayer(session, data);

  const int chatId = data.packet("play", "clientbound", "system_chat");
  auto sendAndReadChatKey = [&](const ServerboundSetStructureBlockPacket &pkt,
                                std::string &outArg0) -> std::string {
    Writer w;
    writeServerboundSetStructureBlockPacket(w, pkt);
    session.receive(frame(
        data.packet("play", "serverbound", "set_structure_block"), w.data));
    outArg0.clear();
    for (const auto &p : drainPackets(session)) {
      if (p.id != chatId)
        continue;
      std::size_t consumed = 0;
      const nbt::Tag root = nbt::readNetworkAny(p.payload, &consumed);
      if (!root.isCompound())
        continue;
      const nbt::Tag *tr = root.get("translate");
      if (!tr || !tr->isString())
        continue;
      if (const nbt::Tag *with = root.get("with");
          with && with->isList() && !with->asList().empty() &&
          with->asList()[0].isString()) {
        outArg0 = with->asList()[0].asString();
      }
      return tr->asString();
    }
    return {};
  };

  ServerboundSetStructureBlockPacket pkt;
  pkt.pos = pos;
  pkt.offset = {1, 0, 1};
  pkt.size = {1, 1, 1};
  pkt.integrity = 1.0F;

  // 1. Bare name normalizes to minecraft:demo_fb and emits save_success.
  std::string arg0;
  pkt.mode = StructureMode::Save;
  pkt.updateType = StructureUpdateType::SaveArea;
  pkt.name = "demo_fb";
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.save_success" &&
              arg0 == "minecraft:demo_fb",
          "S5A-P1-22: save emits structure_block.save_success with normalized id");
  require(structureBlockEntityAt(world, pos)->structureName ==
              "minecraft:demo_fb",
          "S5A-P1-22: structureName normalized to minecraft:demo_fb");

  // 2. Load unknown template emits load_not_found.
  pkt.mode = StructureMode::Load;
  pkt.updateType = StructureUpdateType::LoadArea;
  pkt.name = "test:missing_tpl";
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.load_not_found" &&
              arg0 == "test:missing_tpl",
          "S5A-P1-22: missing template emits structure_block.load_not_found");

  // 3. Load existing template with mismatched size emits load_prepare, then matching size emits load_success.
  pkt.name = "demo_fb";
  pkt.offset = {3, 0, 1};
  pkt.size = {0, 0, 0};
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.load_prepare" &&
              arg0 == "minecraft:demo_fb",
          "S5A-P1-22: first load emits structure_block.load_prepare");
  pkt.size = {1, 1, 1};
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.load_success" &&
              arg0 == "minecraft:demo_fb",
          "S5A-P1-22: second load emits structure_block.load_success");

  // 4. ScanArea without corners emits size_failure; with two corners emits size_success.
  pkt.mode = StructureMode::Save;
  pkt.updateType = StructureUpdateType::ScanArea;
  pkt.name = "test:scan_box";
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.size_failure",
          "S5A-P1-22: scan without corners emits structure_block.size_failure");
  auto c1 = placeStructureBlock(world, {6, 64, 6}, StructureMode::Corner);
  auto c2 = placeStructureBlock(world, {8, 66, 8}, StructureMode::Corner);
  c1->structureName = "test:scan_box";
  c2->structureName = "test:scan_box";
  require(sendAndReadChatKey(pkt, arg0) == "structure_block.size_success" &&
              arg0 == "test:scan_box",
          "S5A-P1-22: scan with corners emits structure_block.size_success");

  // 5. Invalid structure name emits invalid_structure_name and clears structureName.
  pkt.updateType = StructureUpdateType::SaveArea;
  pkt.name = "Invalid Name!";
  require(sendAndReadChatKey(pkt, arg0) ==
                  "structure_block.invalid_structure_name" &&
              arg0 == "Invalid Name!",
          "S5A-P1-22: invalid identifier emits invalid_structure_name");
  require(structureBlockEntityAt(world, pos)->structureName.empty(),
          "S5A-P1-22: invalid identifier clears structureName");

  // 6. Namespace ".." is rejected per Identifier.isValidNamespace (Identifier.java:233).
  pkt.name = "..:escape";
  require(sendAndReadChatKey(pkt, arg0) ==
                  "structure_block.invalid_structure_name" &&
              arg0 == "..:escape",
          "Identifier.java:233: namespace '..' rejected in structure block name");
  require(structureBlockEntityAt(world, pos)->structureName.empty(),
          "Identifier.java:233: rejected '..' namespace keeps structureName empty");
}

} // namespace

int main(int argc, char **argv) {
  testNbtRoundTrip();
  testDetectSize();
  testSaveAndLoad();
  testRedstoneTrigger();
  testPlaceStructureSameSizeAndPlacementPasses();
  testStructureP1Fixes();
  testStructureAndJigsawBatchR2Fixes();
  testPacketWire();
  testSkeletonRemoval();
  if (argc >= 2) {
    const ProtocolData data{std::filesystem::path(argv[1])};
    testSessionHandler(data);
    testStructureBlockFeedbackMessages(data);
  }
  std::cout << "structure block tests passed\n";
  return 0;
}
