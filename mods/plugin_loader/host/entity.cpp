#include "entity.hpp"
#include "access.hpp"
#include "bridge/action.hpp"
#include "bridge/combat.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>

namespace tuff::plugin {
namespace {
// Neither a persisted UUID nor the network id identifies a registration.
// Track only bodies exposed to plugins. Sweep one weak entry per exposure,
// never scan the world's entity list to resolve an individual handle.
constexpr uint32_t bodyKind = 0x454e5401;
using Key = std::tuple<uint64_t, uint32_t, uint32_t>; // host, id, world
struct Slot {
  std::weak_ptr<Entity> body;
  uint64_t generation;
};
struct Registry {
  std::map<Key, Slot> slots;
  decltype(slots)::iterator sweep = slots.end();
  uint64_t next = 1;

  TpHandle expose(TpHandle world, Entity &e) {
    if (sweep == slots.end()) sweep = slots.begin();
    if (sweep != slots.end()) {
      auto old = sweep++;
      auto p = old->second.body.lock();
      if (!p || p->isRemoved() || uint32_t(p->id) != std::get<1>(old->first))
        slots.erase(old);
    }
    const auto id = static_cast<uint32_t>(e.id);
    auto &slot = slots[{world.host, id, world.slot}];
    if (slot.body.lock().get() != &e) {
      if (!next) throw std::overflow_error("entity handle exhausted");
      slot = {e.weak_from_this(), next++};
    }
    return {world.host, slot.generation, bodyKind, id};
  }
};
thread_local Registry registry;
thread_local PlayerTravelBinding::Transfer transferPlayer;

void retire(TpHandle world, int id) {
  auto it = registry.slots.find({world.host, uint32_t(id), world.slot});
  if (it != registry.slots.end()) it->second.body.reset();
}

bool sameHandle(TpHandle a, TpHandle b) {
  return a.host == b.host && a.kind == b.kind && a.generation == b.generation &&
         a.slot == b.slot;
}

struct Target {
  World *world = nullptr;
  std::shared_ptr<Entity> body;
};

Target resolve(Game &game, TpHandle h) {
  if (h.kind != bodyKind) {
    // TpPlayer.entity is a body revision, not the persistent player identity.
    if (h.kind == 2) {
      struct Lookup { TpHandle body, player; } lookup{h, {}};
      game.players([](void *ctx, const TpPlayer *p) -> TpStatus {
        auto &l = *static_cast<Lookup *>(ctx);
        if (sameHandle(l.body, p->entity)) l.player = p->player;
        return TP_OK;
      }, &lookup);
      h = lookup.player;
    }
    if (auto *s = game.session(h))
      return {&s->world(), s->playerEntity()};
    return {};
  }
  auto &slots = registry.slots;
  for (auto i = slots.lower_bound({h.host, h.slot, 0}); i != slots.end(); ++i) {
    const auto &[host, id, w] = i->first;
    if (host != h.host || id != h.slot) break;
    if (i->second.generation != h.generation || w >= game.worlds().size()) continue;
    auto *world = game.worlds()[w];
    if (!world || game.worldHandle(*world).host != host) return {};
    auto p = i->second.body.lock();
    if (p && world->entitySectionManager().findById(int(id)) == p)
      return {world, std::move(p)};
    return {};
  }
  return {};
}

template<class F>
TpStatus withBody(void *ctx, TpHandle h, bool write, F fn) {
  return access(ctx, write, [&](Game &g, const std::string &) -> TpStatus {
    auto [w, p] = resolve(g, h);
    if (!p || !p->isAlive()) return TP_STALE;
    if (!w->isLoaded(p->blockPosition())) return TP_NOT_LOADED;
    return fn(g, *w, p);
  });
}

TpEntityVec copy(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 vec(TpEntityVec v) { return {v.x, v.y, v.z}; }
bool bounded(TpEntityVec p, double limit) {
  return std::abs(p.x) <= limit && std::abs(p.y) <= limit && std::abs(p.z) <= limit;
}
TpStatus destination(World &w, TpEntityVec p) {
  if (!bounded(p, 30000000) || p.x >= 30000000 || p.z >= 30000000 ||
      p.y < w.minY() || p.y >= w.maxY()) return TP_INVALID;
  if (!w.worldBorder().isWithinBounds(p.x, p.z)) return TP_DENIED;
  return w.isLoaded({int(std::floor(p.x)), int(std::floor(p.y)), int(std::floor(p.z))})
             ? TP_OK : TP_NOT_LOADED;
}
std::string name(TpString s) {
  if (!s.data || !s.size || s.size >= 128) throw std::invalid_argument("id");
  std::string id(s.data, s.size);
  if (id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_./:-") != std::string::npos)
    throw std::invalid_argument("id");
  if (id.find(':') == std::string::npos) id.insert(0, "minecraft:");
  if (id.size() >= 128 || id.front() == ':' || id.back() == ':' || id.find(':') != id.rfind(':'))
    throw std::invalid_argument("id");
  return id;
}

TpStatus snapshot(Game &g, World &w, Entity &e, TpEntitySnapshot *out) {
  if (!out) return TP_INVALID;
  if (!e.isAlive()) return TP_STALE;
  if (!w.isLoaded(e.blockPosition())) return TP_NOT_LOADED;
  if (e.typeName().size() >= sizeof out->type) return TP_SHORT;
  *out = {};
  out->world = g.worldHandle(w);
  out->entity = registry.expose(out->world, e);
  out->id = e.id;
  std::copy(e.uuid.begin(), e.uuid.end(), out->uuid);
  std::copy(e.typeName().begin(), e.typeName().end(), out->type);
  out->position = copy(e.position);
  out->velocity = copy(e.deltaMovement);
  auto b = e.boundingBox();
  out->bounds = {{b.minX, b.minY, b.minZ}, {b.maxX, b.maxY, b.maxZ}};
  out->yaw = e.yaw;
  out->pitch = e.pitch;
  out->fall_distance = e.fallDistance;
  out->age_ticks = e.tickCount;
  out->air = e.airSupply();
  out->frozen_ticks = e.ticksFrozen();
  out->fire_ticks = e.remainingFireTicks;
  out->portal_cooldown = e.portalCooldown;
  if (e.isSilent()) out->flags |= TP_ENTITY_SILENT;
  if (e.isNoGravity()) out->flags |= TP_ENTITY_NO_GRAVITY;
  if (e.isInvulnerable()) out->flags |= TP_ENTITY_INVULNERABLE;
  if (e.hasGlowingTag()) out->flags |= TP_ENTITY_GLOW_TAG;
  if (e.isGlowing()) out->flags |= TP_ENTITY_GLOWING;
  if (e.isInvisible()) out->flags |= TP_ENTITY_INVISIBLE;
  if (e.isOnFire()) out->flags |= TP_ENTITY_BURNING;
  if (e.onGround) out->flags |= TP_ENTITY_GROUNDED;
  if (e.isPassenger()) out->flags |= TP_ENTITY_PASSENGER;
  if (e.isVehicle()) out->flags |= TP_ENTITY_VEHICLE;
  if (e.isPlayer()) out->flags |= TP_ENTITY_PLAYER;
  if (auto *p = dynamic_cast<ServerPlayer *>(&e)) out->player = g.identity(*p);
  if (dynamic_cast<Mob *>(&e)) out->flags |= TP_ENTITY_MOB;
  if (auto *l = dynamic_cast<LivingEntity *>(&e)) {
    out->flags |= TP_ENTITY_LIVING;
    out->health = l->health();
    out->max_health = l->maxHealth();
    out->absorption = l->absorptionAmount();
  }
  return TP_OK;
}

TpStatus TP_CALL get(void *ctx, TpHandle h, TpEntitySnapshot *out) {
  return withBody(ctx, h, false, [&](Game &g, World &w, const auto &p) {
    return snapshot(g, w, *p, out);
  });
}
TpStatus TP_CALL byId(void *ctx, TpHandle wh, int32_t id, TpEntitySnapshot *out) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    auto *w = g.world(wh);
    if (!w) return TP_STALE;
    if (id <= 0 || !out) return TP_INVALID;
    auto p = w->entitySectionManager().findById(id);
    return p ? snapshot(g, *w, *p, out) : TP_STALE;
  });
}
TpStatus TP_CALL byUuid(void *ctx, TpHandle wh, const int32_t *uuid, TpEntitySnapshot *out) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    auto *w = g.world(wh);
    if (!w) return TP_STALE;
    if (!uuid || !out) return TP_INVALID;
    auto p = w->entitySectionManager().findByUuid({uuid[0], uuid[1], uuid[2], uuid[3]});
    return p ? snapshot(g, *w, *p, out) : TP_STALE;
  });
}

