// TestBlockEntity / TestInstanceBlockEntity / test block 协议包行为断言。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/TestBlockEntity.java
//   * net/minecraft/world/level/block/TestBlock.java
//   * net/minecraft/world/level/block/state/properties/TestBlockMode.java
//   * net/minecraft/world/level/block/entity/TestInstanceBlockEntity.java
//   * net/minecraft/world/level/block/TestInstanceBlock.java
//   * net/minecraft/network/protocol/game/ServerboundSetTestBlockPacket.java
//   * net/minecraft/network/protocol/game/ServerboundTestInstanceBlockActionPacket.java
//   * net/minecraft/network/protocol/game/ClientboundTestInstanceBlockStatus.java
#include "tuff/network/session.hpp"
#include "tuff/network/test_block_packets.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;
using namespace tuff::net;

static_assert(!std::is_polymorphic_v<TestBlockEntity>);
static_assert(!std::is_polymorphic_v<TestInstanceBlockEntity>);
static_assert(static_cast<int>(TestBlockMode::Start) == 0);
static_assert(static_cast<int>(TestBlockMode::Log) == 1);
static_assert(static_cast<int>(TestBlockMode::Fail) == 2);
static_assert(static_cast<int>(TestBlockMode::Accept) == 3);
static_assert(static_cast<int>(TestInstanceStatus::Cleared) == 0);
static_assert(static_cast<int>(TestInstanceStatus::Running) == 1);
static_assert(static_cast<int>(TestInstanceStatus::Finished) == 2);

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("Test block test failed: " + msg);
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

std::shared_ptr<TestBlockEntity> placeTestBlock(World &world, Pos pos,
                                                TestBlockMode mode) {
  world.setBlock(pos, Blocks::TEST_BLOCK.defaultState().with(
                          "mode", testBlockModeName(mode)),
                 2);
  auto be = testBlockEntityAt(world, pos);
  require(be != nullptr, "test block entity created");
  be->mode = mode;
  be->cachedState = world.getBlock(pos);
  return be;
}

std::shared_ptr<TestInstanceBlockEntity>
placeTestInstanceBlock(World &world, Pos pos) {
  world.setBlock(pos, Blocks::TEST_INSTANCE_BLOCK.defaultState(), 2);
  auto be = testInstanceBlockEntityAt(world, pos);
  require(be != nullptr, "test instance block entity created");
  be->cachedState = world.getBlock(pos);
  return be;
}

// ---------------------------------------------------------------------------
// 1. TestBlockEntity NBT / buildUpdateTag / empty-state byte identity.
// ---------------------------------------------------------------------------
void testTestBlockNbt() {
  const auto &desc = blockEntityTypeDesc(BlockEntityType::TestBlock);
  const Pos pos{3, 64, 7};
  auto created =
      blockEntityCast<TestBlockEntity>(desc.create(pos, airState()));
  require(created != nullptr, "descriptor creates TestBlockEntity");
  require(created->type == BlockEntityType::TestBlock, "type tag");
  require(created->mode == TestBlockMode::Start, "default mode start");
  require(created->message.empty() && !created->powered &&
              !created->hasTriggered(),
          "empty defaults");

  created->mode = TestBlockMode::Accept;
  created->message = "hello";
  created->powered = true;
  created->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  created->extraNbt->put("CustomUnknown", nbt::Tag::makeString("keep"));

  const nbt::Tag first = saveBlockEntityWithId(*created);
  for (std::string_view field : desc.knownNbtFields)
    require(first.get(std::string(field)) != nullptr,
            "field written: " + std::string(field));
  require(first.get("mode")->asStringView() == "accept", "mode NBT name");
  require(first.get("message")->asStringView() == "hello", "message NBT");
  require(first.get("powered")->asNumber() == 1, "powered NBT");

  const BlockState testBlockState = Blocks::TEST_BLOCK.defaultState();
  auto loaded =
      blockEntityCast<TestBlockEntity>(loadBlockEntityFromNbt(first, testBlockState));
  require(loaded != nullptr, "roundtrip reloads concrete entity");
  require(loaded->mode == TestBlockMode::Accept && loaded->message == "hello" &&
              loaded->powered,
          "fields roundtrip");
  require(loaded->extraNbt && loaded->extraNbt->get("CustomUnknown") &&
              loaded->extraNbt->get("CustomUnknown")->asStringView() == "keep",
          "extraNbt preserved");
  require(nbtEqual(first, saveBlockEntityWithId(*loaded)),
          "save/load/save byte identity");

  // 空状态（airState）默认 start，且 save -> load -> save 逐字节相同。
  const nbt::Tag emptyFirst = saveBlockEntityWithId(*desc.create(pos, airState()));
  auto emptyLoaded = loadBlockEntityFromNbt(emptyFirst, testBlockState);
  require(nbtEqual(emptyFirst, saveBlockEntityWithId(*emptyLoaded)),
          "empty state byte identity");
  require(emptyFirst.get("mode")->asStringView() == "start",
          "empty mode is start");
  require(emptyFirst.get("message")->asStringView().empty(), "empty message");
  require(emptyFirst.get("powered")->asNumber() == 0, "empty powered");

  // 方块状态构造：mode 来自 state 的 mode 属性。
  const BlockState acceptState =
      Blocks::TEST_BLOCK.defaultState().with("mode", "accept");
  auto fromState = blockEntityCast<TestBlockEntity>(
      desc.create(pos, acceptState));
  require(fromState->mode == TestBlockMode::Accept,
          "constructor follows blockstate mode");

  nbt::Tag updateTag = nbt::Tag::makeCompound();
  require(desc.buildUpdateTag(*loaded, updateTag),
          "buildUpdateTag returns true");
  require(updateTag.get("mode") && updateTag.get("message") &&
              updateTag.get("powered"),
          "buildUpdateTag carries saveAdditional fields");
  require(desc.clientSynced(), "TestBlock is client synced");
}

