#pragma once
// ServerboundSetCommandBlockPacket（协议 775，packet id 54）的线格式编解码。
//
// 对照 net/minecraft/network/protocol/game/ServerboundSetCommandBlockPacket.java：
//   BlockPos pos
//   String   command（readUtf/writeUtf）
//   VarInt   mode（readEnum(CommandBlockEntity.Mode)：SEQUENCE=0/AUTO=1/REDSTONE=2）
//   u8       flags（0x01 trackOutput / 0x02 conditional / 0x04 automatic）
#include "tuff/network/wire.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"

#include <cstdint>
#include <string>

namespace tuff::net {

struct ServerboundSetCommandBlockPacket {
  Pos pos{};
  std::string command;
  CommandBlockMode mode = CommandBlockMode::Redstone;
  bool trackOutput = true;
  bool conditional = false;
  bool automatic = false;
};

// 读取并校验整包体（消费完整 payload；尾部多余字节抛 ProtocolError）。
ServerboundSetCommandBlockPacket
readServerboundSetCommandBlockPacket(Reader &in);
void writeServerboundSetCommandBlockPacket(
    Writer &out, const ServerboundSetCommandBlockPacket &packet);

} // namespace tuff::net
