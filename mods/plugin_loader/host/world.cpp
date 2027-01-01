#include "world.hpp"
#include "tuff/network/session.hpp"
#include "access.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <set>

namespace tuff::plugin {
namespace {
using Id = const std::string &;
thread_local command::Context *server = nullptr;
thread_local command::Dispatcher *commands = nullptr;

template<class F>
TpStatus inWorld(void *ctx, TpHandle h, bool write, F f) {
  return access(ctx, write, [&](Game &g, Id id) -> TpStatus {
    auto *world = g.world(h);
    return world ? f(*world, id) : TP_STALE;
  });
}

TpStatus copy(std::string_view s, char *out, uint32_t *n) {
  if (!n || s.size() > UINT32_MAX) return TP_INVALID;
  auto room = *n;
  *n = static_cast<uint32_t>(s.size());
  if (!out || room < s.size()) return TP_SHORT;
  if (!s.empty()) std::memcpy(out, s.data(), s.size());
  return TP_OK;
}

bool validXZ(int x, int z) {
  return x >= -30000000 && z >= -30000000 && x < 30000000 && z < 30000000;
}
bool validChunk(int x, int z) {
  return x >= -1875000 && z >= -1875000 && x < 1875000 && z < 1875000;
}
Pos pos(TpWorldPos p) { return {p.x, p.y, p.z}; }

TpStatus check(World &w, Pos p, bool write = false) {
  if (!validXZ(p.x, p.z) || p.y < w.minY() || p.y >= w.maxY()) return TP_INVALID;
  if (write && !w.worldBorder().isWithinBounds(p)) return TP_DENIED;
  return w.isLoaded(p) ? TP_OK : TP_NOT_LOADED;
}

TpStatus TP_CALL count(void *ctx, uint32_t *out) {
  return access(ctx, false, [&](Game &g, Id) -> TpStatus {
    if (!out) return TP_INVALID;
    *out = static_cast<uint32_t>(g.worlds().size());
    return TP_OK;
  });
}
TpStatus TP_CALL at(void *ctx, uint32_t i, TpHandle *out) {
  return access(ctx, false, [&](Game &g, Id) -> TpStatus {
    if (!out || i >= g.worlds().size()) return TP_INVALID;
    if (!g.worlds()[i]) return TP_STALE;
    *out = g.worldHandle(*g.worlds()[i]);
    return TP_OK;
  });
}
TpStatus TP_CALL dimension(void *ctx, TpHandle h, char *out, uint32_t *n) {
  return inWorld(ctx, h, false, [&](World &w, Id) { return copy(w.dimensionId(), out, n); });
}
TpStatus TP_CALL info(void *ctx, TpHandle h, TpWorldInfo *out) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    if (!out) return TP_INVALID;
    auto p = w.worldSpawn;
    const auto &s = w.weather();
    *out = {w.minY(), w.maxY(), {p.x,p.y,p.z}, w.gameTime(), w.dayTime(),
            static_cast<uint32_t>(w.chunkMap().worldIndex().size()),
            w.canHaveWeather(), s.raining, s.thundering, w.getRainLevel(),
            w.getThunderLevel(), s.clearWeatherTime, s.rainTime, s.thunderTime,
            w.chunkMap().worldIndexRevision()};
    return TP_OK;
  });
}
TpStatus TP_CALL day(void *ctx, TpHandle h, int64_t ticks) {
  return inWorld(ctx, h, true, [&](World &w, Id) -> TpStatus {
    if (ticks < 0 || ticks > INT32_MAX) return TP_INVALID;
    if (!w.hasBoundWorldClock()) {
      w.setDayTime(ticks);
      return TP_OK;
    }
    const auto &key = w.dimension().defaultClock;
    if (!server || !server->worldClocks || !server->worldClockChangedById || key.empty())
      return TP_UNSUPPORTED;
    const auto *state = server->worldClocks->findClock(key);
    if (!state) return TP_UNSUPPORTED;
    auto next = *state;
    next.totalTicks = ticks;
    next.partialTick = 0;
    if (server->worldClocks->setClock(key, next)) server->worldClockChangedById(key);
    return TP_OK;
  });
}
TpStatus TP_CALL weather(void *ctx, TpHandle h, uint32_t mode, int32_t ticks) {
  return inWorld(ctx, h, true, [&](World &w, Id) -> TpStatus {
    if (mode > TP_WEATHER_THUNDER || ticks < 1) return TP_INVALID;
    if (!w.canHaveWeather()) return TP_UNSUPPORTED;
    bool rain = mode != TP_WEATHER_CLEAR, thunder = mode == TP_WEATHER_THUNDER;
    if (server && server->weatherChanged && (w.weather().sharedData || server->world == &w))
      server->weatherChanged(rain ? 0 : ticks, rain ? ticks : 0, rain, thunder);
    else if (!w.weather().sharedData)
      w.setWeatherParameters(rain ? 0 : ticks, rain ? ticks : 0, rain, thunder);
    else
      return TP_UNSUPPORTED;
    return TP_OK;
  });
}

