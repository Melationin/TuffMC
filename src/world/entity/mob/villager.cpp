#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/item/enchantment.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/track.hpp"
#endif
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace tuff {
namespace {

constexpr std::int64_t kTicksPerDay = 24000;

bool isLegacyIronGolemForbiddenFloor(const BlockState &state) {
  const Block &b = state.block();
  return &b == &Blocks::COBWEB || &b == &Blocks::CACTUS ||
         &b == &Blocks::GLASS_PANE || &b == &Blocks::GLASS ||
         &b == &Blocks::TINTED_GLASS || &b == &Blocks::CONDUIT ||
         &b == &Blocks::ICE || &b == &Blocks::FROSTED_ICE ||
         &b == &Blocks::TNT || &b == &Blocks::GLOWSTONE ||
         &b == &Blocks::BEACON || &b == &Blocks::SEA_LANTERN || b.isLeaves() ||
         b.name().ends_with("_stained_glass") ||
         b.name().ends_with("_stained_glass_pane");
}

bool canSpawnIronGolemOn(const BlockState &floorState,
                         const BlockState &aboveState) {
  if (isLegacyIronGolemForbiddenFloor(floorState))
    return false;
  const bool aboveClear = aboveState.isAir() || isLiquidBlock(aboveState);
  const bool floorSolid =
      blocksMotion(floorState) || &floorState.block() == &Blocks::POWDER_SNOW;
  return aboveClear && floorSolid;
}

bool closerToPoiCenter(Pos poiPos, const Vec3 &entityPos,
                       double maxDist) noexcept {
  const double dx = entityPos.x - (static_cast<double>(poiPos.x) + 0.5);
  const double dy = entityPos.y - (static_cast<double>(poiPos.y) + 0.5);
  const double dz = entityPos.z - (static_cast<double>(poiPos.z) + 0.5);
  return dx * dx + dy * dy + dz * dz < maxDist * maxDist;
}

bool isFarmerRequestedItem(std::string_view itemId) noexcept {
  return itemId == "minecraft:wheat" || itemId == "minecraft:wheat_seeds" ||
         itemId == "minecraft:beetroot_seeds" ||
         itemId == "minecraft:bone_meal";
}

} // namespace

// ===========================================================================
// AbstractVillager
// ===========================================================================

AbstractVillager::AbstractVillager(std::string_view typeId)
    : AgeableMob(typeId), inventory_(kInventorySize) {
  entityData_.define(kDataUnhappyCounter, EntityDataSerializer::Int, 0);
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 16.0f);
  setPathfindingMalus(PathType::FIRE, -1.0f);
}

int AbstractVillager::getUnhappyCounter() const {
  return entityData_.get<int>(kDataUnhappyCounter);
}

void AbstractVillager::setUnhappyCounter(int value) {
  entityData_.set(kDataUnhappyCounter, value);
}

MerchantOffers &AbstractVillager::getOffers(World &world) {
  if (offers_.offers.empty()) {
    updateTrades(world);
  }
  return offers_;
}

void AbstractVillager::setTradingPlayer(std::shared_ptr<ServerPlayer> player) {
  tradingPlayer_ = std::move(player);
}

std::shared_ptr<ServerPlayer> AbstractVillager::getTradingPlayer() const {
  auto locked = tradingPlayer_.lock();
  if (!locked || locked->isRemoved())
    return nullptr;
  return locked;
}

bool AbstractVillager::isTrading() const {
  return getTradingPlayer() != nullptr;
}

ItemStack AbstractVillager::addToInventory(ItemStack stack) {
  if (stack.empty())
    return {};
  const int maxStack = std::max(1, stack.maxStackSize());
  for (ItemStack &slot : inventory_) {
    if (!slot.empty() && slot.isSameItemSameComponents(stack) &&
        slot.count < maxStack) {
      const int add = std::min(stack.count, maxStack - slot.count);
      slot.count += add;
      stack.count -= add;
      if (stack.count <= 0)
        return {};
    }
  }
  for (ItemStack &slot : inventory_) {
    if (slot.empty()) {
      const int put = std::min(stack.count, maxStack);
      slot = stack;
      slot.count = put;
      stack.count -= put;
      if (stack.count <= 0)
        return {};
    }
  }
  return stack;
}

bool AbstractVillager::canAddToInventory(const ItemStack &stack) const {
  if (stack.empty())
    return false;
  const int maxStack = std::max(1, stack.maxStackSize());
  for (const ItemStack &slot : inventory_) {
    if (slot.empty())
      return true;
    if (slot.isSameItemSameComponents(stack) && slot.count < maxStack)
      return true;
  }
  return false;
}

int AbstractVillager::countItemInInventory(std::string_view itemId) const {
  int total = 0;
  for (const ItemStack &slot : inventory_) {
    if (!slot.empty() && slot.id() == itemId)
      total += slot.count;
  }
  return total;
}

int AbstractVillager::removeItemTypeFromInventory(std::string_view itemId,
                                                  int maxCount) {
  int remaining = maxCount;
  for (ItemStack &slot : inventory_) {
    if (remaining <= 0)
      break;
    if (!slot.empty() && slot.id() == itemId) {
      const int take = std::min(slot.count, remaining);
      slot.count -= take;
      remaining -= take;
      if (slot.count <= 0)
        slot = {};
    }
  }
  return maxCount - remaining;
}

void AbstractVillager::clearInventory() {
  std::fill(inventory_.begin(), inventory_.end(), ItemStack{});
}

void AbstractVillager::notifyTrade(World &world, MerchantOffer &offer,
                                   ServerPlayer *player) {
  offer.increaseUses();
  ++offersRevision_;
  rewardTradeXp(world, offer, player);
}

bool AbstractVillager::executeTrade(World &world, std::size_t offerIndex,
                                    ItemStack &slotA, ItemStack &slotB,
                                    ItemStack &outResult,
                                    ServerPlayer *player) {
  MerchantOffers &allOffers = getOffers(world);
  if (offerIndex >= allOffers.offers.size())
    return false;
  MerchantOffer &offer = allOffers.offers[offerIndex];
  if (offer.isOutOfStock())
    return false;
  if (!offer.take(slotA, slotB) &&
      (offer.costB.empty() || !offer.take(slotB, slotA))) {
    return false;
  }
  outResult = offer.assemble();
  notifyTrade(world, offer, player);
  return true;
}

void AbstractVillager::stopTrading() { setTradingPlayer(nullptr); }

void AbstractVillager::die(World &world, const DamageSource &source) {
  AgeableMob::die(world, source);
  stopTrading();
}

void AbstractVillager::syncDataFields() {
  AgeableMob::syncDataFields();
  entityData_.set(kDataUnhappyCounter, getUnhappyCounter());
}

SpawnGroupData AbstractVillager::finalizeSpawn(Random &random,
                                               float specialMultiplier,
                                               SpawnGroupData groupData,
                                               EntitySpawnReason reason) {
  if (!groupData.provided) {
    groupData = defaultAgeableGroupData();
    groupData.shouldSpawnBaby = false;
  }
  return AgeableMob::finalizeSpawn(random, specialMultiplier, groupData,
                                   reason);
}

bool AbstractVillager::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Offers" || name == "Inventory" ||
         AgeableMob::isAllowedAdditionalSaveField(name);
}

void AbstractVillager::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableMob::addAdditionalSaveData(compound);
  if (!offers_.offers.empty()) {
    entity_nbt::addTag(compound, "Offers", offers_.save());
  }
  nbt::Tag invList = nbt::Tag::makeList(10);
  auto &invItems = invList.asList();
  for (const ItemStack &slot : inventory_) {
    if (!slot.empty())
      invItems.push_back(encodeItemStackNbt(slot, true));
  }
  entity_nbt::addTag(compound, "Inventory", std::move(invList));
}

