#include "tuff/world/block/entity/test_block_entities.hpp"

#include "tuff/core/codec.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {
namespace {

constexpr int kMaxTestInstanceSizePerAxis = 48;

Pos clampTestInstanceSize(Pos size) noexcept {
  return {std::clamp(size.x, 0, kMaxTestInstanceSizePerAxis),
          std::clamp(size.y, 0, kMaxTestInstanceSizePerAxis),
          std::clamp(size.z, 0, kMaxTestInstanceSizePerAxis)};
}

// Vec3i.CODEC 在 NBT 里是 TAG_Int_Array（`[x, y, z]`）。
nbt::Tag vec3iToTag(Pos p) {
  return nbt::Tag::makeIntArray(
      {static_cast<std::int32_t>(p.x), static_cast<std::int32_t>(p.y),
       static_cast<std::int32_t>(p.z)});
}

Pos vec3iFromTag(const nbt::Tag &tag, Pos fallback = {}) {
  if (!tag.isIntArray())
    return fallback;
  const auto &values = tag.asInts();
  if (values.size() != 3)
    return fallback;
  return Pos{static_cast<int>(values[0]), static_cast<int>(values[1]),
             static_cast<int>(values[2])};
}

std::string_view structureRotationName(StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return "CLOCKWISE_90";
  case StructureRotation::Clockwise180:
    return "CLOCKWISE_180";
  case StructureRotation::Counterclockwise90:
    return "COUNTERCLOCKWISE_90";
  case StructureRotation::None:
    break;
  }
  return "NONE";
}

StructureRotation structureRotationFromName(std::string_view name) noexcept {
  if (name == "CLOCKWISE_90")
    return StructureRotation::Clockwise90;
  if (name == "CLOCKWISE_180")
    return StructureRotation::Clockwise180;
  if (name == "COUNTERCLOCKWISE_90")
    return StructureRotation::Counterclockwise90;
  return StructureRotation::None;
}

Rotation toBlockRotation(StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return Rotation::Clockwise90;
  case StructureRotation::Clockwise180:
    return Rotation::Clockwise180;
  case StructureRotation::Counterclockwise90:
    return Rotation::Counterclockwise90;
  case StructureRotation::None:
    break;
  }
  return Rotation::None;
}

// 把源坐标（0 <= p < size）旋转到目标边界盒坐标。
Pos rotateOffset(Pos p, Pos size, StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return {size.z - 1 - p.z, p.y, p.x};
  case StructureRotation::Clockwise180:
    return {size.x - 1 - p.x, p.y, size.z - 1 - p.z};
  case StructureRotation::Counterclockwise90:
    return {p.z, p.y, size.x - 1 - p.x};
  case StructureRotation::None:
    break;
  }
  return p;
}

bool axesSwitched(StructureRotation rotation) noexcept {
  return rotation == StructureRotation::Clockwise90 ||
         rotation == StructureRotation::Counterclockwise90;
}

Pos transformedSizeOf(Pos size, StructureRotation rotation) noexcept {
  if (axesSwitched(rotation))
    return {size.z, size.y, size.x};
  return size;
}

void markChanged(World &world, Pos pos, BlockEntityType type) {
  storageSetChanged(world, pos, type);
  world.notifyBlockEntityUpdate(pos);
}

} // namespace

// ---------------------------------------------------------------------------
// TestBlockMode
// ---------------------------------------------------------------------------
std::string_view testBlockModeName(TestBlockMode mode) noexcept {
  switch (mode) {
  case TestBlockMode::Start:
    return "start";
  case TestBlockMode::Log:
    return "log";
  case TestBlockMode::Fail:
    return "fail";
  case TestBlockMode::Accept:
    return "accept";
  }
  return "fail";
}

TestBlockMode testBlockModeFromName(std::string_view name,
                                    TestBlockMode fallback) noexcept {
  if (name == "start")
    return TestBlockMode::Start;
  if (name == "log")
    return TestBlockMode::Log;
  if (name == "fail")
    return TestBlockMode::Fail;
  if (name == "accept")
    return TestBlockMode::Accept;
  return fallback;
}

