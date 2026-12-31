#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace tuff {
namespace {

// CollisionGetter.findFreePosition for the orb's box of allowed centers.
// World::findFreePosition samples 27 positions, missing intermediate faces.
std::optional<Vec3> freeOrbCenter(World &world, const ExperienceOrb &orb,
                                  Vec3 center, double size) {
  const double w = orb.dimensions().width;
  const double h = orb.dimensions().height;
  const Aabb allowed = Aabb::ofSize(center, size, size, size);
  std::vector<ShapeBox> collisions;
  world.collectCollisionBoxes(allowed.inflate(w, h, w), collisions, &orb);

  // Subdivide only at expanded block faces. The volume left after subtraction
  // is Shapes.join(allowed, expandedCollisions, BooleanOp.ONLY_FIRST).
  std::vector<double> xs{allowed.minX, allowed.maxX};
  std::vector<double> ys{allowed.minY, allowed.maxY};
  std::vector<double> zs{allowed.minZ, allowed.maxZ};
  std::vector<Aabb> cuts;
  for (const auto &b : collisions) {
    const Aabb block{b.x0, b.y0, b.z0, b.x1, b.y1, b.z1};
    if (!world.worldBorder().isWithinBounds(block))
      continue;
    const Aabb cut = block.inflate(w * 0.5, h * 0.5, w * 0.5);
    if (!cut.intersects(allowed))
      continue;
    // Test overlap with the same tolerance used to merge adjacent faces.
    cuts.push_back(cut.deflate(1.0e-7));
    xs.insert(xs.end(), {std::max(cut.minX, allowed.minX),
                         std::min(cut.maxX, allowed.maxX)});
    ys.insert(ys.end(), {std::max(cut.minY, allowed.minY),
                         std::min(cut.maxY, allowed.maxY)});
    zs.insert(zs.end(), {std::max(cut.minZ, allowed.minZ),
                         std::min(cut.maxZ, allowed.maxZ)});
  }
  for (auto *axis : {&xs, &ys, &zs}) {
    std::sort(axis->begin(), axis->end());
    std::size_t count = 0;
    for (double face : *axis)
      if (!count || face - (*axis)[count - 1] > 1.0e-7)
        (*axis)[count++] = face;
    axis->resize(count);
  }
  const auto nx = xs.size() - 1, ny = ys.size() - 1, nz = zs.size() - 1;
  std::vector<std::uint8_t> free(nx * ny * nz, 1);
  auto cell = [&](std::size_t x, std::size_t y, std::size_t z) -> auto & {
    return free[(y * nx + x) * nz + z];
  };
  for (std::size_t y = 0; y < ny; ++y)
    for (std::size_t x = 0; x < nx; ++x)
      for (std::size_t z = 0; z < nz; ++z) {
        const Aabb voxel{xs[x], ys[y], zs[z], xs[x + 1], ys[y + 1], zs[z + 1]};
        for (const auto &cut : cuts)
          if (voxel.intersects(cut)) {
            cell(x, y, z) = 0;
            break;
          }
      }

  // BitSetDiscreteVoxelShape.forAllBoxes merges Z, then X, then Y.
  // closestPointTo keeps the first box on ties.
  std::optional<Vec3> closest;
  double best = std::numeric_limits<double>::infinity();
  for (std::size_t y = 0; y < ny; ++y)
    for (std::size_t x = 0; x < nx; ++x)
      for (std::size_t z = 0; z < nz; ++z) {
        if (!cell(x, y, z))
          continue;
        auto ez = z + 1;
        while (ez < nz && cell(x, y, ez))
          ++ez;
        auto full = [&](std::size_t x0, std::size_t x1, std::size_t row) {
          for (auto i = x0; i < x1; ++i)
            for (auto k = z; k < ez; ++k)
              if (!cell(i, row, k))
                return false;
          return true;
        };
        auto ex = x + 1, ey = y + 1;
        while (ex < nx && full(ex, ex + 1, y))
          ++ex;
        while (ey < ny && full(x, ex, ey))
          ++ey;
        for (auto j = y; j < ey; ++j)
          for (auto i = x; i < ex; ++i)
            for (auto k = z; k < ez; ++k)
              cell(i, j, k) = 0;
        const Vec3 candidate{std::clamp(center.x, xs[x], xs[ex]),
                             std::clamp(center.y, ys[y], ys[ey]),
                             std::clamp(center.z, zs[z], zs[ez])};
        const double distance = (candidate - center).lengthSqr();
        if (distance < best) {
          closest = candidate;
          best = distance;
        }
      }
  return closest;
}

} // namespace

