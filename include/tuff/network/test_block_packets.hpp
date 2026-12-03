#pragma once
// TestBlock / TestInstanceBlock 相关协议 775 包（编解码 + Session 处理入口）。
//
// 对照 26.1：
//   * ServerboundSetTestBlockPacket（minecraft:set_test_block，id 60）
//       BlockPos pos / VarInt mode / String message
//   * ServerboundTestInstanceBlockActionPacket（minecraft:test_instance_block_action，id 65）
//       BlockPos pos / VarInt action / TestInstanceBlockEntity.Data
//       Data = Optional<String> test / Vec3i size(VarInt x3) / VarInt rotation /
//              bool ignoreEntities / VarInt status / Optional<Component> errorMessage
//   * ClientboundTestInstanceBlockStatus（minecraft:test_instance_block_status，id 126）
//       Component status / Optional<Vec3i> size
#include "tuff/network/wire.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace tuff::net {

// 协议中 Data 的线格式镜像（Component 以原始 NBT Tag 保存）。
struct TestInstanceBlockDataPacket {
  std::optional<std::string> test;
  Pos size{};
  StructureRotation rotation = StructureRotation::None;
  bool ignoreEntities = false;
  TestInstanceStatus status = TestInstanceStatus::Cleared;
  std::optional<nbt::Tag> errorMessage;
};

struct ServerboundSetTestBlockPacket {
  Pos pos{};
  TestBlockMode mode = TestBlockMode::Start;
  std::string message;
};

enum class TestInstanceBlockAction : std::uint8_t {
  Init = 0,
  Query = 1,
  Set = 2,
  Reset = 3,
  Save = 4,
  Export = 5,
  Run = 6,
};

struct ServerboundTestInstanceBlockActionPacket {
  Pos pos{};
  TestInstanceBlockAction action = TestInstanceBlockAction::Init;
  TestInstanceBlockDataPacket data;
};

struct ClientboundTestInstanceBlockStatus {
  // Component 的 NBT 表示（通常是 {"text": "..."}）。
  nbt::Tag status;
  std::optional<Pos> size;
};

ServerboundSetTestBlockPacket readServerboundSetTestBlockPacket(Reader &in);
void writeServerboundSetTestBlockPacket(Writer &out,
                                        const ServerboundSetTestBlockPacket &p);

ServerboundTestInstanceBlockActionPacket
readServerboundTestInstanceBlockActionPacket(Reader &in);
void writeServerboundTestInstanceBlockActionPacket(
    Writer &out, const ServerboundTestInstanceBlockActionPacket &p);

void writeClientboundTestInstanceBlockStatus(
    Writer &out, const ClientboundTestInstanceBlockStatus &p);
ClientboundTestInstanceBlockStatus
readClientboundTestInstanceBlockStatus(Reader &in);

// 便于测试与 session 构造 `Component.literal(text)` 的 NBT 形态。
nbt::Tag makeLiteralComponent(std::string text);

} // namespace tuff::net
