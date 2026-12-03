#include "tuff/network/test_block_packets.hpp"

#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/level/world.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tuff::net {
namespace {

// --- 无名根网络 NBT（FriendlyByteBuf.writeNbt / readNbt）--------------------
// 26.1 的 writeAnyTag 只写 tag id + payload，不写根名称；复合标签内部仍带名称。
void writeNbtPayload(Writer &out, const nbt::Tag &tag);

void writeNbtPayload(Writer &out, const nbt::Tag &tag) {
  switch (tag.type()) {
  case 0:
    break;
  case 1:
    out.u8(static_cast<std::uint8_t>(
        static_cast<std::int8_t>(tag.asNumber())));
    break;
  case 2:
    out.i16(static_cast<std::int16_t>(tag.asNumber()));
    break;
  case 3:
    out.i32(static_cast<std::int32_t>(tag.asNumber()));
    break;
  case 4:
    out.i64(static_cast<std::int64_t>(tag.asNumber()));
    break;
  case 5:
    out.f32(static_cast<float>(tag.asReal()));
    break;
  case 6:
    out.f64(tag.asReal());
    break;
  case 7: {
    const auto &bytes = tag.asBytes();
    out.i32(static_cast<std::int32_t>(bytes.size()));
    for (const std::int8_t b : bytes)
      out.u8(static_cast<std::uint8_t>(b));
    break;
  }
  case 8:
    out.string(tag.asStringView());
    break;
  case 9: {
    const auto &list = tag.asList();
    out.u8(tag.listElementType());
    out.i32(static_cast<std::int32_t>(list.size()));
    for (const nbt::Tag &entry : list)
      writeNbtPayload(out, entry);
    break;
  }
  case 10:
    for (const auto &[key, value] : tag.asCompound()) {
      out.u8(value.type());
      out.string(key);
      writeNbtPayload(out, value);
    }
    out.u8(0);
    break;
  case 11: {
    const auto &ints = tag.asInts();
    out.i32(static_cast<std::int32_t>(ints.size()));
    for (const std::int32_t v : ints)
      out.i32(v);
    break;
  }
  case 12: {
    const auto &longs = tag.asLongs();
    out.i32(static_cast<std::int32_t>(longs.size()));
    for (const std::int64_t v : longs)
      out.i64(v);
    break;
  }
  default:
    throw ProtocolError("unsupported NBT tag type in test block packet");
  }
}

void writeRawNbt(Writer &out, const nbt::Tag &tag) {
  out.u8(tag.type());
  if (!tag.isEnd())
    writeNbtPayload(out, tag);
}

nbt::Tag readNbtPayload(Reader &in, std::uint8_t type);

nbt::Tag readNbtPayload(Reader &in, std::uint8_t type) {
  switch (type) {
  case 0:
    return nbt::Tag{};
  case 1:
    return nbt::Tag::makeByte(static_cast<std::int8_t>(in.u8()));
  case 2:
    return nbt::Tag::makeShort(in.i16());
  case 3:
    return nbt::Tag::makeInt(in.i32());
  case 4:
    return nbt::Tag::makeLong(in.i64());
  case 5:
    return nbt::Tag::makeFloat(in.f32());
  case 6:
    return nbt::Tag::makeDouble(in.f64());
  case 7: {
    const std::int32_t size = in.i32();
    if (size < 0 || static_cast<std::size_t>(size) > in.remaining())
      throw ProtocolError("invalid NBT byte array length");
    std::vector<std::int8_t> bytes;
    bytes.reserve(static_cast<std::size_t>(size));
    for (std::int32_t i = 0; i < size; ++i)
      bytes.push_back(static_cast<std::int8_t>(in.u8()));
    return nbt::Tag::makeByteArray(std::move(bytes));
  }
  case 8:
    return nbt::Tag::makeString(in.string());
  case 9: {
    const std::uint8_t elementType = in.u8();
    const std::int32_t size = in.i32();
    if (size < 0 || static_cast<std::size_t>(size) > in.remaining())
      throw ProtocolError("invalid NBT list length");
    std::vector<nbt::Tag> list;
    list.reserve(static_cast<std::size_t>(size));
    for (std::int32_t i = 0; i < size; ++i)
      list.push_back(readNbtPayload(in, elementType));
    return nbt::Tag::makeList(elementType, std::move(list));
  }
  case 10: {
    nbt::Tag compound = nbt::Tag::makeCompound();
    for (;;) {
      const std::uint8_t entryType = in.u8();
      if (entryType == 0)
        break;
      const std::string key = in.string(65535 * 3);
      compound.put(key, readNbtPayload(in, entryType));
    }
    return compound;
  }
  case 11: {
    const std::int32_t size = in.i32();
    if (size < 0 || static_cast<std::size_t>(size) * 4 > in.remaining())
      throw ProtocolError("invalid NBT int array length");
    std::vector<std::int32_t> ints;
    ints.reserve(static_cast<std::size_t>(size));
    for (std::int32_t i = 0; i < size; ++i)
      ints.push_back(in.i32());
    return nbt::Tag::makeIntArray(std::move(ints));
  }
  case 12: {
    const std::int32_t size = in.i32();
    if (size < 0 || static_cast<std::size_t>(size) * 8 > in.remaining())
      throw ProtocolError("invalid NBT long array length");
    std::vector<std::int64_t> longs;
    longs.reserve(static_cast<std::size_t>(size));
    for (std::int32_t i = 0; i < size; ++i)
      longs.push_back(in.i64());
    return nbt::Tag::makeLongArray(std::move(longs));
  }
  default:
    throw ProtocolError("unsupported NBT tag type in test block packet");
  }
}

nbt::Tag readRawNbt(Reader &in) {
  const std::uint8_t type = in.u8();
  return readNbtPayload(in, type);
}

// 对应 `ByteBufCodecs.idMapper(..., ByIdMap.OutOfBoundsStrategy.ZERO)`：
// 越界值回退到 id 0 的枚举项，而不是抛异常。
int readRotation(Reader &in) {
  const int rotation = in.varInt();
  return (rotation >= 0 && rotation <= 3) ? rotation : 0;
}

int readStatus(Reader &in) {
  const int status = in.varInt();
  return (status >= 0 && status <= 2) ? status : 0;
}

void writeTestInstanceData(Writer &out,
                           const TestInstanceBlockDataPacket &data) {
  out.bool_(data.test.has_value());
  if (data.test)
    out.string(*data.test);
  out.varInt(data.size.x);
  out.varInt(data.size.y);
  out.varInt(data.size.z);
  out.varInt(static_cast<int>(data.rotation));
  out.bool_(data.ignoreEntities);
  out.varInt(static_cast<int>(data.status));
  out.bool_(data.errorMessage.has_value());
  if (data.errorMessage)
    writeRawNbt(out, *data.errorMessage);
}

TestInstanceBlockDataPacket readTestInstanceData(Reader &in) {
  TestInstanceBlockDataPacket data;
  if (in.bool_())
    data.test = in.string();
  data.size = {in.varInt(), in.varInt(), in.varInt()};
  data.rotation = static_cast<StructureRotation>(readRotation(in));
  data.ignoreEntities = in.bool_();
  data.status = static_cast<TestInstanceStatus>(readStatus(in));
  if (in.bool_())
    data.errorMessage = readRawNbt(in);
  return data;
}

} // namespace