TpStatus TP_CALL chunk(void *ctx, TpHandle h, int32_t x, int32_t z, TpWorldChunk *out) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    if (!out || !validChunk(x,z)) return TP_INVALID;
    *out = {};
    out->revision = w.chunkMap().worldIndexRevision();
    auto *c = w.chunkMap().findWorldChunk(x,z);
    if (c && c->loaded) {
      const auto &o = w.observers();
      Pos p{x*16,w.minY(),z*16};
      out->loaded = 1;
      out->light_epoch = c->lightLifecycleEpoch;
      out->inhabited_ticks = c->inhabitedTime;
      out->block_ticking = !o.blockTickPositionReady || o.blockTickPositionReady(p);
      out->entity_ticking = !o.entityTickPositionReady || o.entityTickPositionReady(p);
    }
    return TP_OK;
  });
}

// TicketType stores a string_view. Each active slot needs a distinct stable
// identity, including when several plugins request the same chunk.
struct Lease {
  void *owner = nullptr;
  uint64_t token = 0;
  WorldChunkManager *manager = nullptr;
  ChunkTicketPos where{};
  TicketType type{};
  bool alive() const {
    const auto &tickets = manager->ticketSources().tickets().storage().getTickets(where);
    return std::any_of(tickets.begin(), tickets.end(),
                       [&](const Ticket &t) { return t.type() == type; });
  }
  bool remove() {
    TicketSystemUpdate update;
    auto &system = manager->ticketSources().tickets();
    bool removed = system.removeTicket(where, Ticket(type, ticket_levels::FullChunkLevel), &update);
    owner = nullptr;
    if (removed) manager->applyTicketUpdate(update);
    return removed;
  }
};
constexpr size_t maxLeases = 64;
thread_local std::array<Lease, maxLeases> leases;
thread_local uint64_t serial = 0;

TpStatus TP_CALL request(void *ctx, TpHandle h, int32_t x, int32_t z, uint32_t ticks,
                         uint64_t *out) {
  return inWorld(ctx, h, true, [&](World &w, Id) -> TpStatus {
    if (!out || !validChunk(x,z) || !ticks || ticks > 600) return TP_INVALID;
    if (!server || !server->chunkManagerForWorld) return TP_UNSUPPORTED;
    auto *m = server->chunkManagerForWorld(&w);
    if (!m) return TP_UNSUPPORTED;
    static const auto names = [] {
      std::array<std::string, maxLeases> a;
      for (size_t i = 0; i < a.size(); ++i) a[i] = "tuff:plugin_" + std::to_string(i);
      return a;
    }();
    size_t slot = maxLeases, used = 0;
    for (size_t i = 0; i < leases.size(); ++i) {
      auto &l = leases[i];
      if (l.owner && !l.alive()) l.owner = nullptr;
      if (!l.owner) slot = i;
      else if (l.owner == ctx) ++used;
    }
    if (used >= 8 || slot == maxLeases || serial == UINT64_MAX) return TP_BUSY;
    // Native purge decrements before comparing < 0. Use explicit initial
    // ticksLeft so even a one-tick lease has a nonzero timeout type.
    auto &l = leases[slot];
    l = {ctx, ++serial, m, {x,z}, {names[slot], ticks,
         TicketFlags::Loading | TicketFlags::CanExpireIfUnloaded}};
    TicketSystemUpdate update;
    Ticket ticket(l.type, ticket_levels::FullChunkLevel, ticks-1);
    if (!m->ticketSources().tickets().addTicket(l.where, ticket, &update)) {
      l.owner = nullptr;
      return TP_CONFLICT;
    }
    m->applyTicketUpdate(update);
    *out = l.token;
    return TP_OK;
  });
}
TpStatus TP_CALL release(void *ctx, uint64_t token) {
  return access(ctx, true, [&](Game &, Id) -> TpStatus {
    for (auto &l : leases)
      if (l.owner == ctx && l.token == token) return l.remove() ? TP_OK : TP_STALE;
    return TP_STALE;
  });
}