void AbstractVillager::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *offersTag = entity_nbt::field(compound, "Offers")) {
    offers_ = MerchantOffers::load(*offersTag);
  } else {
    offers_.offers.clear();
  }
  ++offersRevision_;
  clearInventory();
  if (const nbt::Tag *inv = entity_nbt::field(compound, "Inventory")) {
    if (inv->isList()) {
      for (const nbt::Tag &entry : inv->asList()) {
        if (auto decoded = decodeItemStackNbt(entry)) {
          (void)addToInventory(std::move(*decoded));
        } else {
          ItemStack legacy;
          if (entity_nbt::decodeItemStackTag(entry, legacy))
            (void)addToInventory(std::move(legacy));
        }
      }
    }
  }
  AgeableMob::readAdditionalSaveData(compound);
}

// ===========================================================================
// Villager
// ===========================================================================

Villager::Villager(std::string_view typeId)
    : AbstractVillager(typeId), lastGossipTime_(-kGossipCooldown) {
  entityData_.define(
      kDataVillagerData, EntityDataSerializer::VillagerData,
      VillagerDataValue{static_cast<int>(VillagerTypeId::Plains),
                        static_cast<int>(VillagerProfessionId::None), 1});
  entityData_.define(kDataVillagerDataFinalized, EntityDataSerializer::Boolean,
                     false);
  setCanPickUpLoot(true);
}

void Villager::registerGoals() {
  navigation().setCanOpenDoors(true);
  navigation().setCanFloat(true);
  navigation().setRequiredPathLength(48.0f);
  VillagerAi::initBrain(*this, brain_);
}

VillagerDataValue Villager::getVillagerData() const {
  return entityData_.get<VillagerDataValue>(kDataVillagerData);
}

void Villager::setVillagerData(VillagerDataValue data) {
  data.type = std::clamp(data.type, 0, static_cast<int>(kVillagerTypeCount) - 1);
  data.profession = std::clamp(
      data.profession, 0, static_cast<int>(kVillagerProfessionCount) - 1);
  data.level = std::clamp(data.level, kMinVillagerLevel, kMaxVillagerLevel);

  const VillagerDataValue current = getVillagerData();
  if (current.profession != data.profession) {
    offers_.offers.clear();
  }
  entityData_.set(kDataVillagerData, data);
  brainNeedsRefresh_ = true;
}

VillagerTypeId Villager::villagerType() const {
  return static_cast<VillagerTypeId>(getVillagerData().type);
}

VillagerProfessionId Villager::profession() const {
  return static_cast<VillagerProfessionId>(getVillagerData().profession);
}

int Villager::villagerLevel() const { return getVillagerData().level; }

void Villager::setProfession(VillagerProfessionId prof) {
  VillagerDataValue data = getVillagerData();
  data.profession = static_cast<int>(prof);
  setVillagerData(data);
}

void Villager::setVillagerType(VillagerTypeId type) {
  VillagerDataValue data = getVillagerData();
  data.type = static_cast<int>(type);
  setVillagerData(data);
}

void Villager::setVillagerLevel(int level) {
  VillagerDataValue data = getVillagerData();
  data.level = level;
  setVillagerData(data);
}

void Villager::refreshBrain(World &world) {
  lastWorld_ = &world;
  brainNeedsRefresh_ = false;
  ensureAiInitialized();
  brain_.stopAll(world, *this);
  VillagerAi::initBrain(*this, brain_);
  updateBrainActivity(world);
}

void Villager::updateBrainActivity(World &world) {
  VillagerAi::updateActivity(world, *this);
}

void Villager::ageBoundaryReached(World &world) { refreshBrain(world); }

void Villager::setAge(int newAge) {
  const bool wasBaby = isBaby();
  AbstractVillager::setAge(newAge);
  const bool nowBaby = isBaby();
  if (wasBaby && !nowBaby && lastWorld_ != nullptr) {
    ageBoundaryReached(*lastWorld_);
  }
}

EntityDimensions Villager::getDimensions(Pose pose) const {
  if (pose == Pose::Sleeping) {
    return EntityDimensions{0.2f, 0.2f, 0.2f, true};
  }
  if (isBaby()) {
    const float scale =
        static_cast<float>(attributes_.getValue(AttributeId::Scale));
    return EntityDimensions{0.49f, 0.99f, 0.63f, false}.scale(scale);
  }
  return AbstractVillager::getDimensions(pose);
}

std::optional<Pos> villagerPoiInWorld(const Brain &brain, MemoryModuleType slot,
                                      const World &world) {
  const auto poi = brain.getMemoryAs<BrainGlobalPos>(slot);
  if (poi && poi->dimension == world.dimensionId())
    return poi->pos;
  return std::nullopt;
}

void Villager::releasePoi(World &world, MemoryModuleType slot) {
  const auto posOpt = villagerPoiInWorld(brain_, slot, world);
  if (!posOpt) {
    brain_.eraseMemory(slot);
    return;
  }
  const PoiPos p{posOpt->x, posOpt->y, posOpt->z};
  const PoiTypeId type = world.pois().getType(p);
  if (type != PoiTypeId::None) {
    bool matches = false;
    switch (slot) {
    case MemoryModuleType::Home:
      matches = (type == PoiTypeId::Home);
      break;
    case MemoryModuleType::JobSite: {
      const PoiTypeId held = poiForProfession(profession());
      matches = (type == held) ||
                ((poiTypeMask(type) & kAcquirableJobSitePoiMask) != 0);
      break;
    }
    case MemoryModuleType::PotentialJobSite:
      matches = (poiTypeMask(type) & kAcquirableJobSitePoiMask) != 0;
      break;
    case MemoryModuleType::MeetingPoint:
      matches = (type == PoiTypeId::Meeting);
      break;
    default:
      break;
    }
    if (matches) {
      world.pois().releaseTicket(p);
    }
  }
  brain_.eraseMemory(slot);
}

void Villager::releaseAllPois(World &world) {
  releasePoi(world, MemoryModuleType::Home);
  releasePoi(world, MemoryModuleType::JobSite);
  releasePoi(world, MemoryModuleType::PotentialJobSite);
  releasePoi(world, MemoryModuleType::MeetingPoint);
}

