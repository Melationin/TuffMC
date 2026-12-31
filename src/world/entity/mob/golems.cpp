#include "universal_anger_goal.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/pathfinder/path_type.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace tuff {
namespace {

class DefendVillageTargetGoal final : public TargetGoal {
public:
  explicit DefendVillageTargetGoal(IronGolem &golem)
      : TargetGoal(golem, false, true), golem_(golem) {
    setFlags(Flag::Target);
    conditions_.setRange(64.0);
  }

  bool canUse(World &world) override {
    const auto box = golem_.boundingBox().inflate(10.0, 8.0, 10.0);
    std::vector<Villager *> villagers;
    for (auto *entity : world.entitiesIn(box)) {
      if (auto *villager = dynamic_cast<Villager *>(entity);
          villager && conditions_.test(world, &golem_, *villager))
        villagers.push_back(villager);
    }
    std::vector<ServerPlayer *> players;
    if (!villagers.empty()) {
      // Player order breaks ties. Avoid the unordered spatial cell walk.
      world.playerGrid().forEachNonSpectatorPlayer([&](Entity &entity) {
        if (!box.contains(entity.position))
          return;
        if (auto *player = dynamic_cast<ServerPlayer *>(&entity);
            player && conditions_.test(world, &golem_, *player))
          players.push_back(player);
      });
    }
    // 26.1 keeps the previous candidate and overwrites it on every match.
    for (auto *villager : villagers) {
      for (auto *player : players) {
        if (villager->getPlayerReputation(player->uuid) <= -100)
          potentialTarget_ = std::static_pointer_cast<ServerPlayer>(
              player->weak_from_this().lock());
      }
    }
    const auto player = potentialTarget_.lock();
    return player && !player->isSpectator() && !player->creative;
  }

  void start(World &world) override {
    golem_.setTarget(potentialTarget_.lock());
    TargetGoal::start(world);
  }

private:
  IronGolem &golem_;
  TargetingConditions conditions_ = TargetingConditions::forCombat();
  std::weak_ptr<ServerPlayer> potentialTarget_;
};

bool shouldSnowGolemMelt(const World &world, Pos pos) {
  return EnvironmentAttributes::snowGolemMelts(world.dimension(),
                                               world.getBiome(pos));
}

bool canSnowLayerSurvive(World &world, Pos snowPos) {
  const Pos belowPos = snowPos.relative(Direction::Down);
  if (belowPos.y < world.minY()) {
    return false;
  }
  const BlockState supportState = world.getBlock(belowPos);
  if (world.hasTag(supportState, BlockTag::CannotSupportSnowLayer)) {
    return false;
  }
  return world.hasTag(supportState, BlockTag::SupportOverrideSnowLayer) ||
         faceSturdy(world, belowPos, supportState, Direction::Up,
                    SupportType::Full) ||
         (supportState.is(Blocks::SNOW) &&
          supportState.getView("layers") == "8");
}

} // namespace

// ===========================================================================
// IronGolem
// ===========================================================================

IronGolem::IronGolem(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  attributes_.setBaseValue(AttributeId::KnockbackResistance, 1.0);
}

bool IronGolem::checkSpawnObstruction(World &world) const {
  // 26.1 IronGolem.checkSpawnObstruction: entityCanStandOn uses the
  // entity-context collision face, not the block's general support shape.
  const Pos pos = blockPosition();
  const Pos below = pos.relative(Direction::Down);
  if (!sturdyShape(collisionShape(world, below, world.getBlock(below),
                                  CollisionContext::of(this)),
                   Direction::Up, SupportType::Full)) {
    return false;
  }
  for (int i = 1; i < 3; ++i) {
    const Pos above{pos.x, pos.y + i, pos.z};
    const BlockState state = world.getBlock(above);
    if (!isValidEmptySpawnBlock(world, above, state, fluidStateOf(state),
                               type())) {
      return false;
    }
  }
  // Vanilla deliberately supplies EMPTY at the feet: shallow water is valid.
  // Retain the block predicates (including dangerous blocks), and only check
  // blocking entities here; the summoning caller checks the full spawn AABB.
  return isValidEmptySpawnBlock(world, pos, world.getBlock(pos), FluidState{},
                               type()) &&
         isSpawnUnobstructed(world);
}

// Java Enemy also covers several families outside the Monster hierarchy.
static bool isGolemEnemy(const Entity &entity) {
  if (dynamic_cast<const Monster *>(&entity))
    return dynamic_cast<const Creeper *>(&entity) == nullptr;
  const auto type = entity.typeName();
  return dynamic_cast<const Slime *>(&entity) || type == "minecraft:hoglin" ||
         type == "minecraft:phantom" || type == "minecraft:ghast" ||
         type == "minecraft:shulker" || type == "minecraft:ender_dragon";
}

void IronGolem::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<MeleeAttackGoal>(*this, 1.0, true));
  goalSelector().addGoal(
      2, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<DefendVillageTargetGoal>(*this));
  targetSelector().addGoal(2, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &target, World &world) {
               return anger_.isAngryAt(target, world);
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 5, false,
             false, [](const LivingEntity &target, World &) {
               return isGolemEnemy(target);
             }));
  targetSelector().addGoal(
      4, std::make_unique<ResetUniversalAngerGoal<IronGolem>>(*this, false));
}

bool IronGolem::isPlayerCreated() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & kFlagPlayerCreated) != 0;
}

void IronGolem::setPlayerCreated(bool value) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataFlagsId);
  const std::int8_t next =
      value ? static_cast<std::int8_t>(current | kFlagPlayerCreated)
            : static_cast<std::int8_t>(current & ~kFlagPlayerCreated);
  entityData_.set(kDataFlagsId, next);
}

bool IronGolem::causeFallDamage(World &world, double distance,
                                float damageMultiplier, DamageKind kind) {
  (void)world;
  (void)distance;
  (void)damageMultiplier;
  (void)kind;
  return false;
}

bool IronGolem::canAttack(World &world, const LivingEntity &target) const {
  if (isPlayerCreated() && target.isPlayer()) {
    return false;
  }
  if (target.typeName() == "minecraft:creeper") {
    return false;
  }
  return PathfinderMob::canAttack(world, target);
}

bool IronGolem::canAttack(const LivingEntity &target) const {
  if (isPlayerCreated() && target.isPlayer()) {
    return false;
  }
  if (target.typeName() == "minecraft:creeper") {
    return false;
  }
  return PathfinderMob::canAttack(target);
}

