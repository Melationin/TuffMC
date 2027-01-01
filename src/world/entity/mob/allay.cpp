#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "world/entity/block_clip.hpp"
#include "world/entity/ai/pathfinder/fly_node_evaluator.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace tuff {
namespace {

struct AllayListenerRegistry {
  std::mutex mutex;
  FlatHashMap<std::uintptr_t, std::weak_ptr<Allay>> bindings;
  std::uintptr_t nextToken = 1;
};

AllayListenerRegistry &allayListenerRegistry() {
  static AllayListenerRegistry registry;
  return registry;
}

std::uintptr_t registerAllayListenerToken(const std::shared_ptr<Allay> &self) {
  auto &reg = allayListenerRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  const std::uintptr_t token = reg.nextToken++;
  reg.bindings.emplace(token, self);
  return token;
}

void releaseAllayListenerToken(std::uintptr_t &token) {
  if (token == 0)
    return;
  auto &reg = allayListenerRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  reg.bindings.erase(token);
  token = 0;
}

std::shared_ptr<Allay> lockAllayListener(void *raw) {
  const std::uintptr_t token = reinterpret_cast<std::uintptr_t>(raw);
  if (token == 0)
    return nullptr;
  auto &reg = allayListenerRegistry();
  std::lock_guard<std::mutex> lock(reg.mutex);
  auto it = reg.bindings.find(token);
  if (it == reg.bindings.end())
    return nullptr;
  auto sp = it->second.lock();
  if (!sp || sp->isRemoved()) {
    reg.bindings.erase(it);
    return nullptr;
  }
  return sp;
}

bool itemTagged(const ItemStack &stack, std::string_view tag) {
  return !stack.empty() && stack.item() != nullptr && stack.item()->hasTag(tag);
}

class AllayFlyingPathNavigation final : public PathNavigation {
public:
  explicit AllayFlyingPathNavigation(Mob &mob) : PathNavigation(mob) {
    ensurePathFinder();
    setCanOpenDoors(false);
    setCanFloat(true);
    setRequiredPathLength(48.0f);
  }

  bool canNavigateGround() const noexcept override { return false; }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override {
    auto evaluator = std::make_unique<FlyNodeEvaluator>();
    nodeEvaluator_ = evaluator.get();
    return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
  }

  bool canUpdatePath() const override {
    return (canFloat() && (mob_.isInWater() || mob_.isInLava())) ||
           !mob_.isPassenger();
  }
  double getGroundY(World &, const Vec3 &target) const override {
    return target.y;
  }
  Vec3 getTempMobPos(World &) const override { return mob_.position; }
  bool canMoveDirectly(const Vec3 &from, const Vec3 &to) const override {
    auto *world = mob_.lastWorldPtr();
    return world && clearFlightSegment(
                        *world, from,
                        {to.x, to.y + mob_.dimensions().height * 0.5, to.z});
  }
};

void consumeHeldOne(ServerPlayer &player, const ItemStack &held) {
  if (player.creative)
    return;
  ItemStack updated = held;
  --updated.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     updated.count > 0 ? std::move(updated) : ItemStack{});
}

class AllayItemSensor final : public Sensor {
public:
  explicit AllayItemSensor(int scanRate = 10) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::NearestVisibleWantedItem};
  }

  void doTick(World &world, LivingEntity &body) override {
    auto *allay = dynamic_cast<Allay *>(&body);
    if (!allay || !brain_)
      return;
    if (!allay->hasItemInHand()) {
      brain_->eraseMemory(MemoryModuleType::NearestVisibleWantedItem);
      return;
    }
    const Aabb box = allay->boundingBox().inflate(32.0, 16.0, 32.0);
    std::shared_ptr<ItemEntity> best;
    double bestDistSq = 32.0 * 32.0;
    for (Entity *e : world.entitiesIn(box)) {
      auto *ie = dynamic_cast<ItemEntity *>(e);
      if (!ie || ie->isRemoved() || ie->item.empty())
        continue;
      if (!allay->wantsToPickUp(world, ie->item))
        continue;
      const double dSq = allay->distanceToSqr(*ie);
      if (dSq < bestDistSq && allay->hasLineOfSight(world, *ie)) {
        if (auto sp = std::dynamic_pointer_cast<ItemEntity>(
                ie->weak_from_this().lock())) {
          bestDistSq = dSq;
          best = std::move(sp);
        }
      }
    }
    if (best) {
      brain_->setMemory(MemoryModuleType::NearestVisibleWantedItem,
                        std::weak_ptr<Entity>(best));
    } else {
      brain_->eraseMemory(MemoryModuleType::NearestVisibleWantedItem);
    }
  }
};