TpStatus search(void *ctx, TpHandle wh, const TpEntityBox *box, TpString type,
                TpEntityFn visit, void *user, TpEntityVec center = {}, double radius = 0) {
  return access(ctx, false, [&](Game &g, const std::string &) -> TpStatus {
    auto *w = g.world(wh);
    if (!w) return TP_STALE;
    if (!visit) return TP_INVALID;
    auto filter = type.size ? name(type) : std::string{};
    auto emit = [&](Entity *e) -> TpStatus {
      if (!e || !e->isAlive() || (!filter.empty() && e->typeName() != filter) ||
          (radius && e->distanceToSqr(vec(center)) > radius * radius) ||
          !w->isLoaded(e->blockPosition())) return TP_OK;
      if (w->entitySectionManager().findById(e->id).get() != e) return TP_OK;
      TpEntitySnapshot s;
      auto rc = snapshot(g, *w, *e, &s);
      return rc == TP_OK ? visit(user, &s) : rc;
    };
    if (box) {
      auto a = box->min, b = box->max;
      if (!bounded(a, 30001000) || !bounded(b, 30001000) ||
          !(a.x < b.x && a.y < b.y && a.z < b.z) ||
          b.x-a.x > 512 || b.y-a.y > 512 || b.z-a.z > 512) return TP_INVALID;
      Aabb region{a.x,a.y,a.z,b.x,b.y,b.z};
      if (radius) region = region.inflate(1e-6);
      for (auto *e : w->entitiesIn(region))
        if (auto rc = emit(e); rc != TP_OK) return rc;
    } else {
      for (const auto &p : w->entities)
        if (auto rc = emit(p.get()); rc != TP_OK) return rc;
    }
    return TP_OK;
  });
}
TpStatus TP_CALL query(void *ctx, TpHandle w, const TpEntityBox *b, TpString type,
                       TpEntityFn fn, void *u) {
  return search(ctx, w, b, type, fn, u);
}
TpStatus TP_CALL nearby(void *ctx, TpHandle w, TpEntityVec c, double r, TpString type,
                        TpEntityFn fn, void *u) {
  if (!(r > 0 && r <= 256)) return TP_INVALID;
  TpEntityBox b{{c.x-r,c.y-r,c.z-r},{c.x+r,c.y+r,c.z+r}};
  return search(ctx, w, &b, type, fn, u, c, r);
}

