#include "tuff/world/entity/item/primed_tnt.hpp"
#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tuff {

PrimedTnt::PrimedTnt(World &world, Vec3 pos) : Entity("minecraft:tnt") {
  blocksBuilding = true;
  entityData_.define(kDataFuseId, EntityDataSerializer::Int, fuse);
  entityData_.define(kDataBlockStateId, EntityDataSerializer::BlockState,
                     blockState);
  setPos(pos);
  double rotation = world.random.nextDouble() * std::numbers::pi * 2.0;
  setDeltaMovement(-std::sin(rotation) * 0.02, 0.2,
                   -std::cos(rotation) * 0.02);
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
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved())
      continue;
    if ((ownerId_ != 0 && entity->id == ownerId_) ||
        (ownerUuid_.has_value() && entity->uuid == *ownerUuid_)) {
      return dynamic_cast<LivingEntity *>(entity.get());
    }
  }
  return nullptr;
}

void PrimedTnt::tick(World &world) {
  struct WorldPrimedTntHooks {
    World &world;
    PrimedTnt &self;

    void handlePortal() { self.handlePortal(world); }
    bool isNoGravity() const { return self.isNoGravity(); }
    Vec3 &deltaMovement() { return self.deltaMovement; }
    void move(const Vec3 &movement) { self.move(world, movement); }
    void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(world); }
    bool isOnGround() const { return self.onGround; }
    // World::tickEntities owns both the normal moved notification and the
    // removal notification after tick(), including a same-tick cross-chunk
    // disappearance. Notifying here would update the ledger twice.
    int decrementFuse() { return --self.fuse; }
    void discard() { self.discard(); }
    void explode() {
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
            {self.position.x, self.position.y + self.type().height * 0.0625,
             self.position.z},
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
