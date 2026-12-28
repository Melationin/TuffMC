#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "network/session_internal.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif
#include "tuff/network/session_progression.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/block/entity/block_entity.hpp"

#include <charconv>
#include <limits>

namespace tuff {
void trackSignEditor(World &world, const std::shared_ptr<SignBlockEntity> &sign);
}

namespace tuff::net {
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

} // namespace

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

void Session::acknowledge(int sequence) {
  if (sequence < 0)
    throw ProtocolError("negative prediction sequence");
  Writer out;
  out.varInt(sequence);
  send("block_changed_ack", out);
}

void Session::creativeSlot(Reader &in) {
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  if (!creativeMode)
    return;
  const int slot = in.i16(), count = in.varInt();
  ItemStack item;
  if (count < 0 || count > 99)
    throw ProtocolError("invalid stack count");
  if (count > 0) {
    item = itemStack(data_.registry.itemName(in.varInt()), count);
    ItemComponentData compData;
    bool hasUnsupportedComponent = false;
    decodeComponentPatch(in, data_.registry, true, compData,
                         hasUnsupportedComponent);
    const bool removedEggData =
        item.item() && item.item()->behavior() == ItemBehaviorKind::SpawnEgg &&
        compData.isComponentRemoved("minecraft:entity_data");
    if (!compData.empty())
      item = withItemComponents(std::move(item), std::move(compData));
    // Spawn egg prototypes still store their entity type in ItemMetadata.
    // Preserve the wire removal while that default lives outside the patch codec.
    if (removedEggData) {
      ItemComponentData patch = item.components ? *item.components : ItemComponentData{};
      patch.markComponentRemoved("minecraft:entity_data");
      item.components = std::make_shared<ItemComponentData>(std::move(patch));
    }
    const Item *itemDef = item.item();
    if (hasUnsupportedComponent || !itemDef ||
        !isCreativeItemSupported(*itemDef)) {
      item = {};
      if (diagnostic)
        diagnostic("TODO: unsupported creative item or custom components");
    } else if (count > item.maxStackSize()) {
      throw ProtocolError("stack exceeds item maximum");
    }
  }
  if (!in.empty())
    throw ProtocolError("trailing creative slot data");
  if (slot >= 5 && slot <= 8)
    setSlot(39 - (slot - 5), item);
  else if (slot >= 36 && slot <= 44)
    setSlot(slot - 36, item);
  else if (slot >= 9 && slot <= 35)
    setSlot(slot, item);
  else if (slot == 45)
    setSlot(40, item);
  else if (slot == -1) {
    if (!item.empty() && dropSpam_ < 200 && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                              chunkCoord(position_.z))) {
      dropSpam_ += 20;
      dropFromHand(item);
    }
  }
}

void Session::dropFromHand(const ItemStack &stack) {
  if (playerEntity_) {
    playerEntity_->drop(*world_, stack, false, true);
    return;
  }
  // Protocol-only sessions have no LivingEntity or thrower UUID.
  if (!stack.empty()) {
    auto item = std::make_shared<ItemEntity>(
        *world_, position_ + Vec3{0, 1.3, 0}, stack);
    item->pickupDelay = 40;
    world_->addEntity(std::move(item));
  }
}