class AllayGoToWantedItemBehavior final : public Behavior {
public:
  AllayGoToWantedItemBehavior()
      : Behavior(
            {{MemoryModuleType::NearestVisibleWantedItem,
              MemoryStatus::ValuePresent},
             {MemoryModuleType::ItemPickupCooldownTicks,
              MemoryStatus::ValueAbsent}},
            20, 40) {}

protected:
  bool checkExtraStartConditions(World &, LivingEntity &body) override {
    auto *allay = dynamic_cast<Allay *>(&body);
    return allay && allay->canPickUpLootNow();
  }
  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *allay = dynamic_cast<Allay *>(&body);
    return allay && allay->canPickUpLootNow() && brain_ &&
           brain_->hasMemoryValue(MemoryModuleType::NearestVisibleWantedItem);
  }
  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *allay = dynamic_cast<Allay *>(&body);
    if (!allay || !brain_)
      return;
    const auto wp = brain_->getMemoryAs<std::weak_ptr<Entity>>(
        MemoryModuleType::NearestVisibleWantedItem);
    if (!wp.has_value())
      return;
    auto target = wp->lock();
    if (!target || target->isRemoved()) {
      brain_->eraseMemory(MemoryModuleType::NearestVisibleWantedItem);
      return;
    }
    allay->lookControl().setLookAt(*target, 30.0f, 30.0f);
    allay->navigation().moveTo(world, target->position.x, target->position.y,
                               target->position.z, 0, 1.75);
  }
};

} // namespace

// ===========================================================================
// Allay
// ===========================================================================

Allay::Allay(std::string_view typeId) : PathfinderMob(typeId) {
  attributes_.ensure(AttributeId::FlyingSpeed);
  attributes_.setBaseValue(AttributeId::FlyingSpeed, 0.1);
  entityData_.define(kDataDancingId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataCanDuplicateId, EntityDataSerializer::Boolean, true);
  initBrain();
}

class Allay::GiveItemsBehavior final : public Behavior {
public:
  GiveItemsBehavior()
      : Behavior({{MemoryModuleType::LookTarget, MemoryStatus::Registered},
                  {MemoryModuleType::WalkTarget, MemoryStatus::Registered},
                  {MemoryModuleType::ItemPickupCooldownTicks,
                   MemoryStatus::Registered}},
                 20) {}

protected:
  bool checkExtraStartConditions(World &world, LivingEntity &body) override {
    auto &allay = static_cast<Allay &>(body);
    Pos block{};
    return !allay.inventorySlot_.empty() &&
           allay.getItemDepositPosition(world, block).has_value();
  }

  bool canStillUse(World &world, LivingEntity &body, std::int64_t) override {
    return checkExtraStartConditions(world, body);
  }

  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto &allay = static_cast<Allay &>(body);
    Pos block{};
    if (const auto deposit = allay.getItemDepositPosition(world, block))
      allay.deliverItem(world, *deposit);
  }
};