ExperienceOrb::ExperienceOrb(Vec3 pos) : Entity("minecraft:experience_orb") {
  entityData_.define(kDataValueId, EntityDataSerializer::Int, 0);
  setPos(pos);
  oldPosition = position;
}

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, int xp)
    : ExperienceOrb(world, pos, Vec3{}, xp) {}

ExperienceOrb::ExperienceOrb(World &world, Vec3 pos, Vec3 roughDirection,
                             int xp)
    : ExperienceOrb(pos) {
  auto &rng = getRandom();
  yaw = rng.nextFloat() * 360.0f;
  Vec3 randomMovement{(rng.nextDouble() * 0.2 - 0.1) * 2.0,
                      rng.nextDouble() * 0.2 * 2.0,
                      (rng.nextDouble() * 0.2 - 0.1) * 2.0};
  const double lengthSqr = roughDirection.lengthSqr();
  const double dot = roughDirection.x * randomMovement.x +
                     roughDirection.y * randomMovement.y +
                     roughDirection.z * randomMovement.z;
  if (lengthSqr > 0.0 && dot < 0.0)
    randomMovement = randomMovement * -1.0;

  const Aabb box = boundingBox();
  const double size = (box.getXsize() + box.getYsize() + box.getZsize()) / 3.0;
  // Vec3.normalize in 26.1 uses 1e-5F and component-wise division.
  const double length = std::sqrt(lengthSqr);
  if (length >= 1.0e-5f) {
    const Vec3 unit{roughDirection.x / length, roughDirection.y / length,
                    roughDirection.z / length};
    setPos(pos + unit * (size * 0.5));
  }
  deltaMovement = randomMovement;
  if (!world.noCollision(nullptr, boundingBox())) {
    const Vec3 offset{0.0, dimensions().height * 0.5, 0.0};
    if (auto free = freeOrbCenter(world, *this, position + offset, size))
      setPos(*free - offset);
  }
  oldPosition = position;
  xpValue = xp;
  entityData_.set(kDataValueId, xpValue);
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

bool ExperienceOrb::hurt(World &world, DamageKind kind, float amount) {
  return hurtServer(world, DamageSource::fromKind(kind), amount);
}

bool ExperienceOrb::hurtServer(World &world, const DamageSource &source,
                               float amount) {
  if (isRemoved() || (isInvulnerable() && !source.bypassesInvulnerability &&
                      !source.isCreativePlayer) ||
      (source.isFire && fireImmune()) ||
      (source.isFall && world.hasTag(typeName(), EntityTypeTag::FallDamageImmune)))
    return false;
  hurtMarked = true;
  // Java narrows the float difference, including NaN and saturation.
  const float remaining = static_cast<float>(health) - amount;
  health = std::isnan(remaining)
               ? 0
               : static_cast<int>(std::clamp<double>(
                     remaining, std::numeric_limits<int>::min(),
                     std::numeric_limits<int>::max()));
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
      locked->distanceToSqr(*this) > 64.0) {
    Entity *nearest = world.getNearestPlayer(*this, 8.0);
    auto *sp = dynamic_cast<ServerPlayer *>(nearest);
    if (sp && sp->isAlive() && !sp->isSpectator()) {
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
  data.set<ComponentId::Damage>(std::max(0, piece.damageValue() - repair));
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

void awardOrbValue(World &world, ServerPlayer &player, int value) {
  const int remaining = repairPlayerItems(world, player, value);
  if (remaining > 0)
    player.giveExperiencePoints(remaining);
}

void ExperienceOrb::playerTouch(World &world, ServerPlayer &player) {
  if (player.takeXpDelay > 0 || xpValue <= 0)
    return;
  player.takeXpDelay = 2;
  awardOrbValue(world, player, xpValue);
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