std::optional<ItemStack> Session::findOrConsumeArrow(bool consume) {
  auto isArrow = [](std::string_view id) {
    return id == "minecraft:arrow" || id == "minecraft:spectral_arrow" ||
           id == "minecraft:tipped_arrow";
  };
  auto checkSlot = [&](int slotIdx) -> std::optional<ItemStack> {
    const ItemStack &s = inventory_[slotIdx];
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
  if (auto found = checkSlot(selectedSlot_))
    return found;
  for (int i = 0; i <= 35; ++i) {
    if (i == selectedSlot_)
      continue;
    if (auto found = checkSlot(i))
      return found;
  }
  return std::nullopt;
}

int Session::breakerEntityId() const noexcept {
  return playerEntity_ ? playerEntity_->id : options_.playerId;
}

float Session::blockDestroyProgress(const BlockState &state,
                                    const ItemStack &held) const {
  const float hardness = state.block().metadata().hardness;
  if (hardness < 0.0f)
    return 0.0f;
  if (hardness == 0.0f)
    return 1.0f;
  float speed = held.empty()
                    ? 1.0f
                    : held.destroySpeed(state,
                                        world_ ? &world_->tagBundle() : nullptr);
  if (speed > 1.0f) {
    const int eff = held.enchantmentLevel("minecraft:efficiency");
    if (eff > 0)
      speed += static_cast<float>(eff * eff + 1);
  }
  if (playerEntity_) {
    const bool hasHaste = playerEntity_->hasEffect(MobEffectId::Haste);
    const bool hasConduit =
        playerEntity_->hasEffect(MobEffectId::ConduitPower);
    if (hasHaste || hasConduit) {
      int a = 0;
      int b = 0;
      if (const auto *haste = playerEntity_->getEffect(MobEffectId::Haste))
        a = haste->amplifier;
      if (const auto *conduit =
              playerEntity_->getEffect(MobEffectId::ConduitPower))
        b = conduit->amplifier;
      const int amp = std::max(a, b);
      speed *= 1.0f + static_cast<float>(amp + 1) * 0.2f;
    }
    if (const auto *fatigue =
            playerEntity_->getEffect(MobEffectId::MiningFatigue)) {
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
    if (playerEntity_->isEyeInWater() &&
        EnchantmentHelper::getEnchantmentLevel(
            *playerEntity_, "minecraft:aqua_affinity") <= 0) {
      speed /= 5.0f;
    }
    if (!playerEntity_->onGround)
      speed /= 5.0f;
  }
  const bool canHarvest =
      !blockRequiresCorrectToolForDrops(state) ||
      (!held.empty() &&
       held.isCorrectToolForDrops(state, world_ ? &world_->tagBundle() : nullptr));
  const int modifier = canHarvest ? 30 : 100;
  return speed / hardness / static_cast<float>(modifier);
}

void Session::broadcastBlockDestruction(int breakerId, Pos pos, int progress) {
  if (world_ && world_->observers().blockDestructionObserver)
    world_->observers().blockDestructionObserver(breakerId, pos, progress);
}

void Session::clearBlockDestructionProgress() {
  if (isDestroyingBlock_) {
    const Pos oldPos = destroyPos_;
    isDestroyingBlock_ = false;
    broadcastBlockDestruction(breakerEntityId(), oldPos, -1);
  }
  if (hasDelayedDestroy_) {
    const Pos oldPos = delayedDestroyPos_;
    hasDelayedDestroy_ = false;
    broadcastBlockDestruction(breakerEntityId(), oldPos, -1);
  }
  lastSentDestroyState_ = -1;
}

bool Session::tryDestroyBlock(Pos targetPos) {
  if (!world_ || !world_->isLoaded(targetPos) ||
      !world_->worldBorder().isWithinBounds(targetPos) ||
      isUnderSpawnProtection(targetPos))
    return false;
  const bool creative = !playerEntity_ || playerEntity_->creative;
  const bool spectator = playerEntity_ && playerEntity_->spectator;
  if (spectator)
    return false;
  const bool adventure =
      playerEntity_ ? (!playerEntity_->mayBuild && !creative && !spectator)
                    : (gameMode_ == 2);
  const bool nonCreativePlay = !creative && !spectator;

  ItemStack mainHand = inventory_[selectedSlot_];
  if (mainHand.empty() && playerEntity_)
    mainHand = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
  if (!creative && adventure &&
      !adventurePredicateAllows(*world_, targetPos, mainHand,
                                "minecraft:can_break")) {
    return false;
  }

  const BlockState old = world_->getBlock(targetPos);
  // Matches 26.1 ServerPlayerGameMode.destroyBlock (272-275):
  // GameMasterBlock requires creative + gamemaster permission (>= 2).
  const bool isGameMasterBlock =
      old.is(Blocks::COMMAND_BLOCK) || old.is(Blocks::CHAIN_COMMAND_BLOCK) ||
      old.is(Blocks::REPEATING_COMMAND_BLOCK) ||
      old.is(Blocks::STRUCTURE_BLOCK) || old.is(Blocks::JIGSAW) ||
      old.is(Blocks::TEST_BLOCK) || old.is(Blocks::TEST_INSTANCE_BLOCK);
  if (isGameMasterBlock && !canUseGameMasterBlocks()) {
    sendBlockUpdate(targetPos);
    return false;
  }
  const ItemToolUse tool = itemToolUse(mainHand);
  if (creative && !tool.canDestroyInCreative)
    return false;
  const bool isBeehive =
      old.is(Blocks::BEEHIVE) || old.is(Blocks::BEE_NEST);
  const auto capturedBe =
      (nonCreativePlay || old.block().isShulkerBox() || isBeehive)
          ? world_->getBlockEntity(targetPos) : nullptr;
  if (creative) {
    if (const auto shulker = blockEntityCast<ShulkerBoxBlockEntity>(capturedBe))
      dropCreativeShulkerBox(*world_, targetPos, old, *shulker);
    else if (isBeehive) {
      if (const auto hive = blockEntityCast<BeehiveBlockEntity>(capturedBe))
        dropCreativeBeehive(*world_, targetPos, old, *hive);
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
    world_->setBlock(targetPos, destroyState, 260);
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
    opts.breaker = playerEntity_.get();
    world_->dropBlockLoot(targetPos, destroyState, opts);
  } else {
    destroyState.block().playerWillDestroy(*world_, targetPos, destroyState,
                                           creative, mainHand);
  }
  // Matches Block.playerWillDestroy (Block.java:512): emit player-attributed
  // BLOCK_DESTROY before removeBlock mutates the world state.
  if (!destroyState.isAir()) {
    world_->gameEvent(GameEventId::BlockDestroy, targetPos,
                      GameEventContext::of(playerEntity_.get(), destroyState));
  }
#ifdef TUFF_CARPET
  const auto fluid = fluidStateOf(world_->getBlock(targetPos));
  const bool removed = carpet::interactionUpdates
      ? world_->removeBlock(targetPos)
      : world_->setBlock(targetPos, fluid.getType().createLegacyBlock(fluid),
                         carpet::quietFlags(3));
#else
  const bool removed = world_->removeBlock(targetPos);
#endif
  if (nonCreativePlay && removed && !destroyState.isAir()) {
    const bool canHarvest =
        !blockRequiresCorrectToolForDrops(destroyState) ||
        (!held.empty() &&
         held.isCorrectToolForDrops(destroyState,
                                    world_ ? &world_->tagBundle() : nullptr));
    if (canHarvest) {
      if (progression_)
        progression_->onBlockMined(destroyState.block(), &world_->tagBundle());
      if (!isDoublePlant) {
        BlockLootOptions opts;
        opts.tool = &held;
        opts.breaker = playerEntity_.get();
        opts.blockEntity = capturedBe.get();
        world_->dropBlockLoot(targetPos, destroyState, opts);
        destroyState.block().playerDestroy(*world_, targetPos, destroyState, held);
      }
    }
    if ((destroyState.is(Blocks::BEEHIVE) ||
         destroyState.is(Blocks::BEE_NEST)) &&
        !stackHasEnchantmentTag(held,
                                "#minecraft:prevents_bee_spawns_when_mining")) {
      if (auto hive = blockEntityCast<BeehiveBlockEntity>(capturedBe)) {
        hive->emptyAllLivingFromHive(*world_, targetPos, destroyState,
                                     playerEntity_.get(),
                                     BeeReleaseStatus::Emergency);
        world_->updateNeighbourForOutputSignal(targetPos, destroyState.block());
        hive->angerNearbyBees(*world_, targetPos, playerEntity_.get());
      }
    }
    const bool wearsTool =
        held.is(Items::SHEARS) ? !world_->hasTag(destroyState, BlockTag::Fire)
                              : old.block().metadata().hardness != 0.0f;
    if (wearsTool && tool.damagePerBlock > 0 &&
        held.isDamageableItem()) {
      ItemStack damaged = held;
      const bool broken =
          damaged.hurtAndBreak(tool.damagePerBlock, false, &world_->random);
      if (!inventory_[selectedSlot_].empty())
        setSlot(selectedSlot_, std::move(damaged));
      else if (playerEntity_)
        playerEntity_->setItemSlot(EquipmentSlot::MainHand, std::move(damaged));
      if (broken && playerEntity_)
        playerEntity_->broadcastBreakEvent(*world_, EquipmentSlot::MainHand);
    }
    if (isGuardedByPiglins(*world_, old)) {
      PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, false);
    }
  }
  return removed;
}

void Session::playerAction(Reader &in) {
  const int action = in.varInt();
  const Pos p = in.position();
  const int face = in.u8(), sequence = in.varInt();
  if (face > 5 || action < 0 || sequence < 0 || !in.empty())
    throw ProtocolError("invalid action");
  if (action <= 2) {
    const bool creative = !playerEntity_ || playerEntity_->creative;
    const bool spectator = playerEntity_ && playerEntity_->spectator;
    const bool adventure =
        playerEntity_ ? (!playerEntity_->mayBuild && !creative && !spectator)
                      : (gameMode_ == 2);
    const bool nonCreativePlay = !creative && !spectator;

    auto currentHeld = [&]() -> ItemStack {
      ItemStack held = inventory_[selectedSlot_];
      if (held.empty() && playerEntity_)
        held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
      return held;
    };

    auto canBreakInCurrentMode = [&](Pos targetPos,
                                     const ItemStack &mainHand) -> bool {
      if (spectator)
        return false;
      if (creative)
        return true;
      return !adventure || adventurePredicateAllows(*world_, targetPos,
                                                    mainHand,
                                                    "minecraft:can_break");
    };

    if (canInteract(p) && !spectator) {
      const auto old = world_->getBlock(p);
      if (action == 0) {
        if (isUnderSpawnProtection(p)) {
          clearBlockDestructionProgress();
          sendSpawnProtectionMessage(p);
        } else if (creative) {
          clearBlockDestructionProgress();
          tryDestroyBlock(p);
        } else {
          const ItemStack held = currentHeld();
          if (!canBreakInCurrentMode(p, held)) {
            clearBlockDestructionProgress();
          } else {
            if (!old.isAir()) {
              BlockUseContext attackCtx;
              attackCtx.playerHorizontalFacing = horizontal(yaw_);
              attackCtx.playerYaw = yaw_;
              attackCtx.playerPitch = pitch_;
              attackCtx.clickedFace = static_cast<Direction>(face);
              attackCtx.sneaking = sneaking_;
              attackCtx.creative = creative;
              attackCtx.permissionLevel = options_.commandPermissionLevel;
              attackCtx.heldItem = held.empty() ? nullptr : &held;
              attackCtx.sourceEntity = playerEntity_.get();
              old.block().attack(*world_, p, old, attackCtx);
            }
            const auto afterAttack = world_->getBlock(p);
            const float hardness = afterAttack.block().metadata().hardness;
            if (afterAttack.isAir() || hardness < 0.0f) {
              clearBlockDestructionProgress();
            } else {
              const float progress = blockDestroyProgress(afterAttack, held);
              if (progress >= 1.0f) {
                clearBlockDestructionProgress();
                tryDestroyBlock(p);
              } else {
                if (isDestroyingBlock_ && !(destroyPos_ == p))
                  broadcastBlockDestruction(breakerEntityId(), destroyPos_, -1);
                isDestroyingBlock_ = true;
                destroyPos_ = p;
                destroyStartTick_ = world_->gameTime();
                const int stage = static_cast<int>(progress * 10.0f);
                broadcastBlockDestruction(breakerEntityId(), p, stage);
                lastSentDestroyState_ = stage;
              }
            }
          }
        }
      } else if (action == 1) {
        if (isDestroyingBlock_ && !(destroyPos_ == p))
          broadcastBlockDestruction(breakerEntityId(), destroyPos_, -1);
        isDestroyingBlock_ = false;
        lastSentDestroyState_ = -1;
        broadcastBlockDestruction(breakerEntityId(), p, -1);
      } else if (action == 2 && nonCreativePlay && isDestroyingBlock_ &&
                 p == destroyPos_) {
        const ItemStack held = currentHeld();
        const float hardness = old.block().metadata().hardness;
        if (canBreakInCurrentMode(p, held) && !old.isAir() && hardness >= 0.0f) {
          const std::int64_t elapsed = std::max<std::int64_t>(
              0, world_->gameTime() - destroyStartTick_);
          const float destroyProgress =
              blockDestroyProgress(old, held) * static_cast<float>(elapsed + 1);
          if (destroyProgress >= 0.7f) {
            isDestroyingBlock_ = false;
            lastSentDestroyState_ = -1;
            broadcastBlockDestruction(breakerEntityId(), p, -1);
            tryDestroyBlock(p);
          } else if (!hasDelayedDestroy_) {
            isDestroyingBlock_ = false;
            hasDelayedDestroy_ = true;
            delayedDestroyPos_ = p;
            delayedTickStart_ = destroyStartTick_;
          }
        } else {
          isDestroyingBlock_ = false;
          lastSentDestroyState_ = -1;
          broadcastBlockDestruction(breakerEntityId(), p, -1);
        }
      }
    }
    sendBlockUpdate(p);
    acknowledge(sequence);
  } else if (action == 5) {
    if (activeUse_) {
      const ActiveItemUse active = *activeUse_;
      cancelActiveUse();
      if (!active.isConsumable && !teleportPending_ && active.handSlot >= 0 &&
          active.handSlot < static_cast<int>(inventory_.size())) {
        ItemStack held = inventory_[active.handSlot];
        if (!held.empty() && held.id() == active.itemId) {
          const std::int64_t currentTick = active.useDurationTicks == 0
                                               ? world_->gameTime() : connectionTicks_;
          const int useTicks = static_cast<int>(std::clamp<std::int64_t>(
              currentTick - active.startTick, 0, std::numeric_limits<int>::max()));
          ItemUseParams params;
          params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
          params.yaw = yaw_;
          params.pitch = pitch_;
          params.creative = !playerEntity_ || playerEntity_->creative;
          params.sneaking = sneaking_;
          params.mainHand = (active.handSlot != 40);
          params.reach = 5.0;
          params.player = playerEntity_.get();
          params.canVisitBlock = [&](Pos pos) {
            return world_->isLoaded(pos) && hasChunk(pos);
          };
          params.canInteract = [&](Pos pos) { return canInteract(pos); };
          params.findOrConsumeProjectile = [&](bool consume) {
            return findOrConsumeArrow(consume);
          };
          ItemStack updated = held;
          const ItemUseResult res =
              releaseUsingItem(*world_, updated, params, useTicks);
          if (res.consumesAction() && updated != held) {
            setSlot(active.handSlot, std::move(updated));
          }
        }
      }
    } else if (playerEntity_ && playerEntity_->isUsingItem()) {
      playerEntity_->stopUsingItem();
    }
  } else if (action == 6) {
    cancelActiveUse();
    if (playerEntity_ && playerEntity_->spectator)
      return;
    const auto held = inventory_[selectedSlot_];
    const auto offhand = inventory_[40];
    setSlot(selectedSlot_, offhand);
    setSlot(40, held);
    if (playerEntity_ && held != offhand) {
      world_->broadcastEntityEventToTrackingOnly(*playerEntity_,
                                                 EntityEvent::SwapHands);
    }
  } else if (action == 7) {
    // Protocol 775 ServerboundPlayerActionPacket.Action.STAB (26.1 spear piercing attack).
    if (playerEntity_ && !playerEntity_->spectator) {
      playerEntity_->performPiercingAttack(*world_, EquipmentSlot::MainHand);
    }
  } else if (action == 3 || action == 4) {
    if (playerEntity_ ? playerEntity_->isSpectator() : gameMode_ == 3)
      return;
    if (activeUse_ && activeUse_->handSlot == selectedSlot_)
      cancelActiveUse();
    auto item = inventory_[selectedSlot_];
    if (!item.empty() && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                              chunkCoord(position_.z))) {
      int count = action == 3 ? item.count : 1;
      ItemStack dropped = item;
      dropped.count = count;
      dropFromHand(dropped);
      item.count -= count;
      setSlot(selectedSlot_, item.count > 0 ? std::move(item) : ItemStack{});
    }
  } else if (diagnostic) {
    diagnostic("TODO: unsupported player action");
  }
}

void Session::useItemOn(Reader &in) {
  const int hand = in.varInt();
  const Pos clicked = in.position();
  const int faceId = in.varInt();
  const float hitX = in.f32(), hitY = in.f32(), hitZ = in.f32();
  const bool inside = in.bool_();
  (void)in.bool_();
  const int sequence = in.varInt();
  if (hand < 0 || hand > 1 || faceId < 0 || faceId > 5 || !in.empty() ||
      sequence < 0 || !std::isfinite(hitX) || !std::isfinite(hitY) ||
      !std::isfinite(hitZ) || std::abs(hitX - .5) > 1.0000001 ||
      std::abs(hitY - .5) > 1.0000001 || std::abs(hitZ - .5) > 1.0000001)
    throw ProtocolError("invalid block hit");
  const Direction face = static_cast<Direction>(faceId);
  const auto old = world_->getBlock(clicked);
  const int handSlot = hand ? 40 : selectedSlot_;
  ItemStack held = inventory_[handSlot];
  const bool clickedReplaceable =
      canReplaceForPlacement(old, held, hitY, face, true, sneaking_);
  const Pos target = clickedReplaceable ? clicked : clicked.relative(face);
  const bool creativeMode = !playerEntity_ || playerEntity_->creative;
  if (canInteract(clicked) && isUnderSpawnProtection(clicked)) {
    sendSpawnProtectionMessage(clicked);
    sendBlockUpdate(clicked);
    sendBlockUpdate(target);
    acknowledge(sequence);
    return;
  }
  const bool spectatorMode =
      playerEntity_ ? playerEntity_->spectator : (gameMode_ == 3);
  if (spectatorMode) {
    // Matches 26.1 ServerPlayerGameMode.useItemOn (ServerPlayerGameMode.java:350-358):
    // spectators skip all block/item mutation callbacks and may only open menu/container blocks.
    if (canInteract(clicked)) {
      if (old.is(Blocks::LECTERN)) {
        if (propertyValue(old, PropertyKind::HasBook, 0) != 0)
          openLecternScreen(clicked);
      } else if (old.is(Blocks::ENCHANTING_TABLE) ||
                 old.is(Blocks::CRAFTING_TABLE) || old.is(Blocks::ANVIL) ||
                 old.is(Blocks::CHIPPED_ANVIL) ||
                 old.is(Blocks::DAMAGED_ANVIL) || old.is(Blocks::GRINDSTONE) ||
                 old.is(Blocks::STONECUTTER) ||
                 old.is(Blocks::SMITHING_TABLE) || old.is(Blocks::LOOM) ||
                 old.is(Blocks::CARTOGRAPHY_TABLE) ||
                 old.is(Blocks::BEACON) ||
                 blockEntityTypeDesc(blockEntityTypeForBlock(old))
                     .isContainer()) {
        closeEnderOrLecternContainer(false);
        openContainerScreen(clicked, old);
      }
    }
    sendBlockUpdate(clicked);
    sendBlockUpdate(target);
    acknowledge(sequence);
    return;
  }
#ifdef TUFF_CARPET
  if (carpet::flippinCactus && hand == 0 && held.id() == "minecraft:cactus" &&
      playerEntity_ && playerEntity_->mayBuild && canInteract(clicked)) {
    const auto rotated = carpet::cactusRotation(old, face, hitX, hitY, hitZ);
    if (rotated != old && world_->setBlock(clicked, rotated, 2 | 16)) {
      sendBlockUpdate(clicked);
      acknowledge(sequence);
      return;
    }
  }
#endif
  bool itemUseFailed = false;
  const auto tryItemUseOn = [&](Pos usePos) -> bool {
    if (held.empty() || !canInteract(usePos))
      return false;
    if (playerEntity_ && playerEntity_->isItemOnCooldown(held)) {
      itemUseFailed = true;
      return false;
    }
    ItemUseOnParams params;
    params.clickedPos = usePos;
    params.clickedFace = face;
    params.clickLocation = {usePos.x + hitX, usePos.y + hitY, usePos.z + hitZ};
    params.horizontalFacing = horizontal(yaw_);
    params.playerYaw = yaw_;
    params.playerPitch = pitch_;
    params.creative = creativeMode;
    params.secondaryActive = sneaking_;
    params.mainHand = (hand == 0);
    params.offhandBlocksAttacks =
        itemHasComponent(inventory_[40], "minecraft:blocks_attacks");
    params.player = playerEntity_.get();
    params.callerTicksUse = true;
    ItemStack updatedHeld = held;
    const ItemUseResult res = useItemOnBlock(*world_, updatedHeld, params);
    if (res.outcome == InteractionOutcome::Fail)
      itemUseFailed = true;
    if (!res.consumesAction())
      return false;
    if (updatedHeld != held) {
      setSlot(handSlot, std::move(updatedHeld));
    }
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
    if (res.useDurationTicks > 0 && !activeUse_) {
      activeUse_ = ActiveItemUse{handSlot, connectionTicks_, std::string(held.id()),
                                 res.useDurationTicks, false};
      setLivingUseFlags(true, hand == 1);
    }
    if (res.serverSwing && playerEntity_ && !playerEntity_->isRemoved()) {
      const std::uint8_t action = hand == 0 ? 0 : 3;
      const int playerId = playerEntity_->id;
      if (world_->observers().entityAnimateObserver)
        world_->observers().entityAnimateObserver(playerId, action);
      // sendAnimate filters the local player for client-initiated swings.
      Writer animation;
      animation.varInt(playerId);
      animation.u8(action);
      packet(data_.playClientbound.animate, std::move(animation));
    }
    return true;
  };
  bool blockConsumed = false;
  // ServerPlayerGameMode.useItemOn: sneaking only bypasses block interaction when
  // either hand holds an item.
  const bool suppressBlockUse =
      sneaking_ &&
      (!inventory_[selectedSlot_].empty() || !inventory_[40].empty());
  const bool bypassBrushableBlockUse =
      !held.empty() && held.item() &&
      held.item()->behavior() == ItemBehaviorKind::Brush &&
      old.block().blockEntityType() == BlockEntityType::BrushableBlock;
  const bool useEggOnSpawner = held.item() &&
      held.item()->behavior() == ItemBehaviorKind::SpawnEgg &&
      (old.block().blockEntityType() == BlockEntityType::MobSpawner ||
       old.block().blockEntityType() == BlockEntityType::TrialSpawner);
  if (canInteract(clicked) && !suppressBlockUse && !bypassBrushableBlockUse &&
      !useEggOnSpawner) {
    bool consumeHeld = false;
    int consumeCount = 0;
    BlockUseContext useCtx;
    useCtx.playerHorizontalFacing = horizontal(yaw_);
    useCtx.playerYaw = yaw_;
    useCtx.playerPitch = pitch_;
    useCtx.clickedFace = face;
    useCtx.hitX = hitX;
    useCtx.hitY = hitY;
    useCtx.hitZ = hitZ;
    useCtx.sneaking = sneaking_;
    useCtx.creative = creativeMode;
    useCtx.permissionLevel = options_.commandPermissionLevel;
    useCtx.heldItem = held.empty() ? nullptr : &held;
    useCtx.consumeHeldItem = &consumeHeld;
    useCtx.consumeHeldCount = &consumeCount;
    useCtx.sourceEntity = playerEntity_.get();
    useCtx.userData = this;
    useCtx.openContainer = [](void *ud, Pos p, const BlockState &s) {
      auto *self = static_cast<Session *>(ud);
      if (s.is(Blocks::ENDER_CHEST)) {
        self->openEnderChestScreen(p);
      } else if (s.is(Blocks::LECTERN)) {
        self->openLecternScreen(p);
      } else {
        if (auto cont = self->world_->containerEntity(p);
            cont && !cont->canUnlock(self->inventory_[self->selectedSlot_],
                                     self->playerEntity_ &&
                                         self->playerEntity_->spectator)) {
          self->sendSystemChat("Container is locked!");
          return;
        }
        self->closeEnderOrLecternContainer(false);
        self->openContainerScreen(p, s);
      }
    };
    useCtx.sleepInBed = [](void *ud, Pos p) {
      auto *self = static_cast<Session *>(ud);
      (void)self->trySleepInBed(p);
    };
    useCtx.selectedHotbarSlot = selectedSlot_;
    useCtx.getHotbarSlot = [this](int slot) -> ItemStack {
      if ((slot < 0 || slot > 8) && slot != 40)
        return {};
      return inventory_[slot];
    };
    useCtx.setHotbarSlot = [this](int slot, ItemStack stack) {
      if ((slot < 0 || slot > 8) && slot != 40)
        return;
      setSlot(slot, std::move(stack));
    };
    useCtx.giveItem = [this](const ItemStack &stack) -> bool {
      if (stack.empty())
        return true;
      ItemStack rem = stack;
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        if (!inventory_[i].empty() &&
            inventory_[i].isSameItemSameComponents(rem) &&
            inventory_[i].count < inventory_[i].maxStackSize()) {
          const int add = std::min(
              rem.count, inventory_[i].maxStackSize() - inventory_[i].count);
          ItemStack updated = inventory_[i];
          updated.count += add;
          setSlot(i, std::move(updated));
          rem.count -= add;
        }
      }
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        if (inventory_[i].empty()) {
          const int take = std::min(rem.count, rem.maxStackSize());
          ItemStack placed = rem;
          placed.count = take;
          setSlot(i, std::move(placed));
          rem.count -= take;
        }
      }
      return rem.empty();
    };
    const BlockEntityType oldBeType = old.block().blockEntityType();
    const bool filteredText =
        playerEntity_ ? playerEntity_->isTextFilteringEnabled()
                      : textFilteringEnabled_;
    const bool chainWallHangingSign =
        oldBeType == BlockEntityType::HangingSign &&
        wallHangingSignShouldChain(*world_, clicked, old, playerEntity_.get(),
                                   held, face, filteredText);
    bool usedItemOn = false;
    if (chainWallHangingSign) {
      // WallHangingSignBlock.useItemOn returns InteractionResult.PASS directly
      // (bypassing both SignBlock.useItemOn and SignBlock.useWithoutItem) so
      // block placement chains another hanging sign.
    } else if (oldBeType == BlockEntityType::Shelf) {
      usedItemOn =
          shelfUseItemOnHand(*world_, clicked, old, useCtx, hand == 1);
    } else if (oldBeType == BlockEntityType::Beehive) {
      if (hand == 1 && playerEntity_)
        syncHeldEquipment();
      usedItemOn =
          beehiveUseItemOnHand(*world_, clicked, old, useCtx, hand == 1);
      if (usedItemOn && hand == 1 && playerEntity_) {
        const ItemStack afterOffhand = playerEntity_->getInventoryItem(40);
        if (afterOffhand != inventory_[40])
          setSlot(40, afterOffhand);
      }
    } else if (old.block().isCauldron()) {
      usedItemOn =
          cauldronUseItemOnHand(*world_, clicked, old, useCtx, hand == 1);
    } else {
      usedItemOn = old.block().useItemOn(*world_, clicked, old, useCtx);
    }
    if (usedItemOn && (consumeHeld || consumeCount > 0) &&
        !creativeMode && !held.empty()) {
      const int deduct = consumeCount > 0 ? consumeCount : 1;
      ItemStack nextHeld = held;
      nextHeld.count = std::max(0, nextHeld.count - deduct);
      setSlot(handSlot,
              nextHeld.count > 0 ? std::move(nextHeld) : ItemStack{});
    }
    const bool mayBuildHere =
        playerEntity_ ? playerEntity_->mayBuild
                      : (gameMode_ == 0 || gameMode_ == 1);
    // The legacy block callbacks only report consumption. Translate the
    // explicit PASS cases before applying the default block fallback.
    InteractionOutcome blockItemOutcome = InteractionOutcome::TryWithEmptyHand;
    if (usedItemOn) {
      blockItemOutcome = InteractionOutcome::Success;
    } else if (chainWallHangingSign ||
               (old.is(Blocks::NOTE_BLOCK) && face == Direction::Up &&
                held.item() &&
                itemHasTag(*held.item(), "minecraft:noteblock_top_instruments")
                    .value_or(false)) ||
               (old.block().isCandleCake() &&
                (held.is(Items::FLINT_AND_STEEL) ||
                 held.is(Items::FIRE_CHARGE))) ||
               (oldBeType == BlockEntityType::CopperGolemStatue &&
                held.item() &&
                itemHasTag(*held.item(), "minecraft:axes").value_or(false)) ||
               (old.is(Blocks::RESPAWN_ANCHOR) && hand == 0 &&
                inventory_[40].is(Items::GLOWSTONE) &&
                propertyValue(old, PropertyKind::Charges, 0) < 4) ||
               (oldBeType == BlockEntityType::Lectern &&
                propertyValue(old, PropertyKind::HasBook, 0) == 0 &&
                (held.empty() ||
                 itemHasTag(held.id(), "minecraft:lectern_books")
                     .value_or(false))) ||
               (oldBeType == BlockEntityType::DecoratedPot &&
                !decoratedPotEntityAt(*world_, clicked))) {
      blockItemOutcome = InteractionOutcome::Pass;
    }
    bool callUseWithoutItem =
        hand == 0 && blockItemOutcome == InteractionOutcome::TryWithEmptyHand;
    if (callUseWithoutItem &&
        (oldBeType == BlockEntityType::CommandBlock ||
         oldBeType == BlockEntityType::StructureBlock ||
         oldBeType == BlockEntityType::Jigsaw ||
         oldBeType == BlockEntityType::TestBlock ||
         oldBeType == BlockEntityType::TestInstanceBlock) &&
        !canUseGameMasterBlocks()) {
      callUseWithoutItem = false;
    }
    if (callUseWithoutItem && !mayBuildHere &&
        (old.is(Blocks::REDSTONE_WIRE) || old.is(Blocks::REPEATER) ||
         old.is(Blocks::COMPARATOR))) {
      callUseWithoutItem = false;
    }
    std::shared_ptr<SignBlockEntity> signBeforeUse;
    if (callUseWithoutItem && SignBlockEntity::matchesType(oldBeType)) {
      signBeforeUse = world_->getBlockEntity<SignBlockEntity>(clicked);
      if (signBeforeUse && !signBeforeUse->isWaxed && !mayBuildHere) {
        const Vec3 playerPos =
            playerEntity_ ? playerEntity_->position : position_;
        const bool isFront = signIsFacingFront(clicked, old, playerPos);
        if (!signHasClickCommands(*signBeforeUse, isFront, filteredText))
          callUseWithoutItem = false;
      }
    }
    const bool usedWithoutItem =
        callUseWithoutItem &&
        old.block().useWithoutItem(*world_, clicked, old, useCtx);
    blockConsumed = usedItemOn || usedWithoutItem;
    if (usedWithoutItem && signBeforeUse && !signBeforeUse->isWaxed) {
      tryOpenSignEditorAfterUse(clicked, old);
      trackSignEditor(*world_, signBeforeUse);
    }
  }
  const Item *heldItemDef = held.empty() ? nullptr : held.item();
  const bool hasBlockToPlace =
      heldItemDef && !heldItemDef->primaryBlockName().empty();
  const bool mayBuild =
      playerEntity_ ? playerEntity_->mayBuild : (gameMode_ == 0 || gameMode_ == 1);
  const bool canPlaceByMode =
      !spectatorMode &&
      (mayBuild || adventurePredicateAllows(*world_, clicked, held,
                                            "minecraft:can_place_on"));
  Pos notifyTarget = target;
  if (blockConsumed) {
    // Handled via Block::useItemOn / Block::useWithoutItem.
  } else if (!canPlaceByMode) {
    // Spectator or Adventure mode without matching can_place_on predicate.
  } else if (canInteract(clicked) && tryItemUseOn(clicked)) {
    // Handled via 26.1 Item::useOn (Axe, Shovel, Hoe, Honeycomb, FlintAndSteel,
    // FireCharge, BoneMeal, Minecart, ArmorStand, ItemFrame, EndCrystal,
    // SolidBucket).
  } else if (itemUseFailed || !hasBlockToPlace) {
    // Non-block items (or explicit Fail from Item::useOn) do not fall through
    // into block placement.
  } else if (canInteract(clicked) && !held.empty() && isBucketItem(held.id())) {
    // BucketItem uses server-side raycast on use_item, not block placement.
  } else if (canInteract(clicked) && canInteract(target) && !held.empty() &&
             canReplaceForPlacement(world_->getBlock(target), held, hitY, face,
                                    clickedReplaceable, sneaking_)) {
    const std::string placeBlockId(placementBlockNameForItem(held.id()));
    if (isSupportedBlock(placeBlockId) && placeBlockId != "minecraft:air" &&
        placeBlockId != "minecraft:water" && placeBlockId != "minecraft:lava") {
      BlockPlaceContext placeCtx;
      placeCtx.clickedPos = clicked;
      placeCtx.targetPos = target;
      placeCtx.clickedFace = face;
      placeCtx.horizontalFacing = horizontal(yaw_);
      placeCtx.playerYaw = yaw_;
      placeCtx.playerPitch = pitch_;
      placeCtx.hitX = hitX;
      placeCtx.hitY = hitY;
      placeCtx.hitZ = hitZ;
      placeCtx.sneaking = sneaking_;
      placeCtx.replacingClickedOnBlock = clickedReplaceable;
      placeCtx.heldItem = &held;
      placeCtx.sourceEntity = playerEntity_.get();
      const Block &placeBlock = blockByName(placeBlockId);
      bool placementContextValid = true;
      bool mustSurvive = true;
      if (placeBlock.is(Blocks::SCAFFOLDING)) {
        // Matches ScaffoldingBlockItem.updatePlacementContext / mustSurvive
        // (ScaffoldingBlockItem.java:21-70).
        mustSurvive = false;
        const Pos startPos = placeCtx.targetPos;
        const BlockState startState = world_->getBlock(startPos);
        if (!startState.is(Blocks::SCAFFOLDING)) {
          if (!Blocks::SCAFFOLDING.canSurvive(
                  *world_, startPos, Blocks::SCAFFOLDING.defaultState())) {
            placementContextValid = false;
          }
        } else {
          const Direction scanDir =
              sneaking_
                  ? (inside ? opposite(face) : face)
                  : (face == Direction::Up ? horizontal(yaw_) : Direction::Up);
          const int stepX = scanDir == Direction::East
                                ? 1
                                : (scanDir == Direction::West ? -1 : 0);
          const int stepY = scanDir == Direction::Up
                                ? 1
                                : (scanDir == Direction::Down ? -1 : 0);
          const int stepZ = scanDir == Direction::South
                                ? 1
                                : (scanDir == Direction::North ? -1 : 0);
          int horizontalDistance = 0;
          Pos scanPos = startPos.relative(scanDir);
          placementContextValid = false;
          while (horizontalDistance < 7) {
            if (scanPos.y < world_->minY() || scanPos.y >= world_->maxY() ||
                !world_->isLoaded(scanPos) ||
                !world_->worldBorder().isWithinBounds(scanPos)) {
              break;
            }
            const BlockState scanState = world_->getBlock(scanPos);
            if (!scanState.is(Blocks::SCAFFOLDING)) {
              if (canReplaceForPlacement(scanState, held, hitY, face,
                                         clickedReplaceable, sneaking_)) {
                placeCtx.clickedPos = scanPos;
                placeCtx.targetPos = scanPos;
                placeCtx.clickedFace = scanDir;
                placeCtx.hitX = 0.5 + stepX * 0.5;
                placeCtx.hitY = 0.5 + stepY * 0.5;
                placeCtx.hitZ = 0.5 + stepZ * 0.5;
                placeCtx.replacingClickedOnBlock = true;
                notifyTarget = scanPos;
                placementContextValid = true;
              }
              break;
            }
            scanPos = scanPos.relative(scanDir);
            if (scanDir != Direction::Up && scanDir != Direction::Down)
              ++horizontalDistance;
          }
        }
      }
      const Pos placeTarget = placeCtx.targetPos;
      auto placedState =
          placementContextValid
              ? placeBlock.getStateForPlacement(*world_, placeCtx)
              : std::nullopt;
      bool valid = placedState.has_value() &&
                   (!mustSurvive ||
                    placedState->block().canSurvive(*world_, placeTarget,
                                                    *placedState));
      if (valid) {
        BlockState state = *placedState;
        const bool selfSpectator = playerEntity_ && playerEntity_->isSpectator();
        const Aabb player =
            playerEntity_
                ? playerEntity_->boundingBox()
                : Aabb{position_.x - .3, position_.y, position_.z - .3,
                       position_.x + .3, position_.y + 1.8, position_.z + .3};
        const std::vector<Session *> peers = collectPeerSessions();
        const CollisionContext placeCollisionCtx =
            CollisionContext::placementContext(playerEntity_.get());
        for (const auto &box :
             collisionShape(*world_, placeTarget, state, placeCollisionCtx)) {
          const Aabb placed{placeTarget.x + box.x0 / 16,
                            placeTarget.y + box.y0 / 16,
                            placeTarget.z + box.z0 / 16,
                            placeTarget.x + box.x1 / 16,
                            placeTarget.y + box.y1 / 16,
                            placeTarget.z + box.z1 / 16};
          if (!selfSpectator && voxelPartIntersects(placed, player))
            valid = false;
          // CollisionGetter.isUnobstructed / EntityGetter.isUnobstructed (EntityGetter.java:33-48)
          for (Entity *entity : world_->entitiesIn(placed))
            if (entity && !entity->isRemoved() &&
                (entity->blocksBuilding || entity->isPlayer()) &&
                !entity->isSpectator() &&
                voxelPartIntersects(placed, entity->boundingBox()))
              valid = false;
          for (Session *peer : peers) {
            if (!peer || peer == this || &peer->world() != world_ ||
                peer->playerEntity() || peer->gameMode() == 3) {
              continue;
            }
            const Vec3 ppos = peer->playerPosition();
            const Aabb peerBox{ppos.x - 0.3, ppos.y, ppos.z - 0.3,
                               ppos.x + 0.3, ppos.y + 1.8, ppos.z + 0.3};
            if (voxelPartIntersects(placed, peerBox))
              valid = false;
          }
        }
        if (valid && !isAirState(state)) {
          int placeFlags = state.block().isBed() ? 26 : 11;
#ifdef TUFF_CARPET
          if (!carpet::interactionUpdates)
            placeFlags = carpet::quietFlags(placeFlags);
#endif
          if (world_->setBlock(placeTarget, state, placeFlags)) {
#ifdef TUFF_CARPET
            if (carpet::carpets && carpet::carpetAction && held.id().ends_with("_carpet") &&
                (held.id() != "minecraft:red_carpet" || options_.commandPermissionLevel >= 2)) {
              auto report = carpet::carpetAction(*world_, placeTarget, held.id());
              if (!report.empty())
                sendSystemChat(report);
            }
#endif
            BlockState installed = world_->getBlock(placeTarget);
            if (installed.sameBlock(state)) {
              // 1. BlockItem.updateBlockStateFromTag (BlockItem.java:70,118-130)
              BlockState modified = applyBlockStateComponent(installed, held);
              if (modified != installed) {
                world_->setBlock(placeTarget, modified, 2);
                installed = modified;
              }
              // 2. BlockItem.updateCustomBlockEntityTag (BlockItem.java:71,146-168)
              const BlockEntityType beType =
                  blockEntityTypeForBlock(installed);
              const bool wasAutoCmd =
                  beType == BlockEntityType::CommandBlock &&
                  commandBlockEntityAt(*world_, placeTarget) &&
                  commandBlockEntityAt(*world_, placeTarget)->automatic;
              const bool loadedCustomBeData = applyTypedBlockEntityData(
                  *world_, placeTarget, installed, held,
                  canUseGameMasterBlocks());
              if (loadedCustomBeData &&
                  beType == BlockEntityType::CommandBlock) {
                if (auto cmd = commandBlockEntityAt(*world_, placeTarget)) {
                  const bool nextAuto = cmd->automatic;
                  cmd->automatic = wasAutoCmd;
                  cmd->setAutomatic(*world_, placeTarget, nextAuto);
                }
              }
              // SignItem.updateCustomBlockEntityTag (SignItem.java:22-36):
              // open the sign editor iff updateCustomBlockEntityTag returns false.
              if (SignBlockEntity::matchesType(beType) && !loadedCustomBeData) {
                if (auto sign =
                        world_->getBlockEntity<SignBlockEntity>(placeTarget)) {
                  if (playerEntity_)
                    sign->playerWhoMayEdit = playerEntity_->uuid;
                  trackSignEditor(*world_, sign);
                  sendSignEditorPacket(placeTarget, true);
                }
              }
              if (loadedCustomBeData && installed.is(Blocks::LECTERN)) {
                if (auto lectern = lecternEntityAt(*world_, placeTarget);
                    lectern && lectern->hasBook()) {
                  lectern->resolveBookInWorld(*world_, placeTarget,
                                              playerEntity_.get());
                  if (propertyValue(installed, PropertyKind::HasBook, 0) == 0) {
                    installed =
                        installed.with(PropertyKind::HasBook, std::uint8_t{1});
                    world_->setBlock(placeTarget, installed, 2);
                  }
                  storageSetChanged(*world_, placeTarget,
                                    BlockEntityType::Lectern);
                }
              }
              // 3. BlockItem.updateBlockEntityComponents (BlockItem.java:72,98-104)
              if (beType != BlockEntityType::Unknown && held.components &&
                  !held.components->empty()) {
                if (isContainerBlockEntityType(beType))
                  ensureContainerBlockEntity(*world_, placeTarget, installed);
                else
                  world_->ensureBlockEntity(placeTarget, installed);
                if (auto be = world_->getBlockEntity(placeTarget)) {
                  applyItemComponentsToBlockEntity(*be, held);
                  if (auto *cont =
                          blockEntityCast<ContainerBlockEntity>(be.get())) {
                    cont->setChanged(*world_);
                    world_->notifyBlockEntityUpdate(placeTarget);
                  } else if (auto *beehive =
                                 blockEntityCast<BeehiveBlockEntity>(
                                     be.get())) {
                    // BeehiveBlockEntity.setChanged (BeehiveBlockEntity.java:95-114):
                    // evacuates bees immediately if FireBlock is in 3x3x3 neighborhood.
                    beehive->setChanged(*world_, placeTarget);
                  } else {
                    storageSetChanged(*world_, placeTarget, be->type);
                  }
                }
              }
              if (installed.is(Blocks::DECORATED_POT) && held.components) {
                if (const nbt::Tag *pd =
                        held.components->getExtra(ComponentId::PotDecorations);
                    pd && pd->isList()) {
                  world_->ensureBlockEntity(placeTarget, installed);
                  if (auto pot = decoratedPotEntityAt(*world_, placeTarget)) {
                    const auto &list = pd->asList();
                    for (std::size_t idx = 0;
                         idx < DecoratedPotBlockEntity::kSides; ++idx) {
                      if (idx < list.size() && list[idx].isString() &&
                          !list[idx].asString().empty()) {
                        pot->sherds[idx] = list[idx].asString();
                      } else {
                        pot->sherds[idx] = "minecraft:brick";
                      }
                    }
                    pot->hasSherds = !pot->decorationsEmpty();
                    storageSetChanged(*world_, placeTarget,
                                      BlockEntityType::DecoratedPot);
                  }
                }
              }
              // 4. Block.setPlacedBy (BlockItem.java:73)
              // JukeboxBlock.setPlacedBy (JukeboxBlock.java:45-50)
              if (installed.is(Blocks::JUKEBOX)) {
                if (auto jb = jukeboxEntityAt(*world_, placeTarget);
                    jb && !jb->item.empty()) {
                  if (propertyValue(installed, PropertyKind::HasRecord, 0) == 0) {
                    installed = installed.with("has_record", "true");
                    world_->setBlock(placeTarget, installed, 2);
                  }
                  jb->cachedState = installed;
                  storageSetChanged(*world_, placeTarget,
                                    BlockEntityType::Jukebox);
                }
              }
              // StructureBlock.setPlacedBy (StructureBlock.java:53-62)
              if (installed.is(Blocks::STRUCTURE_BLOCK) && playerEntity_) {
                world_->ensureBlockEntity(placeTarget, installed);
                if (auto sb = structureBlockEntityAt(*world_, placeTarget)) {
                  sb->author = playerEntity_->username;
                  storageSetChanged(*world_, placeTarget,
                                    BlockEntityType::StructureBlock);
                }
              }
              installed.block().setPlacedBy(*world_, placeTarget, installed);
              if (progression_) {
                if (playerEntity_)
                  progression_->onBlockPlaced(installed, *playerEntity_,
                                              &world_->tagBundle());
                else
                  progression_->onBlockPlaced(installed.name(),
                                              &world_->tagBundle());
              }
            }
            world_->gameEvent(
                GameEventId::BlockPlace, placeTarget,
                GameEventContext::of(playerEntity_.get(), installed));
            if (!creativeMode) {
              ItemStack nextHeld = held;
              --nextHeld.count;
              setSlot(handSlot, nextHeld.count > 0 ? nextHeld : ItemStack{});
            }
          }
        }
      }
      // TODO: exact Mth trigonometric lookup ties, replaceable-by-item
      // predicates and arbitrary items. Never force-load a chunk on placement.
    } else if (diagnostic) {
      diagnostic("TODO: unsupported placement item");
    }
  }
  sendBlockUpdate(clicked);
  sendBlockUpdate(target);
  if (notifyTarget != target && notifyTarget != clicked)
    sendBlockUpdate(notifyTarget);
  acknowledge(sequence);
}

