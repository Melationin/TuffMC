// CommandBlockEntity / CommandBlock / ServerboundSetCommandBlockPacket 行为断言。
//
// 源码依据：
//   * net/minecraft/world/level/block/entity/CommandBlockEntity.java
//   * net/minecraft/world/level/BaseCommandBlock.java
//   * net/minecraft/world/level/block/CommandBlock.java
//   * net/minecraft/network/protocol/game/ServerboundSetCommandBlockPacket.java
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/command_block_packet.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_game_rules.hpp"

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

static_assert(!std::is_polymorphic_v<CommandBlockEntity>,
              "CommandBlockEntity must stay non-polymorphic");

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("Command block test failed: " + msg);
}

// --- 注入到 World 的命令执行器（对应 server_main.cpp 的注入点） -------------
command::Dispatcher *gDispatcher = nullptr;
int gExecutorCalls = 0;

bool testExecutor(World &world, Vec3 position, float, std::string_view line,
                  int permissionLevel, CommandBlockExecution &out) {
  if (!gDispatcher)
    return false;
  command::Source source;
  source.permissionLevel = permissionLevel;
  source.name = "@";
  source.world = &world;
  source.position = position;
  command::Context context;
  context.world = &world;
  const int result = gDispatcher->run(line, source, context);
  if (result < 0)
    return false;
  out.successCount = result;
  for (const auto &message : source.messages) {
    out.lastOutput = message.key;
    out.hasLastOutput = true;
  }
  ++gExecutorCalls;
  return true;
}

command::Dispatcher makeDispatcher() {
  command::Dispatcher dispatcher;
  dispatcher.registerCommand(
      command::literal("testcmd").executes(
          [](const command::Context &, command::Source &source,
             const command::CommandContext &) {
            source.success("test.ok", {});
            return 1;
          }));
  dispatcher.registerCommand(
      command::literal("failcmd").executes(
          [](const command::Context &, command::Source &,
             const command::CommandContext &) { return 0; }));
  return dispatcher;
}

void loadArea(World &world, Pos pos) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
}

