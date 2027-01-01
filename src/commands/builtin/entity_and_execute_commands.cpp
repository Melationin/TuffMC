#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::command {
namespace {

constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
constexpr int kMaxEntityTags = 1024;
constexpr long long kMaxExecuteBlocksArea = 32768;

int resolveMaxExecuteBlocksArea(const Context &ctx,
                                const World *w) noexcept {
  const int raw = ctx.gameRules
                      ? ctx.gameRules->maxBlockModifications
                      : (w ? w->rules.maxBlockModifications
                           : static_cast<int>(kMaxExecuteBlocksArea));
  return std::max(1, raw);
}

float wrapDegrees(float value) noexcept {
  float f = std::fmod(value, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

std::string formatDouble(double value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%f", value);
  return buf;
}

std::string formatFloat(float value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(value));
  return buf;
}

std::string formatUuid(const std::array<std::int32_t, 4> &words) {
  const auto u0 = static_cast<std::uint32_t>(words[0]);
  const auto u1 = static_cast<std::uint32_t>(words[1]);
  const auto u2 = static_cast<std::uint32_t>(words[2]);
  const auto u3 = static_cast<std::uint32_t>(words[3]);
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%04x%08x", u0,
                (u1 >> 16) & 0xFFFFu, u1 & 0xFFFFu, (u2 >> 16) & 0xFFFFu,
                u2 & 0xFFFFu, u3);
  return buf;
}

std::string entityDisplayName(const Entity &entity) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&entity))
    return sp->username;
  if (const auto &cn = entity.customName(); cn.has_value())
    return *cn;
  return std::string(entity.typeName());
}

World *resolveWorld(const Context &ctx, const Source &src) noexcept {
  return src.world ? src.world : ctx.world;
}

bool worldContainsEntity(const World &world, const Entity *entity) noexcept {
  return entity && world.entitySectionManager().findById(entity->id).get() == entity;
}

World *findEntityWorld(const Context &ctx, const Source &src,
                       const Entity *entity) noexcept {
  if (!entity)
    return resolveWorld(ctx, src);
  if (src.world && worldContainsEntity(*src.world, entity))
    return src.world;
  if (ctx.world && ctx.world != src.world &&
      worldContainsEntity(*ctx.world, entity)) {
    return ctx.world;
  }
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world && worldContainsEntity(*lvl->world, entity))
        return lvl->world.get();
    }
  }
  return resolveWorld(ctx, src);
}

World *findWorldByDimension(const Context &ctx, const Source &src,
                            std::string_view dimId) {
  std::string norm;
  try {
    norm = normalizeDimensionId(dimId);
  } catch (...) {
    return nullptr;
  }
  if (ctx.worlds) {
    if (auto *lvl = ctx.worlds->find(norm); lvl && lvl->world)
      return lvl->world.get();
  }
  if (src.world && src.world->dimensionId() == norm)
    return src.world;
  if (ctx.world && ctx.world->dimensionId() == norm)
    return ctx.world;
  return nullptr;
}

std::pair<float, float> computeFacing(Vec3 from, Vec3 to) noexcept {
  const double xd = to.x - from.x;
  const double yd = to.y - from.y;
  const double zd = to.z - from.z;
  const double sd = std::sqrt(xd * xd + zd * zd);
  const float pitch =
      wrapDegrees(static_cast<float>(-(std::atan2(yd, sd) * kRadToDeg)));
  const float yaw =
      wrapDegrees(static_cast<float>(std::atan2(zd, xd) * kRadToDeg) - 90.0f);
  return {yaw, pitch};
}

bool isInSpawnableBounds(Vec3 pos) noexcept {
  const int bx = static_cast<int>(std::floor(pos.x));
  const int by = static_cast<int>(std::floor(pos.y));
  const int bz = static_cast<int>(std::floor(pos.z));
  return by >= -20000000 && by < 20000000 && bx >= -30000000 &&
         bx < 30000000 && bz >= -30000000 && bz < 30000000;
}

// ---------------------------------------------------------------------------
// 1. /teleport & /tp
// ---------------------------------------------------------------------------

struct TeleportLookAt {
  bool hasPos = false;
  Vec3 pos{};
  Entity *entity = nullptr;
  EntityAnchor anchor = EntityAnchor::Feet;
};

bool performSingleTeleport(const Context &ctx, Source &src, Entity &target,
                           World *destWorld, Vec3 destPos, float yaw,
                           float pitch, const TeleportLookAt *lookAt,
                           SwizzleMask relativeDelta) {
  if (!isInSpawnableBounds(destPos)) {
    src.failure("commands.teleport.invalidPosition");
    return false;
  }
  World *oldWorld = findEntityWorld(ctx, src, &target);
  World *effectiveWorld = destWorld ? destWorld : oldWorld;

  float finalYaw = wrapDegrees(yaw);
  float finalPitch = wrapDegrees(pitch);
  if (lookAt) {
    const Vec3 from =
        src.anchorEyes ? (destPos + Vec3{0.0, target.eyeHeight(), 0.0})
                       : destPos;
    const Vec3 to = lookAt->hasPos
                        ? lookAt->pos
                        : (lookAt->anchor == EntityAnchor::Eyes
                               ? lookAt->entity->eyePosition()
                               : lookAt->entity->position);
    std::tie(finalYaw, finalPitch) = computeFacing(from, to);
  }

  // Entity.teleportTo supplies Vec3.ZERO. PositionMoveRotation adds back
  // just the relative velocity components, even on a dimension change.
  const Vec3 old = target.deltaMovement;
  target.setDeltaMovement(relativeDelta.hasX() ? old.x : 0.0,
                          relativeDelta.hasY() ? old.y : 0.0,
                          relativeDelta.hasZ() ? old.z : 0.0);
  if (ctx.teleportEntity && effectiveWorld) {
    ctx.teleportEntity(target, *effectiveWorld, destPos, finalYaw, finalPitch,
                       relativeDelta);
  } else {
    if (oldWorld && effectiveWorld && oldWorld != effectiveWorld) {
      auto owned = oldWorld->entitySectionManager().findById(target.id);
      if (owned.get() == &target) {
        prepareEntityDimensionTransfer(*oldWorld, *owned);
        if (oldWorld->detachEntityForDimensionTransfer(owned))
          effectiveWorld->addEntity(std::move(owned));
      }
    }
    const Vec3 prevPos = target.position;
    target.setPos(destPos);
    target.yaw = finalYaw;
    target.pitch = finalPitch;
    target.setYHeadRot(finalYaw);
    target.setOldPosAndRot();
    if (effectiveWorld) {
      effectiveWorld->synchronizeEntityAfterMove(target, prevPos);
      if (auto *item = dynamic_cast<ItemEntity *>(&target))
        item->afterTeleport(*effectiveWorld);
    }
  }

  if (!(target.isLiving() && target.isFallFlying())) {
    target.deltaMovement.y = 0.0;
    target.onGround = true;
  }
  if (target.deltaMovement.x != old.x || target.deltaMovement.y != old.y ||
      target.deltaMovement.z != old.z)
    ++target.motionRevision;
  return true;
}

int teleportToEntity(const Context &ctx, Source &src,
                     const std::vector<Entity *> &targets, Entity *dest) {
  if (targets.empty()) {
    src.failure("argument.entity.notfound.entity");
    return 0;
  }
  if (!dest) {
    src.failure("argument.entity.notfound.entity");
    return 0;
  }
  World *destWorld = findEntityWorld(ctx, src, dest);
  for (Entity *e : targets) {
    if (!performSingleTeleport(ctx, src, *e, destWorld, dest->position,
                               dest->yaw, dest->pitch, nullptr, {})) {
      return 0;
    }
  }
  if (targets.size() == 1) {
    src.success("commands.teleport.success.entity.single",
                {entityDisplayName(*targets.front()), entityDisplayName(*dest)},
                true);
  } else {
    src.success("commands.teleport.success.entity.multiple",
                {std::to_string(targets.size()), entityDisplayName(*dest)},
                true);
  }
  return static_cast<int>(targets.size());
}

int teleportToPos(const Context &ctx, Source &src,
                  const std::vector<Entity *> &targets,
                  const Coordinates &location,
                  const RotationCoord *rotation,
                  const TeleportLookAt *lookAt) {
  if (targets.empty()) {
    src.failure("argument.entity.notfound.entity");
    return 0;
  }
  World *destWorld = resolveWorld(ctx, src);
  const Vec3 destPos = location.resolve(src);
  // TeleportCommand.getRelatives and LocalCoordinates.is[XYZ]Relative.
  SwizzleMask relativeDelta;
  if (location.local || location.x.relative)
    relativeDelta.mask |= SwizzleMask::kX;
  if (location.local || location.y.relative)
    relativeDelta.mask |= SwizzleMask::kY;
  if (location.local || location.z.relative)
    relativeDelta.mask |= SwizzleMask::kZ;
  std::optional<std::pair<float, float>> resolvedRot;
  if (rotation)
    resolvedRot = rotation->resolve(src);

  for (Entity *e : targets) {
    const float yaw = resolvedRot ? resolvedRot->first : e->yaw;
    const float pitch = resolvedRot ? resolvedRot->second : e->pitch;
    if (!performSingleTeleport(ctx, src, *e, destWorld, destPos, yaw, pitch,
                               lookAt, relativeDelta)) {
      return 0;
    }
  }
  if (targets.size() == 1) {
    src.success("commands.teleport.success.location.single",
                {entityDisplayName(*targets.front()), formatDouble(destPos.x),
                 formatDouble(destPos.y), formatDouble(destPos.z)},
                true);
  } else {
    src.success("commands.teleport.success.location.multiple",
                {std::to_string(targets.size()), formatDouble(destPos.x),
                 formatDouble(destPos.y), formatDouble(destPos.z)},
                true);
  }
  return static_cast<int>(targets.size());
}

// ---------------------------------------------------------------------------
// 3. /damage
// ---------------------------------------------------------------------------

const std::map<std::string, int> &damageTypeRegistryValues() {
  static const std::map<std::string, int> kTypes = {
      {"minecraft:arrow", 0},
      {"minecraft:bad_respawn_point", 1},
      {"minecraft:cactus", 2},
      {"minecraft:campfire", 3},
      {"minecraft:cramming", 4},
      {"minecraft:dragon_breath", 5},
      {"minecraft:drown", 6},
      {"minecraft:dry_out", 7},
      {"minecraft:ender_pearl", 8},
      {"minecraft:explosion", 9},
      {"minecraft:fall", 10},
      {"minecraft:falling_anvil", 11},
      {"minecraft:falling_block", 12},
      {"minecraft:falling_stalactite", 13},
      {"minecraft:fireball", 14},
      {"minecraft:fireworks", 15},
      {"minecraft:fly_into_wall", 16},
      {"minecraft:freeze", 17},
      {"minecraft:generic", 18},
      {"minecraft:generic_kill", 19},
      {"minecraft:hot_floor", 20},
      {"minecraft:in_fire", 21},
      {"minecraft:in_wall", 22},
      {"minecraft:indirect_magic", 23},
      {"minecraft:lava", 24},
      {"minecraft:lightning_bolt", 25},
      {"minecraft:mace_smash", 26},
      {"minecraft:magic", 27},
      {"minecraft:mob_attack", 28},
      {"minecraft:mob_attack_no_aggro", 29},
      {"minecraft:mob_projectile", 30},
      {"minecraft:on_fire", 31},
      {"minecraft:out_of_world", 32},
      {"minecraft:outside_border", 33},
      {"minecraft:player_attack", 34},
      {"minecraft:player_explosion", 35},
      {"minecraft:sonic_boom", 36},
      {"minecraft:spear", 37},
      {"minecraft:spit", 38},
      {"minecraft:stalagmite", 39},
      {"minecraft:starve", 40},
      {"minecraft:sting", 41},
      {"minecraft:sweet_berry_bush", 42},
      {"minecraft:thorns", 43},
      {"minecraft:thrown", 44},
      {"minecraft:trident", 45},
      {"minecraft:unattributed_fireball", 46},
      {"minecraft:wind_charge", 47},
      {"minecraft:wither", 48},
      {"minecraft:wither_skull", 49},
  };
  return kTypes;
}