void Session::useItem(Reader &in) {
  const int hand = in.varInt();
  const int sequence = in.varInt();
  const float yaw = in.f32();
  const float pitch = in.f32();
  if (hand < 0 || hand > 1 || sequence < 0 || !in.empty() ||
      !std::isfinite(yaw) || !std::isfinite(pitch))
    throw ProtocolError("invalid item use");
  yaw_ = yaw;
  pitch_ = pitch;
  const int handSlot = hand ? 40 : selectedSlot_;
  const auto held = inventory_[handSlot];
  if (!held.empty() && !teleportPending_ &&
      (!playerEntity_ || !playerEntity_->spectator)) {
    const Item *heldDef = held.item();
    ItemUseParams params;
    params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
    params.yaw = yaw_;
    params.pitch = pitch_;
    params.creative = !playerEntity_ || playerEntity_->creative;
    params.sneaking = sneaking_;
    params.mainHand = (hand == 0);
    params.reach = playerEntity_ ? playerEntity_->blockInteractionRange() : 5.0;
    params.player = playerEntity_.get();
    params.callerTicksUse = true;
    params.canVisitBlock = [&](Pos p) {
      return world_->isLoaded(p) && hasChunk(p);
    };
    params.canInteract = [&](Pos p) { return canInteract(p); };
    std::set<int> mapIdsBefore;
    if (heldDef == &Items::MAP) {
      for (const ItemStack &slotItem : inventory_) {
        if (slotItem.is(Items::FILLED_MAP) && slotItem.components) {
          if (const auto *mid = slotItem.components->get<ComponentId::MapId>())
            mapIdsBefore.insert(*mid);
        }
      }
    }
    std::optional<int> createdMapId;
    params.creativeGiveItem = [&](const ItemStack &filled) {
      if (filled.is(Items::FILLED_MAP) && filled.components) {
        if (const auto *mid = filled.components->get<ComponentId::MapId>())
          createdMapId = *mid;
      }
      bool present = inventory_[40].isSameItemSameComponents(filled);
      for (int i = 0; i <= 35 && !present; ++i)
        present = inventory_[i].isSameItemSameComponents(filled);
      if (!present) {
        for (int i = 0; i <= 35; ++i) {
          if (inventory_[i].empty()) {
            setSlot(i, filled);
            break;
          }
        }
      }
    };
    params.findOrConsumeProjectile = [&](bool consume) {
      return findOrConsumeArrow(consume);
    };
    std::vector<std::string> knowledgeBookRecipes;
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
    const ItemUseResult res = useItemInAir(*world_, updated, params);
    // Matches Java 26.1 KnowledgeBookItem.use (KnowledgeBookItem.java:26-53):
    // knowledge books consume 1 item in Survival BEFORE recipe validation, so
    // commit the consumed stack even when useItemInAir returns Fail.
    if (updated != held &&
        (res.consumesAction() || heldDef == &Items::KNOWLEDGE_BOOK)) {
      setSlot(handSlot, std::move(updated));
    }
    if (res.consumesAction()) {
      if (heldDef == &Items::KNOWLEDGE_BOOK &&
          res.outcome == InteractionOutcome::Success && progression_) {
        (void)progression_->awardRecipes(knowledgeBookRecipes,
                                         /*queueForDirtyFlush=*/true);
        progression_->stats().increment(StatCategory::Used,
                                        "minecraft:knowledge_book", 1);
        for (const Bytes &frameBytes : progression_->flushDirtyFrames(
                 data_, world_->rules.showAdvancementMessages)) {
          sendSyncedPacket(frameBytes);
        }
      }
      if (heldDef &&
          (heldDef->behavior() == ItemBehaviorKind::WritableBook ||
           heldDef->behavior() == ItemBehaviorKind::WrittenBook)) {
        Writer ob;
        ob.varInt(hand);
        send("open_book", std::move(ob));
      }
      if (heldDef == &Items::MAP) {
        if (inventory_[handSlot].is(Items::FILLED_MAP) &&
            inventory_[handSlot].components &&
            inventory_[handSlot].components->get<ComponentId::MapId>()) {
          createdMapId = *inventory_[handSlot].components->get<ComponentId::MapId>();
        } else if (!createdMapId) {
          for (int i = 0; i <= 40; ++i) {
            const ItemStack &s = inventory_[i];
            const auto *mid = s.components
                                  ? s.components->get<ComponentId::MapId>()
                                  : nullptr;
            if (s.is(Items::FILLED_MAP) && mid && !mapIdsBefore.contains(*mid)) {
              createdMapId = *mid;
              break;
            }
          }
        }
        if (createdMapId) {
          if (const MapItemSavedData *mapData =
                  world_->getMapData(*createdMapId)) {
            sendMapItemData(*createdMapId, *mapData);
          }
        }
      }
      const auto kind = heldDef->behavior();
      const bool chargeAndRelease = res.outcome == InteractionOutcome::Consume &&
          (kind == ItemBehaviorKind::Bow || kind == ItemBehaviorKind::Trident);
      if (!activeUse_ && (res.useDurationTicks > 0 || chargeAndRelease)) {
        const bool consumable = !heldDef->behaviours().use && itemIsConsumable(held);
        const auto startTick = chargeAndRelease ? world_->gameTime() : connectionTicks_;
        activeUse_ = ActiveItemUse{handSlot, startTick, std::string(held.id()),
                                   res.useDurationTicks, consumable};
        setLivingUseFlags(true, hand == 1);
      }
    }
    if (playerEntity_ && !playerEntity_->isRemoved() &&
        (playerEntity_->position - position_).lengthSqr() > 1.0e-6) {
      position_ = playerEntity_->position;
      teleportPending_ = true;
      ++pendingTeleportId_;
      Writer tp;
      tp.varInt(pendingTeleportId_);
      positionPacket(tp, position_, {}, yaw_, pitch_);
      send("player_position", std::move(tp));
    }
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
  }
  acknowledge(sequence);
}