// ---------------------------------------------------------------------------
// 1. NBT：save -> load -> save 恒等，条件键与 extraNbt 保留。
// ---------------------------------------------------------------------------
void testNbtRoundTrip() {
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::CommandBlock);
  const BlockState state = Blocks::COMMAND_BLOCK.defaultState();
  const Pos pos{3, 64, 7};

  auto created = blockEntityCast<CommandBlockEntity>(desc.create(pos, state));
  require(created != nullptr, "descriptor creates CommandBlockEntity");
  require(created->type == BlockEntityType::CommandBlock, "type tag");
  require(created->command.empty() && created->successCount == 0,
          "BaseCommandBlock defaults");
  require(created->trackOutput && created->updateLastExecution,
          "boolean defaults true");
  require(!created->powered && !created->automatic && !created->conditionMet,
          "CommandBlockEntity defaults false");
  require(created->lastExecution == -1, "lastExecution default -1");

  // 空状态（id/x/y/z + 默认已知键）必须逐字节往返；不再属于骨架类型。
  const nbt::Tag emptyFirst = saveBlockEntityWithId(*created);
  auto emptyLoaded = loadBlockEntityFromNbt(emptyFirst, state);
  require(emptyLoaded != nullptr, "empty state reloads");
  const nbt::Tag emptySecond = saveBlockEntityWithId(*emptyLoaded);
  require(emptyFirst == emptySecond, "empty state save/load/save identity");
  require(emptyFirst.get("Command") != nullptr, "Command written");
  require(emptyFirst.get("SuccessCount") != nullptr, "SuccessCount written");
  require(emptyFirst.get("TrackOutput") != nullptr, "TrackOutput written");
  require(emptyFirst.get("UpdateLastExecution") != nullptr,
          "UpdateLastExecution written");
  require(emptyFirst.get("powered") != nullptr, "powered written");
  require(emptyFirst.get("conditionMet") != nullptr, "conditionMet written");
  require(emptyFirst.get("auto") != nullptr, "auto written");
  require(emptyFirst.get("CustomName") == nullptr, "CustomName omitted");
  require(emptyFirst.get("LastOutput") == nullptr, "LastOutput omitted");
  require(emptyFirst.get("LastExecution") == nullptr, "LastExecution omitted");

  auto be = blockEntityCast<CommandBlockEntity>(desc.create(pos, state));
  be->command = "testcmd";
  be->successCount = 3;
  be->customName = nbt::Tag::makeString("My Command");
  be->trackOutput = true;
  be->lastOutput = nbt::Tag::makeString("last out");
  be->updateLastExecution = true;
  be->lastExecution = 1234;
  be->powered = true;
  be->automatic = true;
  be->conditionMet = true;

  const nbt::Tag saved = saveBlockEntityWithId(*be);
  require(saved.asCompound().keys() ==
              (std::vector<std::string>{"id", "x", "y", "z", "Command",
                                        "SuccessCount", "CustomName",
                                        "TrackOutput", "LastOutput",
                                        "UpdateLastExecution", "LastExecution",
                                        "powered", "conditionMet", "auto"}),
          "save order matches saveAdditional");
  require(saved.get("Command")->asStringView() == "testcmd", "Command value");
  require(saved.get("SuccessCount")->asNumber() == 3, "SuccessCount value");
  require(saved.get("CustomName")->asStringView() == "My Command",
          "CustomName value");
  require(saved.get("TrackOutput")->asNumber() == 1, "TrackOutput value");
  require(saved.get("LastOutput")->asStringView() == "last out",
          "LastOutput value");
  require(saved.get("UpdateLastExecution")->asNumber() == 1,
          "UpdateLastExecution value");
  require(saved.get("LastExecution")->asNumber() == 1234, "LastExecution value");
  require(saved.get("powered")->asNumber() == 1, "powered value");
  require(saved.get("conditionMet")->asNumber() == 1, "conditionMet value");
  require(saved.get("auto")->asNumber() == 1, "auto value");

  auto loaded = blockEntityCast<CommandBlockEntity>(
      loadBlockEntityFromNbt(saved, state));
  require(loaded != nullptr, "typed reload");
  require(loaded->command == "testcmd" && loaded->successCount == 3,
          "command/success round-trip");
  require(loaded->customName && loaded->customName->asStringView() == "My Command",
          "CustomName round-trip");
  require(loaded->trackOutput && loaded->lastOutput &&
              loaded->lastOutput->asStringView() == "last out",
          "LastOutput round-trip");
  require(loaded->updateLastExecution && loaded->lastExecution == 1234,
          "LastExecution round-trip");
  require(loaded->powered && loaded->automatic && loaded->conditionMet,
          "flags round-trip");
  require(saveBlockEntityWithId(*loaded) == saved, "full save/load/save identity");

  // trackOutput=false 时 LastOutput 不写；updateLastExecution=false 时
  // LastExecution 不写，且 load 把 lastExecution 复位为 -1。
  be->trackOutput = false;
  be->updateLastExecution = false;
  const nbt::Tag noOutput = saveBlockEntityWithId(*be);
  require(noOutput.get("LastOutput") == nullptr, "untracked LastOutput omitted");
  require(noOutput.get("LastExecution") == nullptr,
          "non-updating LastExecution omitted");
  auto noOutputLoaded = blockEntityCast<CommandBlockEntity>(
      loadBlockEntityFromNbt(noOutput, state));
  require(noOutputLoaded && !noOutputLoaded->lastOutput &&
              noOutputLoaded->lastExecution == -1,
          "load clears untracked fields");

  // 未知字段走 extraNbt，读入 -> 写回保持。
  nbt::Tag withExtra = saved;
  withExtra.put("SomeModdedField", nbt::Tag::makeString("kept"));
  auto extra = loadBlockEntityFromNbt(withExtra, state);
  require(extra != nullptr && extra->extraNbt, "extraNbt retained");
  const nbt::Tag extraSaved = saveBlockEntityWithId(*extra);
  require(extraSaved.get("SomeModdedField") != nullptr &&
              extraSaved.get("SomeModdedField")->asStringView() == "kept",
          "unknown field survives round-trip");
}