DamageKind mapDamageKind(std::string_view id) noexcept {
  if (id == "minecraft:arrow" || id == "minecraft:mob_projectile" ||
      id == "minecraft:spit" || id == "minecraft:thrown" ||
      id == "minecraft:trident" || id == "minecraft:wind_charge" ||
      id == "minecraft:fireball" || id == "minecraft:unattributed_fireball" ||
      id == "minecraft:wither_skull") {
    return DamageKind::Projectile;
  }
  if (id == "minecraft:in_fire" || id == "minecraft:campfire")
    return DamageKind::Fire;
  if (id == "minecraft:on_fire")
    return DamageKind::OnFire;
  if (id == "minecraft:hot_floor")
    return DamageKind::HotFloor;
  if (id == "minecraft:lava")
    return DamageKind::Lava;
  if (id == "minecraft:explosion" || id == "minecraft:player_explosion" ||
      id == "minecraft:bad_respawn_point" || id == "minecraft:fireworks") {
    return DamageKind::Explosion;
  }
  if (id == "minecraft:falling_block")
    return DamageKind::FallingBlock;
  if (id == "minecraft:falling_anvil")
    return DamageKind::Anvil;
  if (id == "minecraft:falling_stalactite")
    return DamageKind::FallingStalactite;
  if (id == "minecraft:sonic_boom")
    return DamageKind::SonicBoom;
  if (id == "minecraft:indirect_magic")
    return DamageKind::IndirectMagic;
  if (id == "minecraft:magic" || id == "minecraft:dragon_breath") {
    return DamageKind::Magic;
  }
  if (id == "minecraft:fly_into_wall")
    return DamageKind::FlyIntoWall;
  if (id == "minecraft:fall" || id == "minecraft:stalagmite") {
    return DamageKind::Fall;
  }
  if (id == "minecraft:ender_pearl")
    return DamageKind::EnderPearl;
  if (id == "minecraft:mace_smash")
    return DamageKind::MaceSmash;
  if (id == "minecraft:player_attack" || id == "minecraft:spear") {
    return DamageKind::PlayerAttack;
  }
  if (id == "minecraft:sting")
    return DamageKind::Sting;
  if (id == "minecraft:mob_attack" || id == "minecraft:mob_attack_no_aggro") {
    return DamageKind::MobAttack;
  }
  if (id == "minecraft:cramming")
    return DamageKind::Cramming;
  if (id == "minecraft:dry_out")
    return DamageKind::DryOut;
  if (id == "minecraft:drown")
    return DamageKind::Drown;
  if (id == "minecraft:freeze")
    return DamageKind::Freeze;
  if (id == "minecraft:starve")
    return DamageKind::Starve;
  if (id == "minecraft:cactus")
    return DamageKind::Cactus;
  if (id == "minecraft:sweet_berry_bush")
    return DamageKind::SweetBerryBush;
  if (id == "minecraft:in_wall")
    return DamageKind::InWall;
  if (id == "minecraft:outside_border")
    return DamageKind::OutOfBorder;
  if (id == "minecraft:out_of_world")
    return DamageKind::FellOutOfWorld;
  if (id == "minecraft:wither")
    return DamageKind::Wither;
  if (id == "minecraft:generic_kill")
    return DamageKind::GenericKill;
  if (id == "minecraft:lightning_bolt")
    return DamageKind::LightningBolt;
  if (id == "minecraft:thorns")
    return DamageKind::Thorns;
  return DamageKind::Generic;
}

int executeDamage(const Context &ctx, Source &src, const CommandContext &cc,
                  bool withType, bool withAt, bool withBy, bool withFrom) {
  CommandSyntaxError err;
  Entity *target = cc.getSelector("target").findSingleEntity(ctx, src, &err);
  if (!target) {
    src.failure(err.key.empty() ? "argument.entity.notfound.entity" : err.key,
                err.args);
    return 0;
  }
  World *targetWorld = findEntityWorld(ctx, src, target);
  if (!targetWorld) {
    src.failure("commands.damage.invulnerable");
    return 0;
  }

  const float amount = cc.getFloat("amount");
  const DamageKind kind =
      withType ? mapDamageKind(cc.getString("damageType")) : DamageKind::Generic;

  Entity *direct = nullptr;
  Entity *causing = nullptr;
  std::optional<Vec3> atPos;

  if (withAt) {
    atPos = cc.getCoords("location").resolve(src);
  }
  if (withBy) {
    direct = cc.getSelector("entity").findSingleEntity(ctx, src, &err);
    if (!direct) {
      src.failure(err.key.empty() ? "argument.entity.notfound.entity" : err.key,
                  err.args);
      return 0;
    }
    causing = direct;
    if (withFrom) {
      causing = cc.getSelector("cause").findSingleEntity(ctx, src, &err);
      if (!causing) {
        src.failure(
            err.key.empty() ? "argument.entity.notfound.entity" : err.key,
            err.args);
        return 0;
      }
    }
  }

  DamageSource ds = DamageSource::fromKind(
      kind, causing, direct, atPos, withType ? cc.getString("damageType") : "");
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(causing);
      sp && sp->creative) {
    ds.isCreativePlayer = true;
  }

  if (target->hurtServer(*targetWorld, ds, amount)) {
    src.success("commands.damage.success",
                {formatFloat(amount), entityDisplayName(*target)}, true);
    return 1;
  }
  src.failure("commands.damage.invulnerable");
  return 0;
}

// ---------------------------------------------------------------------------
// 5. /clear
// ---------------------------------------------------------------------------

int executeClear(Source &src, const std::vector<ServerPlayer *> &players,
                 const ItemPredicateInput *predicate, int maxCount) {
  if (players.empty()) {
    src.failure("argument.entity.notfound.player");
    return 0;
  }

  int total = 0;
  for (ServerPlayer *player : players) {
    int remaining = maxCount;
    for (int slot = 0; slot < 41; ++slot) {
      if (maxCount > 0 && remaining == 0)
        break;
      const ItemStack &cur = player->getInventoryItem(slot);
      if (cur.empty())
        continue;
      if (predicate && !predicate->matches(cur))
        continue;

      if (maxCount == 0) {
        total += cur.count;
        continue;
      }
      if (remaining < 0) {
        total += cur.count;
        player->setInventoryItem(slot, ItemStack{});
      } else if (remaining > 0) {
        const int take = std::min(cur.count, remaining);
        total += take;
        remaining -= take;
        if (take >= cur.count) {
          player->setInventoryItem(slot, ItemStack{});
        } else {
          ItemStack updated = cur;
          updated.count -= take;
          player->setInventoryItem(slot, std::move(updated));
        }
      }
    }
  }

  if (total == 0) {
    if (players.size() == 1)
      src.failure("clear.failed.single", {players.front()->username});
    else
      src.failure("clear.failed.multiple", {std::to_string(players.size())});
    return 0;
  }

  if (maxCount == 0) {
    if (players.size() == 1) {
      src.success("commands.clear.test.single",
                  {std::to_string(total), players.front()->username}, true);
    } else {
      src.success("commands.clear.test.multiple",
                  {std::to_string(total), std::to_string(players.size())},
                  true);
    }
  } else if (players.size() == 1) {
    src.success("commands.clear.success.single",
                {std::to_string(total), players.front()->username}, true);
  } else {
    src.success("commands.clear.success.multiple",
                {std::to_string(total), std::to_string(players.size())}, true);
  }
  return total;
}

// ---------------------------------------------------------------------------
// 6. /experience & /xp
// ---------------------------------------------------------------------------

enum class XpUnit { Points, Levels };

int addExperience(const Context &ctx, Source &src, const CommandContext &cc,
                  XpUnit unit) {
  auto players = cc.getSelector("target").findPlayers(ctx, src);
  if (players.empty()) {
    src.failure("argument.entity.notfound.player");
    return 0;
  }
  const int amount = cc.getInt("amount");
  for (ServerPlayer *p : players) {
    if (unit == XpUnit::Points)
      p->giveExperiencePoints(amount);
    else
      p->giveExperienceLevels(amount);
  }
  const char *unitName = (unit == XpUnit::Points) ? "points" : "levels";
  if (players.size() == 1) {
    src.success(std::string("commands.experience.add.") + unitName +
                    ".success.single",
                {std::to_string(amount), players.front()->username}, true);
  } else {
    src.success(std::string("commands.experience.add.") + unitName +
                    ".success.multiple",
                {std::to_string(amount), std::to_string(players.size())}, true);
  }
  return static_cast<int>(players.size());
}

int setExperience(const Context &ctx, Source &src, const CommandContext &cc,
                  XpUnit unit) {
  auto players = cc.getSelector("target").findPlayers(ctx, src);
  if (players.empty()) {
    src.failure("argument.entity.notfound.player");
    return 0;
  }
  const int amount = cc.getInt("amount");
  int successCount = 0;
  for (ServerPlayer *p : players) {
    if (unit == XpUnit::Points) {
      const int needed = p->getXpNeededForNextLevel();
      if (amount >= needed)
        continue;
      const float limit = static_cast<float>(needed);
      const float maxProg = (limit - 1.0f) / limit;
      const float nextProg =
          std::clamp(static_cast<float>(amount) / limit, 0.0f, maxProg);
      if (nextProg != p->experienceProgress) {
        p->experienceProgress = nextProg;
        if (p->onExperienceChanged)
          p->onExperienceChanged();
      }
      ++successCount;
    } else {
      if (amount != p->experienceLevel) {
        p->experienceLevel = amount;
        if (p->onExperienceChanged)
          p->onExperienceChanged();
      }
      ++successCount;
    }
  }
  if (successCount == 0) {
    src.failure("commands.experience.set.points.invalid");
    return 0;
  }
  const char *unitName = (unit == XpUnit::Points) ? "points" : "levels";
  if (players.size() == 1) {
    src.success(std::string("commands.experience.set.") + unitName +
                    ".success.single",
                {std::to_string(amount), players.front()->username}, true);
  } else {
    src.success(std::string("commands.experience.set.") + unitName +
                    ".success.multiple",
                {std::to_string(amount), std::to_string(players.size())}, true);
  }
  return static_cast<int>(players.size());
}

int queryExperience(const Context &ctx, Source &src, const CommandContext &cc,
                    XpUnit unit) {
  CommandSyntaxError err;
  ServerPlayer *target =
      cc.getSelector("target").findSinglePlayer(ctx, src, &err);
  if (!target) {
    src.failure(err.key.empty() ? "argument.entity.notfound.player" : err.key,
                err.args);
    return 0;
  }
  int result = 0;
  if (unit == XpUnit::Points) {
    result = static_cast<int>(
        std::floor(target->experienceProgress *
                   static_cast<float>(target->getXpNeededForNextLevel())));
  } else {
    result = target->experienceLevel;
  }
  const char *unitName = (unit == XpUnit::Points) ? "points" : "levels";
  src.success(std::string("commands.experience.query.") + unitName,
              {target->username, std::to_string(result)}, false);
  return result;
}

// ---------------------------------------------------------------------------
// 10. /execute helpers
// ---------------------------------------------------------------------------

bool blockEntityNbtEquals(const BlockEntity &a, const BlockEntity &b) {
  if (a.type != b.type)
    return false;
  nbt::Tag ta = saveBlockEntityWithId(a);
  nbt::Tag tb = saveBlockEntityWithId(b);
  for (const char *k : {"x", "y", "z"}) {
    ta.erase(k);
    tb.erase(k);
  }
  return compareNbt(ta, tb, false) && compareNbt(tb, ta, false);
}

