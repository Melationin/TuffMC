#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "world/entity/internal.hpp"
#include "tuff/simulation/entity_tick_pass.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <random>

namespace tuff {
namespace entity_codec {
bool isTntGeneralRecord(const nbt::Tag &entry);
}

std::array<std::int32_t, 4> generateEntityUuid() {
  static thread_local std::mt19937_64 generator([] {
    std::random_device device;
    std::seed_seq seed{device(), device(), device(), device()};
    return std::mt19937_64(seed);
  }());
  std::uint64_t high = 0;
  std::uint64_t low = 0;
  do {
    high = generator();
    low = generator();
    high = (high & 0xFFFFFFFFFFFF0FFFull) | 0x0000000000004000ull;
    low = (low & 0x3FFFFFFFFFFFFFFFull) | 0x8000000000000000ull;
  } while (high == 0 && low == 0);
  return {static_cast<std::int32_t>(high >> 32),
          static_cast<std::int32_t>(high),
          static_cast<std::int32_t>(low >> 32),
          static_cast<std::int32_t>(low)};
}
int World::allocateEntityId() { return nextEntityId++; }
const EntitySectionBucket *
World::findEntitySectionBucket(std::uint64_t key) const {
  return entityManager_ ? entityManager_->storage().getSection(key) : nullptr;
}
const EntitySectionStorage &World::entitySectionStorage() const noexcept {
  return entityManager_->storage();
}
EntitySectionManager &World::entitySectionManager() noexcept {
  return *entityManager_;
}
const EntitySectionManager &World::entitySectionManager() const noexcept {
  return *entityManager_;
}
bool World::hasEntityUuid(
    const std::array<std::int32_t, 4> &uuid) const {
  return entityManager_->hasUuid(uuid);
}
std::shared_ptr<Entity> World::addEntity(std::shared_ptr<Entity> entity) {
  return addEntityWithId(std::move(entity), 0);
}

bool World::registerSubEntity(Entity &subEntity) {
  return entityManager_ ? entityManager_->registerEntity(subEntity) : false;
}

void World::unregisterSubEntity(Entity &subEntity) {
  subEntity.discard();
}

std::shared_ptr<Entity> World::addEntityWithId(std::shared_ptr<Entity> entity,
                                               int fixedId) {
  // Matches ServerLevel.addEntity (ServerLevel.java:983-989) and
  // PersistentEntitySectionManager.addEntityUuid (lines 62-82): reject null,
  // removed, already-registered entities, or duplicate UUIDs BEFORE mutating
  // entity->id, nextEntityId, or any spatial/tick index so live tickList_
  // entries can never become desynchronized (preventing UAF on removal).
  if (!entity || entity->isRemoved())
    return nullptr;
  if (entity->levelCallback_ != nullptr || entity->sectionBucket_ != nullptr ||
      std::find(entities.begin(), entities.end(), entity) != entities.end()) {
    return nullptr;
  }
  if (entity->uuid != std::array<std::int32_t, 4>{} &&
      hasEntityUuid(entity->uuid)) {
    return nullptr;
  }
  if (fixedId > 0 && entityManager_->tickList().contains(fixedId)) {
    return nullptr;
  }
  const int prevId = entity->id;
  entity->syncDataFields();
  if (fixedId > 0) {
    entity->id = fixedId;
    nextEntityId = std::max(nextEntityId, fixedId + 1);
  } else {
    entity->id = allocateEntityId();
  }
  if (entity->uuid == std::array<std::int32_t, 4>{}) {
    do {
      entity->uuid = generateEntityUuid();
    } while (hasEntityUuid(entity->uuid));
  }
  entity->removalObserved_ = false;
  entities.push_back(entity);
  if (!entityManager_->registerEntity(*entity)) {
    entities.pop_back();
    entity->id = prevId;
    return nullptr;
  }
  if (entity->isPlayer())
    playerGrid_.add(*entity);
  if (entity->isItemEntity())
    wakeHopperItemWatchers(entity->position);
  if (observers().managedEntityMutationObserver && !entity->isPlayer())
    observers().managedEntityMutationObserver(entity->position, entity->position,
                                  entity->uuid, false);
  if (observers().entityAddedObserver)
    observers().entityAddedObserver(*entity);
  entity->lastWorld_ = this;
  entity->onAddedToWorld(*this);
  return entity;
}
void World::notifyEntityRemoved(Entity &entity) {
  entity.onRemovedFromWorld(*this);
  if (entity.isPlayer())
    playerGrid_.remove(entity);
  if (observers().entityRemovedObserver && !entity.removalObserved_) {
    entity.removalObserved_ = true;
    observers().entityRemovedObserver(entity.id);
  }
}
void World::onPlayerMoved(Entity &player) {
  playerGrid_.updatePosition(player);
}
void World::onPlayerSpectatorChanged(Entity &player) {
  playerGrid_.updateSpectator(player);
}
void World::removeEntity(const std::shared_ptr<Entity> &entity) {
  if (entity)
    entity->discard();
}
void World::broadcastEntityEvent(const Entity &entity, std::uint8_t eventId) {
  broadcastEntityEvent(
      entity, eventId,
      static_cast<std::uint8_t>(EntityEventScope::TrackingAndSelf));
}
void World::broadcastEntityEvent(const Entity &entity, std::uint8_t eventId,
                                 std::uint8_t scope) {
  if (entity.id <= 0)
    return;
  switch (static_cast<EntityEventScope>(scope)) {
  case EntityEventScope::TrackingAndSelf:
    if (observers().entityEventObserver)
      observers().entityEventObserver(entity.id, eventId);
    break;
  case EntityEventScope::TrackingOnly:
    if (observers().entityEventTrackingOnlyObserver)
      observers().entityEventTrackingOnlyObserver(entity.id, eventId);
    break;
  case EntityEventScope::SelfOnly:
    if (observers().entityEventSelfOnlyObserver)
      observers().entityEventSelfOnlyObserver(entity.id, eventId);
    break;
  }
}
void World::broadcastEntityEventToTrackingOnly(const Entity &entity,
                                             std::uint8_t eventId) {
  broadcastEntityEvent(
      entity, eventId,
      static_cast<std::uint8_t>(EntityEventScope::TrackingOnly));
}
void World::sendEntityEventToSelf(const Entity &entity, std::uint8_t eventId) {
  broadcastEntityEvent(entity, eventId,
                       static_cast<std::uint8_t>(EntityEventScope::SelfOnly));
}
bool World::detachEntityForDimensionTransfer(
    const std::shared_ptr<Entity> &entity) {
  if (!entity)
    return false;
  auto it = std::find(entities.begin(), entities.end(), entity);
  if (it == entities.end())
    return false;
  if (observers().managedEntityMutationObserver && !entity->isPlayer())
    observers().managedEntityMutationObserver(entity->position, entity->position,
                                  entity->uuid, true);
  if (entity->isPlayer())
    playerGrid_.remove(*entity);
  prepareEntityDimensionTransfer(*this, *entity);
  notifyEntityRemoved(*entity);
  entityManager_->detachEntity(*entity);
  entities.erase(it);
  entity->lastWorld_ = nullptr;
  entity->removed_ = false;
  entity->removalObserved_ = false;
  return true;
}
void World::queuePortalTransfer(const Entity &entity, Pos entryPos,
                                PortalKind kind) {
  if (entity.id > 0)
    pendingPortalTransferIds_.push_back({entity.id, entryPos, kind});
}
bool World::hasPendingPortalTransfer(int entityId) const noexcept {
  if (entityId <= 0)
    return false;
  for (const auto &entry : pendingPortalTransferIds_) {
    if (entry.entityId == entityId)
      return true;
  }
  return false;
}
std::vector<World::PendingPortalTransfer> World::takePendingPortalTransfers() {
  std::vector<PendingPortalTransfer> out;
  if (pendingPortalTransferIds_.empty())
    return out;
  auto queued = std::move(pendingPortalTransferIds_);
  pendingPortalTransferIds_.clear();
  out.reserve(queued.size());
  for (const auto &entry : queued) {
    for (const auto &entity : entities) {
      if (entity && entity->id == entry.entityId && !entity->isRemoved()) {
        out.push_back({entity, entry.entryPos, entry.kind});
        break;
      }
    }
  }
  return out;
}
namespace {
inline bool isContextualCollisionBlock(const BlockState &state) noexcept {
  return blockShapeBehaviours(state.block()).getCollisionShape != nullptr;
}

// Matches AABB.clip(double..., Vec3 from, Vec3 to) (AABB.java:293-398):
// tests only entering faces with 0.0 < s < 1.0, returning std::nullopt when
// `from` starts strictly inside the box and moves out.
std::optional<Vec3> clipAabbEntryFace(const Aabb &bb, Vec3 from, Vec3 to) {
  double scale = 1.0;
  bool hit = false;
  const double dx = to.x - from.x;
  const double dy = to.y - from.y;
  const double dz = to.z - from.z;
  auto clipPoint = [&](double da, double db, double dc, double plane,
                       double minB, double maxB, double minC, double maxC,
                       double fromA, double fromB, double fromC) {
    const double s = (plane - fromA) / da;
    const double pb = fromB + s * db;
    const double pc = fromC + s * dc;
    if (0.0 < s && s < scale && minB - 1.0e-7 < pb && pb < maxB + 1.0e-7 &&
        minC - 1.0e-7 < pc && pc < maxC + 1.0e-7) {
      scale = s;
      hit = true;
    }
  };
  if (dx > 1.0e-7) {
    clipPoint(dx, dy, dz, bb.minX, bb.minY, bb.maxY, bb.minZ, bb.maxZ, from.x,
              from.y, from.z);
  } else if (dx < -1.0e-7) {
    clipPoint(dx, dy, dz, bb.maxX, bb.minY, bb.maxY, bb.minZ, bb.maxZ, from.x,
              from.y, from.z);
  }
  if (dy > 1.0e-7) {
    clipPoint(dy, dz, dx, bb.minY, bb.minZ, bb.maxZ, bb.minX, bb.maxX, from.y,
              from.z, from.x);
  } else if (dy < -1.0e-7) {
    clipPoint(dy, dz, dx, bb.maxY, bb.minZ, bb.maxZ, bb.minX, bb.maxX, from.y,
              from.z, from.x);
  }
  if (dz > 1.0e-7) {
    clipPoint(dz, dx, dy, bb.minZ, bb.minX, bb.maxX, bb.minY, bb.maxY, from.z,
              from.x, from.y);
  } else if (dz < -1.0e-7) {
    clipPoint(dz, dx, dy, bb.maxZ, bb.minX, bb.maxX, bb.minY, bb.maxY, from.z,
              from.x, from.y);
  }
  if (!hit)
    return std::nullopt;
  return Vec3{from.x + scale * dx, from.y + scale * dy, from.z + scale * dz};
}

inline bool aabbIntersectsInline(const Aabb &a, const Aabb &b) noexcept {
  return a.minX < b.maxX && a.maxX > b.minX && a.minY < b.maxY &&
         a.maxY > b.minY && a.minZ < b.maxZ && a.maxZ > b.minZ;
}

inline bool computePushImpulse(double otherX, double otherZ, double sx,
                               double sz, double &outDx,
                               double &outDz) noexcept {
  const double dx = otherX - sx;
  const double dz = otherZ - sz;
  const double distMax = std::max(std::abs(dx), std::abs(dz));
  if (distMax < 0.01)
    return false;
  // 原版语义：s = sqrt(distMax)，inv = min(1.0, 1.0 / s)，
  // (dx / s) * inv * 0.05 = dx * (distMax <= 1.0 ? 0.05 / sqrt(distMax) : 0.05 / distMax)，
  // 将 3 次双精度除法降为 1 次（且 distMax > 1.0 时免除 sqrt）。
  const double scale =
      (distMax <= 1.0) ? (0.05 / std::sqrt(distMax)) : (0.05 / distMax);
  outDx = dx * scale;
  outDz = dz * scale;
  return true;
}
} // namespace

std::vector<Entity *> World::entitiesIn(const Aabb &box) const {
  std::vector<Entity *> result;
  const double qMinX = box.minX;
  const double qMinY = box.minY;
  const double qMinZ = box.minZ;
  const double qMaxX = box.maxX;
  const double qMaxY = box.maxY;
  const double qMaxZ = box.maxZ;
  entityManager_->storage().forEachAccessibleNonEmptySection(
      box, [&](const EntitySectionBucket &bucket) {
        if (bucket.active.empty())
          return;
        const std::size_t n = bucket.entities.size();
        const Aabb *boxes = bucket.boxes.data();
        Entity *const *ptrs = bucket.entities.data();
        if (bucket.active.count == n) {
          for (std::size_t i = 0; i < n; ++i) {
            const Aabb &b = boxes[i];
            if (b.minX < qMaxX && b.maxX > qMinX && b.minY < qMaxY &&
                b.maxY > qMinY && b.minZ < qMaxZ && b.maxZ > qMinZ) {
              result.push_back(ptrs[i]);
            }
          }
          return;
        }
        const std::size_t words = bucket.wordCount();
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t word = bucket.active.wordAt(w);
          while (word != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
            word &= (word - 1ull);
            const std::size_t idx = (w << 6u) | bit;
            const Aabb &b = boxes[idx];
            if (b.minX < qMaxX && b.maxX > qMinX && b.minY < qMaxY &&
                b.maxY > qMinY && b.minZ < qMaxZ && b.maxZ > qMinZ) {
              if (Entity *entity = ptrs[idx])
                result.push_back(entity);
            }
          }
        }
      });
  return result;
}
bool World::visitEntitiesInFlags(const Aabb &box, std::uint8_t anyFlagsMask,
                                 void *ctx,
                                 bool (*callback)(void *, Entity &)) const {
  const bool activeOnly =
      anyFlagsMask == 0 ||
      anyFlagsMask == static_cast<std::uint8_t>(EntitySectionFlag::Active);
  const bool wantPushable =
      (anyFlagsMask & static_cast<std::uint8_t>(EntitySectionFlag::Pushable)) !=
      0;
  const bool wantHardCollider =
      (anyFlagsMask &
       static_cast<std::uint8_t>(EntitySectionFlag::HardCollider)) != 0;
  const bool wantMinecart =
      (anyFlagsMask & static_cast<std::uint8_t>(EntitySectionFlag::Minecart)) !=
      0;
  const bool wantItem =
      (anyFlagsMask & static_cast<std::uint8_t>(EntitySectionFlag::Item)) != 0;
  bool completed = true;
  entityManager_->storage().forEachAccessibleNonEmptySection(
      box, [&](const EntitySectionBucket &bucket) -> bool {
        if (bucket.active.empty())
          return true;
        if (!activeOnly) {
          const bool anyCandidate =
              (wantPushable && !bucket.pushable.empty()) ||
              (wantHardCollider && !bucket.hardCollider.empty()) ||
              (wantMinecart && !bucket.minecart.empty()) ||
              (wantItem && !bucket.item.empty());
          if (!anyCandidate)
            return true;
        }
        const std::size_t words = bucket.wordCount();
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t word = bucket.active.wordAt(w);
          if (word == 0ull)
            continue;
          if (!activeOnly) {
            std::uint64_t typeWord = 0ull;
            if (wantPushable)
              typeWord |= bucket.pushable.wordAt(w);
            if (wantHardCollider)
              typeWord |= bucket.hardCollider.wordAt(w);
            if (wantMinecart)
              typeWord |= bucket.minecart.wordAt(w);
            if (wantItem)
              typeWord |= bucket.item.wordAt(w);
            word &= typeWord;
          }
          while (word != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
            word &= (word - 1ull);
            const std::size_t idx = (w << 6u) | bit;
            if (!aabbIntersectsInline(bucket.boxes[idx], box))
              continue;
            Entity *entity = bucket.entities[idx];
            if (!entity || entity->isRemoved())
              continue;
            if (!callback(ctx, *entity)) {
              completed = false;
              return false;
            }
          }
        }
        return true;
      });
  return completed;
}
bool World::visitEntitiesOfTypes(const Aabb &box,
                                 std::span<const std::uint16_t> typeIds,
                                 void *ctx,
                                 bool (*callback)(void *, Entity &)) const {
  if (typeIds.empty())
    return true;
  const auto &storage = entityManager_->storage();
  if (!storage.hasAnyOfTypes(typeIds))
    return true;
  std::array<std::uint64_t, 3> queryMask{};
  for (std::uint16_t tid : typeIds) {
    if (tid < EntitySectionBucket::kMaxIndexedTypeId)
      queryMask[tid >> 6u] |= (1ull << (tid & 63u));
  }
  bool completed = true;
  storage.forEachAccessibleNonEmptySection(
      box, [&](const EntitySectionBucket &bucket) -> bool {
        if (bucket.active.empty())
          return true;
        const std::uint64_t m0 = bucket.typeMask[0] & queryMask[0];
        const std::uint64_t m1 = bucket.typeMask[1] & queryMask[1];
        const std::uint64_t m2 = bucket.typeMask[2] & queryMask[2];
        if ((m0 | m1 | m2) == 0ull) {
          return true;
        }
        // Only binary-search the live matched types (skips all tombstone TypePlanes).
        const EntitySectionBucket::BitPlane *planes[8];
        std::size_t planeCount = 0;
        std::vector<const EntitySectionBucket::BitPlane *> overflowPlanes;
        const std::uint64_t matchedWords[3] = {m0, m1, m2};
        for (std::size_t mw = 0; mw < 3u; ++mw) {
          std::uint64_t bits = matchedWords[mw];
          while (bits != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(bits));
            bits &= (bits - 1ull);
            const std::uint16_t tid =
                static_cast<std::uint16_t>((mw << 6u) | bit);
            const EntitySectionBucket::BitPlane *bp =
                bucket.findTypePlane(tid);
            if (!bp || bp->empty())
              continue;
            if (planeCount < 8u)
              planes[planeCount++] = bp;
            else
              overflowPlanes.push_back(bp);
          }
        }
        if (planeCount == 0u)
          return true;
        const std::size_t words = bucket.wordCount();
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t typeWord = 0ull;
          for (std::size_t p = 0; p < planeCount; ++p)
            typeWord |= planes[p]->wordAt(w);
          for (const auto *bp : overflowPlanes)
            typeWord |= bp->wordAt(w);
          std::uint64_t word = bucket.active.wordAt(w) & typeWord;
          while (word != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
            word &= (word - 1ull);
            const std::size_t idx = (w << 6u) | bit;
            if (!aabbIntersectsInline(bucket.boxes[idx], box))
              continue;
            Entity *entity = bucket.entities[idx];
            if (!entity || entity->isRemoved())
              continue;
            if (!callback(ctx, *entity)) {
              completed = false;
              return false;
            }
          }
        }
        return true;
      });
  return completed;
}
namespace {
bool isClimbingForPush(World &world, const Entity &entity) {
  if (!entity.isLiving())
    return false;
  auto &living = const_cast<LivingEntity &>(
      static_cast<const LivingEntity &>(entity));
  return living.onClimbableCached(world);
}
} // namespace