// ---------------------------------------------------------------------------
// 2. 脉冲命令方块：红石上升沿 -> 排 1 刻 -> tick 执行并更新比较器输出。
// ---------------------------------------------------------------------------
void testImpulseRisingEdge() {
  World world;
  command::Dispatcher dispatcher = makeDispatcher();
  gDispatcher = &dispatcher;
  gExecutorCalls = 0;
  world.commandBlockExecutor = &testExecutor;
  world.loadChunk(0, 0);

  const Pos pos{4, 70, 4};
  world.setBlock(pos.relative(Direction::West),
                 Blocks::REDSTONE_BLOCK.defaultState(), 3);
  const BlockState state =
      Blocks::COMMAND_BLOCK.defaultState().with("facing", "east");
  world.setBlock(pos, state, 3);
  auto be = commandBlockEntityAt(world, pos);
  require(be != nullptr, "impulse entity ensured on place");
  require(be->mode(world, pos) == CommandBlockMode::Redstone,
          "impulse mode is Redstone");
  be->command = "testcmd";
  be->lastExecution = -1;
  be->successCount = 0;
  be->powered = false;

  require(world.hasNeighborSignal(pos), "redstone block powers command block");
  Blocks::COMMAND_BLOCK.neighborChanged(world, pos, world.getBlock(pos),
                                        BlockRef(Blocks::REDSTONE_BLOCK), false);
  require(be->powered, "rising edge sets powered");
  require(world.hasScheduledTick(pos, state.block()),
          "rising edge schedules a 1-tick block tick");

  const int before = gExecutorCalls;
  world.tick();
  require(gExecutorCalls == before + 1, "scheduled tick executes exactly once");
  require(be->successCount == 1, "successCount captured from callback");
  require(be->lastExecution == world.gameTime(), "lastExecution updated");
  require(be->lastOutput && be->lastOutput->asStringView() == "test.ok",
          "tracked lastOutput captured");
  require(Blocks::COMMAND_BLOCK.getAnalogOutputSignal(world, pos,
                                                      world.getBlock(pos),
                                                      Direction::Up) == 1,
          "comparator output == successCount");

  // 同一 tick 再次 tick 不会重复执行（lastExecution 守卫）。
  be->conditionMet = true;
  Blocks::COMMAND_BLOCK.tick(world, pos, world.getBlock(pos), world.random);
  require(gExecutorCalls == before + 1, "same-tick guard blocks rerun");
}

// ---------------------------------------------------------------------------
// 3. 链式传播：无条件链总是执行；条件链取决于前一方块 successCount > 0。
// ---------------------------------------------------------------------------
void testChainPropagation() {
  World world;
  command::Dispatcher dispatcher = makeDispatcher();
  gDispatcher = &dispatcher;
  gExecutorCalls = 0;
  world.commandBlockExecutor = &testExecutor;
  world.loadChunk(0, 0);

  const Pos p0{0, 70, 0};
  const Pos p1{1, 70, 0};
  const Pos p2{2, 70, 0};
  world.setBlock(p0, Blocks::COMMAND_BLOCK.defaultState().with("facing", "east"),
                 3);
  world.setBlock(p1,
                 Blocks::CHAIN_COMMAND_BLOCK.defaultState().with("facing", "east"),
                 3);
  world.setBlock(p2,
                 Blocks::CHAIN_COMMAND_BLOCK.defaultState()
                     .with("facing", "east")
                     .with("conditional", "true"),
                 3);
  auto b0 = commandBlockEntityAt(world, p0);
  auto b1 = commandBlockEntityAt(world, p1);
  auto b2 = commandBlockEntityAt(world, p2);
  require(b0 && b1 && b2, "chain entities ensured");
  require(b1->mode(world, p1) == CommandBlockMode::Sequence, "chain mode");
  b0->command = b1->command = b2->command = "testcmd";
  b0->conditionMet = true;
  b1->powered = true;
  b2->powered = true;
  b1->conditionMet = true;
  b2->conditionMet = true;
  b2->successCount = 0;
  world.setGameTime(10);

  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 1, "impulse executes");
  require(b1->successCount == 1, "unconditional chain executes");
  require(b2->conditionMet, "conditional chain sees previous success");
  require(b2->successCount == 1, "conditional chain executes");

  // 前一方块失败（successCount == 0）时条件链不执行并清零。
  world.setGameTime(11);
  b0->successCount = 0;
  b1->command = "failcmd";
  b1->successCount = 0;
  b2->successCount = 7;
  const int before = gExecutorCalls;
  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 1, "source still succeeds");
  require(b1->successCount == 0, "failing unconditional chain runs");
  require(!b2->conditionMet, "conditional chain condition false");
  require(b2->successCount == 0, "conditional chain cleared/not executed");
  require(gExecutorCalls == before + 2, "conditional chain not executed");
}

