#pragma once
// ServerboundSetJigsawBlockPacket（协议 775，packet id 58）与
// ServerboundJigsawGeneratePacket（packet id 27）的线格式编解码。
//
// 对照 net/minecraft/network/protocol/game/ServerboundSetJigsawBlockPacket.java：
//   BlockPos pos
//   String   name           （Identifier）
//   String   target         （Identifier）
//   String   pool           （Identifier）
//   String   finalState     （readUtf）
//   String   joint          （"rollable" / "aligned"，未知值回退 ALIGNED）
//   VarInt   selectionPriority
//   VarInt   placementPriority
//
// 对照 net/minecraft/network/protocol/game/ServerboundJigsawGeneratePacket.java：
//   BlockPos pos
//   VarInt   levels
//   bool     keepJigsaws
#include "tuff/network/wire.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"

#include <string>

namespace tuff::net {

struct ServerboundSetJigsawBlockPacket {
  Pos pos{};
  std::string name{"minecraft:empty"};
  std::string target{"minecraft:empty"};
  std::string pool{"minecraft:empty"};
  std::string finalState{"minecraft:air"};
  // `JointType.CODEC.byName(input.readUtf(), ALIGNED)`：解码缺省是 ALIGNED。
  JigsawJointType joint = JigsawJointType::Aligned;
  int selectionPriority = 0;
  int placementPriority = 0;
};

struct ServerboundJigsawGeneratePacket {
  Pos pos{};
  int levels = 0;
  bool keepJigsaws = false;
};

// 读取并校验整包体（消费完整 payload；尾部多余字节抛 ProtocolError）。
ServerboundSetJigsawBlockPacket
readServerboundSetJigsawBlockPacket(Reader &in);
void writeServerboundSetJigsawBlockPacket(
    Writer &out, const ServerboundSetJigsawBlockPacket &packet);

ServerboundJigsawGeneratePacket
readServerboundJigsawGeneratePacket(Reader &in);
void writeServerboundJigsawGeneratePacket(
    Writer &out, const ServerboundJigsawGeneratePacket &packet);

} // namespace tuff::net