void Allay::initBrain() {
  brain_.registerMemory(MemoryModuleType::LikedPlayer);
  brain_.registerMemory(MemoryModuleType::LikedNoteblockPosition);
  brain_.registerMemory(MemoryModuleType::LikedNoteblockCooldownTicks);
  brain_.registerMemory(MemoryModuleType::ItemPickupCooldownTicks);
  brain_.registerMemory(MemoryModuleType::NearestVisibleWantedItem);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);

  brain_.addSensor(std::make_unique<AllayItemSensor>(10));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(0, std::make_unique<AllayGoToWantedItemBehavior>());
  idle.emplace_back(0, std::make_unique<GiveItemsBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

std::unique_ptr<PathNavigation> Allay::createNavigation() {
  return std::make_unique<AllayFlyingPathNavigation>(*this);
}

std::unique_ptr<MoveControl> Allay::createMoveControl() {
  return std::make_unique<FlyingMoveControl>(*this, 20, true);
}

bool Allay::isDancing() const { return entityData_.get<bool>(kDataDancingId); }

void Allay::setDancing(bool dancing) {
  if (!dancing || !isPanicking())
    entityData_.set(kDataDancingId, dancing);
}

bool Allay::canDuplicate() const {
  return entityData_.get<bool>(kDataCanDuplicateId);
}

void Allay::setDuplicationCooldown(std::int64_t ticks) {
  duplicationCooldown_ = std::max<std::int64_t>(0, ticks);
  entityData_.set(kDataCanDuplicateId, duplicationCooldown_ == 0);
}

bool Allay::canPickUpLootNow() const {
  return !brain_.hasMemoryValue(MemoryModuleType::ItemPickupCooldownTicks) &&
         hasItemInHand();
}

bool Allay::allayConsidersItemEqual(const ItemStack &a,
                                    const ItemStack &b) const {
  if (a.empty() || b.empty())
    return false;
  if (!a.isSameItem(b))
    return false;
  // Allay.hasNonMatchingPotion compares the effective component, not the
  // patch. In 26.1 every item prototype with POTION_CONTENTS defaults to EMPTY.
  const auto potion = [](const ItemStack &stack) {
    return stack.components
               ? stack.components->query<ComponentId::PotionContents>()
               : ComponentPatchQuery<PotionContentsData>{};
  };
  const auto left = potion(a);
  const auto right = potion(b);
  if (left.state == right.state && left.value == right.value)
    return true;
  if (!left.value || !right.value) {
    constexpr auto key = "minecraft:potion_contents";
    if (itemHasComponent(a, key) != itemHasComponent(b, key))
      return false;
    return (!left.value || left.value->empty()) &&
           (!right.value || right.value->empty());
  }

  const auto &x = *left.value;
  const auto &y = *right.value;
  // MobEffectInstance.equals (26.1) excludes the hidden effect chain.
  return x.potionId == y.potionId && x.customColor == y.customColor &&
         x.customName == y.customName &&
         std::equal(x.customEffects.begin(), x.customEffects.end(),
                    y.customEffects.begin(), y.customEffects.end(),
                    [](const MobEffectInstance &l, const MobEffectInstance &r) {
                      return l.effect == r.effect && l.duration == r.duration &&
                             l.amplifier == r.amplifier && l.ambient == r.ambient &&
                             l.visible == r.visible && l.showIcon == r.showIcon;
                    });
}

bool Allay::wantsToPickUp(World &world, const ItemStack &stack) const {
  const ItemStack &inHand = getItemBySlot(EquipmentSlot::MainHand);
  if (inHand.empty() || stack.empty() || !world.rules.mobGriefing)
    return false;
  if (!allayConsidersItemEqual(inHand, stack))
    return false;
  if (inventorySlot_.empty())
    return true;
  return inventorySlot_.isSameItemSameComponents(stack) &&
         inventorySlot_.count < inventorySlot_.maxStackSize();
}

bool Allay::isLikedPlayer(const Entity *other) const {
  const auto *sp = dynamic_cast<const ServerPlayer *>(other);
  if (!sp)
    return false;
  const auto liked = brain_.getMemoryAs<std::array<std::int32_t, 4>>(
      MemoryModuleType::LikedPlayer);
  return liked.has_value() && *liked == sp->uuid;
}

bool Allay::shouldStopDancing(const World &world) const {
  if (!jukeboxPos_.has_value())
    return true;
  const Vec3 c{jukeboxPos_->x + 0.5, jukeboxPos_->y + 0.5,
               jukeboxPos_->z + 0.5};
  constexpr double kJukeboxRadius = 64.0;
  if ((c - position).lengthSqr() > kJukeboxRadius * kJukeboxRadius)
    return true;
  return !world.getBlock(*jukeboxPos_).is(Blocks::JUKEBOX);
}

void Allay::setJukeboxPlaying(Pos jukebox, bool isPlaying) {
  if (isPlaying) {
    if (!isDancing()) {
      jukeboxPos_ = jukebox;
      setDancing(true);
    }
  } else if (!jukeboxPos_.has_value() || *jukeboxPos_ == jukebox) {
    jukeboxPos_.reset();
    setDancing(false);
  }
}

void Allay::hearNoteblock(World &world, Pos pos) {
  const auto cur = validLikedNoteblock(world);
  if (!cur.has_value() || *cur == pos) {
    brain_.setMemory(MemoryModuleType::LikedNoteblockPosition, pos);
    brain_.setMemoryWithExpiry(MemoryModuleType::LikedNoteblockCooldownTicks,
                               kNoteblockStayDurationTicks,
                               kNoteblockStayDurationTicks);
  }
}

std::optional<Pos> Allay::validLikedNoteblock(World &world) {
  const auto nb =
      brain_.getMemoryAs<Pos>(MemoryModuleType::LikedNoteblockPosition);
  if (!nb)
    return std::nullopt;
  const Vec3 center{nb->x + 0.5, nb->y + 0.5, nb->z + 0.5};
  if (brain_.hasMemoryValue(MemoryModuleType::LikedNoteblockCooldownTicks) &&
      world.isLoaded(*nb) && world.getBlock(*nb).is(Blocks::NOTE_BLOCK) &&
      (center - position).lengthSqr() <=
          kMaxNoteblockDistance * kMaxNoteblockDistance) {
    return nb;
  }
  brain_.eraseMemory(MemoryModuleType::LikedNoteblockPosition);
  brain_.eraseMemory(MemoryModuleType::LikedNoteblockCooldownTicks);
  return std::nullopt;
}

std::optional<Vec3> Allay::getItemDepositPosition(World &world,
                                                  Pos &outTargetBlock) {
  if (const auto nb = validLikedNoteblock(world)) {
    outTargetBlock = nb->relative(Direction::Up);
    return Vec3{outTargetBlock.x + 0.5, outTargetBlock.y + 0.5,
                outTargetBlock.z + 0.5};
  }
  const auto likedUuid = brain_.getMemoryAs<std::array<std::int32_t, 4>>(
      MemoryModuleType::LikedPlayer);
  if (likedUuid.has_value()) {
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (sp && !sp->isRemoved() && !sp->spectator && sp->uuid == *likedUuid &&
          distanceToSqr(*sp) <= 64.0 * 64.0) {
        outTargetBlock = sp->blockPosition();
        return sp->eyePosition();
      }
    }
  }
  return std::nullopt;
}