// ---------------------------------------------------------------------------
// 4. 循环命令方块：automatic=true 时无红石也逐 tick 重排并执行。
// ---------------------------------------------------------------------------
void testRepeatingAutomatic() {
  World world;
  command::Dispatcher dispatcher = makeDispatcher();
  gDispatcher = &dispatcher;
  gExecutorCalls = 0;
  world.commandBlockExecutor = &testExecutor;
  world.loadChunk(0, 0);
  world.setGameTime(100);

  const Pos pos{6, 70, 6};
  world.setBlock(pos, Blocks::REPEATING_COMMAND_BLOCK.defaultState(), 3);
  auto be = commandBlockEntityAt(world, pos);
  require(be != nullptr, "repeating entity ensured");
  require(be->automatic, "repeating block defaults automatic");
  require(be->mode(world, pos) == CommandBlockMode::Auto, "repeating mode Auto");
  be->command = "testcmd";
  be->lastExecution = -1;
  const int before = gExecutorCalls;
  for (int i = 0; i < 3; ++i)
    world.tick();
  require(gExecutorCalls == before + 3, "repeating executes every tick");
  require(be->successCount == 1, "repeating successCount");
  require(world.hasScheduledTick(pos, world.getBlock(pos).block()) ||
              !world.scheduledTicks().empty(),
          "repeating re-schedules itself");

  // 非 automatic（被数据包关闭）且未通电时不再重排。
  be->automatic = false;
  while (world.hasScheduledTick(pos, world.getBlock(pos).block()))
    world.tick();
  world.setGameTime(world.gameTime() + 5);
  const int callsBeforeIdle = gExecutorCalls;
  world.tick();
  world.tick();
  require(gExecutorCalls == callsBeforeIdle, "inactive repeating stops");
}

// ---------------------------------------------------------------------------
// 5. 数据包线格式 + Session 处理器。
// ---------------------------------------------------------------------------
void testPacketWire() {
  ServerboundSetCommandBlockPacket packet;
  packet.pos = Pos{-12, 70, 33};
  packet.command = "say hello world";
  packet.mode = CommandBlockMode::Sequence;
  packet.trackOutput = true;
  packet.conditional = true;
  packet.automatic = false;

  Writer out;
  writeServerboundSetCommandBlockPacket(out, packet);
  Reader in(out.data);
  const auto decoded = readServerboundSetCommandBlockPacket(in);
  require(decoded.pos == packet.pos, "packet pos");
  require(decoded.command == packet.command, "packet command");
  require(decoded.mode == CommandBlockMode::Sequence, "packet mode");
  require(decoded.trackOutput && decoded.conditional && !decoded.automatic,
          "packet flags");
  require(in.empty(), "packet fully consumed");

  // 三种 mode 的数值与 CommandBlockEntity.Mode 一致。
  require(static_cast<int>(CommandBlockMode::Sequence) == 0 &&
              static_cast<int>(CommandBlockMode::Auto) == 1 &&
              static_cast<int>(CommandBlockMode::Redstone) == 2,
          "mode ordinals match Java");

  // 非法 mode 必须在解码阶段拒绝。
  Writer bad;
  bad.position(Pos{0, 0, 0});
  bad.string("");
  bad.varInt(3);
  bad.u8(0);
  Reader badIn(bad.data);
  bool threw = false;
  try {
    (void)readServerboundSetCommandBlockPacket(badIn);
  } catch (const ProtocolError &) {
    threw = true;
  }
  require(threw, "invalid mode rejected");
}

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
  out.string("CommandTester");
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

