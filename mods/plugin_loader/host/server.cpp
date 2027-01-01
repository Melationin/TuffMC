#include "server.hpp"
#include "world.hpp"
#include "access.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace tuff::plugin {
namespace {
using net::Session;
using View = std::string_view;

// 26.1 protocol 775, official packet_ids.tsv play/clientbound
// SHA256 f4d72a397a4a582c89b28a5cd5abb0717c36e3215c4c96bfbb9dc6b42911684d.
// Session owns compression, backpressure and encryption even for these frames.
constexpr int bossEvent = 9, customPayload = 24, playerInfoUpdate = 70, tabList = 122;
View view(TpString s) { return s.size ? View(s.data, s.size) : View{}; }
bool text(TpString s, uint32_t limit = 4096) {
  if (!s.size)
    return true;
  if (!s.data || s.size > limit)
    return false;
  try {
    (void)net::encodeModifiedUtf8(view(s));
    return true;
  } catch (const net::ProtocolError &) {
    return false;
  }
}
bool resource(TpString s) {
  return s.data && s.size && s.size <= 128 && view(s).find(':') != View::npos &&
         command::normalizeCommandIdentifier(view(s)).has_value();
}
bool position(double x, double y, double z) {
  return std::abs(x) <= 30000000 && std::abs(y) <= 30000000 &&
         std::abs(z) <= 30000000;
}

template <class Fn> TpStatus visit(Game &game, Fn fn) {
  return game.players(
      [](void *ctx, const TpPlayer *p) -> TpStatus {
        return (*static_cast<Fn *>(ctx))(*p);
      },
      &fn);
}

Session *live(Game &game, TpHandle h) {
  auto *s = game.session(h);
  return s && s->phase() == net::Phase::Play && !s->isWorldDetached() ? s
                                                                      : nullptr;
}
template <class Fn> TpStatus write(void *ctx, TpHandle h, Fn fn) {
  return access(ctx, true, [&](Game &g, const std::string &id) -> TpStatus {
    auto *s = live(g, h);
    if (!s)
      return TP_STALE;
    auto status = fn(*s, g, id);
    return status == TP_OK && s->closedByBackpressure() ? TP_BUSY : status;
  });
}

TpStatus info(void *ctx, TpServerInfo *out) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    if (!out)
      return TP_INVALID;
    uint32_t n = 0;
    auto status = visit(g, [&](const TpPlayer &) {
      ++n;
      return TP_OK;
    });
    if (status == TP_OK)
      *out = {n, static_cast<uint32_t>(g.worlds().size()), 775, 4786};
    return status;
  });
}
TpStatus online(void *ctx, TpHandle *out, uint32_t *capacity) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    if (!capacity)
      return TP_INVALID;
    std::vector<TpHandle> ids;
    auto status = visit(g, [&](const TpPlayer &p) {
      ids.push_back(p.player);
      return TP_OK;
    });
    if (status != TP_OK)
      return status;
    auto room = *capacity;
    *capacity = static_cast<uint32_t>(ids.size());
    if (ids.empty())
      return TP_OK;
    if (!out || room < ids.size())
      return TP_SHORT;
    std::copy(ids.begin(), ids.end(), out);
    return TP_OK;
  });
}
TpStatus findPlayer(void *ctx, TpString key, TpHandle *out) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    if (!out || !key.size || !text(key, 64))
      return TP_INVALID;
    TpHandle result{};
    auto status = visit(g, [&](const TpPlayer &p) {
      if (view(p.name) == view(key) || view(p.uuid) == view(key)) {
        if (result.kind)
          return TP_CONFLICT;
        result = p.player;
      }
      return TP_OK;
    });
    if (status != TP_OK)
      return status;
    if (!result.kind)
      return TP_NOT_LOADED;
    *out = result;
    return TP_OK;
  });
}
TpStatus player(void *ctx, TpHandle h, TpPlayerInfo *out) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    if (!out)
      return TP_INVALID;
    auto *s = live(g, h);
    if (!s)
      return TP_STALE;
    auto p = s->playerEntity();
    if (!p)
      return TP_NOT_LOADED;
    *out = {g.worldHandle(s->world()),
            s->playerId(),
            s->latencyMs(),
            s->effectiveViewDistance(),
            s->commandPermissionLevel(),
            s->gameMode(),
            p->foodData.foodLevel,
            p->experienceLevel,
            p->totalExperience,
            p->foodData.saturationLevel,
            p->foodData.exhaustionLevel,
            p->experienceProgress,
            p->health(),
            p->maxHealth(),
            p->absorptionAmount(),
            p->isAlive(),
            p->flying,
            s->textFilteringEnabled(),
            s->isTransfer()};
    return TP_OK;
  });
}
TpStatus broadcast(void *ctx, TpString msg, uint32_t *sent) {
  return access(ctx, true, [&](Game &g, const std::string &) -> TpStatus {
    if (!sent || !text(msg))
      return TP_INVALID;
    *sent = 0;
    bool missed = false;
    auto status = visit(g, [&](const TpPlayer &p) {
      auto *s = live(g, p.player);
      if (s)
        s->sendSystemChat(view(msg));
      if (s && !s->closed())
        ++*sent;
      else
        missed = true;
      return TP_OK;
    });
    return status == TP_OK && missed ? TP_BUSY : status;
  });
}
TpStatus kick(void *ctx, TpHandle h, TpString reason) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!text(reason))
      return TP_INVALID;
    s.disconnect(std::string(view(reason)));
    return TP_OK;
  });
}
TpStatus mode(void *ctx, TpHandle h, int32_t value) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (value < 0 || value > 3)
      return TP_INVALID;
    if (!s.playerEntity())
      return TP_NOT_LOADED;
    s.setGameMode(value);
    return TP_OK;
  });
}
template <bool Levels>
TpStatus experience(void *ctx, TpHandle h, int32_t delta) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (delta < -100000 || delta > 100000)
      return TP_INVALID;
    auto p = s.playerEntity();
    if (!p)
      return TP_NOT_LOADED;
    // Keep (level-30)*9 in getXpNeededForNextLevel representable.
    if (p->experienceLevel < 0 || p->experienceLevel > 200000000 ||
        !(p->experienceProgress >= 0 && p->experienceProgress < 1))
      return TP_CONFLICT;
    if constexpr (Levels)
      p->giveExperienceLevels(delta);
    else
      p->giveExperiencePoints(delta);
    return TP_OK;
  });
}
TpStatus food(void *ctx, TpHandle h, int32_t level, float saturation,
              float exhaustion) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (level < 0 || level > 20 || !(saturation >= 0 && saturation <= level) ||
        !(exhaustion >= 0 && exhaustion <= 40))
      return TP_INVALID;
    auto p = s.playerEntity();
    if (!p)
      return TP_NOT_LOADED;
    p->foodData.foodLevel = level;
    p->foodData.saturationLevel = saturation;
    p->foodData.exhaustionLevel = exhaustion;
    s.sendSetHealth();
    return TP_OK;
  });
}
TpStatus component(void *ctx, TpHandle h, const TpStyledText *value,
                   uint32_t overlay) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!value || !text(value->text) || overlay > 1 || value->styles > 31 ||
        value->rgb < -1 || value->rgb > 0xffffff)
      return TP_INVALID;
    auto tag = nbt::Tag::makeCompound();
    tag.put("text", nbt::Tag::makeString(std::string(view(value->text))));
    if (value->rgb >= 0) {
      char color[12];
      std::snprintf(color, sizeof color, "#%06x",
                    static_cast<unsigned>(value->rgb));
      tag.put("color", nbt::Tag::makeString(color));
    }
    constexpr const char *keys[] = {"bold", "italic", "underlined",
                                    "strikethrough", "obfuscated"};
    for (unsigned i = 0; i < 5; ++i)
      if (value->styles & (1u << i))
        tag.put(keys[i], nbt::Tag::makeByte(1));
    s.sendSystemComponent(tag, overlay != 0);
    return TP_OK;
  });
}
TpStatus title(void *ctx, TpHandle h, uint32_t action, TpString msg, int32_t in,
               int32_t stay, int32_t out) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (action > TP_TITLE_TIMES || !text(msg) ||
        (msg.size && (action < TP_TITLE_TEXT || action > TP_TITLE_ACTION_BAR)))
      return TP_INVALID;
    TitleBroadcast t;
    t.targetEntityId = s.playerId();
    t.action = static_cast<TitleAction>(action);
    if (action == TP_TITLE_TIMES) {
      if (in < 0 || stay < 0 || out < 0 || int64_t(in) + stay + out > INT32_MAX)
        return TP_INVALID;
      t.fadeIn = in;
      t.stay = stay;
      t.fadeOut = out;
    } else if (action >= TP_TITLE_TEXT) {
      t.component = nbt::Tag::makeString(std::string(view(msg)));
    }
    s.sendTitle(t);
    return TP_OK;
  });
}
TpStatus sound(void *ctx, TpHandle h, const TpSound *v) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!v || !resource(v->id) || !position(v->x, v->y, v->z) ||
        v->source > TP_SOUND_UI || !(v->volume >= 0 && v->volume <= 1024) ||
        !(v->pitch >= 0 && v->pitch <= 2))
      return TP_INVALID;
    SoundBroadcast e;
    e.soundId = view(v->id);
    e.source = static_cast<SoundSource>(v->source);
    e.pos = {v->x, v->y, v->z};
    e.volume = v->volume;
    e.pitch = v->pitch;
    e.seed = v->seed;
    auto n = s.pendingOutputCount();
    s.playSound(e);
    return s.pendingOutputCount() > n ? TP_OK : TP_NOT_LOADED;
  });
}
TpStatus stopSound(void *ctx, TpHandle h, TpString id, int32_t source) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if ((id.size && !resource(id)) || source < -1 || source > TP_SOUND_UI)
      return TP_INVALID;
    std::optional<View> name;
    std::optional<uint8_t> category;
    if (id.size)
      name = view(id);
    if (source >= 0)
      category = static_cast<uint8_t>(source);
    s.sendStopSound(name, category);
    return TP_OK;
  });
}
TpStatus particle(void *ctx, TpHandle h, const TpParticle *v) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!v || !text(v->options) || !v->options.size ||
        !position(v->x, v->y, v->z) || !position(v->dx, v->dy, v->dz) ||
        !(v->speed >= 0 && v->speed <= 30000000) || v->count < 0 ||
        v->count > 16384 || v->force > 1 || v->always_show > 1)
      return TP_INVALID;
    command::StringReader reader(view(v->options));
    auto parsed = command::parseParticleInput(reader);
    if (!parsed || reader.canRead())
      return TP_INVALID;
    ParticleBroadcast e;
    e.particleId = std::move(parsed->particleId);
    e.payload = std::move(parsed->payload);
    e.pos = {v->x, v->y, v->z};
    e.dist = {v->dx, v->dy, v->dz};
    e.maxSpeed = v->speed;
    e.count = v->count;
    e.overrideLimiter = v->force != 0;
    e.alwaysShow = v->always_show != 0;
    auto n = s.pendingOutputCount();
    s.sendParticles(e);
    return s.pendingOutputCount() > n ? TP_OK : TP_NOT_LOADED;
  });
}
TpStatus payload(void *ctx, TpHandle h, TpString channel, const uint8_t *bytes,
                 uint32_t n) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &id) {
    if (!resource(channel) || n > 32767 || (!bytes && n))
      return TP_INVALID;
    if (view(channel).substr(0, view(channel).find(':')) != id ||
        id == "minecraft" || id == "servux" || id == "carpet")
      return TP_DENIED;
    net::Writer w;
    w.string(view(channel));
    if (n)
      w.raw({bytes, n});
    s.sendSyncedPacket(net::frame(customPayload, w.data));
    return TP_OK;
  });
}
void literal(net::Writer &w, TpString msg) {
  w.u8(8); // TAG_String
  net::writeModifiedUtf8String(w, view(msg));
}
TpStatus tab(void *ctx, TpHandle h, TpString header, TpString footer) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!text(header) || !text(footer))
      return TP_INVALID;
    net::Writer w;
    literal(w, header);
    literal(w, footer);
    s.sendSyncedPacket(net::frame(tabList, w.data));
    return TP_OK;
  });
}
TpStatus tabName(void *ctx, TpHandle viewer, TpHandle target, TpString name) {
  return write(ctx, viewer, [&](Session &s, Game &g, const std::string &) {
    if (!text(name))
      return TP_INVALID;
    auto *other = live(g, target);
    if (!other)
      return TP_STALE;
    net::Writer w;
    w.u8(0x20); // ClientboundPlayerInfoUpdatePacket.Action.UPDATE_DISPLAY_NAME
    w.varInt(1);
    w.raw(other->uuid());
    w.bool_(name.size != 0);
    if (name.size)
      literal(w, name);
    s.sendSyncedPacket(net::frame(playerInfoUpdate, w.data));
    return TP_OK;
  });
}
TpStatus commandLevel(void *ctx, TpHandle h, int32_t level) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (level < 0 || level > 4)
      return TP_INVALID;
    s.setCommandPermissionLevel(level);
    return TP_OK;
  });
}
TpStatus cooldown(void *ctx, TpHandle h, TpString group, int32_t ticks) {
  return write(ctx, h, [&](Session &s, Game &, const std::string &) {
    if (!resource(group) || ticks < 0 || ticks > 1000000)
      return TP_INVALID;
    s.sendCooldown(view(group), ticks);
    return TP_OK;
  });
}

