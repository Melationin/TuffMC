#include "network/inbound.hpp"
#include "tuff/network/command_block_packet.hpp"

#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff::net {

ServerboundSetCommandBlockPacket
readServerboundSetCommandBlockPacket(Reader &in) {
  ServerboundSetCommandBlockPacket packet;
  packet.pos = in.position();
  packet.command = in.string(32767 * 3);
  const int mode = in.varInt();
  if (mode < 0 || mode > 2)
    throw ProtocolError("invalid command block mode");
  packet.mode = static_cast<CommandBlockMode>(mode);
  const std::uint8_t flags = in.u8();
  packet.trackOutput = (flags & 0x01) != 0;
  packet.conditional = (flags & 0x02) != 0;
  packet.automatic = (flags & 0x04) != 0;
  if (!in.empty())
    throw ProtocolError("invalid set_command_block");
  return packet;
}

void writeServerboundSetCommandBlockPacket(
    Writer &out, const ServerboundSetCommandBlockPacket &packet) {
  out.position(packet.pos);
  out.string(packet.command);
  out.varInt(static_cast<int>(packet.mode));
  std::uint8_t flags = 0;
  if (packet.trackOutput)
    flags |= 0x01;
  if (packet.conditional)
    flags |= 0x02;
  if (packet.automatic)
    flags |= 0x04;
  out.u8(flags);
}

void Session::handleSetCommandBlockPacket(const InboundPacket &in) {
  // ServerGamePacketListenerImpl.handleSetCommandBlock (607-663).
  const auto &packet = in.get<ServerboundSetCommandBlockPacket>();
  if (!canUseGameMasterBlocks()) {
    sendCommandMessage(command::Message{"advMode.notAllowed", {}});
    return;
  }
  if (!world_ || !world_->isLoaded(packet.pos))
    return;
  auto be = commandBlockEntityAt(*world_, packet.pos);
  if (!be)
    return;
  const BlockState current = world_->getBlock(packet.pos);
  if (!current.is(Blocks::COMMAND_BLOCK) &&
      !current.is(Blocks::REPEATING_COMMAND_BLOCK) &&
      !current.is(Blocks::CHAIN_COMMAND_BLOCK))
    return;

  const CommandBlockMode oldMode = be->mode(*world_, packet.pos);
  const Direction facing = directionOf(current);
  const Block &base = packet.mode == CommandBlockMode::Sequence
                          ? Blocks::CHAIN_COMMAND_BLOCK
                          : (packet.mode == CommandBlockMode::Auto
                                 ? Blocks::REPEATING_COMMAND_BLOCK
                                 : Blocks::COMMAND_BLOCK);
  // 对应 baseBlockState.setValue(FACING, direction).setValue(CONDITIONAL, ...)。
  const BlockState next =
      base.defaultState()
          .with("facing", directionName(facing))
          .with(PropertyKind::Conditional,
                static_cast<std::uint8_t>(packet.conditional ? 1 : 0));
  // 对应 ServerGamePacketListenerImpl.handleSetCommandBlock (623-653)：
  // 切换方块变体或 conditional 时保留原活体 CommandBlockEntity，避免丢失
  // powered / lastExecution 等运行状态。
  std::shared_ptr<CommandBlockEntity> original = be;
  if (!(next == current)) {
    world_->setBlock(packet.pos, next, 2);
    original->pos = packet.pos;
    original->cachedState = next;
    original->removed = false;
    world_->setBlockEntity(original);
  }

  // BaseCommandBlock.setCommand：命令文本与成功计数一起更新。
  original->command = packet.command;
  original->successCount = 0;
  original->trackOutput = packet.trackOutput;
  if (!packet.trackOutput)
    original->lastOutput.reset();
  original->setAutomatic(*world_, packet.pos, packet.automatic);
  if (oldMode != packet.mode) {
    original->onModeSwitch(*world_, packet.pos);
  }
  storageSetChanged(*world_, packet.pos, BlockEntityType::CommandBlock);
  if (world_->rules.commandBlocksWork)
    sendBlockUpdate(packet.pos);
  if (!packet.command.empty()) {
    const char *key = world_->rules.commandBlocksWork
                          ? "advMode.setCommand.success"
                          : "advMode.setCommand.disabled";
    sendCommandMessage(command::Message{key, {packet.command}});
  }
}

} // namespace tuff::net