void testSessionHandler(const ProtocolData &data) {
  World world;
  const Pos pos{4, 64, 5};
  world.loadChunk(0, 0);
  world.setBlock(pos,
                 Blocks::COMMAND_BLOCK.defaultState().with("facing", "east"),
                 3);
  auto be = commandBlockEntityAt(world, pos);
  require(be != nullptr, "session fixture entity");

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 5.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 9101;
  opts.spawnPlayerEntity = true;
  opts.viewDistance = 4;
  opts.commandPermissionLevel = 2;
  Session session(world, data, opts);
  joinPlayer(session, data);

  ServerboundSetCommandBlockPacket packet;
  packet.pos = pos;
  packet.command = "testcmd";
  packet.mode = CommandBlockMode::Auto;
  packet.trackOutput = false;
  packet.conditional = true;
  packet.automatic = true;
  Writer out;
  writeServerboundSetCommandBlockPacket(out, packet);
  session.receive(
      frame(data.packet("play", "serverbound", "set_command_block"), out.data));
  (void)drainPackets(session);

  const BlockState updated = world.getBlock(pos);
  require(updated.is(Blocks::REPEATING_COMMAND_BLOCK),
          "handler switches to repeating block");
  require(updated.getView("facing") == "east", "handler preserves facing");
  require(updated.getView("conditional") == "true", "handler sets conditional");
  auto updatedBe = commandBlockEntityAt(world, pos);
  require(updatedBe != nullptr, "handler keeps command block entity");
  require(updatedBe->command == "testcmd" && !updatedBe->trackOutput,
          "handler updates command/trackOutput");
  require(updatedBe->automatic, "handler updates automatic");
  require(!updatedBe->lastOutput, "handler clears lastOutput when untracked");
  require(updatedBe->mode(world, pos) == CommandBlockMode::Auto,
          "handler mode matches block type");

  // S3D-P0-5: 切换命令方块模式/conditional 时必须保留原活体 CommandBlockEntity
  //（powered 与 lastExecution 原样保留，且由 powered 触发 onModeSwitch 排刻）。
  {
    const Pos pos2{6, 64, 5};
    world.setBlock(pos2,
                   Blocks::COMMAND_BLOCK.defaultState().with("facing", "south"),
                   3);
    auto liveBe = commandBlockEntityAt(world, pos2);
    require(liveBe != nullptr, "live command block entity exists");
    liveBe->powered = true;
    liveBe->lastExecution = 777;
    liveBe->automatic = false;
    liveBe->command = "oldcmd";

    ServerboundSetCommandBlockPacket switchPkt;
    switchPkt.pos = pos2;
    switchPkt.command = "newcmd";
    switchPkt.mode = CommandBlockMode::Auto;
    switchPkt.trackOutput = true;
    switchPkt.conditional = false;
    switchPkt.automatic = false;
    Writer sw;
    writeServerboundSetCommandBlockPacket(sw, switchPkt);
    session.receive(frame(
        data.packet("play", "serverbound", "set_command_block"), sw.data));
    (void)drainPackets(session);

    require(world.getBlock(pos2).is(Blocks::REPEATING_COMMAND_BLOCK),
            "mode switch updates block variant to repeating");
    auto afterSwitch = commandBlockEntityAt(world, pos2);
    require(afterSwitch.get() == liveBe.get(),
            "mode switch preserves exact live CommandBlockEntity instance");
    require(!afterSwitch->removed, "reinstalled entity is not marked removed");
    require(afterSwitch->powered, "mode switch preserves powered=true");
    require(afterSwitch->lastExecution == 777,
            "mode switch preserves lastExecution");
    require(!afterSwitch->automatic, "packet sets automatic=false");
    require(world.hasScheduledTick(pos2,
                                   BlockRef(Blocks::REPEATING_COMMAND_BLOCK)),
            "powered command block switching to AUTO schedules repeating tick");

    // 切换 conditional 也保留原实例、powered 与 lastExecution。
    switchPkt.conditional = true;
    sw = {};
    writeServerboundSetCommandBlockPacket(sw, switchPkt);
    session.receive(frame(
        data.packet("play", "serverbound", "set_command_block"), sw.data));
    (void)drainPackets(session);
    require(world.getBlock(pos2).getView("conditional") == "true",
            "conditional toggled to true");
    auto afterCond = commandBlockEntityAt(world, pos2);
    require(afterCond.get() == liveBe.get() && afterCond->powered &&
                afterCond->lastExecution == 777,
            "conditional toggle preserves live entity, powered, and lastExecution");
  }

  // S5A-P1-23: translated feedback messages for success, disabled gamerule, and permission denied.
  {
    auto findChatKey = [&](const std::vector<CapturedPacket> &pkts,
                           std::string &outArg0) -> std::string {
      const int chatId = data.packet("play", "clientbound", "system_chat");
      for (const auto &p : pkts) {
        if (p.id != chatId)
          continue;
        std::size_t consumed = 0;
        const nbt::Tag root = nbt::readNetworkAny(p.payload, &consumed);
        if (!root.isCompound())
          continue;
        const nbt::Tag *tr = root.get("translate");
        if (!tr || !tr->isString())
          continue;
        outArg0.clear();
        if (const nbt::Tag *with = root.get("with");
            with && with->isList() && !with->asList().empty() &&
            with->asList()[0].isString()) {
          outArg0 = with->asList()[0].asString();
        }
        return tr->asString();
      }
      return {};
    };

    // 1. Enabled command blocks -> advMode.setCommand.success with command arg.
    world.rules.commandBlocksWork = true;
    ServerboundSetCommandBlockPacket okPkt;
    okPkt.pos = pos;
    okPkt.command = "say hello";
    okPkt.mode = CommandBlockMode::Redstone;
    okPkt.trackOutput = true;
    Writer w;
    writeServerboundSetCommandBlockPacket(w, okPkt);
    session.receive(
        frame(data.packet("play", "serverbound", "set_command_block"), w.data));
    std::string arg0;
    require(findChatKey(drainPackets(session), arg0) ==
                    "advMode.setCommand.success" &&
                arg0 == "say hello",
            "S5A-P1-23: sends advMode.setCommand.success with command argument");

    // 2. Disabled command_blocks_work -> advMode.setCommand.disabled with command arg.
    world.rules.commandBlocksWork = false;
    okPkt.command = "say disabled";
    w = {};
    writeServerboundSetCommandBlockPacket(w, okPkt);
    session.receive(
        frame(data.packet("play", "serverbound", "set_command_block"), w.data));
    require(findChatKey(drainPackets(session), arg0) ==
                    "advMode.setCommand.disabled" &&
                arg0 == "say disabled",
            "S5A-P1-23: sends advMode.setCommand.disabled when command blocks disabled");
    world.rules.commandBlocksWork = true;

    // 3. Non-OP player -> advMode.notAllowed and command remains unchanged.
    session.setCommandPermissionLevel(0);
    (void)drainPackets(session);
    okPkt.command = "say unauthorized";
    w = {};
    writeServerboundSetCommandBlockPacket(w, okPkt);
    session.receive(
        frame(data.packet("play", "serverbound", "set_command_block"), w.data));
    require(findChatKey(drainPackets(session), arg0) == "advMode.notAllowed",
            "S5A-P1-23: sends advMode.notAllowed when lacking gamemaster permission");
    require(commandBlockEntityAt(world, pos)->command == "say disabled",
            "S5A-P1-23: unauthorized packet must not mutate command block");
  }
}