std::optional<int> checkExecuteBlocks(const Context &ctx, const Source &src,
                                      Pos startPos, Pos endPos, Pos destPos,
                                      bool skipAir, bool &outTooBig,
                                      long long &outArea) {
  outTooBig = false;
  outArea = 0;
  World *w = resolveWorld(ctx, src);
  if (!w)
    return std::nullopt;

  const int minX = std::min(startPos.x, endPos.x);
  const int minY = std::min(startPos.y, endPos.y);
  const int minZ = std::min(startPos.z, endPos.z);
  const int maxX = std::max(startPos.x, endPos.x);
  const int maxY = std::max(startPos.y, endPos.y);
  const int maxZ = std::max(startPos.z, endPos.z);

  const long long spanX = static_cast<long long>(maxX) - minX + 1;
  const long long spanY = static_cast<long long>(maxY) - minY + 1;
  const long long spanZ = static_cast<long long>(maxZ) - minZ + 1;
  outArea = spanX * spanY * spanZ;
  if (outArea > resolveMaxExecuteBlocksArea(ctx, w)) {
    outTooBig = true;
    return std::nullopt;
  }

  const int ox = destPos.x - minX;
  const int oy = destPos.y - minY;
  const int oz = destPos.z - minZ;

  int count = 0;
  for (int z = minZ; z <= maxZ; ++z) {
    for (int y = minY; y <= maxY; ++y) {
      for (int x = minX; x <= maxX; ++x) {
        const Pos sp{x, y, z};
        const Pos dp{x + ox, y + oy, z + oz};
        if (!w->isLoaded(sp) || !w->isLoaded(dp))
          return std::nullopt;
        const BlockState sb = w->getBlock(sp);
        if (skipAir && sb.is(Blocks::AIR))
          continue;
        const BlockState db = w->getBlock(dp);
        if (sb != db)
          return std::nullopt;
        const auto sbe = w->getBlockEntity(sp);
        if (sbe) {
          const auto dbe = w->getBlockEntity(dp);
          if (!dbe || !blockEntityNbtEquals(*sbe, *dbe))
            return std::nullopt;
        }
        ++count;
      }
    }
  }
  return count;
}

template <class Pred>
ArgumentBuilder makeConditional(const Node &execRoot, ArgumentBuilder arg,
                                bool expected, Pred pred) {
  return std::move(arg)
      .fork(execRoot,
            [expected, pred](const Context &ctx, const Source &src,
                             const CommandContext &cc) -> std::vector<Source> {
              if (pred(ctx, src, cc) == expected)
                return {src};
              return {};
            })
      .executes([expected, pred](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
        if (pred(ctx, src, cc) == expected) {
          src.success("commands.execute.conditional.pass", {}, false);
          return 1;
        }
        src.failure("commands.execute.conditional.fail");
        return 0;
      });
}

LiteralBuilder makeBlocksSubBranch(const Node &execRoot, const char *modeName,
                                   bool expected, bool skipAir) {
  return literal(modeName)
      .fork(execRoot,
            [expected, skipAir](const Context &ctx, const Source &src,
                                const CommandContext &cc)
                -> std::vector<Source> {
              bool tooBig = false;
              long long area = 0;
              const auto res = checkExecuteBlocks(
                  ctx, src, cc.getCoords("start").resolveBlockPos(src),
                  cc.getCoords("end").resolveBlockPos(src),
                  cc.getCoords("destination").resolveBlockPos(src), skipAir,
                  tooBig, area);
              if (tooBig)
                return {};
              if (res.has_value() == expected)
                return {src};
              return {};
            })
      .executes([expected, skipAir](const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
        bool tooBig = false;
        long long area = 0;
        const auto res = checkExecuteBlocks(
            ctx, src, cc.getCoords("start").resolveBlockPos(src),
            cc.getCoords("end").resolveBlockPos(src),
            cc.getCoords("destination").resolveBlockPos(src), skipAir, tooBig,
            area);
        if (tooBig) {
          World *w = resolveWorld(ctx, src);
          src.failure("commands.execute.blocks.toobig",
                      {std::to_string(resolveMaxExecuteBlocksArea(ctx, w)),
                       std::to_string(area)});
          return 0;
        }
        if (expected) {
          if (res.has_value()) {
            src.success("commands.execute.conditional.pass_count",
                        {std::to_string(*res)}, false);
            return *res;
          }
          src.failure("commands.execute.conditional.fail");
          return 0;
        }
        if (!res.has_value()) {
          src.success("commands.execute.conditional.pass", {}, false);
          return 1;
        }
        src.failure("commands.execute.conditional.fail_count",
                    {std::to_string(*res)});
        return 0;
      });
}

std::string normalizeExecResourceId(std::string_view raw) {
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  return std::string("minecraft:") + std::string(raw);
}

Entity *findEntityByUuidInContext(const Context &ctx, const Source &src,
                                  const std::array<std::int32_t, 4> &uuid) {
  auto scanWorld = [&](World *w) -> Entity * {
    if (!w)
      return nullptr;
    return w->entitySectionManager().findByUuid(uuid).get();
  };
  if (Entity *e = scanWorld(src.world))
    return e;
  if (ctx.world != src.world) {
    if (Entity *e = scanWorld(ctx.world))
      return e;
  }
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world) {
        if (Entity *e = scanWorld(lvl->world.get()))
          return e;
      }
    }
  }
  return nullptr;
}

struct ExecuteSlotSpec {
  enum class Kind : std::uint8_t {
    Container,
    Hotbar,
    Inventory,
    Armor,
    Weapon,
    EnderChest,
    Contents,
    Saddle,
    Horse,
    HorseChest,
    MobInventory,
    PlayerCursor,
    PlayerCrafting,
  };
  Kind kind = Kind::Container;
  int index = 0;
  EquipmentSlot equipmentSlot = EquipmentSlot::MainHand;
};

std::vector<ExecuteSlotSpec> resolveExecuteSlotSpec(std::string_view token) {
  std::vector<ExecuteSlotSpec> out;
  auto pushIndexedRange = [&](int maxIdx, ExecuteSlotSpec::Kind kind) {
    out.reserve(static_cast<std::size_t>(maxIdx + 1));
    for (int i = 0; i <= maxIdx; ++i) {
      ExecuteSlotSpec s;
      s.kind = kind;
      s.index = i;
      out.push_back(s);
    }
  };
  auto parseSingleIndex = [&](std::string_view prefix, int minV, int maxV,
                              ExecuteSlotSpec::Kind kind) -> bool {
    if (!token.starts_with(prefix))
      return false;
    const std::string_view rest = token.substr(prefix.size());
    int val = -1;
    auto [ptr, ec] =
        std::from_chars(rest.data(), rest.data() + rest.size(), val);
    if (ec != std::errc() || ptr != rest.data() + rest.size() || val < minV ||
        val > maxV) {
      return false;
    }
    ExecuteSlotSpec s;
    s.kind = kind;
    s.index = val;
    out.push_back(s);
    return true;
  };
  if (token == "container.*") {
    pushIndexedRange(53, ExecuteSlotSpec::Kind::Container);
    return out;
  }
  if (token == "hotbar.*") {
    pushIndexedRange(8, ExecuteSlotSpec::Kind::Hotbar);
    return out;
  }
  if (token == "inventory.*") {
    pushIndexedRange(26, ExecuteSlotSpec::Kind::Inventory);
    return out;
  }
  if (token == "enderchest.*") {
    pushIndexedRange(26, ExecuteSlotSpec::Kind::EnderChest);
    return out;
  }
  if (token == "horse.*") {
    pushIndexedRange(14, ExecuteSlotSpec::Kind::Horse);
    return out;
  }
  if (token == "player.crafting.*") {
    pushIndexedRange(3, ExecuteSlotSpec::Kind::PlayerCrafting);
    return out;
  }
  if (token == "villager.*" || token == "mob.inventory.*") {
    pushIndexedRange(7, ExecuteSlotSpec::Kind::MobInventory);
    return out;
  }
  if (token == "armor.*") {
    for (const EquipmentSlot eq :
         {EquipmentSlot::Head, EquipmentSlot::Chest, EquipmentSlot::Legs,
          EquipmentSlot::Feet, EquipmentSlot::Body}) {
      ExecuteSlotSpec s;
      s.kind = ExecuteSlotSpec::Kind::Armor;
      s.equipmentSlot = eq;
      out.push_back(s);
    }
    return out;
  }
  if (token == "weapon.*") {
    for (const auto &[eq, idx] :
         {std::pair{EquipmentSlot::MainHand, 0},
          std::pair{EquipmentSlot::OffHand, 1}}) {
      ExecuteSlotSpec s;
      s.kind = ExecuteSlotSpec::Kind::Weapon;
      s.equipmentSlot = eq;
      s.index = idx;
      out.push_back(s);
    }
    return out;
  }
  if (parseSingleIndex("container.", 0, 53, ExecuteSlotSpec::Kind::Container) ||
      parseSingleIndex("hotbar.", 0, 8, ExecuteSlotSpec::Kind::Hotbar) ||
      parseSingleIndex("inventory.", 0, 26, ExecuteSlotSpec::Kind::Inventory) ||
      parseSingleIndex("enderchest.", 0, 26,
                       ExecuteSlotSpec::Kind::EnderChest) ||
      parseSingleIndex("horse.", 0, 14, ExecuteSlotSpec::Kind::Horse) ||
      parseSingleIndex("player.crafting.", 0, 3,
                       ExecuteSlotSpec::Kind::PlayerCrafting) ||
      parseSingleIndex("villager.", 0, 7,
                       ExecuteSlotSpec::Kind::MobInventory) ||
      parseSingleIndex("mob.inventory.", 0, 7,
                       ExecuteSlotSpec::Kind::MobInventory)) {
    return out;
  }
  ExecuteSlotSpec single;
  if (token == "weapon" || token == "weapon.mainhand") {
    single.kind = ExecuteSlotSpec::Kind::Weapon;
    single.equipmentSlot = EquipmentSlot::MainHand;
    out.push_back(single);
  } else if (token == "weapon.offhand") {
    single.kind = ExecuteSlotSpec::Kind::Weapon;
    single.equipmentSlot = EquipmentSlot::OffHand;
    single.index = 1;
    out.push_back(single);
  } else if (token == "armor.feet") {
    single.kind = ExecuteSlotSpec::Kind::Armor;
    single.equipmentSlot = EquipmentSlot::Feet;
    out.push_back(single);
  } else if (token == "armor.legs") {
    single.kind = ExecuteSlotSpec::Kind::Armor;
    single.equipmentSlot = EquipmentSlot::Legs;
    out.push_back(single);
  } else if (token == "armor.chest") {
    single.kind = ExecuteSlotSpec::Kind::Armor;
    single.equipmentSlot = EquipmentSlot::Chest;
    out.push_back(single);
  } else if (token == "armor.head") {
    single.kind = ExecuteSlotSpec::Kind::Armor;
    single.equipmentSlot = EquipmentSlot::Head;
    out.push_back(single);
  } else if (token == "armor.body") {
    single.kind = ExecuteSlotSpec::Kind::Armor;
    single.equipmentSlot = EquipmentSlot::Body;
    out.push_back(single);
  } else if (token == "saddle") {
    single.kind = ExecuteSlotSpec::Kind::Saddle;
    single.equipmentSlot = EquipmentSlot::Saddle;
    out.push_back(single);
  } else if (token == "contents") {
    single.kind = ExecuteSlotSpec::Kind::Contents;
    out.push_back(single);
  } else if (token == "horse.chest") {
    single.kind = ExecuteSlotSpec::Kind::HorseChest;
    out.push_back(single);
  } else if (token == "player.cursor") {
    single.kind = ExecuteSlotSpec::Kind::PlayerCursor;
    out.push_back(single);
  }
  return out;
}