void Villager::validatePois(World &world) {
  if (brain_.isActive(Activity::Rest)) {
    if (const auto homePos =
            villagerPoiInWorld(brain_, MemoryModuleType::Home, world);
        homePos && world.isLoaded(*homePos) &&
        closerToPoiCenter(*homePos, position, 16.0)) {
      const PoiPos p{homePos->x, homePos->y, homePos->z};
      if (!world.pois().existsAtPosition(PoiTypeId::Home, p)) {
        brain_.eraseMemory(MemoryModuleType::Home);
      } else if (!isSleeping()) {
        const BlockState state = world.getBlock(*homePos);
        if (state.block().isBed() &&
            propertyValue(state, PropertyKind::Occupied, 0) != 0) {
          bool occupiedByVillager = false;
          const Aabb bedBox{static_cast<double>(homePos->x),
                            static_cast<double>(homePos->y),
                            static_cast<double>(homePos->z),
                            static_cast<double>(homePos->x + 1),
                            static_cast<double>(homePos->y + 1),
                            static_cast<double>(homePos->z + 1)};
          for (Entity *e : world.entitiesIn(bedBox)) {
            if (auto *v = dynamic_cast<Villager *>(e);
                v != nullptr && v->isSleeping()) {
              occupiedByVillager = true;
              break;
            }
          }
          brain_.eraseMemory(MemoryModuleType::Home);
          if (!occupiedByVillager) {
            world.pois().releaseTicket(p);
          }
        }
      }
    }
  }

  if (const auto jobPos =
          villagerPoiInWorld(brain_, MemoryModuleType::JobSite, world);
      jobPos && world.isLoaded(*jobPos) &&
      closerToPoiCenter(*jobPos, position, 16.0)) {
    const PoiTypeId expected = poiForProfession(profession());
    const PoiPos p{jobPos->x, jobPos->y, jobPos->z};
    if (expected == PoiTypeId::None ||
        !world.pois().existsAtPosition(expected, p)) {
      releasePoi(world, MemoryModuleType::JobSite);
    }
  }

  if (const auto potPos =
          villagerPoiInWorld(brain_, MemoryModuleType::PotentialJobSite, world);
      potPos && world.isLoaded(*potPos) &&
      closerToPoiCenter(*potPos, position, 16.0)) {
    const std::uint32_t mask = VillagerAi::acquirableJobSiteMask(profession());
    const PoiPos p{potPos->x, potPos->y, potPos->z};
    if (mask == 0 || !world.pois().exists(p, mask)) {
      releasePoi(world, MemoryModuleType::PotentialJobSite);
    }
  }

  if (brain_.isActive(Activity::Meet)) {
    if (const auto meetPos =
            villagerPoiInWorld(brain_, MemoryModuleType::MeetingPoint, world);
        meetPos && world.isLoaded(*meetPos) &&
        closerToPoiCenter(*meetPos, position, 16.0)) {
      const PoiPos p{meetPos->x, meetPos->y, meetPos->z};
      if (!world.pois().existsAtPosition(PoiTypeId::Meeting, p)) {
        brain_.eraseMemory(MemoryModuleType::MeetingPoint);
      }
    }
  }

  const VillagerProfessionId prof = profession();
  if (!isBaby() && !brain_.hasMemoryValue(MemoryModuleType::JobSite) &&
      prof != VillagerProfessionId::None &&
      prof != VillagerProfessionId::Nitwit && villagerXp_ == 0 &&
      villagerLevel() <= 1) {
    setProfession(VillagerProfessionId::None);
    offers_.offers.clear();
    ++offersRevision_;
  }
}

void Villager::startSleeping(World &world, Pos bedPos) {
  LivingEntity::startSleeping(world, bedPos);
  brain_.setMemory(MemoryModuleType::LastSlept, world.gameTime());
}

void Villager::stopSleeping(World &world) {
  LivingEntity::stopSleeping(world);
  brain_.setMemory(MemoryModuleType::LastWoken, world.gameTime());
}

void Villager::stopSleeping() { LivingEntity::stopSleeping(); }

bool Villager::needsToRestock() const {
  for (const MerchantOffer &offer : offers_.offers) {
    if (offer.needsRestock())
      return true;
  }
  return false;
}

bool Villager::allowedToRestock(std::int64_t gameTime) const {
  return numberOfRestocksToday_ == 0 ||
         (numberOfRestocksToday_ < 2 &&
          gameTime > lastRestockGameTime_ + 2400);
}

void Villager::catchUpDemand(World &world) {
  (void)world;
  const int missedUpdates = 2 - numberOfRestocksToday_;
  if (missedUpdates > 0) {
    for (MerchantOffer &offer : offers_.offers) {
      offer.resetUses();
    }
    ++offersRevision_;
  }
  for (int i = 0; i < missedUpdates; ++i) {
    updateDemand(world);
  }
}

void Villager::updateDemand(World &world) {
  (void)world;
  for (MerchantOffer &offer : offers_.offers) {
    offer.updateDemand();
  }
  ++offersRevision_;
}

void Villager::resetNumberOfRestocks(World &world) {
  catchUpDemand(world);
  numberOfRestocksToday_ = 0;
}

bool Villager::shouldRestock(World &world) {
  const std::int64_t halfDayPassedTime = lastRestockGameTime_ + 12000;
  const std::int64_t gameTime = world.gameTime();
  bool isNewDay = gameTime > halfDayPassedTime;
  const std::int64_t currentDay = world.dayTime() / kTicksPerDay;
  if (lastRestockCheckDay_ > 0 && currentDay > lastRestockCheckDay_) {
    isNewDay = true;
  }
  lastRestockCheckDay_ = currentDay;
  if (isNewDay) {
    lastRestockGameTime_ = gameTime;
    resetNumberOfRestocks(world);
  }
  return allowedToRestock(gameTime) && needsToRestock();
}

void Villager::restock(World &world) {
  updateDemand(world);
  for (MerchantOffer &offer : offers_.offers) {
    offer.resetUses();
  }
  ++offersRevision_;
  lastRestockGameTime_ = world.gameTime();
  ++numberOfRestocksToday_;
}

int Villager::getPlayerReputation(const EntityUuid &playerUuid) const {
  return gossips_.getReputation(playerUuid);
}

void Villager::updateSpecialPrices(const ServerPlayer &player) {
  resetSpecialPrices();
  const int reputation = getPlayerReputation(player.uuid);
  if (reputation != 0) {
    for (MerchantOffer &offer : offers_.offers) {
      const int diff = -static_cast<int>(
          std::floor(static_cast<float>(reputation) * offer.priceMultiplier));
      offer.addToSpecialPriceDiff(diff);
    }
  }
  if (const auto *hero = player.getEffect(MobEffectId::HeroOfTheVillage)) {
    const double modifier = 0.3 + 0.0625 * static_cast<double>(hero->amplifier);
    for (MerchantOffer &offer : offers_.offers) {
      const int costReduction = static_cast<int>(
          std::floor(modifier * static_cast<double>(offer.baseCostA.count)));
      offer.addToSpecialPriceDiff(-std::max(costReduction, 1));
    }
  }
  ++offersRevision_;
}

void Villager::resetSpecialPrices() {
  for (MerchantOffer &offer : offers_.offers) {
    offer.resetSpecialPriceDiff();
  }
  ++offersRevision_;
}

void Villager::setTradingPlayer(std::shared_ptr<ServerPlayer> player) {
  const bool shouldStop = getTradingPlayer() != nullptr && player == nullptr;
  AbstractVillager::setTradingPlayer(std::move(player));
  if (shouldStop) {
    stopTrading();
  }
}

void Villager::stopTrading() {
  AbstractVillager::stopTrading();
  resetSpecialPrices();
}

void Villager::updateTrades(World &world) {
  const VillagerDataValue data = getVillagerData();
  const VillagerProfessionId prof =
      static_cast<VillagerProfessionId>(data.profession);
  if (prof == VillagerProfessionId::None ||
      prof == VillagerProfessionId::Nitwit) {
    return;
  }
  populateVillagerOffersForLevel(prof, static_cast<VillagerTypeId>(data.type),
                                 data.level, offers_, world.random, &world,
                                 blockPosition());
  ++offersRevision_;
}

bool Villager::shouldIncreaseLevel() const {
  const int level = villagerLevel();
  return villagerLevelCanLevelUp(level) &&
         villagerXp_ >= maxXpPerLevel(level);
}

void Villager::increaseMerchantCareer(World &world) {
  VillagerDataValue data = getVillagerData();
  if (!villagerLevelCanLevelUp(data.level))
    return;
  ++data.level;
  entityData_.set(kDataVillagerData, data);
  updateTrades(world);
}

void Villager::notifyTrade(World &world, MerchantOffer &offer,
                           ServerPlayer *player) {
  if (player) {
    lastTradedPlayer_ = player->uuid;
  } else if (const auto trader = getTradingPlayer()) {
    lastTradedPlayer_ = trader->uuid;
  } else {
    lastTradedPlayer_.reset();
  }
  AbstractVillager::notifyTrade(world, offer, player);
}

