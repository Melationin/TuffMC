#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"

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

void EndCrystal::syncDataFields() {
  entityData_.set(kDataBeamTargetId, beamTarget);
  entityData_.set(kDataShowBottomId, showBottom);
}

void EndCrystal::tick(World &world) {
  ++time;
  applyEffectsFromBlocks(world);
  handlePortal(world);
}

bool EndCrystal::hurt(World &world, DamageKind kind, float) {
  if (isRemoved())
    return false;
  discard();
  if (kind != DamageKind::Explosion)
    world.explode(this, position, 6.0f, false);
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