nbt::Tag makeLiteralComponent(std::string text) {
  nbt::Tag component = nbt::Tag::makeCompound();
  component.put("text", nbt::Tag::makeString(std::move(text)));
  return component;
}

ServerboundSetTestBlockPacket
readServerboundSetTestBlockPacket(Reader &in) {
  ServerboundSetTestBlockPacket packet;
  packet.pos = in.position();
  const int mode = in.varInt();
  // ByteBufCodecs.idMapper(..., OutOfBoundsStrategy.ZERO)：越界回退 START。
  packet.mode = (mode >= 0 && mode <= 3)
                    ? static_cast<TestBlockMode>(mode)
                    : TestBlockMode::Start;
  packet.message = in.string();
  if (!in.empty())
    throw ProtocolError("invalid set_test_block");
  return packet;
}

void writeServerboundSetTestBlockPacket(
    Writer &out, const ServerboundSetTestBlockPacket &packet) {
  out.position(packet.pos);
  out.varInt(static_cast<int>(packet.mode));
  out.string(packet.message);
}

ServerboundTestInstanceBlockActionPacket
readServerboundTestInstanceBlockActionPacket(Reader &in) {
  ServerboundTestInstanceBlockActionPacket packet;
  packet.pos = in.position();
  const int action = in.varInt();
  // Action.STREAM_CODEC 同样使用 OutOfBoundsStrategy.ZERO。
  packet.action = static_cast<TestInstanceBlockAction>(
      (action >= 0 && action <= 6) ? action : 0);
  packet.data = readTestInstanceData(in);
  if (!in.empty())
    throw ProtocolError("invalid test_instance_block_action");
  return packet;
}

void writeServerboundTestInstanceBlockActionPacket(
    Writer &out, const ServerboundTestInstanceBlockActionPacket &packet) {
  out.position(packet.pos);
  out.varInt(static_cast<int>(packet.action));
  writeTestInstanceData(out, packet.data);
}

