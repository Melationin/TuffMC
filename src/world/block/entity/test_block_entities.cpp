#include "tuff/world/block/entity/test_block_entities.hpp"

#include "tuff/core/codec.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <iostream>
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
    return "clockwise_90";
  case StructureRotation::Clockwise180:
    return "180";
  case StructureRotation::Counterclockwise90:
    return "counterclockwise_90";
  case StructureRotation::None:
    break;
  }
  return "none";
}

StructureRotation structureRotationFromName(std::string_view name) noexcept {
  if (name == "clockwise_90" || name == "CLOCKWISE_90")
    return StructureRotation::Clockwise90;
  if (name == "180" || name == "CLOCKWISE_180")
    return StructureRotation::Clockwise180;
  if (name == "counterclockwise_90" || name == "COUNTERCLOCKWISE_90")
    return StructureRotation::Counterclockwise90;
  return StructureRotation::None;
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

bool isBlankMessage(std::string_view text) noexcept {
  for (unsigned char ch : text) {
    if (!std::isspace(ch))
      return false;
  }
  return true;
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
    // 严格对齐 26.1 `TestBlockEntity.trigger`（TestBlockEntity.java:95-102）：
    // 只调用 `willTickThisTick` 查询当刻计划队列，不额外排 1 刻复位；START
    // 保持 powered 输出直至外部调用 `reset()` 或显式排入的 `TestBlock.tick` 执行。
    (void)world.willTickThisTick(blockPos, source);
    log(blockPos);
  } else {
    if (mode == TestBlockMode::Log)
      log(blockPos);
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

void TestBlockEntity::log(Pos blockPos) const {
  if (!isBlankMessage(message)) {
    std::clog << "Test " << testBlockModeName(mode)
              << " (at BlockPos{x=" << blockPos.x << ", y=" << blockPos.y
              << ", z=" << blockPos.z << "}): " << message << '\n';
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
  if (!data.test || data.test->empty())
    return false;
  // TODO(S3D-P1-23): Resolve `data.test` through the `GameTestInstance`
  // datapack registry to its `structure` resource key and configured test
  // `padding` bounds once the `GameTestInstance` registry is implemented.
  Pos templateSize{};
  StructureLoadOptions probeOpts;
  probeOpts.name = *data.test;
  probeOpts.placeBlocks = false;
  probeOpts.outSize = &templateSize;
  if (!loadWorldStructureTemplate(world, probeOpts))
    return false;

  const Pos resolvedSize = clampTestInstanceSize(templateSize);
  data.size = resolvedSize;
  const Pos origin = structurePosFor(blockPos);
  const Pos extent = transformedSizeOf(resolvedSize, data.rotation);
  // `StructureUtils.clearSpaceForStructure` + `removeEntities`：
  // 仅在模板解析成功后按解析得到的尺寸清空区域、陈旧计划刻/方块事件与非玩家实体。
  for (int y = 0; y < extent.y; ++y) {
    for (int z = 0; z < extent.z; ++z) {
      for (int x = 0; x < extent.x; ++x) {
        const Pos target{origin.x + x, origin.y + y, origin.z + z};
        if (world.isLoaded(target)) {
          world.setBlock(target, Blocks::AIR.defaultState(), 818);
          world.updateNeighborsAt(target, BlockRef(Blocks::AIR));
        }
      }
    }
  }
  if (extent.x > 0 && extent.y > 0 && extent.z > 0) {
    const Pos minPos = origin;
    const Pos maxPos{origin.x + extent.x - 1, origin.y + extent.y - 1,
                     origin.z + extent.z - 1};
    world.clearBlockTicksAndEventsInBox(minPos, maxPos);
    const Aabb entityBounds{static_cast<double>(origin.x),
                            static_cast<double>(origin.y),
                            static_cast<double>(origin.z),
                            static_cast<double>(origin.x + extent.x),
                            static_cast<double>(origin.y + extent.y),
                            static_cast<double>(origin.z + extent.z)};
    for (Entity *ent : world.entitiesIn(entityBounds)) {
      if (ent && !ent->isRemoved() && !ent->isPlayer())
        ent->discard();
    }
  }

  StructureLoadOptions loadOpts;
  loadOpts.name = *data.test;
  loadOpts.origin = origin;
  loadOpts.mirror = StructureMirror::None;
  loadOpts.rotation = data.rotation;
  loadOpts.centeredRotation = true;
  loadOpts.ignoreEntities = data.ignoreEntities;
  loadOpts.placeBlocks = true;
  loadOpts.knownShape = true;
  loadOpts.setBlockFlags = 818;
  loadOpts.outSize = &templateSize;
  if (!loadWorldStructureTemplate(world, loadOpts))
    return false;
  data.size = clampTestInstanceSize(templateSize);
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
  return true;
}

bool TestInstanceBlockEntity::exportTest(World &world, Pos blockPos) {
  if (!data.test)
    return false;
  const Pos clampedSize = clampTestInstanceSize(data.size);
  data.size = clampedSize;
  const Pos origin = structurePosFor(blockPos);
  StructureSaveOptions saveOpts;
  saveOpts.name = *data.test;
  saveOpts.origin = origin;
  saveOpts.size = clampedSize;
  saveOpts.ignoreEntities = data.ignoreEntities;
  saveOpts.writeToDisk = true;
  if (!saveWorldStructureTemplate(world, saveOpts))
    return false;
  markChanged(world, blockPos, BlockEntityType::TestInstanceBlock);
  return true;
}

void TestInstanceBlockEntity::resetTest(World &world, Pos blockPos) {
  // 对应 `TestInstanceBlockEntity.resetTest`：先解析并放置模板，
  // 模板缺失时不得先抹除当前世界中的方块与实体。
  const bool placed = placeStructure(world, blockPos);
  data.status = TestInstanceStatus::Cleared;
  data.errorMessage.reset();
  if (placed) {
    const Pos origin = structurePosFor(blockPos);
    const Pos extent = transformedSize();
    for (int y = 0; y < extent.y; ++y) {
      for (int z = 0; z < extent.z; ++z) {
        for (int x = 0; x < extent.x; ++x) {
          const Pos target{origin.x + x, origin.y + y, origin.z + z};
          if (auto testBlock = testBlockEntityAt(world, target))
            testBlock->reset(world, testBlock->pos);
        }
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
        nbt_util::getString(*dataTag, "rotation").value_or("none"));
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

std::optional<BlockState>
testBlockGetStateForPlacement(World &, const Block &block,
                              const BlockPlaceContext &ctx) {
  BlockState toPlace = block.defaultState();
  if (const auto *bs = (ctx.heldItem && ctx.heldItem->components)
                           ? ctx.heldItem->components->get<ComponentId::BlockState>()
                           : nullptr) {
    if (auto it = bs->find("mode"); it != bs->end()) {
      std::uint32_t variant = 0;
      if (block.stateDefinition().with(toPlace.variant(), "mode", it->second,
                                       variant)) {
        toPlace = BlockState::fromId(block.firstState() + variant);
      }
    }
  }
  return toPlace;
}

} // namespace

namespace detail {

void bindTestBlockBehaviours(Block &block) {
  if (block.blockEntityType() != BlockEntityType::TestBlock)
    return;
  block.interactionBehaviours_.getStateForPlacement =
      &testBlockGetStateForPlacement;
  block.behaviours_.tick = &testBlockTick;
  block.behaviours_.neighborChanged = &testBlockNeighborChanged;
  block.signalBehaviours_.getSignal = &testBlockGetSignal;
}

} // namespace detail
} // namespace tuff