TpStatus TP_CALL summon(void *ctx, TpHandle wh, TpString type, TpEntityVec pos, TpHandle *out) {
  return access(ctx, true, [&](Game &g, const std::string &) -> TpStatus {
    auto *w = g.world(wh);
    if (!w) return TP_STALE;
    if (!out) return TP_INVALID;
    if (auto rc = destination(*w, pos); rc != TP_OK) return rc;
    auto id = name(type);
    if (id == "minecraft:player") return TP_DENIED;
    auto p = createEntityById(*w, id, vec(pos));
    if (!p || p->isPlayer()) return TP_UNSUPPORTED;
    p->setYHeadRot(0);
    if (auto *mob = dynamic_cast<Mob *>(p.get()))
      mob->finalizeSpawn(*w, SpawnGroupData{}, EntitySpawnReason::Command);
    if (!spawnFresh(*w, p, "plugin")) return TP_DENIED;
    if (!p->isAlive()) return TP_STALE;
    *out = registry.expose(wh, *p);
    return TP_OK;
  });
}

TpStatus TP_CALL discard(void *ctx, TpHandle h) {
  return withBody(ctx, h, true, [](Game &, World &w, const auto &p) {
    if (p->isPlayer()) return TP_DENIED;
    w.removeEntity(p);
    return p->isRemoved() ? TP_OK : TP_CONFLICT;
  });
}

