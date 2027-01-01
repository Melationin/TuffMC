#include "game.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/network/player_list_store.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/entity/player.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <stdexcept>

namespace tuff::plugin {
namespace {
enum : uint32_t { PlayerKind = 1, EntityKind, WorldKind };
std::atomic<uint64_t> nextHost{1};
bool same(const std::weak_ptr<void> &a, const std::weak_ptr<void> &b) {
  return !a.owner_before(b) && !b.owner_before(a);
}
std::string uuidOf(net::Session &s) {
  return net::PlayerListStore::formatUuid(s.uuid());
}
} // namespace

Game::Game(Sessions online) : online_(std::move(online)), host_(nextHost++) {}

void Game::refreshTrees() {
  for (auto &p : online_())
    p.session->sendCommands();
}

void Game::permission(std::string uuid, std::string node, std::string_view action) {
  if (uuid.size() != 36 || node.empty() || node.size() > 128 ||
      node.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
    throw std::invalid_argument("invalid uuid or permission");
  for (size_t i = 0; i < uuid.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (uuid[i] != '-') throw std::invalid_argument("invalid uuid");
    } else if (!((uuid[i] >= 'a' && uuid[i] <= 'f') || (uuid[i] >= '0' && uuid[i] <= '9')))
      throw std::invalid_argument("expected lowercase uuid");
  }
  const auto key = std::pair{uuid, node};
  if (action == "clear")
    permissions_.erase(key);
  else if (action == "allow" || action == "deny")
    permissions_[key] = action == "allow";
  else
    throw std::invalid_argument("expected allow, deny or clear");
  ++revision_;
  for (auto &p : online_())
    if (uuidOf(*p.session) == uuid)
      p.session->sendCommands();
}

bool Game::allowed(const command::Source &src, const std::string &node,
                   uint32_t policy) const {
  if (direct(src, true))
    return true;
  if (!src.entity)
    return false;
  for (const auto &p : online_()) {
    auto &s = *p.session;
    if (s.playerEntity().get() != src.entity)
      continue;
    if (const auto it = permissions_.find({uuidOf(s), node}); it != permissions_.end())
      return it->second;
    return policy == TP_DEFAULT_ALL ||
           (policy == TP_DEFAULT_OP && s.commandPermissionLevel() >= 1 &&
            src.permissionLevel >= 1);
  }
  return false;
}

uint32_t Game::index(const Online &p) {
  size_t idx = slots_.size(), vacant = idx;
  for (size_t i = 0; i < slots_.size(); ++i) {
    auto &slot = slots_[i];
    if (same(slot.owner, p.connection)) {
      idx = i;
      break;
    }
    if (slot.owner.expired() && slot.generation != UINT64_MAX && slot.body != UINT64_MAX)
      vacant = i;
  }
  if (idx == slots_.size()) {
    idx = vacant;
    if (idx == slots_.size())
      slots_.emplace_back();
    auto &slot = slots_[idx];
    slot.owner = p.connection;
    slot.world = nullptr;
    ++slot.generation;
  }
  auto &slot = slots_[idx];
  const auto player = p.session->playerEntity();
  if (slot.world != &p.session->world() || !same(slot.entity, player)) {
    if (slot.body == UINT64_MAX)
      throw std::overflow_error("entity handle exhausted");
    slot.entity = player;
    slot.world = &p.session->world();
    ++slot.body;
  }
  return static_cast<uint32_t>(idx);
}

TpHandle Game::identity(const Online &p) {
  const auto i = index(p);
  return {host_, slots_[i].generation, PlayerKind, i};
}

TpHandle Game::identity(ServerPlayer &player) {
  for (const auto &p : online_())
    if (p.session->playerEntity().get() == &player)
      return identity(p);
  return {};
}

std::shared_ptr<ServerPlayer> Game::resolve(TpHandle h) {
  if (auto *s = session(h)) return s->playerEntity();
  return {};
}

World *Game::world(TpHandle h) const {
  if (h.host != host_ || h.kind != WorldKind || h.generation != 1 || h.slot >= worlds_.size())
    return nullptr;
  return worlds_[h.slot];
}

TpHandle Game::worldHandle(World &w) {
  const auto it = std::find(worlds_.begin(), worlds_.end(), &w);
  const auto idx = static_cast<uint32_t>(it - worlds_.begin());
  if (it == worlds_.end()) worlds_.push_back(&w);
  return {host_, 1, WorldKind, idx};
}

net::Session *Game::session(TpHandle h) {
  if (h.host != host_ || h.kind != PlayerKind || h.slot >= slots_.size())
    return {};
  const auto &slot = slots_[h.slot];
  if (slot.generation == h.generation && !slot.owner.expired())
    for (const auto &p : online_())
      if (same(p.connection, slot.owner))
        return p.session;
  return {};
}

uint64_t Game::bodyRevision(TpHandle h) {
  if (h.host != host_ || h.kind != PlayerKind || h.slot >= slots_.size())
    return 0;
  if (slots_[h.slot].generation != h.generation) return 0;
  for (const auto &p : online_())
    if (same(p.connection, slots_[h.slot].owner))
      return slots_[index(p)].body;
  return 0;
}

TpStatus Game::allowed(TpHandle h, const std::string &permission) {
  if (!resolve(h))
    return TP_STALE;
  for (const auto &p : online_()) {
    if (!same(p.connection, slots_[h.slot].owner))
      continue;
    auto it = permissions_.find({uuidOf(*p.session), permission});
    return it != permissions_.end() && it->second ? TP_OK : TP_DENIED;
  }
  return TP_STALE;
}

TpHandle Game::actor(const command::Source &source) {
  for (auto &p : online_()) {
    if (p.session->playerEntity().get() == source.entity) {
      auto i = index(p);
      return {host_, slots_[i].generation, PlayerKind, i};
    }
  }
  return {};
}

TpStatus Game::players(TpPlayerFn visit, void *user) {
  if (!visit)
    return TP_INVALID;
  for (auto &p : online_()) {
    auto &s = *p.session;
    const auto pos = s.playerPosition();
    const auto uuid = uuidOf(s);
    const auto i = index(p);
    auto &slot = slots_[i];
    auto it = std::find(worlds_.begin(), worlds_.end(), slot.world);
    const auto w = static_cast<uint32_t>(it - worlds_.begin());
    if (it == worlds_.end())
      worlds_.push_back(slot.world);
    TpPlayer snapshot{{host_, slot.generation, PlayerKind, i},
                      {host_, slot.body, EntityKind, i},
                      {host_, 1, WorldKind, w}, borrow(s.username()), borrow(uuid),
                      borrow(s.currentDimensionId()), pos.x, pos.y, pos.z};
    if (const auto status = visit(user, &snapshot); status != TP_OK)
      return status;
  }
  return TP_OK;
}

TpStatus Game::message(TpHandle id, std::string_view text) {
  if (id.host != host_ || id.kind != PlayerKind || id.slot >= slots_.size())
    return TP_STALE;
  const auto &slot = slots_[id.slot];
  if (id.generation != slot.generation || slot.owner.expired())
    return TP_STALE;
  for (auto &p : online_()) {
    if (same(p.connection, slot.owner)) {
      p.session->sendSystemChat(text);
      return TP_OK;
    }
  }
  return TP_STALE;
}

TpStatus Game::block(TpHandle id, int32_t x, int32_t y, int32_t z,
                     char *buffer, uint32_t *capacity) {
  if (!capacity)
    return TP_INVALID;
  if (id.host != host_ || id.kind != WorldKind || id.generation != 1 ||
      id.slot >= worlds_.size())
    return TP_STALE;
  // Worlds belong to the enclosing runServer and outlive the host.
  const auto &world = *worlds_[id.slot];
  if (y < world.minY() || y >= world.maxY() || x < -30000000 || x >= 30000000 ||
      z < -30000000 || z >= 30000000)
    return TP_INVALID;
  if (!world.isLoaded({x, y, z}))
    return TP_NOT_LOADED;
  const auto &name = world.getBlock({x, y, z}).name();
  const uint32_t size = *capacity;
  *capacity = static_cast<uint32_t>(name.size());
  if (!buffer || size < name.size())
    return TP_SHORT;
  std::memcpy(buffer, name.data(), name.size());
  return TP_OK;
}
} // namespace tuff::plugin