// ---------------------------------------------------------------------------
// 2. TestBlock 行为：START 保持 powered 直至 reset/外部排刻；START/LOG 输出非空白日志。
// ---------------------------------------------------------------------------
struct ClogCapture {
  std::ostringstream buffer;
  std::streambuf *previous = nullptr;
  ClogCapture() : previous(std::clog.rdbuf(buffer.rdbuf())) {}
  ~ClogCapture() { std::clog.rdbuf(previous); }
  std::string take() {
    std::string out = buffer.str();
    buffer.str("");
    buffer.clear();
    return out;
  }
};

void testTestBlockBehaviour() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  auto be = placeTestBlock(world, pos, TestBlockMode::Start);
  const Block &block = Blocks::TEST_BLOCK;
  require(block.behaviours().tick != nullptr, "test block binds tick");
  require(block.behaviours().neighborChanged != nullptr,
          "test block binds neighborChanged");
  require(block.signalBehaviours().getSignal != nullptr,
          "test block binds getSignal");

  // S3D-P1-41：START 触发保持 powered，不自排 1 刻复位，且输出非空白消息。
  {
    ClogCapture logs;
    be->setMessage("booting test");
    be->trigger(world, pos);
    require(be->isPowered(), "START trigger powers");
    require(!be->hasTriggered(), "START does not set triggered");
    require(!world.hasScheduledTick(pos, BlockRef(block)),
            "START must not schedule its own 1-tick reset");
    require(block.getSignal(world, pos, world.getBlock(pos), Direction::Up) == 15,
            "powered START emits signal 15");
    require(logs.take() ==
                "Test start (at BlockPos{x=0, y=64, z=0}): booting test\n",
            "START trigger logs nonblank message");

    // 多次世界刻推进后 START 依然保持 powered。
    world.tick();
    world.tick();
    world.tick();
    require(be->isPowered(), "START remains powered across ticks without reset");
    require(block.getSignal(world, pos, world.getBlock(pos), Direction::Up) == 15,
            "START keeps emitting signal 15 until reset");

    // 显式 reset() 才把 powered 归零。
    be->reset(world, pos);
    require(!be->isPowered(), "explicit reset clears powered");
    require(block.getSignal(world, pos, world.getBlock(pos), Direction::Up) == 0,
            "reset clears signal");

    // 空白消息不写日志；外部显式排入 TestBlock.tick 仍会调用 reset()。
    be->setMessage("   \t\n ");
    be->trigger(world, pos);
    require(logs.take().empty(), "START with blank message logs nothing");
    require(be->isPowered(), "START re-triggers");
    world.scheduleTick(pos, BlockRef(block), 1);
    world.tick();
    require(!be->isPowered(), "externally scheduled TestBlock.tick resets START");
    require(block.getSignal(world, pos, world.getBlock(pos), Direction::Up) == 0,
            "externally scheduled TestBlock.tick clears signal");
  }

  // 非 START 模式不发信号；仅 LOG 输出非空白消息，FAIL/ACCEPT 不写日志。
  {
    ClogCapture logs;
    for (TestBlockMode mode :
         {TestBlockMode::Log, TestBlockMode::Fail, TestBlockMode::Accept}) {
      const Pos p{10 + static_cast<int>(mode), 64, 0};
      auto other = placeTestBlock(world, p, mode);
      other->setMessage("mode msg");
      other->trigger(world, p);
      require(other->hasTriggered(), "non-START trigger sets triggered");
      require(!other->isPowered(), "non-START trigger does not power");
      require(block.getSignal(world, p, world.getBlock(p), Direction::Up) == 0,
              "non-START mode emits no signal");
      const std::string emitted = logs.take();
      if (mode == TestBlockMode::Log) {
        require(emitted ==
                    "Test log (at BlockPos{x=11, y=64, z=0}): mode msg\n",
                "LOG trigger logs nonblank message");
      } else {
        require(emitted.empty(), "FAIL/ACCEPT trigger does not log");
      }
      other->reset(world, p);
      require(!other->hasTriggered(), "reset clears triggered");
    }
  }

  // neighborChanged：非 START 模式的上升沿触发（LOG 输出非空白日志），下降沿清 powered。
  {
    ClogCapture logs;
    const Pos logPos{20, 64, 0};
    auto logBe = placeTestBlock(world, logPos, TestBlockMode::Log);
    logBe->setMessage("checkpoint 1");
    world.rawSetBlock(logPos.relative(Direction::Up),
                      Blocks::REDSTONE_BLOCK.defaultState());
    block.neighborChanged(world, logPos, world.getBlock(logPos), BlockRef(block),
                          false);
    require(logBe->hasTriggered() && logBe->isPowered(),
            "rising edge triggers LOG and powers");
    require(logs.take() ==
                "Test log (at BlockPos{x=20, y=64, z=0}): checkpoint 1\n",
            "redstone rising edge on LOG logs nonblank message");
    world.rawSetBlock(logPos.relative(Direction::Up), Blocks::AIR.defaultState());
    block.neighborChanged(world, logPos, world.getBlock(logPos), BlockRef(block),
                          false);
    require(!logBe->isPowered(), "falling edge clears powered");

    // 空白 LOG 消息在上升沿不输出日志。
    logBe->setMessage("   ");
    world.rawSetBlock(logPos.relative(Direction::Up),
                      Blocks::REDSTONE_BLOCK.defaultState());
    block.neighborChanged(world, logPos, world.getBlock(logPos), BlockRef(block),
                          false);
    require(logs.take().empty(), "blank LOG message logs nothing");
  }

  // setMode 同步方块状态与 BE。
  auto startBe = placeTestBlock(world, {30, 64, 0}, TestBlockMode::Start);
  startBe->setMode(world, {30, 64, 0}, TestBlockMode::Fail);
  require(world.getBlock({30, 64, 0}).getView("mode") == "fail",
          "setMode updates blockstate");
  require(testBlockEntityAt(world, {30, 64, 0})->mode == TestBlockMode::Fail,
          "setMode updates entity");
}