TpStatus TP_CALL flags(void *ctx, TpHandle h, uint32_t mask, uint32_t values) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) {
    constexpr uint32_t writable = TP_ENTITY_SILENT | TP_ENTITY_NO_GRAVITY |
        TP_ENTITY_INVULNERABLE | TP_ENTITY_GLOW_TAG | TP_ENTITY_INVISIBLE;
    if (!mask || (mask & ~writable) || (values & ~mask)) return TP_INVALID;
    if (mask & TP_ENTITY_SILENT) p->setSilent(values & TP_ENTITY_SILENT);
    if (mask & TP_ENTITY_NO_GRAVITY) p->setNoGravity(values & TP_ENTITY_NO_GRAVITY);
    if (mask & TP_ENTITY_INVULNERABLE) p->setInvulnerable(values & TP_ENTITY_INVULNERABLE);
    if (mask & TP_ENTITY_GLOW_TAG) p->setGlowingTag(values & TP_ENTITY_GLOW_TAG);
    if (mask & TP_ENTITY_INVISIBLE) p->setInvisible(values & TP_ENTITY_INVISIBLE);
    return TP_OK;
  });
}
TpStatus TP_CALL velocity(void *ctx, TpHandle h, TpEntityVec v) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) {
    if (!bounded(v, 100)) return TP_INVALID;
    p->setDeltaMovement(vec(v));
    ++p->motionRevision;
    p->hurtMarked = true;
    return TP_OK;
  });
}

TpStatus rideSnapshot(Game &g, World &w, Entity &e, TpEntitySnapshot *out) {
  if (w.entitySectionManager().findById(e.id).get() != &e) return TP_STALE;
  return snapshot(g, w, e, out);
}
TpStatus TP_CALL vehicle(void *ctx, TpHandle rider, TpEntitySnapshot *out) {
  return withBody(ctx, rider, false, [&](Game &g, World &w, const auto &p) -> TpStatus {
    if (!out) return TP_INVALID;
    auto parent = p->getVehicle();
    return parent ? rideSnapshot(g, w, *parent, out) : TP_NOT_LOADED;
  });
}
TpStatus TP_CALL passengers(void *ctx, TpHandle h, TpEntityFn visit, void *user) {
  return withBody(ctx, h, false, [&](Game &g, World &w, const auto &p) -> TpStatus {
    if (!visit) return TP_INVALID;
    for (const auto &rider : p->getPassengers()) {
      TpEntitySnapshot seat;
      if (auto rc = rideSnapshot(g, w, *rider, &seat); rc != TP_OK) return rc;
      if (auto rc = visit(user, &seat); rc != TP_OK) return rc;
    }
    return TP_OK;
  });
}
TpStatus TP_CALL mount(void *ctx, TpHandle rider, TpHandle vehicle) {
  return withBody(ctx, rider, true, [&](Game &g, World &w, const auto &p) -> TpStatus {
    auto [level, parent] = resolve(g, vehicle);
    if (!parent || !parent->isAlive()) return TP_STALE;
    if (level != &w || parent == p || p->isPassenger() || p->hasIndirectPassenger(*parent))
      return TP_CONFLICT;
    if (!w.isLoaded(parent->blockPosition())) return TP_NOT_LOADED;
    if (w.hasPendingPortalTransfer(p->id) || w.hasPendingPortalTransfer(parent->id))
      return TP_BUSY;
    return p->startRiding(*parent) ? TP_OK : TP_DENIED;
  });
}
TpStatus TP_CALL dismount(void *ctx, TpHandle rider) {
  return withBody(ctx, rider, true, [](Game &, World &w, const auto &p) -> TpStatus {
    auto parent = p->getVehicle();
    if (!parent) return TP_CONFLICT;
    if (w.entitySectionManager().findById(parent->id) != parent) return TP_STALE;
    if (!w.isLoaded(parent->blockPosition())) return TP_NOT_LOADED;
    if (w.hasPendingPortalTransfer(p->id) || w.hasPendingPortalTransfer(parent->id))
      return TP_BUSY;
    return requestDismount(*p) ? TP_OK : TP_DENIED;
  });
}