void Villager::rewardTradeXp(World &world, const MerchantOffer &offer,
                             ServerPlayer *) {
  int popXp = 3 + world.random.nextInt(4);
  villagerXp_ += offer.xp;

  if (shouldIncreaseLevel()) {
    updateMerchantTimer_ = 40;
    increaseProfessionLevelOnUpdate_ = true;
    popXp += 5;
  }

  if (offer.rewardExp) {
    auto orb = std::make_shared<ExperienceOrb>(
        world, Vec3{position.x, position.y + 0.5, position.z}, popXp);
    world.addEntity(std::move(orb));
  }
}

void Villager::onReputationEventFrom(ReputationEventType type,
                                     const Entity &source) {
  applyReputationEvent(type, source.uuid);
}

void Villager::applyReputationEvent(ReputationEventType type,
                                   const EntityUuid &source) {
  if (source == EntityUuid{})
    return;
  switch (type) {
  case ReputationEventType::ZombieVillagerCured:
    gossips_.add(source, GossipType::MajorPositive, 20);
    gossips_.add(source, GossipType::MinorPositive, 25);
    break;
  case ReputationEventType::Trade:
    gossips_.add(source, GossipType::Trading, 2);
    break;
  case ReputationEventType::VillagerHurt:
    gossips_.add(source, GossipType::MinorNegative, 25);
    break;
  case ReputationEventType::VillagerKilled:
    gossips_.add(source, GossipType::MajorNegative, 25);
    break;
  case ReputationEventType::GolemKilled:
    gossips_.add(source, GossipType::MinorNegative, 25);
    break;
  }
}

int Villager::foodPointsForItem(std::string_view itemId) noexcept {
  if (itemId == "minecraft:bread")
    return 4;
  if (itemId == "minecraft:carrot" || itemId == "minecraft:potato" ||
      itemId == "minecraft:beetroot") {
    return 1;
  }
  return 0;
}

int Villager::countFoodPointsInInventory() const {
  int total = 0;
  for (const ItemStack &slot : inventory_) {
    if (!slot.empty()) {
      total += foodPointsForItem(slot.id()) * slot.count;
    }
  }
  return total;
}

bool Villager::canBreed() const {
  return foodLevel_ + countFoodPointsInInventory() >= kBreedingFoodThreshold &&
         !isSleeping() && getAge() == 0;
}

void Villager::eatUntilFull() {
  if (!hungry() || countFoodPointsInInventory() == 0)
    return;
  for (ItemStack &slot : inventory_) {
    if (slot.empty())
      continue;
    const int pts = foodPointsForItem(slot.id());
    if (pts <= 0)
      continue;
    while (slot.count > 0 && hungry()) {
      foodLevel_ = std::min(255, foodLevel_ + pts);
      --slot.count;
    }
    if (slot.count <= 0)
      slot = {};
    if (!hungry())
      return;
  }
}

void Villager::eatAndDigestFood() {
  eatUntilFull();
  foodLevel_ = std::max(0, foodLevel_ - kBreedingFoodThreshold);
}

bool Villager::hasExcessFood() const {
  return countFoodPointsInInventory() >= kExcessFoodThreshold;
}

bool Villager::wantsMoreFood() const {
  return countFoodPointsInInventory() < kBreedingFoodThreshold;
}

bool Villager::isPlantableSeed(std::string_view itemId) {
  if (const auto tagged =
          itemHasTag(itemId, "minecraft:villager_plantable_seeds")) {
    return *tagged;
  }
  return itemId == "minecraft:wheat_seeds" || itemId == "minecraft:potato" ||
         itemId == "minecraft:carrot" || itemId == "minecraft:beetroot_seeds" ||
         itemId == "minecraft:torchflower_seeds" ||
         itemId == "minecraft:pitcher_pod";
}

bool Villager::isVillagerPickUpItem(std::string_view itemId) {
  if (const auto tagged = itemHasTag(itemId, "minecraft:villager_picks_up")) {
    return *tagged;
  }
  return isPlantableSeed(itemId) || itemId == "minecraft:bread" ||
         itemId == "minecraft:wheat" || itemId == "minecraft:beetroot";
}

bool Villager::hasFarmSeeds() const {
  for (const ItemStack &slot : inventory_) {
    if (!slot.empty() && isPlantableSeed(slot.id())) {
      return true;
    }
  }
  return false;
}

bool Villager::wantsToPickUp(World &world, const ItemStack &stack) const {
  (void)world;
  if (stack.empty())
    return false;
  const bool picksUp = isVillagerPickUpItem(stack.id());
  const bool requested =
      (profession() == VillagerProfessionId::Farmer &&
       isFarmerRequestedItem(stack.id()));
  return (picksUp || requested) && canAddToInventory(stack);
}

std::shared_ptr<Villager>
Villager::getBreedOffspring(World &world, const Villager &partner) const {
  const double roll = world.random.nextDouble();
  VillagerTypeId childType = villagerType();
  if (roll < 0.5) {
    childType = villagerTypeForBiome(world.getBiome(blockPosition()));
  } else if (roll >= 0.75) {
    childType = partner.villagerType();
  }
  auto child = std::make_shared<Villager>("minecraft:villager");
  child->setVillagerData(VillagerDataValue{
      static_cast<int>(childType),
      static_cast<int>(VillagerProfessionId::None), 1});
  child->entityData_.set(kDataVillagerDataFinalized, true);
  return child;
}

void Villager::gossip(World &world, Villager &target, std::int64_t timestamp) {
  const bool selfReady = (timestamp < lastGossipTime_ ||
                          timestamp >= lastGossipTime_ + kGossipCooldown);
  const bool targetReady =
      (timestamp < target.lastGossipTime_ ||
       timestamp >= target.lastGossipTime_ + kGossipCooldown);
  if (selfReady && targetReady) {
    gossips_.transferFrom(target.gossips_, world.random, kMaxGossipTopics);
    lastGossipTime_ = timestamp;
    target.lastGossipTime_ = timestamp;
    spawnGolemIfNeeded(world, timestamp, kGolemNeededGossip);
  }
}

void Villager::maybeDecayGossip(World &world) {
  const std::int64_t timestamp = world.gameTime();
  if (lastGossipDecayTime_ == 0) {
    lastGossipDecayTime_ = timestamp;
  } else if (timestamp >= lastGossipDecayTime_ + kGossipDecayInterval) {
    gossips_.decay();
    lastGossipDecayTime_ = timestamp;
  }
}

bool Villager::golemSpawnConditionsMet(std::int64_t gameTime) const {
  const auto lastSlept = brain_.getMemoryAs<std::int64_t>(MemoryModuleType::LastSlept);
  return lastSlept.has_value() &&
         (gameTime - *lastSlept) < kTimeSinceSleepingForGolem;
}

bool Villager::wantsToSpawnGolem(std::int64_t gameTime) const {
  return golemSpawnConditionsMet(gameTime) &&
         !brain_.hasMemoryValue(MemoryModuleType::GolemDetectedRecently);
}