void Allay::duplicateAllay(World &world) {
  auto copy = std::make_shared<Allay>();
  copy->setPos(position.x, position.y, position.z);
  copy->oldPosition = position;
  copy->setPersistenceRequired();
  copy->resetDuplicationCooldown();
  resetDuplicationCooldown();
  world.addEntity(std::move(copy));
}

bool Allay::hurtServer(World &world, const DamageSource &source, float damage) {
  if (isLikedPlayer(source.causingEntity))
    return false;
  return PathfinderMob::hurtServer(world, source, damage);
}

bool Allay::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  const ItemStack &inHand = getItemBySlot(EquipmentSlot::MainHand);
  if (isDancing() && itemTagged(held, "minecraft:duplicates_allays") &&
      canDuplicate()) {
    duplicateAllay(world);
    world.broadcastEntityEvent(*this, EntityEvent::InLoveHearts);
    world.playEntitySound("minecraft:block.amethyst_block.chime",
                          SoundSource::Neutral, *this, 2.0f, 1.0f);
    consumeHeldOne(player, held);
    return true;
  }
  if (inHand.empty() && !held.empty()) {
    ItemStack single = held;
    single.count = 1;
    setItemSlot(EquipmentSlot::MainHand, std::move(single));
    consumeHeldOne(player, held);
    world.playEntitySound("minecraft:entity.allay.item_given",
                          SoundSource::Neutral, *this, 2.0f, 1.0f);
    brain_.setMemory(MemoryModuleType::LikedPlayer, player.uuid);
    return true;
  }
  if (!inHand.empty() && held.empty()) {
    ItemStack taken = inHand;
    setItemSlot(EquipmentSlot::MainHand, ItemStack{});
    world.playEntitySound("minecraft:entity.allay.item_taken",
                          SoundSource::Neutral, *this, 2.0f, 1.0f);
    if (!inventorySlot_.empty()) {
      auto dropped =
          std::make_shared<ItemEntity>(world, position, inventorySlot_);
      dropped->pickupDelay = 10;
      world.addEntity(std::move(dropped));
      inventorySlot_ = ItemStack{};
    }
    brain_.eraseMemory(MemoryModuleType::LikedPlayer);
    player.setItemSlot(EquipmentSlot::MainHand, std::move(taken));
    return true;
  }
  return PathfinderMob::interact(world, player);
}