void IronGolem::doPush(Entity &other) {
  if (isGolemEnemy(other) && getRandom().nextInt(20) == 0) {
    if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
            other.weak_from_this().lock())) {
      setTarget(std::move(shared));
    }
  }
  PathfinderMob::doPush(other);
}

void IronGolem::onAddedToWorld(World &world) {
  PathfinderMob::onAddedToWorld(world);
  anger_.resolveClock(world);
}

void IronGolem::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (attackAnimationTick_ > 0) {
    --attackAnimationTick_;
  }
  if (offerFlowerTick_ > 0) {
    --offerFlowerTick_;
  }
  anger_.updatePersistentAnger(*this, world, true);
}

void IronGolem::offerFlower(World &world, bool offer) {
  if (offer) {
    offerFlowerTick_ = 400;
    world.broadcastEntityEvent(*this, EntityEvent::OfferFlower);
  } else {
    offerFlowerTick_ = 0;
    world.broadcastEntityEvent(*this, EntityEvent::StopOfferFlower);
  }
}

bool IronGolem::doHurtTarget(World &world, Entity &target) {
  attackAnimationTick_ = 10;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  const float attackDamage =
      static_cast<float>(attributeValue(AttributeId::AttackDamage));
  const int attackInt = static_cast<int>(attackDamage);
  const float damage = attackInt > 0
                           ? attackDamage / 2.0f +
                                 static_cast<float>(world.random.nextInt(attackInt))
                           : attackDamage;
  const DamageSource damageSource =
      DamageSource::fromKind(DamageKind::MobAttack, this, this);
  const bool hurt = target.hurtServer(world, damageSource, damage);
  if (hurt) {
    double knockbackResistance = 0.0;
    if (const auto *living = dynamic_cast<const LivingEntity *>(&target)) {
      knockbackResistance =
          living->attributeValue(AttributeId::KnockbackResistance);
    }
    const double scale = std::max(0.0, 1.0 - knockbackResistance);
    target.addDeltaMovement(Vec3{0.0, static_cast<double>(0.4f) * scale, 0.0});
  }
  return hurt;
}

IronGolem::Crackiness IronGolem::crackiness() const {
  const float fraction = health() / maxHealth();
  if (fraction < 0.25f)
    return Crackiness::High;
  if (fraction < 0.5f)
    return Crackiness::Medium;
  if (fraction < 0.75f)
    return Crackiness::Low;
  return Crackiness::None;
}

bool IronGolem::hurtServer(World &world, const DamageSource &source,
                          float amount) {
  const Crackiness previous = crackiness();
  const bool wasHurt = PathfinderMob::hurtServer(world, source, amount);
  if (wasHurt && crackiness() > previous && !isSilent()) {
    world.playSound("minecraft:entity.iron_golem.damage", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
  }
  return wasHurt;
}

bool IronGolem::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (held.empty() || !held.is(Items::IRON_INGOT)) {
    return false;
  }
  const float healthBefore = health();
  heal(kIronIngotHealAmount);
  if (health() == healthBefore) {
    return false;
  }
  const float pitch =
      1.0f + (world.random.nextFloat() - world.random.nextFloat()) * 0.2f;
  if (!isSilent()) {
    world.playSound("minecraft:entity.iron_golem.repair", SoundSource::Neutral,
                    position, 1.0f, pitch);
  }
  if (!player.creative) {
    ItemStack updated = held;
    --updated.count;
    player.setItemSlot(EquipmentSlot::MainHand,
                       updated.count > 0 ? std::move(updated) : ItemStack{});
  }
  return true;
}

void IronGolem::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataFlagsId,
                  static_cast<std::int8_t>(isPlayerCreated() ? kFlagPlayerCreated
                                                             : 0));
}

bool IronGolem::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "PlayerCreated" || name == "AngerTime" || name == "AngryAt" ||
         name == "anger_end_time" || name == "angry_at" ||
         PathfinderMob::isAllowedAdditionalSaveField(name);
}

void IronGolem::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "PlayerCreated",
                     entity_nbt::intTag(1, isPlayerCreated() ? 1 : 0));
  anger_.addPersistentAngerSaveData(compound);
}

void IronGolem::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto pc = entity_nbt::integerField(compound, "PlayerCreated")) {
    setPlayerCreated(*pc != 0);
  } else {
    setPlayerCreated(false);
  }
  anger_.readPersistentAngerSaveData(nullptr, compound);
  PathfinderMob::readAdditionalSaveData(compound);
}

// ===========================================================================
// SnowGolem
// ===========================================================================

SnowGolem::SnowGolem(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataPumpkinId, EntityDataSerializer::Byte,
                     kFlagPumpkin);
}

void SnowGolem::registerGoals() {
  goalSelector().addGoal(
      1, std::make_unique<RangedAttackGoal>(*this, *this, 1.25, 20, 10.0f));
  goalSelector().addGoal(2, std::make_unique<WaterAvoidingRandomStrollGoal>(
                                *this, 1.0, 1.0000001e-5f));
  goalSelector().addGoal(3, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(4, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &target, World &) {
               return dynamic_cast<const Monster *>(&target) != nullptr;
             }));
}

bool SnowGolem::hasPumpkin() const {
  return (entityData_.get<std::int8_t>(kDataPumpkinId) & kFlagPumpkin) != 0;
}

void SnowGolem::setPumpkin(bool pumpkin) {
  const std::int8_t current = entityData_.get<std::int8_t>(kDataPumpkinId);
  const std::int8_t next =
      pumpkin ? static_cast<std::int8_t>(current | kFlagPumpkin)
              : static_cast<std::int8_t>(current & ~kFlagPumpkin);
  entityData_.set(kDataPumpkinId, next);
}

void SnowGolem::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (shouldSnowGolemMelt(world, blockPosition())) {
    hurtServer(world, DamageSource::fromKind(DamageKind::Fire), 1.0f);
  }
  if (!world.rules.mobGriefing) {
    return;
  }
  const BlockState snow = Blocks::SNOW.defaultState();
  for (int i = 0; i < 4; ++i) {
    const int xx = static_cast<int>(std::floor(
        position.x + static_cast<double>((i % 2 * 2 - 1) * 0.25f)));
    const int yy = static_cast<int>(std::floor(position.y));
    const int zz = static_cast<int>(std::floor(
        position.z + static_cast<double>((i / 2 % 2 * 2 - 1) * 0.25f)));
    const Pos snowPos{xx, yy, zz};
    if (world.isLoaded(snowPos) && world.getBlock(snowPos).isAir() &&
        canSnowLayerSurvive(world, snowPos) && world.setBlock(snowPos, snow, 3)) {
      world.gameEvent(GameEventId::BlockPlace, snowPos,
                      GameEventContext::of(this, snow));
    }
  }
}