// S3D-P1-19: 命令方块 SuccessCount 统计成功回调次数而非命令原始 int 返回值。
void testCommandBlockResultCallbackSuccessCount() {
  World world;
  world.loadChunk(0, 0);
  WorldClocks clocks;
  command::Dispatcher dispatcher;
  command::registerVanillaCommands(dispatcher);

  struct CallbackBinding {
    command::Dispatcher *dispatcher = nullptr;
    WorldClocks *clocks = nullptr;
  };
  static CallbackBinding sBinding;
  sBinding = {&dispatcher, &clocks};

  world.commandBlockExecutor = [](World &w, Vec3 position, float yaw,
                                  std::string_view line, int permissionLevel,
                                  CommandBlockExecution &out) -> bool {
    command::Source source;
    source.permissionLevel = permissionLevel;
    source.name = "@";
    source.world = &w;
    source.position = position;
    source.yaw = yaw;
    int successfulCallbacks = 0;
    bool callbackInvoked = false;
    source.resultCallback = [&successfulCallbacks,
                             &callbackInvoked](bool success, int) {
      callbackInvoked = true;
      if (success)
        ++successfulCallbacks;
    };
    command::Context context;
    context.world = &w;
    context.worldClocks = sBinding.clocks;
    const std::string_view body =
        !line.empty() && line.front() == '/' ? line.substr(1) : line;
    const int result = sBinding.dispatcher->run(body, source, context);
    if (!callbackInvoked && result < 0)
      return false;
    out.successCount = successfulCallbacks;
    for (const auto &message : source.messages) {
      out.lastOutput = message.key;
      out.hasLastOutput = true;
    }
    return true;
  };

  const Pos p0{0, 70, 0};
  const Pos p1{1, 70, 0};
  world.setBlock(p0, Blocks::COMMAND_BLOCK.defaultState().with("facing", "east"),
                 3);
  world.setBlock(p1,
                 Blocks::CHAIN_COMMAND_BLOCK.defaultState()
                     .with("facing", "east")
                     .with("conditional", "true"),
                 3);
  auto b0 = commandBlockEntityAt(world, p0);
  auto b1 = commandBlockEntityAt(world, p1);
  require(b0 && b1, "p1-19 command blocks created");
  b0->command = "time query time";
  b0->conditionMet = true;
  b1->command = "time query time";
  b1->automatic = true;

  // tick=6000 时 `time query time` 原始返回 6000，SuccessCount 必须是 1。
  WorldClockState clockState;
  clockState.totalTicks = 6000;
  clocks.setClock(BuiltinWorldClock::Overworld, clockState);
  world.setGameTime(10);
  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 1,
          "time query time at tick 6000 sets SuccessCount=1 (not 6000)");
  require(b1->conditionMet && b1->successCount == 1,
          "conditional chain succeeds after tick 6000 query");

  // tick=0 时 `time query time` 原始返回 0，SuccessCount 仍必须是 1（不阻塞条件链）。
  clockState.totalTicks = 0;
  clocks.setClock(BuiltinWorldClock::Overworld, clockState);
  b0->successCount = 0;
  b1->successCount = 0;
  world.setGameTime(11);
  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 1,
          "time query time at tick 0 still sets SuccessCount=1");
  require(b1->conditionMet && b1->successCount == 1,
          "conditional chain still runs after tick 0 query");

  // 命令显式失败时 SuccessCount=0，阻塞后续条件链。
  b0->command = "time of minecraft:the_end query minecraft:day";
  b1->successCount = 5;
  world.setGameTime(12);
  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 0,
          "failing time query sets SuccessCount=0");
  require(!b1->conditionMet && b1->successCount == 0,
          "conditional chain blocked after failing command");

  // 缺失 worldClocks 的错误路径也必须标记失败（SuccessCount=0）。
  sBinding.clocks = nullptr;
  b0->command = "time query time";
  world.setGameTime(13);
  Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
  require(b0->successCount == 0,
          "time query without worldClocks reports failure (SuccessCount=0)");
}

