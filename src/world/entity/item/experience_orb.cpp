#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace tuff {

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, int xp)
    : ExperienceOrb(world, pos, Vec3{}, xp) {}

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, Vec3 roughDirection,
                             int xp)
    : Entity("minecraft:experience_orb"), xpValue(xp) {
  entityData_.define(kDataValueId, EntityDataSerializer::Int, 0);
  entityData_.set(kDataValueId, xpValue);
  setPos(pos);
  yaw = world.random.nextFloat() * 360.0f;
  Vec3 randomMovement{(world.random.nextDouble() * 0.2 - 0.1) * 2.0,
                      world.random.nextDouble() * 0.2 * 2.0,
                      (world.random.nextDouble() * 0.2 - 0.1) * 2.0};
  if (roughDirection.lengthSqr() > 1.0e-12) {
    const double dot = roughDirection.x * randomMovement.x +
                       roughDirection.y * randomMovement.y +
                       roughDirection.z * randomMovement.z;
    if (dot < 0.0)
      randomMovement = randomMovement * -1.0;
    const Aabb box = boundingBox();
    const double size =
        (box.getXsize() + box.getYsize() + box.getZsize()) / 3.0;
    setPos(pos + roughDirection.normalize() * (size * 0.5));
  }
  oldPosition = position;
  deltaMovement = randomMovement;
}

int ExperienceOrb::getExperienceValue(int maxValue) noexcept {
  if (maxValue >= 2477)
    return 2477;
  if (maxValue >= 1237)
    return 1237;
  if (maxValue >= 617)
    return 617;
  if (maxValue >= 307)
    return 307;
  if (maxValue >= 149)
    return 149;
  if (maxValue >= 73)
    return 73;
  if (maxValue >= 37)
    return 37;
  if (maxValue >= 17)
    return 17;
  if (maxValue >= 7)
    return 7;
  return maxValue >= 3 ? 3 : 1;
}

void ExperienceOrb::award(World &world, Vec3 pos, int amount) {
  awardWithDirection(world, pos, Vec3{}, amount);
}

namespace {

bool tryMergeToExisting(World &world, Vec3 pos, int value) {
  const Aabb box{pos.x - 0.5, pos.y - 0.5, pos.z - 0.5,
                 pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const int id = world.random.nextInt(40);
  for (Entity *e : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(e)) {
      if (!orb->isRemoved() && ((orb->id - id) % 40 == 0) &&
          orb->xpValue == value) {
        ++orb->count;
        orb->age = 0;
        return true;
      }
    }
  }
  return false;
}

} // namespace

void ExperienceOrb::awardWithDirection(World &world, Vec3 pos,
                                       Vec3 roughDirection, int amount) {
  while (amount > 0) {
    const int split = getExperienceValue(amount);
    amount -= split;
    if (!tryMergeToExisting(world, pos, split)) {
      world.addEntity(
          std::make_shared<ExperienceOrb>(world, pos, roughDirection, split));
    }
  }
}

void ExperienceOrb::syncDataFields() {
  entityData_.set(kDataValueId, xpValue);
}

bool ExperienceOrb::hurt(World &, DamageKind kind, float amount) {
  if (kind == DamageKind::Fire || kind == DamageKind::OnFire ||
      kind == DamageKind::Lava)
    return false;
  health -= static_cast<int>(amount);
  if (health <= 0)
    discard();
  return true;
}

void ExperienceOrb::mergeOrb(ExperienceOrb &other) {
  if (&other == this || other.isRemoved() || other.xpValue != xpValue)
    return;
  count += other.count;
  age = std::min(age, other.age);
  other.discard();
}

void ExperienceOrb::scanForMerges(World &world) {
  // Matches ExperienceOrb.scanForMerges + canMerge (ExperienceOrb.java:181-187, 217-229).
  const Aabb box = boundingBox().inflate(0.5);
  for (Entity *e : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(e)) {
      if (orb != this && !orb->isRemoved() && ((orb->id - id) % 40 == 0) &&
          orb->xpValue == xpValue) {
        mergeOrb(*orb);
      }
    }
  }
}

void ExperienceOrb::followNearbyPlayer(World &world) {
  // Matches ExperienceOrb.followNearbyPlayer (ExperienceOrb.java:154-174).
  auto locked = followingPlayer_.lock();
  if (!locked || locked->isRemoved() || locked->isSpectator() ||
      locked->isDeadOrDying() || locked->distanceToSqr(*this) > 64.0 ||
      (locked->lastWorldPtr() != nullptr && locked->lastWorldPtr() != &world)) {
    Entity *nearest = world.getNearestPlayer(*this, 8.0);
    auto *sp = dynamic_cast<ServerPlayer *>(nearest);
    if (sp && !sp->isRemoved() && !sp->isSpectator() && !sp->isDeadOrDying()) {
      if (auto shared = std::dynamic_pointer_cast<ServerPlayer>(
              sp->weak_from_this().lock())) {
        followingPlayer_ = shared;
        locked = std::move(shared);
      } else {
        followingPlayer_.reset();
        locked.reset();
      }
    } else {
      followingPlayer_.reset();
      locked.reset();
    }
  }

  if (locked) {
    const Vec3 diff{locked->position.x - position.x,
                    locked->position.y + locked->eyeHeight() / 2.0 - position.y,
                    locked->position.z - position.z};
    const double d = diff.length();
    if (d > 1.0e-7) {
      const double power = 1.0 - d / 8.0;
      deltaMovement += (diff * (1.0 / d)) * (power * power * 0.1);
    }
  }
}