bool readSlotForExecuteItems(Entity &entity, const ExecuteSlotSpec &slot,
                             ItemStack &out) {
  if (entity.isPlayer()) {
    auto &player = static_cast<ServerPlayer &>(entity);
    switch (slot.kind) {
    case ExecuteSlotSpec::Kind::Hotbar:
      if (slot.index < 0 || slot.index >= 9)
        return false;
      out = player.getInventoryItem(slot.index);
      return true;
    case ExecuteSlotSpec::Kind::Inventory:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      out = player.getInventoryItem(9 + slot.index);
      return true;
    case ExecuteSlotSpec::Kind::Container:
      if (slot.index < 0 || slot.index >= 41)
        return false;
      out = player.getInventoryItem(slot.index);
      return true;
    case ExecuteSlotSpec::Kind::EnderChest:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      out = player.getEnderChestItem(slot.index);
      return true;
    case ExecuteSlotSpec::Kind::Armor:
    case ExecuteSlotSpec::Kind::Weapon:
      out = player.getItemBySlot(slot.equipmentSlot);
      return true;
    case ExecuteSlotSpec::Kind::PlayerCursor:
    case ExecuteSlotSpec::Kind::PlayerCrafting:
      // ServerPlayer does not hold transient menu cursor/crafting slots on the
      // core entity (matches empty InventoryMenu slots in offline state).
      out = ItemStack{};
      return true;
    default:
      return false;
    }
  }
  if (entity.isItemEntity()) {
    if (slot.kind == ExecuteSlotSpec::Kind::Contents && slot.index == 0) {
      out = static_cast<ItemEntity &>(entity).item;
      return true;
    }
    return false;
  }
  if (const auto *chested =
          dynamic_cast<const AbstractChestedHorse *>(&entity)) {
    if (slot.kind == ExecuteSlotSpec::Kind::HorseChest) {
      if (chested->hasChest()) {
        if (const Item *chestItem = itemByName("minecraft:chest")) {
          out = ItemStack(chestItem, 1);
          return true;
        }
      }
      out = ItemStack{};
      return true;
    }
    if ((slot.kind == ExecuteSlotSpec::Kind::Horse ||
         slot.kind == ExecuteSlotSpec::Kind::Container) &&
        chested->hasChest() && slot.index >= 0 &&
        slot.index < static_cast<int>(chested->chestInventory().size())) {
      out = chested->chestInventory()[static_cast<std::size_t>(slot.index)];
      return true;
    }
  }
  if (slot.kind == ExecuteSlotSpec::Kind::MobInventory && slot.index >= 0) {
    if (const auto *villager =
            dynamic_cast<const AbstractVillager *>(&entity)) {
      if (slot.index < static_cast<int>(villager->inventory().size())) {
        out = villager->inventory()[static_cast<std::size_t>(slot.index)];
        return true;
      }
      return false;
    }
    if (const auto *piglin = dynamic_cast<const Piglin *>(&entity)) {
      if (slot.index < static_cast<int>(piglin->inventory().size())) {
        out = piglin->inventory()[static_cast<std::size_t>(slot.index)];
        return true;
      }
      return false;
    }
    if (const auto *pillager = dynamic_cast<const Pillager *>(&entity)) {
      if (slot.index < static_cast<int>(pillager->inventory().size())) {
        out = pillager->inventory()[static_cast<std::size_t>(slot.index)];
        return true;
      }
      return false;
    }
    if (const auto *allay = dynamic_cast<const Allay *>(&entity)) {
      if (slot.index == 0) {
        out = allay->inventorySlot();
        return true;
      }
      return false;
    }
  }
  if (auto *living = dynamic_cast<LivingEntity *>(&entity)) {
    if (slot.kind == ExecuteSlotSpec::Kind::Armor ||
        slot.kind == ExecuteSlotSpec::Kind::Weapon ||
        slot.kind == ExecuteSlotSpec::Kind::Saddle) {
      out = living->getItemBySlot(slot.equipmentSlot);
      return true;
    }
  }
  return false;
}

int countItemsOnEntities(const Context &ctx, const Source &src,
                         const CommandContext &cc,
                         std::string_view slotOverride = {}) {
  const std::string_view slotToken =
      slotOverride.empty() ? std::string_view(cc.getItemSlot("slots").canonical)
                           : slotOverride;
  const auto slots = resolveExecuteSlotSpec(slotToken);
  if (slots.empty())
    return 0;
  const ItemPredicateInput &pred = cc.getItemPredicate("item_predicate");
  const auto entities = cc.getSelector("entities").findEntities(ctx, src);
  int count = 0;
  for (Entity *e : entities) {
    if (!e || e->isRemoved())
      continue;
    for (const ExecuteSlotSpec &s : slots) {
      ItemStack stack;
      if (readSlotForExecuteItems(*e, s, stack) && pred.matches(stack))
        count += stack.empty() ? 0 : stack.count;
    }
  }
  return count;
}

int countItemsInBlock(const Context &ctx, const Source &src,
                      const CommandContext &cc,
                      std::string_view slotOverride = {},
                      bool *notContainer = nullptr) {
  if (notContainer)
    *notContainer = false;
  World *w = resolveWorld(ctx, src);
  const Pos pos = cc.getCoords("pos").resolveBlockPos(src);
  if (!w || !w->isLoaded(pos)) {
    if (notContainer)
      *notContainer = true;
    return 0;
  }
  const auto be = w->getBlockEntity(pos);
  const auto *container = blockEntityCast<ContainerBlockEntity>(be.get());
  if (!container) {
    if (notContainer)
      *notContainer = true;
    return 0;
  }
  const std::string_view slotToken =
      slotOverride.empty() ? std::string_view(cc.getItemSlot("slots").canonical)
                           : slotOverride;
  const auto slots = resolveExecuteSlotSpec(slotToken);
  const ItemPredicateInput &pred = cc.getItemPredicate("item_predicate");
  int count = 0;
  for (const ExecuteSlotSpec &s : slots) {
    int slotIdx = -1;
    if (s.kind == ExecuteSlotSpec::Kind::Container ||
        s.kind == ExecuteSlotSpec::Kind::Hotbar) {
      slotIdx = s.index;
    } else if (s.kind == ExecuteSlotSpec::Kind::Contents) {
      slotIdx = 0;
    } else if (s.kind == ExecuteSlotSpec::Kind::Inventory) {
      slotIdx = 9 + s.index;
    }
    if (slotIdx < 0 || slotIdx >= container->containerSize()) {
      continue;
    }
    const ItemStack &stack = container->getItem(slotIdx);
    if (pred.matches(stack))
      count += stack.empty() ? 0 : stack.count;
  }
  return count;
}

LiteralBuilder buildExecuteConditionals(const Node &execRoot,
                                        LiteralBuilder parent, bool expected) {
  auto makeCountBranch = [&](auto builder, auto counterFn) {
    return std::move(builder)
        .fork(execRoot,
              [expected, counterFn](const Context &ctx, const Source &src,
                                    const CommandContext &cc)
                  -> std::vector<Source> {
                const bool pass = (counterFn(ctx, src, cc) > 0);
                if (pass == expected)
                  return {src};
                return {};
              })
        .executes([expected, counterFn](const Context &ctx, Source &src,
                                        const CommandContext &cc) -> int {
          const int count = counterFn(ctx, src, cc);
          if (expected) {
            if (count > 0) {
              src.success("commands.execute.conditional.pass_count",
                          {std::to_string(count)}, false);
              return count;
            }
            src.failure("commands.execute.conditional.fail");
            return 0;
          }
          if (count == 0) {
            src.success("commands.execute.conditional.pass", {}, false);
            return 1;
          }
          src.failure("commands.execute.conditional.fail_count",
                      {std::to_string(count)});
          return 0;
        });
  };

  auto attachSlotChildren = [&](ArgumentBuilder targetArg, bool isEntity) {
    auto addForToken = [&](std::string slotToken) {
      return literal(slotToken).then(makeCountBranch(
          argument("item_predicate", Node::ArgumentKind::ItemPredicate),
          [isEntity, tok = std::move(slotToken)](
              const Context &ctx, const Source &src, const CommandContext &cc) {
            return isEntity ? countItemsOnEntities(ctx, src, cc, tok)
                            : countItemsInBlock(ctx, src, cc, tok);
          }));
    };
    // Match SlotRanges.java:19-48, 68-78 (plus villager.* alias).
    static constexpr const char *kSlotTokens[] = {
        "container.*",     "hotbar.*",       "inventory.*",   "enderchest.*",
        "armor.*",         "weapon.*",       "horse.*",       "player.crafting.*",
        "villager.*",      "mob.inventory.*", "horse.chest",  "player.cursor",
        "contents",        "armor.body",     "saddle",
    };
    for (const char *tok : kSlotTokens) {
      targetArg = std::move(targetArg).then(addForToken(tok));
    }
    for (int i = 0; i < 15; ++i) {
      targetArg =
          std::move(targetArg).then(addForToken("horse." + std::to_string(i)));
    }
    for (int i = 0; i < 4; ++i) {
      targetArg = std::move(targetArg).then(
          addForToken("player.crafting." + std::to_string(i)));
    }
    for (int i = 0; i < 8; ++i) {
      targetArg = std::move(targetArg).then(
          addForToken("villager." + std::to_string(i)));
      targetArg = std::move(targetArg).then(
          addForToken("mob.inventory." + std::to_string(i)));
    }
    targetArg = std::move(targetArg).then(
        argument("slots", Node::ArgumentKind::ItemSlot)
            .then(makeCountBranch(
                argument("item_predicate", Node::ArgumentKind::ItemPredicate),
                [isEntity](const Context &ctx, const Source &src,
                           const CommandContext &cc) {
                  return isEntity ? countItemsOnEntities(ctx, src, cc)
                                  : countItemsInBlock(ctx, src, cc);
                })));
    return targetArg;
  };

  return addExecuteScoreAndDataConditionals(
      execRoot,
      std::move(parent)
          .then(literal("block").then(
              argument("pos", Node::ArgumentKind::BlockPos)
                  .then(makeConditional(
                      execRoot,
                      argument("block", Node::ArgumentKind::BlockPredicate),
                      expected,
                      [](const Context &ctx, const Source &src,
                         const CommandContext &cc) -> bool {
                        World *w = resolveWorld(ctx, src);
                        if (!w)
                          return false;
                        const Pos pos =
                            cc.getCoords("pos").resolveBlockPos(src);
                        if (!w->isLoaded(pos))
                          return false;
                        return cc.getBlockPredicate("block").matches(*w, pos);
                      }))))
          .then(literal("biome").then(
              argument("pos", Node::ArgumentKind::BlockPos)
                  .then(makeConditional(
                      execRoot,
                      argument("biome", Node::ArgumentKind::ResourceOrTag)
                          .registry("minecraft:worldgen/biome"),
                      expected,
                      [](const Context &ctx, const Source &src,
                         const CommandContext &cc) -> bool {
                        World *w = resolveWorld(ctx, src);
                        if (!w)
                          return false;
                        const Pos pos =
                            cc.getCoords("pos").resolveBlockPos(src);
                        if (!w->isLoaded(pos))
                          return false;
                        const std::string_view curBiome = w->getBiome(pos);
                        const std::string &raw = cc.getString("biome");
                        if (raw.starts_with('#')) {
                          const std::string tagId =
                              normalizeExecResourceId(std::string_view(raw).substr(1));
                          return w->hasBiomeTag(curBiome, tagId).value_or(false);
                        }
                        return curBiome == normalizeExecResourceId(raw);
                      }))))
          .then(literal("blocks").then(
              argument("start", Node::ArgumentKind::BlockPos)
                  .then(argument("end", Node::ArgumentKind::BlockPos)
                            .then(argument("destination",
                                           Node::ArgumentKind::BlockPos)
                                      .then(makeBlocksSubBranch(
                                          execRoot, "all", expected, false))
                                      .then(makeBlocksSubBranch(
                                          execRoot, "masked", expected,
                                          true))))))
          .then(literal("entity").then(
              argument("entities", Node::ArgumentKind::Entities)
                  .fork(execRoot,
                        [expected](const Context &ctx, const Source &src,
                                   const CommandContext &cc)
                            -> std::vector<Source> {
                          const bool any =
                              !cc.getSelector("entities")
                                   .findEntities(ctx, src)
                                   .empty();
                          if (any == expected)
                            return {src};
                          return {};
                        })
                  .executes([expected](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                    const int count = static_cast<int>(
                        cc.getSelector("entities")
                            .findEntities(ctx, src)
                            .size());
                    if (expected) {
                      if (count > 0) {
                        src.success("commands.execute.conditional.pass_count",
                                    {std::to_string(count)}, false);
                        return count;
                      }
                      src.failure("commands.execute.conditional.fail");
                      return 0;
                    }
                    if (count == 0) {
                      src.success("commands.execute.conditional.pass", {},
                                  false);
                      return 1;
                    }
                    src.failure("commands.execute.conditional.fail_count",
                                {std::to_string(count)});
                    return 0;
                  })))
          .then(literal("dimension").then(makeConditional(
              execRoot, argument("dimension", Node::ArgumentKind::Dimension),
              expected,
              [](const Context &ctx, const Source &src,
                 const CommandContext &cc) -> bool {
                World *targetWorld =
                    findWorldByDimension(ctx, src, cc.getString("dimension"));
                World *curWorld = resolveWorld(ctx, src);
                return targetWorld != nullptr && curWorld != nullptr &&
                       targetWorld == curWorld;
              })))
          .then(literal("loaded").then(makeConditional(
              execRoot, argument("pos", Node::ArgumentKind::BlockPos), expected,
              [](const Context &ctx, const Source &src,
                 const CommandContext &cc) -> bool {
                World *w = resolveWorld(ctx, src);
                if (!w)
                  return false;
                const Pos pos = cc.getCoords("pos").resolveBlockPos(src);
                const int cx = pos.x >> 4;
                const int cz = pos.z >> 4;
                if (!w->isChunkLoaded(cx, cz))
                  return false;
                // Match ExecuteCommand.java:446-450: require BOTH
                // FullChunkStatus.ENTITY_TICKING and areEntitiesLoaded when
                // managed chunk observers are installed.
                if (w->observers().entityTickPositionReady &&
                    !w->observers().entityTickPositionReady(pos)) {
                  return false;
                }
                if (w->observers().chunkEntitiesLoaded &&
                    !w->observers().chunkEntitiesLoaded(cx, cz)) {
                  return false;
                }
                return true;
              })))
          .then(literal("items")
                    .then(literal("entity").then(attachSlotChildren(
                        argument("entities", Node::ArgumentKind::Entities),
                        true)))
                    .then(literal("block").then(attachSlotChildren(
                        argument("pos", Node::ArgumentKind::BlockPos), false))))
          .then(literal("stopwatch").then(
              argument("id", Node::ArgumentKind::Identifier)
                  .then(makeConditional(
                      execRoot,
                      argument("range", Node::ArgumentKind::FloatRange),
                      expected,
                      [](const Context &ctx, const Source &,
                         const CommandContext &cc) -> bool {
                        if (!ctx.stopwatches)
                          return false;
                        const std::string id =
                            normalizeExecResourceId(cc.getString("id"));
                        const StopwatchEntry *entry = ctx.stopwatches->get(id);
                        if (!entry)
                          return false;
                        const double elapsed =
                            entry->elapsedSeconds(ctx.stopwatches->nowMs());
                        return cc.getRange("range").matches(elapsed);
                      })))),
      expected);
}

} // namespace