void testCommandBlockP1Fixes() {
  // S3D-P1-39: command_blocks_work=false 时不中断链式遍历，清理下游成功计数并记录 lastExecution；
  // 同刻去重仍返回 false 并中止链；"Searge" 仍按原版返回 1。
  {
    World world;
    command::Dispatcher dispatcher = makeDispatcher();
    gDispatcher = &dispatcher;
    gExecutorCalls = 0;
    world.commandBlockExecutor = &testExecutor;
    world.loadChunk(0, 0);

    const Pos p0{0, 70, 0};
    const Pos p1{1, 70, 0};
    const Pos p2{2, 70, 0};
    const Pos p3{3, 70, 0};
    world.setBlock(
        p0, Blocks::COMMAND_BLOCK.defaultState().with("facing", "east"), 3);
    world.setBlock(
        p1, Blocks::CHAIN_COMMAND_BLOCK.defaultState().with("facing", "east"),
        3);
    world.setBlock(p2,
                   Blocks::CHAIN_COMMAND_BLOCK.defaultState()
                       .with("facing", "east")
                       .with("conditional", "true"),
                   3);
    world.setBlock(
        p3, Blocks::CHAIN_COMMAND_BLOCK.defaultState().with("facing", "east"),
        3);

    auto b0 = commandBlockEntityAt(world, p0);
    auto b1 = commandBlockEntityAt(world, p1);
    auto b2 = commandBlockEntityAt(world, p2);
    auto b3 = commandBlockEntityAt(world, p3);
    require(b0 && b1 && b2 && b3, "p1-39 chain entities ensured");
    b0->command = "testcmd";
    b0->conditionMet = true;
    b0->successCount = 3;
    b1->command = "testcmd";
    b1->automatic = true;
    b1->successCount = 5;
    b2->command = "testcmd";
    b2->automatic = true;
    b2->successCount = 9;
    b3->command = "Searge";
    b3->automatic = true;
    b3->successCount = 0;

    WorldGameRules rules;
    rules.commandBlocksWork = false;
    world.applyGameRules(rules);
    world.setGameTime(50);

    const int beforeCalls = gExecutorCalls;
    Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
    require(gExecutorCalls == beforeCalls,
            "disabled command_blocks_work suppresses normal command dispatch");
    require(b0->successCount == 0 && b0->lastExecution == 50,
            "impulse clears successCount and records lastExecution when disabled");
    require(b1->successCount == 0 && b1->lastExecution == 50,
            "unconditional chain continues traversal and clears successCount");
    require(!b2->conditionMet && b2->successCount == 0,
            "conditional chain observes cleared predecessor and clears successCount");
    require(b3->successCount == 1 && b3->lastOutput &&
                b3->lastOutput->asStringView() == "#itzlipofutzli",
            "Searge literal still succeeds along chain even when disabled");

    // 同刻去重仍返回 false 并中止链式遍历（b1 已在 tick 50 执行过，不再到达 b3）。
    b0->lastExecution = 49;
    b3->successCount = 7;
    b3->command = "testcmd";
    Blocks::COMMAND_BLOCK.tick(world, p0, world.getBlock(p0), world.random);
    require(b3->successCount == 7,
            "same-tick deduplication returns false and stops chain traversal");
  }

  // S3D-P1-40: CommandBlock.getAnalogOutputSignal 返回未截断的原始 successCount。
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 70, 4};
    world.setBlock(pos, Blocks::COMMAND_BLOCK.defaultState(), 3);
    auto be = commandBlockEntityAt(world, pos);
    require(be != nullptr, "p1-40 command block created");
    be->successCount = 42;
    require(Blocks::COMMAND_BLOCK.getAnalogOutputSignal(
                world, pos, world.getBlock(pos), Direction::Up) == 42,
            "command block analog output is unclamped (42, not 15)");
    be->successCount = 250;
    require(Blocks::COMMAND_BLOCK.getAnalogOutputSignal(
                world, pos, world.getBlock(pos), Direction::North) == 250,
            "command block analog output preserves large successCount (250)");
  }
}