TpStatus TP_CALL teleport(void *ctx, TpHandle h, TpHandle wh, TpEntityVec pos,
                          float yaw, float pitch, TpHandle *out) {
  return withBody(ctx, h, true, [&](Game &g, World &w, const auto &p) -> TpStatus {
    auto *dest = g.world(wh);
    if (!dest) return TP_STALE;
    if (!out || !std::isfinite(yaw) || !(pitch >= -90 && pitch <= 90)) return TP_INVALID;
    if (auto rc = destination(*dest, pos); rc != TP_OK) return rc;
    if (p->isPassenger() || p->isVehicle()) return TP_UNSUPPORTED;
    const bool cross = dest != &w;
    net::Session *session = nullptr;
    if (p->isPlayer()) {
      auto *player = dynamic_cast<ServerPlayer *>(p.get());
      if (!player || !(session = g.session(g.identity(*player)))) return TP_UNSUPPORTED;
      if (session->phase() != net::Phase::Play || player->isChangingDimension()) return TP_BUSY;
      if (cross) {
        if (!transferPlayer) return TP_UNSUPPORTED;
        const int height = dest->maxY() - dest->minY();
        if (height < kDimensionMinHeight || (height & 15) || (dest->minY() & 15))
          return TP_UNSUPPORTED;
        if (session->playerId() != p->id || w.entitySectionManager().findById(p->id) != p)
          return TP_STALE;
        if (dest->entitySectionManager().hasId(p->id)) return TP_CONFLICT;
      }
    }
    if (cross && dest->hasEntityUuid(p->uuid)) return TP_CONFLICT;
    if (w.hasPendingPortalTransfer(p->id)) return TP_BUSY;
    Action action(w, p.get(), TP_TELEPORT);
    if (action) {
      action.text = "plugin";
      action.data = dest->dimensionId();
      action.destination = {pos.x, pos.y, pos.z};
      action.flags = cross ? 1u : 0u;
      action.mutableFields = TP_EDIT_DESTINATION;
      if (!action.allow()) return TP_DENIED;
      pos = {action.destination[0], action.destination[1], action.destination[2]};
      if (auto rc = destination(*dest, pos); rc != TP_OK) {
        action.finish(false);
        return rc;
      }
    }
    yaw = std::remainder(yaw, 360.0f);
    const Vec3 before = p->position;
    const int sourceId = p->id;
    if (session && cross) {
      if (!transferPlayer(*p, *dest, vec(pos), yaw, pitch)) {
        action.finish(false);
        return TP_UNSUPPORTED;
      }
      if (&session->world() != dest || dest->entitySectionManager().findById(sourceId) != p ||
          w.entitySectionManager().findById(sourceId) == p) {
        action.finish(false);
        return TP_FAULT;
      }
      (void)g.identity(*static_cast<ServerPlayer *>(p.get())); // advance body revision
    } else if (session) {
      session->teleportPlayer(vec(pos), yaw, pitch);
      p->setDeltaMovement({});
    } else {
      int oldId = p->id;
      if (cross && !w.detachEntityForDimensionTransfer(p)) {
        action.finish(false);
        return TP_CONFLICT;
      }
      p->setPos(vec(pos));
      if (cross && !dest->addEntity(p)) {
        p->setPos(before);
        auto restored = w.addEntityWithId(p, oldId);
        action.finish(false);
        return restored ? TP_CONFLICT : TP_FAULT;
      }
      p->yaw = yaw;
      p->pitch = pitch;
      p->setYHeadRot(yaw);
      p->setOldPosAndRot();
      if (!cross) dest->synchronizeEntityAfterMove(*p, before);
      if (auto *mob = dynamic_cast<Mob *>(p.get()); mob && mob->isAiInitialized())
        mob->navigation().stop();
      if (auto *item = dynamic_cast<ItemEntity *>(p.get())) item->afterTeleport(*dest);
    }
    if (cross) retire(g.worldHandle(w), sourceId);
    p->resetFallDistance();
    *out = p->isAlive() ? registry.expose(wh, *p) : TpHandle{};
    action.finish(true);
    return TP_OK;
  });
}

