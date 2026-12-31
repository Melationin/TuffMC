#include "tuff/world/entity/entity_section_manager.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/events.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#endif
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {

static void applyPrimerMotion(PrimedTnt &tnt, Vec3 motion) {
  tnt.setDeltaMovement(motion);
}

PrimedTnt::PrimedTnt(World &world, Vec3 pos) : Entity("minecraft:tnt") {
  blocksBuilding = true;
  entityData_.define(kDataFuseId, EntityDataSerializer::Int, fuse);
  entityData_.define(kDataBlockStateId, EntityDataSerializer::BlockState,
                     blockState);
  setPos(pos);
  applyPrimerMotion(*this, initialTntMotion(world.random));
  oldPosition = position;
}

PrimedTnt::PrimedTnt(World &, Vec3 pos, Vec3 motion)
    : Entity("minecraft:tnt") {
  blocksBuilding = true;
  entityData_.define(kDataFuseId, EntityDataSerializer::Int, fuse);
  entityData_.define(kDataBlockStateId, EntityDataSerializer::BlockState,
                     blockState);
  setPos(pos);
  setDeltaMovement(motion);
  oldPosition = position;
}

void PrimedTnt::syncDataFields() {
  entityData_.set(kDataFuseId, fuse);
  entityData_.set(kDataBlockStateId, blockState);
}

void PrimedTnt::setOwner(const LivingEntity *owner) {
  if (owner) {
    ownerId_ = owner->id;
    ownerUuid_ = owner->uuid;
  } else {
    ownerId_ = 0;
    ownerUuid_.reset();
  }
}

LivingEntity *PrimedTnt::getOwner(World &world) const {
  if (ownerId_ == 0 && !ownerUuid_.has_value())
    return nullptr;
  const auto &index = world.entitySectionManager();
  // This lookup historically matched either key in world insertion order.
  auto owner = ownerUuid_ ? index.findFirstByIdOrUuid(ownerId_, *ownerUuid_)
                          : index.findById(ownerId_);
  return dynamic_cast<LivingEntity *>(owner.get());
}

void PrimedTnt::tick(World &world) {
#ifdef TUFF_CARPET
  if (carpet::monitor::audience.tnt)
    carpet::monitor::tntPrimed(*this);
#endif
  struct WorldPrimedTntHooks {
    World &world;
    PrimedTnt &self;

    void handlePortal() { self.handlePortal(world); }
    bool isNoGravity() const { return self.isNoGravity(); }
    Vec3 &deltaMovement() { return self.deltaMovement; }
    void move(const Vec3 &movement) { self.move(world, movement); }
    void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(world); }
    bool isOnGround() const {
#ifdef TUFF_CARPET
      // PrimedTntMixin checks immediately before the ground bounce.
      if (self.onGround && carpet::mergeTNT && self.mergeReady &&
          self.deltaMovement.lengthSqr() == 0) {
        self.mergeReady = false;
        for (Entity *e : world.entitiesIn(self.boundingBox())) {
          auto *other = dynamic_cast<PrimedTnt *>(e);
          if (!other || other == &self || other->isRemoved() || other->fuse != self.fuse ||
              other->deltaMovement.lengthSqr() != 0 || other->position.x != self.position.x ||
              other->position.y != self.position.y || other->position.z != self.position.z)
            continue;
          self.mergedTnt += other->mergedTnt;
          other->discard();
        }
      }
#endif
      return self.onGround;
    }
    // World::tickEntities owns both the normal moved notification and the
    // removal notification after tick(), including a same-tick cross-chunk
    // disappearance. Notifying here would update the ledger twice.
    int decrementFuse() {
#ifdef TUFF_CARPET
      if (self.deltaMovement.lengthSqr() != 0)
        self.mergeReady = true;
#endif
      return --self.fuse;
    }
    void discard() { self.discard(); }
    void explode() {
#ifdef TUFF_CARPET
      if (carpet::monitor::audience.tnt)
        carpet::monitor::tntExploded(self, world.gameTime());
      for (int i = 1; i < self.mergedTnt; ++i)
        world.explode(&self, tntExplosionCenter(self.position, self.type().height),
                      4.0f, false, nullptr, ExplosionInteraction::Tnt);
#endif
      if (world.rules.tntExplodes) {
        // Matches PrimedTnt.USED_PORTAL_DAMAGE_CALCULATOR (PrimedTnt.java:41-53, 123-136).
        static constexpr ExplosionDamageCalculator kUsedPortalDamageCalculator{
            nullptr,
            [](void *, const World &, Pos, const BlockState &state,
               const FluidState &,
               std::optional<float> defaultResistance) -> std::optional<float> {
              return state.is(Blocks::NETHER_PORTAL) ? std::nullopt
                                                     : defaultResistance;
            },
            [](void *, const World &, Pos, const BlockState &state,
               float) -> bool { return !state.is(Blocks::NETHER_PORTAL); },
        };
        // Entity.getY(0.0625) scales by the TNT's bounding-box height.
        world.explode(
            &self,
            tntExplosionCenter(self.position, self.type().height),
            self.explosionPower, false, nullptr, ExplosionInteraction::Tnt,
            self.usedPortal ? &kUsedPortalDamageCalculator : nullptr);
      }
    }
    void updateFluidInteraction() { self.updateFluidInteraction(world); }
  };
  static_assert(PrimedTntStepHooks<WorldPrimedTntHooks>);
  stepPrimedTnt(WorldPrimedTntHooks{world, *this});
}

void PrimedTnt::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "fuse", intTag(2, fuse));
  addTag(compound, "block_state", encodeBlockStateTag(blockState));
  addTag(compound, "explosion_power", realTag(5, explosionPower));
  if (ownerUuid_.has_value()) {
    addTag(compound, "owner",
           makeIntArray({(*ownerUuid_)[0], (*ownerUuid_)[1], (*ownerUuid_)[2],
                         (*ownerUuid_)[3]}));
  }
}

void PrimedTnt::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto f = integerField(compound, "fuse"))
    fuse = static_cast<int>(*f);
  if (const nbt::Tag *bs = field(compound, "block_state")) {
    BlockState parsed;
    if (decodeBlockStateTag(*bs, parsed))
      blockState = parsed;
  }
  if (auto power = realField(compound, "explosion_power"))
    explosionPower = std::clamp(static_cast<float>(*power), 0.0f, 128.0f);
  ownerId_ = 0;
  ownerUuid_.reset();
  if (const nbt::Tag *ow = field(compound, "owner")) {
    if (ow->isIntArray() && ow->asInts().size() == 4) {
      const auto &ints = ow->asInts();
      ownerUuid_ = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
    }
  }
}

bool PrimedTnt::readAdditionalSaveDataChecked(World &world,
                                              const nbt::Tag &compound,
                                              bool &unsupported,
                                              std::string &error) {
  (void)world;
  using namespace entity_nbt;
  if (const nbt::Tag *bs = field(compound, "block_state")) {
    BlockState parsed;
    if (!decodeBlockStateTag(*bs, parsed)) {
      unsupported = true;
      error = "unsupported tnt block_state";
      return false;
    }
  }
  if (const nbt::Tag *ow = field(compound, "owner")) {
    if (!ow->isIntArray() || ow->asInts().size() != 4) {
      unsupported = false;
      error = "primed tnt owner must be IntArray[4]";
      return false;
    }
  }
  readAdditionalSaveData(compound);
  return true;
}

} // namespace tuff