void SnowGolem::performRangedAttack(World &world, LivingEntity &target,
                                    float distanceFactor) {
  (void)distanceFactor;
  auto snowball = std::make_shared<Snowball>();
  snowball->setOwner(this);
  snowball->setPos(position.x, eyePosition().y - 0.1, position.z);
  const double xd = target.position.x - position.x;
  const double yd = target.eyePosition().y - 1.1 - snowball->position.y;
  const double zd = target.position.z - position.z;
  const double yo = std::sqrt(xd * xd + zd * zd) * 0.2;
  snowball->shoot(world, xd, yd + yo, zd, 1.6f, 12.0f);
  world.addEntity(std::move(snowball));
}

bool SnowGolem::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SHEARS) && isAlive() &&
      hasPumpkin()) {
    dropFromShearingLootTable(
        world, "minecraft:shearing/snow_golem", held, [&](ItemStack drop) {
          world.spawnItemAt(position + Vec3{0.0, eyeHeight(), 0.0}, drop);
        });
    setPumpkin(false);
    world.gameEvent(GameEventId::Shear, position, GameEventContext::of(&player));
    ItemStack updated = held;
    if (updated.hurtAndBreak(1, player.creative, &world.random)) {
      player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
    }
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    return true;
  }
  return false;
}

void SnowGolem::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataPumpkinId,
                  static_cast<std::int8_t>(hasPumpkin() ? kFlagPumpkin : 0));
}

bool SnowGolem::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Pumpkin" || PathfinderMob::isAllowedAdditionalSaveField(name);
}

void SnowGolem::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Pumpkin",
                     entity_nbt::intTag(1, hasPumpkin() ? 1 : 0));
}

void SnowGolem::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto p = entity_nbt::integerField(compound, "Pumpkin")) {
    setPumpkin(*p != 0);
  } else {
    setPumpkin(true);
  }
  PathfinderMob::readAdditionalSaveData(compound);
}

// ===========================================================================
// CopperGolem Helpers
// ===========================================================================

std::string_view copperWeatherStateName(CopperWeatherState s) noexcept {
  switch (s) {
  case CopperWeatherState::Unaffected:
    return "unaffected";
  case CopperWeatherState::Exposed:
    return "exposed";
  case CopperWeatherState::Weathered:
    return "weathered";
  case CopperWeatherState::Oxidized:
    return "oxidized";
  }
  return "unaffected";
}

std::optional<CopperWeatherState>
parseCopperWeatherState(std::string_view s) noexcept {
  if (s == "unaffected")
    return CopperWeatherState::Unaffected;
  if (s == "exposed")
    return CopperWeatherState::Exposed;
  if (s == "weathered")
    return CopperWeatherState::Weathered;
  if (s == "oxidized")
    return CopperWeatherState::Oxidized;
  return std::nullopt;
}

CopperWeatherState nextCopperWeatherState(CopperWeatherState s) noexcept {
  switch (s) {
  case CopperWeatherState::Unaffected:
    return CopperWeatherState::Exposed;
  case CopperWeatherState::Exposed:
    return CopperWeatherState::Weathered;
  case CopperWeatherState::Weathered:
  case CopperWeatherState::Oxidized:
    return CopperWeatherState::Oxidized;
  }
  return CopperWeatherState::Oxidized;
}

CopperWeatherState previousCopperWeatherState(CopperWeatherState s) noexcept {
  switch (s) {
  case CopperWeatherState::Unaffected:
  case CopperWeatherState::Exposed:
    return CopperWeatherState::Unaffected;
  case CopperWeatherState::Weathered:
    return CopperWeatherState::Exposed;
  case CopperWeatherState::Oxidized:
    return CopperWeatherState::Weathered;
  }
  return CopperWeatherState::Unaffected;
}

std::string_view copperGolemStateName(CopperGolemState s) noexcept {
  switch (s) {
  case CopperGolemState::Idle:
    return "idle";
  case CopperGolemState::GettingItem:
    return "getting_item";
  case CopperGolemState::GettingNoItem:
    return "getting_no_item";
  case CopperGolemState::DroppingItem:
    return "dropping_item";
  case CopperGolemState::DroppingNoItem:
    return "dropping_no_item";
  }
  return "idle";
}

std::optional<CopperGolemState>
parseCopperGolemState(std::string_view s) noexcept {
  if (s == "idle")
    return CopperGolemState::Idle;
  if (s == "getting_item")
    return CopperGolemState::GettingItem;
  if (s == "getting_no_item")
    return CopperGolemState::GettingNoItem;
  if (s == "dropping_item")
    return CopperGolemState::DroppingItem;
  if (s == "dropping_no_item")
    return CopperGolemState::DroppingNoItem;
  return std::nullopt;
}

float copperGolemDirectionToYRot(Direction d) noexcept {
  // Java 26.1 Direction.toYRot: (data2d & 3) * 90 -> S=0, W=90, N=180, E=270.
  switch (d) {
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::North:
    return 180.0f;
  case Direction::East:
    return 270.0f;
  case Direction::Down:
  case Direction::Up:
    return 0.0f;
  }
  return 0.0f;
}

Direction copperGolemHorizontalDirectionFromYRot(float yRot) noexcept {
  // Java 26.1 Direction.fromYRot: BY_2D_DATA[Mth.floor(deg / 90.0 + 0.5) & 3]
  const int q = static_cast<int>(std::floor(static_cast<double>(yRot) / 90.0 +
                                            0.5)) &
                3;
  switch (q) {
  case 0:
    return Direction::South;
  case 1:
    return Direction::West;
  case 2:
    return Direction::North;
  case 3:
    return Direction::East;
  }
  return Direction::South;
}

const Block &
copperGolemStatueBlockForWeatherState(CopperWeatherState s) noexcept {
  const Block *block = copperVariantForStage(
      Blocks::COPPER_GOLEM_STATUE,
      static_cast<CopperWeatherStage>(static_cast<int>(s)), false);
  return block ? *block : Blocks::COPPER_GOLEM_STATUE;
}

std::optional<CopperWeatherState>
weatherStateForCopperGolemStatueBlock(const Block &block) noexcept {
  if (!vanillaTagBundle()->hasTag(block, BlockTag::CopperGolemStatues))
    return std::nullopt;
  const auto stage = copperWeatherStage(block);
  if (!stage)
    return std::nullopt;
  return static_cast<CopperWeatherState>(static_cast<int>(*stage));
}