// ---------------------------------------------------------------------------
// 3. TestInstanceBlockEntity NBT / buildUpdateTag / empty-state identity.
// ---------------------------------------------------------------------------
void testTestInstanceBlockNbt() {
  const auto &desc =
      blockEntityTypeDesc(BlockEntityType::TestInstanceBlock);
  const Pos pos{5, 64, 9};
  auto created = blockEntityCast<TestInstanceBlockEntity>(
      desc.create(pos, airState()));
  require(created != nullptr, "descriptor creates TestInstanceBlockEntity");
  require(created->type == BlockEntityType::TestInstanceBlock, "type tag");
  require(!created->data.test && created->data.size == Pos{0, 0, 0} &&
              created->data.rotation == StructureRotation::None &&
              !created->data.ignoreEntities &&
              created->data.status == TestInstanceStatus::Cleared &&
              !created->data.errorMessage,
          "Data defaults follow Java constructor");

  created->data.test = "test:demo";
  created->data.size = {2, 3, 4};
  created->data.rotation = StructureRotation::Clockwise90;
  created->data.ignoreEntities = true;
  created->data.status = TestInstanceStatus::Finished;
  created->data.errorMessage = nbt::Tag::makeString("boom");
  created->errors = nbt::Tag::makeList(10, {nbt::Tag::makeCompound()});
  created->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  created->extraNbt->put("CustomUnknown", nbt::Tag::makeInt(7));

  const nbt::Tag first = saveBlockEntityWithId(*created);
  const nbt::Tag *data = first.get("data");
  require(data && data->isCompound(), "data compound written");
  require(data->get("test") && data->get("test")->asStringView() == "test:demo",
          "test id");
  require(data->get("size") && data->get("size")->isIntArray(),
          "size is TAG_Int_Array (Vec3i.CODEC)");
  require(data->get("size")->asInts() ==
              std::vector<std::int32_t>({2, 3, 4}),
          "size values");
  require(data->get("rotation")->asStringView() == "clockwise_90",
          "rotation uses Rotation.CODEC lowercase name");
  require(data->get("ignore_entities")->asNumber() == 1, "ignore_entities");
  require(data->get("status")->asStringView() == "finished", "status name");
  require(data->get("error_message") &&
              data->get("error_message")->asStringView() == "boom",
          "error_message");
  require(first.get("errors") != nullptr, "errors list preserved");

  const BlockState instanceState = Blocks::TEST_INSTANCE_BLOCK.defaultState();
  auto loaded = blockEntityCast<TestInstanceBlockEntity>(
      loadBlockEntityFromNbt(first, instanceState));
  require(loaded != nullptr, "roundtrip reloads concrete entity");
  require(loaded->data.test && *loaded->data.test == "test:demo" &&
              loaded->data.size == Pos{2, 3, 4} &&
              loaded->data.rotation == StructureRotation::Clockwise90 &&
              loaded->data.ignoreEntities &&
              loaded->data.status == TestInstanceStatus::Finished &&
              loaded->data.errorMessage,
          "Data roundtrips");
  require(loaded->errors.has_value(), "errors roundtrip");
  require(loaded->extraNbt && loaded->extraNbt->get("CustomUnknown") &&
              loaded->extraNbt->get("CustomUnknown")->asNumber() == 7,
          "extraNbt preserved");
  require(nbtEqual(first, saveBlockEntityWithId(*loaded)),
          "save/load/save byte identity");

  // S3D-P0-14: 校验全部 4 种 Rotation.CODEC 小写串写盘，以及旧大写串兼容读入。
  const std::array<std::pair<StructureRotation, std::string_view>, 4> kRots{{
      {StructureRotation::None, "none"},
      {StructureRotation::Clockwise90, "clockwise_90"},
      {StructureRotation::Clockwise180, "180"},
      {StructureRotation::Counterclockwise90, "counterclockwise_90"},
  }};
  const std::array<std::pair<std::string_view, StructureRotation>, 4> kLegacy{{
      {"NONE", StructureRotation::None},
      {"CLOCKWISE_90", StructureRotation::Clockwise90},
      {"CLOCKWISE_180", StructureRotation::Clockwise180},
      {"COUNTERCLOCKWISE_90", StructureRotation::Counterclockwise90},
  }};
  for (const auto &[rot, expectedName] : kRots) {
    created->data.rotation = rot;
    const nbt::Tag savedRot = saveBlockEntityWithId(*created);
    require(savedRot.get("data")->get("rotation")->asStringView() == expectedName,
            "Rotation.CODEC save spelling: " + std::string(expectedName));
    auto reloadedRot = blockEntityCast<TestInstanceBlockEntity>(
        loadBlockEntityFromNbt(savedRot, instanceState));
    require(reloadedRot && reloadedRot->data.rotation == rot,
            "Rotation.CODEC roundtrip: " + std::string(expectedName));
  }
  for (const auto &[legacyName, expectedRot] : kLegacy) {
    nbt::Tag legacyTag = first;
    legacyTag.get("data")->put("rotation", nbt::Tag::makeString(legacyName));
    auto reloadedLegacy = blockEntityCast<TestInstanceBlockEntity>(
        loadBlockEntityFromNbt(legacyTag, instanceState));
    require(reloadedLegacy && reloadedLegacy->data.rotation == expectedRot,
            "legacy uppercase rotation read: " + std::string(legacyName));
  }

  const nbt::Tag emptyFirst =
      saveBlockEntityWithId(*desc.create(pos, airState()));
  auto emptyLoaded = loadBlockEntityFromNbt(emptyFirst, instanceState);
  require(nbtEqual(emptyFirst, saveBlockEntityWithId(*emptyLoaded)),
          "empty state byte identity");
  require(emptyFirst.get("data") && emptyFirst.get("data")->isCompound(),
          "empty state still writes data");

  nbt::Tag updateTag = nbt::Tag::makeCompound();
  require(desc.buildUpdateTag(*loaded, updateTag),
          "buildUpdateTag returns true");
  require(updateTag.get("data") != nullptr,
          "buildUpdateTag carries data");
  require(desc.clientSynced(), "TestInstanceBlock is client synced");
}