// ---------------------------------------------------------------------------
// TestBlockEntity
// ---------------------------------------------------------------------------
TestBlockEntity::TestBlockEntity(Pos pos, BlockState cachedState)
    : BlockEntity(BlockEntityType::TestBlock, pos, cachedState) {
  // `new TestBlockEntity(pos, state)` 从方块状态读取初始 mode。
  if (cachedState.is(Blocks::TEST_BLOCK))
    mode = testBlockModeFromName(cachedState.getView("mode", "start"),
                                 TestBlockMode::Start);
}

void TestBlockEntity::setMode(World &world, Pos blockPos,
                              TestBlockMode nextMode) {
  mode = nextMode;
  const BlockState current = world.getBlock(blockPos);
  if (current.is(Blocks::TEST_BLOCK)) {
    const BlockState next =
        current.with("mode", testBlockModeName(nextMode));
    if (!(next == current))
      world.setBlock(blockPos, next, 2);
    // setBlock 可能重建 BE（同类型通常保留，但不要依赖这一点）。
    if (auto refreshed = testBlockEntityAt(world, blockPos);
        refreshed && refreshed.get() != this) {
      refreshed->mode = nextMode;
      refreshed->cachedState = world.getBlock(blockPos);
    }
  }
}

void TestBlockEntity::trigger(World &world, Pos blockPos) {
  if (mode == TestBlockMode::Start) {
    powered = true;
    const BlockState state = world.getBlock(blockPos);
    const BlockRef source(state.block());
    world.updateNeighborsAt(blockPos, source);
    // Java 在 GameTest runner 里由外部排刻；这里按 `TestBlock.tick` 的语义
    // 排 1 刻，tick 会调用 reset() 把 powered 归零。
    world.scheduleTick(blockPos, source, 1);
  } else {
    triggered = true;
  }
}

void TestBlockEntity::reset(World &world, Pos blockPos) {
  triggered = false;
  if (mode == TestBlockMode::Start) {
    powered = false;
    const BlockState state = world.getBlock(blockPos);
    world.updateNeighborsAt(blockPos, BlockRef(state.block()));
  }
}

std::shared_ptr<TestBlockEntity> testBlockEntityAt(const World &world,
                                                    Pos pos) {
  return world.getBlockEntity<TestBlockEntity>(pos);
}

// ---------------------------------------------------------------------------
// TestInstanceStatus
// ---------------------------------------------------------------------------
std::string_view testInstanceStatusName(TestInstanceStatus status) noexcept {
  switch (status) {
  case TestInstanceStatus::Cleared:
    return "cleared";
  case TestInstanceStatus::Running:
    return "running";
  case TestInstanceStatus::Finished:
    return "finished";
  }
  return "cleared";
}

TestInstanceStatus testInstanceStatusFromName(
    std::string_view name, TestInstanceStatus fallback) noexcept {
  if (name == "cleared")
    return TestInstanceStatus::Cleared;
  if (name == "running")
    return TestInstanceStatus::Running;
  if (name == "finished")
    return TestInstanceStatus::Finished;
  return fallback;
}

// ---------------------------------------------------------------------------
// TestInstanceBlockEntity
// ---------------------------------------------------------------------------
TestInstanceBlockEntity::TestInstanceBlockEntity(Pos pos,
                                                 BlockState cachedState)
    : BlockEntity(BlockEntityType::TestInstanceBlock, pos, cachedState) {}

Pos TestInstanceBlockEntity::transformedSize() const noexcept {
  return transformedSizeOf(clampTestInstanceSize(data.size), data.rotation);
}

Pos TestInstanceBlockEntity::structureMax() const noexcept {
  const Pos origin = structurePos();
  const Pos extent = transformedSize();
  auto axisMax = [](int base, int size) noexcept -> int {
    const std::int64_t maxCoord =
        static_cast<std::int64_t>(base) +
        std::max<std::int64_t>(0, size) - 1;
    return static_cast<int>(std::clamp<std::int64_t>(
        maxCoord, std::numeric_limits<int>::min(),
        std::numeric_limits<int>::max()));
  };
  return {axisMax(origin.x, extent.x), axisMax(origin.y, extent.y),
          axisMax(origin.z, extent.z)};
}