const Block &copperChestBlockForWeatherState(CopperWeatherState s) noexcept {
  const Block *block = copperVariantForStage(
      Blocks::COPPER_CHEST,
      static_cast<CopperWeatherStage>(static_cast<int>(s)), false);
  return block ? *block : Blocks::COPPER_CHEST;
}

std::optional<CopperWeatherState>
copperWeatherStateFromCopperBlock(const Block &block) noexcept {
  if (!vanillaTagBundle()->hasTag(block, BlockTag::Copper))
    return std::nullopt;
  const auto stage = copperWeatherStage(block);
  if (!stage)
    return std::nullopt;
  return static_cast<CopperWeatherState>(static_cast<int>(*stage));
}

namespace {

constexpr int kTransportHorizontalRadius = 32;
constexpr int kTransportVerticalRadius = 8;
constexpr int kTransportInteractionDuration = 60;
constexpr int kTransportNoTargetCooldown = 140;
constexpr int kTransportMaxPickupCount = 16;
constexpr std::int64_t kContainerMemoryTtlTicks = 6000;
constexpr std::size_t kMaxVisitedContainers = 10;
constexpr std::size_t kMaxUnreachableContainers = 50;

bool isContainerLocked(const World &world, Pos pos) {
  auto be = world.getBlockEntity(pos);
  if (!be || !be->extraNbt)
    return false;
  return be->extraNbt->get("lock") != nullptr ||
         be->extraNbt->get("Lock") != nullptr;
}

bool isContainerOpenByAny(const ResolvedContainerView &view) {
  if (!view.valid())
    return false;
  if (view.first->openCount > 0)
    return true;
  return view.second && view.second->openCount > 0;
}

bool containerHasAnyItem(const ResolvedContainerView &view) {
  const int n = view.size();
  for (int i = 0; i < n; ++i) {
    if (!view.getItem(i).empty())
      return true;
  }
  return false;
}

bool containerIsEmpty(const ResolvedContainerView &view) {
  return !containerHasAnyItem(view);
}

bool containerHasMatchingItem(const ResolvedContainerView &view,
                              const ItemStack &held) {
  if (held.empty())
    return false;
  const int n = view.size();
  for (int i = 0; i < n; ++i) {
    const ItemStack &slot = view.getItem(i);
    if (!slot.empty() && slot.isSameItem(held))
      return true;
  }
  return false;
}

bool containerCanAcceptFromCopperGolem(const ResolvedContainerView &view,
                                       const ItemStack &held) {
  return containerIsEmpty(view) || containerHasMatchingItem(view, held);
}

ItemStack pickupFromChestView(World &world, ResolvedContainerView &view) {
  const int n = view.size();
  for (int i = 0; i < n; ++i) {
    const ItemStack &slot = view.getItem(i);
    if (slot.empty())
      continue;
    const int take = std::min(slot.count, kTransportMaxPickupCount);
    ItemStack picked = slot;
    picked.count = take;
    ItemStack remainder = slot;
    remainder.count -= take;
    if (remainder.count <= 0)
      remainder = ItemStack{};
    view.setItem(world, i, remainder);
    view.setChanged(world);
    return picked;
  }
  return {};
}

ItemStack addItemsToChestView(World &world, ResolvedContainerView &view,
                              ItemStack stack) {
  if (stack.empty())
    return {};
  const int n = view.size();
  for (int i = 0; i < n && !stack.empty(); ++i) {
    const ItemStack &slot = view.getItem(i);
    if (slot.empty()) {
      view.setItem(world, i, stack);
      view.setChanged(world);
      return {};
    }
    if (slot.isSameItemSameComponents(stack) &&
        slot.count < slot.maxStackSize()) {
      const int canAdd = slot.maxStackSize() - slot.count;
      const int toAdd = std::min(canAdd, stack.count);
      ItemStack updated = slot;
      updated.count += toAdd;
      view.setItem(world, i, updated);
      stack.count -= toAdd;
      if (stack.count <= 0) {
        view.setChanged(world);
        return {};
      }
    }
  }
  view.setChanged(world);
  return stack;
}

bool isWithinChestReachAt(const CopperGolem &golem, Vec3 bottomCenterPos,
                          Pos chestPos, double reach) {
  const Aabb box = golem.boundingBox();
  const double halfX = box.getXsize() * 0.5;
  const double halfZ = box.getZsize() * 0.5;
  const Aabb movedBox{
      bottomCenterPos.x - halfX,
      bottomCenterPos.y,
      bottomCenterPos.z - halfZ,
      bottomCenterPos.x + halfX,
      bottomCenterPos.y + box.getYsize(),
      bottomCenterPos.z + halfZ,
  };
  const Aabb chestBox{
      static_cast<double>(chestPos.x) - reach,
      static_cast<double>(chestPos.y) - 0.5,
      static_cast<double>(chestPos.z) - reach,
      static_cast<double>(chestPos.x) + 1.0 + reach,
      static_cast<double>(chestPos.y) + 1.5,
      static_cast<double>(chestPos.z) + 1.0 + reach,
  };
  return movedBox.intersects(chestBox);
}

std::unique_ptr<Path> findPathToChest(CopperGolem &golem, World &world,
                                      Pos chestPos) {
  if (auto p = golem.navigation().createPath(world, chestPos, 1)) {
    if (const Node *end = p->getEndNode()) {
      if (isWithinChestReachAt(
              golem, Vec3{end->x + 0.5, static_cast<double>(end->y),
                          end->z + 0.5},
              chestPos, 1.0)) {
        return p;
      }
    }
  }
  static constexpr std::array<std::array<int, 2>, 4> kAdj{
      {{{1, 0}}, {{-1, 0}}, {{0, 1}}, {{0, -1}}}};
  std::unique_ptr<Path> best;
  int bestLen = std::numeric_limits<int>::max();
  for (const auto &d : kAdj) {
    const Pos adj{chestPos.x + d[0], chestPos.y, chestPos.z + d[1]};
    if (!world.isLoaded(adj))
      continue;
    if (auto p = golem.navigation().createPath(world, adj, 0)) {
      const Node *end = p->getEndNode();
      if (end &&
          isWithinChestReachAt(
              golem, Vec3{end->x + 0.5, static_cast<double>(end->y),
                          end->z + 0.5},
              chestPos, 1.0) &&
          p->getNodeCount() < bestLen) {
        bestLen = p->getNodeCount();
        best = std::move(p);
      }
    }
  }
  return best;
}

} // namespace

