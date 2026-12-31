#pragma once
#include "tuff/network/session.hpp"
#include "tuff/world/item/item_component_data.hpp"
#include <any>

namespace tuff::net {
namespace inbound {
struct Handshake {
  int version, next;
};
struct LoginKey {
  Bytes secret, challenge;
};
struct Payload {
  std::string channel;
  Bytes data;
};
struct ClientInfo {
  std::string language;
  int view, chat;
  bool colors;
  std::uint8_t model;
  int hand;
  bool filter, listing;
  int particles;
};
struct Move {
  Vec3 pos{};
  float yaw{}, pitch{};
  std::uint8_t flags{};
};
struct Vehicle {
  Vec3 pos;
  float yaw, pitch;
  bool ground;
};
struct Interact {
  int target, hand;
  Vec3 location;
  bool secondary;
};
struct PickEntity {
  int target;
  bool includeData;
};
struct Suggestion {
  int id;
  std::string line;
};
struct Command {
  int entity, action, data;
};
struct Action {
  int action;
  Pos pos;
  int face, sequence;
};
struct Use {
  int hand, sequence;
  float yaw, pitch;
};
struct UseOn {
  int hand;
  Pos clicked;
  int face;
  float x, y, z;
  bool inside, border;
  int sequence;
};
struct CreativeSlot {
  int slot, count;
  std::string name;
  ItemComponentData components;
  bool unsupported = false;
};
struct Book {
  int slot;
  std::vector<std::string> pages;
  std::optional<std::string> title;
};
struct Sign {
  Pos pos;
  bool front;
  std::array<std::string, 4> lines;
};
struct Beacon {
  std::optional<int> primary, secondary;
};
struct MinecartCommand {
  int id;
  std::string command;
  bool output;
};
struct SlotState {
  int slot, container;
  bool state;
};
struct Button {
  int container, button;
};
struct Bundle {
  int slot, index;
};
struct Paddle {
  bool left, right;
};
} // namespace inbound

// The name refers to immutable ProtocolData. Values own their strings, arrays,
// NBT and components. No span into a receive/decompression buffer escapes.
struct InboundPacket {
  Phase phase;
  int id;
  std::string_view name;
  std::size_t decodedBytes;
  std::any fields;
  template <class T> const T &get() const {
    if (!fields.has_value())
      throw ProtocolError("invalid serverbound payload");
    return std::any_cast<const T &>(fields);
  }
  bool needsReply() const {
    return phase == Phase::Handshake || phase == Phase::Login ||
           (phase == Phase::Configuration && name == "finish_configuration");
  }
};

// Private to one reader. next() never crosses a negotiated codec boundary.
class InboundStream {
public:
  void configure(Session::ReceiveSettings settings);
  void append(std::span<const std::uint8_t> bytes);
  std::optional<InboundPacket> next(const ProtocolData &data);
  bool buffered() const { return offset_ < input_.size(); }

private:
  Phase phase_ = Phase::Handshake;
  int threshold_ = -1;
  std::optional<crypto::Aes128Cfb8> cipher_;
  Bytes input_;
  std::size_t offset_ = 0;
  unsigned packets_ = 0;
};
} // namespace tuff::net
