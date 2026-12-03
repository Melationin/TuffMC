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

void Session::handleSetCommandBlockPacket(Reader &in) {
  const ServerboundSetCommandBlockPacket packet =
      readServerboundSetCommandBlockPacket(in);
  // ServerGamePacketListenerImpl.handleSetCommandBlock: canUseGameMasterBlocks().
  if (options_.commandPermissionLevel < 2)
    return;
  if (!world_ || phase_ != Phase::Play || !world_->isLoaded(packet.pos))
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
  if (!(next == current)) {
    world_->setBlock(packet.pos, next, 2);
    // Level.setBlock 可能重建方块实体；重新取一次，保证写入的是当前实例。
    auto refreshed = commandBlockEntityAt(*world_, packet.pos);
    if (refreshed) {
      refreshed->cachedState = next;
      be = refreshed;
    }
  }

  // BaseCommandBlock.setCommand：命令文本与成功计数一起更新。
  be->command = packet.command;
  be->successCount = 0;
  be->trackOutput = packet.trackOutput;
  if (!packet.trackOutput)
    be->lastOutput.reset();
  be->setAutomatic(*world_, packet.pos, packet.automatic);
  // CommandBlockEntity.onModeSwitch：切到 AUTO 且已通电/自动时补排 1 刻。
  if (oldMode != packet.mode && be->mode(*world_, packet.pos) ==
                                     CommandBlockMode::Auto &&
      (be->powered || be->automatic)) {
    be->markConditionMet(*world_, packet.pos);
    world_->scheduleTick(packet.pos, BlockRef(world_->getBlock(packet.pos).block()),
                         1);
  }
  storageSetChanged(*world_, packet.pos, BlockEntityType::CommandBlock);
}

} // namespace tuff::net