// ---------------------------------------------------------------------------
// Public Command Registrations
// ---------------------------------------------------------------------------

void registerTeleportCommand(Dispatcher &dispatcher) {
  Node &teleport = dispatcher.registerCommand(
      literal("teleport")
          .requiresPermission(2)
          .then(argument("location", Node::ArgumentKind::Vec3)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
                      if (!src.entity) {
                        src.failure("permissions.requires.entity");
                        return 0;
                      }
                      return teleportToPos(ctx, src, {src.entity},
                                           cc.getCoords("location"), nullptr,
                                           nullptr);
                    }))
          .then(argument("destination", Node::ArgumentKind::EntitySingle)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
                      if (!src.entity) {
                        src.failure("permissions.requires.entity");
                        return 0;
                      }
                      CommandSyntaxError err;
                      Entity *dest =
                          cc.getSelector("destination")
                              .findSingleEntity(ctx, src, &err);
                      if (!dest) {
                        src.failure(err.key.empty()
                                        ? "argument.entity.notfound.entity"
                                        : err.key,
                                    err.args);
                        return 0;
                      }
                      return teleportToEntity(ctx, src, {src.entity}, dest);
                    }))
          .then(
              argument("targets", Node::ArgumentKind::Entities)
                  .then(
                      argument("location", Node::ArgumentKind::Vec3)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            auto targets =
                                cc.getSelector("targets").findEntities(ctx, src);
                            return teleportToPos(ctx, src, targets,
                                                 cc.getCoords("location"),
                                                 nullptr, nullptr);
                          })
                          .then(argument("rotation",
                                         Node::ArgumentKind::Rotation)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      auto targets = cc.getSelector("targets")
                                                         .findEntities(ctx, src);
                                      return teleportToPos(
                                          ctx, src, targets,
                                          cc.getCoords("location"),
                                          &cc.getRotation("rotation"), nullptr);
                                    }))
                          .then(
                              literal("facing")
                                  .then(
                                      literal("entity")
                                          .then(
                                              argument("facingEntity",
                                                       Node::ArgumentKind::
                                                           EntitySingle)
                                                  .executes(
                                                      [](const Context &ctx,
                                                         Source &src,
                                                         const CommandContext &
                                                             cc) -> int {
                                                        CommandSyntaxError err;
                                                        Entity *facingEnt =
                                                            cc.getSelector(
                                                                  "facingEntity")
                                                                .findSingleEntity(
                                                                    ctx, src,
                                                                    &err);
                                                        if (!facingEnt) {
                                                          src.failure(
                                                              err.key.empty()
                                                                  ? "argument.entity.notfound.entity"
                                                                  : err.key,
                                                              err.args);
                                                          return 0;
                                                        }
                                                        TeleportLookAt look;
                                                        look.entity = facingEnt;
                                                        look.anchor =
                                                            EntityAnchor::Feet;
                                                        auto targets =
                                                            cc.getSelector(
                                                                  "targets")
                                                                .findEntities(
                                                                    ctx, src);
                                                        return teleportToPos(
                                                            ctx, src, targets,
                                                            cc.getCoords(
                                                                "location"),
                                                            nullptr, &look);
                                                      })
                                                  .then(
                                                      argument(
                                                          "facingAnchor",
                                                          Node::ArgumentKind::
                                                              EntityAnchor)
                                                          .executes(
                                                              [](const Context &
                                                                     ctx,
                                                                 Source &src,
                                                                 const CommandContext
                                                                     &cc)
                                                                  -> int {
                                                                CommandSyntaxError
                                                                    err;
                                                                Entity *facingEnt =
                                                                    cc.getSelector(
                                                                          "facingEntity")
                                                                        .findSingleEntity(
                                                                            ctx,
                                                                            src,
                                                                            &err);
                                                                if (!facingEnt) {
                                                                  src.failure(
                                                                      err.key
                                                                              .empty()
                                                                          ? "argument.entity.notfound.entity"
                                                                          : err.key,
                                                                      err.args);
                                                                  return 0;
                                                                }
                                                                TeleportLookAt
                                                                    look;
                                                                look.entity =
                                                                    facingEnt;
                                                                look.anchor =
                                                                    cc.getAnchor(
                                                                        "facingAnchor");
                                                                auto targets =
                                                                    cc.getSelector(
                                                                          "targets")
                                                                        .findEntities(
                                                                            ctx,
                                                                            src);
                                                                return teleportToPos(
                                                                    ctx, src,
                                                                    targets,
                                                                    cc.getCoords(
                                                                        "location"),
                                                                    nullptr,
                                                                    &look);
                                                              }))))
                                  .then(
                                      argument("facingLocation",
                                               Node::ArgumentKind::Vec3)
                                          .executes(
                                              [](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                                TeleportLookAt look;
                                                look.hasPos = true;
                                                look.pos =
                                                    cc.getCoords(
                                                          "facingLocation")
                                                        .resolve(src);
                                                auto targets =
                                                    cc.getSelector("targets")
                                                        .findEntities(ctx, src);
                                                return teleportToPos(
                                                    ctx, src, targets,
                                                    cc.getCoords("location"),
                                                    nullptr, &look);
                                              }))))
                  .then(argument("destination",
                                 Node::ArgumentKind::EntitySingle)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              CommandSyntaxError err;
                              Entity *dest =
                                  cc.getSelector("destination")
                                      .findSingleEntity(ctx, src, &err);
                              if (!dest) {
                                src.failure(err.key.empty()
                                                ? "argument.entity.notfound.entity"
                                                : err.key,
                                            err.args);
                                return 0;
                              }
                              auto targets = cc.getSelector("targets")
                                                 .findEntities(ctx, src);
                              return teleportToEntity(ctx, src, targets, dest);
                            }))));

  dispatcher.registerCommand(
      literal("tp").requiresPermission(2).redirect(teleport));
}

void registerKillCommand(Dispatcher &dispatcher) {
  auto killEntities = [](const Context &ctx, Source &src,
                         const std::vector<Entity *> &victims) -> int {
    if (victims.empty()) {
      src.failure("argument.entity.notfound.entity");
      return 0;
    }
    for (Entity *entity : victims) {
      World *w = findEntityWorld(ctx, src, entity);
      if (w)
        entity->kill(*w);
      else
        entity->discard();
    }
    if (victims.size() == 1) {
      src.success("commands.kill.success.single",
                  {entityDisplayName(*victims.front())}, true);
    } else {
      src.success("commands.kill.success.multiple",
                  {std::to_string(victims.size())}, true);
    }
    return static_cast<int>(victims.size());
  };

  dispatcher.registerCommand(
      literal("kill")
          .requiresPermission(2)
          .executes([killEntities](const Context &ctx, Source &src,
                                   const CommandContext &) -> int {
            if (!src.entity) {
              src.failure("permissions.requires.entity");
              return 0;
            }
            return killEntities(ctx, src, {src.entity});
          })
          .then(argument("targets", Node::ArgumentKind::Entities)
                    .executes([killEntities](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                      return killEntities(
                          ctx, src,
                          cc.getSelector("targets").findEntities(ctx, src));
                    })));
}

void registerDamageCommand(Dispatcher &dispatcher) {
  auto damageExec = [](bool withType, bool withAt, bool withBy,
                       bool withFrom) {
    return [=](const Context &ctx, Source &src,
               const CommandContext &cc) -> int {
      return executeDamage(ctx, src, cc, withType, withAt, withBy, withFrom);
    };
  };

  auto damageTypeArg =
      argument("damageType", Node::ArgumentKind::Resource)
          .registry("minecraft:damage_type", damageTypeRegistryValues())
          .executes(damageExec(true, false, false, false))
          .then(literal("at").then(
              argument("location", Node::ArgumentKind::Vec3)
                  .executes(damageExec(true, true, false, false))))
          .then(literal("by").then(
              argument("entity", Node::ArgumentKind::EntitySingle)
                  .executes(damageExec(true, false, true, false))
                  .then(literal("from").then(
                      argument("cause", Node::ArgumentKind::EntitySingle)
                          .executes(damageExec(true, false, true, true))))));

  dispatcher.registerCommand(
      literal("damage")
          .requiresPermission(2)
          .then(argument("target", Node::ArgumentKind::EntitySingle)
                    .then(argument("amount", Node::ArgumentKind::Float)
                              .min(0.0)
                              .executes(damageExec(false, false, false, false))
                              .then(std::move(damageTypeArg)))));
}

