#include "network/inbound.hpp"
#include "tuff/network/structure_block_packet.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif

#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cstdint>

namespace tuff::net {

namespace {

std::int8_t readI8(Reader &in) {
  return static_cast<std::int8_t>(in.u8());
}

std::size_t utf8CodePointCount(std::string_view text) noexcept {
  std::size_t count = 0;
  for (unsigned char c : text)
    if ((c & 0xC0) != 0x80)
      ++count;
  return count;
}

std::string_view structureModeStateName(StructureMode mode) noexcept {
  switch (mode) {
  case StructureMode::Save:
    return "save";
  case StructureMode::Load:
    return "load";
  case StructureMode::Corner:
    return "corner";
  case StructureMode::Data:
    return "data";
  }
  return "data";
}

// Matches 26.1 Identifier.tryParse used by StructureBlockEntity.setStructureName
// (StructureBlockEntity.java:171-173): returns normalized "ns:path" or nullopt.
std::optional<std::string> tryParseStructureIdentifier(std::string_view raw) {
  if (raw.empty())
    return std::nullopt;
  std::string_view ns = "minecraft";
  std::string_view path = raw;
  const std::size_t colon = raw.find(':');
  if (colon != std::string_view::npos) {
    if (colon > 0)
      ns = raw.substr(0, colon);
    path = raw.substr(colon + 1);
  }
  if (path.empty())
    return std::nullopt;
  if (ns == "..")
    return std::nullopt;
  for (unsigned char c : ns) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '.' || c == '-';
    if (!ok)
      return std::nullopt;
  }
  for (unsigned char c : path) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '/' || c == '.' || c == '_' || c == '-';
    if (!ok)
      return std::nullopt;
  }
  std::string out;
  out.reserve(ns.size() + 1 + path.size());
  out.append(ns);
  out.push_back(':');
  out.append(path);
  return out;
}

} // namespace

ServerboundSetStructureBlockPacket readStructureBlockFields(Reader &in) {
  ServerboundSetStructureBlockPacket packet;
  packet.pos = in.position();
  const int updateType = in.varInt();
  if (updateType < 0 || updateType > 3)
    throw ProtocolError("invalid structure block update type");
  packet.updateType = static_cast<StructureUpdateType>(updateType);
  const int mode = in.varInt();
  if (mode < 0 || mode > 3)
    throw ProtocolError("invalid structure block mode");
  packet.mode = static_cast<StructureMode>(mode);
  packet.name = in.string();
  packet.offset = {readI8(in), readI8(in), readI8(in)};
  packet.size = {readI8(in), readI8(in), readI8(in)};
  const int mirror = in.varInt();
  if (mirror < 0 || mirror > 2)
    throw ProtocolError("invalid structure block mirror");
  packet.mirror = static_cast<StructureMirror>(mirror);
  const int rotation = in.varInt();
  if (rotation < 0 || rotation > 3)
    throw ProtocolError("invalid structure block rotation");
  packet.rotation = static_cast<StructureRotation>(rotation);
  packet.data = in.string(128 * 3);
  // FriendlyByteBuf.readUtf(128)：上限是 128 个字符，不是字节。
  if (utf8CodePointCount(packet.data) > 128)
    throw ProtocolError("structure block data too long");
  packet.integrity = std::clamp(in.f32(), 0.0F, 1.0F);
  packet.seed = in.varLong();
  const std::uint8_t flags = in.u8();
  packet.ignoreEntities = (flags & 0x01) != 0;
  packet.showAir = (flags & 0x02) != 0;
  packet.showBoundingBox = (flags & 0x04) != 0;
  packet.strict = (flags & 0x08) != 0;
  if (!in.empty())
    throw ProtocolError("invalid set_structure_block");
  return packet;
}

static void applyStructureBounds(ServerboundSetStructureBlockPacket &packet) {
#ifdef TUFF_CARPET
  const int limit = carpet::structureBlockLimit;
#else
  constexpr int limit = 48;
#endif
  const auto &p = packet.offset;
  const auto &s = packet.size;
  packet.offset = {std::clamp(p.x, -limit, limit), std::clamp(p.y, -limit, limit),
                   std::clamp(p.z, -limit, limit)};
  packet.size = {std::clamp(s.x, 0, limit), std::clamp(s.y, 0, limit),
                 std::clamp(s.z, 0, limit)};
}

ServerboundSetStructureBlockPacket
readServerboundSetStructureBlockPacket(Reader &in) {
  auto packet = readStructureBlockFields(in);
  applyStructureBounds(packet);
  return packet;
}

