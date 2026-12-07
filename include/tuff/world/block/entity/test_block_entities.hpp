#pragma once
// TestBlockEntity（minecraft:test_block）与 TestInstanceBlockEntity
//（minecraft:test_instance_block）的 26.1 行为复刻。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/TestBlockEntity.java
//   * net/minecraft/world/level/block/TestBlock.java
//   * net/minecraft/world/level/block/state/properties/TestBlockMode.java
//   * net/minecraft/world/level/block/entity/TestInstanceBlockEntity.java
//   * net/minecraft/world/level/block/TestInstanceBlock.java
//
// 与其它 Batch 9/10 的方块实体一致：零虚表、零 RTTI、final 结构体，并通过
// `matchesType` 由 `blockEntityCast<T>()` 做编译期分派。
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace tuff {

class Block;
class World;

// ---------------------------------------------------------------------------
// TestBlockMode（`TestBlockMode.java`）：START / LOG / FAIL / ACCEPT。
// 序列化名固定为 "start" / "log" / "fail" / "accept"，与方块状态属性 `mode` 一致。
// ---------------------------------------------------------------------------
enum class TestBlockMode : std::uint8_t {
  Start = 0,
  Log = 1,
  Fail = 2,
  Accept = 3,
};

std::string_view testBlockModeName(TestBlockMode mode) noexcept;
TestBlockMode testBlockModeFromName(
    std::string_view name,
    TestBlockMode fallback = TestBlockMode::Fail) noexcept;

// `TestBlockEntity.java`：已知 NBT 字段（无 super）。
struct TestBlockEntity final : BlockEntity {
  TestBlockEntity() : BlockEntity(BlockEntityType::TestBlock) {}
  explicit TestBlockEntity(Pos pos, BlockState cachedState = {});

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::TestBlock;
  }

  TestBlockMode mode = TestBlockMode::Start;
  std::string message;
  bool powered = false;
  // transient：`triggered` 不进 NBT。
  bool triggered = false;

  TestBlockMode getMode() const noexcept { return mode; }
  // `setMode`：写回 BE，并同步方块状态 `mode` 属性（`Block.setValue`）。
  void setMode(World &world, Pos pos, TestBlockMode nextMode);
  // `trigger`：START 置 powered、通知邻居、查询当刻计划队列并输出非空白消息（不自排 1 刻复位）；
  // LOG 输出非空白消息并记录 triggered；FAIL/ACCEPT 仅记录 triggered。
  void trigger(World &world, Pos pos);
  // `reset`：清除 triggered；START 还清除 powered 并通知邻居（可由外部或 TEST_BLOCK.tick 调用）。
  void reset(World &world, Pos pos);
  // `log`：message 非空白时按 26.1 `TestBlockEntity.log` 格式输出日志。
  void log(Pos pos) const;
  void log() const { log(pos); }

  bool hasTriggered() const noexcept { return triggered; }
  bool isPowered() const noexcept { return powered; }
  void setPowered(bool value) noexcept { powered = value; }
  void setMessage(std::string value) { message = std::move(value); }
  const std::string &getMessage() const noexcept { return message; }
};

static_assert(!std::is_polymorphic_v<TestBlockEntity>);

std::shared_ptr<TestBlockEntity> testBlockEntityAt(const World &world, Pos pos);

// ---------------------------------------------------------------------------
// TestInstanceBlockEntity（`TestInstanceBlockEntity.java`）
// ---------------------------------------------------------------------------
enum class TestInstanceStatus : std::uint8_t {
  Cleared = 0,
  Running = 1,
  Finished = 2,
};

std::string_view testInstanceStatusName(TestInstanceStatus status) noexcept;
TestInstanceStatus testInstanceStatusFromName(
    std::string_view name,
    TestInstanceStatus fallback = TestInstanceStatus::Cleared) noexcept;

