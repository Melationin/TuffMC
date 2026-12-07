#include "tuff/network/test_block_packets.hpp"

#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tuff::net {
namespace {

constexpr int kMaxTestInstanceAxis = 48;

// --- 无名根网络 NBT（NbtIo.writeAnyTag / NbtIo.readAnyTag）--------------------
// 统一走 `tuff::nbt::{writeNetworkAny,readNetworkAny}`：使用 2 字节大端 uint16
// 字符串长度、深度上限 <= 512、2 MiB 字节配额并拒绝空元素列表。
void writeRawNbt(Writer &out, const nbt::Tag &tag) {
  try {
    const std::vector<std::uint8_t> encoded = nbt::writeNetworkAny(tag);
    out.raw(encoded);
  } catch (const nbt::Error &e) {
    throw ProtocolError(e.what());
  }
}

nbt::Tag readRawNbt(Reader &in) {
  std::size_t consumed = 0;
  try {
    nbt::Tag tag = nbt::readNetworkAny(in.data.subspan(in.pos), &consumed);
    in.pos += consumed;
    return tag;
  } catch (const nbt::Error &e) {
    throw ProtocolError(e.what());
  }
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
  const int sx = in.varInt();
  const int sy = in.varInt();
  const int sz = in.varInt();
  data.size = {std::clamp(sx, 0, kMaxTestInstanceAxis),
               std::clamp(sy, 0, kMaxTestInstanceAxis),
               std::clamp(sz, 0, kMaxTestInstanceAxis)};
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
  // ServerGamePacketListenerImpl.handleSetTestBlock: canUseGameMasterBlocks().
  if (!canUseGameMasterBlocks())
    return;
  const ServerboundSetTestBlockPacket packet =
      readServerboundSetTestBlockPacket(in);
  if (!world_ || !world_->isLoaded(packet.pos))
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
  // 先校验权限，避免无权玩家触发 NBT 解码与结构缓冲分配。
  if (!canUseGameMasterBlocks())
    return;
  const ServerboundTestInstanceBlockActionPacket packet =
      readServerboundTestInstanceBlockActionPacket(in);
  if (!world_ || !world_->isLoaded(packet.pos))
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
      Pos probedSize{};
      StructureLoadOptions probeOpts;
      probeOpts.name = *packet.data.test;
      probeOpts.placeBlocks = false;
      probeOpts.outSize = &probedSize;
      if (loadWorldStructureTemplate(*world_, probeOpts))
        status.size = probedSize;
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