// ===========================================================================
// CopperGolem (`minecraft:copper_golem`)
// ===========================================================================

CopperGolem::CopperGolem(std::string_view typeId) : AbstractGolem(typeId) {
  entityData_.define(kDataWeatherStateId,
                     EntityDataSerializer::WeatheringCopperState,
                     static_cast<int>(CopperWeatherState::Unaffected));
  entityData_.define(kDataCopperGolemStateId,
                     EntityDataSerializer::CopperGolemState,
                     static_cast<int>(CopperGolemState::Idle));
  navigation().setRequiredPathLength(48.0f);
  navigation().setCanOpenDoors(true);
  setPersistenceRequired();
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 16.0f);
  setPathfindingMalus(PathType::DAMAGING_IN_NEIGHBOR, 16.0f);
  setPathfindingMalus(PathType::FIRE, -1.0f);
}

CopperWeatherState CopperGolem::weatherState() const {
  const int v = std::clamp(entityData_.get<int>(kDataWeatherStateId), 0, 3);
  return static_cast<CopperWeatherState>(v);
}

void CopperGolem::setWeatherState(CopperWeatherState state) {
  entityData_.set(kDataWeatherStateId, static_cast<int>(state));
}

CopperGolemState CopperGolem::state() const {
  const int v = std::clamp(entityData_.get<int>(kDataCopperGolemStateId), 0, 4);
  return static_cast<CopperGolemState>(v);
}

void CopperGolem::setState(CopperGolemState state) {
  entityData_.set(kDataCopperGolemStateId, static_cast<int>(state));
}

bool CopperGolem::readyForShearing() const {
  if (!isAlive())
    return false;
  const ItemStack &antenna = getItemBySlot(kEquipmentSlotAntenna);
  if (antenna.empty() || !antenna.item())
    return false;
  return lastWorld_ != nullptr
             ? lastWorld_->hasTag(*antenna.item(),
                                  ItemTag::ShearableFromCopperGolem)
             : vanillaTagBundle()->hasTag(*antenna.item(),
                                          ItemTag::ShearableFromCopperGolem);
}

void CopperGolem::spawn(World &world, CopperWeatherState weatherState) {
  setWeatherState(weatherState);
  playSpawnSound(world);
}

void CopperGolem::playSpawnSound(World &world) {
  world.playEntitySound("minecraft:entity.copper_golem.spawn",
                        SoundSource::Neutral, *this, 1.0f, 1.0f);
}

SpawnGroupData CopperGolem::finalizeSpawn(World &world,
                                          SpawnGroupData groupData,
                                          EntitySpawnReason reason) {
  playSpawnSound(world);
  return AbstractGolem::finalizeSpawn(world, groupData, reason);
}

void CopperGolem::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<PanicGoal>(*this, 1.5));
  goalSelector().addGoal(2, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(3, std::make_unique<RandomLookAroundGoal>(*this));
}

void CopperGolem::tick(World &world) {
  AbstractGolem::tick(world);
  if (!isRemoved()) {
    updateWeathering(world, world.random, world.gameTime());
  }
}

void CopperGolem::customServerAiStep(World &world) {
  tickTransportBehavior(world);
  AbstractGolem::customServerAiStep(world);
}

void CopperGolem::updateWeathering(World &world, Random &random,
                                   std::int64_t gameTime) {
  if (nextWeatheringTick_ == kWaxedWeatheringTick)
    return;
  if (nextWeatheringTick_ == kUnsetWeatheringTick) {
    nextWeatheringTick_ =
        gameTime + kWeatheringTickFrom +
        random.nextInt(kWeatheringTickTo - kWeatheringTickFrom + 1);
    return;
  }
  const CopperWeatherState current = weatherState();
  const bool isFullyOxidized = (current == CopperWeatherState::Oxidized);
  if (gameTime >= nextWeatheringTick_ && !isFullyOxidized) {
    const CopperWeatherState nextState = nextCopperWeatherState(current);
    setWeatherState(nextState);
    if (nextState == CopperWeatherState::Oxidized) {
      nextWeatheringTick_ = 0;
    } else {
      nextWeatheringTick_ +=
          kWeatheringTickFrom +
          random.nextInt(kWeatheringTickTo - kWeatheringTickFrom + 1);
    }
  }
  if (isFullyOxidized) {
    const Pos pos = blockPosition();
    if (world.isLoaded(pos) && isAirState(world.getBlock(pos)) &&
        random.nextFloat() <= 0.0058f) {
      (void)turnToStatue(world);
    }
  }
}

bool CopperGolem::turnToStatue(World &world) {
  const Pos pos = blockPosition();
  if (!world.isLoaded(pos))
    return false;
  const int pose = world.random.nextInt(4);
  const Direction facing = copperGolemHorizontalDirectionFromYRot(yaw);
  const BlockState statueState =
      Blocks::OXIDIZED_COPPER_GOLEM_STATUE.defaultState()
          .with(PropertyKind::CopperGolemPose, pose)
          .with("facing", directionName(facing));
  const BlockState previous = world.getBlock(pos);
  if (!isAirState(previous) || !world.setBlock(pos, statueState, 3))
    return false;
  auto be = world.getBlockEntity<CopperGolemStatueBlockEntity>(pos);
  if (!be) {
    if (world.getBlock(pos).is(Blocks::OXIDIZED_COPPER_GOLEM_STATUE))
      world.setBlock(pos, previous, 3);
    return false;
  }
  be->createStatue(*this);
  closeOpenedChest(world);
  dropPreservedEquipment(world);
  discard();
  world.playSound("minecraft:entity.copper_golem_become_statue",
                  SoundSource::Neutral,
                  Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, 1.0f, 1.0f);
  return true;
}

void CopperGolem::dropPreservedEquipment(World &world) {
  static constexpr std::array<EquipmentSlot, 8> kSlots{
      EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
      EquipmentSlot::Legs,     EquipmentSlot::Chest,   EquipmentSlot::Head,
      EquipmentSlot::Body,     EquipmentSlot::Saddle};
  for (EquipmentSlot slot : kSlots) {
    const ItemStack &stack = getItemBySlot(slot);
    if (!stack.empty() && dropChance(slot) > 1.0f) {
      world.spawnItemAt(position, stack);
      setItemSlot(slot, ItemStack{});
    }
  }
}