bool World::isEntityPushableBy(const Entity &pusher,
                               const Entity &candidate) const {
  if (candidate.isRemoved() || candidate.isSpectator() ||
      !candidate.isPushable() ||
      isClimbingForPush(const_cast<World &>(*this), candidate)) {
    return false;
  }
  const bool hasTeams =
      scoreboard_ != nullptr && !scoreboard_->listPlayerTeams().empty();
  if (!hasTeams)
    return true;
  const PlayerTeam *ownTeam =
      scoreboard_->getPlayersTeam(entityScoreboardName(pusher));
  const TeamCollisionRule ownRule =
      ownTeam != nullptr ? ownTeam->collisionRule : TeamCollisionRule::Always;
  if (ownRule == TeamCollisionRule::Never)
    return false;
  const PlayerTeam *theirTeam =
      scoreboard_->getPlayersTeam(entityScoreboardName(candidate));
  const TeamCollisionRule theirRule =
      theirTeam != nullptr ? theirTeam->collisionRule
                           : TeamCollisionRule::Always;
  if (theirRule == TeamCollisionRule::Never)
    return false;
  const bool sameTeam =
      ownTeam != nullptr && theirTeam != nullptr && ownTeam == theirTeam;
  if ((ownRule == TeamCollisionRule::PushOwnTeam ||
       theirRule == TeamCollisionRule::PushOwnTeam) &&
      sameTeam) {
    return false;
  }
  return (ownRule != TeamCollisionRule::PushOtherTeams &&
          theirRule != TeamCollisionRule::PushOtherTeams) ||
         sameTeam;
}
int World::pushLivingEntities(Entity &self, const Aabb &box, bool applyPush,
                              bool selfCanReceivePush, bool selfPassenger,
                              const Entity *selfRoot, double sx, double sz,
                              double &selfAccX, double &selfAccZ,
                              bool &anySelfPush) {
  auto &storage = entityManager_->storage();
  if (storage.empty() || storage.totalPushables() == 0u)
    return 0;

  // Matches EntitySelector.pushableBy (EntitySelector.java:27-52):
  // evaluate scoreboard team collision rules BEFORE counting candidates for
  // maxEntityCramming or applying push impulses.
  const bool hasTeams =
      scoreboard_ != nullptr && !scoreboard_->listPlayerTeams().empty();
  const bool noClimbable = !anyClimbableBlockPossible_;
  auto isSelfClimbing = [&]() -> bool {
    if (self.isLiving())
      return static_cast<LivingEntity &>(self).onClimbableCached(*this);
    return false;
  };

  const int xMin = blockToSection(box.minX - 2.0);
  const int yMin = blockToSection(box.minY - 4.0);
  const int zMin = blockToSection(box.minZ - 2.0);
  const int xMax = blockToSection(box.maxX + 2.0);
  const int yMax = blockToSection(box.maxY);
  const int zMax = blockToSection(box.maxZ + 2.0);
  const bool singleSelfSection =
      self.sectionBucket_ != nullptr && xMin == xMax && yMin == yMax &&
      zMin == zMax && self.entitySection == sectionPosKey(xMin, yMin, zMin);

  // Single-pass streaming fast path: when cramming is disabled, no scoreboard
  // teams exist, and self is an ordinary non-passenger entity with physics,
  // Phase 2 is a no-op and push impulses can be streamed directly from SoA
  // bucket arrays without candidate collection, virtual calls, or heap allocs.
  if (rules.maxEntityCramming <= 0 && !hasTeams && applyPush &&
      !self.noPhysics && !selfPassenger) {
    const bool selfOnClimbable = isSelfClimbing();
    const bool curSelfCanReceivePush = selfCanReceivePush && !selfOnClimbable;

    auto scanBucketFast = [&](EntitySectionBucket &bucket) {
      if (bucket.active.empty() || bucket.pushable.empty())
        return;
      const std::size_t words = bucket.wordCount();
      const Aabb *boxes = bucket.boxes.data();
      const EntitySectionBucket::PosXZ *posXZ = bucket.posXZ.data();
      Entity *const *entities = bucket.entities.data();
      const bool isSelfBucket = (&bucket == self.sectionBucket_);
      const std::size_t selfIdx = self.entitySectionIndex;
      const std::size_t selfWord =
          (isSelfBucket && selfIdx < bucket.size()) ? (selfIdx >> 6u)
                                                    : ~std::size_t{0};
      const std::uint64_t selfMask =
          (selfWord != ~std::size_t{0}) ? ~(1ull << (selfIdx & 63u)) : ~0ull;

      for (std::size_t w = 0; w < words; ++w) {
        std::uint64_t activePush =
            bucket.active.wordAt(w) & bucket.pushable.wordAt(w);
        if (w == selfWord)
          activePush &= selfMask;
        if (activePush == 0ull)
          continue;
        const std::uint64_t simpleWord =
            activePush & bucket.simplePushTarget.wordAt(w);
        std::uint64_t fastWord = noClimbable ? simpleWord : 0ull;
        std::uint64_t climbSimpleWord = noClimbable ? 0ull : simpleWord;
        std::uint64_t slowWord = activePush & ~simpleWord;

        while (fastWord != 0ull) {
          const unsigned bit =
              static_cast<unsigned>(std::countr_zero(fastWord));
          fastWord &= (fastWord - 1ull);
          const std::size_t idx = (w << 6u) | bit;
          if (!aabbIntersectsInline(boxes[idx], box))
            continue;
          double dx = 0.0;
          double dz = 0.0;
          if (!computePushImpulse(posXZ[idx].x, posXZ[idx].z, sx, sz, dx, dz))
            continue;
          if (curSelfCanReceivePush) {
            selfAccX -= dx;
            selfAccZ -= dz;
            anySelfPush = true;
          }
          Entity *other = entities[idx];
          other->deltaMovement.x += dx;
          other->deltaMovement.z += dz;
          ++other->motionRevision;
        }
        while (climbSimpleWord != 0ull) {
          const unsigned bit =
              static_cast<unsigned>(std::countr_zero(climbSimpleWord));
          climbSimpleWord &= (climbSimpleWord - 1ull);
          const std::size_t idx = (w << 6u) | bit;
          if (!aabbIntersectsInline(boxes[idx], box))
            continue;
          Entity *other = entities[idx];
          if (isClimbingForPush(*this, *other))
            continue;
          double dx = 0.0;
          double dz = 0.0;
          if (!computePushImpulse(posXZ[idx].x, posXZ[idx].z, sx, sz, dx, dz))
            continue;
          if (curSelfCanReceivePush) {
            selfAccX -= dx;
            selfAccZ -= dz;
            anySelfPush = true;
          }
          other->deltaMovement.x += dx;
          other->deltaMovement.z += dz;
          ++other->motionRevision;
        }
        while (slowWord != 0ull) {
          const unsigned bit =
              static_cast<unsigned>(std::countr_zero(slowWord));
          slowWord &= (slowWord - 1ull);
          const std::size_t idx = (w << 6u) | bit;
          if (!aabbIntersectsInline(boxes[idx], box))
            continue;
          Entity *other = entities[idx];
          if (!other || other == &self || other->isRemoved())
            continue;
          if (other->isPlayer() &&
              (other->isSpectator() || !other->isPushable())) {
            continue;
          }
          if (!other->isPushable() || isClimbingForPush(*this, *other))
            continue;
          if (other->noPhysics)
            continue;
          if (other->isVehicleEntity() || other->canBeCollidedWith()) {
            if (selfOnClimbable && !other->isMinecart()) {
              const Vec3 savedDelta = self.deltaMovement;
              const std::uint64_t savedRev = self.motionRevision;
              other->push(self);
              self.deltaMovement = savedDelta;
              self.motionRevision = savedRev;
            } else {
              other->push(self);
            }
            continue;
          }
          if (other->isPassenger() && selfRoot == &other->getRootVehicle())
            continue;
          double dx = 0.0;
          double dz = 0.0;
          if (!computePushImpulse(other->position.x, other->position.z, sx, sz,
                                  dx, dz)) {
            continue;
          }
          if (curSelfCanReceivePush) {
            selfAccX -= dx;
            selfAccZ -= dz;
            anySelfPush = true;
          }
          if (!other->isVehicle() && other->isPushable()) {
            other->deltaMovement.x += dx;
            other->deltaMovement.z += dz;
            ++other->motionRevision;
          }
        }
      }
    };

    if (singleSelfSection) {
      if (self.sectionBucket_->isAccessible())
        scanBucketFast(*self.sectionBucket_);
    } else {
      storage.forEachAccessibleNonEmptySectionMut(box, scanBucketFast);
    }
    return 0;
  }

  const PlayerTeam *ownTeam = nullptr;
  TeamCollisionRule ownRule = TeamCollisionRule::Always;
  if (hasTeams) {
    ownTeam = scoreboard_->getPlayersTeam(entityScoreboardName(self));
    if (ownTeam != nullptr)
      ownRule = ownTeam->collisionRule;
    if (ownRule == TeamCollisionRule::Never)
      return 0;
  }
  auto isTeamPushAllowed = [&](const Entity &other) -> bool {
    if (!hasTeams)
      return true;
    const PlayerTeam *theirTeam =
        scoreboard_->getPlayersTeam(entityScoreboardName(other));
    const TeamCollisionRule theirRule =
        theirTeam != nullptr ? theirTeam->collisionRule
                             : TeamCollisionRule::Always;
    if (theirRule == TeamCollisionRule::Never)
      return false;
    const bool sameTeam =
        ownTeam != nullptr && theirTeam != nullptr && ownTeam == theirTeam;
    if ((ownRule == TeamCollisionRule::PushOwnTeam ||
         theirRule == TeamCollisionRule::PushOwnTeam) &&
        sameTeam) {
      return false;
    }
    return (ownRule != TeamCollisionRule::PushOtherTeams &&
            theirRule != TeamCollisionRule::PushOtherTeams) ||
           sameTeam;
  };

  // Phase 1: collect pushable entities (Level.getPushableEntities /
  // LivingEntity.java:3153) and count non-passenger entities for cramming.
  constexpr std::size_t kStackCandidates = 32;
  std::array<PushCandidate, kStackCandidates> stackCandidates{};
  std::size_t stackCount = 0;
  std::vector<PushCandidate> overflowCandidates;
  overflowCandidates.swap(pushCandidatesScratch_);
  overflowCandidates.clear();
  struct ScratchGuard {
    std::vector<PushCandidate> &target;
    std::vector<PushCandidate> &local;
    ~ScratchGuard() {
      local.clear();
      if (target.capacity() < local.capacity())
        target.swap(local);
    }
  } scratchGuard{pushCandidatesScratch_, overflowCandidates};
  int crammingCount = 0;

  auto appendCandidate = [&](Entity *other, bool isSimple) {
    const PushCandidate cand{other, isSimple};
    if (stackCount < kStackCandidates)
      stackCandidates[stackCount++] = cand;
    else
      overflowCandidates.push_back(cand);
  };

  auto scanBucket = [&](EntitySectionBucket &bucket) {
    if (bucket.active.empty() || bucket.pushable.empty())
      return;
    const std::size_t words = bucket.wordCount();
    const Aabb *boxes = bucket.boxes.data();
    Entity *const *entities = bucket.entities.data();
    const bool isSelfBucket = (&bucket == self.sectionBucket_);
    const std::size_t selfIdx = self.entitySectionIndex;
    const std::size_t selfWord =
        (isSelfBucket && selfIdx < bucket.size()) ? (selfIdx >> 6u)
                                                  : ~std::size_t{0};
    const std::uint64_t selfMask =
        (selfWord != ~std::size_t{0}) ? ~(1ull << (selfIdx & 63u)) : ~0ull;

    for (std::size_t w = 0; w < words; ++w) {
      std::uint64_t activePush =
          bucket.active.wordAt(w) & bucket.pushable.wordAt(w);
      if (w == selfWord)
        activePush &= selfMask;
      if (activePush == 0ull)
        continue;
      const std::uint64_t simpleWord =
          activePush & bucket.simplePushTarget.wordAt(w);
      std::uint64_t fastWord = (noClimbable && !hasTeams) ? simpleWord : 0ull;
      std::uint64_t slowWord = activePush & ~fastWord;

      while (fastWord != 0ull) {
        const unsigned bit =
            static_cast<unsigned>(std::countr_zero(fastWord));
        fastWord &= (fastWord - 1ull);
        const std::size_t idx = (w << 6u) | bit;
        if (!aabbIntersectsInline(boxes[idx], box))
          continue;
        appendCandidate(entities[idx], true);
        ++crammingCount;
      }
      while (slowWord != 0ull) {
        const unsigned bit =
            static_cast<unsigned>(std::countr_zero(slowWord));
        slowWord &= (slowWord - 1ull);
        const std::size_t idx = (w << 6u) | bit;
        if (!aabbIntersectsInline(boxes[idx], box))
          continue;
        Entity *other = entities[idx];
        if (!other || other == &self || other->isRemoved())
          continue;
        const bool isSimple = ((simpleWord >> bit) & 1ull) != 0ull;
        if (isSimple) {
          if (!noClimbable && isClimbingForPush(*this, *other))
            continue;
          if (hasTeams && !isTeamPushAllowed(*other))
            continue;
          appendCandidate(other, true);
          ++crammingCount;
          continue;
        }
        // Player spectators may be toggled directly without syncSectionPushable.
        if (other->isPlayer() && (other->isSpectator() || !other->isPushable()))
          continue;
        // Matches LivingEntity.isPushable (LivingEntity.java:3295-3298):
        // living entities currently climbing a ladder/vine/scaffolding are not
        // pushable and do not count toward maxEntityCramming.
        if (!other->isPushable() || isClimbingForPush(*this, *other))
          continue;
        if (!isTeamPushAllowed(*other))
          continue;
        appendCandidate(other, false);
        if (!other->isPassenger())
          ++crammingCount;
      }
    }
  };
  if (singleSelfSection) {
    if (self.sectionBucket_->isAccessible())
      scanBucket(*self.sectionBucket_);
  } else {
    storage.forEachAccessibleNonEmptySectionMut(box, scanBucket);
  }

  const std::size_t totalCandidates = stackCount + overflowCandidates.size();
  if (totalCandidates == 0u)
    return 0;

  // Phase 2: apply cramming damage BEFORE pushing targets
  // (LivingEntity.java:3155-3170).
  bool selfOnClimbable = isSelfClimbing();
  double curSx = sx;
  double curSz = sz;
  bool curSelfCanReceivePush = selfCanReceivePush && !selfOnClimbable;
  bool curSelfPassenger = selfPassenger;
  const Entity *curSelfRoot = selfRoot;
  bool didHurtSelf = false;
  const int maxCramming = rules.maxEntityCramming;
  if (maxCramming > 0 &&
      static_cast<int>(totalCandidates) > maxCramming - 1 &&
      self.getRandom().nextInt(4) == 0) {
    if (crammingCount > maxCramming - 1) {
      didHurtSelf = true;
      self.hurtServer(*this, DamageSource::fromKind(DamageKind::Cramming),
                      6.0f);
      selfOnClimbable = isSelfClimbing();
      curSx = self.position.x;
      curSz = self.position.z;
      curSelfCanReceivePush = applyPush && !self.isVehicle() &&
                              self.isPushable() && !selfOnClimbable &&
                              !self.isRemoved() && !self.noPhysics;
      curSelfPassenger = applyPush && self.isPassenger();
      curSelfRoot = curSelfPassenger ? &self.getRootVehicle() : &self;
    }
  }

  // Phase 3: apply push impulses to collected targets (LivingEntity.java:3172-3174).
  if (applyPush && !self.noPhysics) {
    const bool allowSimpleFastPush = !didHurtSelf && !curSelfPassenger;
    auto applyImpulse = [&](const PushCandidate &cand) {
      Entity *other = cand.entity;
      if (allowSimpleFastPush && cand.simple) {
        double dx = 0.0;
        double dz = 0.0;
        if (!computePushImpulse(other->position.x, other->position.z, curSx,
                                curSz, dx, dz)) {
          return;
        }
        if (curSelfCanReceivePush) {
          selfAccX -= dx;
          selfAccZ -= dz;
          anySelfPush = true;
        }
        other->deltaMovement.x += dx;
        other->deltaMovement.z += dz;
        ++other->motionRevision;
        return;
      }
      if (!other || other->isRemoved() || other->noPhysics)
        return;
      // Dispatch virtually for vehicles (AbstractBoat hull-height check,
      // Minecart asymmetric physics) and hard-colliding push targets (Shulker)
      // matching LivingEntity.doPush -> entity.push(this) (LivingEntity.java:3172-3203).
      if (other->isVehicleEntity() || other->canBeCollidedWith()) {
        if (selfOnClimbable && !other->isMinecart()) {
          const Vec3 savedDelta = self.deltaMovement;
          const std::uint64_t savedRev = self.motionRevision;
          other->push(self);
          self.deltaMovement = savedDelta;
          self.motionRevision = savedRev;
        } else {
          other->push(self);
        }
        return;
      }
      const bool otherPassenger = other->isPassenger();
      if ((curSelfPassenger || otherPassenger) &&
          curSelfRoot == &other->getRootVehicle()) {
        return;
      }
      double dx = 0.0;
      double dz = 0.0;
      if (!computePushImpulse(other->position.x, other->position.z, curSx,
                              curSz, dx, dz)) {
        return;
      }
      if (curSelfCanReceivePush) {
        selfAccX -= dx;
        selfAccZ -= dz;
        anySelfPush = true;
      }
      if (!other->isVehicle() && other->isPushable()) {
        other->deltaMovement.x += dx;
        other->deltaMovement.z += dz;
        ++other->motionRevision;
      }
    };
    for (std::size_t i = 0; i < stackCount; ++i)
      applyImpulse(stackCandidates[i]);
    for (const PushCandidate &cand : overflowCandidates)
      applyImpulse(cand);
  }

  // Cramming damage has already been evaluated before impulse application;
  // return 0 so LivingEntity::pushEntities does not apply cramming twice.
  return 0;
}
std::vector<Entity *> World::entitiesInSectionRange(int minX, int maxX, int minZ,
                                                     int maxZ) const {
  std::vector<Entity *> result;
  entityManager_->storage().forEachSectionInChunkRange(
      minX, maxX, minZ, maxZ, [&](const EntitySectionBucket &bucket) {
        for (Entity *entity : bucket.entities)
          if (entity && !entity->isRemoved())
            result.push_back(entity);
      });
  std::sort(result.begin(), result.end(),
            [](const Entity *a, const Entity *b) { return a->id < b->id; });
  return result;
}