void registerGiveCommand(Dispatcher &dispatcher) {
  auto giveItems = [](const Context &ctx, Source &src,
                      const CommandContext &cc, int count) -> int {
    auto players = cc.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    const ItemInput &input = cc.getItem("item");
    const ItemStack prototype = input.createStack(1);
    if (prototype.empty()) {
      src.failure("commands.give.failed");
      return 0;
    }
    const int maxStackSize = std::max(1, prototype.maxStackSize());
    const int maxAllowedCount = maxStackSize * 100;
    if (count > maxAllowedCount) {
      src.failure("commands.give.failed.toomanyitems",
                  {std::to_string(maxAllowedCount),
                   std::string(prototype.id())});
      return 0;
    }

    for (ServerPlayer *player : players) {
      World *pWorld = findEntityWorld(ctx, src, player);
      int remaining = count;
      while (remaining > 0) {
        const int size = std::min(maxStackSize, remaining);
        remaining -= size;
        ItemStack stackToGive = input.createStack(size);
        const int picked =
            player->onItemPickup
                ? std::clamp(player->onItemPickup(stackToGive), 0, size)
                : 0;
        if (picked > 0 && pWorld) {
          const float pitchMod =
              ((player->getRandom().nextFloat() -
                player->getRandom().nextFloat()) *
                   0.7f +
               1.0f) *
              2.0f;
          pWorld->playSound("minecraft:entity.item.pickup", SoundSource::Players,
                            player->position, 0.2f, pitchMod);
        }
        if (picked < size && pWorld) {
          ItemStack overflow = std::move(stackToGive);
          overflow.count = size - picked;
          auto drop = std::make_shared<ItemEntity>(*pWorld, player->position,
                                                   std::move(overflow), Vec3{});
          drop->pickupDelay = 0;
          drop->setTarget(player->uuid);
          pWorld->addEntity(std::move(drop));
        }
      }
    }

    const std::string targetLabel =
        players.size() == 1 ? players.front()->username
                            : std::to_string(players.size());
    src.success("commands.give.success.single",
                {std::to_string(count), std::string(prototype.id()),
                 targetLabel},
                true);
    return static_cast<int>(players.size());
  };

  dispatcher.registerCommand(
      literal("give")
          .requiresPermission(2)
          .then(
              argument("targets", Node::ArgumentKind::Players)
                  .then(argument("item", Node::ArgumentKind::ItemStack)
                            .executes([giveItems](const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                          -> int {
                              return giveItems(ctx, src, cc, 1);
                            })
                            .then(argument("count", Node::ArgumentKind::Integer)
                                      .min(1)
                                      .executes([giveItems](
                                                    const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                                    -> int {
                                        return giveItems(ctx, src, cc,
                                                         cc.getInt("count"));
                                      })))));
}

void registerClearCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("clear")
          .requiresPermission(2)
          .executes([](const Context &, Source &src,
                       const CommandContext &) -> int {
            auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
            if (!sp) {
              src.failure("permissions.requires.player");
              return 0;
            }
            return executeClear(src, {sp}, nullptr, -1);
          })
          .then(
              argument("targets", Node::ArgumentKind::Players)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    return executeClear(
                        src, cc.getSelector("targets").findPlayers(ctx, src),
                        nullptr, -1);
                  })
                  .then(
                      argument("item", Node::ArgumentKind::ItemPredicate)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            return executeClear(
                                src,
                                cc.getSelector("targets").findPlayers(ctx, src),
                                &cc.getItemPredicate("item"), -1);
                          })
                          .then(
                              argument("maxCount", Node::ArgumentKind::Integer)
                                  .min(0)
                                  .executes([](const Context &ctx, Source &src,
                                               const CommandContext &cc)
                                                -> int {
                                    return executeClear(
                                        src,
                                        cc.getSelector("targets").findPlayers(
                                            ctx, src),
                                        &cc.getItemPredicate("item"),
                                        cc.getInt("maxCount"));
                                  })))));
}

void registerExperienceCommand(Dispatcher &dispatcher) {
  Node &expNode = dispatcher.registerCommand(
      literal("experience")
          .requiresPermission(2)
          .then(
              literal("add").then(
                  argument("target", Node::ArgumentKind::Players)
                      .then(
                          argument("amount", Node::ArgumentKind::Integer)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                return addExperience(ctx, src, cc,
                                                     XpUnit::Points);
                              })
                              .then(literal("points").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    return addExperience(ctx, src, cc,
                                                         XpUnit::Points);
                                  }))
                              .then(literal("levels").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    return addExperience(ctx, src, cc,
                                                         XpUnit::Levels);
                                  })))))
          .then(
              literal("set").then(
                  argument("target", Node::ArgumentKind::Players)
                      .then(
                          argument("amount", Node::ArgumentKind::Integer)
                              .min(0)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                return setExperience(ctx, src, cc,
                                                     XpUnit::Points);
                              })
                              .then(literal("points").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    return setExperience(ctx, src, cc,
                                                         XpUnit::Points);
                                  }))
                              .then(literal("levels").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    return setExperience(ctx, src, cc,
                                                         XpUnit::Levels);
                                  })))))
          .then(literal("query").then(
              argument("target", Node::ArgumentKind::PlayerSingle)
                  .then(literal("points").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &cc) -> int {
                        return queryExperience(ctx, src, cc, XpUnit::Points);
                      }))
                  .then(literal("levels").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &cc) -> int {
                        return queryExperience(ctx, src, cc, XpUnit::Levels);
                      })))));

  dispatcher.registerCommand(
      literal("xp").requiresPermission(2).redirect(expNode));
}

void registerTagCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("tag")
          .requiresPermission(2)
          .then(
              argument("targets", Node::ArgumentKind::Entities)
                  .then(literal("add").then(
                      argument("name", Node::ArgumentKind::StringWord)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            auto targets =
                                cc.getSelector("targets").findEntities(ctx, src);
                            if (targets.empty()) {
                              src.failure("argument.entity.notfound.entity");
                              return 0;
                            }
                            const std::string &name = cc.getString("name");
                            int count = 0;
                            for (Entity *e : targets) {
                              if (static_cast<int>(e->commandTags.size()) <
                                      kMaxEntityTags &&
                                  e->commandTags.insert(name).second) {
                                ++count;
                              }
                            }
                            if (count == 0) {
                              src.failure("commands.tag.add.failed");
                              return 0;
                            }
                            if (targets.size() == 1) {
                              src.success(
                                  "commands.tag.add.success.single",
                                  {name, entityDisplayName(*targets.front())},
                                  true);
                            } else {
                              src.success(
                                  "commands.tag.add.success.multiple",
                                  {name, std::to_string(targets.size())}, true);
                            }
                            return count;
                          })))
                  .then(literal("remove").then(
                      argument("name", Node::ArgumentKind::StringWord)
                          .suggests([](const Context *ctx, const Source &src,
                                       const CommandContext &cc)
                                        -> std::vector<std::string> {
                            const auto *sel =
                                cc.find<EntitySelector>("targets");
                            if (!sel)
                              return {};
                            Context fallback;
                            fallback.world = src.world;
                            const Context &useCtx = ctx ? *ctx : fallback;
                            std::set<std::string> tags;
                            for (Entity *e : sel->findEntities(useCtx, src)) {
                              tags.insert(e->commandTags.begin(),
                                          e->commandTags.end());
                            }
                            return {tags.begin(), tags.end()};
                          })
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            auto targets =
                                cc.getSelector("targets").findEntities(ctx, src);
                            if (targets.empty()) {
                              src.failure("argument.entity.notfound.entity");
                              return 0;
                            }
                            const std::string &name = cc.getString("name");
                            int count = 0;
                            for (Entity *e : targets) {
                              if (e->commandTags.erase(name) > 0)
                                ++count;
                            }
                            if (count == 0) {
                              src.failure("commands.tag.remove.failed");
                              return 0;
                            }
                            if (targets.size() == 1) {
                              src.success(
                                  "commands.tag.remove.success.single",
                                  {name, entityDisplayName(*targets.front())},
                                  true);
                            } else {
                              src.success(
                                  "commands.tag.remove.success.multiple",
                                  {name, std::to_string(targets.size())}, true);
                            }
                            return count;
                          })))
                  .then(literal("list").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &cc) -> int {
                        auto targets =
                            cc.getSelector("targets").findEntities(ctx, src);
                        if (targets.empty()) {
                          src.failure("argument.entity.notfound.entity");
                          return 0;
                        }
                        std::set<std::string> tags;
                        for (Entity *e : targets) {
                          tags.insert(e->commandTags.begin(),
                                      e->commandTags.end());
                        }
                        std::string formatted;
                        for (const auto &t : tags) {
                          if (!formatted.empty())
                            formatted += ", ";
                          formatted += t;
                        }
                        if (targets.size() == 1) {
                          const std::string name =
                              entityDisplayName(*targets.front());
                          if (tags.empty()) {
                            src.success("commands.tag.list.single.empty",
                                        {name}, false);
                          } else {
                            src.success("commands.tag.list.single.success",
                                        {name, std::to_string(tags.size()),
                                         formatted},
                                        false);
                          }
                        } else if (tags.empty()) {
                          src.success("commands.tag.list.multiple.empty",
                                      {std::to_string(targets.size())}, false);
                        } else {
                          src.success("commands.tag.list.multiple.success",
                                      {std::to_string(targets.size()),
                                       std::to_string(tags.size()), formatted},
                                      false);
                        }
                        return static_cast<int>(tags.size());
                      }))));
}

void registerRideCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("ride")
          .requiresPermission(2)
          .then(
              argument("target", Node::ArgumentKind::EntitySingle)
                  .then(literal("mount").then(
                      argument("vehicle", Node::ArgumentKind::EntitySingle)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            CommandSyntaxError err;
                            Entity *target = cc.getSelector("target")
                                                 .findSingleEntity(ctx, src,
                                                                   &err);
                            if (!target) {
                              src.failure(
                                  err.key.empty()
                                      ? "argument.entity.notfound.entity"
                                      : err.key,
                                  err.args);
                              return 0;
                            }
                            Entity *vehicle = cc.getSelector("vehicle")
                                                  .findSingleEntity(ctx, src,
                                                                    &err);
                            if (!vehicle) {
                              src.failure(
                                  err.key.empty()
                                      ? "argument.entity.notfound.entity"
                                      : err.key,
                                  err.args);
                              return 0;
                            }

                            if (auto curVehicle = target->getVehicle()) {
                              src.failure("commands.ride.already_riding",
                                          {entityDisplayName(*target),
                                           entityDisplayName(*curVehicle)});
                              return 0;
                            }
                            if (vehicle->isPlayer()) {
                              src.failure(
                                  "commands.ride.mount.failure.cant_ride_players");
                              return 0;
                            }
                            if (target == vehicle ||
                                target->hasIndirectPassenger(*vehicle)) {
                              src.failure("commands.ride.mount.failure.loop");
                              return 0;
                            }
                            World *tw = findEntityWorld(ctx, src, target);
                            World *vw = findEntityWorld(ctx, src, vehicle);
                            if (tw && vw && tw != vw) {
                              src.failure(
                                  "commands.ride.mount.failure.wrong_dimension");
                              return 0;
                            }
                            if (!target->startRiding(*vehicle, true, true)) {
                              src.failure("commands.ride.mount.failure.generic",
                                          {entityDisplayName(*target),
                                           entityDisplayName(*vehicle)});
                              return 0;
                            }
                            src.success("commands.ride.mount.success",
                                        {entityDisplayName(*target),
                                         entityDisplayName(*vehicle)},
                                        true);
                            return 1;
                          })))
                  .then(literal("dismount")
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              CommandSyntaxError err;
                              Entity *target = cc.getSelector("target")
                                                   .findSingleEntity(ctx, src,
                                                                     &err);
                              if (!target) {
                                src.failure(
                                    err.key.empty()
                                        ? "argument.entity.notfound.entity"
                                        : err.key,
                                    err.args);
                                return 0;
                              }
                              auto vehicle = target->getVehicle();
                              if (!vehicle) {
                                src.failure("commands.ride.not_riding",
                                            {entityDisplayName(*target)});
                                return 0;
                              }
                              const std::string vehicleName =
                                  entityDisplayName(*vehicle);
                              target->stopRiding();
                              src.success(
                                  "commands.ride.dismount.success",
                                  {entityDisplayName(*target), vehicleName},
                                  true);
                              return 1;
                            }))));
}

void registerSayCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("say")
          .requiresPermission(2)
          .then(argument("message", Node::ArgumentKind::Message)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
                      const std::string &message = cc.getString("message");
                      const std::string senderName =
                          src.entity
                              ? entityDisplayName(*src.entity)
                              : (src.name.empty() ? std::string("Server")
                                                  : src.name);
                      src.success("chat.type.announcement",
                                  {senderName, message}, true);
                      if (ctx.broadcastChat)
                        ctx.broadcastChat("[" + senderName + "] " + message);
                      return 1;
                    })));
}