bool CopperGolem::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (held.empty()) {
    const ItemStack equipped = getItemBySlot(EquipmentSlot::MainHand);
    if (!equipped.empty()) {
      const Vec3 spawnPos{position.x, eyePosition().y - 0.3, position.z};
      Vec3 dir = player.position - position;
      if (dir.lengthSqr() > 1.0e-6) {
        dir = dir.normalize() * 0.3;
      } else {
        dir = Vec3{};
      }
      auto thrown = std::make_shared<ItemEntity>(world, spawnPos, equipped);
      thrown->pickupDelay = 10;
      thrown->setDeltaMovement(dir);
      world.addEntity(std::move(thrown));
      setItemSlot(EquipmentSlot::MainHand, ItemStack{});
      return true;
    }
  }

  if (!held.empty() && held.is(Items::SHEARS) && readyForShearing()) {
    world.playEntitySound("minecraft:entity.copper_golem.shear",
                          SoundSource::Players, *this, 1.0f, 1.0f);
    const ItemStack antenna = getItemBySlot(kEquipmentSlotAntenna);
    setItemSlot(kEquipmentSlotAntenna, ItemStack{});
    world.spawnItemAt(position + Vec3{0.0, 1.5, 0.0}, antenna);
    world.gameEvent(GameEventId::Shear, position,
                    GameEventContext::of(&player));
    if (!player.creative) {
      ItemStack updated = held;
      if (updated.hurtAndBreak(1, false, &world.random)) {
        player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
      }
      player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    }
    return true;
  }

  if (!held.empty() && held.is(Items::HONEYCOMB) &&
      nextWeatheringTick_ != kWaxedWeatheringTick) {
    world.levelEvent(3003, blockPosition(), 0);
    nextWeatheringTick_ = kWaxedWeatheringTick;
    if (!player.creative) {
      ItemStack updated = held;
      --updated.count;
      player.setItemSlot(EquipmentSlot::MainHand,
                         updated.count > 0 ? std::move(updated) : ItemStack{});
    }
    return true;
  }

  if (!held.empty() && held.item() &&
      held.item()->behavior() == ItemBehaviorKind::Axe) {
    if (nextWeatheringTick_ == kWaxedWeatheringTick) {
      world.playEntitySound("minecraft:item.axe.scrape", SoundSource::Neutral,
                            *this, 1.0f, 1.0f);
      world.levelEvent(3004, blockPosition(), 0);
      nextWeatheringTick_ = kUnsetWeatheringTick;
      if (!player.creative) {
        ItemStack updated = held;
        if (updated.hurtAndBreak(1, false, &world.random)) {
          player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
        }
        player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
      }
      return true;
    }
    const CopperWeatherState current = weatherState();
    if (current != CopperWeatherState::Unaffected) {
      world.playEntitySound("minecraft:item.axe.scrape", SoundSource::Neutral,
                            *this, 1.0f, 1.0f);
      world.levelEvent(3005, blockPosition(), 0);
      nextWeatheringTick_ = kUnsetWeatheringTick;
      setWeatherState(previousCopperWeatherState(current));
      if (!player.creative) {
        ItemStack updated = held;
        if (updated.hurtAndBreak(1, false, &world.random)) {
          player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
        }
        player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
      }
      return true;
    }
  }

  return AbstractGolem::interact(world, player);
}

void CopperGolem::applyLightningDeoxidation(const DamageSource &source) {
  if (source.kind != DamageKind::LightningBolt)
    return;
  if (source.directEntity) {
    if (lastLightningBoltUuid_ &&
        *lastLightningBoltUuid_ == source.directEntity->uuid) {
      return;
    }
    lastLightningBoltUuid_ = source.directEntity->uuid;
  }
  const CopperWeatherState current = weatherState();
  if (current != CopperWeatherState::Unaffected) {
    nextWeatheringTick_ = kUnsetWeatheringTick;
    setWeatherState(previousCopperWeatherState(current));
  }
}

bool CopperGolem::hurtServer(World &world, const DamageSource &source,
                             float amount) {
  applyLightningDeoxidation(source);
  return AbstractGolem::hurtServer(world, source, amount);
}

void CopperGolem::actuallyHurt(World &world, const DamageSource &source,
                               float amount) {
  AbstractGolem::actuallyHurt(world, source, amount);
  setState(CopperGolemState::Idle);
}

void CopperGolem::onRemovedFromWorld(World &world) {
  closeOpenedChest(world);
  AbstractGolem::onRemovedFromWorld(world);
}

void CopperGolem::closeOpenedChest(World &world) {
  if (!openedChestPos_)
    return;
  const Pos chestPos = *openedChestPos_;
  openedChestPos_.reset();
  if (world.isLoaded(chestPos)) {
    const BlockState chestState = world.getBlock(chestPos);
    if (isAnyChestBlock(chestState)) {
      containerUpdateOpenCount(world, chestPos, chestState, -1);
    }
  }
}

void CopperGolem::clearTransportMemories() noexcept {
  visitedContainers_.clear();
  unreachableContainers_.clear();
}

void CopperGolem::pruneExpiredTransportMemories(
    std::int64_t gameTime) noexcept {
  const auto expired = [gameTime](const ContainerMemoryEntry &e) {
    return gameTime >= e.expireAtGameTime;
  };
  visitedContainers_.erase(std::remove_if(visitedContainers_.begin(),
                                          visitedContainers_.end(), expired),
                           visitedContainers_.end());
  unreachableContainers_.erase(
      std::remove_if(unreachableContainers_.begin(),
                     unreachableContainers_.end(), expired),
      unreachableContainers_.end());
}

bool CopperGolem::isContainerRemembered(Pos pos,
                                        std::int64_t gameTime) const noexcept {
  for (const auto &entry : visitedContainers_) {
    if (entry.pos == pos && gameTime < entry.expireAtGameTime)
      return true;
  }
  for (const auto &entry : unreachableContainers_) {
    if (entry.pos == pos && gameTime < entry.expireAtGameTime)
      return true;
  }
  return false;
}

void CopperGolem::rememberContainer(std::vector<ContainerMemoryEntry> &list,
                                    std::size_t maxEntries, World &world,
                                    Pos pos, const BlockState &state) {
  const std::int64_t expire = world.gameTime() + kContainerMemoryTtlTicks;
  const auto addOne = [&](Pos p) {
    for (auto &e : list) {
      if (e.pos == p) {
        e.expireAtGameTime = expire;
        return;
      }
    }
    if (list.size() < maxEntries) {
      list.push_back(ContainerMemoryEntry{p, expire});
    }
  };
  addOne(pos);
  if (isAnyChestBlock(state) && state.getView("type", "single") != "single") {
    addOne(chestConnectedBlockPos(pos, state));
  }
}