TpStatus TP_CALL damage(void *ctx, TpHandle h, uint32_t kind, float amount,
                         TpHandle source, TpEntityDamage *out) {
  return withBody(ctx, h, true, [&](Game &g, World &w, const auto &p) -> TpStatus {
    if (!out || !(amount > 0 && amount <= 1000000)) return TP_INVALID;
    Target attacker;
    if (!sameHandle(source, {})) {
      attacker = resolve(g, source);
      if (!attacker.body || !attacker.body->isAlive()) return TP_STALE;
      if (attacker.world != &w) return TP_CONFLICT;
      if (!w.isLoaded(attacker.body->blockPosition())) return TP_NOT_LOADED;
    }
    auto *by = attacker.body.get();
    auto *player = dynamic_cast<ServerPlayer *>(by);
    DamageKind k;
    switch (kind) {
    case TP_DAMAGE_GENERIC: k = DamageKind::Generic; break;
    case TP_DAMAGE_ATTACK:
      if (!dynamic_cast<LivingEntity *>(by)) return TP_INVALID;
      k = player ? DamageKind::PlayerAttack : DamageKind::MobAttack;
      break;
    case TP_DAMAGE_FIRE: k = DamageKind::Fire; break;
    case TP_DAMAGE_LAVA: k = DamageKind::Lava; break;
    case TP_DAMAGE_EXPLOSION: k = DamageKind::Explosion; break;
    case TP_DAMAGE_MAGIC: k = DamageKind::Magic; break;
    case TP_DAMAGE_FALL: k = DamageKind::Fall; break;
    case TP_DAMAGE_DROWN: k = DamageKind::Drown; break;
    case TP_DAMAGE_FREEZE: k = DamageKind::Freeze; break;
    case TP_DAMAGE_LIGHTNING: k = DamageKind::LightningBolt; break;
    case TP_DAMAGE_CACTUS: k = DamageKind::Cactus; break;
    case TP_DAMAGE_PROJECTILE: k = DamageKind::Projectile; break;
    default: return TP_INVALID;
    }
    auto ds = DamageSource::fromKind(k, by, by);
    if (player && player->creative) ds.isCreativePlayer = true;
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    *out = {};
    if (l) {
      out->health_before = l->health();
      out->absorption_before = l->absorptionAmount();
    }
    out->accepted = p->hurtServer(w, ds, amount);
    if (l) {
      out->health_after = l->health();
      out->absorption_after = l->absorptionAmount();
      out->dead = l->isDeadOrDying();
    }
    out->removed = p->isRemoved();
    return TP_OK;
  });
}
TpStatus TP_CALL heal(void *ctx, TpHandle h, float amount) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) {
    if (!(amount > 0 && amount <= 1000000)) return TP_INVALID;
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    if (!l) return TP_UNSUPPORTED;
    // Native heal/ignite dispatch their own events. TP_OK reports dispatch,
    // including a veto or a capped/no-op result, as for damage.
    l->heal(amount);
    return TP_OK;
  });
}
TpStatus TP_CALL ignite(void *ctx, TpHandle h, int32_t ticks) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) {
    if (ticks < 0 || ticks > 32767) return TP_INVALID;
    if (ticks) p->igniteForTicks(ticks);
    else p->clearFire(); // Explicit extinguish is not a combustion attempt.
    return TP_OK;
  });
}

TpStatus TP_CALL attribute(void *ctx, TpHandle h, TpString key, TpEntityAttribute *out) {
  return withBody(ctx, h, false, [&](Game &, World &, const auto &p) {
    if (!out) return TP_INVALID;
    auto id = attributeIdFromName(name(key));
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    if (!l || !id || !l->attributes().hasAttribute(*id)) return TP_UNSUPPORTED;
    auto &map = l->attributes();
    auto &def = attributeDef(*id);
    *out = {map.getBaseValue(*id), map.getValue(*id), def.minValue, def.maxValue, def.defaultValue};
    return TP_OK;
  });
}
TpStatus TP_CALL setBase(void *ctx, TpHandle h, TpString key, double value) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) {
    auto id = attributeIdFromName(name(key));
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    if (!l || !id || !l->attributes().hasAttribute(*id)) return TP_UNSUPPORTED;
    auto &def = attributeDef(*id);
    if (!(value >= def.minValue && value <= def.maxValue)) return TP_INVALID;
    l->attributes().setBaseValue(*id, value);
    return TP_OK;
  });
}