bool Villager::spawnGolemIfNeeded(World &world, std::int64_t gameTime,
                                  int villagersNeededToAgree) {
  if (!wantsToSpawnGolem(gameTime))
    return false;

  const Aabb searchBox = boundingBox().inflate(
      kGolemAgreeDistance, kGolemAgreeDistance, kGolemAgreeDistance);
#ifdef TUFF_CARPET
  carpet::trackGolemAttempt(world, *this);
#endif
  std::vector<Villager *> nearbyVillagers;
  bool seenSelf = false;
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e->isRemoved() || !e->isAlive())
      continue;
    if (auto *v = dynamic_cast<Villager *>(e)) {
      nearbyVillagers.push_back(v);
      if (v == this)
        seenSelf = true;
    }
  }
  if (!seenSelf && isAlive() && !isRemoved()) {
    nearbyVillagers.push_back(this);
  }

  int agreeCount = 0;
  for (const Villager *v : nearbyVillagers) {
    if (v->wantsToSpawnGolem(gameTime)) {
      if (++agreeCount >= villagersNeededToAgree)
        break;
    }
  }
  if (agreeCount < villagersNeededToAgree)
    return false;

  const Pos start = blockPosition();
  constexpr int kSpawnAttempts = 10;
  constexpr int kRangeXZ = 8;
  constexpr int kRangeY = 6;

  for (int attempt = 0; attempt < kSpawnAttempts; ++attempt) {
    const int dx = world.random.nextInt(kRangeXZ * 2 + 1) - kRangeXZ;
    const int dz = world.random.nextInt(kRangeXZ * 2 + 1) - kRangeXZ;
    const Pos topPos{start.x + dx, start.y + kRangeY, start.z + dz};
    if (!world.isLoaded(topPos))
      continue;

    BlockState aboveState = world.getBlock(topPos);
    std::optional<Pos> spawnPos;
    for (int y = start.y + kRangeY - 1; y >= start.y - kRangeY - 1; --y) {
      const Pos curPos{topPos.x, y, topPos.z};
      if (!world.isLoaded(curPos))
        break;
      const BlockState curState = world.getBlock(curPos);
      if (canSpawnIronGolemOn(curState, aboveState)) {
        spawnPos = Pos{curPos.x, curPos.y + 1, curPos.z};
        break;
      }
      aboveState = curState;
    }

    if (!spawnPos.has_value())
      continue;

    auto golem = std::make_shared<IronGolem>("minecraft:iron_golem");
    golem->setPos(static_cast<double>(spawnPos->x) + 0.5,
                  static_cast<double>(spawnPos->y),
                  static_cast<double>(spawnPos->z) + 0.5);
    golem->oldPosition = golem->position;
    // Villager.spawnGolemIfNeeded passes checkCollisions=false to SpawnUtil.
    // Only the central column and blocking entities veto the placement.
    if (!golem->checkSpawnObstruction(world)) {
      continue;
    }

    golem->setPlayerCreated(false);
    golem->finalizeSpawn(world, SpawnGroupData{},
                         EntitySpawnReason::MobSummoned);
    world.addEntity(std::move(golem));
    for (Villager *v : nearbyVillagers) {
      GolemSensor::golemDetected(v->brain());
    }
    return true;
  }

  return false;
}

void Villager::tick(World &world) {
#ifdef TUFF_CARPET
  carpet::trackVillagerTick(world, *this);
#endif
  lastWorld_ = &world;
  AbstractVillager::tick(world);
  const int unhappy = getUnhappyCounter();
  if (unhappy > 0) {
    setUnhappyCounter(unhappy - 1);
  }
  maybeDecayGossip(world);
}

void Villager::aiStep(World &world) {
  lastWorld_ = &world;
  if (isSleeping()) {
    jumping = false;
    xxa = 0.0f;
    yya = 0.0f;
    zza = 0.0f;
  }
  AbstractVillager::aiStep(world);
  if (!isAlive() || isNoAi() || !world.rules.mobGriefing || !canPickUpLoot() ||
      isSleeping()) {
    return;
  }
  const Aabb searchBox = boundingBox().inflate(1.0, 0.0, 1.0);
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e->isRemoved() || !e->isItemEntity())
      continue;
    auto *itemEnt = static_cast<ItemEntity *>(e);
    if (itemEnt->item.empty() || itemEnt->pickupDelay != 0)
      continue;
    if (wantsToPickUp(world, itemEnt->item)) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::Action pickup(world, this, TP_PICKUP);
      if (pickup) {
        pickup.pos = itemEnt->blockPosition();
        pickup.text = itemEnt->item.id();
        pickup.data = typeName();
        pickup.value = itemEnt->item.count;
        if (!pickup.allow())
          continue;
      }
#endif
      ItemStack leftover = addToInventory(itemEnt->item);
      if (leftover.count < itemEnt->item.count)
        itemEnt->notifyPickup(world, *this);
      if (leftover.empty()) {
        itemEnt->discard();
      } else {
        itemEnt->item = std::move(leftover);
        itemEnt->syncDataFields();
      }
#ifdef TUFF_PLUGIN_LOADER
      if (pickup) {
        pickup.flags = itemEnt->isRemoved() ? 0u : static_cast<uint32_t>(itemEnt->item.count);
        pickup.value -= pickup.flags;
        pickup.finish(pickup.value > 0);
      }
#endif
    }
  }
  if (hungry() && countFoodPointsInInventory() > 0) {
    eatUntilFull();
  }
}

void Villager::travel(World &world, Vec3 input) {
  if (isSleeping()) {
    deltaMovement = {};
    return;
  }
  AbstractVillager::travel(world, input);
}

void Villager::customServerAiStep(World &world) {
  lastWorld_ = &world;
  validatePois(world);
  if (brainNeedsRefresh_) {
    refreshBrain(world);
  }
  brain_.tick(world, *this);
  if (brainNeedsRefresh_) {
    refreshBrain(world);
  } else {
    updateBrainActivity(world);
  }
  if (assignProfessionWhenSpawned_) {
    assignProfessionWhenSpawned_ = false;
  }

  if (!isTrading() && updateMerchantTimer_ > 0) {
    --updateMerchantTimer_;
    if (updateMerchantTimer_ <= 0) {
      if (increaseProfessionLevelOnUpdate_) {
        increaseMerchantCareer(world);
        increaseProfessionLevelOnUpdate_ = false;
      }
      addEffect(MobEffectInstance{MobEffectId::Regeneration, 200, 0}, this);
    }
  }

  if (auto tradedPlayer = std::exchange(lastTradedPlayer_, std::nullopt)) {
    applyReputationEvent(ReputationEventType::Trade, *tradedPlayer);
    world.broadcastEntityEvent(*this, EntityEvent::VillagerHappy);
  }

  if (!isNoAi() && world.random.nextInt(100) == 0) {
    Raid *raid = world.getRaidAt(blockPosition());
    if (raid != nullptr && raid->isActive() && !raid->isOver()) {
      world.broadcastEntityEvent(*this, EntityEvent::VillagerSweat);
    }
  }

  if (profession() == VillagerProfessionId::None && isTrading()) {
    stopTrading();
  }

  AbstractVillager::customServerAiStep(world);
}

bool Villager::interact(World &world, ServerPlayer &player) {
#ifdef TUFF_CARPET
  if (carpet::trackVillagerInteraction(world, *this, player))
    return false;
#endif
  lastWorld_ = &world;
  if (!isAlive() || isTrading() || isSleeping())
    return false;
  if (isBaby()) {
    setUnhappyCounter(40);
    return true;
  }
  const bool noOffers = getOffers(world).offers.empty();
  if (noOffers) {
    setUnhappyCounter(40);
    return false;
  }
  updateSpecialPrices(player);
  if (auto sp = std::dynamic_pointer_cast<ServerPlayer>(
          player.weak_from_this().lock())) {
    setTradingPlayer(std::move(sp));
  }
  return true;
}