void Session::sendOverlayTranslation(std::string_view key) {
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  nbtTranslate(out, std::string(key), {});
  out.bool_(true); // overlay = true
  send("system_chat", std::move(out));
}

void Session::setLivingUseFlags(bool active, bool offHand) {
  if (!playerEntity_)
    return;
  std::int8_t flags = playerEntity_->entityData().get<std::int8_t>(
      LivingEntity::kDataLivingFlagsId);
  if (active) {
    flags = static_cast<std::int8_t>(flags | LivingEntity::kLivingFlagIsUsing);
    if (offHand)
      flags = static_cast<std::int8_t>(flags | LivingEntity::kLivingFlagOffHand);
    else
      flags = static_cast<std::int8_t>(flags & ~LivingEntity::kLivingFlagOffHand);
  } else {
    flags = static_cast<std::int8_t>(
        flags & ~(LivingEntity::kLivingFlagIsUsing |
                  LivingEntity::kLivingFlagOffHand));
  }
  playerEntity_->entityData().set(LivingEntity::kDataLivingFlagsId, flags);
}

void Session::cancelActiveUse() {
  activeUse_.reset();
  if (playerEntity_)
    playerEntity_->stopUsingItem();
  setLivingUseFlags(false, false);
}

bool Session::trySleepInBed(Pos bedPos) {
  if (!playerEntity_ || !world_ || !playerEntity_->isAlive() ||
      playerEntity_->isSpectator() || playerEntity_->isSleeping()) {
    return false;
  }
  BlockState state = world_->getBlock(bedPos);
  if (!state.block().isBed())
    return false;
  Direction facing = directionFromString(state.getView("facing", "north"));
  if (state.getView("part", "foot") != "head") {
    bedPos = bedPos.relative(facing);
    state = world_->getBlock(bedPos);
    if (!state.block().isBed() || state.getView("part", "foot") != "head")
      return false;
    facing = directionFromString(state.getView("facing", "north"));
  }

  if (!world_->dimension().bedWorks) {
    world_->removeBlock(bedPos);
    sendBlockUpdate(bedPos);
    const Pos footPos = bedPos.relative(opposite(facing));
    if (world_->getBlock(footPos).block().isBed()) {
      world_->removeBlock(footPos);
      sendBlockUpdate(footPos);
    }
    DamageSource dmg = DamageSource::fromKind(DamageKind::Explosion);
    dmg.isExplosion = true;
    world_->explode(nullptr,
                    {static_cast<double>(bedPos.x) + 0.5,
                     static_cast<double>(bedPos.y) + 0.5,
                     static_cast<double>(bedPos.z) + 0.5},
                    5.0f, true, &dmg, ExplosionInteraction::Block);
    return true;
  }

  if (propertyValue(state, PropertyKind::Occupied, 0) != 0) {
    bool kickedVillager = false;
    for (const auto &e : world_->entities) {
      if (e && e->typeName() == "minecraft:villager") {
        if (auto *living = dynamic_cast<LivingEntity *>(e.get());
            living && living->isSleeping() && living->sleepingPos() == bedPos) {
          living->stopSleeping(*world_);
          kickedVillager = true;
          break;
        }
      }
    }
    if (!kickedVillager) {
      sendOverlayTranslation("block.minecraft.bed.occupied");
      return false;
    }
  }

  const bool spawnChanged =
      !playerEntity_->respawnPos || *playerEntity_->respawnPos != bedPos ||
      playerEntity_->respawnDimensionId != currentDimensionId_;
  // Matches 26.1 ServerPlayer.startSleepInBed (ServerPlayer.java:1190):
  // saves the player's current yaw and pitch with forced = false.
  playerEntity_->respawnPos = bedPos;
  playerEntity_->respawnDimensionId = currentDimensionId_;
  playerEntity_->respawnYaw = yaw_;
  playerEntity_->respawnPitch = pitch_;
  playerEntity_->respawnForced = false;
  if (spawnChanged) {
    Writer chat;
    nbtTranslate(chat, "block.minecraft.set_spawn", {});
    chat.bool_(false);
    send("system_chat", std::move(chat));
  }

  const std::int64_t rawTime =
      worldClocks_ ? worldClocks_->state(BuiltinWorldClock::Overworld).totalTicks
                   : world_->dayTime();
  const std::int64_t tod = ((rawTime % 24000) + 24000) % 24000;
  const bool canSleepTime =
      world_->isThundering() ||
      (world_->isRaining() ? (tod >= 12010 && tod <= 23991)
                           : (tod >= 12542 && tod <= 23459));
  if (!canSleepTime) {
    sendOverlayTranslation("block.minecraft.bed.no_sleep");
    return false;
  }

  if (!playerEntity_->creative) {
    const Vec3 bedCenter{static_cast<double>(bedPos.x) + 0.5,
                         static_cast<double>(bedPos.y),
                         static_cast<double>(bedPos.z) + 0.5};
    const Aabb monsterBox{bedCenter.x - 8.0, bedCenter.y - 5.0,
                          bedCenter.z - 8.0, bedCenter.x + 8.0,
                          bedCenter.y + 5.0, bedCenter.z + 8.0};
    for (Entity *e : world_->entitiesIn(monsterBox)) {
      if (e && e->isAlive() && dynamic_cast<const Monster *>(e)) {
        sendOverlayTranslation("block.minecraft.bed.not_safe");
        return false;
      }
    }
  }

  if (!playerEntity_->sleepInBedAt(*world_, bedPos))
    return false;
  position_ = playerEntity_->position;
  wasSleeping_ = true;
  sendBlockUpdate(bedPos);
  return true;
}

} // namespace tuff::net