void writeServerboundSetStructureBlockPacket(
    Writer &out, const ServerboundSetStructureBlockPacket &packet) {
#ifdef TUFF_CARPET
  const int axisLimit = carpet::structureBlockLimit;
#else
  constexpr int axisLimit = 48;
#endif
  out.position(packet.pos);
  out.varInt(static_cast<int>(packet.updateType));
  out.varInt(static_cast<int>(packet.mode));
  out.string(packet.name);
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.offset.x, -axisLimit, axisLimit))));
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.offset.y, -axisLimit, axisLimit))));
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.offset.z, -axisLimit, axisLimit))));
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.size.x, 0, axisLimit))));
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.size.y, 0, axisLimit))));
  out.u8(static_cast<std::uint8_t>(
      static_cast<std::int8_t>(std::clamp(packet.size.z, 0, axisLimit))));
  out.varInt(static_cast<int>(packet.mirror));
  out.varInt(static_cast<int>(packet.rotation));
  out.string(packet.data);
  out.f32(packet.integrity);
  out.varLong(packet.seed);
  std::uint8_t flags = 0;
  if (packet.ignoreEntities)
    flags |= 0x01;
  if (packet.showAir)
    flags |= 0x02;
  if (packet.showBoundingBox)
    flags |= 0x04;
  if (packet.strict)
    flags |= 0x08;
  out.u8(flags);
}

void Session::handleSetStructureBlockPacket(const InboundPacket &in) {
  // ServerGamePacketListenerImpl.handleSetStructureBlock: canUseGameMasterBlocks().
  if (!canUseGameMasterBlocks())
    return;
  auto packet = in.get<ServerboundSetStructureBlockPacket>();
  applyStructureBounds(packet);
  if (!world_ || !world_->isLoaded(packet.pos))
    return;
  auto be = structureBlockEntityAt(*world_, packet.pos);
  if (!be)
    return;
  const BlockState current = world_->getBlock(packet.pos);
  if (!current.is(Blocks::STRUCTURE_BLOCK))
    return;

  // StructureBlockEntity.setMode：同步方块状态的 mode 属性。
  const BlockState next =
      current.with("mode", structureModeStateName(packet.mode));
  if (!(next == current)) {
    world_->setBlock(packet.pos, next, 2);
    // Level.setBlock 可能重建方块实体；重新取一次。
    auto refreshed = structureBlockEntityAt(*world_, packet.pos);
    if (!refreshed)
      return;
    be = refreshed;
  }
  be->cachedState = next;

  be->mode = packet.mode;
  const std::optional<std::string> parsedName =
      tryParseStructureIdentifier(packet.name);
  be->structureName = parsedName.value_or(std::string{});
  be->structurePos = packet.offset;
  be->structureSize = packet.size;
  be->mirror = packet.mirror;
  be->rotation = packet.rotation;
  be->metadata = packet.data;
  be->ignoreEntities = packet.ignoreEntities;
  be->strict = packet.strict;
  be->showAir = packet.showAir;
  be->showBoundingBox = packet.showBoundingBox;
  be->integrity = packet.integrity;
  be->seed = packet.seed;

  // Matches 26.1 ServerGamePacketListenerImpl.handleSetStructureBlock (840-865).
  if (!be->structureName.empty()) {
    const std::string &actualStructureName = be->structureName;
    switch (packet.updateType) {
    case StructureUpdateType::SaveArea:
      if (be->saveStructure(*world_, packet.pos)) {
        sendCommandMessage(command::Message{"structure_block.save_success",
                                            {actualStructureName}});
      } else {
        sendCommandMessage(command::Message{"structure_block.save_failure",
                                            {actualStructureName}});
      }
      break;
    case StructureUpdateType::LoadArea: {
      StructureLoadOptions probeOpts;
      probeOpts.name = actualStructureName;
      probeOpts.placeBlocks = false;
      const bool loadable = be->mode == StructureMode::Load &&
                            loadWorldStructureTemplate(*world_, probeOpts);
      if (!loadable) {
        sendCommandMessage(command::Message{"structure_block.load_not_found",
                                            {actualStructureName}});
      } else if (be->placeStructureIfSameSize(*world_, packet.pos)) {
        sendCommandMessage(command::Message{"structure_block.load_success",
                                            {actualStructureName}});
      } else {
        sendCommandMessage(command::Message{"structure_block.load_prepare",
                                            {actualStructureName}});
      }
      break;
    }
    case StructureUpdateType::ScanArea:
      if (be->detectSize(*world_, packet.pos)) {
        sendCommandMessage(command::Message{"structure_block.size_success",
                                            {actualStructureName}});
      } else {
        sendCommandMessage(
            command::Message{"structure_block.size_failure", {}});
      }
      break;
    case StructureUpdateType::UpdateData:
      break;
    }
  } else {
    sendCommandMessage(command::Message{
        "structure_block.invalid_structure_name", {packet.name}});
  }

  storageSetChanged(*world_, packet.pos, BlockEntityType::StructureBlock);
  world_->notifyBlockEntityUpdate(packet.pos);
}

} // namespace tuff::net
