#include "tuff/network/jigsaw_packet.hpp"

#include "tuff/network/session.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>

namespace tuff::net {

ServerboundSetJigsawBlockPacket
readServerboundSetJigsawBlockPacket(Reader &in) {
  ServerboundSetJigsawBlockPacket packet;
  packet.pos = in.position();
  packet.name = in.string();
  packet.target = in.string();
  packet.pool = in.string();
  packet.finalState = in.string();
  // `JigsawBlockEntity.JointType.CODEC.byName(readUtf(), ALIGNED)`：未知值不是错误，
  // 而是回退到 ALIGNED（与原版 StreamCodec 一致）。
  packet.joint = jigsawJointTypeFromName(in.string(),
                                          JigsawJointType::Aligned);
  packet.selectionPriority = in.varInt();
  packet.placementPriority = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid set_jigsaw_block");
  return packet;
}

void writeServerboundSetJigsawBlockPacket(
    Writer &out, const ServerboundSetJigsawBlockPacket &packet) {
  out.position(packet.pos);
  out.string(packet.name);
  out.string(packet.target);
  out.string(packet.pool);
  out.string(packet.finalState);
  out.string(jigsawJointTypeName(packet.joint));
  out.varInt(packet.selectionPriority);
  out.varInt(packet.placementPriority);
}

ServerboundJigsawGeneratePacket
readServerboundJigsawGeneratePacket(Reader &in) {
  ServerboundJigsawGeneratePacket packet;
  packet.pos = in.position();
  packet.levels = in.varInt();
  packet.keepJigsaws = in.bool_();
  if (!in.empty())
    throw ProtocolError("invalid jigsaw_generate");
  return packet;
}

void writeServerboundJigsawGeneratePacket(
    Writer &out, const ServerboundJigsawGeneratePacket &packet) {
  out.position(packet.pos);
  out.varInt(packet.levels);
  out.bool_(packet.keepJigsaws);
}

void Session::handleSetJigsawBlockPacket(Reader &in) {
  const ServerboundSetJigsawBlockPacket packet =
      readServerboundSetJigsawBlockPacket(in);
  // ServerGamePacketListenerImpl.handleSetJigsawBlock: canUseGameMasterBlocks().
  if (options_.commandPermissionLevel < 2)
    return;
  if (!world_ || phase_ != Phase::Play || !world_->isLoaded(packet.pos))
    return;
  auto be = jigsawEntityAt(*world_, packet.pos);
  if (!be)
    return;

  be->name = packet.name;
  be->target = packet.target;
  be->pool = packet.pool;
  be->finalState = packet.finalState;
  be->joint = packet.joint;
  be->placementPriority = packet.placementPriority;
  be->selectionPriority = packet.selectionPriority;

  // jigsaw.setChanged() + level.sendBlockUpdated(pos, state, state, 3)。
  storageSetChanged(*world_, packet.pos, BlockEntityType::Jigsaw);
  world_->notifyBlockEntityUpdate(packet.pos);
}

void Session::handleJigsawGeneratePacket(Reader &in) {
  const ServerboundJigsawGeneratePacket packet =
      readServerboundJigsawGeneratePacket(in);
  // ServerGamePacketListenerImpl.handleJigsawGenerate: canUseGameMasterBlocks().
  if (options_.commandPermissionLevel < 2)
    return;
  if (!world_ || phase_ != Phase::Play || !world_->isLoaded(packet.pos))
    return;
  auto be = jigsawEntityAt(*world_, packet.pos);
  if (!be)
    return;
  // 26.1 Java 直接把 packet.levels() 透传；这里按任务口径限制到 [0, 20]，
  // 避免异常 levels 值在生成期展开出无界递归（负值/零由 generate 返回 false）。
  const int levels = std::clamp(packet.levels, 0, 20);
  (void)be->generate(*world_, packet.pos, levels, packet.keepJigsaws);
}

} // namespace tuff::net