TpStatus setXp(void *ctx, TpHandle player, int32_t level, float progress,
               int32_t total) {
  return write(ctx, player, [&](Session &s, Game &, const std::string &) {
    if (level < 0 || level > 200000000 || !(progress >= 0 && progress < 1) ||
        total < 0)
      return TP_INVALID;
    auto p = s.playerEntity();
    if (!p || !p->onExperienceChanged)
      return TP_NOT_LOADED;
    p->experienceLevel = level;
    p->experienceProgress = progress;
    p->totalExperience = total;
    p->onExperienceChanged();
    return TP_OK;
  });
}

// The host context is Instance's unique generation cookie. No plugin memory,
// player pointers or persistent world boss events are retained.
using Op = net::BossEventOperation;
constexpr uint32_t bossKind = 0x424f5353;
struct BossState {
  std::string title;
  float progress;
  uint32_t color, overlay, flags;
};
struct Bar {
  uint64_t owner;
  BossState state;
  std::map<uint32_t, TpHandle> viewers;
};
thread_local std::map<uint64_t, Bar> bars;
thread_local uint64_t nextBar = 0;

bool validBoss(const TpBossBar *v) {
  return v && text(v->title) && v->progress >= 0 && v->progress <= 1 &&
         v->color <= TP_BOSS_WHITE && v->overlay <= TP_BOSS_NOTCHED_20 &&
         v->flags <= 7;
}
BossState copyBoss(const TpBossBar &v) {
  return {std::string(view(v.title)), v.progress, v.color, v.overlay, v.flags};
}
Bar *ownedBar(void *ctx, TpHandle h) {
  if (h.kind != bossKind || h.slot || h.host != reinterpret_cast<uintptr_t>(ctx))
    return nullptr;
  auto it = bars.find(h.generation);
  return it != bars.end() && it->second.owner == h.host ? &it->second : nullptr;
}