void World::synchronizeEntityAfterMove(Entity &entity, Vec3 previousPosition) {
  entityManager_->updateEntity(entity);
  if (entity.isItemEntity())
    wakeHopperItemWatchers(entity.position);
  if (observers().managedEntityMutationObserver && !entity.isPlayer())
    observers().managedEntityMutationObserver(previousPosition, entity.position, entity.uuid,
                                  entity.isRemoved());
}

void World::moveEntityForManagedTest(const Entity &entity, Vec3 to) {
  const Vec3 from = entity.position;
  auto mutableEntity = std::find_if(
      entities.begin(), entities.end(),
      [&](const std::shared_ptr<Entity> &candidate) {
        return candidate.get() == &entity;
      });
  if (mutableEntity == entities.end())
    throw std::logic_error("fixture entity is not registered in World");
  (*mutableEntity)->setPos(to);
  entityManager_->updateEntity(**mutableEntity);
  if (observers().managedEntityMutationObserver && !(*mutableEntity)->isPlayer())
    observers().managedEntityMutationObserver(from, (*mutableEntity)->position,
                                  (*mutableEntity)->uuid, false);
}

std::vector<std::array<std::int32_t, 4>>
World::chunkEntityOrderForTest(int chunkX, int chunkZ) const {
  const auto snapshot = snapshotChunkItemEntities(chunkX, chunkZ);
  std::vector<std::array<std::int32_t, 4>> result;
  result.reserve(snapshot.records.size());
  for (const auto &record : snapshot.records)
    result.push_back(entity_codec::recordUuid(record));
  return result;
}

World::ItemEntitySnapshotResult
World::snapshotChunkItemEntities(int chunkX, int chunkZ) const {
  ItemEntitySnapshotResult result;
  const auto hasCustomGeneralBase = [](const Entity &e) {
    return !e.getPassengers().empty() || e.hasVisualFire() ||
           e.ticksFrozen() > 0 || e.hasGlowingTag() || e.isInvisible() ||
           e.isSilent() || e.isNoGravity() || e.isInvulnerable() ||
           e.portalCooldown != 0 ||
           e.customName().has_value() || e.isCustomNameVisible() ||
           !e.commandTags.empty() ||
           (e.extraNbt && e.extraNbt->isCompound() &&
            !e.extraNbt->asCompound().empty());
  };
  const auto makeGeneralRecord = [&](const Entity &e, const char *label)
      -> std::optional<entity_codec::GeneralEntityData> {
    if (e.uuid == entity_codec::EntityUuid{}) {
      result.hasUnsupported = true;
      result.detail = std::string(label) + " has no persistable UUID";
      return std::nullopt;
    }
    std::string error;
    nbt::Tag tag = entity_codec::encodeEntityNbt(e, error);
    if (tag.isEnd()) {
      result.hasUnsupported = true;
      result.detail =
          std::string(label) + " is not safely encodable: " + error;
      return std::nullopt;
    }
    entity_codec::GeneralEntityData record;
    record.uuid = e.uuid;
    record.pos = {e.position.x, e.position.y, e.position.z};
    record.tag = std::move(tag);
    return record;
  };
  const auto encodeGeneral = [&](const Entity &e, const char *label) {
    auto record = makeGeneralRecord(e, label);
    if (!record)
      return false;
    result.records.emplace_back(std::move(*record));
    return true;
  };
  const auto entities =
      entitiesInSectionRange(chunkX, chunkX, chunkZ, chunkZ);
  for (const Entity *entity : entities) {
    if (!entity || entity->isPlayer())
      continue;
    // 乘客随载具的 Passengers 一起保存；骑乘玩家或跨区块载具的乘客均不由本区块单独持久化。
    if (entity->isPassenger())
      continue;
    if (const auto *tnt = dynamic_cast<const PrimedTnt *>(entity)) {
      if (tnt->ownerUuid().has_value() || hasCustomGeneralBase(*tnt)) {
        auto record = makeGeneralRecord(*tnt, "tnt");
        if (!record)
          return result;
        if (entity_codec::isTntGeneralRecord(record->tag)) {
          result.records.emplace_back(std::move(*record));
          continue;
        }
      }
      if (tnt->uuid == entity_codec::EntityUuid{} || tnt->usedPortal ||
          tnt->airSupply() != 300 ||
          tnt->blockState.id() != defaultState("tnt").id() ||
          !std::isfinite(tnt->explosionPower) || tnt->explosionPower < 0.0f ||
          tnt->explosionPower > 128.0f) {
        result.hasUnsupported = true;
        result.detail = "primed tnt has unsupported persisted state";
        return result;
      }
      entity_codec::TntEntityData record;
      record.uuid = tnt->uuid;
      record.pos = {tnt->position.x, tnt->position.y, tnt->position.z};
      record.motion = {tnt->deltaMovement.x, tnt->deltaMovement.y,
                       tnt->deltaMovement.z};
      record.rotation = {tnt->yaw, tnt->pitch};
      record.onGround = tnt->onGround;
      record.fireTicks = tnt->remainingFireTicks;
      record.fallDistance = tnt->fallDistance;
      record.fuse = tnt->fuse;
      record.explosionPower = tnt->explosionPower;
      result.records.emplace_back(std::move(record));
      continue;
    }
    if (const auto *minecart = dynamic_cast<const Minecart *>(entity)) {
      if (minecart->typeName() != "minecraft:minecart" ||
          hasCustomGeneralBase(*minecart)) {
        if (!encodeGeneral(*minecart, "minecart"))
          return result;
        continue;
      }
      if (minecart->customDisplayBlock.has_value() ||
          minecart->displayOffset != 6 || minecart->airSupply() != 300) {
        result.hasUnsupported = true;
        result.detail =
            "unoccupied minecart has unsupported custom display or air state";
        return result;
      }
      if (minecart->uuid == entity_codec::EntityUuid{}) {
        result.hasUnsupported = true;
        result.detail = "minecart has no persistable UUID";
        return result;
      }
      entity_codec::MinecartEntityData record;
      record.uuid = minecart->uuid;
      record.pos = {minecart->position.x, minecart->position.y,
                    minecart->position.z};
      record.motion = {minecart->deltaMovement.x, minecart->deltaMovement.y,
                       minecart->deltaMovement.z};
      record.rotation = {minecart->yaw, minecart->pitch};
      record.onGround = minecart->onGround;
      record.fireTicks = minecart->remainingFireTicks;
      record.fallDistance = minecart->fallDistance;
      record.flipped = minecart->flipped;
      record.firstTick = minecart->firstTick;
      result.records.emplace_back(std::move(record));
      continue;
    }
    if (const auto *falling =
            dynamic_cast<const FallingBlockEntity *>(entity)) {
      const Block *fallingBlock = findBlockByName(falling->blockState.nameView());
      if (falling->uuid == entity_codec::EntityUuid{} ||
          falling->blockData.has_value() ||
          !falling->blockState.isSchemaState() || !fallingBlock ||
          falling->time < 0 ||
          falling->time >= std::numeric_limits<int>::max() ||
          !std::isfinite(falling->fallDamagePerDistance) ||
          falling->fallDamagePerDistance < 0.0f ||
          falling->fallDamageMax < 0) {
        result.hasUnsupported = true;
        result.detail =
            "falling block has unsupported persisted state";
        return result;
      }
      entity_codec::FallingBlockEntityData record;
      record.uuid = falling->uuid;
      record.pos = {falling->position.x, falling->position.y,
                    falling->position.z};
      record.motion = {falling->deltaMovement.x, falling->deltaMovement.y,
                       falling->deltaMovement.z};
      record.rotation = {falling->yaw, falling->pitch};
      record.onGround = falling->onGround;
      record.fireTicks = falling->remainingFireTicks;
      record.fallDistance = falling->fallDistance;
      record.blockId = falling->blockState.name();
      if (falling->blockState != fallingBlock->defaultState())
        record.blockProperties = falling->blockState.properties();
      record.time = falling->time;
      record.dropItem = falling->dropItem;
      record.cancelDrop = falling->cancelDrop;
      record.hurtEntities = falling->hurtEntities;
      record.fallDamagePerDistance = falling->fallDamagePerDistance;
      record.fallDamageMax = falling->fallDamageMax;
      result.records.emplace_back(std::move(record));
      continue;
    }
    // S-1：已支持的生物在**主线程**用 `encodeEntityNbt` 生成完整实体标签（含 Passengers），
    // I/O 线程只搬运 `nbt::Tag`，不在后台构造 Entity。
    if (isSupportedMobType(entity->typeName())) {
      if (entity->uuid == entity_codec::EntityUuid{}) {
        result.hasUnsupported = true;
        result.detail = "mob entity has no persistable UUID";
        return result;
      }
      // 乘客随载具的 Passengers 一起保存；若在此重复记录会把同一 UUID 写两次。
      if (entity->isPassenger())
        continue;
      std::string error;
      nbt::Tag tag = entity_codec::encodeEntityNbt(*entity, error);
      if (tag.isEnd()) {
        result.hasUnsupported = true;
        result.detail = "mob entity is not safely encodable: " + error;
        return result;
      }
      entity_codec::GeneralEntityData record;
      record.uuid = entity->uuid;
      record.pos = {entity->position.x, entity->position.y, entity->position.z};
      record.tag = std::move(tag);
      result.records.emplace_back(std::move(record));
      continue;
    }
    const auto *item = dynamic_cast<const ItemEntity *>(entity);
    if (!item) {
      result.hasUnsupported = true;
      result.detail = "chunk contains an entity type outside persistence";
      return result;
    }
    if (item->item.empty() || item->item.count <= 0 ||
        item->uuid == entity_codec::EntityUuid{}) {
      result.hasUnsupported = true;
      result.detail = "item entity has no persistable item/UUID";
      return result;
    }
    const bool hasComponents =
        item->item.components && !item->item.components->empty();
    if (hasComponents || hasCustomGeneralBase(*item)) {
      if (!encodeGeneral(*item, "item entity"))
        return result;
      continue;
    }
    if (item->airSupply() != 300) {
      result.hasUnsupported = true;
      result.detail = "item entity has unsupported nondefault Air";
      return result;
    }
    entity_codec::ItemEntityData record;
    record.uuid = item->uuid;
    record.pos = {item->position.x, item->position.y, item->position.z};
    record.motion = {item->deltaMovement.x, item->deltaMovement.y,
                     item->deltaMovement.z};
    record.rotation = {item->yaw, item->pitch};
    record.onGround = item->onGround;
    record.fireTicks = item->remainingFireTicks;
    record.fallDistance = item->fallDistance;
    record.age = item->age;
    record.pickupDelay = item->pickupDelay;
    record.health = item->health;
    record.thrower = item->thrower;
    record.owner = item->owner;
    record.itemId = std::string(item->item.id());
    record.itemCount = item->item.count;
    result.records.emplace_back(std::move(record));
  }
  return result;
}