bool TestInstanceBlockEntity::contains(Pos p) const noexcept {
  const Pos min = structureMin();
  const Pos max = structureMax();
  return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y &&
         p.z >= min.z && p.z <= max.z;
}

bool TestInstanceBlockEntity::placeStructure(World &world, Pos blockPos) {
  if (!data.test)
    return false;
  const auto it = world.savedStructureTemplates.find(*data.test);
  if (it == world.savedStructureTemplates.end())
    return false;
  const SavedStructureTemplate &tpl = it->second;
  // `loadStructureInfo`：模板尺寸覆盖 Data.size，同时按轴限制在 [0, 48]。
  data.size = clampTestInstanceSize(tpl.size);
  const Pos origin = structurePosFor(blockPos);
  const Rotation rotation = toBlockRotation(data.rotation);
  for (const SavedStructureBlock &saved : tpl.blocks) {
    if (saved.state.is(Blocks::STRUCTURE_VOID))
      continue;
    const Pos rotated = rotateOffset(saved.pos, data.size, data.rotation);
    const Pos target{origin.x + rotated.x, origin.y + rotated.y,
                     origin.z + rotated.z};
    if (!world.isLoaded(target))
      continue;
    const BlockState placed =
        blockTransformApply(saved.state, Mirror::None, rotation);
    world.setBlock(target, placed, 2);
  }
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
  return true;
}

bool TestInstanceBlockEntity::exportTest(World &world, Pos blockPos) {
  if (!data.test)
    return false;
  // TODO: 26.1 的 `exportTest` 会先 `StructureBlockEntity.saveStructure` 再
  // 通过 `TemplatePathFactory.testTemplates()` 写 `.snbt` 到磁盘；这里只维护
  // `World::savedStructureTemplates` 内存表（与 StructureBlockEntity 共用）。
  const Pos clampedSize = clampTestInstanceSize(data.size);
  data.size = clampedSize;
  SavedStructureTemplate tpl;
  tpl.size = clampedSize;
  const Pos origin = structurePosFor(blockPos);
  const std::int64_t volume = static_cast<std::int64_t>(clampedSize.x) *
                              static_cast<std::int64_t>(clampedSize.y) *
                              static_cast<std::int64_t>(clampedSize.z);
  tpl.blocks.reserve(static_cast<std::size_t>(std::max<std::int64_t>(0, volume)));
  // 模板按**未旋转**的局部坐标保存；`placeStructure` 再按 data.rotation 放置，
  // 因此 export -> place 对同一 rotation 是自洽的。
  for (int y = 0; y < clampedSize.y; ++y) {
    for (int z = 0; z < clampedSize.z; ++z) {
      for (int x = 0; x < clampedSize.x; ++x) {
        tpl.blocks.push_back(
            SavedStructureBlock{Pos{x, y, z},
                                world.getBlock(Pos{origin.x + x, origin.y + y,
                                                   origin.z + z})});
      }
    }
  }
  world.savedStructureTemplates[*data.test] = std::move(tpl);
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
  return true;
}

void TestInstanceBlockEntity::resetTest(World &world, Pos blockPos) {
  // `StructureUtils.clearSpaceForStructure`：先把内部边界盒清成空气。
  data.size = clampTestInstanceSize(data.size);
  const Pos origin = structurePosFor(blockPos);
  const Pos extent = transformedSize();
  for (int y = 0; y < extent.y; ++y) {
    for (int z = 0; z < extent.z; ++z) {
      for (int x = 0; x < extent.x; ++x) {
        const Pos target{origin.x + x, origin.y + y, origin.z + z};
        if (world.isLoaded(target))
          world.setBlock(target, Blocks::AIR.defaultState(), 2);
      }
    }
  }
  // 若 `test` 命中内存模板则重新放置（失败时保持清空后的状态）。
  (void)placeStructure(world, blockPos);
  data.status = TestInstanceStatus::Cleared;
  data.errorMessage.reset();
  // 重置边界盒内的 TestBlockEntity（对应 resetTest 里对测试方块的复位）。
  const Pos min = structureMin();
  const Pos max = structureMax();
  for (int y = min.y; y <= max.y; ++y) {
    for (int z = min.z; z <= max.z; ++z) {
      for (int x = min.x; x <= max.x; ++x) {
        if (auto testBlock = testBlockEntityAt(world, Pos{x, y, z}))
          testBlock->reset(world, testBlock->pos);
      }
    }
  }
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
}

