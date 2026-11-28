#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "redstone/world/entity/decorative_entities.hpp"
#include "redstone/world/item/enchantment.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace redstone {

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, int xp)
    : Entity("minecraft:experience_orb"), xpValue(xp) {
  entityData_.define(kDataValueId, EntityDataSerializer::Int, 0);
  entityData_.set(kDataValueId, xpValue);
  setPos(pos);
  oldPosition = pos;
  yaw = world.random.nextFloat() * 360.0f;
  deltaMovement = {(world.random.nextDouble() * 0.2 - 0.1) * 2.0,
                   world.random.nextDouble() * 0.2 * 2.0,
                   (world.random.nextDouble() * 0.2 - 0.1) * 2.0};
}

void ExperienceOrb::syncDataFields() {
  entityData_.set(kDataValueId, xpValue);
}

bool ExperienceOrb::hurt(World &, DamageKind kind, float amount) {
  if (kind == DamageKind::Fire || kind == DamageKind::Lava)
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

void ExperienceOrb::scanForEntities(World &world) {
  const Aabb box = boundingBox().inflate(0.5);
  for (Entity *e : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(e)) {
      if (orb != this && !orb->isRemoved() && orb->xpValue == xpValue &&
          orb->id > id) {
        mergeOrb(*orb);
      }
    }
  }
}

void ExperienceOrb::tick(World &world) {
  baseTick(world);
  updateFluidInteraction(world);
  if (isEyeInWater()) {
    deltaMovement = {deltaMovement.x * 0.99,
                     std::min(deltaMovement.y + 5.0e-4, 0.06),
                     deltaMovement.z * 0.99};
  } else if (world.noCollision(this, boundingBox())) {
    deltaMovement.y -= 0.03;
  }
  if (isInLava()) {
    deltaMovement = {
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2, 0.2,
        (world.random.nextFloat() - world.random.nextFloat()) * 0.2};
  }
  Entity *nearestPlayer = world.getNearestPlayer(*this, 8.0);
  if (nearestPlayer) {
    const Vec3 diff = nearestPlayer->eyePosition() - position;
    const double d = diff.length();
    if (d > 1.0e-7) {
      const double factor = 1.0 - d / 8.0;
      deltaMovement += (diff * (1.0 / d)) * (factor * factor * 0.1);
    }
  }
  move(world, MoverType::Self, deltaMovement);
  applyEffectsFromBlocks(world);
  float friction = 0.98f;
  if (onGround) {
    const Pos below = getBlockPosBelowThatAffectsMyMovement(world);
    friction = world.getBlock(below).block().metadata().friction * 0.98f;
  }
  deltaMovement = deltaMovement.multiply(friction, 0.98, friction);
  if (onGround)
    deltaMovement.y *= -0.9;
  if (tickCount % 20 == 0)
    scanForEntities(world);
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
  const int maxRepair = amount * 2;
  const int repair = std::min(maxRepair, piece.damageValue());
  if (repair > 0) {
    ItemComponentData data =
        piece.components ? *piece.components : ItemComponentData{};
    data.damage = std::max(0, piece.damageValue() - repair);
    piece = withItemComponents(std::move(piece), std::move(data));
    player.setItemSlot(pickedSlot, std::move(piece));
    const int consumedXp = (repair + 1) / 2;
    const int remaining = std::max(0, amount - consumedXp);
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

} // namespace redstone