// Same operation payloads as protocol_sync.cpp. Session's ProtocolData is
// private. Use the fixed 775 id and the session's normal framed send path.
net::Bytes bossPacket(uint64_t id, Op op, const BossState &v) {
  net::Writer w;
  w.i64(0x54554646424f5353LL); // "TUFFBOSS" UUID namespace
  w.i64(static_cast<int64_t>(id));
  w.varInt(static_cast<int>(op));
  if (op == Op::Add || op == Op::UpdateName)
    literal(w, borrow(v.title));
  if (op == Op::Add || op == Op::UpdateProgress)
    w.f32(v.progress);
  if (op == Op::Add || op == Op::UpdateStyle) {
    w.varInt(v.color);
    w.varInt(v.overlay);
  }
  if (op == Op::Add || op == Op::UpdateProperties)
    w.u8(static_cast<uint8_t>(v.flags));
  return net::frame(bossEvent, w.data);
}

TpStatus deliver(Game &game, Bar &bar, const std::vector<net::Bytes> &packets) {
  TpStatus status = TP_OK;
  std::erase_if(bar.viewers, [&](const auto &entry) {
    try {
      auto *s = live(game, entry.second);
      if (!s)
        return true;
      for (const auto &packet : packets)
        s->sendSyncedPacket(packet);
      if (s->closedByBackpressure()) {
        if (status == TP_OK) status = TP_BUSY;
        return true;
      }
    } catch (...) {
      status = TP_FAULT;
    }
    return false;
  });
  return status;
}
TpStatus bossCreate(void *ctx, const TpBossBar *v, TpHandle *out) {
  return access(ctx, true, [&](Game &, const std::string &) -> TpStatus {
    if (!out || !validBoss(v)) return TP_INVALID;
    if (nextBar == UINT64_MAX) return TP_BUSY;
    auto owner = reinterpret_cast<uintptr_t>(ctx);
    auto id = ++nextBar;
    bars.emplace(id, Bar{owner, copyBoss(*v), {}});
    *out = {owner, id, bossKind, 0};
    return TP_OK;
  });
}
TpStatus bossUpdate(void *ctx, TpHandle h, const TpBossBar *v) {
  return access(ctx, true, [&](Game &g, const std::string &) -> TpStatus {
    auto *bar = ownedBar(ctx, h);
    if (!bar) return TP_STALE;
    if (!validBoss(v)) return TP_INVALID;
    auto next = copyBoss(*v);
    const auto &old = bar->state;
    std::vector<net::Bytes> packets;
    auto add = [&](Op op) {
      packets.push_back(bossPacket(h.generation, op, next));
    };
    if (old.progress != next.progress) add(Op::UpdateProgress);
    if (old.title != next.title) add(Op::UpdateName);
    if (old.color != next.color || old.overlay != next.overlay) add(Op::UpdateStyle);
    if (old.flags != next.flags) add(Op::UpdateProperties);
    if (packets.empty()) return TP_OK;
    bar->state = std::move(next);
    return deliver(g, *bar, packets);
  });
}
TpStatus bossVisible(void *ctx, TpHandle h, TpHandle viewer, uint32_t show) {
  return write(ctx, viewer, [&](Session &s, Game &, const std::string &) {
    auto *bar = ownedBar(ctx, h);
    if (!bar) return TP_STALE;
    if (show > 1) return TP_INVALID;
    auto &audience = bar->viewers;
    auto it = audience.find(viewer.slot);
    if (it != audience.end() && it->second.generation != viewer.generation) {
      audience.erase(it);
      it = audience.end();
    }
    if ((it != audience.end()) == bool(show)) return TP_OK;
    auto packet = bossPacket(h.generation, show ? Op::Add : Op::Remove, bar->state);
    if (show) audience.emplace(viewer.slot, viewer);
    try {
      s.sendSyncedPacket(packet);
    } catch (...) {
      if (show) audience.erase(viewer.slot);
      throw;
    }
    if (!show) audience.erase(it);
    return TP_OK;
  });
}
TpStatus bossDelete(void *ctx, TpHandle h) {
  return access(ctx, true, [&](Game &g, const std::string &) -> TpStatus {
    auto *bar = ownedBar(ctx, h);
    if (!bar) return TP_STALE;
    auto status = deliver(g, *bar, {bossPacket(h.generation, Op::Remove, bar->state)});
    bars.erase(h.generation);
    return status;
  });
}