void registerListCommand(Dispatcher &dispatcher) {
  auto listPlayers = [](const Context &ctx, Source &src,
                        bool withUuids) -> int {
    std::vector<ServerPlayer *> players;
    auto collectFromWorld = [&](World *w) {
      if (!w)
        return;
      for (Entity *e : w->players()) {
        auto *sp = dynamic_cast<ServerPlayer *>(e);
        if (!sp || sp->isRemoved())
          continue;
        if (std::find(players.begin(), players.end(), sp) == players.end())
          players.push_back(sp);
      }
    };
    if (ctx.worlds) {
      for (const auto &lvl : ctx.worlds->levels()) {
        if (lvl && lvl->world)
          collectFromWorld(lvl->world.get());
      }
    }
    collectFromWorld(resolveWorld(ctx, src));

    std::string formatted;
    for (const ServerPlayer *sp : players) {
      if (!formatted.empty())
        formatted += ", ";
      if (withUuids) {
        formatted += sp->username + " (" + formatUuid(sp->uuid) + ")";
      } else {
        formatted += sp->username;
      }
    }
    const int maxPlayers = std::max(20, static_cast<int>(players.size()));
    src.success("commands.list.players",
                {std::to_string(players.size()), std::to_string(maxPlayers),
                 formatted},
                false);
    return static_cast<int>(players.size());
  };

  dispatcher.registerCommand(
      literal("list")
          .executes([listPlayers](const Context &ctx, Source &src,
                                  const CommandContext &) -> int {
            return listPlayers(ctx, src, false);
          })
          .then(literal("uuids").executes(
              [listPlayers](const Context &ctx, Source &src,
                            const CommandContext &) -> int {
                return listPlayers(ctx, src, true);
              })));
}