struct WorldEntityTickHooks {
  World &world;
  bool prevInTickEntities = false;

  void onPassBegin() noexcept {
    prevInTickEntities = world.inTickEntities_;
    world.inTickEntities_ = true;
  }

  void onPassEnd() noexcept {
    world.inTickEntities_ = prevInTickEntities;
  }

  void onPassSweep() {
    if (world.entityManager_->consumePendingSweep()) {
      std::erase_if(world.entities,
                    [this](const std::shared_ptr<Entity> &entity) {
                      if (!entity || entity->isRemoved()) {
                        if (entity && entity->isPlayer())
                          world.playerGrid_.remove(*entity);
                        return true;
                      }
                      return false;
                    });
    }
  }

  bool isRemoved(const Entity &entity) const { return entity.isRemoved(); }

  bool isFrozen(const Entity &entity) const {
    // TickRateManager.isEntityFrozen (TickRateManager.java:63-65):
    // When frozen (!runsNormally_), only players and entities carrying a player
    // passenger tick normally.
    return !world.runsNormally_ && !entity.isPlayer() &&
           entity.countPlayerPassengers() <= 0;
  }

  bool canCheckDespawn(const Entity &entity) const {
    // Managed ticketed-chunk visibility gating (PersistentEntitySectionManager.java:75-102,
    // 150-168; ServerLevel.java:2004-2010): when explicit section visibility is
    // not installed and WorldChunkManager drives ticking via
    // entityTickPositionReady, tracked non-player entities in non-entity-ticking
    // chunks are not ticking-eligible and must not run checkDespawn().
    if (entity.isPlayer())
      return true;
    const int chunkX = blockToSection(entity.position.x);
    const int chunkZ = blockToSection(entity.position.z);
    if (!world.entityManager_->hasExplicitChunkVisibility(chunkX, chunkZ) &&
        world.observers().entityTickPositionReady) {
      const Pos blockPos{static_cast<int>(std::floor(entity.position.x)),
                         static_cast<int>(std::floor(entity.position.y)),
                         static_cast<int>(std::floor(entity.position.z))};
      return world.observers().entityTickPositionReady(blockPos);
    }
    return true;
  }

  void checkDespawn(Entity &entity) const {
    // 源码对照 `ServerLevel.java:420-421`：`entityTickList.forEach` 在
    // position-readiness 与 `tickNonPassenger` 之前先对活跃刻列表中的实体执行 `checkDespawn`。
    entity.checkDespawn(world);
  }

  bool canTickEntity(const Entity &entity) const {
    // ServerLevel.java:423: ServerPlayer is exempt from chunk-loaded and
    // inEntityTickingRange / position-readiness gating.
    if (entity.isPlayer())
      return true;
    const int chunkX = blockToSection(entity.position.x);
    const int chunkZ = blockToSection(entity.position.z);
    // Entity-ticking visibility belongs to the X/Z chunk, including sections
    // above/below build height. isLoaded(BlockPos) also bounds Y and would
    // freeze falling entities before they can reach Entity.onBelowWorld.
    if (!world.isChunkLoaded(chunkX, chunkZ))
      return false;
    if (world.observers().entityTickPositionReady) {
      const Pos blockPos{static_cast<int>(std::floor(entity.position.x)),
                         static_cast<int>(std::floor(entity.position.y)),
                         static_cast<int>(std::floor(entity.position.z))};
      if (!world.observers().entityTickPositionReady(blockPos))
        return false;
    }
    return true;
  }

  bool shouldSkipBecauseRiding(Entity &entity) const {
    // ServerLevel.java:424-431: skip root tick when riding a live vehicle that
    // still tracks this passenger; clear stale vehicle references otherwise.
    if (const auto vehicle = entity.getVehicle()) {
      if (!vehicle->isRemoved() && vehicle->hasPassenger(entity))
        return true;
      entity.stopRiding();
    }
    return false;
  }

  Vec3 capturePreTickState(const Entity &entity) const noexcept {
    return entity.position;
  }

  void prepareTick(Entity &entity) const {
    entity.setOldPosAndRot();
    ++entity.tickCount;
  }

  void tickEntity(Entity &entity) const {
    // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
    entity.tick(world);
  }

  void syncEntityData(Entity &entity) const { entity.syncDataFields(); }

  void afterRootTick(Entity &entity, const Vec3 &previousPosition) const {
    // 兜底同步：罕见绕过 `setPos` 直接改写 `position` 或标志位的路径。
    world.entityManager_->updateEntity(entity);
    if (world.observers().managedEntityMutationObserver && !entity.isPlayer()) {
      world.observers().managedEntityMutationObserver(
          previousPosition, entity.position, entity.uuid, false);
    }
  }

  int entityId(const Entity &entity) const noexcept { return entity.id; }

  bool isExemptFromTickListGate(const Entity &entity) const noexcept {
    return entity.isPlayer();
  }

  bool isRidingVehicle(const Entity &passenger,
                       const Entity &vehicle) const {
    // Matches ServerLevel.tickPassenger (ServerLevel.java:826-841):
    // riding players always tick; non-player passengers are gated solely on
    // entityTickList membership (and live vehicle check), without an extra
    // chunk/position-readiness gate.
    return passenger.getVehicle().get() == &vehicle;
  }

  void stopRiding(Entity &entity) const { entity.stopRiding(); }

  void rideTickEntity(Entity &passenger) const { passenger.rideTick(world); }

  void afterPassengerTick(Entity &passenger,
                          const Vec3 &previousPosition) const {
    world.synchronizeEntityAfterMove(passenger, previousPosition);
  }

  template <class Visitor>
  void forEachPassenger(Entity &entity, Visitor &&visitor) const {
    for (const auto &passenger : entity.getPassengers()) {
      if (passenger)
        visitor(*passenger);
    }
  }
};
static_assert(EntityTickPassHooks<WorldEntityTickHooks, Entity>);

void World::tickEntities() {
  runEntityTickPass(entityManager_->tickList(), WorldEntityTickHooks{*this});
}
template <class OnHit>
bool World::visitBlockCollisions(const Aabb &box, double shrinkEps,
                                 OnHit &&onHit, const Entity *source) const {
  const bool haveMovingPistons = hasMovingPistons();
  CollisionContext ctx = CollisionContext::empty();
  bool ctxReady = (source == nullptr);
  auto getCtx = [&]() -> const CollisionContext & {
    if (!ctxReady) {
      ctx = CollisionContext::of(source);
      ctxReady = true;
    }
    return ctx;
  };
  // Without moving pistons, no block collision shape extends outside [x, x+1]
  // in X/Z or below y; only fences/walls/gates extend upward to y + 1.5, which
  // is covered by y0 - 1. When moving pistons are active, keep the full +/-1
  // shell on all axes.
  const int x0 = haveMovingPistons ? (floorToInt(box.minX - EPS) - 1)
                                   : floorToInt(box.minX - EPS);
  const int y0 = floorToInt(box.minY - EPS) - 1;
  const int z0 = haveMovingPistons ? (floorToInt(box.minZ - EPS) - 1)
                                   : floorToInt(box.minZ - EPS);
  const int x1 = haveMovingPistons ? (floorToInt(box.maxX + EPS) + 1)
                                   : floorToInt(box.maxX + EPS);
  const int y1 = haveMovingPistons ? (floorToInt(box.maxY + EPS) + 1)
                                   : floorToInt(box.maxY + EPS);
  const int z1 = haveMovingPistons ? (floorToInt(box.maxZ + EPS) + 1)
                                   : floorToInt(box.maxZ + EPS);
  const int yClamped0 = std::max(y0, minY_);
  const int yClamped1 = std::min(y1, maxY_ - 1);
  if (yClamped0 > yClamped1)
    return false;
  const int cx0 = chunkIndex(x0);
  const int cx1 = chunkIndex(x1);
  const int cz0 = chunkIndex(z0);
  const int cz1 = chunkIndex(z1);
  const int sec0 = sectionIndex(yClamped0);
  const int sec1 = sectionIndex(yClamped1);

  auto processCell = [&](int x, int y, int z, BlockState::Id stateId,
                         int shellAxes) -> bool {
    if (shellAxes == 3)
      return true;
    const BlockCollisionKind kind = stateCollisionKindId(stateId);
    if (kind == BlockCollisionKind::Empty && !haveMovingPistons)
      return true;
    if (kind == BlockCollisionKind::FullCube) {
      if (shellAxes != 0)
        return true;
      const double dx0 = static_cast<double>(x);
      const double dy0 = static_cast<double>(y);
      const double dz0 = static_cast<double>(z);
      if (dx0 + 1.0 > box.minX + shrinkEps && dx0 < box.maxX - shrinkEps &&
          dy0 + 1.0 > box.minY + shrinkEps && dy0 < box.maxY - shrinkEps &&
          dz0 + 1.0 > box.minZ + shrinkEps && dz0 < box.maxZ - shrinkEps) {
        return onHit(dx0, dy0, dz0, dx0 + 1.0, dy0 + 1.0, dz0 + 1.0);
      }
      return true;
    }
    const BlockState state = BlockState::fromId(stateId);
    if (kind == BlockCollisionKind::Dynamic && source != nullptr &&
        isContextualCollisionBlock(state)) {
      if (shellAxes != 0)
        return true;
      const VoxelShape shape =
          collisionShape(const_cast<World &>(*this), {x, y, z}, state, getCtx());
      if (shape.empty())
        return true;
      for (const auto &b : shape) {
        const double bx0 = b.x0 / 16.0 + x;
        const double by0 = b.y0 / 16.0 + y;
        const double bz0 = b.z0 / 16.0 + z;
        const double bx1 = b.x1 / 16.0 + x;
        const double by1 = b.y1 / 16.0 + y;
        const double bz1 = b.z1 / 16.0 + z;
        if (bx1 > box.minX + shrinkEps && bx0 < box.maxX - shrinkEps &&
            by1 > box.minY + shrinkEps && by0 < box.maxY - shrinkEps &&
            bz1 > box.minZ + shrinkEps && bz0 < box.maxZ - shrinkEps) {
          if (!onHit(bx0, by0, bz0, bx1, by1, bz1))
            return false;
        }
      }
      return true;
    }
    const bool isPiston = haveMovingPistons && state.is(Blocks::MOVING_PISTON);
    if (kind == BlockCollisionKind::Empty && !isPiston)
      return true;
    if (shellAxes == 2 && !isPiston)
      return true;
    if (shellAxes == 1 && kind != BlockCollisionKind::Oversized && !isPiston)
      return true;
    VoxelShape moving;
    const VoxelShape &shape =
        isPiston ? (moving = collisionShape(const_cast<World &>(*this),
                                             {x, y, z}, state),
                    moving)
                 : collisionShape(state);
    if (shape.empty())
      return true;
    for (const auto &b : shape) {
      const double bx0 = b.x0 / 16.0 + x;
      const double by0 = b.y0 / 16.0 + y;
      const double bz0 = b.z0 / 16.0 + z;
      const double bx1 = b.x1 / 16.0 + x;
      const double by1 = b.y1 / 16.0 + y;
      const double bz1 = b.z1 / 16.0 + z;
      if (bx1 > box.minX + shrinkEps && bx0 < box.maxX - shrinkEps &&
          by1 > box.minY + shrinkEps && by0 < box.maxY - shrinkEps &&
          bz1 > box.minZ + shrinkEps && bz0 < box.maxZ - shrinkEps) {
        if (!onHit(bx0, by0, bz0, bx1, by1, bz1))
          return false;
      }
    }
    return true;
  };

  for (int cx = cx0; cx <= cx1; ++cx) {
    const int baseX = cx * 16;
    const int lx0 = std::max(0, x0 - baseX);
    const int lx1 = std::min(15, x1 - baseX);
    for (int cz = cz0; cz <= cz1; ++cz) {
      const Chunk *chunk = chunkAtCached(cx, cz);
      if (!chunk || !chunk->loaded)
        continue;
      const int baseZ = cz * 16;
      const int lz0 = std::max(0, z0 - baseZ);
      const int lz1 = std::min(15, z1 - baseZ);
      for (int secIdx = sec0; secIdx <= sec1; ++secIdx) {
        const Section &sec = chunk->sections[static_cast<std::size_t>(secIdx)];
        if (sec.hasOnlyAir())
          continue;
        const int baseY = minY_ + secIdx * 16;
        const int ly0 = std::max(0, yClamped0 - baseY);
        const int ly1 = std::min(15, yClamped1 - baseY);
        if (!sec.storagePtr()) {
          const BlockState::Id singleId = sec.singleValue();
          const BlockCollisionKind kind = stateCollisionKindId(singleId);
          if (kind == BlockCollisionKind::Empty && !haveMovingPistons)
            continue;
          for (int lx = lx0; lx <= lx1; ++lx) {
            const int x = baseX + lx;
            const int sx = haveMovingPistons ? int(x == x0 || x == x1) : 0;
            for (int ly = ly0; ly <= ly1; ++ly) {
              const int y = baseY + ly;
              const int sxy =
                  sx + (haveMovingPistons ? int(y == y0 || y == y1)
                                          : int(y == y0));
              for (int lz = lz0; lz <= lz1; ++lz) {
                const int z = baseZ + lz;
                const int shellAxes =
                    haveMovingPistons ? (sxy + int(z == z0 || z == z1)) : sxy;
                if (!processCell(x, y, z, singleId, shellAxes))
                  return true;
              }
            }
          }
          continue;
        }
        const bool stopped =
            visitSectionStorage(sec.storagePtr(), [&](const auto *blk) -> bool {
              for (int ly = ly0; ly <= ly1; ++ly) {
                const int y = baseY + ly;
                const int sy = haveMovingPistons ? int(y == y0 || y == y1)
                                                 : int(y == y0);
                const int yOffset = ly << 8;
                for (int lz = lz0; lz <= lz1; ++lz) {
                  const int z = baseZ + lz;
                  const int syz =
                      haveMovingPistons ? (sy + int(z == z0 || z == z1)) : sy;
                  const int rowOffset = yOffset | (lz << 4);
                  for (int lx = lx0; lx <= lx1; ++lx) {
                    const int x = baseX + lx;
                    const BlockState::Id stateId =
                        blk->valueAt(static_cast<std::size_t>(rowOffset | lx));
                    if (stateId == 0)
                      continue;
                    const int shellAxes =
                        haveMovingPistons
                            ? (syz + int(x == x0 || x == x1))
                            : syz;
                    if (!processCell(x, y, z, stateId, shellAxes))
                      return true;
                  }
                }
              }
              return false;
            });
        if (stopped)
          return true;
      }
    }
  }
  return false;
}

