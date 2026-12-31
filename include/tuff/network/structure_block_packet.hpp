#pragma once
// ServerboundSetStructureBlockPacket（协议 775，packet id 59）的线格式编解码。
//
// 对照 net/minecraft/network/protocol/game/ServerboundSetStructureBlockPacket.java：
//   BlockPos pos
//   VarInt   updateType（0 UPDATE_DATA / 1 SAVE_AREA / 2 LOAD_AREA / 3 SCAN_AREA）
//   VarInt   mode（0 SAVE / 1 LOAD / 2 CORNER / 3 DATA）
//   String   name
//   i8 offsetX/Y/Z（读入后 clamp [-48, 48]）
//   i8 sizeX/Y/Z（读入后 clamp [0, 48]）
//   VarInt   mirror（0 NONE / 1 LEFT_RIGHT / 2 FRONT_BACK）
//   VarInt   rotation（0 NONE / 1 CLOCKWISE_90 / 2 CLOCKWISE_180 / 3 COUNTERCLOCKWISE_90）
//   String   data（metadata，readUtf(128)）
//   f32      integrity（clamp [0, 1]）
//   VarLong  seed
//   u8       flags（0x01 ignoreEntities / 0x02 showAir / 0x04 showBoundingBox / 0x08 strict）
#include "tuff/network/wire.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"

#include <cstdint>
#include <string>

namespace tuff::net {

enum class StructureUpdateType : std::uint8_t {
  UpdateData = 0,
  SaveArea = 1,
  LoadArea = 2,
  ScanArea = 3,
};

struct ServerboundSetStructureBlockPacket {
  Pos pos{};
  StructureUpdateType updateType = StructureUpdateType::UpdateData;
  StructureMode mode = StructureMode::Data;
  std::string name;
  Pos offset{};
  Pos size{};
  StructureMirror mirror = StructureMirror::None;
  StructureRotation rotation = StructureRotation::None;
  std::string data;
  bool ignoreEntities = true;
  bool strict = false;
  bool showAir = false;
  bool showBoundingBox = true;
  float integrity = 1.0F;
  std::int64_t seed = 0;
};

// 只解码线上字段。动态规则在主线程应用。
ServerboundSetStructureBlockPacket readStructureBlockFields(Reader &in);

// 读取并校验整包体（消费完整 payload；尾部多余字节抛 ProtocolError）。
ServerboundSetStructureBlockPacket
readServerboundSetStructureBlockPacket(Reader &in);
void writeServerboundSetStructureBlockPacket(
    Writer &out, const ServerboundSetStructureBlockPacket &packet);

} // namespace tuff::net