constexpr auto dataKey = "tuff:plugin_data";
TpStatus TP_CALL getData(void *ctx, TpHandle h, char *buf, uint32_t *n) {
  return access(ctx, false, [&](Game &g, const std::string &id) -> TpStatus {
    if (!n) return TP_INVALID;
    auto [world, p] = resolve(g, h);
    if (!p || p->isRemoved()) return TP_STALE;
    const auto *root = p->extraNbt ? p->extraNbt->get(dataKey) : nullptr;
    if (root && !root->isCompound()) return TP_CONFLICT;
    const auto *val = root ? root->get(id) : nullptr;
    if (!val) return TP_NOT_LOADED;
    if (!val->isByteArray() || val->asBytes().size() > 4096) return TP_CONFLICT;
    const auto &bytes = val->asBytes();
    const auto capacity = *n;
    *n = static_cast<uint32_t>(bytes.size());
    if (!buf || capacity < *n) return TP_SHORT;
    if (*n) std::memcpy(buf, bytes.data(), *n);
    return TP_OK;
  });
}
TpStatus TP_CALL putData(void *ctx, TpHandle h, TpString value) {
  return access(ctx, true, [&](Game &g, const std::string &id) -> TpStatus {
    if (value.size > 4096 || (value.size && !value.data)) return TP_INVALID;
    auto [world, p] = resolve(g, h);
    if (!p || !p->isAlive()) return TP_STALE;
    if (!world->isLoaded(p->blockPosition())) return TP_NOT_LOADED;
    auto &extra = p->extraNbt;
    if (extra && !extra->isCompound()) return TP_CONFLICT;
    const auto *old = extra ? extra->get(dataKey) : nullptr;
    if (old && !old->isCompound()) return TP_CONFLICT;
    auto root = old ? *old : nbt::Tag::makeCompound();
    if (auto *entry = root.get(id); entry && !entry->isByteArray()) return TP_CONFLICT;
    if (value.size) {
      std::vector<int8_t> bytes(value.size);
      std::memcpy(bytes.data(), value.data, value.size);
      root.put(id, nbt::Tag::makeByteArray(std::move(bytes)));
    } else {
      if (!root.get(id)) return TP_OK;
      root.erase(id);
    }
    if (!extra) extra = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    // Empty compound overrides the previous player.dat document on deletion.
    extra->put(dataKey, std::move(root));
    return TP_OK;
  });
}
TpStatus TP_CALL effect(void *ctx, TpHandle h, TpString key, TpEffect *out) {
  return withBody(ctx, h, false, [&](Game &, World &, const auto &p) -> TpStatus {
    if (!out) return TP_INVALID;
    auto id = mobEffectIdFromName(name(key));
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    if (!id || !l) return TP_UNSUPPORTED;
    auto *e = l->getEffect(*id);
    if (!e) return TP_NOT_LOADED;
    *out = {e->duration, e->amplifier, e->ambient, e->visible, e->showIcon};
    return TP_OK;
  });
}
TpStatus TP_CALL applyEffect(void *ctx, TpHandle h, TpString key, const TpEffect *e) {
  return withBody(ctx, h, true, [&](Game &, World &, const auto &p) -> TpStatus {
    auto id = mobEffectIdFromName(name(key));
    auto *l = dynamic_cast<LivingEntity *>(p.get());
    if (!id || !l) return TP_UNSUPPORTED;
    if (!e) return l->removeEffect(*id) ? TP_OK : TP_NOT_LOADED;
    if (*id == MobEffectId::InstantHealth || *id == MobEffectId::InstantDamage) return TP_UNSUPPORTED;
    if (e->ticks < -1 || !e->ticks || e->ticks > 20000000 || e->amplifier < 0 ||
        e->amplifier > 255 || e->icon > 1 || e->visible > 1 || e->ambient > 1)
      return TP_INVALID;
    return l->addEffect({*id, e->ticks, e->amplifier, bool(e->ambient),
                         bool(e->visible), bool(e->icon)}) ? TP_OK : TP_CONFLICT;
  });
}
} // namespace

PlayerTravelBinding::PlayerTravelBinding(Transfer transfer) {
  if (transferPlayer) throw std::logic_error("duplicate player travel binding");
  transferPlayer = std::move(transfer);
}
PlayerTravelBinding::~PlayerTravelBinding() { transferPlayer = {}; }

void installEntity(TpEntityApi &api, Game &) {
  api = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpEntityApi)}, get, byId, byUuid, query, summon, discard,
         flags, velocity, teleport, damage, heal, attribute, setBase, ignite, nearby,
         getData, putData, effect, applyEffect, vehicle, passengers, mount, dismount};
}
} // namespace tuff::plugin