void TestInstanceBlockEntity::runTest(World &world, Pos blockPos) {
  data.size = clampTestInstanceSize(data.size);
  data.status = TestInstanceStatus::Running;
  data.errorMessage.reset();
  const Pos min = structureMin();
  const Pos max = structureMax();
  for (int y = min.y; y <= max.y; ++y) {
    for (int z = min.z; z <= max.z; ++z) {
      for (int x = min.x; x <= max.x; ++x) {
        const Pos target{x, y, z};
        auto testBlock = testBlockEntityAt(world, target);
        if (!testBlock)
          continue;
        if (testBlock->getMode() == TestBlockMode::Start)
          testBlock->trigger(world, target);
      }
    }
  }
  bool failed = false;
  bool accepted = false;
  for (int y = min.y; y <= max.y; ++y) {
    for (int z = min.z; z <= max.z; ++z) {
      for (int x = min.x; x <= max.x; ++x) {
        const Pos target{x, y, z};
        auto testBlock = testBlockEntityAt(world, target);
        if (!testBlock || !testBlock->hasTriggered())
          continue;
        if (testBlock->getMode() == TestBlockMode::Fail)
          failed = true;
        else if (testBlock->getMode() == TestBlockMode::Accept)
          accepted = true;
      }
    }
  }
  if (failed) {
    data.status = TestInstanceStatus::Finished;
    data.errorMessage = nbt::Tag::makeString("test_instance_block.error.test_failed");
  } else if (accepted) {
    data.status = TestInstanceStatus::Finished;
    data.errorMessage.reset();
  }
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
}

std::shared_ptr<TestInstanceBlockEntity> testInstanceBlockEntityAt(
    const World &world, Pos pos) {
  return world.getBlockEntity<TestInstanceBlockEntity>(pos);
}

// ---------------------------------------------------------------------------
// NBT / 描述表回调
// ---------------------------------------------------------------------------
namespace test_block_detail {

std::shared_ptr<BlockEntity> createTestBlock(Pos pos, const BlockState &state) {
  auto be = std::make_shared<TestBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void testBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &t = static_cast<const TestBlockEntity &>(be);
  // Java 键序：mode -> message -> powered。
  nbt_util::putTag(out, "mode", nbt_util::strTag(testBlockModeName(t.mode)));
  nbt_util::putTag(out, "message", nbt_util::strTag(t.message));
  nbt_util::putTag(out, "powered", nbt::Tag::makeByte(t.powered ? 1 : 0));
}

void testBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &t = static_cast<TestBlockEntity &>(be);
  // `loadAdditional`：mode 用 `read(...).orElse(TestBlockMode.FAIL)`，
  // 缺失或非法都回退 FAIL；message/powered 的缺省值分别是 "" 与 false。
  t.mode = testBlockModeFromName(
      nbt_util::getString(in, "mode").value_or("fail"), TestBlockMode::Fail);
  t.message = std::string(nbt_util::getString(in, "message").value_or(""));
  t.powered = nbt_util::getBool(in, "powered").value_or(false);
  t.triggered = false;
}

bool testBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // `getUpdateTag` = `saveCustomOnly`。
  testBlockSave(be, out);
  return true;
}