void registerRotateCommand(Dispatcher &dispatcher) {
  auto rotateToCoords = [](const Context &, Source &src, Entity *target,
                           const RotationCoord &rot) -> int {
    auto [yaw, pitch] = rot.resolve(src);
    target->yaw = wrapDegrees(yaw);
    target->pitch = std::clamp(wrapDegrees(pitch), -90.0f, 90.0f);
    target->setYHeadRot(target->yaw);
    target->setOldPosAndRot();
    src.success("commands.rotate.success", {entityDisplayName(*target)}, true);
    return 1;
  };
  auto rotateFacingVec = [](Source &src, Entity *target, Vec3 to) -> int {
    const Vec3 from = target->eyePosition();
    auto [yaw, pitch] = computeFacing(from, to);
    target->yaw = wrapDegrees(yaw);
    target->pitch = std::clamp(wrapDegrees(pitch), -90.0f, 90.0f);
    target->setYHeadRot(target->yaw);
    target->setOldPosAndRot();
    src.success("commands.rotate.success", {entityDisplayName(*target)}, true);
    return 1;
  };
  auto findTarget = [](const Context &ctx, Source &src,
                       const CommandContext &cc) -> Entity * {
    CommandSyntaxError err;
    Entity *target = cc.getSelector("target").findSingleEntity(ctx, src, &err);
    if (!target) {
      src.failure(err.key.empty() ? "argument.entity.notfound.entity" : err.key,
                  err.args);
    }
    return target;
  };

  dispatcher.registerCommand(
      literal("rotate")
          .requiresPermission(2)
          .then(
              argument("target", Node::ArgumentKind::EntitySingle)
                  .then(argument("rotation", Node::ArgumentKind::Rotation)
                            .executes([findTarget, rotateToCoords](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              Entity *target = findTarget(ctx, src, cc);
                              if (!target)
                                return 0;
                              return rotateToCoords(
                                  ctx, src, target, cc.getRotation("rotation"));
                            }))
                  .then(
                      literal("facing")
                          .then(argument("facingLocation",
                                         Node::ArgumentKind::Vec3)
                                    .executes([findTarget, rotateFacingVec](
                                                  const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                                  -> int {
                                      Entity *target = findTarget(ctx, src, cc);
                                      if (!target)
                                        return 0;
                                      return rotateFacingVec(
                                          src, target,
                                          cc.getCoords("facingLocation")
                                              .resolve(src));
                                    }))
                          .then(
                              literal("entity")
                                  .then(
                                      argument("facingEntity",
                                               Node::ArgumentKind::EntitySingle)
                                          .executes([findTarget,
                                                     rotateFacingVec](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            Entity *target =
                                                findTarget(ctx, src, cc);
                                            if (!target)
                                              return 0;
                                            CommandSyntaxError err;
                                            Entity *fe =
                                                cc.getSelector("facingEntity")
                                                    .findSingleEntity(ctx, src,
                                                                      &err);
                                            if (!fe) {
                                              src.failure(
                                                  err.key.empty()
                                                      ? "argument.entity."
                                                        "notfound.entity"
                                                      : err.key,
                                                  err.args);
                                              return 0;
                                            }
                                            return rotateFacingVec(
                                                src, target, fe->position);
                                          })
                                          .then(argument(
                                                    "facingAnchor",
                                                    Node::ArgumentKind::
                                                        EntityAnchor)
                                                    .executes([findTarget,
                                                               rotateFacingVec](
                                                                  const Context
                                                                      &ctx,
                                                                  Source &src,
                                                                  const CommandContext
                                                                      &cc)
                                                                  -> int {
                                                      Entity *target =
                                                          findTarget(ctx, src,
                                                                     cc);
                                                      if (!target)
                                                        return 0;
                                                      CommandSyntaxError err;
                                                      Entity *fe =
                                                          cc.getSelector(
                                                                "facingEntity")
                                                              .findSingleEntity(
                                                                  ctx, src,
                                                                  &err);
                                                      if (!fe) {
                                                        src.failure(
                                                            err.key.empty()
                                                                ? "argument."
                                                                  "entity."
                                                                  "notfound."
                                                                  "entity"
                                                                : err.key,
                                                            err.args);
                                                        return 0;
                                                      }
                                                      const Vec3 pos =
                                                          cc.getAnchor(
                                                                "facingAnchor") ==
                                                                  EntityAnchor::
                                                                      Eyes
                                                              ? fe->eyePosition()
                                                              : fe->position;
                                                      return rotateFacingVec(
                                                          src, target, pos);
                                                    })))))));
}

void registerSpectateCommand(Dispatcher &dispatcher) {
  auto runSpectate = [](const Context &ctx, Source &src, Entity *target,
                        ServerPlayer *player) -> int {
    if (!player) {
      src.failure("permissions.requires.player");
      return 0;
    }
    if (target == player) {
      src.failure("commands.spectate.self");
      return 0;
    }
    if (!player->isSpectator()) {
      src.failure("commands.spectate.not_spectator", {player->username});
      return 0;
    }
    if (ctx.setPlayerCamera)
      ctx.setPlayerCamera(*player, target);
    if (target) {
      src.success("commands.spectate.success.started",
                  {entityDisplayName(*target)}, false);
    } else {
      src.success("commands.spectate.success.stopped", {}, false);
    }
    return 1;
  };

  dispatcher.registerCommand(
      literal("spectate")
          .requiresPermission(2)
          .executes([runSpectate](const Context &ctx, Source &src,
                                  const CommandContext &) -> int {
            return runSpectate(ctx, src, nullptr,
                               dynamic_cast<ServerPlayer *>(src.entity));
          })
          .then(
              argument("target", Node::ArgumentKind::EntitySingle)
                  .executes([runSpectate](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    CommandSyntaxError err;
                    Entity *target = cc.getSelector("target").findSingleEntity(
                        ctx, src, &err);
                    if (!target) {
                      src.failure(err.key.empty()
                                      ? "argument.entity.notfound.entity"
                                      : err.key,
                                  err.args);
                      return 0;
                    }
                    return runSpectate(ctx, src, target,
                                       dynamic_cast<ServerPlayer *>(src.entity));
                  })
                  .then(argument("player", Node::ArgumentKind::PlayerSingle)
                            .executes([runSpectate](const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                          -> int {
                              CommandSyntaxError err;
                              Entity *target =
                                  cc.getSelector("target").findSingleEntity(
                                      ctx, src, &err);
                              if (!target) {
                                src.failure(err.key.empty()
                                                ? "argument.entity.notfound."
                                                  "entity"
                                                : err.key,
                                            err.args);
                                return 0;
                              }
                              ServerPlayer *player =
                                  cc.getSelector("player").findSinglePlayer(
                                      ctx, src, &err);
                              if (!player) {
                                src.failure(err.key.empty()
                                                ? "argument.entity.notfound."
                                                  "player"
                                                : err.key,
                                            err.args);
                                return 0;
                              }
                              return runSpectate(ctx, src, target, player);
                            }))));
}

void registerSwingCommand(Dispatcher &dispatcher) {
  auto runSwing = [](const Context &ctx, Source &src,
                     const std::vector<Entity *> &targets,
                     bool offhand) -> int {
    int count = 0;
    Entity *firstLiving = nullptr;
    for (Entity *e : targets) {
      auto *living = dynamic_cast<LivingEntity *>(e);
      if (!living || living->isRemoved())
        continue;
      if (!firstLiving)
        firstLiving = living;
      World *ew = findEntityWorld(ctx, src, living);
      if (ew && ew->observers().entityAnimateObserver) {
        ew->observers().entityAnimateObserver(
            living->id, static_cast<std::uint8_t>(offhand ? 3 : 0));
      }
      ++count;
    }
    if (count == 0) {
      src.failure("commands.swing.failed.notliving");
      return 0;
    }
    if (count == 1) {
      src.success("commands.swing.success.single",
                  {entityDisplayName(*firstLiving)}, true);
    } else {
      src.success("commands.swing.success.multiple", {std::to_string(count)},
                  true);
    }
    return count;
  };

  dispatcher.registerCommand(
      literal("swing")
          .requiresPermission(2)
          .executes([runSwing](const Context &ctx, Source &src,
                               const CommandContext &) -> int {
            if (!src.entity) {
              src.failure("permissions.requires.entity");
              return 0;
            }
            return runSwing(ctx, src, {src.entity}, false);
          })
          .then(
              argument("targets", Node::ArgumentKind::Entities)
                  .executes([runSwing](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                    return runSwing(
                        ctx, src, cc.getSelector("targets").findEntities(ctx, src),
                        false);
                  })
                  .then(literal("mainhand").executes(
                      [runSwing](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
                        return runSwing(
                            ctx, src,
                            cc.getSelector("targets").findEntities(ctx, src),
                            false);
                      }))
                  .then(literal("offhand").executes(
                      [runSwing](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
                        return runSwing(
                            ctx, src,
                            cc.getSelector("targets").findEntities(ctx, src),
                            true);
                      }))));
}

void registerExecuteCommand(Dispatcher &dispatcher) {
  Node &execRoot = dispatcher.registerCommand(
      literal("execute").requiresPermission(2));

  std::vector<std::string> entitySuggestions;
  const auto &entityIds = registeredEntityFactoryIds();
  entitySuggestions.reserve(entityIds.size());
  for (std::string_view id : entityIds)
    entitySuggestions.emplace_back(id);

  auto oneToOneRelation = [&execRoot](auto fn) {
    return [&execRoot, fn](const Context &ctx, const Source &src,
                           const CommandContext &) -> std::vector<Source> {
      if (!src.entity)
        return {};
      Entity *target = fn(ctx, src, *src.entity);
      if (!target || target->isRemoved())
        return {};
      return {src.withEntity(target)};
    };
  };

  auto heightmapOverBranch = [&execRoot](const char *litName,
                                         HeightmapType type) {
    return literal(litName).redirect(
        execRoot,
        [type](const Context &ctx, const Source &src,
               const CommandContext &) -> std::vector<Source> {
          World *w = resolveWorld(ctx, src);
          const int fx = static_cast<int>(std::floor(src.position.x));
          const int fz = static_cast<int>(std::floor(src.position.z));
          if (!w || !w->isChunkLoaded(fx >> 4, fz >> 4))
            return {};
          const int h = w->getHeight(type, fx, fz);
          return {src.withPosition(
              {src.position.x, static_cast<double>(h), src.position.z})};
        });
  };

  dispatcher.registerCommand(
      literal("execute")
          .requiresPermission(2)
          .then(literal("run").redirect(dispatcher.root()))
          .then(buildExecuteConditionals(execRoot, literal("if"), true))
          .then(buildExecuteConditionals(execRoot, literal("unless"), false))
          .then(literal("store")
                    .then(buildExecuteStoreBranch(execRoot, true))
                    .then(buildExecuteStoreBranch(execRoot, false)))
          .then(literal("as").then(
              argument("targets", Node::ArgumentKind::Entities)
                  .fork(execRoot,
                        [](const Context &ctx, const Source &src,
                           const CommandContext &cc) -> std::vector<Source> {
                          auto entities =
                              cc.getSelector("targets").findEntities(ctx, src);
                          std::vector<Source> out;
                          out.reserve(entities.size());
                          for (Entity *e : entities)
                            out.push_back(src.withEntity(e));
                          return out;
                        })))
          .then(literal("at").then(
              argument("targets", Node::ArgumentKind::Entities)
                  .fork(execRoot,
                        [](const Context &ctx, const Source &src,
                           const CommandContext &cc) -> std::vector<Source> {
                          auto entities =
                              cc.getSelector("targets").findEntities(ctx, src);
                          std::vector<Source> out;
                          out.reserve(entities.size());
                          for (Entity *e : entities) {
                            World *ew = findEntityWorld(ctx, src, e);
                            out.push_back(src.withWorld(ew ? ew : src.world)
                                              .withPosition(e->position)
                                              .withRotation(e->yaw, e->pitch));
                          }
                          return out;
                        })))
          .then(
              literal("on")
                  .then(literal("owner").fork(
                      execRoot,
                      oneToOneRelation([](const Context &ctx, const Source &src,
                                          Entity &e) -> Entity * {
                        World *w = resolveWorld(ctx, src);
                        if (auto *tame = dynamic_cast<TamableAnimal *>(&e);
                            tame && w) {
                          return tame->getOwner(*w).get();
                        }
                        if (auto *horse = dynamic_cast<AbstractHorse *>(&e);
                            horse && horse->ownerUuid().has_value()) {
                          return findEntityByUuidInContext(ctx, src,
                                                           *horse->ownerUuid());
                        }
                        return nullptr;
                      })))
                  .then(literal("leasher").fork(
                      execRoot,
                      oneToOneRelation([](const Context &ctx, const Source &src,
                                          Entity &e) -> Entity * {
                        if (auto *mob = dynamic_cast<Mob *>(&e);
                            mob && mob->isLeashed() &&
                            mob->leashHolderUuid().has_value()) {
                          return findEntityByUuidInContext(
                              ctx, src, *mob->leashHolderUuid());
                        }
                        return nullptr;
                      })))
                  .then(literal("target").fork(
                      execRoot,
                      oneToOneRelation(
                          [](const Context &, const Source &,
                             Entity &e) -> Entity * {
                            if (auto *mob = dynamic_cast<Mob *>(&e))
                              return mob->getTarget().get();
                            return nullptr;
                          })))
                  .then(literal("attacker").fork(
                      execRoot,
                      oneToOneRelation(
                          [](const Context &, const Source &,
                             Entity &e) -> Entity * {
                            if (auto *living = dynamic_cast<LivingEntity *>(&e))
                              return living->lastHurtByMob().get();
                            return nullptr;
                          })))
                  .then(literal("vehicle").fork(
                      execRoot,
                      oneToOneRelation(
                          [](const Context &, const Source &,
                             Entity &e) -> Entity * {
                            return e.getVehicle().get();
                          })))
                  .then(literal("controller").fork(
                      execRoot,
                      oneToOneRelation(
                          [](const Context &, const Source &,
                             Entity &e) -> Entity * {
                            return e.getControllingPassenger().get();
                          })))
                  .then(literal("origin").fork(
                      execRoot,
                      oneToOneRelation([](const Context &ctx, const Source &src,
                                          Entity &e) -> Entity * {
                        World *w = resolveWorld(ctx, src);
                        if (!w)
                          return nullptr;
                        // ItemEntity.getOwner is the thrower, not the pickup target.
                        if (auto *item = dynamic_cast<ItemEntity *>(&e)) {
                          if (!item->thrower)
                            return nullptr;
                          return findEntityByUuidInContext(ctx, src,
                                                           *item->thrower);
                        }
                        if (auto *proj = dynamic_cast<Projectile *>(&e))
                          return proj->getOwner(*w);
                        if (auto *tnt = dynamic_cast<PrimedTnt *>(&e))
                          return tnt->getOwner(*w);
                        if (auto *cloud = dynamic_cast<AreaEffectCloud *>(&e))
                          return cloud->owner(*w);
                        if (auto *fangs = dynamic_cast<EvokerFangs *>(&e))
                          return fangs->getOwner(*w);
                        if (auto *vex = dynamic_cast<Vex *>(&e))
                          return vex->getOwner(*w);
                        return nullptr;
                      })))
                  .then(literal("passengers").fork(
                      execRoot,
                      [](const Context &, const Source &src,
                         const CommandContext &) -> std::vector<Source> {
                        if (!src.entity)
                          return {};
                        std::vector<Source> out;
                        for (const auto &p : src.entity->getPassengers()) {
                          if (p && !p->isRemoved())
                            out.push_back(src.withEntity(p.get()));
                        }
                        return out;
                      })))
          .then(literal("summon").then(
              argument("entity", Node::ArgumentKind::Resource)
                  .registry("minecraft:entity_type")
                  .suggests(std::move(entitySuggestions))
                  .redirect(
                      execRoot,
                      [](const Context &ctx, const Source &src,
                         const CommandContext &cc) -> std::vector<Source> {
                        World *w = resolveWorld(ctx, src);
                        if (!w || !isInSpawnableBounds(src.position))
                          return {};
                        const std::string entId =
                            normalizeExecResourceId(cc.getString("entity"));
                        std::shared_ptr<Entity> spawned =
                            createEntityById(*w, entId, src.position);
                        if (!spawned)
                          return {};
                        spawned->setYHeadRot(0.0f);
                        if (auto *mob = dynamic_cast<Mob *>(spawned.get())) {
                          mob->finalizeSpawn(*w, SpawnGroupData{},
                                             EntitySpawnReason::Command);
                        }
                        Entity *rawPtr = spawned.get();
                        w->addEntity(std::move(spawned));
                        return {src.withEntity(rawPtr)};
                      })))
          .then(
              literal("positioned")
                  .then(argument("pos", Node::ArgumentKind::Vec3)
                            .redirect(execRoot,
                                      [](const Context &, const Source &src,
                                         const CommandContext &cc)
                                          -> std::vector<Source> {
                                        return {src.withPosition(
                                                       cc.getCoords("pos")
                                                           .resolve(src))
                                                    .withAnchor(
                                                        EntityAnchor::Feet)};
                                      }))
                  .then(literal("as").then(
                      argument("targets", Node::ArgumentKind::Entities)
                          .fork(execRoot,
                                [](const Context &ctx, const Source &src,
                                   const CommandContext &cc)
                                    -> std::vector<Source> {
                                  auto entities = cc.getSelector("targets")
                                                      .findEntities(ctx, src);
                                  std::vector<Source> out;
                                  out.reserve(entities.size());
                                  for (Entity *e : entities) {
                                    out.push_back(
                                        src.withPosition(e->position));
                                  }
                                  return out;
                                })))
                  .then(literal("over")
                            .then(heightmapOverBranch(
                                "world_surface", HeightmapType::WorldSurface))
                            .then(heightmapOverBranch(
                                "motion_blocking",
                                HeightmapType::MotionBlocking))
                            .then(heightmapOverBranch(
                                "motion_blocking_no_leaves",
                                HeightmapType::MotionBlockingNoLeaves))
                            .then(heightmapOverBranch(
                                "ocean_floor", HeightmapType::OceanFloor))))
          .then(
              literal("rotated")
                  .then(argument("rot", Node::ArgumentKind::Rotation)
                            .redirect(execRoot,
                                      [](const Context &, const Source &src,
                                         const CommandContext &cc)
                                          -> std::vector<Source> {
                                        auto [yaw, pitch] =
                                            cc.getRotation("rot").resolve(src);
                                        return {src.withRotation(
                                            wrapDegrees(yaw),
                                            wrapDegrees(pitch))};
                                      }))
                  .then(literal("as").then(
                      argument("targets", Node::ArgumentKind::Entities)
                          .fork(execRoot,
                                [](const Context &ctx, const Source &src,
                                   const CommandContext &cc)
                                    -> std::vector<Source> {
                                  auto entities = cc.getSelector("targets")
                                                      .findEntities(ctx, src);
                                  std::vector<Source> out;
                                  out.reserve(entities.size());
                                  for (Entity *e : entities) {
                                    out.push_back(
                                        src.withRotation(e->yaw, e->pitch));
                                  }
                                  return out;
                                }))))
          .then(
              literal("facing")
                  .then(literal("entity").then(
                      argument("targets", Node::ArgumentKind::Entities)
                          .then(
                              argument("anchor",
                                       Node::ArgumentKind::EntityAnchor)
                                  .fork(execRoot,
                                        [](const Context &ctx,
                                           const Source &src,
                                           const CommandContext &cc)
                                            -> std::vector<Source> {
                                          auto entities =
                                              cc.getSelector("targets")
                                                  .findEntities(ctx, src);
                                          const EntityAnchor anchor =
                                              cc.getAnchor("anchor");
                                          const Vec3 from =
                                              src.anchorPosition();
                                          std::vector<Source> out;
                                          out.reserve(entities.size());
                                          for (Entity *e : entities) {
                                            const Vec3 to =
                                                (anchor == EntityAnchor::Eyes)
                                                    ? e->eyePosition()
                                                    : e->position;
                                            auto [yaw, pitch] =
                                                computeFacing(from, to);
                                            out.push_back(
                                                src.withRotation(yaw, pitch));
                                          }
                                          return out;
                                        }))))
                  .then(argument("pos", Node::ArgumentKind::Vec3)
                            .redirect(execRoot,
                                      [](const Context &, const Source &src,
                                         const CommandContext &cc)
                                          -> std::vector<Source> {
                                        const Vec3 to =
                                            cc.getCoords("pos").resolve(src);
                                        auto [yaw, pitch] = computeFacing(
                                            src.anchorPosition(), to);
                                        return {src.withRotation(yaw, pitch)};
                                      })))
          .then(literal("align").then(
              argument("axes", Node::ArgumentKind::Swizzle)
                  .redirect(execRoot,
                            [](const Context &, const Source &src,
                               const CommandContext &cc)
                                -> std::vector<Source> {
                              const SwizzleMask axes = cc.getSwizzle("axes");
                              Vec3 p = src.position;
                              if (axes.hasX())
                                p.x = std::floor(p.x);
                              if (axes.hasY())
                                p.y = std::floor(p.y);
                              if (axes.hasZ())
                                p.z = std::floor(p.z);
                              return {src.withPosition(p)};
                            })))
          .then(literal("anchored").then(
              argument("anchor", Node::ArgumentKind::EntityAnchor)
                  .redirect(execRoot,
                            [](const Context &, const Source &src,
                               const CommandContext &cc)
                                -> std::vector<Source> {
                              return {src.withAnchor(cc.getAnchor("anchor"))};
                            })))
          .then(literal("in").then(
              argument("dimension", Node::ArgumentKind::Dimension)
                  .redirect(execRoot,
                            [](const Context &ctx, const Source &src,
                               const CommandContext &cc)
                                -> std::vector<Source> {
                              World *w = findWorldByDimension(
                                  ctx, src, cc.getString("dimension"));
                              if (!w)
                                return {};
                              if (src.world == nullptr &&
                                  ctx.world != nullptr) {
                                Source base = src;
                                base.world = ctx.world;
                                return {base.withWorld(w)};
                              }
                              return {src.withWorld(w)};
                            }))));
}

} // namespace tuff::command
