#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/entity/player_game_mode.hpp"
#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/mining.hpp"
#include "mods/plugin_loader/bridge/interaction.hpp"
#endif
#include "tuff/world/entity/player_menu.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"
#include <set>
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/vehicles.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include <charconv>
#include <limits>
#include <utility>

namespace tuff {
namespace {

std::string normalizeAdventureId(std::string_view raw) {
  if (raw.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(raw);
  return std::string(raw);
}

std::optional<std::string> adventurePropValueString(const nbt::Tag &tag,
                                                    const Property &prop) {
  if (tag.isString())
    return std::string(tag.asStringView());
  if (tag.isByte() && prop.values().size() == 2 &&
      (prop.values()[0] == "true" || prop.values()[0] == "false")) {
    return tag.asNumber() != 0 ? "true" : "false";
  }
  if (tag.isInteger())
    return std::to_string(tag.asNumber());
  return std::nullopt;
}

int compareAdventurePropValue(std::string_view actual, std::string_view bound,
                              const Property &prop, bool &validBound) {
  std::uint32_t boundIdx = 0;
  std::uint32_t actualIdx = 0;
  if (!prop.indexOf(bound, boundIdx) || !prop.indexOf(actual, actualIdx)) {
    validBound = false;
    return 0;
  }
  validBound = true;
  if ((actual == "true" || actual == "false") &&
      (bound == "true" || bound == "false")) {
    return (actual == "true" ? 1 : 0) - (bound == "true" ? 1 : 0);
  }
  long long aNum = 0;
  long long bNum = 0;
  const auto aRes =
      std::from_chars(actual.data(), actual.data() + actual.size(), aNum);
  const auto bRes =
      std::from_chars(bound.data(), bound.data() + bound.size(), bNum);
  if (aRes.ec == std::errc{} && aRes.ptr == actual.data() + actual.size() &&
      bRes.ec == std::errc{} && bRes.ptr == bound.data() + bound.size()) {
    return aNum < bNum ? -1 : (aNum > bNum ? 1 : 0);
  }
  return actualIdx < boundIdx ? -1 : (actualIdx > boundIdx ? 1 : 0);
}

bool matchAdventureBlockEntry(const World &world, const BlockState &state,
                              std::string_view entry) {
  if (entry.empty())
    return false;
  if (entry.front() == '#') {
    return world.hasBlockTag(state, normalizeAdventureId(entry.substr(1)))
        .value_or(false);
  }
  return state.block().name() == normalizeAdventureId(entry);
}

bool matchAdventureBlockPredicate(const World &world, Pos pos,
                                  const BlockState &state,
                                  const nbt::Tag &predTag) {
  if (!predTag.isCompound())
    return false;
  const nbt::Compound &pred = predTag.asCompound();

  if (const nbt::Tag *blocksTag = pred.get("blocks")) {
    if (blocksTag->isString()) {
      if (!matchAdventureBlockEntry(world, state, blocksTag->asStringView()))
        return false;
    } else if (blocksTag->isList()) {
      bool any = false;
      for (const nbt::Tag &el : blocksTag->asList()) {
        if (el.isString() &&
            matchAdventureBlockEntry(world, state, el.asStringView())) {
          any = true;
          break;
        }
      }
      if (!any)
        return false;
    } else {
      return false;
    }
  }

  if (const nbt::Tag *stateTag = pred.get("state")) {
    if (!stateTag->isCompound())
      return false;
    const StateDefinition &def = state.block().stateDefinition();
    for (const auto &[propName, matcherTag] : stateTag->asCompound()) {
      const Property *prop = def.find(propName);
      if (!prop)
        return false;
      const std::string_view actual = state.getView(propName);
      if (actual.empty())
        return false;
      if (matcherTag.isCompound()) {
        const nbt::Compound &range = matcherTag.asCompound();
        if (const nbt::Tag *minTag = range.get("min")) {
          const auto minStr = adventurePropValueString(*minTag, *prop);
          bool validBound = false;
          if (!minStr ||
              compareAdventurePropValue(actual, *minStr, *prop, validBound) < 0 ||
              !validBound) {
            return false;
          }
        }
        if (const nbt::Tag *maxTag = range.get("max")) {
          const auto maxStr = adventurePropValueString(*maxTag, *prop);
          bool validBound = false;
          if (!maxStr ||
              compareAdventurePropValue(actual, *maxStr, *prop, validBound) > 0 ||
              !validBound) {
            return false;
          }
        }
      } else {
        const auto expected = adventurePropValueString(matcherTag, *prop);
        std::uint32_t expectedIdx = 0;
        if (!expected || !prop->indexOf(*expected, expectedIdx) ||
            actual != *expected) {
          return false;
        }
      }
    }
  }

  if (const nbt::Tag *nbtTag = pred.get("nbt")) {
    const auto be = world.getBlockEntity(pos);
    if (!be)
      return false;
    std::optional<nbt::Tag> parsed;
    const nbt::Tag *expected = nbtTag;
    if (nbtTag->isString()) {
      command::StringReader reader(nbtTag->asStringView());
      parsed = command::parseSnbtCompound(reader);
      if (!parsed)
        return false;
      reader.skipWhitespace();
      if (reader.canRead())
        return false;
      expected = &*parsed;
    }
    if (!expected->isCompound())
      return false;
    const nbt::Tag actual = saveBlockEntityWithId(*be);
    if (!command::compareNbt(*expected, actual, true))
      return false;
  }

  return true;
}

} // namespace

bool adventurePredicateAllows(const World &world, Pos pos,
                              const ItemStack &stack,
                              std::string_view componentKey) {
  if (stack.empty() || !stack.components)
    return false;
  const nbt::Tag *rootPtr = stack.components->getExtra(componentKey);
  if (!rootPtr)
    return false;

  const BlockState state = world.getBlock(pos);
  const nbt::Tag &root = *rootPtr;
  if (root.isList()) {
    for (const nbt::Tag &el : root.asList()) {
      if (matchAdventureBlockPredicate(world, pos, state, el))
        return true;
    }
    return false;
  }
  if (root.isCompound()) {
    if (const nbt::Tag *preds = root.get("predicates");
        preds && preds->isList()) {
      for (const nbt::Tag &el : preds->asList()) {
        if (matchAdventureBlockPredicate(world, pos, state, el))
          return true;
      }
      return false;
    }
    return matchAdventureBlockPredicate(world, pos, state, root);
  }
  return false;
}

namespace {

bool stackHasEnchantmentTag(const ItemStack &stack, std::string_view tag) {
  const auto *ench = stack.components
                         ? stack.components->get<ComponentId::Enchantments>()
                         : nullptr;
  if (!ench)
    return false;
  for (const auto &[id, level] : *ench) {
    if (level <= 0)
      continue;
    if (const auto *spec = findEnchantmentSpec(id);
        spec && enchantmentInTag(*spec, tag)) {
      return true;
    }
  }
  return false;
}

void dropCreativeShulkerBox(World &world, Pos pos, const BlockState &state,
                            ShulkerBoxBlockEntity &box) {
  box.unpackLootTable(world);
  const bool hasItems = std::any_of(box.items.begin(), box.items.end(),
                                    [](const ItemStack &item) { return !item.empty(); });
  if (!hasItems)
    return;
  const auto *extra = box.extraNbt.get();
  const nbt::Tag *components = extra ? extra->get("components") : nullptr;
  const nbt::Tag *name = extra ? extra->get("CustomName") : nullptr;
  ItemStack item = itemStack(state.block().name());
  if (item.empty())
    return;

  nbt::Tag patch = components && components->isCompound()
                       ? *components : nbt::Tag::makeCompound();
  patch.erase("minecraft:container_loot");
  patch.erase("minecraft:container");
  patch.erase("!minecraft:container");
  if (name)
    patch.put("minecraft:custom_name", *name);
  if (box.lockKey)
    patch.put("minecraft:lock", *box.lockKey);
  nbt::Tag encoded = encodeItemStackNbt(item);
  encoded.put("components", std::move(patch));
  item = decodeItemStackNbt(encoded).value_or(std::move(item));
  ItemComponentData data = item.components ? *item.components : ItemComponentData{};
  data.set<ComponentId::Container>(box.items);
  item = withItemComponents(std::move(item), std::move(data));
  world.spawnItemAt({pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, item);
}

void dropCreativeBeehive(World &world, Pos pos, const BlockState &state,
                         const BeehiveBlockEntity &hive) {
  if (!world.rules.blockDrops)
    return;
  const int honeyLevel =
      static_cast<int>(propertyValue(state, PropertyKind::HoneyLevel, 0));
  const bool hasBees = !hive.isEmpty();
  if (!hasBees && honeyLevel <= 0)
    return;
  ItemStack item = itemStack(state.block().name());
  if (item.empty())
    return;

  const auto *extra = hive.extraNbt.get();
  const nbt::Tag *components = extra ? extra->get("components") : nullptr;
  const nbt::Tag *name = extra ? extra->get("CustomName") : nullptr;
  nbt::Tag patch = components && components->isCompound()
                       ? *components
                       : nbt::Tag::makeCompound();
  if (name) {
    patch.erase("!minecraft:custom_name");
    patch.put("minecraft:custom_name", *name);
  }
  patch.erase("!minecraft:bees");
  patch.put("minecraft:bees", nbt::Tag::makeList(10, hive.bees));
  nbt::Tag blockStateTag = nbt::Tag::makeCompound();
  blockStateTag.put("honey_level",
                    nbt::Tag::makeString(std::to_string(honeyLevel)));
  patch.erase("!minecraft:block_state");
  patch.put("minecraft:block_state", std::move(blockStateTag));
  nbt::Tag encoded = encodeItemStackNbt(item);
  encoded.put("components", std::move(patch));
  item = decodeItemStackNbt(encoded).value_or(std::move(item));
  // Matches BeehiveBlock.playerWillDestroy (BeehiveBlock.java:287-302).
  world.spawnItemAt({static_cast<double>(pos.x), static_cast<double>(pos.y),
                     static_cast<double>(pos.z)},
                    item);
}

} // namespace


bool withinSpawnProtection(const World &world, std::string_view dimension, Pos p, int radius) {
  const auto &spawnDim = world.worldSpawnDimension();
  if (radius <= 0 || dimension != (spawnDim.empty() ? "minecraft:overworld" : spawnDim))
    return false;
  const auto spawn = world.worldSpawn;
  return std::max(std::abs(p.x - spawn.x), std::abs(p.z - spawn.z)) <= radius;
}

bool inBlockRange(Vec3 eye, Pos p, double range) {
#ifdef TUFF_CARPET
  if (carpet::antiCheatDisabled && range * range < 1024 &&
      (eye - Vec3{p.x + 0.5, p.y + 0.5, p.z + 0.5}).lengthSqr() < 1024)
    return true;
#endif
  const double dx = std::max({p.x - eye.x, eye.x - (p.x + 1.0), 0.0});
  const double dy = std::max({p.y - eye.y, eye.y - (p.y + 1.0), 0.0});
  const double dz = std::max({p.z - eye.z, eye.z - (p.z + 1.0), 0.0});
  return dx * dx + dy * dy + dz * dz < range * range;
}

void ServerPlayer::onRemovedFromWorld(World &level) {
  if (gameModeController_ && gameModeController_->level_ == &level) {
    gameModeController_->clearBlockBreaking();
    gameModeController_->resetCallbacks();
  }
  Player::onRemovedFromWorld(level);
}

ServerPlayerGameMode &ServerPlayer::gameModeController(World &level) {
  if (!gameModeController_) {
    gameModeController_ = std::make_unique<ServerPlayerGameMode>(level, this, selectedSlot);
    return *gameModeController_;
  }
  auto &mode = *gameModeController_;
  if (mode.level_ != &level) {
    // Normal transfers clear cracks before leaving. Never dereference an old
    // level here or apply a delayed STOP to the same coordinates in a new one.
    mode.breaking_ = {};
    mode.level_ = &level;
    mode.resetCallbacks();
  }
  mode.updatePlayerState();
  return mode;
}

ServerPlayerGameMode::ServerPlayerGameMode(World &level, ServerPlayer *player,
                                           int selectedSlot)
    : selected(selectedSlot), level_(&level), player_(player) {
  updatePlayerState();
  resetCallbacks();
}

void ServerPlayerGameMode::updatePlayerState() {
  if (!player_)
    return;
  selected = player_->selectedSlot;
  permission = player_->permissionLevel;
  breakerId = player_->id;
  yaw = player_->yaw;
  pitch = player_->pitch;
  sneaking = player_->isShiftKeyDown();
  gameMaster = player_->creative && permission >= 2;
  eye = player_->eyePosition();
}

void ServerPlayerGameMode::resetCallbacks() {
  protectedBlock = {};
  protectionMessage = {};
  refresh = {};
  mined = {};
  slot = {};
  setSlot = {};
  if (player_) {
    slot = [this](int i) -> const ItemStack & { return player_->getInventoryItem(i); };
    setSlot = [this](int i, ItemStack item) { player_->setInventoryItem(i, std::move(item)); };
  }
  canVisit = [this](Pos p) { return world().isLoaded(p); };
  canInteract = [this](Pos p) {
    return world().isLoaded(p) && world().worldBorder().isWithinBounds(p) &&
           (!player_ || inBlockRange(player_->eyePosition(), p, player_->blockInteractionRange() + 1.0));
  };
}

ItemStack ServerPlayerGameMode::mainHandItem() const {
  const auto &held = slot(selected);
  return held.empty() && player_ ? player_->getItemBySlot(EquipmentSlot::MainHand) : held;
}

float ServerPlayerGameMode::blockDestroyProgress(const BlockState &state,
                                    const ItemStack &held) const {
  const float hardness = state.block().metadata().hardness;
  if (hardness < 0.0f)
    return 0.0f;
  if (hardness == 0.0f)
    return 1.0f;
  float speed = held.empty()
                    ? 1.0f
                    : held.destroySpeed(state,
                                        &world().tagBundle());
  if (speed > 1.0f) {
    const int eff = held.enchantmentLevel("minecraft:efficiency");
    if (eff > 0)
      speed += static_cast<float>(eff * eff + 1);
  }
  if (player_) {
    const bool hasHaste = player_->hasEffect(MobEffectId::Haste);
    const bool hasConduit =
        player_->hasEffect(MobEffectId::ConduitPower);
    if (hasHaste || hasConduit) {
      int a = 0;
      int b = 0;
      if (const auto *haste = player_->getEffect(MobEffectId::Haste))
        a = haste->amplifier;
      if (const auto *conduit =
              player_->getEffect(MobEffectId::ConduitPower))
        b = conduit->amplifier;
      const int amp = std::max(a, b);
      speed *= 1.0f + static_cast<float>(amp + 1) * 0.2f;
    }
    if (const auto *fatigue =
            player_->getEffect(MobEffectId::MiningFatigue)) {
      float scale = 0.00081f;
      switch (fatigue->amplifier) {
      case 0:
        scale = 0.3f;
        break;
      case 1:
        scale = 0.09f;
        break;
      case 2:
        scale = 0.0027f;
        break;
      default:
        break;
      }
      speed *= scale;
    }
    if (player_->isEyeInWater() &&
        EnchantmentHelper::getEnchantmentLevel(
            *player_, "minecraft:aqua_affinity") <= 0) {
      speed /= 5.0f;
    }
    if (!player_->onGround)
      speed /= 5.0f;
  }
  const bool canHarvest =
      !blockRequiresCorrectToolForDrops(state) ||
      (!held.empty() &&
       held.isCorrectToolForDrops(state, &world().tagBundle()));
  const int modifier = canHarvest ? 30 : 100;
  return speed / hardness / static_cast<float>(modifier);
}

bool ServerPlayerGameMode::tryDestroyBlock(Pos targetPos) {
  if (!world().isLoaded(targetPos) ||
      !world().worldBorder().isWithinBounds(targetPos) ||
      (protectedBlock && protectedBlock(targetPos)))
    return false;
  const bool creative = !player_ || player_->creative;
  const bool spectator = player_ && player_->spectator;
  if (spectator)
    return false;
  const bool adventure = player_ && !player_->mayBuild;
  const bool nonCreativePlay = !creative && !spectator;

  const ItemStack mainHand = mainHandItem();
  if (!creative && adventure &&
      !adventurePredicateAllows(world(), targetPos, mainHand,
                                "minecraft:can_break")) {
    return false;
  }

  const BlockState old = world().getBlock(targetPos);
  // Matches 26.1 ServerPlayerGameMode.destroyBlock (272-275):
  // GameMasterBlock requires creative + gamemaster permission (>= 2).
  const bool isGameMasterBlock =
      old.is(Blocks::COMMAND_BLOCK) || old.is(Blocks::CHAIN_COMMAND_BLOCK) ||
      old.is(Blocks::REPEATING_COMMAND_BLOCK) ||
      old.is(Blocks::STRUCTURE_BLOCK) || old.is(Blocks::JIGSAW) ||
      old.is(Blocks::TEST_BLOCK) || old.is(Blocks::TEST_INSTANCE_BLOCK);
  if (isGameMasterBlock && !gameMaster) {
    blockUpdate(targetPos, old);
    return false;
  }
  const ItemToolUse tool = itemToolUse(mainHand);
#ifdef TUFF_PLUGIN_LOADER
  // Keep the apple Mixin's six return sites. Native checks short-circuit
  // before the veto, which must precede even creative container drops.
  auto *const mining =
      player_ && !old.isAir() ? plugin::miningSink(world()) : nullptr;
  std::uint64_t action = 0;
  if ((creative && !tool.canDestroyInCreative) ||
      (mining && !plugin::allowMining(*mining, *this, *player_, targetPos,
                                      old, action)))
#else
  if (creative && !tool.canDestroyInCreative)
#endif
    return false;
#ifdef TUFF_PLUGIN_LOADER
  // Mining was authorized above, before creative drops or tool damage.
  plugin::PhysicsCommit miningCommit(world());
#endif
  const bool isBeehive =
      old.is(Blocks::BEEHIVE) || old.is(Blocks::BEE_NEST);
  const auto capturedBe =
      (nonCreativePlay || old.block().isShulkerBox() || isBeehive)
          ? world().getBlockEntity(targetPos) : nullptr;
  if (creative) {
    if (const auto shulker = blockEntityCast<ShulkerBoxBlockEntity>(capturedBe))
      dropCreativeShulkerBox(world(), targetPos, old, *shulker);
    else if (isBeehive) {
      if (const auto hive = blockEntityCast<BeehiveBlockEntity>(capturedBe))
        dropCreativeBeehive(world(), targetPos, old, *hive);
    }
  }
  const ItemStack held = nonCreativePlay ? mainHand : ItemStack{};
  BlockState destroyState = old;
  if (nonCreativePlay && old.is(Blocks::DECORATED_POT) && !held.empty() &&
      held.item() &&
      itemHasTag(*held.item(), "minecraft:breaks_decorated_pots")
          .value_or(false) &&
      !stackHasEnchantmentTag(held,
                              "#minecraft:prevents_decorated_pot_shattering")) {
    destroyState = old.with(PropertyKind::Cracked, std::uint8_t{1});
    world().setBlock(targetPos, destroyState, 260);
  }
  // Matches DoublePlantBlock.playerWillDestroy / playerDestroy
  // (DoublePlantBlock.java:98-116): survival evaluates double-plant loot BEFORE
  // removing either half (passing actual player & held tool) while both halves
  // are still in the world, and skips the post-removal generic loot pass.
  const bool isDoublePlant =
      destroyState.is(Blocks::TALL_GRASS) ||
      destroyState.is(Blocks::LARGE_FERN) ||
      destroyState.is(Blocks::PITCHER_PLANT) ||
      destroyState.is(Blocks::SUNFLOWER) ||
      destroyState.is(Blocks::LILAC) ||
      destroyState.is(Blocks::ROSE_BUSH) ||
      destroyState.is(Blocks::PEONY) ||
      destroyState.is(Blocks::SMALL_DRIPLEAF) ||
      destroyState.is(Blocks::TALL_SEAGRASS) ||
      destroyState.is(Blocks::PITCHER_CROP);
  if (isDoublePlant && nonCreativePlay) {
    BlockLootOptions opts;
    opts.tool = &held;
    opts.breaker = player_;
    world().dropBlockLoot(targetPos, destroyState, opts);
  } else {
    destroyState.block().playerWillDestroy(world(), targetPos, destroyState,
                                           creative, mainHand);
  }
  // Matches Block.playerWillDestroy (Block.java:512): emit player-attributed
  // BLOCK_DESTROY before removeBlock mutates the world state.
  if (!destroyState.isAir()) {
    world().gameEvent(GameEventId::BlockDestroy, targetPos,
                      GameEventContext::of(player_, destroyState));
  }
#ifdef TUFF_PLUGIN_LOADER
  // Do not credit a replacement removed by either Carpet or vanilla.
  // A pot may legitimately have been cracked by this attempt.
  const bool sameTarget = mining && world().getBlock(targetPos) == destroyState;
#endif
#ifdef TUFF_CARPET
  const auto fluid = fluidStateOf(world().getBlock(targetPos));
  const bool removed = carpet::interactionUpdates
      ? world().removeBlock(targetPos)
      : world().setBlock(targetPos, fluid.getType().createLegacyBlock(fluid),
                         carpet::quietFlags(3));
#else
  const bool removed = world().removeBlock(targetPos);
#endif
  if (nonCreativePlay && removed && !destroyState.isAir()) {
    const bool canHarvest =
        !blockRequiresCorrectToolForDrops(destroyState) ||
        (!held.empty() &&
         held.isCorrectToolForDrops(destroyState,
                                    &world().tagBundle()));
    if (canHarvest) {
      if (mined)
        mined(destroyState.block());
      if (!isDoublePlant) {
        BlockLootOptions opts;
        opts.tool = &held;
        opts.breaker = player_;
        opts.blockEntity = capturedBe.get();
        world().dropBlockLoot(targetPos, destroyState, opts);
        destroyState.block().playerDestroy(world(), targetPos, destroyState, held);
      }
    }
    if ((destroyState.is(Blocks::BEEHIVE) ||
         destroyState.is(Blocks::BEE_NEST)) &&
        !stackHasEnchantmentTag(held,
                                "#minecraft:prevents_bee_spawns_when_mining")) {
      if (auto hive = blockEntityCast<BeehiveBlockEntity>(capturedBe)) {
        hive->emptyAllLivingFromHive(world(), targetPos, destroyState,
                                     player_,
                                     BeeReleaseStatus::Emergency);
        world().updateNeighbourForOutputSignal(targetPos, destroyState.block());
        hive->angerNearbyBees(world(), targetPos, player_);
      }
    }
    const bool wearsTool =
        held.is(Items::SHEARS) ? !world().hasTag(destroyState, BlockTag::Fire)
                              : old.block().metadata().hardness != 0.0f;
    if (wearsTool && tool.damagePerBlock > 0 &&
        held.isDamageableItem()) {
      ItemStack damaged = held;
      const bool broken =
          damaged.hurtAndBreak(tool.damagePerBlock, false, &world().random);
      if (!slot(selected).empty())
        setSlot(selected, std::move(damaged));
      else if (player_)
        player_->setItemSlot(EquipmentSlot::MainHand, std::move(damaged));
      if (broken && player_)
        player_->broadcastBreakEvent(world(), EquipmentSlot::MainHand);
    }
    if (player_ && isGuardedByPiglins(world(), old)) {
      PiglinAi::angerNearbyPiglins(world(), *player_, false);
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  // The native write and all loot, statistics and durability work finished.
  // Stack-local correlation leaves no pending record on an injected return.
  if (removed && sameTarget)
    mining->after(world(), *player_, targetPos, old, action);
#endif
  return removed;
}


void ServerPlayerGameMode::crack(Pos p, int stage) {
  if (auto &broadcast = world().observers().blockDestructionObserver)
    broadcast(breakerId, p, stage);
}

void ServerPlayerGameMode::clearBlockBreaking() {
  const auto state = std::exchange(breaking_, BlockBreakingState{});
  if (state.current)
    crack(*state.current, -1);
  if (state.delayed)
    crack(*state.delayed, -1);
}

bool ServerPlayerGameMode::handleBlockBreak(DigAction action, Pos p, Direction face) {
  auto &state = breaking_;
  if (!canInteract(p) || (player_ && player_->spectator))
    return false;
  const bool creative = !player_ || player_->creative;
  if (action == DigAction::Abort) {
    if (state.current && *state.current != p)
      crack(*state.current, -1);
    state.current.reset();
    state.stage = -1;
    crack(p, -1);
    return false;
  }
  const ItemStack held = mainHandItem();
  const bool mayBreak = creative || player_->mayBuild ||
      adventurePredicateAllows(world(), p, held, "minecraft:can_break");
  if (action == DigAction::Start) {
    if (protectedBlock && protectedBlock(p)) {
      clearBlockBreaking();
      if (protectionMessage)
        protectionMessage(p);
      return false;
    }
    if (creative || !mayBreak) {
      clearBlockBreaking();
      return creative && tryDestroyBlock(p);
    }
    const BlockState old = world().getBlock(p);
    if (!old.isAir()) {
      BlockUseContext ctx;
      constexpr Direction dirs[]{Direction::South, Direction::West, Direction::North, Direction::East};
      ctx.playerHorizontalFacing = dirs[static_cast<int>(std::floor(yaw / 90.0f + 0.5f)) & 3];
      ctx.playerYaw = yaw;
      ctx.playerPitch = pitch;
      ctx.clickedFace = face;
      ctx.sneaking = sneaking;
      ctx.creative = creative;
      ctx.permissionLevel = permission;
      ctx.heldItem = held.empty() ? nullptr : &held;
      ctx.sourceEntity = player_;
      old.block().attack(world(), p, old, ctx);
    }
    const auto block = world().getBlock(p);
    if (block.isAir() || block.block().metadata().hardness < 0) {
      clearBlockBreaking();
      return false;
    }
    const float fraction = blockDestroyProgress(block, held);
    if (fraction >= 1.0f) {
      clearBlockBreaking();
      return tryDestroyBlock(p);
    }
    if (state.current && *state.current != p)
      crack(*state.current, -1);
    state.current = p;
    state.startTick = gameTicks_;
    state.stage = static_cast<int>(fraction * 10.0f);
    crack(p, state.stage);
  } else if (!creative && state.current == p) {
    const auto block = world().getBlock(p);
    const bool valid = mayBreak && !block.isAir() && block.block().metadata().hardness >= 0;
    const auto elapsed = std::max<std::int64_t>(0, gameTicks_ - state.startTick);
    if (valid && blockDestroyProgress(block, held) * static_cast<float>(elapsed + 1) < 0.7f) {
      if (!state.delayed) {
        state.current.reset();
        state.delayed = p;
        state.delayedStart = state.startTick;
      }
      return false;
    }
    state.current.reset();
    state.stage = -1;
    crack(p, -1);
    return valid && tryDestroyBlock(p);
  }
  return false;
}

void ServerPlayerGameMode::tick() {
  // ServerPlayerGameMode.tick uses player ticks, independent of level time.
  ++gameTicks_;
  auto &state = breaking_;
  const bool delayed = state.delayed.has_value();
  auto &target = delayed ? state.delayed : state.current;
  if (!target)
    return;
  const Pos p = *target;
  const auto block = world().isLoaded(p) ? world().getBlock(p) : airState();
  const bool valid = !block.isAir() && block.block().metadata().hardness >= 0;
  if (valid) {
    const auto start = delayed ? state.delayedStart : state.startTick;
    const auto elapsed = std::max<std::int64_t>(0, gameTicks_ - start);
    const float fraction = blockDestroyProgress(block, mainHandItem()) *
                           static_cast<float>(elapsed + 1);
    const int stage = static_cast<int>(fraction * 10.0f);
    if (stage != state.stage) {
      crack(p, stage);
      state.stage = stage;
    }
    if (!delayed || fraction < 1.0f)
      return;
  }
  target.reset();
  state.stage = -1;
  crack(p, -1);
#ifdef TUFF_PLUGIN_LOADER
  // Crack cleanup above is shared with vanilla. Only a deferred plugin
  // veto needs an extra correction, never a direct START/STOP packet.
  if (valid && refresh && plugin::miningSink(world()))
    plugin::finishDelayedMining(*this, p);
  else
#endif
  if (valid)
    tryDestroyBlock(p);
}

std::optional<ItemStack> ServerPlayerGameMode::findOrConsumeArrow(bool consume) {
  auto isArrow = [](std::string_view id) {
    return id == "minecraft:arrow" || id == "minecraft:spectral_arrow" ||
           id == "minecraft:tipped_arrow";
  };
  auto checkSlot = [&](int slotIdx) -> std::optional<ItemStack> {
    const ItemStack &s = slot(slotIdx);
    if (s.empty() || !isArrow(s.id()))
      return std::nullopt;
    ItemStack single = s;
    single.count = 1;
    if (consume) {
      ItemStack next = s;
      --next.count;
      setSlot(slotIdx, next.count > 0 ? std::move(next) : ItemStack{});
    }
    return single;
  };
  if (auto found = checkSlot(40))
    return found;
  if (auto found = checkSlot(selected))
    return found;
  for (int i = 0; i <= 35; ++i) {
    if (i == selected)
      continue;
    if (auto found = checkSlot(i))
      return found;
  }
  return std::nullopt;
}


ItemUseParams ServerPlayerGameMode::itemParams(int handSlot) {
  ItemUseParams params;
  params.player = player_;
  params.eyePos = eye;
  params.yaw = yaw;
  params.pitch = pitch;
  params.creative = !player_ || player_->creative;
  params.sneaking = sneaking;
  params.mainHand = handSlot != 40;
  params.reach = player_ ? player_->blockInteractionRange() : 5.0;
  params.callerTicksUse = true;
  params.canVisitBlock = canVisit;
  params.canInteract = canInteract;
  params.findOrConsumeProjectile = [this](bool consume) {
    return findOrConsumeArrow(consume);
  };
  return params;
}

AirUse ServerPlayerGameMode::useItem(int handSlot) {
  AirUse out;
  const auto held = slot(handSlot);
  if (held.empty() || (player_ && player_->spectator))
    return out;
  const Item *heldDef = held.item();
  auto params = itemParams(handSlot);
  std::set<int> mapIdsBefore;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action interact(world(), player_, TP_INTERACT);
  if (!plugin::allowUse(interact, *this, player_ ? player_->blockPosition() : Pos{},
                        handSlot, held, plugin::AirUse)) {
    plugin::repairAirBucket(world(), params, held, out.result.updatedBlocks);
    return out;
  }
  plugin::BucketUse bucket(*this, handSlot, held, &params);
#endif
  if (heldDef == &Items::MAP) {
    for (int i = 0; i <= 40; ++i) {
      const auto &slotItem = slot(i);
      if (slotItem.is(Items::FILLED_MAP) && slotItem.components) {
        if (const auto *mid = slotItem.components->get<ComponentId::MapId>())
          mapIdsBefore.insert(*mid);
      }
    }
  }
  auto &createdMapId = out.map;
  params.creativeGiveItem = [&](const ItemStack &filled) {
    if (filled.is(Items::FILLED_MAP) && filled.components) {
      if (const auto *mid = filled.components->get<ComponentId::MapId>())
        createdMapId = *mid;
    }
    bool present = slot(40).isSameItemSameComponents(filled);
    for (int i = 0; i <= 35 && !present; ++i)
      present = slot(i).isSameItemSameComponents(filled);
    if (!present) {
      for (int i = 0; i <= 35; ++i) {
        if (slot(i).empty()) {
          setSlot(i, filled);
          break;
        }
      }
    }
  };
  auto &knowledgeBookRecipes = out.recipes;
  if (heldDef == &Items::KNOWLEDGE_BOOK && held.components &&
      !itemIsComponentRemoved(held, "minecraft:recipes")) {
    const nbt::Tag *recipesTag = held.components->getExtra(ComponentId::Recipes);
    if (recipesTag && recipesTag->isList()) {
      knowledgeBookRecipes.reserve(recipesTag->asList().size());
      for (const auto &entry : recipesTag->asList()) {
        if (!entry.isString())
          continue;
        std::string norm(entry.asStringView());
        if (norm.empty())
          continue;
        if (norm.find(':') == std::string::npos)
          norm.insert(0, "minecraft:");
        knowledgeBookRecipes.push_back(std::move(norm));
      }
    }
  }
  ItemStack updated = held;
  out.result = useItemInAir(world(), updated, params);
  const auto &res = out.result;
  // Matches Java 26.1 KnowledgeBookItem.use (KnowledgeBookItem.java:26-53):
  // knowledge books consume 1 item in Survival BEFORE recipe validation, so
  // commit the consumed stack even when useItemInAir returns Fail.
  if (updated != held &&
      (res.consumesAction() || heldDef == &Items::KNOWLEDGE_BOOK)) {
    setSlot(handSlot, std::move(updated));
  }
  if (res.consumesAction()) {
    if (heldDef &&
        (heldDef->behavior() == ItemBehaviorKind::WritableBook ||
         heldDef->behavior() == ItemBehaviorKind::WrittenBook)) {
      out.openBook = true;
    }
    if (heldDef == &Items::MAP) {
      if (slot(handSlot).is(Items::FILLED_MAP) &&
          slot(handSlot).components &&
          slot(handSlot).components->get<ComponentId::MapId>()) {
        createdMapId = *slot(handSlot).components->get<ComponentId::MapId>();
      } else if (!createdMapId) {
        for (int i = 0; i <= 40; ++i) {
          const ItemStack &s = slot(i);
          const auto *mid = s.components
                                ? s.components->get<ComponentId::MapId>()
                                : nullptr;
          if (s.is(Items::FILLED_MAP) && mid && !mapIdsBefore.contains(*mid)) {
            createdMapId = *mid;
            break;
          }
        }
      }
    }
    if (heldDef) {
      const auto kind = heldDef->behavior();
      out.charge = res.outcome == InteractionOutcome::Consume &&
          (kind == ItemBehaviorKind::Bow || kind == ItemBehaviorKind::Trident);
      out.consumable = !heldDef->behaviours().use && itemIsConsumable(held);
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  bucket.finish(res.consumesAction());
  interact.finish(res.consumesAction());
#endif
  return out;
}

void ServerPlayerGameMode::releaseItem(int handSlot, int ticks) {
  const auto held = slot(handSlot);
  if (held.empty())
    return;
  auto updated = held;
  auto params = itemParams(handSlot);
  const auto result = releaseUsingItem(world(), updated, params, ticks);
  if (result.consumesAction() && updated != held)
    setSlot(handSlot, std::move(updated));
}

void ServerPlayerGameMode::swapHands() {
  if (player_ && player_->spectator)
    return;
  const auto main = slot(selected), off = slot(40);
  setSlot(selected, off);
  setSlot(40, main);
  if (player_ && main != off)
    world().broadcastEntityEventToTrackingOnly(*player_, EntityEvent::SwapHands);
}

bool ServerPlayerGameMode::dropSlot(int index, bool whole) {
  if (!player_ || player_->spectator || index < 0 || index > 40)
    return false;
  auto held = slot(index);
  if (held.empty())
    return true;
  auto dropped = held;
  if (!whole)
    dropped.count = 1;
  if (!player_->drop(world(), dropped, false, true))
    return false;
  held.count -= dropped.count;
  setSlot(index, held.count > 0 ? std::move(held) : ItemStack{});
  return true;
}

void ServerPlayerGameMode::vehicleMenuEvent(Entity &vehicle, bool opening) {
  if (!player_ || !dynamic_cast<ContainerEntity *>(&vehicle) ||
      dynamic_cast<MinecartHopper *>(&vehicle))
    return;
  world().gameEvent(opening ? GameEventId::ContainerOpen : GameEventId::ContainerClose,
                   vehicle.position, GameEventContext::of(player_));
  if (opening)
    PiglinAi::angerNearbyPiglins(world(), *player_, true);
}

bool ServerPlayerGameMode::interact(Entity &target, Vec3 location, bool offhand,
                                    const EntityInteractionHooks &hooks) {
  const auto &[openVehicle, openTrade, syncingEquipment] = hooks;
  if (!player_ || target.isRemoved() || &target == player_)
    return false;
  auto &player = *player_;
  const int handSlot = offhand ? 40 : selected;
  auto *boat = dynamic_cast<ChestBoat *>(&target);
  auto *horse = dynamic_cast<AbstractHorse *>(&target);
  if (dynamic_cast<AbstractMinecartContainer *>(&target) ||
      (boat && (sneaking || !boat->canAddPassenger(player))) ||
      (horse && sneaking && !horse->isVehicle() && !horse->isBaby() && horse->isTamed()))
    return !player.spectator && openVehicle && openVehicle(target);

  if (auto *cart = dynamic_cast<MinecartFurnace *>(&target)) {
    auto fuel = slot(handSlot);
    if (player.spectator || fuel.empty() || !cart->addFuel(player.position, std::string(fuel.id())))
      return false;
    if (!player.creative) {
      --fuel.count;
      setSlot(handSlot, fuel.count > 0 ? std::move(fuel) : ItemStack{});
    }
    return true;
  }
  auto *piglin = dynamic_cast<Piglin *>(&target);
  auto interactAt = [&](auto &entity) {
    if constexpr (requires { entity.interactAt(world(), player, location, offhand); })
      return entity.interactAt(world(), player, location, offhand);
    return false;
  };
  auto interactHand = [&] {
    if (auto *frame = dynamic_cast<ItemFrame *>(&target))
      return frame->interact(world(), player, offhand);
    if (auto *knot = dynamic_cast<LeashFenceKnotEntity *>(&target))
      return knot->interact(world(), player, offhand);
    if (piglin)
      return piglin->interact(world(), player, offhand);
    return !offhand && target.interact(world(), player);
  };
  auto hand = offhand ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  const ItemStack before = player.getItemBySlot(hand);
  bool handled = interactAt(target) || interactHand();
  const auto after = player.getItemBySlot(hand);
  // setItemSlot already publishes a mapped inventory change. Do not send a
  // second slot packet when the interaction has updated that same slot.
  if (before != after && slot(handSlot) != after)
    setSlot(handSlot, after);
  if (!handled) {
    if (auto *living = dynamic_cast<LivingEntity *>(&target)) {
      auto held = slot(handSlot);
      if (!held.empty() &&
          interactItemOnLivingEntity(world(), held, player, *living,
                                     player.creative, !offhand).consumesAction()) {
        if (held != slot(handSlot))
          setSlot(handSlot, std::move(held));
        return true;
      }
    }
    // Generic entity callbacks only understand the main hand.
    if (!piglin && offhand && !slot(40).empty()) {
      const auto saved = player.getItemBySlot(EquipmentSlot::MainHand);
      const auto off = slot(40);
      const bool syncing = syncingEquipment && std::exchange(*syncingEquipment, true);
      player.setItemSlot(EquipmentSlot::MainHand, off);
      handled = target.interact(world(), player);
      const auto changed = player.getItemBySlot(EquipmentSlot::MainHand);
      player.setItemSlot(EquipmentSlot::MainHand, saved);
      if (syncingEquipment)
        *syncingEquipment = syncing;
      if (changed != off)
        setSlot(40, changed);
    }
  }
  if (handled) {
    if (auto *merchant = dynamic_cast<AbstractVillager *>(&target);
        merchant && merchant->getTradingPlayer().get() == player_) {
      if (openTrade)
        openTrade(*merchant);
      else
        merchant->setTradingPlayer(nullptr);
    }
  }
  return handled;
}

ResolvedContainerView ServerPlayerGameMode::openContainer(
    Pos pos, PlayerContainer &menu, const std::function<void()> &closePrevious) {
  if (!world().isLoaded(pos))
    return {};
  const auto state = world().getBlock(pos);
  if (!blockEntityTypeDesc(blockEntityTypeForBlock(state)).isContainer())
    return {};
  ensureContainerBlockEntity(world(), pos, state);
  auto view = resolveContainerView(world(), pos, false, false);
  if (!view.valid() || (player_ && player_->spectator &&
      (view.first->lootTable || (view.second && view.second->lootTable))))
    return {};
  view.first->unpackLootTable(world(), player_);
  if (view.second)
    view.second->unpackLootTable(world(), player_);
  closePrevious();
  menu = {pos, view.first, view.second, view.size()};
  const double range = player_ ? player_->attributes().getValue(AttributeId::BlockInteractionRange) : 4.5;
  containerUpdateOpenCount(world(), view, +1, player_, range);
  if (player_ && !player_->creative && !player_->spectator && isGuardedByPiglins(world(), state))
    PiglinAi::angerNearbyPiglins(world(), *player_, true);
  return view;
}

bool PlayerContainer::matches(const ResolvedContainerView &view) const {
  return view.valid() && view.size() == size &&
         view.first == first.lock() && view.second == second.lock();
}

bool PlayerContainer::valid(World &world, const ServerPlayer &player) const {
  if (!size || !world.isLoaded(pos))
    return false;
  const auto view = resolveContainerView(world, pos, false);
  const auto eye = player.eyePosition();
  const double range = player.blockInteractionRange() + 4.0;
  return matches(view) && inBlockRange(eye, view.first->pos, range) &&
         (!view.second || inBlockRange(eye, view.second->pos, range));
}

void PlayerContainer::close(World &world, ServerPlayer *player) {
  auto old = std::exchange(*this, {});
  if (auto container = old.first.lock())
    containerUpdateOpenCount(world, *container, -1, player);
  if (auto container = old.second.lock())
    containerUpdateOpenCount(world, *container, -1, player);
}


namespace {
template <class Get, class Put, class Accept>
bool localStorageMove(ServerPlayer &player, int slot, int count,
                      Get read, Put write, Accept accept) {
  auto inventoryIndex = [=](int s) { return (s - count + 9) % 36; };
  return quickMoveStorageSlot(slot, count,
      [&](int s) {
        return s < count ? read(s) : player.getInventoryItem(inventoryIndex(s));
      },
      [&](int s, ItemStack stack) {
        if (s < count)
          write(s, std::move(stack));
        else
          player.setInventoryItem(inventoryIndex(s), std::move(stack));
      },
      [&](int s, const ItemStack &stack) { return s >= count || accept(s, stack); },
      [](int, const ItemStack &stack) { return stack.maxStackSize(); });
}
} // namespace

bool quickMoveStorage(World &world, ServerPlayer &player, ResolvedContainerView &view, int index) {
  if (!view.valid() || player.isSpectator())
    return false;
  const auto type = view.first->type;
  // TODO: station inputs/results also require recipe and XP callbacks.
  if (type == BlockEntityType::BrewingStand || AbstractFurnaceBlockEntity::matchesType(type))
    return false;
  const bool changed = localStorageMove(player, index, view.size(),
      [&](int s) { return view.getItem(s); },
      [&](int s, const ItemStack &stack) { view.setItem(world, s, stack); },
      [&](int s, const ItemStack &stack) {
        if (auto *crafter = blockEntityCast<CrafterBlockEntity>(view.first.get()))
          return !crafter->isSlotDisabled(s);
        return type != BlockEntityType::ShulkerBox || !stack.item() ||
               !vanillaTagBundle()->hasTag(*stack.item(), ItemTag::ShulkerBoxes);
      });
  if (changed)
    view.setChanged(world);
  return changed;
}

bool quickMoveStorage(World &world, ServerPlayer &player, ContainerEntity &container, int index) {
  if (player.isSpectator())
    return false;
  return localStorageMove(player, index, container.containerSize(),
      [&](int s) { return container.getContainerItem(s); },
      [&](int s, ItemStack stack) {
        container.setContainerItem(s, std::move(stack));
        container.setContainerChanged(world);
      },
      [](int, const ItemStack &) { return true; });
}

} // namespace tuff