template<class F>
TpStatus board(void *ctx, TpString key, bool write, F fn) {
  return access(ctx, write, [&](Game &g, const std::string &) -> TpStatus {
    if (g.worlds().empty()) return TP_NOT_LOADED;
    if (key.size && (!text(key, 64) || view(key).find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._+-:") != View::npos))
      return TP_INVALID;
    return fn(g.worlds().front()->scoreboard(), view(key));
  });
}
TpStatus objective(void *ctx, TpString id, TpString display, uint32_t remove) {
  return board(ctx, id, true, [&](Scoreboard &b, View key) {
    if (key.empty() || remove > 1 || !text(display, 256)) return TP_INVALID;
    if (remove) return b.removeObjective(key) ? TP_OK : TP_NOT_LOADED;
    return b.addObjective(std::string(key), "dummy",
        std::string(display.size ? view(display) : key)) ? TP_OK : TP_CONFLICT;
  });
}
TpStatus displayObjective(void *ctx, uint32_t slot, TpString id) {
  return board(ctx, id, true, [&](Scoreboard &b, View key) {
    if (slot >= uint32_t(DisplaySlot::Count)) return TP_INVALID;
    if (!key.empty() && !b.getObjective(key)) return TP_NOT_LOADED;
    b.setDisplayObjective(DisplaySlot(slot), key);
    return TP_OK;
  });
}
TpStatus score(void *ctx, TpString id, TpString entry, int32_t *out) {
  return board(ctx, id, false, [&](Scoreboard &b, View key) {
    if (key.empty() || !out || !entry.size || !text(entry, 40)) return TP_INVALID;
    auto *s = b.getPlayerScoreInfo(view(entry), key);
    if (!s) return TP_NOT_LOADED;
    *out = s->value;
    return TP_OK;
  });
}
TpStatus setScore(void *ctx, TpString id, TpString entry, const int32_t *value) {
  return board(ctx, id, true, [&](Scoreboard &b, View key) {
    if (key.empty() || !entry.size || !text(entry, 40)) return TP_INVALID;
    auto *o = b.getObjective(key);
    if (!o) return TP_NOT_LOADED;
    if (o->readOnly) return TP_DENIED;
    if (!value) return b.resetScore(view(entry), key) ? TP_OK : TP_NOT_LOADED;
    return b.setScore(view(entry), key, *value) ? TP_OK : TP_CONFLICT;
  });
}
TpStatus team(void *ctx, TpString id, uint32_t remove) {
  return board(ctx, id, true, [&](Scoreboard &b, View key) {
    if (key.empty() || remove > 1) return TP_INVALID;
    if (remove) return b.removePlayerTeam(key) ? TP_OK : TP_NOT_LOADED;
    return b.addPlayerTeam(std::string(key)) ? TP_OK : TP_CONFLICT;
  });
}
TpStatus membership(void *ctx, TpString id, TpString entry, uint32_t leave) {
  return board(ctx, id, true, [&](Scoreboard &b, View key) {
    if (key.empty() || leave > 1 || !entry.size || !text(entry, 40)) return TP_INVALID;
    if (!b.getPlayerTeam(key)) return TP_NOT_LOADED;
    if (leave) return b.removePlayerFromTeam(view(entry), key) ? TP_OK : TP_NOT_LOADED;
    return b.addPlayerToTeam(std::string(view(entry)), key) ? TP_OK : TP_CONFLICT;
  });
}
} // namespace

void releaseServer(Game &game, uint64_t generation) noexcept {
  for (auto it = bars.begin(); it != bars.end();) {
    auto &bar = it->second;
    if (bar.owner != generation) {
      ++it;
      continue;
    }
    try {
      deliver(game, bar, {bossPacket(it->first, Op::Remove, bar.state)});
    } catch (...) {
      // Retirement must still revoke every handle if packet allocation fails.
    }
    it = bars.erase(it);
  }
}

void installServer(TpServerApi &api, Game &) {
  api = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpServerApi)},
         info,
         online,
         findPlayer,
         player,
         broadcast,
         kick,
         mode,
         experience<false>,
         experience<true>,
         food,
         component,
         title,
         sound,
         stopSound,
         particle,
         payload,
         tab,
         tabName,
         commandLevel,
         cooldown, objective, displayObjective, score, setScore, team, membership, dispatchNative,
         bossCreate, bossUpdate, bossVisible, bossDelete, setXp};
}
} // namespace tuff::plugin