bool Villager::hurtServer(World &world, const DamageSource &source,
                          float amount) {
  lastWorld_ = &world;
  if (isSleeping()) {
    stopSleeping(world);
  }
  if (isAlive() && source.kind == DamageKind::LightningBolt &&
      source.directEntity &&
      source.directEntity->typeName() == "minecraft:lightning_bolt" &&
      world.difficulty != Difficulty::Peaceful) {
    if (auto witch = createMob(world, "minecraft:witch")) {
      snapToMob(*witch, position.x, position.y, position.z, yaw);
      witch->pitch = pitch;
      witch->setNoAi(isNoAi());
      witch->setCustomName(customName());
      witch->setCustomNameVisible(isCustomNameVisible());
      witch->finalizeSpawn(world, SpawnGroupData{},
                           EntitySpawnReason::Conversion);
      witch->setPersistenceRequired();
      setTradingPlayer(nullptr);
      releaseAllPois(world);
      world.addEntity(std::move(witch));
      discard();
      return true;
    }
  }
  const bool wasHurt = AbstractVillager::hurtServer(world, source, amount);
  if (wasHurt && source.causingEntity != nullptr) {
    onReputationEventFrom(ReputationEventType::VillagerHurt,
                          *source.causingEntity);
    ensureAiInitialized();
    brain_.setMemory(MemoryModuleType::HurtBy, true);
    if (source.causingEntity->isLiving()) {
      if (auto attacker = source.causingEntity->weak_from_this().lock()) {
        brain_.setMemory(MemoryModuleType::HurtByEntity,
                         std::weak_ptr<Entity>(attacker));
      }
    }
    if (isAlive() && source.causingEntity->isPlayer()) {
      world.broadcastEntityEvent(*this, EntityEvent::VillagerAngry);
    }
  }
  return wasHurt;
}

void Villager::tellWitnessesThatIWasMurdered(World &world,
                                             const Entity &murderer) {
  const Aabb box = boundingBox().inflate(16.0, 16.0, 16.0);
  for (Entity *e : world.entitiesIn(box)) {
    if (!e || e == this || e->isRemoved() || !e->isAlive())
      continue;
    if (auto *witness = dynamic_cast<Villager *>(e)) {
      if (hasLineOfSight(world, *witness)) {
        witness->onReputationEventFrom(ReputationEventType::VillagerKilled,
                                       murderer);
      }
    }
  }
}

void Villager::die(World &world, const DamageSource &source) {
  lastWorld_ = &world;
  if (source.causingEntity != nullptr) {
    tellWitnessesThatIWasMurdered(world, *source.causingEntity);
  }
  if (isSleeping()) {
    stopSleeping(world);
  }
  releaseAllPois(world);

  // 26.1 Zombie.killedEntity: Normal 50%, Hard 100% converts Villager to ZombieVillager.
  if (const auto *zombie = dynamic_cast<const Zombie *>(source.causingEntity);
      zombie != nullptr && zombie->typeName() != "minecraft:zombified_piglin") {
    const bool convert =
        (world.difficulty == Difficulty::Hard) ||
        (world.difficulty == Difficulty::Normal &&
         world.random.nextInt(2) == 0);
    if (convert) {
      auto zv = std::make_shared<ZombieVillager>("minecraft:zombie_villager");
      snapToMob(*zv, position.x, position.y, position.z, yaw);
      zv->pitch = pitch;
      zv->oldPitch = oldPitch;
      zv->yBodyRot = yBodyRot;
      zv->yBodyRotO = yBodyRotO;
      zv->setBaby(isBaby());
      zv->setNoAi(isNoAi());
      zv->setLeftHanded(isLeftHanded());
      zv->persistenceRequired = persistenceRequired;
      if (customName().has_value()) {
        zv->setCustomName(customName());
        zv->setCustomNameVisible(isCustomNameVisible());
      }
      zv->setVillagerData(getVillagerData());
      zv->setVillagerXp(villagerXp_);
      if (!gossips_.empty()) {
        zv->setGossipsTag(gossips_.save());
      }
      if (!offers_.offers.empty()) {
        zv->setOffersTag(offers_.save());
      }
      world.addEntity(std::move(zv));
      discard();
      AbstractVillager::die(world, source);
      return;
    }
  }

  AbstractVillager::die(world, source);
}

SpawnGroupData Villager::finalizeSpawn(Random &random, float specialMultiplier,
                                       SpawnGroupData groupData,
                                       EntitySpawnReason reason) {
  if (reason == EntitySpawnReason::Breeding) {
    setProfession(VillagerProfessionId::None);
  }
  if (reason == EntitySpawnReason::Structure) {
    assignProfessionWhenSpawned_ = true;
  }
  return AbstractVillager::finalizeSpawn(random, specialMultiplier, groupData,
                                         reason);
}

SpawnGroupData Villager::finalizeSpawn(World &world, SpawnGroupData groupData,
                                       EntitySpawnReason reason) {
  lastWorld_ = &world;
  if (!entityData_.get<bool>(kDataVillagerDataFinalized)) {
    const VillagerTypeId biomeType =
        villagerTypeForBiome(world.getBiome(blockPosition()));
    setVillagerType(biomeType);
    entityData_.set(kDataVillagerDataFinalized, true);
  }
  if (reason != EntitySpawnReason::Conversion &&
      reason != EntitySpawnReason::Breeding && !groupData.provided &&
      world.random.nextFloat() < 0.05f) {
    setAge(kBabyStartAge);
  }
  const SpawnGroupData result =
      AbstractVillager::finalizeSpawn(world, groupData, reason);
  refreshBrain(world);
  return result;
}

void Villager::syncDataFields() {
  AbstractVillager::syncDataFields();
  entityData_.set(kDataVillagerData, getVillagerData());
}

bool Villager::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "VillagerData" || name == "VillagerDataFinalized" ||
         name == "FoodLevel" || name == "Gossips" || name == "Xp" ||
         name == "LastRestock" || name == "LastGossipDecay" ||
         name == "RestocksToday" || name == "LastGossip" ||
         name == "LastRestockCheckDay" ||
         name == "AssignProfessionWhenSpawned" ||
         AbstractVillager::isAllowedAdditionalSaveField(name);
}

void Villager::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractVillager::addAdditionalSaveData(compound);
  const VillagerDataValue data = getVillagerData();
  nbt::Tag vdata = nbt::Tag::makeCompound();
  entity_nbt::addTag(
      vdata, "type",
      entity_nbt::strTag(std::string(
          villagerTypeName(static_cast<VillagerTypeId>(data.type)))));
  entity_nbt::addTag(
      vdata, "profession",
      entity_nbt::strTag(std::string(villagerProfessionName(
          static_cast<VillagerProfessionId>(data.profession)))));
  entity_nbt::addTag(vdata, "level", entity_nbt::intTag(3, data.level));
  entity_nbt::addTag(compound, "VillagerData", std::move(vdata));

  entity_nbt::addTag(
      compound, "VillagerDataFinalized",
      entity_nbt::intTag(1, entityData_.get<bool>(kDataVillagerDataFinalized)
                                ? 1
                                : 0));
  entity_nbt::addTag(compound, "FoodLevel",
                     entity_nbt::intTag(1, std::clamp(foodLevel_, 0, 255)));
  entity_nbt::addTag(compound, "Gossips", gossips_.save());
  entity_nbt::addTag(compound, "Xp", entity_nbt::intTag(3, villagerXp_));
  entity_nbt::addTag(compound, "LastRestock",
                     entity_nbt::intTag(4, lastRestockGameTime_));
  entity_nbt::addTag(compound, "LastGossipDecay",
                     entity_nbt::intTag(4, lastGossipDecayTime_));
  entity_nbt::addTag(compound, "LastGossip",
                     entity_nbt::intTag(4, lastGossipTime_));
  entity_nbt::addTag(compound, "RestocksToday",
                     entity_nbt::intTag(3, numberOfRestocksToday_));
  if (assignProfessionWhenSpawned_) {
    entity_nbt::addTag(compound, "AssignProfessionWhenSpawned",
                       entity_nbt::intTag(1, 1));
  }
}