void CopperGolem::stopTransportTarget(World &world, bool markVisited) {
  closeOpenedChest(world);
  if (markVisited && transportTargetPos_ &&
      world.isLoaded(*transportTargetPos_)) {
    const BlockState s = world.getBlock(*transportTargetPos_);
    rememberContainer(visitedContainers_, kMaxVisitedContainers, world,
                      *transportTargetPos_, s);
  }
  setState(CopperGolemState::Idle);
  transportTargetPos_.reset();
  transportPhase_ = TransportPhase::Travelling;
  interactionKind_ = ContainerInteractionKind::None;
  ticksSinceReachingTarget_ = 0;
  queuingTicks_ = 0;
  navigation().stop();
}

void CopperGolem::tickTransportBehavior(World &world) {
  const std::int64_t gameTime = world.gameTime();
  pruneExpiredTransportMemories(gameTime);

  if (isPanicking() || isLeashed()) {
    stopTransportTarget(world, false);
    return;
  }

  if (transportCooldownTicks_ < 0) {
    transportCooldownTicks_ = 60 + world.random.nextInt(40);
  }
  if (transportCooldownTicks_ > 0) {
    --transportCooldownTicks_;
    if (navigation().isDone()) {
      if (idleStrollCooldown_ <= 0) {
        idleStrollCooldown_ = 30 + world.random.nextInt(31);
        const int dx = world.random.nextInt(5) - 2;
        const int dy = world.random.nextInt(5) - 2;
        const int dz = world.random.nextInt(5) - 2;
        const Pos wanderPos{blockPosition().x + dx, blockPosition().y + dy,
                            blockPosition().z + dz};
        if (world.isLoaded(wanderPos)) {
          navigation().moveTo(world, wanderPos.x + 0.5,
                              static_cast<double>(wanderPos.y),
                              wanderPos.z + 0.5, 1.0);
        }
      } else {
        --idleStrollCooldown_;
      }
    }
    return;
  }

  const ItemStack &mainHand = getItemBySlot(EquipmentSlot::MainHand);
  const bool pickingUp = mainHand.empty();
  const auto isWantedChest = [&](const BlockState &s) {
    if (pickingUp) {
      return world.hasTag(s, BlockTag::CopperChests);
    }
    return s.is(Blocks::CHEST) || s.is(Blocks::TRAPPED_CHEST);
  };

  if (transportTargetPos_) {
    const Pos target = *transportTargetPos_;
    if (!world.isLoaded(target) || isContainerLocked(world, target)) {
      stopTransportTarget(world, false);
    } else {
      const BlockState state = world.getBlock(target);
      const ResolvedContainerView view =
          resolveContainerView(world, target, false, false);
      if (!isWantedChest(state) || !view.valid()) {
        stopTransportTarget(world, false);
      }
    }
  }

  if (!transportTargetPos_) {
    const Pos center = blockPosition();
    const int hRad = isPassenger() ? 1 : kTransportHorizontalRadius;
    const int vRad = isPassenger() ? 1 : kTransportVerticalRadius;
    const int minCx = (center.x - hRad) >> 4;
    const int maxCx = (center.x + hRad) >> 4;
    const int minCz = (center.z - hRad) >> 4;
    const int maxCz = (center.z + hRad) >> 4;

    struct Candidate {
      Pos pos{};
      double distSqr = 0.0;
    };
    std::vector<Candidate> candidates;
    for (int cx = minCx; cx <= maxCx; ++cx) {
      for (int cz = minCz; cz <= maxCz; ++cz) {
        world.forEachBlockEntityInChunk(
            cx, cz,
            [&](const Pos &p, const std::shared_ptr<BlockEntity> &be) {
              if (!be || be->removed)
                return;
              if (std::abs(p.x - center.x) > hRad ||
                  std::abs(p.y - center.y) > vRad ||
                  std::abs(p.z - center.z) > hRad) {
                return;
              }
              if (isContainerRemembered(p, gameTime) ||
                  isContainerLocked(world, p)) {
                return;
              }
              const BlockState s = world.getBlock(p);
              if (!isWantedChest(s))
                return;
              if (s.getView("type", "single") != "single") {
                const Pos partner = chestConnectedBlockPos(p, s);
                if (isContainerRemembered(partner, gameTime))
                  return;
              }
              const ResolvedContainerView view =
                  resolveContainerView(world, p, false, false);
              if (!view.valid())
                return;
              const Vec3 diff{p.x + 0.5 - position.x, p.y - position.y,
                              p.z + 0.5 - position.z};
              candidates.push_back(Candidate{p, diff.lengthSqr()});
            });
      }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate &a, const Candidate &b) {
                return a.distSqr < b.distSqr;
              });

    for (const Candidate &cand : candidates) {
      if (isWithinChestReachAt(*this, position, cand.pos, 1.0)) {
        transportTargetPos_ = cand.pos;
        transportPhase_ = TransportPhase::Travelling;
        ticksSinceReachingTarget_ = 0;
        break;
      }
      if (auto path = findPathToChest(*this, world, cand.pos)) {
        if (navigation().moveTo(world, std::move(path), 1.0)) {
          transportTargetPos_ = cand.pos;
          transportPhase_ = TransportPhase::Travelling;
          ticksSinceReachingTarget_ = 0;
          break;
        }
      }
      rememberContainer(unreachableContainers_, kMaxUnreachableContainers,
                        world, cand.pos, world.getBlock(cand.pos));
    }

    if (!transportTargetPos_) {
      transportCooldownTicks_ = kTransportNoTargetCooldown;
      return;
    }
  }

  const Pos target = *transportTargetPos_;
  const BlockState targetState = world.getBlock(target);

  if (transportPhase_ == TransportPhase::Travelling) {
    const double reach = navigation().isDone() ? 1.0 : 0.5;
    if (isWithinChestReachAt(*this, position, target, reach)) {
      ResolvedContainerView view =
          resolveContainerView(world, target, false, true);
      if (!view.valid()) {
        stopTransportTarget(world, false);
        return;
      }
      navigation().stop();
      if (isContainerOpenByAny(view)) {
        transportPhase_ = TransportPhase::Queuing;
        queuingTicks_ = 20 + world.random.nextInt(41);
        return;
      }
      transportPhase_ = TransportPhase::Interacting;
      ticksSinceReachingTarget_ = 0;
      if (pickingUp) {
        interactionKind_ = containerHasAnyItem(view)
                               ? ContainerInteractionKind::PickupItem
                               : ContainerInteractionKind::PickupNoItem;
      } else {
        interactionKind_ = containerCanAcceptFromCopperGolem(view, mainHand)
                               ? ContainerInteractionKind::PlaceItem
                               : ContainerInteractionKind::PlaceNoItem;
      }
    } else if (navigation().isDone()) {
      if (auto retry = findPathToChest(*this, world, target)) {
        (void)navigation().moveTo(world, std::move(retry), 1.0);
      } else {
        rememberContainer(unreachableContainers_, kMaxUnreachableContainers,
                          world, target, targetState);
        stopTransportTarget(world, false);
      }
      return;
    } else {
      return;
    }
  }

  if (transportPhase_ == TransportPhase::Queuing) {
    navigation().stop();
    lookControl().setLookAt(target.x + 0.5, target.y + 0.5, target.z + 0.5,
                            30.0f, 30.0f);
    ResolvedContainerView view =
        resolveContainerView(world, target, false, true);
    if (!view.valid() || --queuingTicks_ <= 0) {
      stopTransportTarget(world, false);
      return;
    }
    if (!isContainerOpenByAny(view)) {
      transportPhase_ = TransportPhase::Interacting;
      ticksSinceReachingTarget_ = 0;
      if (pickingUp) {
        interactionKind_ = containerHasAnyItem(view)
                               ? ContainerInteractionKind::PickupItem
                               : ContainerInteractionKind::PickupNoItem;
      } else {
        interactionKind_ = containerCanAcceptFromCopperGolem(view, mainHand)
                               ? ContainerInteractionKind::PlaceItem
                               : ContainerInteractionKind::PlaceNoItem;
      }
    }
    return;
  }

  // TransportPhase::Interacting
  navigation().stop();
  lookControl().setLookAt(target.x + 0.5, target.y + 0.5, target.z + 0.5,
                          30.0f, 30.0f);
  ++ticksSinceReachingTarget_;

  if (ticksSinceReachingTarget_ == 1) {
    containerUpdateOpenCount(world, target, targetState, 1);
    setOpenedChestPos(target);
    switch (interactionKind_) {
    case ContainerInteractionKind::PickupItem:
      setState(CopperGolemState::GettingItem);
      break;
    case ContainerInteractionKind::PickupNoItem:
      setState(CopperGolemState::GettingNoItem);
      break;
    case ContainerInteractionKind::PlaceItem:
      setState(CopperGolemState::DroppingItem);
      break;
    case ContainerInteractionKind::PlaceNoItem:
    case ContainerInteractionKind::None:
      setState(CopperGolemState::DroppingNoItem);
      break;
    }
  } else if (ticksSinceReachingTarget_ == 9) {
    std::string_view soundId;
    switch (interactionKind_) {
    case ContainerInteractionKind::PickupItem:
      soundId = "minecraft:entity.copper_golem.no_item_get";
      break;
    case ContainerInteractionKind::PickupNoItem:
      soundId = "minecraft:entity.copper_golem.no_item_no_get";
      break;
    case ContainerInteractionKind::PlaceItem:
      soundId = "minecraft:entity.copper_golem.item_drop";
      break;
    case ContainerInteractionKind::PlaceNoItem:
    case ContainerInteractionKind::None:
      soundId = "minecraft:entity.copper_golem.item_no_drop";
      break;
    }
    if (!soundId.empty()) {
      world.playEntitySound(soundId, SoundSource::Neutral, *this, 1.0f, 1.0f);
    }
  }

  if (ticksSinceReachingTarget_ >= kTransportInteractionDuration) {
    closeOpenedChest(world);
    setState(CopperGolemState::Idle);
    ResolvedContainerView view =
        resolveContainerView(world, target, false, true);
    bool keepGoing = false;
    if (view.valid()) {
      if (pickingUp && containerHasAnyItem(view)) {
        ItemStack picked = pickupFromChestView(world, view);
        if (!picked.empty()) {
          setItemSlot(EquipmentSlot::MainHand, std::move(picked));
          setDropChance(EquipmentSlot::MainHand, 2.0f);
          clearTransportMemories();
          keepGoing = true;
        }
      } else if (!pickingUp &&
                 containerCanAcceptFromCopperGolem(view, mainHand)) {
        ItemStack remaining = addItemsToChestView(world, view, mainHand);
        setItemSlot(EquipmentSlot::MainHand, std::move(remaining));
        if (getItemBySlot(EquipmentSlot::MainHand).empty()) {
          clearTransportMemories();
          keepGoing = true;
        }
      }
    }
    if (!keepGoing) {
      rememberContainer(visitedContainers_, kMaxVisitedContainers, world,
                        target, targetState);
      if (visitedContainers_.size() >= kMaxVisitedContainers) {
        clearTransportMemories();
        transportCooldownTicks_ = kTransportNoTargetCooldown;
      }
    }
    transportTargetPos_.reset();
    transportPhase_ = TransportPhase::Travelling;
    interactionKind_ = ContainerInteractionKind::None;
    ticksSinceReachingTarget_ = 0;
  }
}