// ---------------------------------------------------------------------------
// 4. exportTest -> placeStructure -> runTest -> resetTest。
// ---------------------------------------------------------------------------
void testTestInstanceLifecycle() {
  World world;
  loadArea(world);
  const Pos pos{0, 64, 0};
  const Pos origin = TestInstanceBlockEntity::structurePosFor(pos);
  require(origin == Pos{0, 65, 1}, "STRUCTURE_OFFSET is (0,1,1)");

  auto be = placeTestInstanceBlock(world, pos);
  be->data.test = "test:demo";
  be->data.size = {2, 1, 2};

  world.setBlock(origin, Blocks::STONE.defaultState(), 2);
  world.setBlock(Pos{origin.x + 1, origin.y, origin.z},
                 Blocks::DIRT.defaultState(), 2);
  world.setBlock(Pos{origin.x, origin.y, origin.z + 1},
                 Blocks::GLASS.defaultState(), 2);
  placeTestBlock(world, Pos{origin.x + 1, origin.y, origin.z + 1},
                 TestBlockMode::Start);

  require(be->exportTest(world, pos), "exportTest succeeds");
  auto it = world.savedStructureTemplates.find("test:demo");
  require(it != world.savedStructureTemplates.end(), "template stored");
  require(it->second.size == Pos{2, 1, 2}, "template size");
  require(it->second.blocks.size() == 4, "template captures all blocks");

  // 清空后 placeStructure 恢复。
  for (int z = 0; z < 2; ++z)
    for (int x = 0; x < 2; ++x)
      world.setBlock(Pos{origin.x + x, origin.y, origin.z + z},
                     Blocks::AIR.defaultState(), 2);
  require(be->placeStructure(world, pos), "placeStructure succeeds");
  require(world.getBlock(origin).is(Blocks::STONE), "stone restored");
  require(world.getBlock(Pos{origin.x + 1, origin.y, origin.z})
              .is(Blocks::DIRT),
          "dirt restored");
  require(world.getBlock(Pos{origin.x, origin.y, origin.z + 1})
              .is(Blocks::GLASS),
          "glass restored");
  require(world.getBlock(Pos{origin.x + 1, origin.y, origin.z + 1})
              .is(Blocks::TEST_BLOCK),
          "test block restored");
  require(be->data.size == Pos{2, 1, 2}, "placeStructure keeps size");

  // runTest 触发内部 START 测试方块。
  be->runTest(world, pos);
  require(be->data.status == TestInstanceStatus::Running,
          "runTest sets RUNNING when no FAIL/ACCEPT");
  auto startBe =
      testBlockEntityAt(world, Pos{origin.x + 1, origin.y, origin.z + 1});
  require(startBe && startBe->isPowered(), "runTest triggers START test block");

  // FAIL 触发 -> FINISHED + errorMessage。
  auto failBe = placeTestBlock(world, Pos{origin.x, origin.y, origin.z},
                               TestBlockMode::Fail);
  failBe->trigger(world, Pos{origin.x, origin.y, origin.z});
  be->runTest(world, pos);
  require(be->data.status == TestInstanceStatus::Finished,
          "FAIL finishes the test");
  require(be->data.errorMessage.has_value(), "FAIL records errorMessage");

  // ACCEPT 触发 -> FINISHED 且清除 errorMessage。
  auto acceptBe = placeTestBlock(world, Pos{origin.x, origin.y, origin.z},
                                 TestBlockMode::Accept);
  acceptBe->trigger(world, Pos{origin.x, origin.y, origin.z});
  be->data.status = TestInstanceStatus::Running;
  be->data.errorMessage = nbt::Tag::makeString("stale");
  be->runTest(world, pos);
  require(be->data.status == TestInstanceStatus::Finished,
          "ACCEPT finishes the test");
  require(!be->data.errorMessage.has_value(),
          "ACCEPT clears errorMessage");

  // resetTest：清状态、清错误并复位内部测试方块。
  be->runTest(world, pos);
  be->resetTest(world, pos);
  require(be->data.status == TestInstanceStatus::Cleared,
          "resetTest sets CLEARED");
  require(!be->data.errorMessage, "resetTest clears errorMessage");
  const auto reset = testBlockEntityAt(
      world, Pos{origin.x + 1, origin.y, origin.z + 1});
  require(reset && !reset->hasTriggered() && !reset->isPowered(),
          "resetTest resets test blocks");

  // S3D-P0-15: 模板缺失时 resetTest / placeStructure 不得清空方块或移除实体。
  auto bystander = std::make_shared<ItemEntity>(
      world, Vec3{origin.x + 0.5, origin.y + 0.5, origin.z + 0.5},
      itemStack("minecraft:diamond", 1));
  world.addEntity(bystander);
  be->data.test = "test:missing";
  require(!be->placeStructure(world, pos),
          "placeStructure returns false for missing template");
  require(world.getBlock(origin).is(Blocks::STONE),
          "placeStructure leaves blocks intact when template is missing");
  require(!bystander->isRemoved(),
          "placeStructure leaves entities intact when template is missing");
  be->resetTest(world, pos);
  require(world.getBlock(origin).is(Blocks::STONE),
          "resetTest must not erase blocks when template is missing");
  require(!bystander->isRemoved(),
          "resetTest must not remove entities when template is missing");

  // 有效模板放置时按解析后的模板尺寸清场并移除区域内非玩家实体。
  be->data.test = "test:demo";
  be->data.size = {0, 0, 0};
  require(be->placeStructure(world, pos),
          "placeStructure resolves bounds from template even if stored size is 0");
  require(bystander->isRemoved(),
          "placeStructure removes non-player entities in resolved template bounds");
  require(be->data.size == Pos{2, 1, 2},
          "placeStructure updates data.size from resolved template");

  // S3D-P0-4: placeStructure / resetTest 清空测试区域内的陈旧方块计划刻与方块事件，
  // 同时不误伤测试盒之外的计划刻与事件。
  {
    const Pos insidePos = origin;
    const Pos outsidePos{origin.x + 6, origin.y, origin.z + 6};
    world.setBlock(insidePos, Blocks::NOTE_BLOCK.defaultState(), 2);
    world.setBlock(outsidePos, Blocks::NOTE_BLOCK.defaultState(), 2);
    be->data.test = "test:clear_stale";
    be->data.size = {2, 1, 2};
    require(be->exportTest(world, pos), "export stale-clear template");

    auto runClearCheck = [&](bool viaReset) {
      std::vector<Pos> firedEvents;
      world.observers().blockEventObserver = [&](const BlockEvent &ev) {
        firedEvents.push_back(ev.pos);
      };
      world.scheduleTick(insidePos, BlockRef(Blocks::REPEATER), 4);
      world.scheduleTick(outsidePos, BlockRef(Blocks::REPEATER), 4);
      world.blockEvent(insidePos, BlockRef(Blocks::NOTE_BLOCK), 0, 0);
      world.blockEvent(outsidePos, BlockRef(Blocks::NOTE_BLOCK), 0, 0);
      if (viaReset) {
        be->resetTest(world, pos);
      } else {
        require(be->placeStructure(world, pos),
                "placeStructure succeeds for stale-clear template");
      }
      require(!world.hasScheduledTick(insidePos, BlockRef(Blocks::REPEATER)),
              "test volume block tick cleared");
      require(world.hasScheduledTick(outsidePos, BlockRef(Blocks::REPEATER)),
              "outside block tick preserved");
      world.tick();
      bool sawInsideEvent = false;
      bool sawOutsideEvent = false;
      for (const Pos &evPos : firedEvents) {
        if (evPos == insidePos)
          sawInsideEvent = true;
        if (evPos == outsidePos)
          sawOutsideEvent = true;
      }
      require(!sawInsideEvent, "stale block event inside test volume cleared");
      require(sawOutsideEvent, "block event outside test volume preserved");
      world.observers().blockEventObserver = nullptr;
      for (int t = 0; t < 4; ++t)
        world.tick();
    };

    runClearCheck(false);
    runClearCheck(true);
  }
}