void Allay::die(World &world, const DamageSource &source) {
  if (!inventorySlot_.empty()) {
    auto dropped =
        std::make_shared<ItemEntity>(world, position, inventorySlot_);
    dropped->pickupDelay = 10;
    world.addEntity(std::move(dropped));
    inventorySlot_ = ItemStack{};
  }
  const ItemStack inHand = getItemBySlot(EquipmentSlot::MainHand);
  if (!inHand.empty()) {
    auto dropped = std::make_shared<ItemEntity>(world, position, inHand);
    dropped->pickupDelay = 10;
    world.addEntity(std::move(dropped));
    setItemSlot(EquipmentSlot::MainHand, ItemStack{});
  }
  PathfinderMob::die(world, source);
}

void Allay::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (isAlive() && tickCount % 10 == 0)
    heal(1.0f);
  if (isDancing() && shouldStopDancing(world) && tickCount % 20 == 0) {
    setDancing(false);
    jukeboxPos_.reset();
  }
  if (duplicationCooldown_ > 0)
    setDuplicationCooldown(duplicationCooldown_ - 1);

  if (isAlive() && isEffectiveAi() && canPickUpLootNow()) {
    const Aabb pickupBox = boundingBox().inflate(1.0);
    for (Entity *e : world.entitiesIn(pickupBox)) {
      auto *ie = dynamic_cast<ItemEntity *>(e);
      if (!ie || ie->isRemoved() || ie->item.empty() || ie->pickupDelay > 0)
        continue;
      if (!wantsToPickUp(world, ie->item))
        continue;
#ifdef TUFF_PLUGIN_LOADER
      plugin::Action pickup(world, this, TP_PICKUP);
      if (pickup) {
        pickup.pos = ie->blockPosition();
        pickup.text = ie->item.id();
        pickup.data = typeName();
        pickup.value = ie->item.count;
        if (!pickup.allow())
          continue;
      }
#endif
      if (inventorySlot_.empty()) {
        ie->notifyPickup(world, *this);
        inventorySlot_ = ie->item;
        ie->discard();
      } else {
        const int space =
            inventorySlot_.maxStackSize() - inventorySlot_.count;
        const int take = std::min(space, ie->item.count);
        if (take > 0) {
          ie->notifyPickup(world, *this);
          inventorySlot_.count += take;
          ie->item.count -= take;
          if (ie->item.count <= 0)
            ie->discard();
          else
            ie->syncDataFields();
        }
      }
#ifdef TUFF_PLUGIN_LOADER
      if (pickup) {
        pickup.flags = ie->isRemoved() ? 0u : static_cast<uint32_t>(ie->item.count);
        pickup.value -= pickup.flags;
        pickup.finish(pickup.value > 0);
      }
#endif
      if (!inventorySlot_.empty())
        break;
    }
  }
}