// `TestInstanceBlockEntity.Data` 的 C++ 镜像。
//   test            -> `test`（可选资源位置字符串）
//   size            -> `size`（Vec3i.CODEC：TAG_Int_Array [x, y, z]）
//   rotation        -> `rotation`（"none" / "clockwise_90" / "180" / "counterclockwise_90"）
//   ignoreEntities  -> `ignore_entities`（TAG_Byte）
//   status          -> `status`（"cleared" / "running" / "finished"）
//   errorMessage    -> `error_message`（Component 原始 Tag）
struct TestInstanceBlockData {
  std::optional<std::string> test;
  Pos size{};
  StructureRotation rotation = StructureRotation::None;
  bool ignoreEntities = false; // Java 构造：new Data(..., false, CLEARED, ...)
  TestInstanceStatus status = TestInstanceStatus::Cleared;
  std::optional<nbt::Tag> errorMessage;
};

struct TestInstanceBlockEntity final : BlockEntity {
  // `TestInstanceBlockEntity.STRUCTURE_OFFSET` = (0, 1, 1)。
  static constexpr Pos kStructureOffset{0, 1, 1};

  TestInstanceBlockEntity() : BlockEntity(BlockEntityType::TestInstanceBlock) {}
  explicit TestInstanceBlockEntity(Pos pos, BlockState cachedState = {});

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::TestInstanceBlock;
  }

  TestInstanceBlockData data;
  // `errors` 列表：本实现不做 GameTest 错误标记，只无损保留原始 Tag。
  std::optional<nbt::Tag> errors;
  bool ignoreEntities() const noexcept { return data.ignoreEntities; }
  Pos size() const noexcept { return data.size; }
  StructureRotation rotation() const noexcept { return data.rotation; }

  // `getStructurePos`：pos + STRUCTURE_OFFSET。
  static Pos structurePosFor(Pos blockPos) noexcept {
    return {blockPos.x + kStructureOffset.x, blockPos.y + kStructureOffset.y,
            blockPos.z + kStructureOffset.z};
  }
  Pos structurePos() const noexcept { return structurePosFor(pos); }
  // `getTransformedSize`：90/270 度时 X/Z 互换。
  Pos transformedSize() const noexcept;
  Pos structureMin() const noexcept { return structurePos(); }
  Pos structureMax() const noexcept;
  bool contains(Pos p) const noexcept;

  // `saveTest` / `exportTest` 的纯内存版本：写入
  // `World::savedStructureTemplates[test]`。
  // TODO: .snbt 磁盘导出（TemplatePathFactory.testTemplates）与完整
  // GameTestFramework runner 尚未实现。
  bool exportTest(World &world, Pos pos);
  // `placeStructure`：从 `World::savedStructureTemplates` 载入并更新 size。
  bool placeStructure(World &world, Pos pos);
  // `resetTest`：清空结构区域（或放置模板）、status = CLEARED、清除错误、重置内部测试方块。
  void resetTest(World &world, Pos pos);
  // `runTest` 的核心子集：触发 START 测试方块并观察 FAIL/ACCEPT。
  void runTest(World &world, Pos pos);

  void setData(TestInstanceBlockData nextData) { data = std::move(nextData); }
};

static_assert(!std::is_polymorphic_v<TestInstanceBlockEntity>);

std::shared_ptr<TestInstanceBlockEntity> testInstanceBlockEntityAt(
    const World &world, Pos pos);

// 描述表/behaviour 绑定使用的工厂与 NBT 回调。
namespace test_block_detail {
std::shared_ptr<BlockEntity> createTestBlock(Pos pos, const BlockState &state);
std::shared_ptr<BlockEntity> createTestInstanceBlock(Pos pos,
                                                      const BlockState &state);
void testBlockSave(const BlockEntity &be, nbt::Tag &out);
void testBlockLoad(BlockEntity &be, const nbt::Tag &in);
bool testBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
void testInstanceBlockSave(const BlockEntity &be, nbt::Tag &out);
void testInstanceBlockLoad(BlockEntity &be, const nbt::Tag &in);
bool testInstanceBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out);
} // namespace test_block_detail

namespace detail {
// 对应 `TestBlock.java` 的 tick / neighborChanged / getSignal 绑定。
void bindTestBlockBehaviours(Block &block);
} // namespace detail

} // namespace tuff