void CopperGolem::syncDataFields() {
  AbstractGolem::syncDataFields();
  entityData_.set(kDataWeatherStateId, static_cast<int>(weatherState()));
  entityData_.set(kDataCopperGolemStateId, static_cast<int>(state()));
}

bool CopperGolem::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "next_weather_age" || name == "weather_state" ||
         AbstractGolem::isAllowedAdditionalSaveField(name);
}

void CopperGolem::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractGolem::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "next_weather_age",
                     entity_nbt::intTag(4, nextWeatheringTick_));
  entity_nbt::addTag(compound, "weather_state",
                     entity_nbt::strTag(copperWeatherStateName(weatherState())));
}

void CopperGolem::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto nextAge = entity_nbt::integerField(compound, "next_weather_age")) {
    nextWeatheringTick_ = *nextAge;
  } else {
    nextWeatheringTick_ = kUnsetWeatheringTick;
  }
  CopperWeatherState loaded = CopperWeatherState::Unaffected;
  if (const nbt::Tag *ws = entity_nbt::field(compound, "weather_state");
      ws && ws->isString()) {
    if (auto parsed = parseCopperWeatherState(ws->asStringView())) {
      loaded = *parsed;
    }
  }
  setWeatherState(loaded);
  AbstractGolem::readAdditionalSaveData(compound);
}

} // namespace tuff