VibrationUserCallbacks Allay::makeVibrationUser() {
  VibrationUserCallbacks user;
  user.radius = kVibrationListenerRange;
  user.pos = blockPosition();
  user.positionFn = [](const World &, void *raw) -> std::optional<Vec3> {
    return static_cast<const Allay *>(raw)->eyePosition();
  };
  user.listenableTag = GameEventTag::AllayCanListen;
  user.canReceiveVibration = [](World &world, Pos pos, GameEventId,
                                const GameEventContext &, void *raw) -> bool {
    auto *self = static_cast<Allay *>(raw);
    if (self->isNoAi() || self->isRemoved())
      return false;
    const auto likedNb = self->validLikedNoteblock(world);
    return !likedNb || *likedNb == pos;
  };
  user.onReceiveVibration = [](World &w, Pos pos, GameEventId event,
                               Entity *, Entity *, float, void *raw) {
    if (event == GameEventId::NoteBlockPlay) {
      static_cast<Allay *>(raw)->hearNoteblock(w, pos);
    }
  };
  user.userData = this;
  return user;
}

void Allay::refreshListeners(World &world) {
  const auto selfSp =
      std::dynamic_pointer_cast<Allay>(weak_from_this().lock());
  if (!selfSp)
    return;
  const Pos bp = blockPosition();
  const int sx = bp.x >> 4;
  const int sy = bp.y >> 4;
  const int sz = bp.z >> 4;
  auto &dispatcher = world.gameEventDispatcher();
  if (!vibrationListenerHandle_ || vibrationListenerHandle_.sectionX != sx ||
      vibrationListenerHandle_.sectionY != sy ||
      vibrationListenerHandle_.sectionZ != sz) {
    if (vibrationListenerHandle_) {
      dispatcher.unregisterListener(vibrationListenerHandle_);
      vibrationListenerHandle_ = {};
    }
    releaseAllayListenerToken(vibrationListenerToken_);
    vibrationListenerToken_ = registerAllayListenerToken(selfSp);
    GameEventListener listener;
    listener.blockPos = bp;
    listener.positionFn = [](const World &, void *raw) -> std::optional<Vec3> {
      auto self = lockAllayListener(raw);
      if (!self)
        return std::nullopt;
      return self->eyePosition();
    };
    listener.radius = kVibrationListenerRange;
    listener.deliveryMode = GameEventDeliveryMode::Unspecified;
    listener.handleEvent = [](World &w, GameEventId event,
                              const GameEventContext &ctx, Vec3 sourcePos,
                              void *raw) -> bool {
      auto self = lockAllayListener(raw);
      if (!self)
        return false;
      return handleVibrationGameEvent(w, self->vibrationData_,
                                      self->makeVibrationUser(), event,
                                      sourcePos, ctx);
    };
    listener.userData = reinterpret_cast<void *>(vibrationListenerToken_);
    vibrationListenerHandle_ = dispatcher.registerListener(bp, listener);
  }
  if (!jukeboxListenerHandle_ || jukeboxListenerHandle_.sectionX != sx ||
      jukeboxListenerHandle_.sectionY != sy ||
      jukeboxListenerHandle_.sectionZ != sz) {
    if (jukeboxListenerHandle_) {
      dispatcher.unregisterListener(jukeboxListenerHandle_);
      jukeboxListenerHandle_ = {};
    }
    releaseAllayListenerToken(jukeboxListenerToken_);
    jukeboxListenerToken_ = registerAllayListenerToken(selfSp);
    GameEventListener jukebox;
    jukebox.blockPos = bp;
    jukebox.positionFn = [](const World &, void *raw) -> std::optional<Vec3> {
      auto self = lockAllayListener(raw);
      if (!self)
        return std::nullopt;
      return self->eyePosition();
    };
    jukebox.radius = 16;
    jukebox.deliveryMode = GameEventDeliveryMode::Unspecified;
    jukebox.handleEvent = [](World &, GameEventId event,
                             const GameEventContext &, Vec3 sourcePos,
                             void *raw) -> bool {
      auto self = lockAllayListener(raw);
      if (!self)
        return false;
      const Pos p{static_cast<int>(std::floor(sourcePos.x)),
                  static_cast<int>(std::floor(sourcePos.y)),
                  static_cast<int>(std::floor(sourcePos.z))};
      if (event == GameEventId::JukeboxPlay) {
        self->setJukeboxPlaying(p, true);
        return true;
      }
      if (event == GameEventId::JukeboxStopPlay) {
        self->setJukeboxPlaying(p, false);
        return true;
      }
      return false;
    };
    jukebox.userData = reinterpret_cast<void *>(jukeboxListenerToken_);
    jukeboxListenerHandle_ = dispatcher.registerListener(bp, jukebox);
  }
}