void Villager::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *vdata = entity_nbt::field(compound, "VillagerData");
      vdata && vdata->isCompound()) {
    VillagerDataValue parsed{static_cast<int>(VillagerTypeId::Plains),
                             static_cast<int>(VillagerProfessionId::None), 1};
    if (const nbt::Tag *typeTag = entity_nbt::field(*vdata, "type");
        typeTag && typeTag->isString()) {
      if (const auto t = villagerTypeFromName(typeTag->asStringView())) {
        parsed.type = static_cast<int>(*t);
      }
    }
    if (const nbt::Tag *profTag = entity_nbt::field(*vdata, "profession");
        profTag && profTag->isString()) {
      if (const auto p = villagerProfessionFromName(profTag->asStringView())) {
        parsed.profession = static_cast<int>(*p);
      }
    }
    if (const auto lvl = entity_nbt::integerField(*vdata, "level")) {
      parsed.level = static_cast<int>(*lvl);
    }
    entityData_.set(kDataVillagerDataFinalized, true);
    entityData_.set(kDataVillagerData, parsed);
  }
  if (const auto fin =
          entity_nbt::integerField(compound, "VillagerDataFinalized");
      fin && *fin != 0) {
    entityData_.set(kDataVillagerDataFinalized, true);
  }
  if (const auto food = entity_nbt::integerField(compound, "FoodLevel")) {
    foodLevel_ = static_cast<int>(std::clamp<std::int64_t>(*food, 0, 255));
  } else {
    foodLevel_ = 0;
  }
  gossips_.clear();
  if (const nbt::Tag *gossipsTag = entity_nbt::field(compound, "Gossips")) {
    gossips_.load(*gossipsTag);
  }
  villagerXp_ = static_cast<int>(
      entity_nbt::integerField(compound, "Xp").value_or(0));
  lastRestockGameTime_ =
      entity_nbt::integerField(compound, "LastRestock").value_or(0);
  lastGossipDecayTime_ =
      entity_nbt::integerField(compound, "LastGossipDecay").value_or(0);
  lastGossipTime_ = entity_nbt::integerField(compound, "LastGossip")
                        .value_or(-kGossipCooldown);
  numberOfRestocksToday_ = static_cast<int>(
      entity_nbt::integerField(compound, "RestocksToday").value_or(0));
  assignProfessionWhenSpawned_ =
      entity_nbt::integerField(compound, "AssignProfessionWhenSpawned")
          .value_or(0) != 0;

  AbstractVillager::readAdditionalSaveData(compound);
  // Villager.readAdditionalSaveData refreshes the brain after loading age and
  // profession. The factory already registered the default (jobless) work
  // package. Rebuild before the first brain tick, when a World is available.
  brainNeedsRefresh_ = true;
}

// ===========================================================================
// ZombieVillager
// ===========================================================================

ZombieVillager::ZombieVillager(std::string_view typeId) : Zombie(typeId) {
  entityData_.define(kDataConvertingId, EntityDataSerializer::Boolean, false);
  entityData_.define(
      kDataVillagerData, EntityDataSerializer::VillagerData,
      VillagerDataValue{static_cast<int>(VillagerTypeId::Plains),
                        static_cast<int>(VillagerProfessionId::None), 1});
  entityData_.define(kDataVillagerDataFinalized, EntityDataSerializer::Boolean,
                     false);
}

bool ZombieVillager::isConverting() const {
  return entityData_.get<bool>(kDataConvertingId);
}

VillagerDataValue ZombieVillager::getVillagerData() const {
  return entityData_.get<VillagerDataValue>(kDataVillagerData);
}

void ZombieVillager::setVillagerData(VillagerDataValue data) {
  data.type = std::clamp(data.type, 0, static_cast<int>(kVillagerTypeCount) - 1);
  data.profession = std::clamp(
      data.profession, 0, static_cast<int>(kVillagerProfessionCount) - 1);
  data.level = std::clamp(data.level, kMinVillagerLevel, kMaxVillagerLevel);
  if (getVillagerData().profession != data.profession) {
    offersTag_.reset();
  }
  entityData_.set(kDataVillagerData, data);
  entityData_.set(kDataVillagerDataFinalized, true);
}

void ZombieVillager::startConverting(World &world,
                                     std::optional<EntityUuid> starter,
                                     int time) {
  conversionStarter_ = starter;
  villagerConversionTime_ = time;
  entityData_.set(kDataConvertingId, true);
  removeEffect(MobEffectId::Weakness);
  const int strengthAmp = std::max(0, std::min(static_cast<int>(world.difficulty) - 1, 0));
  addEffect(MobEffectInstance{MobEffectId::Strength, time, strengthAmp}, this);
  world.broadcastEntityEvent(*this, EntityEvent::ZombieConverting);
}

int ZombieVillager::getConversionProgress(World &world) {
  int amount = 1;
  if (world.random.nextFloat() < 0.01f) {
    int specialBlocksCount = 0;
    const int baseX = static_cast<int>(position.x);
    const int baseY = static_cast<int>(position.y);
    const int baseZ = static_cast<int>(position.z);
    for (int xx = baseX - kSpecialBlockRadius;
         xx < baseX + kSpecialBlockRadius &&
         specialBlocksCount < kMaxSpecialBlocksCount;
         ++xx) {
      for (int yy = baseY - kSpecialBlockRadius;
           yy < baseY + kSpecialBlockRadius &&
           specialBlocksCount < kMaxSpecialBlocksCount;
           ++yy) {
        for (int zz = baseZ - kSpecialBlockRadius;
             zz < baseZ + kSpecialBlockRadius &&
             specialBlocksCount < kMaxSpecialBlocksCount;
             ++zz) {
          const Pos p{xx, yy, zz};
          if (!world.isLoaded(p))
            continue;
          const BlockState state = world.getBlock(p);
          const Block &b = state.block();
          if (b.isIronBars() || b.isBed()) {
            if (world.random.nextFloat() < 0.3f) {
              ++amount;
            }
            ++specialBlocksCount;
          }
        }
      }
    }
  }
  return amount;
}

std::shared_ptr<Villager> ZombieVillager::finishConversion(World &world) {
  auto villager = std::make_shared<Villager>("minecraft:villager");
  snapToMob(*villager, position.x, position.y, position.z, yaw);
  villager->pitch = pitch;
  villager->oldPitch = oldPitch;
  villager->yBodyRot = yBodyRot;
  villager->yBodyRotO = yBodyRotO;
  villager->setBaby(isBaby());
  villager->setNoAi(isNoAi());
  villager->setLeftHanded(isLeftHanded());
  villager->persistenceRequired = persistenceRequired;
  if (customName().has_value()) {
    villager->setCustomName(customName());
    villager->setCustomNameVisible(isCustomNameVisible());
  }

  villager->setVillagerData(getVillagerData());
  villager->entityData().set(Villager::kDataVillagerDataFinalized, true);
  if (gossipsTag_.has_value()) {
    GossipContainer loadedGossips;
    loadedGossips.load(*gossipsTag_);
    villager->setGossips(loadedGossips);
  }
  if (offersTag_.has_value()) {
    villager->setOffers(MerchantOffers::load(*offersTag_));
  }
  villager->setVillagerXp(villagerXp_);
  villager->finalizeSpawn(world, SpawnGroupData{},
                          EntitySpawnReason::Conversion);
  villager->refreshBrain(world);

  if (conversionStarter_.has_value()) {
    if (world.observers().curedZombieVillagerObserver) {
      world.observers().curedZombieVillagerObserver(
          *conversionStarter_, "minecraft:zombie_villager",
          "minecraft:villager");
    }
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (sp != nullptr && sp->uuid == *conversionStarter_) {
        villager->onReputationEventFrom(
            ReputationEventType::ZombieVillagerCured, *sp);
        break;
      }
    }
  }

  villager->addEffect(MobEffectInstance{MobEffectId::Nausea, 200, 0}, this);
  world.addEntity(villager);
  static constexpr std::array preservedSlots{
      EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
      EquipmentSlot::Legs,     EquipmentSlot::Chest,   EquipmentSlot::Head,
      EquipmentSlot::Body,     EquipmentSlot::Saddle};
  for (const auto slot : preservedSlots) {
    const auto &stack = getItemBySlot(slot);
    if (stack.empty())
      continue;
    if (EnchantmentHelper::hasBindingCurse(stack)) {
      const ItemStack remaining = villager->addToInventory(stack);
      if (!remaining.empty())
        spawnAtLocation(world, remaining);
    } else if (dropChance(slot) > 1.0f) {
      spawnAtLocation(world, stack);
    }
    setItemSlot(slot, {});
  }
  discard();
  return villager;
}