TpStatus TP_CALL light(void *ctx, TpHandle h, TpWorldPos p, TpWorldLight *out) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    if (!out) return TP_INVALID;
    if (auto s = check(w,pos(p))) return s;
    *out = {w.blockBrightness(pos(p)).value_or(-1), w.skyBrightness(pos(p)).value_or(-1),
            w.rawBrightness(pos(p), w.skyDarken).value_or(-1)};
    return TP_OK;
  });
}
TpStatus TP_CALL biome(void *ctx, TpHandle h, TpWorldPos p, char *out, uint32_t *n) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    if (!n) return TP_INVALID;
    if (auto s = check(w,pos(p))) return s;
    // Same corner selection as World::getBiome, but do not silently report
    // plains if the selected quart is in a missing adjacent chunk.
    using worldgen::BiomeManager;
    BiomeManager manager(BiomeManager::obfuscateSeed(static_cast<int64_t>(w.seed)));
    auto name = manager.getBiome(p.x, p.y, p.z, [&](int x, int y, int z) {
      return w.isChunkLoaded(x >> 2,z >> 2) ? w.getNoiseBiome(x,y,z) : std::string_view{};
    });
    return name.empty() ? TP_NOT_LOADED : copy(name,out,n);
  });
}
TpStatus TP_CALL height(void *ctx, TpHandle h, int32_t x, int32_t z, uint32_t kind,
                       int32_t *out) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    constexpr HeightmapType types[]{HeightmapType::WorldSurface, HeightmapType::OceanFloor,
      HeightmapType::MotionBlocking, HeightmapType::MotionBlockingNoLeaves};
    if (!out || kind >= std::size(types) || !validXZ(x,z)) return TP_INVALID;
    if (!w.isChunkLoaded(x >> 4,z >> 4)) return TP_NOT_LOADED;
    if (!w.heightmap(x >> 4,z >> 4,types[kind])) return TP_BUSY;
    *out = w.height(types[kind],x,z);
    return TP_OK;
  });
}

TpStatus TP_CALL parse(void *ctx, TpString text, uint32_t *out) {
  return access(ctx, false, [&](Game &, Id) -> TpStatus {
    if (!out || !text.data || !text.size || text.size > 1024) return TP_INVALID;
    std::string_view input(text.data, text.size);
    auto open = input.find('[');
    auto *b = findBlockByName(input.substr(0, open));
    if (!b) return TP_INVALID;
    auto variant = b->defaultState().variant();
    if (open != input.npos) {
      if (input.back() != ']' || input.size() <= open + 2) return TP_INVALID;
      input = input.substr(open+1, input.size()-open-2);
      std::set<std::string_view> seen;
      for (;;) {
        auto comma = input.find(',');
        auto pair = input.substr(0, comma);
        auto eq = pair.find('=');
        auto key = pair.substr(0,eq);
        if (!eq || eq == pair.npos || !seen.insert(key).second ||
            !b->stateDefinition().with(variant,key,pair.substr(eq+1),variant))
          return TP_INVALID;
        if (comma == input.npos) break;
        input.remove_prefix(comma+1);
      }
    }
    *out = b->firstState() + variant;
    return TP_OK;
  });
}
TpStatus TP_CALL describe(void *ctx, uint32_t id, char *out, uint32_t *n) {
  return access(ctx, false, [&](Game &, Id) -> TpStatus {
    auto state = BlockState::fromId(id);
    if (state.id() != id || !n) return TP_INVALID;
    std::string text = state.name();
    bool first = true;
    for (const auto &[k,v] : state.properties()) {
      text += first ? '[' : ',';
      first = false;
      text += k + "=" + v;
    }
    if (!first) text += ']';
    return copy(text,out,n);
  });
}
TpStatus TP_CALL block(void *ctx, TpHandle h, TpWorldPos p, uint32_t *out) {
  return inWorld(ctx, h, false, [&](World &w, Id) -> TpStatus {
    if (!out) return TP_INVALID;
    if (auto s = check(w,pos(p))) return s;
    *out = w.getBlock(pos(p)).id();
    return TP_OK;
  });
}

