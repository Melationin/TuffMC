#include "network/inbound.hpp"
#include "network/container_menu/menu_internal.hpp"
#include "tuff/network/command_block_packet.hpp"
#include "tuff/network/jigsaw_packet.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/structure_block_packet.hpp"
#include "tuff/network/test_block_packets.hpp"

namespace tuff::net {
namespace {
using namespace inbound;

Bytes copyBytes(Reader &in, std::size_t count) {
  auto bytes = in.raw(count);
  return {bytes.begin(), bytes.end()};
}

MenuClick readClick(Reader &in) {
  MenuClick click;
  click.cid = in.varInt();
  click.clientStateId = in.varInt();
  click.slotNum = in.i16();
  click.buttonNum = static_cast<std::int8_t>(in.u8());
  click.input = in.varInt();
  const int size = in.varInt();
  if (size < 0 || size > 128)
    throw ProtocolError("invalid container_click slot count");
  click.changedSlots.reserve(size);
  for (int i = 0; i < size; ++i) {
    const int slot = in.i16();
    click.changedSlots.emplace_back(slot, readHashedStack(in));
  }
  click.clientCarried = readHashedStack(in);
  return click;
}

Book readBook(Reader &in) {
  Book book{in.varInt(), {}, {}};
  const int pages = in.varInt();
  if (pages < 0 || pages > static_cast<int>(kBookEditMaxPages))
    throw ProtocolError("invalid edit_book page count");
  const auto text = [&](std::size_t limit) {
    auto value = in.string(limit);
    if (!bookEditTextFits(value, limit))
      throw ProtocolError("edit_book text too long");
    return value;
  };
  for (int i = 0; i < pages; ++i)
    book.pages.push_back(text(kBookEditMaxPageLength));
  if (in.bool_())
    book.title = text(kBookEditMaxTitleLength);
  return book;
}

std::string readChat(Reader &in, bool command) {
  auto message = in.string(command ? 32767 : 256);
  (void)in.i64(); // timestamp
  (void)in.i64(); // salt
  if (command) {
    const int signatures = in.varInt();
    if (signatures < 0 || signatures > 8)
      throw ProtocolError("invalid argument signatures");
    for (int i = 0; i < signatures; ++i) {
      (void)in.string(16);
      (void)in.raw(256);
    }
  } else if (in.bool_()) {
    (void)in.raw(256);
  }
  if (in.varInt() < 0)
    throw ProtocolError("invalid chat offset");
  (void)in.raw(3);
  (void)in.u8();
  return message;
}

std::any decodeFields(const ProtocolData &data, const InboundPacket &packet,
                      Reader &in) {
  const int id = packet.id;
  if (packet.phase == Phase::Handshake) {
    const int version = in.varInt();
    (void)in.string(255);
    (void)in.i16();
    return Handshake{version, in.varInt()};
  }
  if (packet.phase == Phase::Status) {
    if (id == 1)
      return in.i64();
    return {};
  }
  if (packet.phase == Phase::Login) {
    if (id == 0) {
      auto user = in.string(16);
      (void)in.raw(16);
      return user;
    }
    if (id == 1) {
      const auto array = [&] {
        const int len = in.varInt();
        if (len < 0 || len > 512)
          throw ProtocolError("invalid byte array length");
        return copyBytes(in, len);
      };
      return LoginKey{array(), array()};
    }
    return {};
  }
  auto name = packet.name;
  if (name == "client_information")
    return ClientInfo{in.string(16), static_cast<std::int8_t>(in.u8()),
                      in.varInt(),   in.bool_(),
                      in.u8(),       in.varInt(),
                      in.bool_(),    in.bool_(),
                      in.varInt()};
  if (name == "keep_alive" || name == "ping_request")
    return in.i64();
  if (name == "custom_payload") {
    // Only the channel and opaque body belong to protocol 775.
    return Payload{in.string(), copyBytes(in, in.remaining())};
  }
  if (name == "select_known_packs")
    return in.varInt();
  if (name == "finish_configuration")
    return {};
  if (packet.phase == Phase::Play) {
    if (name == "move_player_pos_rot" || name == "move_player_pos" ||
        name == "move_player_rot" || name == "move_player_status_only") {
      Move move;
      if (name == "move_player_pos_rot" || name == "move_player_pos")
        move.pos = {in.f64(), in.f64(), in.f64()};
      if (name == "move_player_pos_rot" || name == "move_player_rot") {
        move.yaw = in.f32();
        move.pitch = in.f32();
      }
      move.flags = in.u8();
      return move;
    }
    if (name == "move_vehicle")
      return Vehicle{
          {in.f64(), in.f64(), in.f64()}, in.f32(), in.f32(), in.bool_()};
    if (name == "player_input" || name == "player_abilities")
      return in.u8();
    if (name == "accept_teleportation" || name == "attack" ||
        name == "chat_ack" || name == "container_close" ||
        name == "client_command" || name == "change_game_mode" ||
        name == "select_trade" || name == "swing")
      return in.varInt();
    if (name == "set_carried_item")
      return int(in.i16());
    if (name == "chunk_batch_received")
      return in.f32();
    if (name == "player_command")
      return Command{in.varInt(), in.varInt(), in.varInt()};
    if (name == "player_action")
      return Action{in.varInt(), in.position(), in.u8(), in.varInt()};
    if (name == "use_item")
      return Use{in.varInt(), in.varInt(), in.f32(), in.f32()};
    if (name == "use_item_on")
      return UseOn{in.varInt(), in.position(), in.varInt(),
                   in.f32(),    in.f32(),      in.f32(),
                   in.bool_(),  in.bool_(),    in.varInt()};
    if (name == "interact")
      return Interact{in.varInt(), in.varInt(), readLpVector(in), in.bool_()};
    if (name == "pick_item_from_block") {
      Pos p = in.position();
      (void)in.bool_();
      return p;
    }
    if (name == "pick_item_from_entity")
      return PickEntity{in.varInt(), in.bool_()};
    if (name == "paddle_boat")
      return Paddle{in.bool_(), in.bool_()};
    if (name == "chat" || name == "chat_command_signed")
      return readChat(in, name != "chat");
    if (name == "chat_command" || name == "rename_item")
      return in.string();
    if (name == "command_suggestion")
      return Suggestion{in.varInt(), in.string(32500)};
    if (name == "set_creative_mode_slot") {
      CreativeSlot slot{in.i16(), in.varInt(), {}, {}};
      if (slot.count < 0 || slot.count > 99)
        throw ProtocolError("invalid stack count");
      if (slot.count > 0) {
        slot.name = data.registry.itemName(in.varInt());
        decodeComponentPatch(in, data.registry, true, slot.components,
                             slot.unsupported);
      }
      return slot;
    }
    if (name == "container_click")
      return readClick(in);
    if (name == "container_button_click")
      return Button{in.varInt(), in.varInt()};
    if (name == "container_slot_state_changed")
      return SlotState{in.varInt(), in.varInt(), in.bool_()};
    if (name == "bundle_item_selected")
      return Bundle{in.varInt(), in.varInt()};
    if (name == "set_beacon") {
      Beacon beacon;
      if (in.bool_())
        beacon.primary = in.varInt();
      if (in.bool_())
        beacon.secondary = in.varInt();
      return beacon;
    }
    if (name == "set_command_minecart")
      return MinecartCommand{in.varInt(), in.string(), in.bool_()};
    if (name == "teleport_to_entity") {
      EntityUuid words{};
      for (auto &word : words)
        word = in.i32();
      return words;
    }
    if (name == "sign_update") {
      Sign sign{in.position(), in.bool_(), {}};
      for (auto &line : sign.lines)
        line = in.string(384);
      return sign;
    }
    if (name == "edit_book")
      return readBook(in);
    if (name == "set_command_block")
      return readServerboundSetCommandBlockPacket(in);
    if (name == "set_structure_block")
      return readStructureBlockFields(in);
    if (name == "set_jigsaw_block")
      return readServerboundSetJigsawBlockPacket(in);
    if (name == "jigsaw_generate")
      return readServerboundJigsawGeneratePacket(in);
    if (name == "set_test_block")
      return readServerboundSetTestBlockPacket(in);
    if (name == "test_instance_block_action")
      return readServerboundTestInstanceBlockActionPacket(in);
    if (name == "place_recipe")
      return decodePlaceRecipe(in);
    if (name == "recipe_book_change_settings")
      return decodeRecipeBookChangeSettings(in);
    if (name == "recipe_book_seen_recipe")
      return decodeRecipeBookSeenRecipe(in);
    if (name == "seen_advancements")
      return decodeSeenAdvancements(in);
  }
  // Unsupported and ignored packets never carry their bytes to the world.
  (void)in.raw(in.remaining());
  return {};
}
} // namespace

void InboundStream::configure(Session::ReceiveSettings settings) {
  phase_ = settings.phase;
  threshold_ = settings.compressionThreshold;
  if (settings.enableEncryption) {
    cipher_.emplace(*settings.enableEncryption);
    if (buffered())
      cipher_->decryptInPlace(std::span(input_).subspan(offset_));
  }
}

void InboundStream::append(std::span<const std::uint8_t> bytes) {
  if (offset_) {
    input_.erase(input_.begin(), input_.begin() + offset_);
    offset_ = 0;
  }
  if (input_.size() + bytes.size() > 2 * maxFrameSize)
    throw ProtocolError("input backlog exceeded");
  auto start = input_.size();
  input_.insert(input_.end(), bytes.begin(), bytes.end());
  if (cipher_)
    cipher_->decryptInPlace(std::span(input_).subspan(start));
  packets_ = 0;
}

std::optional<InboundPacket> InboundStream::next(const ProtocolData &data) {
  std::optional<Bytes> owned;
  std::optional<std::span<const std::uint8_t>> body;
  if (threshold_ >= 0) {
    owned = popCompressedFrameView(input_, offset_, threshold_);
    if (owned)
      body = *owned;
  } else {
    body = popFrameView(input_, offset_);
  }
  if (!body)
    return {};
  if (++packets_ > 4096)
    throw ProtocolError("too many packets in one read");
  Reader in(*body);
  InboundPacket packet{phase_, in.varInt(), {}, body->size(), {}};
  if (phase_ == Phase::Configuration || phase_ == Phase::Play) {
    const auto &names =
        phase_ == Phase::Play ? data.playServerbound : data.configServerbound;
    if (packet.id >= 0 && static_cast<std::size_t>(packet.id) < names.size())
      packet.name = names[packet.id];
  }
  try {
    packet.fields = decodeFields(data, packet, in);
    if (!in.empty())
      throw ProtocolError("trailing serverbound packet data");
  } catch (const std::exception &) {
    // These handlers consult live permissions before inspecting any fields.
    // Preserve that ordering even if an earlier packet changes the game mode.
    // An empty result is rejected by get<T>() only when the handler uses it.
    const auto name = packet.name;
    if (name != "set_creative_mode_slot" && name != "set_structure_block" &&
        name != "set_jigsaw_block" && name != "jigsaw_generate" &&
        name != "set_test_block" && name != "test_instance_block_action")
      throw;
    packet.fields.reset();
  }
  return packet;
}
} // namespace tuff::net