Allay::~Allay() {
  releaseAllayListenerToken(vibrationListenerToken_);
  releaseAllayListenerToken(jukeboxListenerToken_);
}

void Allay::onAddedToWorld(World &world) {
  PathfinderMob::onAddedToWorld(world);
  refreshListeners(world);
}

void Allay::onSectionChanged(World &world) { refreshListeners(world); }

void Allay::onRemovedFromWorld(World &world) {
  auto &dispatcher = world.gameEventDispatcher();
  if (vibrationListenerHandle_) {
    dispatcher.unregisterListener(vibrationListenerHandle_);
    vibrationListenerHandle_ = {};
  }
  releaseAllayListenerToken(vibrationListenerToken_);
  if (jukeboxListenerHandle_) {
    dispatcher.unregisterListener(jukeboxListenerHandle_);
    jukeboxListenerHandle_ = {};
  }
  releaseAllayListenerToken(jukeboxListenerToken_);
  PathfinderMob::onRemovedFromWorld(world);
}

void Allay::tick(World &world) {
  refreshListeners(world);
  tickVibrationSystem(world, vibrationData_, makeVibrationUser());
  if (isPanicking())
    setDancing(false);
  PathfinderMob::tick(world);
}

void Allay::customServerAiStep(World &world) {
  // CountDownCooldownTicks starts only if memory existed before this tick.
  // It runs after GoAndGiveItemsToTarget and clears zero on the next tick.
  constexpr auto cooldown = MemoryModuleType::ItemPickupCooldownTicks;
  const bool counting = brain_.hasMemoryValue(cooldown);
  brain_.tick(world, *this);
  if (counting) {
    const int ticks = brain_.getMemoryAs<int>(cooldown).value_or(0);
    if (ticks > 0)
      brain_.setMemory(cooldown, ticks - 1);
    else
      brain_.eraseMemory(cooldown);
  }
  static constexpr std::array<Activity, 1> kActivities{Activity::Idle};
  brain_.setActiveActivityToFirstValid(kActivities);
  (void)validLikedNoteblock(world);
  // StayCloseToTarget yields to wanted items and to active delivery.
  if (inventorySlot_.empty() &&
      !brain_.hasMemoryValue(MemoryModuleType::NearestVisibleWantedItem)) {
    Pos block{};
    const auto deposit = getItemDepositPosition(world, block);
    const auto here = blockPosition();
    const int distance = std::abs(block.x - here.x) +
                         std::abs(block.y - here.y) +
                         std::abs(block.z - here.z);
    if (deposit &&
        (followingDeposit_ ||
         (*deposit - position).lengthSqr() >= 16.0 * 16.0) &&
        distance > 4) {
      lookControl().setLookAt(deposit->x, deposit->y, deposit->z, 30, 30);
      // MoveToTargetSink uses accuracy zero and stops by Manhattan distance.
      if (navigation().isDone() || navigation().getTargetPos() != block)
        navigation().moveTo(world, block.x, block.y, block.z, 0, 2.25);
      followingDeposit_ = true;
    } else if (followingDeposit_) {
      navigation().stop();
      followingDeposit_ = false;
    }
  } else {
    followingDeposit_ = false;
  }
  PathfinderMob::customServerAiStep(world);
}