void World::collectCollisionBoxes(const Aabb &box, std::vector<ShapeBox> &out,
                                  const Entity *source) {
  out.clear();
  visitBlockCollisions(
      box, 0.0,
      [&](double bx0, double by0, double bz0, double bx1, double by1,
          double bz1) -> bool {
        out.push_back({bx0, by0, bz0, bx1, by1, bz1});
        return true;
      },
      source);
}

bool World::hasBlockCollision(const Aabb &box, const Entity *source) const {
  return visitBlockCollisions(
      box, 0.0,
      [](double, double, double, double, double, double) -> bool {
        return false;
      },
      source);
}

std::optional<double>
World::tryCollideSupportingBlockY(const Aabb &box, double movementY,
                                  const Entity *source) const {
  if (movementY >= 0.0)
    return std::nullopt;
  const int bx = floorToInt((box.minX + box.maxX) * 0.5);
  const int by = floorToInt(box.minY - EPS);
  const int bz = floorToInt((box.minZ + box.maxZ) * 0.5);
  const Section *sec = loadedSectionAt({bx, by, bz});
  if (!sec || sec->hasOnlyAir())
    return std::nullopt;
  const int cell = ((by & 15) << 8) | ((bz & 15) << 4) | (bx & 15);
  const BlockState::Id id = readSectionCell(*sec, cell);
  (void)source;
  if (stateCollisionKindId(id) != BlockCollisionKind::FullCube)
    return std::nullopt;
  const double dx0 = static_cast<double>(bx);
  const double dz0 = static_cast<double>(bz);
  if (!(box.maxX > dx0 + EPS && box.minX < dx0 + 1.0 - EPS &&
        box.maxZ > dz0 + EPS && box.minZ < dz0 + 1.0 - EPS)) {
    return std::nullopt;
  }
  const double top = static_cast<double>(by + 1);
  if (top > box.minY + EPS)
    return std::nullopt;
  const double clipped = std::max(movementY, top - box.minY);
  if (std::abs(clipped) < EPS)
    return 0.0;
  return std::nullopt;
}

double World::collideBlocksOnAxis(int axis, const Aabb &box, double distance,
                                  const Entity *source) const {
  if (std::abs(distance) < EPS)
    return 0.0;
  CollisionContext ctx = CollisionContext::empty();
  bool ctxReady = (source == nullptr);
  auto getCtx = [&]() -> const CollisionContext & {
    if (!ctxReady) {
      ctx = CollisionContext::of(source);
      ctxReady = true;
    }
    return ctx;
  };
  const int t1Axis = (axis == 0) ? 1 : 0;
  const int t2Axis = (axis == 2) ? 1 : 2;
  const int t1_0 = floorToInt(aabbMin(box, t1Axis) - EPS) - 1;
  const int t1_1 = floorToInt(aabbMax(box, t1Axis) + EPS) + 1;
  const int t2_0 = floorToInt(aabbMin(box, t2Axis) - EPS) - 1;
  const int t2_1 = floorToInt(aabbMax(box, t2Axis) + EPS) + 1;

  const bool positive = distance > 0.0;
  const int step = positive ? 1 : -1;
  const int aStart = positive ? (floorToInt(aabbMin(box, axis) - EPS) - 1)
                              : (floorToInt(aabbMax(box, axis) + EPS) + 1);
  auto computeAEnd = [&](double d) noexcept -> int {
    return positive ? (floorToInt(aabbMax(box, axis) + d + EPS) + 1)
                    : (floorToInt(aabbMin(box, axis) + d - EPS) - 1);
  };
  int aEnd = computeAEnd(distance);
  const bool haveMovingPistons = hasMovingPistons();

  auto collideSinglePart = [&](const ShapeBox &part) noexcept {
    if (!overlapsOtherAxes(box, part, axis))
      return;
    if (positive) {
      if (boxMin(part, axis) < aabbMax(box, axis) - EPS)
        return;
      const double next = boxMin(part, axis) - aabbMax(box, axis);
      if (next < distance) {
        distance = next;
        aEnd = computeAEnd(distance);
      }
    } else {
      if (boxMax(part, axis) > aabbMin(box, axis) + EPS)
        return;
      const double next = boxMax(part, axis) - aabbMin(box, axis);
      if (next > distance) {
        distance = next;
        aEnd = computeAEnd(distance);
      }
    }
  };

  auto testCell = [&](int x, int y, int z, BlockState::Id id, int shellAxes) {
    if (id == 0 || shellAxes == 3)
      return;
    const BlockCollisionKind kind = stateCollisionKindId(id);
    if (kind == BlockCollisionKind::FullCube) {
      if (shellAxes != 0)
        return;
      const double dx0 = static_cast<double>(x);
      const double dy0 = static_cast<double>(y);
      const double dz0 = static_cast<double>(z);
      collideSinglePart({dx0, dy0, dz0, dx0 + 1.0, dy0 + 1.0, dz0 + 1.0});
      return;
    }
    if (kind == BlockCollisionKind::Empty && !haveMovingPistons)
      return;
    const BlockState state = BlockState::fromId(id);
    if (kind == BlockCollisionKind::Dynamic && source != nullptr &&
        isContextualCollisionBlock(state)) {
      if (shellAxes != 0)
        return;
      const VoxelShape shape =
          collisionShape(const_cast<World &>(*this), {x, y, z}, state, getCtx());
      for (const auto &b : shape) {
        collideSinglePart({b.x0 / 16.0 + x, b.y0 / 16.0 + y, b.z0 / 16.0 + z,
                           b.x1 / 16.0 + x, b.y1 / 16.0 + y,
                           b.z1 / 16.0 + z});
      }
      return;
    }
    const bool isPiston = haveMovingPistons && state.is(Blocks::MOVING_PISTON);
    if (kind == BlockCollisionKind::Empty && !isPiston)
      return;
    if (shellAxes == 2 && !isPiston)
      return;
    if (shellAxes == 1 && kind != BlockCollisionKind::Oversized && !isPiston)
      return;
    VoxelShape moving;
    const VoxelShape &shape =
        isPiston ? (moving = collisionShape(const_cast<World &>(*this),
                                             {x, y, z}, state),
                    moving)
                 : collisionShape(state);
    for (const auto &b : shape) {
      collideSinglePart({b.x0 / 16.0 + x, b.y0 / 16.0 + y, b.z0 / 16.0 + z,
                         b.x1 / 16.0 + x, b.y1 / 16.0 + y, b.z1 / 16.0 + z});
    }
  };

  if (axis == 1) {
    const int yMinBound = std::max(positive ? aStart : aEnd, minY_);
    const int yMaxBound = std::min(positive ? aEnd : aStart, maxY_ - 1);
    if (yMinBound > yMaxBound)
      return distance;
    const int cx0 = chunkIndex(t1_0);
    const int cx1 = chunkIndex(t1_1);
    const int cz0 = chunkIndex(t2_0);
    const int cz1 = chunkIndex(t2_1);
    const int y0Edge = aStart;
    for (int cx = cx0; cx <= cx1; ++cx) {
      const int baseX = cx * 16;
      const int lx0 = std::max(0, t1_0 - baseX);
      const int lx1 = std::min(15, t1_1 - baseX);
      for (int cz = cz0; cz <= cz1; ++cz) {
        const Chunk *chunk = chunkAtCached(cx, cz);
        if (!chunk || !chunk->loaded)
          continue;
        const int baseZ = cz * 16;
        const int lz0 = std::max(0, t2_0 - baseZ);
        const int lz1 = std::min(15, t2_1 - baseZ);
        int curY = positive ? std::max(aStart, minY_) : std::min(aStart, maxY_ - 1);
        while (positive ? (curY <= std::min(aEnd, maxY_ - 1))
                        : (curY >= std::max(aEnd, minY_))) {
          const int secIdx = sectionIndex(curY);
          const int secBaseY = minY_ + secIdx * 16;
          const Section &sec =
              chunk->sections[static_cast<std::size_t>(secIdx)];
          if (sec.hasOnlyAir()) {
            curY = positive ? (secBaseY + 16) : (secBaseY - 1);
            continue;
          }
          const int lyStart = curY - secBaseY;
          const int lyStop = positive
                                 ? std::min(15, std::min(aEnd, maxY_ - 1) - secBaseY)
                                 : std::max(0, std::max(aEnd, minY_) - secBaseY);
          for (int ly = lyStart;
               positive ? (ly <= lyStop) : (ly >= lyStop); ly += step) {
            const int y = secBaseY + ly;
            if (positive ? (y > aEnd) : (y < aEnd))
              break;
            const int sy = int(y == y0Edge || y == aEnd);
            const int yOff = ly << 8;
            for (int lz = lz0; lz <= lz1; ++lz) {
              const int z = baseZ + lz;
              const int syz = sy + int(z == t2_0 || z == t2_1);
              const int rowOff = yOff | (lz << 4);
              for (int lx = lx0; lx <= lx1; ++lx) {
                const int x = baseX + lx;
                const BlockState::Id id = readSectionCell(sec, rowOff | lx);
                testCell(x, y, z, id, syz + int(x == t1_0 || x == t1_1));
                if (std::abs(distance) < EPS)
                  return 0.0;
              }
            }
          }
          curY = positive ? (secBaseY + 16) : (secBaseY - 1);
        }
      }
    }
    return std::abs(distance) < EPS ? 0.0 : distance;
  }

  // Horizontal axis: axis == 0 (X: t1=Y, t2=Z) or axis == 2 (Z: t1=X, t2=Y).
  const int y0 = (axis == 0) ? t1_0 : t2_0;
  const int y1 = (axis == 0) ? t1_1 : t2_1;
  const int yClamped0 = std::max(y0, minY_);
  const int yClamped1 = std::min(y1, maxY_ - 1);
  if (yClamped0 > yClamped1)
    return distance;
  const int sec0 = sectionIndex(yClamped0);
  const int sec1 = sectionIndex(yClamped1);
  const int other0 = (axis == 0) ? t2_0 : t1_0;
  const int other1 = (axis == 0) ? t2_1 : t1_1;
  const int cOther0 = chunkIndex(other0);
  const int cOther1 = chunkIndex(other1);

  int cAlong = chunkIndex(aStart);
  while (positive ? (cAlong <= chunkIndex(aEnd)) : (cAlong >= chunkIndex(aEnd))) {
    const int baseAlong = cAlong * 16;
    const int curEndChunk = chunkIndex(aEnd);
    if (positive ? (cAlong > curEndChunk) : (cAlong < curEndChunk))
      break;
    const int laStart = positive ? std::max(0, aStart - baseAlong)
                                 : std::min(15, aStart - baseAlong);
    for (int cOther = cOther0; cOther <= cOther1; ++cOther) {
      const int cx = (axis == 0) ? cAlong : cOther;
      const int cz = (axis == 0) ? cOther : cAlong;
      const Chunk *chunk = chunkAtCached(cx, cz);
      if (!chunk || !chunk->loaded)
        continue;
      const int baseOther = cOther * 16;
      const int lo0 = std::max(0, other0 - baseOther);
      const int lo1 = std::min(15, other1 - baseOther);
      for (int secIdx = sec0; secIdx <= sec1; ++secIdx) {
        const Section &sec = chunk->sections[static_cast<std::size_t>(secIdx)];
        if (sec.hasOnlyAir())
          continue;
        const int baseY = minY_ + secIdx * 16;
        const int ly0 = std::max(0, yClamped0 - baseY);
        const int ly1 = std::min(15, yClamped1 - baseY);
        for (int la = laStart;
             positive ? (la <= std::min(15, aEnd - baseAlong))
                      : (la >= std::max(0, aEnd - baseAlong));
             la += step) {
          const int a = baseAlong + la;
          if (positive ? (a > aEnd) : (a < aEnd))
            break;
          const int sa = int(a == aStart || a == aEnd);
          for (int ly = ly0; ly <= ly1; ++ly) {
            const int y = baseY + ly;
            const int say = sa + int(y == y0 || y == y1);
            const int yOff = ly << 8;
            for (int lo = lo0; lo <= lo1; ++lo) {
              const int otherCoord = baseOther + lo;
              const int x = (axis == 0) ? a : otherCoord;
              const int z = (axis == 0) ? otherCoord : a;
              const int cell = yOff | ((z & 15) << 4) | (x & 15);
              const BlockState::Id id = readSectionCell(sec, cell);
              testCell(x, y, z, id, say + int(otherCoord == other0 || otherCoord == other1));
              if (std::abs(distance) < EPS)
                return 0.0;
            }
          }
        }
      }
    }
    cAlong += step;
  }
  return std::abs(distance) < EPS ? 0.0 : distance;
}