void ZombieVillager::tick(World &world) {
  if (isAlive() && isConverting()) {
    const int amount = getConversionProgress(world);
    villagerConversionTime_ -= amount;
    if (villagerConversionTime_ <= 0) {
      finishConversion(world);
      return;
    }
  }
  Zombie::tick(world);
}

bool ZombieVillager::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::GOLDEN_APPLE) &&
      hasEffect(MobEffectId::Weakness) && !isConverting()) {
    if (!player.creative) {
      ItemStack updated = held;
      --updated.count;
      player.setItemSlot(EquipmentSlot::MainHand,
                         updated.count > 0 ? std::move(updated) : ItemStack{});
    }
    const int time =
        world.random.nextInt(kVillagerConversionWaitMax -
                             kVillagerConversionWaitMin + 1) +
        kVillagerConversionWaitMin;
    startConverting(world, player.uuid, time);
    return true;
  }
  return Zombie::interact(world, player);
}

EntityDimensions ZombieVillager::getDimensions(Pose pose) const {
  if (isBaby()) {
    const float scale =
        static_cast<float>(attributes_.getValue(AttributeId::Scale));
    return EntityDimensions{0.49f, 0.99f, 0.67f, false}.scale(scale);
  }
  return Zombie::getDimensions(pose);
}

void ZombieVillager::syncDataFields() {
  Zombie::syncDataFields();
  entityData_.set(kDataConvertingId, isConverting());
  entityData_.set(kDataVillagerData, getVillagerData());
}

SpawnGroupData ZombieVillager::finalizeSpawn(Random &random,
                                             float specialMultiplier,
                                             SpawnGroupData groupData,
                                             EntitySpawnReason reason) {
  if (!entityData_.get<bool>(kDataVillagerDataFinalized)) {
    VillagerDataValue data = getVillagerData();
    data.profession =
        random.nextInt(static_cast<int>(kVillagerProfessionCount));
    entityData_.set(kDataVillagerData, data);
  }
  return Zombie::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

SpawnGroupData ZombieVillager::finalizeSpawn(World &world,
                                             SpawnGroupData groupData,
                                             EntitySpawnReason reason) {
  if (!entityData_.get<bool>(kDataVillagerDataFinalized)) {
    VillagerDataValue data = getVillagerData();
    data.type = static_cast<int>(
        villagerTypeForBiome(world.getBiome(blockPosition())));
    data.profession =
        world.random.nextInt(static_cast<int>(kVillagerProfessionCount));
    entityData_.set(kDataVillagerData, data);
    entityData_.set(kDataVillagerDataFinalized, true);
  }
  return Zombie::finalizeSpawn(world, groupData, reason);
}

bool ZombieVillager::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "VillagerData" || name == "VillagerDataFinalized" ||
         name == "Offers" || name == "Gossips" || name == "ConversionTime" ||
         name == "ConversionPlayer" || name == "Xp" ||
         Zombie::isAllowedAdditionalSaveField(name);
}

void ZombieVillager::addAdditionalSaveData(nbt::Tag &compound) const {
  Zombie::addAdditionalSaveData(compound);
  const VillagerDataValue data = getVillagerData();
  nbt::Tag vdata = nbt::Tag::makeCompound();
  entity_nbt::addTag(
      vdata, "type",
      entity_nbt::strTag(std::string(
          villagerTypeName(static_cast<VillagerTypeId>(data.type)))));
  entity_nbt::addTag(
      vdata, "profession",
      entity_nbt::strTag(std::string(villagerProfessionName(
          static_cast<VillagerProfessionId>(data.profession)))));
  entity_nbt::addTag(vdata, "level", entity_nbt::intTag(3, data.level));
  entity_nbt::addTag(compound, "VillagerData", std::move(vdata));
  entity_nbt::addTag(
      compound, "VillagerDataFinalized",
      entity_nbt::intTag(1, entityData_.get<bool>(kDataVillagerDataFinalized)
                                ? 1
                                : 0));
  if (offersTag_.has_value()) {
    entity_nbt::addTag(compound, "Offers", *offersTag_);
  }
  if (gossipsTag_.has_value()) {
    entity_nbt::addTag(compound, "Gossips", *gossipsTag_);
  }
  entity_nbt::addTag(
      compound, "ConversionTime",
      entity_nbt::intTag(3, isConverting() ? villagerConversionTime_ : -1));
  if (conversionStarter_.has_value()) {
    entity_nbt::addTag(
        compound, "ConversionPlayer",
        entity_nbt::makeIntArray({(*conversionStarter_)[0],
                                  (*conversionStarter_)[1],
                                  (*conversionStarter_)[2],
                                  (*conversionStarter_)[3]}));
  }
  entity_nbt::addTag(compound, "Xp", entity_nbt::intTag(3, villagerXp_));
}

void ZombieVillager::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *vdata = entity_nbt::field(compound, "VillagerData");
      vdata && vdata->isCompound()) {
    VillagerDataValue parsed{static_cast<int>(VillagerTypeId::Plains),
                             static_cast<int>(VillagerProfessionId::None), 1};
    if (const nbt::Tag *typeTag = entity_nbt::field(*vdata, "type");
        typeTag && typeTag->isString()) {
      if (const auto t = villagerTypeFromName(typeTag->asStringView())) {
        parsed.type = static_cast<int>(*t);
      }
    }
    if (const nbt::Tag *profTag = entity_nbt::field(*vdata, "profession");
        profTag && profTag->isString()) {
      if (const auto p = villagerProfessionFromName(profTag->asStringView())) {
        parsed.profession = static_cast<int>(*p);
      }
    }
    if (const auto lvl = entity_nbt::integerField(*vdata, "level")) {
      parsed.level = static_cast<int>(*lvl);
    }
    entityData_.set(kDataVillagerDataFinalized, true);
    entityData_.set(kDataVillagerData, parsed);
  }
  if (const auto fin =
          entity_nbt::integerField(compound, "VillagerDataFinalized");
      fin && *fin != 0) {
    entityData_.set(kDataVillagerDataFinalized, true);
  }
  if (const nbt::Tag *offers = entity_nbt::field(compound, "Offers")) {
    offersTag_ = *offers;
  } else {
    offersTag_.reset();
  }
  if (const nbt::Tag *gossips = entity_nbt::field(compound, "Gossips")) {
    gossipsTag_ = *gossips;
  } else {
    gossipsTag_.reset();
  }
  const int convTime = static_cast<int>(
      entity_nbt::integerField(compound, "ConversionTime").value_or(-1));
  if (convTime != -1) {
    villagerConversionTime_ = convTime;
    entityData_.set(kDataConvertingId, true);
    if (const nbt::Tag *cp = entity_nbt::field(compound, "ConversionPlayer");
        cp && cp->isIntArray() && cp->asInts().size() == 4) {
      const auto &ints = cp->asInts();
      conversionStarter_ = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
    } else {
      conversionStarter_.reset();
    }
  } else {
    villagerConversionTime_ = -1;
    conversionStarter_.reset();
    entityData_.set(kDataConvertingId, false);
  }
  villagerXp_ = static_cast<int>(
      entity_nbt::integerField(compound, "Xp").value_or(0));

  Zombie::readAdditionalSaveData(compound);
}

} // namespace tuff