void Allay::deliverItem(World &world, const Vec3 &deposit) {
  if ((deposit - eyePosition()).lengthSqr() < 9.0) {
    ItemStack single = inventorySlot_;
    single.count = 1;
    if (--inventorySlot_.count == 0)
      inventorySlot_ = {};
    const Vec3 hand = eyePosition() - Vec3{0.0, 0.2f, 0.0};
    auto thrown = std::make_shared<ItemEntity>(world, hand, single);
    thrown->setThrower(this);
    thrown->pickupDelay = 10;
    const auto dir = (deposit + Vec3{0.0, 1.0, 0.0} - position).normalize();
    thrown->setDeltaMovement({dir.x * 0.2f, dir.y * 0.3f, dir.z * 0.2f});
    world.addEntity(std::move(thrown));
    if (world.gameTime() % 7 == 0 && world.random.nextDouble() < 0.9) {
      static constexpr float pitches[] = {
          0.5625f, 0.625f, 0.75f, 0.9375f, 1.0f, 1.0f, 1.125f, 1.25f,
          1.5f, 1.875f, 2.0f, 2.25f, 2.5f, 3.0f, 3.75f, 4.0f};
      world.playEntitySound("minecraft:entity.allay.item_thrown",
                            SoundSource::Neutral, *this, 1.0f,
                            pitches[world.random.nextInt(16)]);
    }
    brain_.setMemory(MemoryModuleType::ItemPickupCooldownTicks, 60);
  } else {
    lookControl().setLookAt(deposit.x, deposit.y, deposit.z, 30.0f,
                            30.0f);
    navigation().moveTo(world, deposit.x, deposit.y, deposit.z, 0, 2.25);
  }
}

void Allay::travel(World &world, Vec3 input) {
  // LivingEntity.travelFlying samples the medium and speed before moving.
  const bool water = isInWater();
  const bool lava = !water && isInLava();
  moveRelative(water || lava ? 0.02f : speed(), input);
  move(world, MoverType::Self, deltaMovement);
  deltaMovement = deltaMovement * (water ? 0.8f : lava ? 0.5 : 0.91f);
}

void Allay::syncDataFields() { PathfinderMob::syncDataFields(); }

void Allay::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  if (!inventorySlot_.empty()) {
    nbt::Tag list = nbt::Tag::makeList(10);
    list.asList().push_back(entity_nbt::encodeItemStackTag(inventorySlot_));
    entity_nbt::addTag(compound, "Inventory", std::move(list));
  }
  entity_nbt::addTag(compound, "listener", codec::encodeNbt(vibrationData_));
  entity_nbt::addTag(compound, "DuplicationCooldown",
                     entity_nbt::intTag(4, duplicationCooldown_));
}

void Allay::readAdditionalSaveData(const nbt::Tag &compound) {
  PathfinderMob::readAdditionalSaveData(compound);
  inventorySlot_ = ItemStack{};
  if (const nbt::Tag *inv = entity_nbt::field(compound, "Inventory");
      inv && inv->isList() && !inv->asList().empty()) {
    ItemStack stack;
    if (entity_nbt::decodeItemStackTag(inv->asList().front(), stack))
      inventorySlot_ = std::move(stack);
  }
  if (const nbt::Tag *listenerTag = entity_nbt::field(compound, "listener")) {
    if (auto decoded = codec::decodeNbt<VibrationData>(*listenerTag);
        decoded.hasValue()) {
      vibrationData_ = std::move(decoded.value());
    }
  }
  if (auto cd = entity_nbt::integerField(compound, "DuplicationCooldown")) {
    setDuplicationCooldown(*cd);
  }
}

bool Allay::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Inventory" || name == "listener" ||
         name == "DuplicationCooldown" ||
         PathfinderMob::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