bool World::isStepUpFullyBlocked(const Aabb &groundedBox, float maxStep,
                                 Vec3 movementStep,
                                 const Entity *source) const {
  if (maxStep <= 0.0f)
    return false;
  const int yMinCell = floorToInt(groundedBox.minY + EPS);
  const int yMaxCell =
      floorToInt(groundedBox.maxY + static_cast<double>(maxStep) - EPS);
  if (yMinCell < minY_ || yMaxCell >= maxY_ || yMinCell > yMaxCell)
    return false;

  auto isFullWallColumn = [&](int bx, int bz) noexcept -> bool {
    const Chunk *chunk = chunkAtCached(chunkIndex(bx), chunkIndex(bz));
    if (!chunk || !chunk->loaded)
      return false;
    const int lx = bx & 15;
    const int lz = bz & 15;
    for (int by = yMinCell; by <= yMaxCell; ++by) {
      const Section &sec =
          chunk->sections[static_cast<std::size_t>(sectionIndex(by))];
      if (sec.hasOnlyAir())
        return false;
      const int cell = ((by & 15) << 8) | (lz << 4) | lx;
      const BlockState::Id cellId = readSectionCell(sec, cell);
      (void)source;
      if (stateCollisionKindId(cellId) != BlockCollisionKind::FullCube)
        return false;
    }
    return true;
  };

  // Never falsely reject step-up when horizontal motion clipped to zero (e.g.
  // entity already flush against a slab) or exceeds one block per step.
  const bool hasStepX = std::abs(movementStep.x) > EPS;
  const bool hasStepZ = std::abs(movementStep.z) > EPS;
  if ((!hasStepX && !hasStepZ) || std::abs(movementStep.x) > 1.0 ||
      std::abs(movementStep.z) > 1.0) {
    return false;
  }

  bool checkedAnyAxis = false;
  if (hasStepX) {
    const double shiftedMinZ =
        std::min(groundedBox.minZ, groundedBox.minZ + movementStep.z);
    const double shiftedMaxZ =
        std::max(groundedBox.maxZ, groundedBox.maxZ + movementStep.z);
    const int zMin = floorToInt(shiftedMinZ + EPS);
    const int zMax = floorToInt(shiftedMaxZ - EPS);
    const int checkX =
        movementStep.x > 0.0
            ? floorToInt(groundedBox.maxX + movementStep.x + EPS)
            : floorToInt(groundedBox.minX + movementStep.x - EPS);
    for (int bz = zMin; bz <= zMax; ++bz) {
      if (!isFullWallColumn(checkX, bz))
        return false;
    }
    checkedAnyAxis = true;
  }

  if (hasStepZ) {
    const double shiftedMinX =
        std::min(groundedBox.minX, groundedBox.minX + movementStep.x);
    const double shiftedMaxX =
        std::max(groundedBox.maxX, groundedBox.maxX + movementStep.x);
    const int xMin = floorToInt(shiftedMinX + EPS);
    const int xMax = floorToInt(shiftedMaxX - EPS);
    const int checkZ =
        movementStep.z > 0.0
            ? floorToInt(groundedBox.maxZ + movementStep.z + EPS)
            : floorToInt(groundedBox.minZ + movementStep.z - EPS);
    for (int bx = xMin; bx <= xMax; ++bx) {
      if (!isFullWallColumn(bx, checkZ))
        return false;
    }
    checkedAnyAxis = true;
  }
  return checkedAnyAxis;
}
std::vector<VoxelShape> World::blockCollisions(const Aabb &box) {
  std::vector<VoxelShape> result;
  // BlockCollisions also visits the surrounding shell. Walls extend upward
  // by half a block, and moving pistons can expose shapes in adjacent cells.
  const int x0 = static_cast<int>(std::floor(box.minX - EPS)) - 1;
  const int y0 = static_cast<int>(std::floor(box.minY - EPS)) - 1;
  const int z0 = static_cast<int>(std::floor(box.minZ - EPS)) - 1;
  const int x1 = static_cast<int>(std::floor(box.maxX + EPS)) + 1;
  const int y1 = static_cast<int>(std::floor(box.maxY + EPS)) + 1;
  const int z1 = static_cast<int>(std::floor(box.maxZ + EPS)) + 1;
  const int yClamped0 = std::max(y0, minY_);
  const int yClamped1 = std::min(y1, maxY_ - 1);
  if (yClamped0 > yClamped1)
    return result;
  int cachedCx = 0;
  int cachedCz = 0;
  bool hasCachedChunk = false;
  const WorldChunk *chunk = nullptr;
  VoxelShape moving;
  for (int x = x0; x <= x1; ++x) {
    const int cx = chunkIndex(x);
    for (int z = z0; z <= z1; ++z) {
      const int cz = chunkIndex(z);
      if (!hasCachedChunk || cx != cachedCx || cz != cachedCz) {
        cachedCx = cx;
        cachedCz = cz;
        hasCachedChunk = true;
        isLoaded(Pos{x, yClamped0, z}, chunk);
      }
      if (!chunk)
        continue;
      for (int y = yClamped0; y <= yClamped1; ++y) {
        const Pos p{x, y, z};
        const int shellAxes = int(x == x0 || x == x1) +
                              int(y == y0 || y == y1) +
                              int(z == z0 || z == z1);
        if (shellAxes == 3)
          continue;
        const BlockState state = chunk->getBlock(p);
        if (state.isAir())
          continue;
        if (shellAxes == 2 && !state.is(Blocks::MOVING_PISTON))
          continue;
        const VoxelShape &shape = shapeAt(*this, p, state, moving);
        if (shape.empty())
          continue;
        if (shellAxes == 1 &&
            std::none_of(shape.begin(), shape.end(), [](const auto &part) {
              return part.x0 < 0 || part.y0 < 0 || part.z0 < 0 ||
                     part.x1 > 16 || part.y1 > 16 || part.z1 > 16;
            }))
          continue;
        VoxelShape offset;
        for (const auto &b : shape)
          if (Aabb{b.x0 / 16.0 + x, b.y0 / 16.0 + y, b.z0 / 16.0 + z,
                   b.x1 / 16.0 + x, b.y1 / 16.0 + y, b.z1 / 16.0 + z}
                  .intersects(box))
            offset.push_back({b.x0 / 16.0 + x, b.y0 / 16.0 + y,
                              b.z0 / 16.0 + z, b.x1 / 16.0 + x,
                              b.y1 / 16.0 + y, b.z1 / 16.0 + z});
        if (!offset.empty())
          result.push_back(std::move(offset));
      }
    }
  }
  return result;
}
bool World::noCollision(const Aabb &box) {
  if (!hasMovingPistons()) {
    const int x0 = floorToInt(box.minX - EPS);
    const int x1 = floorToInt(box.maxX + EPS);
    const int yInner0 = floorToInt(box.minY - EPS);
    const int y1 = floorToInt(box.maxY + EPS);
    const int z0 = floorToInt(box.minZ - EPS);
    const int z1 = floorToInt(box.maxZ + EPS);
    if (x0 == x1 && z0 == z1 && yInner0 == y1) {
      if (yInner0 < minY_ || yInner0 - 1 >= maxY_)
        return true;
      const int cx0 = chunkIndex(x0);
      const int cz0 = chunkIndex(z0);
      const Chunk *chunk = chunkAtCached(cx0, cz0);
      if (!chunk || !chunk->loaded)
        return true;
      if (yInner0 < maxY_) {
        const Section &sec =
            chunk->sections[static_cast<std::size_t>(sectionIndex(yInner0))];
        if (!sec.hasOnlyAir()) {
          const int cell =
              ((yInner0 & 15) << 8) | ((z0 & 15) << 4) | (x0 & 15);
          const BlockState::Id id = readSectionCell(sec, cell);
          const BlockCollisionKind kind = stateCollisionKindId(id);
          if (kind == BlockCollisionKind::FullCube) {
            const double dx0 = static_cast<double>(x0);
            const double dy0 = static_cast<double>(yInner0);
            const double dz0 = static_cast<double>(z0);
            if (dx0 + 1.0 > box.minX + EPS && dx0 < box.maxX - EPS &&
                dy0 + 1.0 > box.minY + EPS && dy0 < box.maxY - EPS &&
                dz0 + 1.0 > box.minZ + EPS && dz0 < box.maxZ - EPS) {
              return false;
            }
          } else if (kind != BlockCollisionKind::Empty) {
            return !visitBlockCollisions(
                box, EPS,
                [](double, double, double, double, double, double) -> bool {
                  return false;
                });
          }
        }
      }
      const int yBelow = yInner0 - 1;
      if (yBelow < minY_)
        return true;
      const Section &secBelow =
          chunk->sections[static_cast<std::size_t>(sectionIndex(yBelow))];
      if (secBelow.hasOnlyAir())
        return true;
      const int cellBelow =
          ((yBelow & 15) << 8) | ((z0 & 15) << 4) | (x0 & 15);
      const BlockState::Id idBelow = readSectionCell(secBelow, cellBelow);
      if (stateCollisionKindId(idBelow) != BlockCollisionKind::Oversized)
        return true;
    }
  }
  return !visitBlockCollisions(
      box, EPS,
      [](double, double, double, double, double, double) -> bool {
        return false;
      });
}
std::vector<ShapeBox> World::getEntityCollisions(const Entity *source,
                                                 const Aabb &box) const {
  std::vector<ShapeBox> result;
  collectEntityCollisions(source, box, result);
  return result;
}
void World::collectEntityCollisions(const Entity *source, const Aabb &box,
                                    std::vector<ShapeBox> &out) const {
  if (box.getXsize() < 1.0e-7 || box.getYsize() < 1.0e-7 ||
      box.getZsize() < 1.0e-7)
    return;
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  const bool customSource = source != nullptr && source->hasCustomEntityCollision();
  const auto &storage = entityManager_->storage();
  if (storage.totalHardColliders() == 0u &&
      (!customSource || storage.totalPushables() == 0u))
    return;
  const Aabb inflated = box.inflate(1.0e-7);
  storage.forEachAccessibleNonEmptySection(
      inflated, [&](const EntitySectionBucket &bucket) {
        if (bucket.active.empty())
          return;
        if (bucket.hardCollider.empty() &&
            (!customSource || bucket.pushable.empty()))
          return;
        const std::size_t words = bucket.wordCount();
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t filter = bucket.hardCollider.wordAt(w);
          if (customSource)
            filter |= bucket.pushable.wordAt(w);
          std::uint64_t word = bucket.active.wordAt(w) & filter;
          while (word != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
            word &= (word - 1ull);
            const std::size_t idx = (w << 6u) | bit;
            const Aabb &otherBox = bucket.boxes[idx];
            if (!otherBox.intersects(inflated))
              continue;
            if (source != nullptr) {
              const Entity *other = bucket.entities[idx];
              if (!other || other == source || other->isRemoved())
                continue;
              if (!source->canCollideWith(*other))
                continue;
            }
            out.push_back({otherBox.minX, otherBox.minY, otherBox.minZ,
                           otherBox.maxX, otherBox.maxY, otherBox.maxZ});
          }
        }
      });
}
void World::collectWorldBorderCollisions(const Entity *source, const Aabb &box,
                                         std::vector<ShapeBox> &out) const {
  // Matches Entity.collectColliders (Entity.java:1169-1173) and
  // WorldBorder.isInsideCloseToBorder / getCollisionShape (WorldBorder.java:115-118,
  // 447-460, 562-573).
  if (source == nullptr || !worldBorder_)
    return;
  const WorldBorder &border = *worldBorder_;
  const double bbMax = std::max(
      std::max(std::abs(box.getXsize()), std::abs(box.getZsize())), 1.0);
  if (!(border.getDistanceToBorder(source->position.x, source->position.z) <
            bbMax * 2.0 &&
        border.isWithinBounds(source->position.x, source->position.z, bbMax))) {
    return;
  }
  const double innerMinX = std::floor(border.minX());
  const double innerMaxX = std::ceil(border.maxX());
  const double innerMinZ = std::floor(border.minZ());
  const double innerMaxZ = std::ceil(border.maxZ());
  const double outerMinX = std::min(innerMinX, box.minX) - 1.0e6;
  const double outerMaxX = std::max(innerMaxX, box.maxX) + 1.0e6;
  const double outerMinY =
      std::min(static_cast<double>(minY_), box.minY) - 1.0e6;
  const double outerMaxY =
      std::max(static_cast<double>(maxY_), box.maxY) + 1.0e6;
  const double outerMinZ = std::min(innerMinZ, box.minZ) - 1.0e6;
  const double outerMaxZ = std::max(innerMaxZ, box.maxZ) + 1.0e6;
  // Complement of [innerMinX, innerMaxX] x (-inf, +inf) x [innerMinZ, innerMaxZ]
  // represented as 4 non-overlapping axis-aligned wall slabs (West, East, North, South).
  out.push_back(
      {outerMinX, outerMinY, outerMinZ, innerMinX, outerMaxY, outerMaxZ});
  out.push_back(
      {innerMaxX, outerMinY, outerMinZ, outerMaxX, outerMaxY, outerMaxZ});
  out.push_back(
      {innerMinX, outerMinY, outerMinZ, innerMaxX, outerMaxY, innerMinZ});
  out.push_back(
      {innerMinX, outerMinY, innerMaxZ, innerMaxX, outerMaxY, outerMaxZ});
}
bool World::hasEntityCollision(const Entity *source, const Aabb &box) const {
  if (box.getXsize() < 1.0e-7 || box.getYsize() < 1.0e-7 ||
      box.getZsize() < 1.0e-7)
    return false;
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  const bool customSource = source != nullptr && source->hasCustomEntityCollision();
  const auto &storage = entityManager_->storage();
  if (storage.totalHardColliders() == 0u &&
      (!customSource || storage.totalPushables() == 0u))
    return false;
  const Aabb inflated = box.inflate(1.0e-7);
  bool collided = false;
  storage.forEachAccessibleNonEmptySection(
      inflated, [&](const EntitySectionBucket &bucket) -> bool {
        if (bucket.active.empty())
          return true;
        if (bucket.hardCollider.empty() &&
            (!customSource || bucket.pushable.empty()))
          return true;
        const std::size_t words = bucket.wordCount();
        for (std::size_t w = 0; w < words; ++w) {
          std::uint64_t filter = bucket.hardCollider.wordAt(w);
          if (customSource)
            filter |= bucket.pushable.wordAt(w);
          std::uint64_t word = bucket.active.wordAt(w) & filter;
          while (word != 0ull) {
            const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
            word &= (word - 1ull);
            const std::size_t idx = (w << 6u) | bit;
            const Aabb &otherBox = bucket.boxes[idx];
            if (!otherBox.intersects(inflated))
              continue;
            if (!(box.maxX > otherBox.minX + EPS &&
                  box.minX < otherBox.maxX - EPS &&
                  box.maxY > otherBox.minY + EPS &&
                  box.minY < otherBox.maxY - EPS &&
                  box.maxZ > otherBox.minZ + EPS &&
                  box.minZ < otherBox.maxZ - EPS))
              continue;
            if (source != nullptr) {
              const Entity *other = bucket.entities[idx];
              if (!other || other == source || other->isRemoved())
                continue;
              if (!source->canCollideWith(*other))
                continue;
            }
            collided = true;
            return false;
          }
        }
        return true;
      });
  return collided;
}
bool World::noCollision(const Entity *source, const Aabb &box) {
  if (source == nullptr) {
    if (!noCollision(box))
      return false;
  } else {
    if (visitBlockCollisions(
            box, EPS,
            [](double, double, double, double, double, double) -> bool {
              return false;
            },
            source)) {
      return false;
    }
  }
  if (hasEntityCollision(source, box))
    return false;
  if (source != nullptr && worldBorder_) {
    const WorldBorder &border = *worldBorder_;
    const double bbMax = std::max(
        std::max(std::abs(box.getXsize()), std::abs(box.getZsize())), 1.0);
    if (border.getDistanceToBorder(source->position.x, source->position.z) <
            bbMax * 2.0 &&
        border.isWithinBounds(source->position.x, source->position.z, bbMax)) {
      const double innerMinX = std::floor(border.minX());
      const double innerMaxX = std::ceil(border.maxX());
      const double innerMinZ = std::floor(border.minZ());
      const double innerMaxZ = std::ceil(border.maxZ());
      if (box.minX < innerMinX - EPS || box.maxX > innerMaxX + EPS ||
          box.minZ < innerMinZ - EPS || box.maxZ > innerMaxZ + EPS) {
        return false;
      }
    }
  }
  return true;
}
std::optional<Pos> World::findSupportingBlock(const Entity &source,
                                              const Aabb &box) {
  std::optional<Pos> mainSupport;
  double mainDist = std::numeric_limits<double>::max();
  const int x0 = static_cast<int>(std::floor(box.minX - EPS));
  const int y0 = static_cast<int>(std::floor(box.minY - EPS)) - 1;
  const int z0 = static_cast<int>(std::floor(box.minZ - EPS));
  const int x1 = static_cast<int>(std::floor(box.maxX + EPS));
  const int y1 = static_cast<int>(std::floor(box.maxY + EPS));
  const int z1 = static_cast<int>(std::floor(box.maxZ + EPS));
  const int yClamped0 = std::max(y0, minY_);
  const int yClamped1 = std::min(y1, maxY_ - 1);
  if (yClamped0 > yClamped1)
    return std::nullopt;
  int cachedCx = 0;
  int cachedCz = 0;
  bool hasCachedChunk = false;
  const WorldChunk *chunk = nullptr;
  VoxelShape moving;
  const CollisionContext ctx = CollisionContext::of(&source);
  for (int x = x0; x <= x1; ++x) {
    const int cx = chunkIndex(x);
    for (int z = z0; z <= z1; ++z) {
      const int cz = chunkIndex(z);
      if (!hasCachedChunk || cx != cachedCx || cz != cachedCz) {
        cachedCx = cx;
        cachedCz = cz;
        hasCachedChunk = true;
        isLoaded(Pos{x, yClamped0, z}, chunk);
      }
      if (!chunk)
        continue;
      for (int y = yClamped0; y <= yClamped1; ++y) {
        const Pos pos{x, y, z};
        const BlockState state = chunk->getBlock(pos);
        if (state.isAir())
          continue;
        bool hits = false;
        if (isContextualCollisionBlock(state)) {
          const VoxelShape shape = collisionShape(*this, pos, state, ctx);
          if (shape.empty())
            continue;
          for (const auto &b : shape) {
            if (b.x0 / 16.0 + x < box.maxX && b.x1 / 16.0 + x > box.minX &&
                b.y0 / 16.0 + y < box.maxY && b.y1 / 16.0 + y > box.minY &&
                b.z0 / 16.0 + z < box.maxZ && b.z1 / 16.0 + z > box.minZ) {
              hits = true;
              break;
            }
          }
        } else {
          const BlockCollisionKind kind = stateCollisionKindId(state.id());
          if (kind == BlockCollisionKind::Empty)
            continue;
          if (kind == BlockCollisionKind::FullCube) {
            const double dx0 = static_cast<double>(x);
            const double dy0 = static_cast<double>(y);
            const double dz0 = static_cast<double>(z);
            hits = dx0 < box.maxX && dx0 + 1.0 > box.minX &&
                   dy0 < box.maxY && dy0 + 1.0 > box.minY &&
                   dz0 < box.maxZ && dz0 + 1.0 > box.minZ;
          } else {
            const VoxelShape &shape = shapeAt(*this, pos, state, moving);
            if (shape.empty())
              continue;
            for (const auto &b : shape) {
              if (b.x0 / 16.0 + x < box.maxX && b.x1 / 16.0 + x > box.minX &&
                  b.y0 / 16.0 + y < box.maxY && b.y1 / 16.0 + y > box.minY &&
                  b.z0 / 16.0 + z < box.maxZ && b.z1 / 16.0 + z > box.minZ) {
                hits = true;
                break;
              }
            }
          }
        }
        if (!hits)
          continue;
        const double dx = (x + 0.5) - source.position.x;
        const double dy = (y + 0.5) - source.position.y;
        const double dz = (z + 0.5) - source.position.z;
        const double dist = dx * dx + dy * dy + dz * dz;
        // Matches CollisionGetter.findSupportingBlock (CollisionGetter.java:148)
        // and Vec3i.compareTo (Vec3i.java:55-61): on equal distance, select the
        // greater position in (y, z, x) order.
        if (dist < mainDist ||
            (dist == mainDist &&
             (!mainSupport.has_value() ||
              std::tie(mainSupport->y, mainSupport->z, mainSupport->x) <
                  std::tie(pos.y, pos.z, pos.x)))) {
          mainDist = dist;
          mainSupport = pos;
        }
      }
    }
  }
  return mainSupport;
}
std::optional<Vec3> World::findFreePosition(const Entity *source,
                                            const Aabb &allowedCenters,
                                            Vec3 preferredCenter, double sizeX,
                                            double sizeY, double sizeZ) {
  const double halfX = sizeX * 0.5, halfY = sizeY * 0.5, halfZ = sizeZ * 0.5;
  const Vec3 clamped{
      std::clamp(preferredCenter.x, allowedCenters.minX, allowedCenters.maxX),
      std::clamp(preferredCenter.y, allowedCenters.minY, allowedCenters.maxY),
      std::clamp(preferredCenter.z, allowedCenters.minZ, allowedCenters.maxZ)};
  auto hasNoBlockOverlap = [&](const Aabb &test) {
    return source == nullptr
               ? noCollision(test)
               : !visitBlockCollisions(
                     test, EPS,
                     [](double, double, double, double, double, double) -> bool {
                       return false;
                     },
                     source);
  };
  if (hasNoBlockOverlap(Aabb::ofSize(clamped, sizeX, sizeY, sizeZ)))
    return clamped;
  const auto &boxes = scratchBoxes();
  auto &mutableBoxes = const_cast<std::vector<ShapeBox> &>(boxes);
  collectCollisionBoxes(allowedCenters.inflate(halfX, halfY, halfZ),
                        mutableBoxes, source);
  std::optional<Vec3> best;
  double bestDist = std::numeric_limits<double>::max();
  for (int ix = 0; ix <= 2; ++ix) {
    const double cx =
        ix == 0 ? allowedCenters.minX
                : (ix == 1 ? clamped.x : allowedCenters.maxX);
    for (int iy = 0; iy <= 2; ++iy) {
      const double cy =
          iy == 0 ? allowedCenters.minY
                  : (iy == 1 ? clamped.y : allowedCenters.maxY);
      for (int iz = 0; iz <= 2; ++iz) {
        const double cz =
            iz == 0 ? allowedCenters.minZ
                    : (iz == 1 ? clamped.z : allowedCenters.maxZ);
        const Vec3 candidate{cx, cy, cz};
        const Aabb test = Aabb::ofSize(candidate, sizeX, sizeY, sizeZ);
        if (!hasNoBlockOverlap(test))
          continue;
        const double d = (candidate - preferredCenter).lengthSqr();
        if (d < bestDist) {
          bestDist = d;
          best = candidate;
        }
      }
    }
  }
  return best;
}
BlockHitResult World::clipBlock(Vec3 from, Vec3 to, bool fluidsOnly) {
  auto &diag = diagnostics();
  ++diag.clipCalls;
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;

  const auto hits = [&](int x, int y, int z) -> std::optional<BlockHitResult> {
    ++diag.clipCells;
    const Pos p{x, y, z};
    const BlockState state = getBlock(p);
    if (fluidsOnly) {
      const FluidState fs = resolveEntityFluidState(state);
      if (!fs.isEmpty() && fs.isSource()) {
        const float h = static_cast<float>(tuff::fluidHeight(*this, p, fs));
        if (auto info =
                clipSegmentBox(from, to, x, y, z, x + 1.0, y + h, z + 1.0)) {
          return BlockHitResult{true, p, info->face, info->location,
                                info->t == 0.0};
        }
      }
      return std::nullopt;
    }
    if (state.isAir())
      return std::nullopt;
    VoxelShape moving;
    const VoxelShape &shape = shapeAt(*this, p, state, moving);
    std::optional<BoxHitInfo> best;
    for (const auto &b : shape) {
      if (auto info = clipSegmentBox(from, to, b.x0 / 16.0 + x, b.y0 / 16.0 + y,
                                     b.z0 / 16.0 + z, b.x1 / 16.0 + x,
                                     b.y1 / 16.0 + y, b.z1 / 16.0 + z)) {
        if (!best.has_value() || info->t < best->t)
          best = info;
      }
    }
    if (!best.has_value())
      return std::nullopt;
    return BlockHitResult{true, p, best->face, best->location, best->t == 0.0};
  };

  int cellX = floorToInt(fromX);
  int cellY = floorToInt(fromY);
  int cellZ = floorToInt(fromZ);
  if (auto r = hits(cellX, cellY, cellZ))
    return *r;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (auto r = hits(cellX, cellY, cellZ))
      return *r;
  }
  return {};
}