TpStatus edit(World &w, const TpWorldEdit &e, TpWorldChange &result) {
  Pos p = pos(e.pos);
  if (e.revision && e.revision != w.chunkMap().worldIndexRevision()) return TP_STALE;
  if (auto s = check(w,p,true)) return s;
  auto state = BlockState::fromId(e.state);
  if (state.id() != e.state) return TP_INVALID;
  if (!state.isSchemaState() || stateNamed(state,"moving_piston")) return TP_UNSUPPORTED;
  auto before = w.getBlock(p);
  result = {before.id(),before.id(),0};
  if (e.expected != UINT32_MAX && e.expected != before.id()) return TP_CONFLICT;
  if (before.id() == e.state) return TP_OK;
  if (!w.setBlock(p,state)) return TP_CONFLICT;
  result.changed = 1;
  result.after = w.getBlock(p).id();
  return TP_OK;
}
TpStatus TP_CALL setBlock(void *ctx, TpHandle h, const TpWorldEdit *e, TpWorldChange *out) {
  return inWorld(ctx, h, true, [&](World &w, Id) -> TpStatus {
    if (!e || !out) return TP_INVALID;
    *out = {};
    return edit(w,*e,*out);
  });
}
TpStatus TP_CALL batch(void *ctx, TpHandle h, const TpWorldEdit *edits, uint32_t n,
                      uint32_t budget, TpWorldProgress *out) {
  return access(ctx, true, [&](Game &g, Id) -> TpStatus {
    if (!out) return TP_INVALID;
    *out = {};
    if ((!edits && n) || !budget || budget > 256) return TP_INVALID;
    auto *w = g.world(h);
    if (!w) return TP_STALE;
    for (uint32_t i = 0; i < std::min(n,budget); ++i) {
      const auto p = edits[i].pos, first = edits[0].pos;
      if ((p.x >> 4) != (first.x >> 4) || (p.z >> 4) != (first.z >> 4)) break;
      TpWorldChange result{};
      if (auto s = edit(*w,edits[i],result)) return s;
      ++out->completed;
      out->changed += result.changed;
    }
    return TP_OK;
  });
}