// ---------------------------------------------------------------------------
// 5. 线格式往返。
// ---------------------------------------------------------------------------
void testPacketWire() {
  ServerboundSetTestBlockPacket set;
  set.pos = {-12, 70, 33};
  set.mode = TestBlockMode::Accept;
  set.message = "wire message";
  Writer out;
  writeServerboundSetTestBlockPacket(out, set);
  Reader in(out.data);
  const auto decodedSet = readServerboundSetTestBlockPacket(in);
  require(decodedSet.pos == set.pos && decodedSet.mode == set.mode &&
              decodedSet.message == set.message,
          "set_test_block roundtrip");
  require(in.empty(), "set_test_block fully consumed");

  ServerboundTestInstanceBlockActionPacket action;
  action.pos = {1, 2, 3};
  action.action = TestInstanceBlockAction::Run;
  action.data.test = "test:demo";
  action.data.size = {-4, 5, 6};
  action.data.rotation = StructureRotation::Counterclockwise90;
  action.data.ignoreEntities = true;
  action.data.status = TestInstanceStatus::Finished;
  action.data.errorMessage = makeLiteralComponent("failed");
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  Reader actionIn(out.data);
  const auto decodedAction =
      readServerboundTestInstanceBlockActionPacket(actionIn);
  require(decodedAction.pos == action.pos &&
              decodedAction.action == action.action,
          "action header roundtrip");
  require(decodedAction.data.test && *decodedAction.data.test == "test:demo",
          "action test id");
  require(decodedAction.data.size == Pos{0, 5, 6},
          "action size clamped to [0, 48]");
  require(decodedAction.data.rotation == StructureRotation::Counterclockwise90,
          "action rotation");
  require(decodedAction.data.ignoreEntities, "action ignoreEntities");
  require(decodedAction.data.status == TestInstanceStatus::Finished,
          "action status");
  require(decodedAction.data.errorMessage &&
              decodedAction.data.errorMessage->isCompound() &&
              decodedAction.data.errorMessage->get("text") &&
              decodedAction.data.errorMessage->get("text")->asStringView() ==
                  "failed",
          "action error component NBT");
  require(actionIn.empty(), "action fully consumed");

  ClientboundTestInstanceBlockStatus status;
  status.status = makeLiteralComponent("ready");
  status.size = Pos{8, 9, 10};
  out = {};
  writeClientboundTestInstanceBlockStatus(out, status);
  Reader statusIn(out.data);
  const auto decodedStatus = readClientboundTestInstanceBlockStatus(statusIn);
  require(decodedStatus.status.isCompound() &&
              decodedStatus.status.get("text")->asStringView() == "ready",
          "status component");
  require(decodedStatus.size && *decodedStatus.size == Pos{8, 9, 10},
          "status size");

  // 越界 action 按 OutOfBoundsStrategy.ZERO 回退 INIT；截断载荷仍必须拒绝。
  Writer bad;
  bad.position(Pos{0, 0, 0});
  bad.varInt(7);
  Reader badIn(bad.data);
  bool threw = false;
  try {
    (void)readServerboundTestInstanceBlockActionPacket(badIn);
  } catch (const ProtocolError &) {
    threw = true;
  }
  require(threw, "invalid action rejected");
}