bool World::clip(Vec3 from, Vec3 to) { return clipBlock(from, to, false).hit; }

BlockHitResult World::clipBlockVisual(Vec3 from, Vec3 to) {
  // Matches ClipContext.Block.VISUAL -> BlockBehaviour.BlockStateBase.getVisualShape
  // (ClipContext.java:59, TransparentBlock.java:25, IronBarsBlock.java:82,
  // PowderSnowBlock.java:135, MudBlock.java:37, SoulSandBlock.java:37,
  // SnowLayerBlock.java:62, FenceBlock.java:51).
  auto &diag = diagnostics();
  ++diag.clipCalls;
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;

  static const VoxelShape kEmptyShape{};
  static const VoxelShape kFullCubeShape{ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};

  const auto visualShapeAt = [&](Pos p, const BlockState &state,
                                 VoxelShape &scratch) -> const VoxelShape & {
    if (state.isAir())
      return kEmptyShape;
    const Block &block = state.block();
    if (state.is(Blocks::GLASS) || state.is(Blocks::TINTED_GLASS) ||
        isStainedGlass(block) || isCopperGrate(block) ||
        isIronBarsBlock(state) || state.is(Blocks::POWDER_SNOW)) {
      return kEmptyShape;
    }
    if (state.is(Blocks::MUD) || state.is(Blocks::SOUL_SAND))
      return kFullCubeShape;
    if (state.is(Blocks::SNOW)) {
      const int layers = std::clamp(
          static_cast<int>(propertyValue(state, PropertyKind::Layers, 1)), 1, 8);
      scratch = {ShapeBox{0.0, 0.0, 0.0, 16.0, static_cast<double>(layers * 2), 16.0}};
      return scratch;
    }
    if (block.isFence()) {
      scratch = outlineShape(state);
      return scratch;
    }
    return shapeAt(*this, p, state, scratch);
  };

  const auto hits = [&](int x, int y, int z) -> std::optional<BlockHitResult> {
    ++diag.clipCells;
    const Pos p{x, y, z};
    const BlockState state = getBlock(p);
    if (state.isAir())
      return std::nullopt;
    VoxelShape scratch;
    const VoxelShape &shape = visualShapeAt(p, state, scratch);
    std::optional<BoxHitInfo> best;
    for (const auto &b : shape) {
      if (auto info = clipSegmentBox(from, to, b.x0 / 16.0 + x, b.y0 / 16.0 + y,
                                     b.z0 / 16.0 + z, b.x1 / 16.0 + x,
                                     b.y1 / 16.0 + y, b.z1 / 16.0 + z)) {
        if (!best.has_value() || info->t < best->t)
          best = info;
      }
    }
    if (!best.has_value())
      return std::nullopt;
    return BlockHitResult{true, p, best->face, best->location, best->t == 0.0};
  };

  int cellX = floorToInt(fromX);
  int cellY = floorToInt(fromY);
  int cellZ = floorToInt(fromZ);
  if (auto r = hits(cellX, cellY, cellZ))
    return *r;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (auto r = hits(cellX, cellY, cellZ))
      return *r;
  }
  return {};
}