void writeClientboundTestInstanceBlockStatus(
    Writer &out, const ClientboundTestInstanceBlockStatus &packet) {
  writeRawNbt(out, packet.status);
  out.bool_(packet.size.has_value());
  if (packet.size) {
    out.varInt(packet.size->x);
    out.varInt(packet.size->y);
    out.varInt(packet.size->z);
  }
}

ClientboundTestInstanceBlockStatus
readClientboundTestInstanceBlockStatus(Reader &in) {
  ClientboundTestInstanceBlockStatus packet;
  packet.status = readRawNbt(in);
  if (in.bool_())
    packet.size = Pos{in.varInt(), in.varInt(), in.varInt()};
  if (!in.empty())
    throw ProtocolError("invalid test_instance_block_status");
  return packet;
}

// ---------------------------------------------------------------------------
// Session handlers
// ---------------------------------------------------------------------------
void Session::handleSetTestBlockPacket(Reader &in) {
  const ServerboundSetTestBlockPacket packet =
      readServerboundSetTestBlockPacket(in);
  // ServerGamePacketListenerImpl.handleSetTestBlock: canUseGameMasterBlocks().
  if (options_.commandPermissionLevel < 2)
    return;
  if (!world_ || phase_ != Phase::Play || !world_->isLoaded(packet.pos))
    return;
  if (!testBlockEntityAt(*world_, packet.pos))
    return;
  if (!world_->getBlock(packet.pos).is(Blocks::TEST_BLOCK))
    return;

  auto be = testBlockEntityAt(*world_, packet.pos);
  be->setMode(*world_, packet.pos, packet.mode);
  // setMode 可能重建 BE，重新取一次。
  be = testBlockEntityAt(*world_, packet.pos);
  if (!be)
    return;
  be->setMessage(packet.message);
  storageSetChanged(*world_, packet.pos, BlockEntityType::TestBlock);
  world_->notifyBlockEntityUpdate(packet.pos);
}

void Session::handleTestInstanceBlockActionPacket(Reader &in) {
  const ServerboundTestInstanceBlockActionPacket packet =
      readServerboundTestInstanceBlockActionPacket(in);
  if (options_.commandPermissionLevel < 2)
    return;
  if (!world_ || phase_ != Phase::Play || !world_->isLoaded(packet.pos))
    return;
  auto be = testInstanceBlockEntityAt(*world_, packet.pos);
  if (!be)
    return;

  if (packet.action == TestInstanceBlockAction::Query ||
      packet.action == TestInstanceBlockAction::Init) {
    ClientboundTestInstanceBlockStatus status;
    if (packet.data.test) {
      status.status =
          makeLiteralComponent(*packet.data.test);
    } else {
      status.status =
          makeLiteralComponent("test_instance.description.no_test");
    }
    // QUERY 用模板尺寸回答；INIT 的 size 为空（对照 Java）。
    if (packet.action == TestInstanceBlockAction::Query && packet.data.test) {
      const auto it =
          world_->savedStructureTemplates.find(*packet.data.test);
      if (it != world_->savedStructureTemplates.end())
        status.size = it->second.size;
    }
    Writer out;
    writeClientboundTestInstanceBlockStatus(out, status);
    send("test_instance_block_status", out);
    return;
  }

  TestInstanceBlockData data;
  data.test = packet.data.test;
  data.size = packet.data.size;
  data.rotation = packet.data.rotation;
  data.ignoreEntities = packet.data.ignoreEntities;
  data.status = packet.data.status;
  data.errorMessage = packet.data.errorMessage;
  be->setData(std::move(data));

  switch (packet.action) {
  case TestInstanceBlockAction::Reset:
    be->resetTest(*world_, packet.pos);
    break;
  case TestInstanceBlockAction::Save:
    // SAVE 与 EXPORT 在内存模板表上的分支相同；磁盘 .snbt 仍是 TODO。
    (void)be->exportTest(*world_, packet.pos);
    break;
  case TestInstanceBlockAction::Export:
    (void)be->exportTest(*world_, packet.pos);
    break;
  case TestInstanceBlockAction::Run:
    be->runTest(*world_, packet.pos);
    break;
  case TestInstanceBlockAction::Set:
  case TestInstanceBlockAction::Init:
  case TestInstanceBlockAction::Query:
    break;
  }
  storageSetChanged(*world_, packet.pos, BlockEntityType::TestInstanceBlock);
  world_->notifyBlockEntityUpdate(packet.pos);
}

} // namespace tuff::net