// ---------------------------------------------------------------------------
// 6. Session 处理器 + 权限拒绝。
// ---------------------------------------------------------------------------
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
  out.string("TestBlockTester");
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

void testSessionHandlers(const ProtocolData &data) {
  require(data.packet("play", "serverbound", "set_test_block") == 60,
          "set_test_block protocol id 60");
  require(data.packet("play", "serverbound",
                      "test_instance_block_action") == 65,
          "test_instance_block_action protocol id 65");
  World world;
  loadArea(world);
  const Pos pos{4, 64, 5};
  placeTestBlock(world, pos, TestBlockMode::Start);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 9401;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  opts.commandPermissionLevel = 2;
  Session session(world, data, opts);
  joinPlayer(session, data);

  ServerboundSetTestBlockPacket set;
  set.pos = pos;
  set.mode = TestBlockMode::Fail;
  set.message = "session message";
  Writer out;
  writeServerboundSetTestBlockPacket(out, set);
  session.receive(
      frame(data.packet("play", "serverbound", "set_test_block"), out.data));
  (void)drainPackets(session);
  require(world.getBlock(pos).getView("mode") == "fail",
          "handler updates blockstate mode");
  auto updated = testBlockEntityAt(world, pos);
  require(updated && updated->mode == TestBlockMode::Fail &&
              updated->message == "session message",
          "handler updates TestBlockEntity");

  // 权限不足：忽略。
  World otherWorld;
  loadArea(otherWorld);
  auto otherBe = placeTestBlock(otherWorld, pos, TestBlockMode::Start);
  ServerOptions low = opts;
  low.commandPermissionLevel = 1;
  low.playerId = 9402;
  Session lowSession(otherWorld, data, low);
  joinPlayer(lowSession, data);
  Writer lowOut;
  writeServerboundSetTestBlockPacket(lowOut, set);
  lowSession.receive(frame(
      data.packet("play", "serverbound", "set_test_block"), lowOut.data));
  (void)drainPackets(lowSession);
  require(otherBe->mode == TestBlockMode::Start && otherBe->message.empty(),
          "low permission leaves TestBlockEntity untouched");

  // TestInstanceBlock action：SET。
  World instanceWorld;
  loadArea(instanceWorld);
  const Pos instancePos{0, 64, 0};
  auto instanceBe = placeTestInstanceBlock(instanceWorld, instancePos);
  instanceBe->data.test = "test:session";
  instanceBe->data.size = {1, 1, 1};
  instanceWorld.savedStructureTemplates["test:session"] =
      SavedStructureTemplate{Pos{1, 1, 1},
                             {SavedStructureBlock{Pos{0, 0, 0},
                                                  Blocks::STONE.defaultState()}},
                             ""};
  ServerOptions instOpts = opts;
  instOpts.spawn = {0.5, 64.0, 0.5};
  instOpts.playerId = 9403;
  Session instSession(instanceWorld, data, instOpts);
  joinPlayer(instSession, data);

  ServerboundTestInstanceBlockActionPacket action;
  action.pos = instancePos;
  action.action = TestInstanceBlockAction::Set;
  action.data.test = "test:session";
  action.data.size = {2, 2, 2};
  action.data.rotation = StructureRotation::Clockwise180;
  action.data.ignoreEntities = true;
  action.data.status = TestInstanceStatus::Cleared;
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  instSession.receive(frame(
      data.packet("play", "serverbound", "test_instance_block_action"),
      out.data));
  (void)drainPackets(instSession);
  auto instUpdated = testInstanceBlockEntityAt(instanceWorld, instancePos);
  require(instUpdated->data.test && *instUpdated->data.test == "test:session" &&
              instUpdated->data.size == Pos{2, 2, 2} &&
              instUpdated->data.rotation == StructureRotation::Clockwise180 &&
              instUpdated->data.ignoreEntities,
          "handler applies SET data");

  // EXPORT：写入内存模板表。
  action.action = TestInstanceBlockAction::Export;
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  instSession.receive(frame(
      data.packet("play", "serverbound", "test_instance_block_action"),
      out.data));
  (void)drainPackets(instSession);
  require(instanceWorld.savedStructureTemplates.find("test:session") !=
              instanceWorld.savedStructureTemplates.end(),
          "handler executes EXPORT");

  // RUN：状态变成 RUNNING。
  action.action = TestInstanceBlockAction::Run;
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  instSession.receive(frame(
      data.packet("play", "serverbound", "test_instance_block_action"),
      out.data));
  (void)drainPackets(instSession);
  require(testInstanceBlockEntityAt(instanceWorld, instancePos)->data.status ==
              TestInstanceStatus::Running,
          "handler executes RUN");

  // RESET：状态 CLEARED。
  action.action = TestInstanceBlockAction::Reset;
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  instSession.receive(frame(
      data.packet("play", "serverbound", "test_instance_block_action"),
      out.data));
  (void)drainPackets(instSession);
  require(testInstanceBlockEntityAt(instanceWorld, instancePos)->data.status ==
              TestInstanceStatus::Cleared,
          "handler executes RESET");

  // QUERY：回发 ID 126 的 ClientboundTestInstanceBlockStatus。
  action.action = TestInstanceBlockAction::Query;
  out = {};
  writeServerboundTestInstanceBlockActionPacket(out, action);
  instSession.receive(frame(
      data.packet("play", "serverbound", "test_instance_block_action"),
      out.data));
  const auto packets = drainPackets(instSession);
  const int statusId = data.packet("play", "clientbound",
                                   "test_instance_block_status");
  require(statusId == 126, "test_instance_block_status protocol id");
  bool sawStatus = false;
  for (const CapturedPacket &packet : packets) {
    if (packet.id != statusId)
      continue;
    Reader statusIn(packet.payload);
    const auto status = readClientboundTestInstanceBlockStatus(statusIn);
    require(status.status.isCompound(), "status component is compound");
    require(status.size.has_value(), "QUERY returns structure size");
    sawStatus = true;
  }
  require(sawStatus, "QUERY emits ClientboundTestInstanceBlockStatus");
}