void testSkeletonRemoval() {
  require(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::CommandBlock),
          "command block no longer skeleton");
  const auto &desc = blockEntityTypeDesc(BlockEntityType::CommandBlock);
  require(desc.create != nullptr && desc.saveAdditional != nullptr &&
              desc.loadAdditional != nullptr,
          "storage descriptor callbacks installed");
  require(!desc.clientSynced(), "CommandBlockEntity has no getUpdateTag");
  require(desc.buildUpdateTag == nullptr,
          "CommandBlockEntity keeps buildUpdateTag null");
  require(Blocks::COMMAND_BLOCK.behaviours().tick != nullptr &&
              Blocks::REPEATING_COMMAND_BLOCK.behaviours().tick != nullptr &&
              Blocks::CHAIN_COMMAND_BLOCK.behaviours().tick != nullptr,
          "all three command blocks bind tick");
  require(Blocks::COMMAND_BLOCK.behaviours().neighborChanged != nullptr,
          "command block binds neighborChanged");
}

} // namespace

int main(int argc, char **argv) {
  testNbtRoundTrip();
  testImpulseRisingEdge();
  testChainPropagation();
  testRepeatingAutomatic();
  testCommandBlockP1Fixes();
  testCommandBlockResultCallbackSuccessCount();
  testPacketWire();
  testSkeletonRemoval();
  if (argc >= 2) {
    const ProtocolData data{std::filesystem::path(argv[1])};
    testSessionHandler(data);
  }
  std::cout << "block_entities_command_block_tests passed!\n";
  return 0;
}