TpStatus TP_CALL getData(void *ctx, TpHandle h, TpWorldPos p, char *out, uint32_t *n) {
  return inWorld(ctx, h, false, [&](World &w, Id id) -> TpStatus {
    if (!n) return TP_INVALID;
    if (auto s = check(w,pos(p))) return s;
    auto be = w.getBlockEntity(pos(p));
    if (!be || be->removed || !be->extraNbt) return TP_STALE;
    auto *tag = be->extraNbt->get("tuff:plugin/" + id);
    if (!tag) return TP_STALE;
    if (!tag->isByteArray()) return TP_CONFLICT;
    const auto &bytes = tag->asBytes();
    if (bytes.empty() || bytes.size() > 4096) return TP_CONFLICT;
    return copy({reinterpret_cast<const char *>(bytes.data()),bytes.size()},out,n);
  });
}
TpStatus TP_CALL putData(void *ctx, TpHandle h, TpWorldPos p, TpString value) {
  return inWorld(ctx, h, true, [&](World &w, Id id) -> TpStatus {
    if (value.size > 4096 || (value.size && !value.data)) return TP_INVALID;
    if (auto s = check(w,pos(p),true)) return s;
    auto be = w.getBlockEntity(pos(p));
    if (!be || be->removed) return TP_STALE;
    if (be->type == BlockEntityType::Unknown || be->type == BlockEntityType::Piston)
      return TP_UNSUPPORTED;
    auto &extra = be->extraNbt;
    if (extra && !extra->isCompound()) return TP_CONFLICT;
    auto key = "tuff:plugin/" + id;
    auto *old = extra ? extra->get(key) : nullptr;
    if (old && !old->isByteArray()) return TP_CONFLICT;
    if (!value.size) {
      if (!old) return TP_OK;
      extra->erase(key);
    } else {
      std::vector<int8_t> bytes(value.size);
      std::memcpy(bytes.data(), value.data, value.size);
      if (old && old->asBytes() == bytes) return TP_OK;
      if (!extra) extra = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      extra->put(key,nbt::Tag::makeByteArray(std::move(bytes)));
    }
    // Save dirtiness, not a client-visible BE change or comparator update.
    if (auto &dirty = w.observers().blockEntityMutationObserver) dirty(pos(p));
    return TP_OK;
  });
}
} // namespace

TpStatus dispatchNative(void *ctx, TpHandle actor, TpString input, int32_t *result) {
  return access(ctx, true, [&](Game &g, Id plugin) -> TpStatus {
    if (!server || !commands || !server->world) return TP_UNSUPPORTED;
    if (!result || !input.data || !input.size || input.size > 32767) return TP_INVALID;
    std::string_view line(input.data, input.size);
    if (line.front() == '/') line.remove_prefix(1);
    if (line.empty() || line.find_first_of(std::string_view("\r\n\0", 3)) != line.npos)
      return TP_INVALID;
    command::Source src;
    std::shared_ptr<ServerPlayer> body;
    if (actor.host || actor.generation || actor.slot || actor.kind) {
      auto *session = g.session(actor);
      if (!session || !(body = session->playerEntity())) return TP_STALE;
      src.world = &session->world();
      src.entity = body.get();
      src.name = session->username();
      src.position = body->position;
      src.yaw = body->yaw;
      src.pitch = body->pitch;
      src.permissionLevel = session->commandPermissionLevel();
      src.setGameMode = [session](int mode) { session->setGameMode(mode); };
    } else {
      src.name = "plugin:" + plugin;
      src.permissionLevel = 4;
      src.world = server->world;
      const auto spawn = src.world->worldSpawn;
      src.position = {spawn.x + .5, double(spawn.y), spawn.z + .5};
    }
    // Never create a DirectCall: /plugin and direct-only callbacks must not
    // inherit an enclosing operator's identity, even through /execute.
    src.silent = true;
    command::Context run = *server;
    *result = commands->run(line, src, run);
    return *result < 0 || src.hadFailure ? TP_DENIED : TP_OK;
  });
}
WorldBinding::WorldBinding(command::Context &context, command::Dispatcher *dispatcher) {
  if (server) throw std::logic_error("duplicate plugin world binding");
  commands = dispatcher;
  server = &context;
}
void releaseWorld(void *ctx) noexcept {
  for (auto &l : leases) {
    if (l.owner && (!ctx || l.owner == ctx)) {
      try { l.remove(); }
      catch (...) { l.owner = nullptr; } // Native timeout remains the fallback.
    }
  }
}
WorldBinding::~WorldBinding() {
  releaseWorld(nullptr);
  commands = nullptr;
  server = nullptr;
}

void installWorld(TpWorldApi &api, Game &) {
  api = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpWorldApi)}, count, at, dimension,
         info, day, weather, chunk, request, release, light, biome, height,
         parse, describe, block, setBlock, batch, getData, putData};
}
} // namespace tuff::plugin