// ---------------------------------------------------------------------------
// 7. 0 / 49 骨架 + 描述表回调。
// ---------------------------------------------------------------------------
void testSkeletonRemoval() {
  constexpr std::size_t kCount =
      static_cast<std::size_t>(BlockEntityType::Count) - 1;
  for (std::size_t i = 1; i <= kCount; ++i) {
    const auto type = static_cast<BlockEntityType>(i);
    require(!SkeletonBlockEntity::isSkeletonType(type),
            "no protocol block entity type is a skeleton");
    const auto &desc = blockEntityTypeDesc(type);
    require(desc.create != nullptr && desc.saveAdditional != nullptr &&
                desc.loadAdditional != nullptr,
            "storage descriptor callbacks installed for every type");
  }
  require(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::TestBlock),
          "TestBlock no longer skeleton");
  require(!SkeletonBlockEntity::isSkeletonType(
              BlockEntityType::TestInstanceBlock),
          "TestInstanceBlock no longer skeleton");
  require(blockEntityTypeDesc(BlockEntityType::TestBlock).clientSynced(),
          "TestBlock client synced");
  require(
      blockEntityTypeDesc(BlockEntityType::TestInstanceBlock).clientSynced(),
      "TestInstanceBlock client synced");
  require(Blocks::TEST_BLOCK.behaviours().tick != nullptr,
          "TEST_BLOCK binds tick");
  require(Blocks::TEST_BLOCK.behaviours().neighborChanged != nullptr,
          "TEST_BLOCK binds neighborChanged");
}

} // namespace

int main(int argc, char **argv) {
  testTestBlockNbt();
  testTestBlockBehaviour();
  testTestInstanceBlockNbt();
  testTestInstanceLifecycle();
  testPacketWire();
  testSkeletonRemoval();
  if (argc >= 2) {
    const ProtocolData data{std::filesystem::path(argv[1])};
    testSessionHandlers(data);
  }
  std::cout << "test block tests passed" << '\n';
  return 0;
}