std::shared_ptr<BlockEntity> createTestInstanceBlock(Pos pos,
                                                     const BlockState &state) {
  auto be = std::make_shared<TestInstanceBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void testInstanceBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &t = static_cast<const TestInstanceBlockEntity &>(be);
  nbt::Tag dataTag = nbt::Tag::makeCompound();
  // RecordCodecBuilder 的字段顺序：test, size, rotation, ignore_entities,
  // status, error_message。
  if (t.data.test)
    nbt_util::putTag(dataTag, "test", nbt_util::strTag(*t.data.test));
  nbt_util::putTag(dataTag, "size", vec3iToTag(t.data.size));
  nbt_util::putTag(dataTag, "rotation",
                   nbt_util::strTag(structureRotationName(t.data.rotation)));
  nbt_util::putTag(dataTag, "ignore_entities",
                   nbt::Tag::makeByte(t.data.ignoreEntities ? 1 : 0));
  nbt_util::putTag(
      dataTag, "status",
      nbt_util::strTag(testInstanceStatusName(t.data.status)));
  if (t.data.errorMessage &&
      !t.data.errorMessage->isEnd())
    nbt_util::putTag(dataTag, "error_message", *t.data.errorMessage);
  nbt_util::putTag(out, "data", std::move(dataTag));
  // `saveAdditional` 只在非空时写 errors。
  if (t.errors && !t.errors->isEnd())
    nbt_util::putTag(out, "errors", *t.errors);
}

void testInstanceBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &t = static_cast<TestInstanceBlockEntity &>(be);
  t.data = TestInstanceBlockData{};
  if (const nbt::Tag *dataTag = in.get("data");
      dataTag && dataTag->isCompound()) {
    if (auto test = nbt_util::getString(*dataTag, "test"); test && !test->empty())
      t.data.test = std::string(*test);
    if (const nbt::Tag *size = dataTag->get("size"); size)
      t.data.size = clampTestInstanceSize(vec3iFromTag(*size, {}));
    t.data.rotation = structureRotationFromName(
        nbt_util::getString(*dataTag, "rotation").value_or("NONE"));
    t.data.ignoreEntities =
        nbt_util::getBool(*dataTag, "ignore_entities").value_or(false);
    t.data.status = testInstanceStatusFromName(
        nbt_util::getString(*dataTag, "status").value_or("cleared"));
    if (const nbt::Tag *error = dataTag->get("error_message");
        error && !error->isEnd())
      t.data.errorMessage = *error;
  }
  if (const nbt::Tag *errors = in.get("errors"); errors && !errors->isEnd())
    t.errors = *errors;
  else
    t.errors.reset();
}

bool testInstanceBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // `getUpdateTag` = `saveCustomOnly`。
  testInstanceBlockSave(be, out);
  return true;
}

} // namespace test_block_detail

// ---------------------------------------------------------------------------
// TestBlock / TestBlockEntity 的方块行为（`TestBlock.java`）
// ---------------------------------------------------------------------------
namespace {

TestBlockEntity *serverTestBlockEntity(World &world, Pos pos) {
  return world.getBlockEntity<TestBlockEntity>(pos).get();
}

void testBlockTick(World &world, Pos pos, const BlockState &,
                   Random &) {
  if (auto *be = serverTestBlockEntity(world, pos))
    be->reset(world, pos);
}

void testBlockNeighborChanged(World &world, Pos pos, const BlockState &,
                              const BlockRef &, bool) {
  auto *be = serverTestBlockEntity(world, pos);
  if (!be || be->getMode() == TestBlockMode::Start)
    return;
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  const bool powered = be->isPowered();
  if (shouldTrigger && !powered) {
    be->setPowered(true);
    be->trigger(world, pos);
  } else if (!shouldTrigger && powered) {
    be->setPowered(false);
  }
}

int testBlockGetSignal(const World &world, Pos pos, const BlockState &state,
                       Direction) {
  if (state.getView("mode", "start") != "start")
    return 0;
  auto be = world.getBlockEntity<TestBlockEntity>(pos);
  return be && be->isPowered() ? 15 : 0;
}

} // namespace

namespace detail {

void bindTestBlockBehaviours(Block &block) {
  if (block.blockEntityType() != BlockEntityType::TestBlock)
    return;
  block.behaviours_.tick = &testBlockTick;
  block.behaviours_.neighborChanged = &testBlockNeighborChanged;
  block.signalBehaviours_.getSignal = &testBlockGetSignal;
}

} // namespace detail
} // namespace tuff
