#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"

namespace tuff {

EndCrystal::EndCrystal(World &world, Vec3 pos)
    : Entity("minecraft:end_crystal") {
  blocksBuilding = true;
  time = world.random.nextInt(100000);
  entityData_.define(kDataBeamTargetId, EntityDataSerializer::OptionalBlockPos,
                     beamTarget);
  entityData_.define(kDataShowBottomId, EntityDataSerializer::Boolean,
                     showBottom);
  setPos(pos);
  oldPosition = pos;
}

void EndCrystal::setBeamTarget(std::optional<Pos> target) {
  beamTarget = target;
  entityData_.set(kDataBeamTargetId, beamTarget);
}

void EndCrystal::setShowBottom(bool value) {
  showBottom = value;
  entityData_.set(kDataShowBottomId, showBottom);
}

void EndCrystal::syncDataFields() {
  entityData_.set(kDataBeamTargetId, beamTarget);
  entityData_.set(kDataShowBottomId, showBottom);
}

void EndCrystal::tick(World &world) {
  ++time;
  applyEffectsFromBlocks(world);
  handlePortal(world);
  if (world.dragonFight() != nullptr) {
    const Pos pos = blockPosition();
    if (world.isLoaded(pos) && isAirState(world.getBlock(pos)))
      world.setBlock(pos, Blocks::FIRE.defaultState(), 3);
  }
}

bool EndCrystal::hurt(World &world, DamageKind kind, float damage) {
  return hurtServer(world, DamageSource::fromKind(kind), damage);
}

bool EndCrystal::hurtServer(World &world, const DamageSource &source, float) {
  if ((invulnerable ||
       (fireImmune() &&
        (source.isFire || source.kind == DamageKind::Fire ||
         source.kind == DamageKind::Lava))) &&
      !source.bypassesInvulnerability) {
    return false;
  }
  if (dynamic_cast<const EnderDragon *>(source.causingEntity) != nullptr)
    return false;
  if (!isRemoved()) {
    discard();
    if (!source.isExplosion && source.kind != DamageKind::Explosion)
      world.explode(this, position, 6.0f, false, nullptr,
                    ExplosionInteraction::Block);
    if (auto *fight = world.dragonFight()) {
      fight->onCrystalDestroyed(world, *this, source);
    } else {
      for (const auto &ent : world.entities) {
        if (!ent || ent->isRemoved())
          continue;
        if (auto *dragon = dynamic_cast<EnderDragon *>(ent.get())) {
          if (dragon->nearestCrystal() == this)
            dragon->onCrystalDestroyed(world, *this, blockPosition(), source);
        }
      }
    }
  }
  return true;
}

void EndCrystal::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "ShowBottom", intTag(1, showBottom ? 1 : 0));
  if (beamTarget.has_value()) {
    addTag(compound, "beam_target",
           makeIntArray({beamTarget->x, beamTarget->y, beamTarget->z}));
  }
}

void EndCrystal::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto sb = integerField(compound, "ShowBottom"))
    showBottom = *sb != 0;
  if (const nbt::Tag *bt = field(compound, "beam_target")) {
    if (bt->isIntArray() && bt->asInts().size() == 3) {
      const auto &ints = bt->asInts();
      beamTarget = Pos{ints[0], ints[1], ints[2]};
    }
  }
}

} // namespace tuff