BlockHitResult World::clipBlockIncludingBorder(Vec3 from, Vec3 to,
                                               bool fluidsOnly,
                                               const Entity *entity) {
  // Matches CollisionGetter.clipIncludingBorder (CollisionGetter.java:115-126):
  // run block/fluid clip first; if `from` is inside the world border and the
  // clip endpoint (hit location or `to` on miss) lies outside the border,
  // return the border-clamped hit location and approximate travel direction.
  BlockHitResult hitResult;
  if (entity == nullptr || fluidsOnly) {
    hitResult = clipBlock(from, to, fluidsOnly);
  } else {
    auto &diag = diagnostics();
    ++diag.clipCalls;
    const CollisionContext ctx = CollisionContext::of(entity);
    const double rawX = to.x - from.x;
    const double rawY = to.y - from.y;
    const double rawZ = to.z - from.z;
    const double fromX = from.x - rawX * 1.0e-7;
    const double fromY = from.y - rawY * 1.0e-7;
    const double fromZ = from.z - rawZ * 1.0e-7;
    const double toX = to.x + rawX * 1.0e-7;
    const double toY = to.y + rawY * 1.0e-7;
    const double toZ = to.z + rawZ * 1.0e-7;
    const auto hits = [&](int x, int y,
                          int z) -> std::optional<BlockHitResult> {
      ++diag.clipCells;
      const Pos p{x, y, z};
      const BlockState state = getBlock(p);
      if (state.isAir())
        return std::nullopt;
      VoxelShape dynamicShape;
      const VoxelShape &shape =
          isContextualCollisionBlock(state)
              ? (dynamicShape = collisionShape(*this, p, state, ctx),
                 dynamicShape)
              : shapeAt(*this, p, state, dynamicShape);
      std::optional<BoxHitInfo> best;
      for (const auto &b : shape) {
        if (auto info =
                clipSegmentBox(from, to, b.x0 / 16.0 + x, b.y0 / 16.0 + y,
                               b.z0 / 16.0 + z, b.x1 / 16.0 + x,
                               b.y1 / 16.0 + y, b.z1 / 16.0 + z)) {
          if (!best.has_value() || info->t < best->t)
            best = info;
        }
      }
      if (!best.has_value())
        return std::nullopt;
      return BlockHitResult{true, p, best->face, best->location,
                            best->t == 0.0};
    };
    int cellX = floorToInt(fromX);
    int cellY = floorToInt(fromY);
    int cellZ = floorToInt(fromZ);
    if (auto r = hits(cellX, cellY, cellZ)) {
      hitResult = *r;
    } else {
      const double dx = toX - fromX;
      const double dy = toY - fromY;
      const double dz = toZ - fromZ;
      const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
      const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
      const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
      const double deltaX =
          stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
      const double deltaY =
          stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
      const double deltaZ =
          stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
      const double fracX = fromX - std::floor(fromX);
      const double fracY = fromY - std::floor(fromY);
      const double fracZ = fromZ - std::floor(fromZ);
      double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
      double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
      double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);
      while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
        if (nextX < nextY) {
          if (nextX < nextZ) {
            cellX += stepX;
            nextX += deltaX;
          } else {
            cellZ += stepZ;
            nextZ += deltaZ;
          }
        } else if (nextY < nextZ) {
          cellY += stepY;
          nextY += deltaY;
        } else {
          cellZ += stepZ;
          nextZ += deltaZ;
        }
        if (auto r = hits(cellX, cellY, cellZ)) {
          hitResult = *r;
          break;
        }
      }
    }
  }
  if (!worldBorder_)
    return hitResult;
  const Vec3 endLocation = hitResult.hit ? hitResult.location : to;
  if (worldBorder_->isWithinBounds(from) &&
      !worldBorder_->isWithinBounds(endLocation)) {
    const Vec3 delta = endLocation - from;
    Direction dir = Direction::North;
    double bestDot = -std::numeric_limits<double>::max();
    constexpr std::array<Direction, 6> kDirs = {
        Direction::Down,  Direction::Up,   Direction::North,
        Direction::South, Direction::West, Direction::East};
    for (Direction d : kDirs) {
      const Pos step = Pos{0, 0, 0}.relative(d);
      const double dot = static_cast<double>(step.x) * delta.x +
                         static_cast<double>(step.y) * delta.y +
                         static_cast<double>(step.z) * delta.z;
      if (dot > bestDot) {
        bestDot = dot;
        dir = d;
      }
    }
    const Vec3 clamped = worldBorder_->clampVec3ToBound(endLocation);
    const Pos pos{floorToInt(clamped.x), floorToInt(clamped.y),
                  floorToInt(clamped.z)};
    return BlockHitResult{true, pos, dir, clamped, false};
  }
  return hitResult;
}

BlockHitResult World::clipBlockAndSourceFluid(Vec3 from, Vec3 to,
                                              const Entity *entity) {
  // Matches BlockGetter.clip (BlockGetter.java:65-82) with
  // ClipContext.Block.COLLIDER + ClipContext.Fluid.SOURCE_ONLY
  // (FallingBlockEntity.java:162-173): test both block collision shape and
  // source fluid shape per traversed cell and return the nearer hit.
  auto &diag = diagnostics();
  ++diag.clipCalls;
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;
  const CollisionContext ctx =
      entity ? CollisionContext::of(entity) : CollisionContext::empty();

  const auto hits = [&](int x, int y, int z) -> std::optional<BlockHitResult> {
    ++diag.clipCells;
    const Pos p{x, y, z};
    const BlockState state = getBlock(p);
    std::optional<BoxHitInfo> bestBlock;
    if (!state.isAir()) {
      VoxelShape dynamicShape;
      const VoxelShape &shape =
          isContextualCollisionBlock(state)
              ? (dynamicShape = collisionShape(*this, p, state, ctx),
                 dynamicShape)
              : shapeAt(*this, p, state, dynamicShape);
      for (const auto &b : shape) {
        if (auto info =
                clipSegmentBox(from, to, b.x0 / 16.0 + x, b.y0 / 16.0 + y,
                               b.z0 / 16.0 + z, b.x1 / 16.0 + x,
                               b.y1 / 16.0 + y, b.z1 / 16.0 + z)) {
          if (!bestBlock.has_value() || info->t < bestBlock->t)
            bestBlock = info;
        }
      }
    }
    std::optional<BoxHitInfo> bestFluid;
    const FluidState fs = resolveEntityFluidState(state);
    if (!fs.isEmpty() && fs.isSource()) {
      const double h = static_cast<double>(tuff::fluidHeight(*this, p, fs));
      if (h > 0.0) {
        bestFluid = clipSegmentBox(from, to, static_cast<double>(x),
                                   static_cast<double>(y),
                                   static_cast<double>(z), x + 1.0, y + h,
                                   z + 1.0);
      }
    }
    if (!bestBlock.has_value() && !bestFluid.has_value())
      return std::nullopt;
    const double blockDistSqr =
        bestBlock.has_value() ? (bestBlock->location - from).lengthSqr()
                              : std::numeric_limits<double>::max();
    const double fluidDistSqr =
        bestFluid.has_value() ? (bestFluid->location - from).lengthSqr()
                              : std::numeric_limits<double>::max();
    const BoxHitInfo &chosen =
        blockDistSqr <= fluidDistSqr ? *bestBlock : *bestFluid;
    return BlockHitResult{true, p, chosen.face, chosen.location,
                          chosen.t == 0.0};
  };

  int cellX = floorToInt(fromX);
  int cellY = floorToInt(fromY);
  int cellZ = floorToInt(fromZ);
  if (auto r = hits(cellX, cellY, cellZ))
    return *r;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (auto r = hits(cellX, cellY, cellZ))
      return *r;
  }
  return {};
}

BlockHitResult World::clipFallDamageResetting(Vec3 from, Vec3 to,
                                              const Entity *entity) const {
  // Matches Entity.move (Entity.java:756-763), ClipContext.Block.FALLDAMAGE_RESETTING
  // & ClipContext.Fluid.WATER (ClipContext.java:60-101), and BlockGetter.clip
  // (BlockGetter.java:65-82, 115-170).
  if (from.x == to.x && from.y == to.y && from.z == to.z)
    return {};
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;

  const auto hits = [&](int x, int y, int z) -> std::optional<BlockHitResult> {
    const Pos p{x, y, z};
    const BlockState state = getBlock(p);
    std::optional<BoxHitInfo> blockHit;
    bool isResettingBlock = hasTag(state, BlockTag::FallDamageResetting);
    if (!isResettingBlock && entity != nullptr && entity->isPlayer()) {
      if (state.is(Blocks::END_GATEWAY) || state.is(Blocks::END_PORTAL) ||
          (state.is(Blocks::NETHER_PORTAL) &&
           rules.playersNetherPortalDefaultDelay == 0)) {
        isResettingBlock = true;
      }
    }
    if (isResettingBlock) {
      blockHit = clipSegmentBox(from, to, static_cast<double>(x),
                                static_cast<double>(y), static_cast<double>(z),
                                x + 1.0, y + 1.0, z + 1.0);
    }

    std::optional<BoxHitInfo> fluidHit;
    const FluidState fs = resolveEntityFluidState(state);
    if (isWaterFluidState(fs)) {
      const double h = static_cast<double>(
          tuff::fluidHeight(const_cast<World &>(*this), p, fs));
      if (h > 0.0) {
        fluidHit = clipSegmentBox(from, to, static_cast<double>(x),
                                  static_cast<double>(y),
                                  static_cast<double>(z), x + 1.0, y + h,
                                  z + 1.0);
      }
    }

    if (!blockHit.has_value() && !fluidHit.has_value())
      return std::nullopt;
    const BoxHitInfo &chosen =
        (blockHit.has_value() &&
         (!fluidHit.has_value() || blockHit->t <= fluidHit->t))
            ? *blockHit
            : *fluidHit;
    return BlockHitResult{true, p, chosen.face, chosen.location,
                          chosen.t == 0.0};
  };

  int cellX = floorToInt(fromX);
  int cellY = floorToInt(fromY);
  int cellZ = floorToInt(fromZ);
  if (auto r = hits(cellX, cellY, cellZ))
    return *r;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (auto r = hits(cellX, cellY, cellZ))
      return *r;
  }
  return {};
}

std::optional<EntityHitResult> World::clipEntity(
    const Entity *source, Vec3 from, Vec3 to, const Aabb &searchBox,
    const std::function<bool(const Entity &)> &filter) const {
  double closestDistSqr = std::numeric_limits<double>::max();
  std::optional<EntityHitResult> best;
  for (Entity *candidate : entitiesIn(searchBox)) {
    if (!candidate || candidate == source || candidate->isRemoved())
      continue;
    if (filter && !filter(*candidate))
      continue;
    // Matches ProjectileUtil.computeMargin (ProjectileUtil.java:156-175).
    const double margin =
        source != nullptr
            ? static_cast<double>(std::clamp(
                  static_cast<float>(source->tickCount - 2) / 20.0f, 0.0f,
                  0.3f))
            : 0.3;
    const Aabb bb = candidate->boundingBox().inflate(margin);
    // Matches ProjectileUtil.getEntityHitResult (ProjectileUtil.java:161-188)
    // and AABB.clip (AABB.java:293-398): only entry-face hits strictly along
    // (0, 1) count; starting inside `bb` and moving outward does not hit.
    if (auto hitLocation = clipAabbEntryFace(bb, from, to)) {
      const double distSqr = (*hitLocation - from).lengthSqr();
      if (distSqr < closestDistSqr) {
        closestDistSqr = distSqr;
        best = EntityHitResult{candidate, *hitLocation};
      }
    }
  }
  return best;
}
void World::spawnItem(Pos pos, const std::string &item, int count,
                      bool defaultPickupDelay) {
  if (item.empty() || count <= 0)
    return;
  spawnItem(pos, itemStack(item, count), defaultPickupDelay);
}
void World::spawnItem(Pos pos, const ItemStack &stack, bool defaultPickupDelay) {
  if (stack.empty())
    return;
  double halfHeight = 0.125;
  Vec3 at{pos.x + 0.5 + random.nextDouble(-0.25, 0.25),
          pos.y + 0.5 + random.nextDouble(-0.25, 0.25) - halfHeight,
          pos.z + 0.5 + random.nextDouble(-0.25, 0.25)};
  spawnItemAt(at, stack, defaultPickupDelay);
}
void World::spawnItemAt(Vec3 pos, const std::string &item, int count,
                        bool defaultPickupDelay) {
  if (item.empty() || count <= 0)
    return;
  spawnItemAt(pos, itemStack(item, count), defaultPickupDelay);
}
void World::spawnItemAt(Vec3 pos, const ItemStack &stack,
                        bool defaultPickupDelay) {
  if (stack.empty())
    return;
  auto entity = std::make_shared<ItemEntity>(*this, pos, stack);
  if (defaultPickupDelay)
    entity->pickupDelay = 10;
  addEntity(entity);
  log.push_back({"entity_spawn",
                 {static_cast<int>(std::floor(pos.x)),
                  static_cast<int>(std::floor(pos.y)),
                  static_cast<int>(std::floor(pos.z))},
                 "minecraft:item:" + canonical(std::string(stack.id()))});
}
void World::spawnPrimedTnt(Vec3 pos, int fuse) {
  auto entity = std::make_shared<PrimedTnt>(*this, pos);
  entity->fuse = fuse;
  addEntity(entity);
  log.push_back({"entity_spawn",
                 {static_cast<int>(std::floor(pos.x)),
                  static_cast<int>(std::floor(pos.y)),
                  static_cast<int>(std::floor(pos.z))},
                 "minecraft:tnt"});
}
void World::spawnFallingBlock(Vec3 pos, const BlockState &state) {
  auto entity = std::make_shared<FallingBlockEntity>(*this, pos, state);
  addEntity(entity);
  log.push_back({"entity_spawn",
                 {static_cast<int>(std::floor(pos.x)),
                  static_cast<int>(std::floor(pos.y)),
                  static_cast<int>(std::floor(pos.z))},
                 "minecraft:falling_block:" + state.name()});
}
void World::spawnMinecart(Vec3 pos) {
  auto entity = std::make_shared<Minecart>(*this, pos);
  addEntity(entity);
  log.push_back({"entity_spawn",
                 {static_cast<int>(std::floor(pos.x)),
                  static_cast<int>(std::floor(pos.y)),
                  static_cast<int>(std::floor(pos.z))},
                 "minecraft:minecart"});
}
bool World::primeTntBlock(Pos pos, LivingEntity *igniter) {
  if (!rules.tntExplodes)
    return false;
  const Vec3 spawnPos{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5};
  auto entity = std::make_shared<PrimedTnt>(*this, spawnPos);
  entity->fuse = 80;
  if (igniter != nullptr)
    entity->setOwner(igniter);
  addEntity(entity);
  log.push_back({"entity_spawn",
                 {static_cast<int>(std::floor(spawnPos.x)),
                  static_cast<int>(std::floor(spawnPos.y)),
                  static_cast<int>(std::floor(spawnPos.z))},
                 "minecraft:tnt"});
  gameEvent(GameEventId::PrimeFuse, pos, GameEventContext::of(igniter));
  setBlock(pos, airState(), 3);
  return true;
}
} // namespace tuff
