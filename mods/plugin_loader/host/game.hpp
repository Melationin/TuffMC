#pragma once
#include "host.hpp"
#include <tuff_plugin/abi.h>
#include <map>
#include <string>
#include <vector>

namespace tuff { class World; class ServerPlayer; }
namespace tuff::plugin {
inline TpString borrow(std::string_view s) {
  return {s.data(), static_cast<uint32_t>(s.size())};
}

// Do not retain Session pointers between host calls. Connection and entity
// ownership are distinct: a respawn replaces a body, not an online identity.
class Game {
public:
  explicit Game(Sessions online);
  void refreshTrees();
  uint64_t permissionRevision() const noexcept { return revision_; }
  void permission(std::string uuid, std::string node, std::string_view action);
  bool allowed(const command::Source &, const std::string &, uint32_t) const;
  TpHandle identity(const Online &p);
  TpHandle identity(ServerPlayer &player);
  net::Session *session(TpHandle);
  World *world(TpHandle) const;
  TpHandle worldHandle(World &);
  const std::vector<World *> &worlds() const { return worlds_; }
  uint64_t bodyRevision(TpHandle);
  TpStatus allowed(TpHandle, const std::string &permission);
  std::shared_ptr<ServerPlayer> resolve(TpHandle);
  TpHandle actor(const command::Source &);
  TpStatus players(TpPlayerFn, void *);
  TpStatus message(TpHandle, std::string_view);
  TpStatus block(TpHandle, int32_t, int32_t, int32_t, char *, uint32_t *);

private:
  struct Slot {
    std::weak_ptr<void> owner, entity;
    World *world = nullptr;
    uint64_t generation = 0, body = 0;
  };
  uint32_t index(const Online &);
  Sessions online_;
  uint64_t host_, revision_ = 0;
  std::vector<Slot> slots_;
  std::vector<World *> worlds_;
  std::map<std::pair<std::string, std::string>, bool> permissions_;
};
} // namespace tuff::plugin