void ExperienceOrb::tick(World &world) {
  // Matches ExperienceOrb.tick (ExperienceOrb.java:104-152).
  baseTick(world);
  updateFluidInteraction(world);
  const bool colliding = !world.noCollision(this, boundingBox());
  const double gravity = isNoGravity() ? 0.0 : 0.03;
  if (isEyeInWater()) {
    deltaMovement = {deltaMovement.x * 0.99,
                     std::min(deltaMovement.y + 5.0e-4, 0.06),
                     deltaMovement.z * 0.99};
  } else if (!colliding && gravity > 0.0) {
    deltaMovement.y -= gravity;
  }
  if (world.getBlock(blockPosition()).is(Blocks::LAVA) || isInLava()) {
    deltaMovement = {
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2, 0.2,
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2};
  }
  if (tickCount % 20 == 1)
    scanForMerges(world);
  followNearbyPlayer(world);
  if (followingPlayer_.expired() && colliding) {
    if (!world.noCollision(this, boundingBox().move(deltaMovement))) {
      moveTowardsClosestSpace(
          world, position.x, (boundingBox().minY + boundingBox().maxY) / 2.0,
          position.z);
    }
  }
  const double oldYd = deltaMovement.y;
  move(world, MoverType::Self, deltaMovement);
  applyEffectsFromBlocks(world);
  float friction = 0.98f;
  if (onGround) {
    const Pos below = getBlockPosBelowThatAffectsMyMovement(world);
    friction = world.getBlock(below).block().metadata().friction * 0.98f;
  }
  deltaMovement = deltaMovement * static_cast<double>(friction);
  if (verticalCollisionBelow && oldYd < -gravity) {
    deltaMovement = {deltaMovement.x, -oldYd * 0.4, deltaMovement.z};
  }
  ++age;
  if (age >= 6000)
    discard();
}

namespace {
int repairPlayerItems(World &world, ServerPlayer &player, int amount) {
  constexpr std::array<EquipmentSlot, 6> kMendingSlots{
      EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
      EquipmentSlot::Legs,     EquipmentSlot::Chest,   EquipmentSlot::Head};
  std::vector<EquipmentSlot> candidates;
  candidates.reserve(kMendingSlots.size());
  for (EquipmentSlot slot : kMendingSlots) {
    const ItemStack &piece = player.getItemBySlot(slot);
    if (!piece.empty() && piece.isDamaged() &&
        piece.enchantmentLevel("minecraft:mending") > 0) {
      candidates.push_back(slot);
    }
  }
  if (candidates.empty())
    return amount;
  const EquipmentSlot pickedSlot = candidates[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(candidates.size())))];
  ItemStack piece = player.getItemBySlot(pickedSlot);
  if (amount <= 0)
    return 0;
  const int toRepairFromXp = amount * 2;
  const int repair = std::min(toRepairFromXp, piece.damageValue());
  ItemComponentData data =
      piece.components ? *piece.components : ItemComponentData{};
  data.damage = std::max(0, piece.damageValue() - repair);
  piece = withItemComponents(std::move(piece), std::move(data));
  player.setItemSlot(pickedSlot, std::move(piece));
  if (repair > 0) {
    const int remaining =
        amount - static_cast<int>(static_cast<std::int64_t>(repair) * amount /
                                  toRepairFromXp);
    if (remaining > 0)
      return repairPlayerItems(world, player, remaining);
  }
  return 0;
}
} // namespace

void ExperienceOrb::playerTouch(World &world, ServerPlayer &player) {
  if (player.takeXpDelay > 0 || xpValue <= 0)
    return;
  player.takeXpDelay = 2;
  const int remaining = repairPlayerItems(world, player, xpValue);
  if (remaining > 0)
    player.giveExperiencePoints(remaining);
  if (world.observers().entityTakenObserver)
    world.observers().entityTakenObserver(player.id, id, 1);
  --count;
  if (count <= 0)
    discard();
}

void ExperienceOrb::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "Age", intTag(2, age));
  addTag(compound, "Health", intTag(2, health));
  addTag(compound, "Value", intTag(2, xpValue));
  addTag(compound, "Count", intTag(3, count));
}

void ExperienceOrb::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto v = integerField(compound, "Value"))
    xpValue = static_cast<int>(*v);
  if (auto ag = integerField(compound, "Age"))
    age = static_cast<int>(*ag);
  if (auto h = integerField(compound, "Health"))
    health = static_cast<int>(*h);
  if (auto cnt = integerField(compound, "Count"))
    count = std::max(1, static_cast<int>(*cnt));
}

} // namespace tuff
