#include "tuff/world/block/entity/block_entity.hpp"
#include "world/gameplay_bindings.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/test_block_entities.hpp"
#include "storage_entities_detail.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "sculk_entities_detail.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {
namespace {
const detail::GameplayBindingsAutoRegister kGameplayBindings;
} // namespace

namespace detail {
const nbt::Tag &itemPrototypeData();
} // namespace detail

// 编译期验证：所有 BlockEntity 基类及 concrete 子类均无虚表（zero vtable / RTTI）。
static_assert(!std::is_polymorphic_v<BlockEntity>);
static_assert(!std::is_polymorphic_v<PistonMovingBlockEntity>);
static_assert(!std::is_polymorphic_v<ContainerBlockEntity>);
static_assert(!std::is_polymorphic_v<ChestBlockEntity>);
static_assert(!std::is_polymorphic_v<BarrelBlockEntity>);
static_assert(!std::is_polymorphic_v<DispenserBlockEntity>);
static_assert(!std::is_polymorphic_v<HopperBlockEntity>);
static_assert(!std::is_polymorphic_v<ShulkerBoxBlockEntity>);
static_assert(!std::is_polymorphic_v<AbstractFurnaceBlockEntity>);
static_assert(!std::is_polymorphic_v<ComparatorBlockEntity>);
static_assert(!std::is_polymorphic_v<UnknownBlockEntity>);

namespace {

void setCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  if (!compound.isCompound())
    compound = nbt::Tag::makeCompound();
  compound.put(std::move(key), std::move(value));
}

nbt::Tag makeIntTag(std::uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}

nbt::Tag makeFloatTag(float value) {
  return nbt::Tag::makeFloat(value);
}

nbt::Tag makeStringTag(std::string value) {
  return nbt::Tag::makeString(value);
}

void setPosFields(nbt::Tag &out, Pos pos) {
  setCompoundField(out, "x", makeIntTag(3, pos.x));
  setCompoundField(out, "y", makeIntTag(3, pos.y));
  setCompoundField(out, "z", makeIntTag(3, pos.z));
}

nbt::Tag encodeBlockStateTag(const BlockState &state) {
  nbt::Tag tag = nbt::Tag::makeCompound();
  const BlockState effective = state.isAir() ? airState() : state;
  setCompoundField(
      tag, "Name",
      makeStringTag(effective.isAir() ? "minecraft:air" : effective.name()));
  const auto props = effective.properties();
  if (!props.empty()) {
    nbt::Tag ptag = nbt::Tag::makeCompound();
    for (const auto &[k, v] : props)
      setCompoundField(ptag, k, makeStringTag(v));
    setCompoundField(tag, "Properties", std::move(ptag));
  }
  return tag;
}

std::optional<BlockState> decodeBlockStateTag(const nbt::Tag &tag) {
  if (!tag.isCompound())
    return std::nullopt;
  const nbt::Tag *nameTag = tag.get("Name");
  if (!nameTag || !nameTag->isString() || nameTag->asStringView().empty())
    return std::nullopt;
  const Block *block = findBlockByName(nameTag->asStringView());
  if (!block || !block->supported())
    return std::nullopt;
  std::map<std::string, std::string> props;
  if (const nbt::Tag *ptag = tag.get("Properties")) {
    if (!ptag->isCompound())
      return std::nullopt;
    for (const auto &[k, v] : ptag->asCompound()) {
      if (!v.isString())
        return std::nullopt;
      props.emplace(k, v.asString());
    }
  }
  std::uint32_t variant = 0;
  if (!block->stateDefinition().variantOf(props, variant))
    return std::nullopt;
  return BlockState::fromId(block->firstState() + variant);
}

bool containsKey(std::span<const std::string_view> keys, std::string_view key) {
  for (std::string_view k : keys) {
    if (k == key)
      return true;
  }
  return false;
}

void captureExtraFields(BlockEntity &be, const nbt::Tag &src,
                        std::span<const std::string_view> knownKeys) {
  if (!src.isCompound() || src.asCompound().empty())
    return;
  auto appendExtra = [&](const std::string &key, const nbt::Tag &val) {
    if (key == "id" || key == "x" || key == "y" || key == "z" ||
        containsKey(knownKeys, key)) {
      return;
    }
    if (!be.extraNbt || !be.extraNbt->isCompound()) {
      be.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    }
    setCompoundField(*be.extraNbt, key, val);
  };
  for (const auto &[key, val] : src.asCompound())
    appendExtra(key, val);
}

constexpr std::array<std::string_view, 5> kPistonNbtFields{
    "blockState", "facing", "progress", "extending", "source"};
constexpr std::array<std::string_view, 4> kContainerNbtFields{
    "Items", "LootTable", "LootTableSeed", "lock"};
constexpr std::array<std::string_view, 5> kHopperNbtFields{
    "Items", "LootTable", "LootTableSeed", "TransferCooldown", "lock"};
constexpr std::array<std::string_view, 1> kComparatorNbtFields{
    "OutputSignal"};
constexpr std::array<std::string_view, 4> kBrewingStandNbtFields{
    "Items", "BrewTime", "Fuel", "lock"};
constexpr std::array<std::string_view, 7> kFurnaceNbtFields{
    "Items",
    "cooking_time_spent",
    "cooking_total_time",
    "lit_time_remaining",
    "lit_total_time",
    "RecipesUsed",
    "lock"};

// ---------------------------------------------------------------------------
// Batch 4：新增 36 种 BlockEntityType 的 NBT 键集合
//
// 每张表都逐条抄自 26.1 Java 的 `saveAdditional`/`loadAdditional`（见
// docs/batch4-block-entity-registry.md 的对照表）。`knownNbtFields` 的语义是
// "本类型自己读写的键"：`captureExtraFields` 会把**不在这张表里**的键放进
// `BlockEntity::extraNbt` 无损保留；表里的键由骨架类型存进具名槽位。
// ---------------------------------------------------------------------------

// SignBlockEntity.java saveAdditional/loadAdditional（HangingSignBlockEntity 继承同一实现）。
constexpr std::array<std::string_view, 3> kSignNbtFields{"front_text",
                                                         "back_text",
                                                         "is_waxed"};
// BannerBlockEntity.java：patterns + storeNullable(CustomName)。
constexpr std::array<std::string_view, 2> kBannerNbtFields{"patterns",
                                                           "CustomName"};
// SkullBlockEntity.java：storeNullable(profile / note_block_sound / custom_name)。
constexpr std::array<std::string_view, 3> kSkullNbtFields{
    "profile", "note_block_sound", "custom_name"};
// BedBlockEntity.java 逐行核实结论：**没有任何** saveAdditional/loadAdditional 覆写，
// 颜色是 `private final DyeColor color`，由构造期的 `((BedBlock)blockState.getBlock())
// .getColor()` 推导。因此原版 NBT 里**不存在** `color` 键。
// Batch 4 曾把 `color` 登记为已知键，这是错的：登记成"已知键"会让外部写入的 `color`
// 既不进 extraNbt、也不被任何成员消费，等于静默吞掉一个字段。Batch 5 已改正为空表：
// `color` 现在会像任何未建模字段一样进 `extraNbt` 并原样回写。
constexpr std::array<std::string_view, 0> kBedNbtFields{};
// CampfireBlockEntity.java：saveAllItems(..., true) + CookingTimes + CookingTotalTimes。
constexpr std::array<std::string_view, 3> kCampfireNbtFields{
    "Items", "CookingTimes", "CookingTotalTimes"};
// BeehiveBlockEntity.java：`bees`（小写）+ storeNullable(`flower_pos`)。
constexpr std::array<std::string_view, 2> kBeehiveNbtFields{"bees",
                                                            "flower_pos"};
// LecternBlockEntity.java：`Book` + `Page`，空书时两者都不写。
constexpr std::array<std::string_view, 2> kLecternNbtFields{"Book", "Page"};
// JukeboxBlockEntity.java：`RecordItem` + `ticks_since_song_started`。
constexpr std::array<std::string_view, 2> kJukeboxNbtFields{
    "RecordItem", "ticks_since_song_started"};
// DecoratedPotBlockEntity.java：`sherds` + `item` + 战利品表双键（组件属于 item 内部）。
constexpr std::array<std::string_view, 4> kDecoratedPotNbtFields{
    "sherds", "item", "LootTable", "LootTableSeed"};
// ChiseledBookShelfBlockEntity.java：saveAllItems(..., true) + `last_interacted_slot`。
constexpr std::array<std::string_view, 2> kChiseledBookshelfNbtFields{
    "Items", "last_interacted_slot"};
// ShelfBlockEntity.java：saveAllItems(..., true) + `align_items_to_bottom`。
constexpr std::array<std::string_view, 2> kShelfNbtFields{
    "Items", "align_items_to_bottom"};
// CrafterBlockEntity.java：crafting_ticks_remaining + Items + disabled_slots + triggered + lock。
constexpr std::array<std::string_view, 7> kCrafterNbtFields{
    "crafting_ticks_remaining", "Items", "LootTable", "LootTableSeed",
    "disabled_slots", "triggered", "lock"};
// TrialSpawner.java：TrialSpawnerStateData.Packed + TrialSpawner.FullConfig 两张 MapCodec 平铺。
constexpr std::array<std::string_view, 11> kTrialSpawnerNbtFields{
    "registered_players",   "current_mobs",      "cooldown_ends_at",
    "next_mob_spawns_at",   "total_mobs_spawned", "spawn_data",
    "ejecting_loot_table",  "normal_config",     "ominous_config",
    "target_cooldown_length", "required_player_range"};
// VaultBlockEntity.java：config / shared_data / server_data 三个子复合标签。
constexpr std::array<std::string_view, 3> kVaultNbtFields{
    "config", "shared_data", "server_data"};
// SculkSensorBlockEntity.java：last_vibration_frequency + listener。
// CalibratedSculkSensorBlockEntity 继承同一实现。
constexpr std::array<std::string_view, 2> kSculkSensorNbtFields{
    "last_vibration_frequency", "listener"};
// SculkShriekerBlockEntity.java：warning_level + listener。
constexpr std::array<std::string_view, 2> kSculkShriekerNbtFields{
    "warning_level", "listener"};
// SculkCatalystBlockEntity.java：只有 SculkSpreader 的 cursors 与派生的 stats.* 四个计数。
constexpr std::array<std::string_view, 5> kSculkCatalystNbtFields{
    "cursors", "stats.total", "stats.count", "stats.max", "stats.avg"};
// CommandBlockEntity.java + BaseCommandBlock.java：两段 save/load 合并，共 10 个键
//（其中 CustomName / LastOutput / LastExecution 只在满足原版条件时写出）。
constexpr std::array<std::string_view, 10> kCommandBlockNbtFields{
    "Command", "SuccessCount", "CustomName", "TrackOutput", "LastOutput",
    "UpdateLastExecution", "LastExecution", "powered", "conditionMet",
    "auto"};
// StructureBlockEntity.java：19 个字段的固定 saveAdditional。
constexpr std::array<std::string_view, 19> kStructureBlockNbtFields{
    "name",    "author",           "metadata", "posX",    "posY",
    "posZ",    "sizeX",            "sizeY",    "sizeZ",   "rotation",
    "mirror",  "mode",             "ignoreEntities", "strict", "powered",
    "showair", "showboundingbox",  "integrity", "seed"};
// JigsawBlockEntity.java：7 个字段。
constexpr std::array<std::string_view, 7> kJigsawNbtFields{
    "name", "target", "pool", "final_state", "joint", "placement_priority",
    "selection_priority"};
// BeaconBlockEntity.java：primary_effect/secondary_effect/Levels/CustomName/lock。
constexpr std::array<std::string_view, 5> kBeaconNbtFields{
    "primary_effect", "secondary_effect", "Levels", "CustomName", "lock"};
// ConduitBlockEntity.java：EntityReference.store(destroyTarget, "Target")。
constexpr std::array<std::string_view, 1> kConduitNbtFields{"Target"};
// EnchantingTableBlockEntity.java：storeNullable(CustomName)。
constexpr std::array<std::string_view, 1> kEnchantingTableNbtFields{
    "CustomName"};
// TheEndPortalBlockEntity.java 没有覆写：NBT 里没有本类型字段。
constexpr std::array<std::string_view, 0> kEndPortalNbtFields{};
// TheEndGatewayBlockEntity.java：Age + exit_portal + ExactTeleport。
constexpr std::array<std::string_view, 3> kEndGatewayNbtFields{
    "Age", "exit_portal", "ExactTeleport"};
// CreakingHeartBlockEntity.java：`creaking`（UUID）。
constexpr std::array<std::string_view, 1> kCreakingHeartNbtFields{"creaking"};
// BrushableBlockEntity.java：`item` + `hit_direction` + 战利品表双键（组件属于 item 内部）。
constexpr std::array<std::string_view, 4> kBrushableNbtFields{
    "item", "hit_direction", "LootTable", "LootTableSeed"};
// CopperGolemStatueBlockEntity.java 没有覆写（姿态由 POSE 方块属性持有）。
constexpr std::array<std::string_view, 0> kCopperGolemStatueNbtFields{};
// DaylightDetectorBlockEntity.java / BellBlockEntity.java 没有覆写。
constexpr std::array<std::string_view, 0> kDaylightDetectorNbtFields{};
constexpr std::array<std::string_view, 0> kBellNbtFields{};
// EnderChestBlockEntity.java 没有覆写（与原版一致：末影箱内容属于玩家）。
constexpr std::array<std::string_view, 0> kEnderChestNbtFields{};
// SpawnerBlockEntity.java -> BaseSpawner.save/load。
constexpr std::array<std::string_view, 9> kSpawnerNbtFields{
    "Delay",          "MinSpawnDelay",     "MaxSpawnDelay", "SpawnCount",
    "MaxNearbyEntities", "RequiredPlayerRange", "SpawnRange", "SpawnData",
    "SpawnPotentials"};
// TestBlockEntity.java：mode / message / powered（无 super）。
constexpr std::array<std::string_view, 3> kTestBlockNbtFields{
    "mode", "message", "powered"};
// TestInstanceBlockEntity.java：data / errors（无 super）。
constexpr std::array<std::string_view, 2> kTestInstanceBlockFields{"data",
                                                                   "errors"};

void defaultNotifyMutation(World &world, Pos pos) {
  if (world.observers().blockEntityMutationObserver)
    world.observers().blockEntityMutationObserver(pos);
}

// ---------------------------------------------------------------------------
// Piston callbacks
// ---------------------------------------------------------------------------
std::shared_ptr<BlockEntity> createPiston(Pos pos, const BlockState &state) {
  auto be = std::make_shared<PistonMovingBlockEntity>(
      pos, BlockState{}, Direction::Down, false, false);
  be->cachedState = state;
  return be;
}

void pistonSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  const auto &p = static_cast<const PistonMovingBlockEntity &>(be);
  setCompoundField(out, "blockState", encodeBlockStateTag(p.movedState));
  setCompoundField(out, "facing",
                   makeIntTag(1, static_cast<std::int8_t>(p.direction)));
  setCompoundField(out, "progress", makeFloatTag(p.progressO));
  setCompoundField(out, "extending", makeIntTag(1, p.extending ? 1 : 0));
  setCompoundField(out, "source", makeIntTag(1, p.source ? 1 : 0));
}

void pistonLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &p = static_cast<PistonMovingBlockEntity &>(be);
  if (const nbt::Tag *bs = in.get("blockState"); bs && bs->isCompound()) {
    if (auto decoded = decodeBlockStateTag(*bs))
      p.movedState = *decoded;
  }
  if (const nbt::Tag *facing = in.get("facing");
      facing && facing->isInteger()) {
    if (facing->asNumber() >= 0 && facing->asNumber() <= 5)
      p.direction = static_cast<Direction>(facing->asNumber());
  }
  if (const nbt::Tag *prog = in.get("progress");
      prog && (prog->isFloat() || prog->isDouble()) && std::isfinite(prog->asReal())) {
    p.progress = p.progressO = static_cast<float>(prog->asReal());
  }
  if (const nbt::Tag *ext = in.get("extending");
      ext && ext->isInteger()) {
    p.extending = ext->asNumber() != 0;
  }
  if (const nbt::Tag *src = in.get("source");
      src && src->isInteger()) {
    p.source = src->asNumber() != 0;
  }
}

void pistonPreRemove(World &world, Pos pos, const BlockState &,
                     BlockEntity &be, bool dropItems) {
  if (!dropItems)
    return;
  auto &p = static_cast<PistonMovingBlockEntity &>(be);
  if (p.progressO >= 1.0f)
    return;
  p.progress = p.progressO = 1.0f;
  if (world.getBlock(pos).is(Blocks::MOVING_PISTON)) {
    const BlockState s =
        p.source ? airState()
                 : world.updateFromNeighbourShapes(pos, p.movedState);
    world.setBlock(pos, s, 3);
    world.neighborChanged(pos, s.name());
  }
}

void pistonRegisterTicker(World &world,
                          const std::shared_ptr<BlockEntity> &entity) {
  auto piston = blockEntityCast<PistonMovingBlockEntity>(entity);
  if (!piston)
    return;
  const Pos pos = piston->pos;
  auto &tickers = world.blockEntityTickers();
  if (auto it = tickers.pistonTickerSlots.find(pos);
      it != tickers.pistonTickerSlots.end()) {
    it->second->entity = std::move(piston);
    it->second->removed = false;
    return;
  }
  auto slot = std::make_unique<PistonTickerSlot>();
  slot->pos = pos;
  slot->entity = std::move(piston);
  PistonTickerSlot *raw = slot.get();
  tickers.pistonTickerSlots[pos] = raw;
  const bool defer =
      tickers.tickingUnifiedBlockEntities || tickers.tickingPistonBlockEntities;
  (defer ? tickers.pendingPistonTickers : tickers.pistonTickers)
      .push_back(std::move(slot));
  tickers.enqueueUnifiedTicker(
      UnifiedBlockEntityTicker{BlockEntityTickerKind::Piston, raw, nullptr, {}});
}

bool pistonUnregisterTicker(World &world, Pos pos) {
  auto &tickers = world.blockEntityTickers();
  if (auto it = tickers.pistonTickerSlots.find(pos);
      it != tickers.pistonTickerSlots.end()) {
    it->second->removed = true;
    tickers.pistonTickerSlots.erase(it);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Container callbacks
// ---------------------------------------------------------------------------
template <class T, auto... Args>
std::shared_ptr<BlockEntity> createSimpleBlockEntity(Pos pos,
                                                     const BlockState &state) {
  auto be = std::make_shared<T>(pos, Args...);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createHopper(Pos pos, const BlockState &state) {
  auto be = std::make_shared<HopperBlockEntity>(pos);
  be->cachedState = state;
  be->facing = directionFromString(state.getView("facing", "down"));
  return be;
}

void containerSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  const auto &c = static_cast<const ContainerBlockEntity &>(be);
  if (c.lockKey && !c.lockKey->isEnd())
    setCompoundField(out, "lock", *c.lockKey);
  if (isRandomizableContainerBlockEntityType(be.type) && c.trySaveLootTable(out))
    return;
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &elems = list.asList();
  for (int slot = 0; slot < c.containerSize(); ++slot) {
    const ItemStack &stack = c.getItem(slot);
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(stack, true);
    setCompoundField(entry, "Slot", makeIntTag(1, slot));
    elems.push_back(std::move(entry));
  }
  setCompoundField(out, "Items", std::move(list));
}

void hopperSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  containerSaveAdditional(be, out);
  const auto &hopper = static_cast<const HopperBlockEntity &>(be);
  setCompoundField(out, "TransferCooldown", makeIntTag(3, hopper.cooldownTime));
}

void brewingStandSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  containerSaveAdditional(be, out);
  const auto &stand = static_cast<const BrewingStandBlockEntity &>(be);
  setCompoundField(out, "BrewTime",
                   makeIntTag(2, static_cast<std::int16_t>(stand.brewTime)));
  setCompoundField(out, "Fuel",
                   makeIntTag(1, static_cast<std::int8_t>(stand.fuel)));
}

void furnaceSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  containerSaveAdditional(be, out);
  const auto &furnace = static_cast<const AbstractFurnaceBlockEntity &>(be);
  auto clampShort = [](int v) -> std::int16_t {
    return static_cast<std::int16_t>(std::clamp(v, -32768, 32767));
  };
  setCompoundField(out, "cooking_time_spent",
                   makeIntTag(2, clampShort(furnace.cookingTimer)));
  setCompoundField(out, "cooking_total_time",
                   makeIntTag(2, clampShort(furnace.cookingTotalTime)));
  setCompoundField(out, "lit_time_remaining",
                   makeIntTag(2, clampShort(furnace.litTimeRemaining)));
  setCompoundField(out, "lit_total_time",
                   makeIntTag(2, clampShort(furnace.litTotalTime)));
  nbt::Tag recipesTag = nbt::Tag::makeCompound();
  for (const auto &[recipeId, count] : furnace.recipesUsed)
    setCompoundField(recipesTag, recipeId, makeIntTag(3, count));
  setCompoundField(out, "RecipesUsed", std::move(recipesTag));
}

void containerLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &c = static_cast<ContainerBlockEntity &>(be);
  c.lockKey.reset();
  if (const nbt::Tag *lock = in.get("lock"); lock && !lock->isEnd())
    c.lockKey = *lock;
  for (int i = 0; i < c.containerSize(); ++i)
    c.removeItemNoUpdate(i);
  if (isRandomizableContainerBlockEntityType(be.type) && c.tryLoadLootTable(in))
    return;
  if (const nbt::Tag *items = in.get("Items"); items && items->isList()) {
    for (const nbt::Tag &entry : items->asList()) {
      if (!entry.isCompound())
        continue;
      int slot = 0;
      if (const nbt::Tag *slotTag = entry.get("Slot")) {
        if (!slotTag->isInteger())
          continue;
        slot = slotTag->isByte()
                   ? static_cast<int>(
                         static_cast<std::uint8_t>(slotTag->asNumber()))
                   : static_cast<int>(slotTag->asNumber());
      }
      if (slot < 0 || slot >= c.containerSize())
        continue;
      if (auto decoded = decodeItemStackNbt(entry); decoded && !decoded->empty())
        c.restoreLoadedItem(slot, std::move(*decoded));
    }
  }
}

void hopperLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  containerLoadAdditional(be, in);
  auto &hopper = static_cast<HopperBlockEntity &>(be);
  if (const nbt::Tag *cd = in.get("TransferCooldown");
      cd && cd->isInteger()) {
    hopper.cooldownTime = static_cast<int>(cd->asNumber());
  } else {
    hopper.cooldownTime = -1;
  }
  if (be.cachedState.hasProperty("facing"))
    hopper.facing = directionFromString(be.cachedState.getView("facing", "down"));
}

void brewingStandLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  containerLoadAdditional(be, in);
  auto &stand = static_cast<BrewingStandBlockEntity &>(be);
  if (const nbt::Tag *bt = in.get("BrewTime");
      bt && bt->isInteger()) {
    stand.brewTime = static_cast<int>(bt->asNumber());
  } else {
    stand.brewTime = 0;
  }
  if (stand.brewTime > 0) {
    stand.brewingIngredient = std::string(stand.getItem(3).id());
  } else {
    stand.brewingIngredient.clear();
  }
  if (const nbt::Tag *fuelTag = in.get("Fuel");
      fuelTag && fuelTag->isInteger()) {
    stand.fuel = static_cast<int>(fuelTag->asNumber());
  } else {
    stand.fuel = 0;
  }
}

void furnaceLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  containerLoadAdditional(be, in);
  auto &furnace = static_cast<AbstractFurnaceBlockEntity &>(be);
  auto readIntField = [&](const char *key, int fallback = 0) {
    const nbt::Tag *tag = in.get(key);
    return (tag && tag->isInteger())
               ? static_cast<int>(tag->asNumber())
               : fallback;
  };
  furnace.cookingTimer = readIntField("cooking_time_spent", 0);
  furnace.cookingTotalTime = readIntField("cooking_total_time", 0);
  furnace.litTimeRemaining = readIntField("lit_time_remaining", 0);
  furnace.litTotalTime = readIntField("lit_total_time", 0);
  furnace.recipesUsed.clear();
  if (const nbt::Tag *ru = in.get("RecipesUsed"); ru && ru->isCompound()) {
    for (const auto &[recipeId, val] : ru->asCompound()) {
      if (val.isInteger() && val.asNumber() > 0)
        furnace.recipesUsed[recipeId] = static_cast<int>(val.asNumber());
    }
  }
}

void crafterSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  const auto &crafter = static_cast<const CrafterBlockEntity &>(be);
  setCompoundField(out, "crafting_ticks_remaining",
                   makeIntTag(3, crafter.craftingTicksRemaining));
  if (crafter.lockKey && !crafter.lockKey->isEnd())
    setCompoundField(out, "lock", *crafter.lockKey);
  if (!crafter.trySaveLootTable(out))
    containerSaveAdditional(be, out);
  std::vector<std::int32_t> disabled;
  for (int i = 0; i < 9; ++i) {
    if (crafter.isSlotDisabled(i))
      disabled.push_back(i);
  }
  setCompoundField(out, "disabled_slots",
                   nbt::Tag::makeIntArray(std::move(disabled)));
  setCompoundField(out, "triggered", makeIntTag(3, crafter.triggered ? 1 : 0));
}

void crafterLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &crafter = static_cast<CrafterBlockEntity &>(be);
  crafter.disabledSlots.fill(false);
  const nbt::Tag *ctr = in.get("crafting_ticks_remaining");
  crafter.craftingTicksRemaining =
      (ctr && ctr->isInteger()) ? static_cast<int>(ctr->asNumber()) : 0;
  containerLoadAdditional(be, in);
  if (const nbt::Tag *ds = in.get("disabled_slots")) {
    if (ds->isIntArray()) {
      for (std::int32_t idx : ds->asInts()) {
        if (crafter.slotCanBeDisabled(idx))
          crafter.disabledSlots[static_cast<std::size_t>(idx)] = true;
      }
    } else if (ds->isList()) {
      for (const nbt::Tag &entry : ds->asList()) {
        if (entry.isInteger()) {
          const int idx = static_cast<int>(entry.asNumber());
          if (crafter.slotCanBeDisabled(idx))
            crafter.disabledSlots[static_cast<std::size_t>(idx)] = true;
        }
      }
    }
  }
  const nbt::Tag *tr = in.get("triggered");
  crafter.triggered = (tr && tr->isInteger() && tr->asNumber() != 0);
}

int crafterAnalogOutputFn(World &, Pos, const BlockState &,
                          const BlockEntity &be) {
  return static_cast<const CrafterBlockEntity &>(be).getRedstoneSignal();
}

void containerPreRemove(World &world, Pos pos, const BlockState &,
                        BlockEntity &be, bool dropItems) {
  auto &container = static_cast<ContainerBlockEntity &>(be);
  if (dropItems) {
    container.unpackLootTable(world, nullptr);
    dropContainerContents(world, pos, container);
  }
  container.removed = true;
  container.invalidateWatchers(world);
}

void furnacePreRemove(World &world, Pos pos, const BlockState &oldState,
                      BlockEntity &be, bool dropItems) {
  containerPreRemove(world, pos, oldState, be, dropItems);
  auto &furnace = static_cast<AbstractFurnaceBlockEntity &>(be);
  if (dropItems) {
    awardFurnaceXpAndClear(
        world, furnace, Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5});
  } else {
    furnace.recipesUsed.clear();
  }
}

void shulkerBoxPreRemove(World &world, Pos pos, const BlockState &,
                         BlockEntity &be, bool) {
  (void)pos;
  auto &container = static_cast<ContainerBlockEntity &>(be);
  container.removed = true;
  container.invalidateWatchers(world);
}

void trappedChestPreRemove(World &world, Pos pos, const BlockState &oldState,
                           BlockEntity &be, bool dropItems) {
  containerPreRemove(world, pos, oldState, be, dropItems);
  world.updateNeighborsAt(pos, Blocks::TRAPPED_CHEST);
  world.updateNeighborsAt(pos.relative(Direction::Down), Blocks::TRAPPED_CHEST);
}

void containerOnDetach(World &world, BlockEntity &be) {
  static_cast<ContainerBlockEntity &>(be).invalidateWatchers(world);
}

void hopperOnDetach(World &world, BlockEntity &be) {
  auto &hopper = static_cast<HopperBlockEntity &>(be);
  hopper.invalidateWatchers(world);
  hopper.detachSleepWatchers(world);
}

bool hopperUnregisterTicker(World &world, Pos pos) {
  auto &tickers = world.blockEntityTickers();
  if (auto it = tickers.containerTickerSlots.find(pos);
      it != tickers.containerTickerSlots.end()) {
    if (it->second && it->second->entity &&
        it->second->entity->type == BlockEntityType::Hopper) {
      static_cast<HopperBlockEntity *>(it->second->entity.get())
          ->detachSleepWatchers(world);
    }
    it->second->removed = true;
    tickers.containerTickerSlots.erase(it);
    return true;
  }
  return false;
}

void hopperOnBlockStateUpdated(World &world, Pos pos, const BlockState &state,
                               const std::shared_ptr<BlockEntity> &entity) {
  if (auto *h = blockEntityCast<HopperBlockEntity>(entity.get())) {
    const Direction facing = directionFromString(state.getView("facing", "down"));
    // Updating ENABLED on the same hopper does not replace its ticker.
    // A real replacement or rotation must still release the old bindings.
    if (h->facing == facing) {
      const auto &slots = world.blockEntityTickers().containerTickerSlots;
      auto it = slots.find(pos);
      if (it != slots.end() && it->second && !it->second->removed &&
          it->second->entity.get() == h) {
        // Match registerContainerTicker's explicit block-state refresh,
        // including when a transfer was scheduled to skip the current tick.
        it->second->sleepMode = ContainerSleepMode::Active;
        return;
      }
    }
    h->facing = facing;
    world.registerContainerTicker(
        pos, blockEntityCast<ContainerBlockEntity>(entity));
  }
}

void chestOnOpenCountChanged(World &world, Pos pos, const BlockState &state,
                             ContainerBlockEntity &entity, int) {
  world.blockEvent(pos, state.block(), 1, entity.openCount);
}

void trappedChestOnOpenCountChanged(World &world, Pos pos,
                                    const BlockState &state,
                                    ContainerBlockEntity &entity,
                                    int previousCount) {
  chestOnOpenCountChanged(world, pos, state, entity, previousCount);
  if (previousCount != entity.openCount) {
    world.updateNeighborsAt(pos, state.block());
    world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
  }
}

void shulkerBoxOnOpenCountChanged(World &world, Pos pos,
                                  const BlockState &state,
                                  ContainerBlockEntity &entity, int) {
  world.blockEvent(pos, state.block(), 1, entity.openCount);
}

bool chestTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                       int type, int data) {
  auto *chest = blockEntityCast<ChestBlockEntity>(&be);
  if (!chest || type != 1)
    return false;
  chest->lidShouldBeOpen = (data > 0);
  return true;
}

bool shulkerBoxTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                            int type, int data) {
  auto *box = blockEntityCast<ShulkerBoxBlockEntity>(&be);
  if (!box || type != 1)
    return false;
  box->openCount = data;
  if (data == 0)
    box->animationStatus = ShulkerAnimationStatus::Closing;
  if (data == 1)
    box->animationStatus = ShulkerAnimationStatus::Opening;
  return true;
}

void barrelOnOpenCountChanged(World &world, Pos pos, const BlockState &state,
                              ContainerBlockEntity &entity, int) {
  const bool shouldBeOpen = entity.openCount > 0;
  if (openOf(state) != shouldBeOpen)
    world.setBlock(pos, state.with(PropertyKind::Open, shouldBeOpen ? 1 : 0),
                   3);
}

int containerAnalogOutputFn(World &world, Pos pos, const BlockState &state,
                            const BlockEntity &) {
  return containerComparatorSignal(world, pos, state);
}

// ---------------------------------------------------------------------------
// Comparator callbacks
// ---------------------------------------------------------------------------
void comparatorSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  const auto &comp = static_cast<const ComparatorBlockEntity &>(be);
  setCompoundField(out, "OutputSignal", makeIntTag(3, comp.outputSignal));
}

void comparatorLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &comp = static_cast<ComparatorBlockEntity &>(be);
  if (const nbt::Tag *sig = in.get("OutputSignal");
      sig && sig->isInteger()) {
    comp.outputSignal = static_cast<int>(sig->asNumber());
  }
}

// Batch 4 的 36 个骨架类型已经全部提升为真实结构体；createSkeleton /
// skeletonCreateFor / makeSkeletonDesc 已无任何调用方，从匿名命名空间移除。

bool noUpdateTag(const BlockEntity &, nbt::Tag &) { return false; }

int zeroAnalogOutput(World &, Pos, const BlockState &, const BlockEntity &) {
  return 0;
}

constexpr BlockEntityTypeDesc makeContainerDesc(
    BlockEntityType type, std::string_view id,
    BlockEntityTypeDesc::CreateFn create, int singleMenu, int doubleMenu,
    std::string_view singleTitle, std::string_view doubleTitle,
    BlockEntityTypeDesc::OnOpenCountChangedFn onOpen = nullptr,
    BlockEntityTypeDesc::PreRemoveSideEffectsFn preRemove =
        &containerPreRemove,
    BlockEntityTypeDesc::TriggerEventFn triggerEvent = nullptr) {
  return {
      .type = type,
      .id = id,
      .flags = BlockEntityFlags::IsContainer |
               BlockEntityFlags::AutoEnsureOnPlace,
      .create = create,
      .saveAdditional = &containerSaveAdditional,
      .loadAdditional = &containerLoadAdditional,
      .preRemoveSideEffects = preRemove,
      .buildUpdateTag = &noUpdateTag,
      .analogOutput = &containerAnalogOutputFn,
      .onDetach = &containerOnDetach,
      .notifyMutation = &defaultNotifyMutation,
      .onOpenCountChanged = onOpen,
      .triggerEvent = triggerEvent,
      .knownNbtFields = kContainerNbtFields,
      .singleMenuTypeId = singleMenu,
      .doubleMenuTypeId = doubleMenu,
      .singleTitle = singleTitle,
      .doubleTitle = doubleTitle,
  };
}

constexpr BlockEntityTypeDesc makeHopperDesc() {
  BlockEntityTypeDesc d = makeContainerDesc(
      BlockEntityType::Hopper, "minecraft:hopper", &createHopper, 16, 16,
      "Item Hopper", "Item Hopper");
  d.flags = BlockEntityFlags::IsContainer | BlockEntityFlags::HasCustomTicker |
            BlockEntityFlags::AutoEnsureOnPlace;
  d.saveAdditional = &hopperSaveAdditional;
  d.loadAdditional = &hopperLoadAdditional;
  d.registerTicker = [](World &world, const std::shared_ptr<BlockEntity> &e) {
    world.registerContainerTicker(e->pos, blockEntityCast<ContainerBlockEntity>(e));
  };
  d.onDetach = &hopperOnDetach;
  d.unregisterTicker = &hopperUnregisterTicker;
  d.onBlockStateUpdated = &hopperOnBlockStateUpdated;
  d.knownNbtFields = kHopperNbtFields;
  return d;
}

constexpr BlockEntityTypeDesc makeBrewingStandDesc() {
  BlockEntityTypeDesc d = makeContainerDesc(
      BlockEntityType::BrewingStand, "minecraft:brewing_stand",
      &createSimpleBlockEntity<BrewingStandBlockEntity>, 11, 11,
      "Brewing Stand", "Brewing Stand");
  d.flags = BlockEntityFlags::IsContainer | BlockEntityFlags::HasCustomTicker |
            BlockEntityFlags::AutoEnsureOnPlace;
  d.saveAdditional = &brewingStandSaveAdditional;
  d.loadAdditional = &brewingStandLoadAdditional;
  d.registerTicker = [](World &world, const std::shared_ptr<BlockEntity> &e) {
    world.registerContainerTicker(e->pos, blockEntityCast<ContainerBlockEntity>(e));
  };
  d.unregisterTicker = &hopperUnregisterTicker;
  d.knownNbtFields = kBrewingStandNbtFields;
  return d;
}

template <BlockEntityType TypeVal>
std::shared_ptr<BlockEntity> createFurnaceBlockEntity(Pos pos,
                                                      const BlockState &) {
  return std::make_shared<AbstractFurnaceBlockEntity>(TypeVal, pos);
}

template <BlockEntityType TypeVal>
constexpr BlockEntityTypeDesc makeFurnaceDesc(std::string_view id, int menuId,
                                              std::string_view title) {
  BlockEntityTypeDesc d = makeContainerDesc(
      TypeVal, id, &createFurnaceBlockEntity<TypeVal>, menuId, menuId, title,
      title, nullptr, &furnacePreRemove);
  d.flags = BlockEntityFlags::IsContainer | BlockEntityFlags::HasCustomTicker |
            BlockEntityFlags::AutoEnsureOnPlace;
  d.saveAdditional = &furnaceSaveAdditional;
  d.loadAdditional = &furnaceLoadAdditional;
  d.registerTicker = [](World &world, const std::shared_ptr<BlockEntity> &e) {
    world.registerContainerTicker(e->pos,
                                  blockEntityCast<ContainerBlockEntity>(e));
  };
  d.unregisterTicker = &hopperUnregisterTicker;
  d.knownNbtFields = kFurnaceNbtFields;
  return d;
}

constexpr BlockEntityTypeDesc makeShulkerBoxDesc() {
  BlockEntityTypeDesc d = makeContainerDesc(
      BlockEntityType::ShulkerBox, "minecraft:shulker_box",
      &createSimpleBlockEntity<ShulkerBoxBlockEntity>, 20, 20, "Shulker Box",
      "Shulker Box", &shulkerBoxOnOpenCountChanged, &shulkerBoxPreRemove,
      &shulkerBoxTriggerEvent);
  d.flags = BlockEntityFlags::IsContainer | BlockEntityFlags::HasCustomTicker |
            BlockEntityFlags::AutoEnsureOnPlace;
  d.registerTicker = [](World &world, const std::shared_ptr<BlockEntity> &e) {
    world.registerContainerTicker(e->pos,
                                  blockEntityCast<ContainerBlockEntity>(e));
  };
  d.unregisterTicker = &hopperUnregisterTicker;
  return d;
}

constexpr BlockEntityTypeDesc makeCrafterDesc() {
  BlockEntityTypeDesc d = makeContainerDesc(
      BlockEntityType::Crafter, "minecraft:crafter",
      &createSimpleBlockEntity<CrafterBlockEntity>, 7, 7, "Crafter", "Crafter");
  d.flags = BlockEntityFlags::IsContainer | BlockEntityFlags::HasGenericTicker |
            BlockEntityFlags::AutoEnsureOnPlace;
  d.saveAdditional = &crafterSaveAdditional;
  d.loadAdditional = &crafterLoadAdditional;
  d.analogOutput = &crafterAnalogOutputFn;
  d.tickServer = &crafterServerTick;
  d.knownNbtFields = kCrafterNbtFields;
  return d;
}

bool signBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  storage_detail::signSave(be, out);
  return true;
}

bool bannerBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  storage_detail::bannerSave(be, out);
  return true;
}

bool skullBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  storage_detail::skullSave(be, out);
  return true;
}

bool campfireBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &campfire = static_cast<const CampfireBlockEntity &>(be);
  setCompoundField(out, "Items",
                   encodeItemsList(std::vector<ItemStack>(
                       campfire.items.begin(), campfire.items.end())));
  return true;
}

bool spawnerBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  storage_detail::spawnerSave(be, out);
  // `getUpdateTag` = `saveCustomOnly(...)` 后再 `tag.remove("SpawnPotentials")`：
  // 同步包里绝不携带潜在生成列表（体积 + 客户端用不到）。
  out.erase("SpawnPotentials");
  return true;
}

bool creakingHeartBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // `getUpdateTag() = saveCustomOnly(...)`：只含 `creaking`（若已绑定）。
  storage_detail::creakingHeartSave(be, out);
  return true;
}

bool shelfBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  storage_detail::shelfSave(be, out);
  return true;
}

bool brushableBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &brushable = static_cast<const BrushableBlockEntity &>(be);
  if (brushable.hitDirection) {
    setCompoundField(
        out, "hit_direction",
        makeIntTag(1, static_cast<std::int8_t>(*brushable.hitDirection)));
  }
  if (!brushable.item.empty()) {
    setCompoundField(out, "item", encodeItemStackField(brushable.item));
  }
  return true;
}

bool decoratedPotBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &pot = static_cast<const DecoratedPotBlockEntity &>(be);
  if (!pot.decorationsEmpty()) {
    nbt::Tag sherds = nbt::Tag::makeList(8);
    auto &elems = sherds.asList();
    std::size_t last = 0;
    for (std::size_t i = 0; i < pot.sherds.size(); ++i) {
      if (!pot.sherds[i].empty() && pot.sherds[i] != "minecraft:brick")
        last = i + 1;
    }
    for (std::size_t i = 0; i < last; ++i) {
      elems.push_back(makeStringTag(
          pot.sherds[i].empty() ? std::string("minecraft:brick")
                                : pot.sherds[i]));
    }
    setCompoundField(out, "sherds", std::move(sherds));
  }
  return true;
}

void lecternOnAttach(World &world, BlockEntity &be) {
  static_cast<LecternBlockEntity &>(be).resolveBookInWorld(world, be.pos,
                                                           nullptr);
}

// Batch 5「存储型」方块实体描述表条目工厂。
//
// 要点：
//   * `create` 指向真实结构体（`SignBlockEntity` / `CampfireBlockEntity` ...），
//   * `saveAdditional` / `loadAdditional` 是逐条对照 Java 的实现（不再整棵 Tag 往返），
//   * 打开 `AutoEnsureOnPlace`（放置方块即建 BE），
//   * 可选地绑定 `preRemoveSideEffects` / `analogOutput` / `tickServer` / `buildUpdateTag`。
constexpr BlockEntityTypeDesc makeStorageDesc(
    BlockEntityType type, std::string_view id,
    std::span<const std::string_view> knownNbtFields,
    BlockEntityTypeDesc::CreateFn create,
    BlockEntityTypeDesc::SaveAdditionalFn save,
    BlockEntityTypeDesc::LoadAdditionalFn load,
    BlockEntityTypeDesc::PreRemoveSideEffectsFn preRemove = nullptr,
    BlockEntityTypeDesc::AnalogOutputFn analogOutput = nullptr,
    BlockEntityTypeDesc::TickServerFn tickServer = nullptr,
    bool needsGenericTicker = false,
    BlockEntityTypeDesc::TriggerEventFn triggerEvent = nullptr,
    BlockEntityTypeDesc::BuildUpdateTagFn buildUpdateTag = nullptr,
    BlockEntityTypeDesc::OnAttachFn onAttach = nullptr) {
  BlockEntityTypeDesc desc{};
  desc.type = type;
  desc.id = id;
  desc.flags = blockEntityFlag(BlockEntityFlags::AutoEnsureOnPlace);
  if (needsGenericTicker)
    desc.flags |= blockEntityFlag(BlockEntityFlags::HasGenericTicker);
  if (buildUpdateTag != nullptr)
    desc.flags |= blockEntityFlag(BlockEntityFlags::ClientSynced);
  desc.create = create;
  desc.saveAdditional = save;
  desc.loadAdditional = load;
  desc.preRemoveSideEffects = preRemove;
  desc.buildUpdateTag = buildUpdateTag;
  desc.analogOutput = analogOutput;
  desc.tickServer = tickServer;
  desc.notifyMutation = &defaultNotifyMutation;
  desc.triggerEvent = triggerEvent;
  desc.onAttach = onAttach;
  desc.knownNbtFields = knownNbtFields;
  return desc;
}

constexpr BlockEntityTypeDesc makeSculkDesc(
    BlockEntityType type, std::string_view id,
    std::span<const std::string_view> knownNbtFields,
    BlockEntityTypeDesc::CreateFn create,
    BlockEntityTypeDesc::SaveAdditionalFn save,
    BlockEntityTypeDesc::LoadAdditionalFn load,
    BlockEntityTypeDesc::TickServerFn tickServer,
    BlockEntityTypeDesc::OnAttachFn onAttach,
    BlockEntityTypeDesc::OnDetachFn onDetach,
    BlockEntityTypeDesc::PreRemoveSideEffectsFn preRemove = nullptr,
    BlockEntityTypeDesc::AnalogOutputFn analogOutput = nullptr) {
  BlockEntityTypeDesc desc =
      makeStorageDesc(type, id, knownNbtFields, create, save, load, preRemove,
                      analogOutput, tickServer, /*needsGenericTicker=*/true);
  desc.onAttach = onAttach;
  desc.onDetach = onDetach;
  return desc;
}

// ---------------------------------------------------------------------------
// Static descriptor table indexed by uint8_t(BlockEntityType)
// ---------------------------------------------------------------------------
constexpr auto kTypeDescs = std::array<BlockEntityTypeDesc,
                                       static_cast<std::size_t>(
                                           BlockEntityType::Count)>{
    // 表下标必须等于 uint8_t(BlockEntityType)，否则 blockEntityTypeDesc() 会返回
    // 错误类型的描述符（Batch 4 之前这张表就踩过这个坑）。条目按协议 ID 顺序排列。
    BlockEntityTypeDesc{
        .type = BlockEntityType::Unknown,
        .id = "",
        .flags = 0,
        .buildUpdateTag = &noUpdateTag,
        .analogOutput = &zeroAnalogOutput,
        .notifyMutation = &defaultNotifyMutation,
    },
    // 1 minecraft:furnace
    makeFurnaceDesc<BlockEntityType::Furnace>("minecraft:furnace", 14,
                                              "Furnace"),
    // 2
    makeContainerDesc(BlockEntityType::Chest, "minecraft:chest",
                      &createSimpleBlockEntity<ChestBlockEntity, false>, 2, 5,
                      "Chest", "Large Chest", &chestOnOpenCountChanged,
                      &containerPreRemove, &chestTriggerEvent),
    // 3
    makeContainerDesc(BlockEntityType::TrappedChest, "minecraft:trapped_chest",
                      &createSimpleBlockEntity<ChestBlockEntity, true>, 2, 5,
                      "Trapped Chest", "Large Chest",
                      &trappedChestOnOpenCountChanged, &trappedChestPreRemove,
                      &chestTriggerEvent),
    // 4
    makeStorageDesc(BlockEntityType::EnderChest, "minecraft:ender_chest",
                    kEnderChestNbtFields, &storage_detail::createEnderChest,
                    &storage_detail::enderChestSave,
                    &storage_detail::enderChestLoad, nullptr, nullptr, nullptr,
                    /*needsGenericTicker=*/false,
                    &storage_detail::enderChestTriggerEvent),
    // 5
    makeStorageDesc(BlockEntityType::Jukebox, "minecraft:jukebox",
                    kJukeboxNbtFields,
                    &storage_detail::createJukebox,
                    &storage_detail::jukeboxSave,
                    &storage_detail::jukeboxLoad,
                    &storage_detail::jukeboxPreRemove,
                    &storage_detail::jukeboxAnalogOutput,
                    &storage_detail::jukeboxTickServer,
                    /*needsGenericTicker=*/true),
    // 6
    makeContainerDesc(BlockEntityType::Dispenser, "minecraft:dispenser",
                      &createSimpleBlockEntity<DispenserBlockEntity, false>, 6,
                      6, "Dispenser", "Dispenser"),
    // 7
    makeContainerDesc(BlockEntityType::Dropper, "minecraft:dropper",
                      &createSimpleBlockEntity<DispenserBlockEntity, true>, 6,
                      6, "Dropper", "Dropper"),
    // 8
    makeStorageDesc(BlockEntityType::Sign, "minecraft:sign", kSignNbtFields,
                    &storage_detail::createSign, &storage_detail::signSave,
                    &storage_detail::signLoad, &storage_detail::signPreRemove,
                    nullptr, nullptr, false, nullptr, &signBuildUpdateTag),
    // 9
    makeStorageDesc(BlockEntityType::HangingSign, "minecraft:hanging_sign",
                    kSignNbtFields, &storage_detail::createHangingSign,
                    &storage_detail::signSave, &storage_detail::signLoad,
                    &storage_detail::signPreRemove, nullptr, nullptr, false,
                    nullptr, &signBuildUpdateTag),
    // 10
    makeStorageDesc(BlockEntityType::MobSpawner, "minecraft:mob_spawner",
                    kSpawnerNbtFields, &storage_detail::createSpawner,
                    &storage_detail::spawnerSave,
                    &storage_detail::spawnerLoad, nullptr, nullptr,
                    &storage_detail::spawnerTickServer,
                    /*needsGenericTicker=*/true,
                    &storage_detail::spawnerTriggerEvent,
                    &spawnerBuildUpdateTag),
    // 11
    makeStorageDesc(BlockEntityType::CreakingHeart, "minecraft:creaking_heart",
                    kCreakingHeartNbtFields,
                    &storage_detail::createCreakingHeart,
                    &storage_detail::creakingHeartSave,
                    &storage_detail::creakingHeartLoad,
                    &storage_detail::creakingHeartPreRemove,
                    &storage_detail::creakingHeartAnalogOutput,
                    &storage_detail::creakingHeartTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &creakingHeartBuildUpdateTag),
    // 12
    BlockEntityTypeDesc{
        .type = BlockEntityType::Piston,
        .id = "minecraft:piston",
        .flags = BlockEntityFlags::HasCustomTicker |
                 BlockEntityFlags::ClientSynced,
        .create = &createPiston,
        .saveAdditional = &pistonSaveAdditional,
        .loadAdditional = &pistonLoadAdditional,
        .preRemoveSideEffects = &pistonPreRemove,
        .buildUpdateTag = [](const BlockEntity &be, nbt::Tag &out) {
          pistonSaveAdditional(be, out);
          return true;
        },
        .analogOutput = &zeroAnalogOutput,
        .registerTicker = &pistonRegisterTicker,
        .unregisterTicker = &pistonUnregisterTicker,
        .onLoaded = [](BlockEntity &be) {
          static_cast<PistonMovingBlockEntity &>(be).lastTicked = -1;
        },
        .notifyMutation = [](World &world, Pos pos) {
          if (world.observers().pistonEntityMutationObserver)
            world.observers().pistonEntityMutationObserver(pos);
        },
        .knownNbtFields = kPistonNbtFields,
    },
    // 13
    makeBrewingStandDesc(),
    // 14
    makeStorageDesc(BlockEntityType::EnchantingTable,
                    "minecraft:enchanting_table", kEnchantingTableNbtFields,
                    &storage_detail::createEnchantingTable,
                    &storage_detail::enchantingTableSave,
                    &storage_detail::enchantingTableLoad),
    // 15
    makeStorageDesc(BlockEntityType::EndPortal, "minecraft:end_portal",
                    kEndPortalNbtFields,
                    &storage_detail::createEndPortal,
                    &storage_detail::endPortalSave,
                    &storage_detail::endPortalLoad),
    // 16
    makeStorageDesc(BlockEntityType::Beacon, "minecraft:beacon",
                    kBeaconNbtFields, &storage_detail::createBeacon,
                    &storage_detail::beaconSave,
                    &storage_detail::beaconLoad,
                    &storage_detail::beaconPreRemove, nullptr,
                    &storage_detail::beaconTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &storage_detail::beaconBuildUpdateTag),
    // 17
    makeStorageDesc(BlockEntityType::Skull, "minecraft:skull", kSkullNbtFields,
                    &storage_detail::createSkull, &storage_detail::skullSave,
                    &storage_detail::skullLoad, &storage_detail::skullPreRemove,
                    nullptr, nullptr, false, nullptr, &skullBuildUpdateTag),
    // 18
    makeStorageDesc(BlockEntityType::DaylightDetector,
                    "minecraft:daylight_detector", kDaylightDetectorNbtFields,
                    &storage_detail::createDaylightDetector,
                    &storage_detail::daylightDetectorSave,
                    &storage_detail::daylightDetectorLoad, nullptr, nullptr,
                    &storage_detail::daylightDetectorTickServer,
                    /*needsGenericTicker=*/true),
    // 19
    makeHopperDesc(),
    // 20
    BlockEntityTypeDesc{
        .type = BlockEntityType::Comparator,
        .id = "minecraft:comparator",
        .flags = blockEntityFlag(BlockEntityFlags::AutoEnsureOnPlace),
        .create = [](Pos pos, const BlockState &state)
            -> std::shared_ptr<BlockEntity> {
          return std::make_shared<ComparatorBlockEntity>(pos, state, 0);
        },
        .saveAdditional = &comparatorSaveAdditional,
        .loadAdditional = &comparatorLoadAdditional,
        .buildUpdateTag = &noUpdateTag,
        .analogOutput = [](World &, Pos, const BlockState &,
                           const BlockEntity &be) {
          return static_cast<const ComparatorBlockEntity &>(be).outputSignal;
        },
        .notifyMutation = &defaultNotifyMutation,
        .knownNbtFields = kComparatorNbtFields,
    },
    // 21
    makeStorageDesc(BlockEntityType::Banner, "minecraft:banner",
                    kBannerNbtFields, &storage_detail::createBanner,
                    &storage_detail::bannerSave, &storage_detail::bannerLoad,
                    &storage_detail::bannerPreRemove, nullptr, nullptr, false,
                    nullptr, &bannerBuildUpdateTag),
    // 22
    makeStorageDesc(BlockEntityType::StructureBlock,
                    "minecraft:structure_block", kStructureBlockNbtFields,
                    &storage_detail::createStructureBlock,
                    &storage_detail::structureBlockSave,
                    &storage_detail::structureBlockLoad, nullptr, nullptr,
                    nullptr, false, nullptr,
                    &storage_detail::structureBlockBuildUpdateTag),
    // 23
    makeStorageDesc(BlockEntityType::EndGateway, "minecraft:end_gateway",
                    kEndGatewayNbtFields, &storage_detail::createEndGateway,
                    &storage_detail::endGatewaySave,
                    &storage_detail::endGatewayLoad, nullptr, nullptr,
                    &storage_detail::endGatewayTickServer,
                    /*needsGenericTicker=*/true,
                    &storage_detail::endGatewayTriggerEvent),
    // 24
    makeStorageDesc(BlockEntityType::CommandBlock, "minecraft:command_block",
                    kCommandBlockNbtFields,
                    &storage_detail::createCommandBlock,
                    &storage_detail::commandBlockSave,
                    &storage_detail::commandBlockLoad, nullptr,
                    &storage_detail::commandBlockAnalogOutput, nullptr, false,
                    nullptr, nullptr, &storage_detail::commandBlockOnAttach),
    // 25
    makeShulkerBoxDesc(),
    // 26
    makeStorageDesc(BlockEntityType::Bed, "minecraft:bed", kBedNbtFields,
                    &storage_detail::createBed, &storage_detail::bedSave,
                    &storage_detail::bedLoad, &storage_detail::bedPreRemove),
    // 27
    makeStorageDesc(BlockEntityType::Conduit, "minecraft:conduit",
                    kConduitNbtFields, &storage_detail::createConduit,
                    &storage_detail::conduitSave,
                    &storage_detail::conduitLoad, nullptr, nullptr,
                    &storage_detail::conduitTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &storage_detail::conduitBuildUpdateTag),
    // 28
    makeContainerDesc(BlockEntityType::Barrel, "minecraft:barrel",
                      &createSimpleBlockEntity<BarrelBlockEntity>, 2, 5,
                      "Barrel", "Barrel", &barrelOnOpenCountChanged),
    // 29
    makeFurnaceDesc<BlockEntityType::Smoker>("minecraft:smoker", 22, "Smoker"),
    // 30
    makeFurnaceDesc<BlockEntityType::BlastFurnace>("minecraft:blast_furnace",
                                                   10, "Blast Furnace"),
    // 31
    makeStorageDesc(BlockEntityType::Lectern, "minecraft:lectern",
                    kLecternNbtFields, &storage_detail::createLectern,
                    &storage_detail::lecternSave, &storage_detail::lecternLoad,
                    &storage_detail::lecternPreRemove,
                    &storage_detail::lecternAnalogOutput, nullptr, false,
                    nullptr, nullptr, &lecternOnAttach),
    // 32
    makeStorageDesc(BlockEntityType::Bell, "minecraft:bell", kBellNbtFields,
                    &storage_detail::createBell, &storage_detail::bellSave,
                    &storage_detail::bellLoad, &storage_detail::bellPreRemove,
                    nullptr, &storage_detail::bellTickServer,
                    /*needsGenericTicker=*/true,
                    &storage_detail::bellTriggerEvent),
    // 33
    makeStorageDesc(BlockEntityType::Jigsaw, "minecraft:jigsaw",
                    kJigsawNbtFields, &storage_detail::createJigsaw,
                    &storage_detail::jigsawSave, &storage_detail::jigsawLoad,
                    nullptr, nullptr, nullptr, false, nullptr,
                    &storage_detail::jigsawBuildUpdateTag),
    // 34
    makeStorageDesc(BlockEntityType::Campfire, "minecraft:campfire",
                    kCampfireNbtFields, &storage_detail::createCampfire,
                    &storage_detail::campfireSave, &storage_detail::campfireLoad,
                    &storage_detail::campfirePreRemove, nullptr,
                    &storage_detail::campfireTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &campfireBuildUpdateTag),
    // 35
    makeStorageDesc(BlockEntityType::Beehive, "minecraft:beehive",
                    kBeehiveNbtFields, &storage_detail::createBeehive,
                    &storage_detail::beehiveSave, &storage_detail::beehiveLoad,
                    &storage_detail::beehivePreRemove,
                    &storage_detail::beehiveAnalogOutput,
                    &storage_detail::beehiveTickServer,
                    /*needsGenericTicker=*/true),
    // 36
    makeSculkDesc(BlockEntityType::SculkSensor, "minecraft:sculk_sensor",
                  kSculkSensorNbtFields, &sculk_detail::createSculkSensor,
                  &sculk_detail::sculkSensorSave,
                  &sculk_detail::sculkSensorLoad,
                  &sculk_detail::sculkSensorTickServer,
                  &sculk_detail::sculkSensorOnAttach,
                  &sculk_detail::sculkSensorOnDetach, nullptr,
                  &sculk_detail::sculkSensorAnalogOutput),
    // 37
    makeSculkDesc(BlockEntityType::CalibratedSculkSensor,
                  "minecraft:calibrated_sculk_sensor", kSculkSensorNbtFields,
                  &sculk_detail::createCalibratedSculkSensor,
                  &sculk_detail::sculkSensorSave,
                  &sculk_detail::sculkSensorLoad,
                  &sculk_detail::sculkSensorTickServer,
                  &sculk_detail::sculkSensorOnAttach,
                  &sculk_detail::sculkSensorOnDetach, nullptr,
                  &sculk_detail::sculkSensorAnalogOutput),
    // 38
    makeSculkDesc(BlockEntityType::SculkCatalyst, "minecraft:sculk_catalyst",
                  kSculkCatalystNbtFields, &sculk_detail::createSculkCatalyst,
                  &sculk_detail::sculkCatalystSave,
                  &sculk_detail::sculkCatalystLoad,
                  &sculk_detail::sculkCatalystTickServer,
                  &sculk_detail::sculkCatalystOnAttach,
                  &sculk_detail::sculkCatalystOnDetach),
    // 39
    makeSculkDesc(BlockEntityType::SculkShrieker, "minecraft:sculk_shrieker",
                  kSculkShriekerNbtFields, &sculk_detail::createSculkShrieker,
                  &sculk_detail::sculkShriekerSave,
                  &sculk_detail::sculkShriekerLoad,
                  &sculk_detail::sculkShriekerTickServer,
                  &sculk_detail::sculkShriekerOnAttach,
                  &sculk_detail::sculkShriekerOnDetach,
                  &sculk_detail::sculkShriekerPreRemove),
    // 40
    makeStorageDesc(BlockEntityType::ChiseledBookshelf,
                    "minecraft:chiseled_bookshelf", kChiseledBookshelfNbtFields,
                    &storage_detail::createChiseledBookshelf,
                    &storage_detail::chiseledBookshelfSave,
                    &storage_detail::chiseledBookshelfLoad,
                    &storage_detail::chiseledBookshelfPreRemove,
                    &storage_detail::chiseledBookshelfAnalogOutput),
    // 41
    makeStorageDesc(BlockEntityType::Shelf, "minecraft:shelf", kShelfNbtFields,
                    &storage_detail::createShelf, &storage_detail::shelfSave,
                    &storage_detail::shelfLoad, &storage_detail::shelfPreRemove,
                    nullptr, nullptr, false, nullptr, &shelfBuildUpdateTag),
    // 42
    makeStorageDesc(BlockEntityType::BrushableBlock,
                    "minecraft:brushable_block", kBrushableNbtFields,
                    &storage_detail::createBrushable,
                    &storage_detail::brushableSave,
                    &storage_detail::brushableLoad,
                    &storage_detail::brushablePreRemove, nullptr, nullptr, false,
                    nullptr, &brushableBuildUpdateTag),
    // 43
    makeStorageDesc(BlockEntityType::DecoratedPot,
                    "minecraft:decorated_pot", kDecoratedPotNbtFields,
                    &storage_detail::createDecoratedPot,
                    &storage_detail::decoratedPotSave,
                    &storage_detail::decoratedPotLoad,
                    &storage_detail::decoratedPotPreRemove,
                    &storage_detail::decoratedPotAnalogOutput, nullptr, false,
                    &storage_detail::decoratedPotTriggerEvent,
                    &decoratedPotBuildUpdateTag),
    // 44
    makeCrafterDesc(),
    // 45
    makeStorageDesc(BlockEntityType::TrialSpawner,
                    "minecraft:trial_spawner", kTrialSpawnerNbtFields,
                    &storage_detail::createTrialSpawner,
                    &storage_detail::trialSpawnerSave,
                    &storage_detail::trialSpawnerLoad, nullptr, nullptr,
                    &storage_detail::trialSpawnerTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &storage_detail::trialSpawnerBuildUpdateTag),
    // 46
    makeStorageDesc(BlockEntityType::Vault, "minecraft:vault",
                    kVaultNbtFields, &storage_detail::createVault,
                    &storage_detail::vaultSave,
                    &storage_detail::vaultLoad, nullptr, nullptr,
                    &storage_detail::vaultTickServer,
                    /*needsGenericTicker=*/true, nullptr,
                    &storage_detail::vaultBuildUpdateTag),
    // 47
    makeStorageDesc(BlockEntityType::TestBlock, "minecraft:test_block",
                    kTestBlockNbtFields,
                    &test_block_detail::createTestBlock,
                    &test_block_detail::testBlockSave,
                    &test_block_detail::testBlockLoad, nullptr, nullptr, nullptr,
                    /*needsGenericTicker=*/false, nullptr,
                    &test_block_detail::testBlockBuildUpdateTag),
    // 48
    makeStorageDesc(BlockEntityType::TestInstanceBlock,
                    "minecraft:test_instance_block",
                    kTestInstanceBlockFields,
                    &test_block_detail::createTestInstanceBlock,
                    &test_block_detail::testInstanceBlockSave,
                    &test_block_detail::testInstanceBlockLoad, nullptr, nullptr,
                    nullptr, /*needsGenericTicker=*/false, nullptr,
                    &test_block_detail::testInstanceBlockBuildUpdateTag),
    // 49
    makeStorageDesc(BlockEntityType::CopperGolemStatue,
                    "minecraft:copper_golem_statue",
                    kCopperGolemStatueNbtFields,
                    &storage_detail::createCopperGolemStatue,
                    &storage_detail::copperGolemStatueSave,
                    &storage_detail::copperGolemStatueLoad,
                    &storage_detail::copperGolemStatuePreRemove),
};

// 编译期校验：表下标与 `BlockEntityType` 严格对齐。
// `blockEntityTypeDesc()` 直接用下标访问，一旦错位就会静默返回别的类型的描述符
// （既有 13 种 BE 的行为会跟着变），所以这里逐个静态断言。
namespace {
template <std::size_t I> constexpr bool descTypeMatches() noexcept {
  return kTypeDescs[I].type == static_cast<BlockEntityType>(I);
}
template <std::size_t... I>
constexpr bool allDescTypesMatch(std::index_sequence<I...>) noexcept {
  return (descTypeMatches<I>() && ...);
}
constexpr bool kDescTableAligned =
    allDescTypesMatch(std::make_index_sequence<kTypeDescs.size()>{});
static_assert(kDescTableAligned,
              "kTypeDescs index must equal uint8_t(BlockEntityType)");

} // namespace

} // namespace

namespace detail {
namespace {

// 按方块的类别位掩码 / 命名约定把 201 个 `has_block_entity` 方块归到 49 种类型。
// 每个分支都对应 `BlockEntityType.java` 里 `register("id", ..., Blocks.A, Blocks.B, ...)`
// 的实参列表（见 docs/batch4-block-entity-registry.md 的逐条对照表）。
constexpr std::string_view kShelfSuffix = "_shelf";
constexpr std::string_view kBannerSuffix = "_banner";
constexpr std::string_view kSignSuffix = "_sign";
constexpr std::string_view kHangingSignSuffix = "_hanging_sign";
constexpr std::string_view kWallSignSuffix = "_wall_sign";
constexpr std::string_view kWallHangingSignSuffix = "_wall_hanging_sign";
constexpr std::string_view kSkullSuffix = "_skull";
constexpr std::string_view kHeadSuffix = "_head";
constexpr std::string_view kCommandBlockSuffix = "_command_block";

bool endsWith(std::string_view value, std::string_view suffix) noexcept {
  return value.size() >= suffix.size() &&
         value.substr(value.size() - suffix.size()) == suffix;
}

bool isCopperChestName(std::string_view name) noexcept {
  return vanillaBlockTagContainsName(BlockTag::CopperChests, name);
}

BlockEntityType blockEntityTypeByName(std::string_view name) noexcept {
  // --- 1. 由既有 BlockClassFlag 精确判定的族（顺序与 Batch 4 之前保持一致）------
  // 这些分支留在 `bindBlockEntityType` 主体里做指针比较，见下。

  // --- 2. 名称族 -----------------------------------------------------------
  // 告示牌：24 个 standing/wall `*_sign`；必须排除 `*_hanging_sign` / `*_wall_hanging_sign`。
  if (endsWith(name, kWallHangingSignSuffix) ||
      endsWith(name, kHangingSignSuffix))
    return BlockEntityType::HangingSign;
  if (endsWith(name, kWallSignSuffix) || endsWith(name, kSignSuffix))
    return BlockEntityType::Sign;
  // 旗帜：32 个 `*_banner` / `*_wall_banner`，同属 BannerBlockEntity。
  if (endsWith(name, kBannerSuffix))
    return BlockEntityType::Banner;
  // 头颅：6 种 `*_skull` + 6 种 `*_head`，含各自的 wall 变体，共 14 个。
  if (endsWith(name, kSkullSuffix) || endsWith(name, kHeadSuffix))
    return BlockEntityType::Skull;
  // 书架：12 个 `<wood>_shelf`。
  if (endsWith(name, kShelfSuffix))
    return BlockEntityType::Shelf;
  // 铜傀儡雕像：8 个氧化/打蜡变体（`#minecraft:copper_golem_statues`）。
  if (vanillaBlockTagContainsName(BlockTag::CopperGolemStatues, name))
    return BlockEntityType::CopperGolemStatue;
  // 命令方块：`command_block` / `chain_command_block` / `repeating_command_block`。
  // 注意 `minecraft:command_block` 只有 `command_block` 后缀（前面没有下划线），
  // 因此必须同时匹配无前缀形式，否则漏掉正牌命令方块。
  if (name == "minecraft:command_block" || endsWith(name, kCommandBlockSuffix))
    return BlockEntityType::CommandBlock;

  // --- 3. 单例 -------------------------------------------------------------
  if (name == "minecraft:spawner")
    return BlockEntityType::MobSpawner;
  if (name == "minecraft:creaking_heart")
    return BlockEntityType::CreakingHeart;
  if (name == "minecraft:jukebox")
    return BlockEntityType::Jukebox;
  if (name == "minecraft:enchanting_table")
    return BlockEntityType::EnchantingTable;
  if (name == "minecraft:end_portal")
    return BlockEntityType::EndPortal;
  if (name == "minecraft:end_gateway")
    return BlockEntityType::EndGateway;
  if (name == "minecraft:beacon")
    return BlockEntityType::Beacon;
  if (name == "minecraft:daylight_detector")
    return BlockEntityType::DaylightDetector;
  if (name == "minecraft:structure_block")
    return BlockEntityType::StructureBlock;
  if (name == "minecraft:jigsaw")
    return BlockEntityType::Jigsaw;
  if (name == "minecraft:campfire" || name == "minecraft:soul_campfire")
    return BlockEntityType::Campfire;
  if (name == "minecraft:bee_nest" || name == "minecraft:beehive")
    return BlockEntityType::Beehive;
  if (name == "minecraft:sculk_sensor")
    return BlockEntityType::SculkSensor;
  if (name == "minecraft:calibrated_sculk_sensor")
    return BlockEntityType::CalibratedSculkSensor;
  if (name == "minecraft:sculk_catalyst")
    return BlockEntityType::SculkCatalyst;
  if (name == "minecraft:sculk_shrieker")
    return BlockEntityType::SculkShrieker;
  if (name == "minecraft:chiseled_bookshelf")
    return BlockEntityType::ChiseledBookshelf;
  if (name == "minecraft:suspicious_sand" ||
      name == "minecraft:suspicious_gravel")
    return BlockEntityType::BrushableBlock;
  if (name == "minecraft:decorated_pot")
    return BlockEntityType::DecoratedPot;
  if (name == "minecraft:crafter")
    return BlockEntityType::Crafter;
  if (name == "minecraft:trial_spawner")
    return BlockEntityType::TrialSpawner;
  if (name == "minecraft:vault")
    return BlockEntityType::Vault;
  if (name == "minecraft:test_block")
    return BlockEntityType::TestBlock;
  if (name == "minecraft:test_instance_block")
    return BlockEntityType::TestInstanceBlock;
  if (name == "minecraft:lectern")
    return BlockEntityType::Lectern;
  if (name == "minecraft:bell")
    return BlockEntityType::Bell;
  if (name == "minecraft:conduit")
    return BlockEntityType::Conduit;
  if (name == "minecraft:ender_chest")
    return BlockEntityType::EnderChest;
  // 床：16 种颜色，`<color>_bed`。`BlockClassFlag::Bed` 已经覆盖，这里不重复。
  return BlockEntityType::Unknown;
}

} // namespace

void bindBlockEntityType(Block &block) {
  const std::string_view name = block.name();
  // 顺序说明：先用指针/类别位掩码处理既有的 13 种（它们的行为必须一个字节都不变），
  // 再用名称族补上 36 种新类型。任何分支冲突都会先命中既有类型，因此既有方块
  // 的映射与 Batch 4 之前完全一致。
  if (&block == &Blocks::MOVING_PISTON)
    block.blockEntityType_ = BlockEntityType::Piston;
  else if (&block == &Blocks::TRAPPED_CHEST) {
    block.blockEntityType_ = BlockEntityType::TrappedChest;
    block.behaviours_.tick = &chestTick;
  }
  // 末影箱在 26.1 里也带 `BlockClassFlag::Chest`（它是 `ChestBlock` 的子类体系），
  // 必须在 `isChest()` 之前判定，否则会被错标成 `BlockEntityType::Chest`。
  else if (&block == &Blocks::ENDER_CHEST)
    block.blockEntityType_ = BlockEntityType::EnderChest;
  else if (block.isChest() || isCopperChestName(name)) {
    block.blockEntityType_ = BlockEntityType::Chest;
    block.behaviours_.tick = &chestTick;
  }
  else if (&block == &Blocks::BARREL)
    block.blockEntityType_ = BlockEntityType::Barrel;
  else if (&block == &Blocks::DISPENSER)
    block.blockEntityType_ = BlockEntityType::Dispenser;
  else if (&block == &Blocks::DROPPER)
    block.blockEntityType_ = BlockEntityType::Dropper;
  else if (&block == &Blocks::HOPPER)
    block.blockEntityType_ = BlockEntityType::Hopper;
  else if (&block == &Blocks::COMPARATOR)
    block.blockEntityType_ = BlockEntityType::Comparator;
  else if (block.isShulkerBox())
    block.blockEntityType_ = BlockEntityType::ShulkerBox;
  else if (&block == &Blocks::BREWING_STAND)
    block.blockEntityType_ = BlockEntityType::BrewingStand;
  else if (&block == &Blocks::FURNACE)
    block.blockEntityType_ = BlockEntityType::Furnace;
  else if (&block == &Blocks::BLAST_FURNACE)
    block.blockEntityType_ = BlockEntityType::BlastFurnace;
  else if (&block == &Blocks::SMOKER)
    block.blockEntityType_ = BlockEntityType::Smoker;
  else if (block.isBed())
    block.blockEntityType_ = BlockEntityType::Bed;
  else
    block.blockEntityType_ = blockEntityTypeByName(name);
}

} // namespace detail

const BlockEntityTypeDesc &
blockEntityTypeDesc(BlockEntityType type) noexcept {
  const auto idx = static_cast<std::size_t>(type);
  if (idx < kTypeDescs.size())
    return kTypeDescs[idx];
  return kTypeDescs[0];
}

BlockEntityType blockEntityTypeById(std::string_view id) noexcept {
  std::string normalized;
  if (id.find(':') == std::string_view::npos && !id.empty()) {
    normalized = "minecraft:" + std::string(id);
    id = normalized;
  }
  for (std::size_t i = 1; i < kTypeDescs.size(); ++i) {
    if (kTypeDescs[i].id == id)
      return kTypeDescs[i].type;
  }
  return BlockEntityType::Unknown;
}

// Batch 4 的 36 个"骨架"类型已经全部提升为真实结构体（Batch 5/9/10）。
// 这里保留 SkeletonBlockEntity 结构体与查询函数以维持既有 API/测试编译，但
// **49 个协议 BlockEntityType 均已不再是骨架**（0 / 49）。
bool SkeletonBlockEntity::isSkeletonType(BlockEntityType) noexcept {
  return false;
}

const nbt::Tag *skeletonBlockEntityField(const BlockEntity &be,
                                         std::string_view key) noexcept {
  if (!SkeletonBlockEntity::isSkeletonType(be.type))
    return nullptr;
  const auto &skeleton = static_cast<const SkeletonBlockEntity &>(be);
  const auto keys = blockEntityTypeDesc(be.type).knownNbtFields;
  for (std::size_t i = 0; i < keys.size() && i < skeleton.fields.size(); ++i) {
    if (keys[i] == key)
      return skeleton.field(i);
  }
  return nullptr;
}

void SkeletonBlockEntity::setField(std::size_t index, nbt::Tag value) {
  if (index >= fields.size())
    return;
  fields[index] = std::move(value);
  known[index] = !fields[index].isEnd();
}

BlockEntityType blockEntityTypeForBlock(const BlockState &state) noexcept {
  return state.block().blockEntityType();
}

bool baseEntityBlockTriggerEvent(World &world, Pos pos, const BlockState &state,
                                 int type, int data) {
  const auto be = world.getBlockEntity(pos);
  if (!be)
    return false;
  const auto &desc = blockEntityTypeDesc(be->type);
  if (!desc.triggerEvent)
    return false;
  return desc.triggerEvent(world, pos, state, *be, type, data);
}

nbt::Tag saveBlockEntityWithId(const BlockEntity &be) {
  if (be.type == BlockEntityType::Unknown) {
    const auto &unk = static_cast<const UnknownBlockEntity &>(be);
    nbt::Tag out = unk.rawNbt;
    if (!out.isCompound())
      out = nbt::Tag::makeCompound();
    if (!unk.rawId.empty())
      setCompoundField(out, "id", makeStringTag(unk.rawId));
    setPosFields(out, be.pos);
    return out;
  }

  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
  nbt::Tag out = (be.extraNbt && be.extraNbt->isCompound())
                     ? *be.extraNbt
                     : nbt::Tag::makeCompound();
  setCompoundField(out, "id", makeStringTag(std::string(desc.id)));
  setPosFields(out, be.pos);
  if (desc.saveAdditional)
    desc.saveAdditional(be, out);
  return out;
}

bool canUnlockContainer(const std::optional<nbt::Tag> &lockKey,
                        const ItemStack &held);

namespace {
std::string canonicalLockId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

bool matchLockItemSet(const nbt::Tag &itemsTag, const ItemStack &held) {
  if (held.empty())
    return false;
  if (itemsTag.isString()) {
    const std::string_view spec = itemsTag.asStringView();
    if (spec.starts_with('#')) {
      return itemHasTag(held.id(), canonicalLockId(spec.substr(1)))
          .value_or(false);
    }
    return canonicalLockId(spec) == held.id();
  }
  if (itemsTag.isList()) {
    for (const nbt::Tag &elem : itemsTag.asList()) {
      if (elem.isString() && canonicalLockId(elem.asStringView()) == held.id())
        return true;
    }
    return false;
  }
  return false;
}

bool matchLockCount(const nbt::Tag &countTag, int count) {
  if (countTag.isInteger())
    return count == countTag.asNumber();
  if (countTag.isCompound()) {
    if (const nbt::Tag *minTag = countTag.get("min");
        minTag && minTag->isInteger() && count < minTag->asNumber()) {
      return false;
    }
    if (const nbt::Tag *maxTag = countTag.get("max");
        maxTag && maxTag->isInteger() && count > maxTag->asNumber()) {
      return false;
    }
    return true;
  }
  return false;
}
bool matchLockDoubleBounds(const nbt::Tag &boundsTag, double value) {
  if (boundsTag.isNumeric()) {
    const double expected = boundsTag.isInteger()
                                ? static_cast<double>(boundsTag.asNumber())
                                : boundsTag.asReal();
    return value == expected;
  }
  if (boundsTag.isCompound()) {
    if (const nbt::Tag *minTag = boundsTag.get("min"); minTag && minTag->isNumeric()) {
      const double minV = minTag->isInteger()
                              ? static_cast<double>(minTag->asNumber())
                              : minTag->asReal();
      if (value < minV)
        return false;
    }
    if (const nbt::Tag *maxTag = boundsTag.get("max"); maxTag && maxTag->isNumeric()) {
      const double maxV = maxTag->isInteger()
                              ? static_cast<double>(maxTag->asNumber())
                              : maxTag->asReal();
      if (value > maxV)
        return false;
    }
    return true;
  }
  return false;
}

bool matchIdOrHolderSet(const nbt::Tag &specTag, std::string_view actualId) {
  const std::string normActual = canonicalLockId(actualId);
  if (specTag.isString()) {
    const std::string_view spec = specTag.asStringView();
    if (spec.starts_with('#')) {
      const std::string tagId = canonicalLockId(spec.substr(1));
      if (const EnchantmentSpec *es = findEnchantmentSpec(normActual))
        return enchantmentInTag(*es, tagId);
      return false;
    }
    return canonicalLockId(spec) == normActual;
  }
  if (specTag.isList()) {
    for (const nbt::Tag &el : specTag.asList()) {
      if (el.isString() && canonicalLockId(el.asStringView()) == normActual)
        return true;
    }
    return false;
  }
  return false;
}

bool nbtSubsetMatches(const nbt::Tag &pattern, const nbt::Tag &target) {
  if (pattern.isCompound()) {
    if (!target.isCompound())
      return false;
    for (const auto &[k, v] : pattern.asCompound()) {
      const nbt::Tag *actual = target.get(k);
      if (!actual || !nbtSubsetMatches(v, *actual))
        return false;
    }
    return true;
  }
  if (pattern.isList()) {
    if (!target.isList())
      return false;
    const auto &patList = pattern.asList();
    const auto &tgtList = target.asList();
    if (patList.empty())
      return tgtList.empty();
    for (const nbt::Tag &patEl : patList) {
      bool matched = false;
      for (const nbt::Tag &tgtEl : tgtList) {
        if (nbtSubsetMatches(patEl, tgtEl)) {
          matched = true;
          break;
        }
      }
      if (!matched)
        return false;
    }
    return true;
  }
  return pattern == target;
}

template <typename ElemT, typename PredFn>
bool matchLockCollectionPredicate(const nbt::Tag &predTag,
                                  const std::vector<ElemT> &items,
                                  PredFn matchElem) {
  if (!predTag.isCompound())
    return false;
  if (const nbt::Tag *sizeTag = predTag.get("size")) {
    if (!matchLockCount(*sizeTag, static_cast<int>(items.size())))
      return false;
  }
  if (const nbt::Tag *containsTag = predTag.get("contains");
      containsTag && containsTag->isList()) {
    for (const nbt::Tag &req : containsTag->asList()) {
      bool anyMatch = false;
      for (const ElemT &item : items) {
        if (matchElem(req, item)) {
          anyMatch = true;
          break;
        }
      }
      if (!anyMatch)
        return false;
    }
  }
  if (const nbt::Tag *countTag = predTag.get("count");
      countTag && countTag->isList()) {
    for (const nbt::Tag &entry : countTag->asList()) {
      if (!entry.isCompound())
        return false;
      const nbt::Tag *testTag = entry.get("test");
      const nbt::Tag *cntTag = entry.get("count");
      if (!testTag || !cntTag)
        return false;
      int matches = 0;
      for (const ElemT &item : items) {
        if (matchElem(*testTag, item))
          ++matches;
      }
      if (!matchLockCount(*cntTag, matches))
        return false;
    }
  }
  return true;
}

bool matchLockItemPredicateTag(const nbt::Tag &predTag, const ItemStack &stack) {
  return canUnlockContainer(predTag, stack);
}

bool matchLockEnchantments(const nbt::Tag &reqVal,
                           const std::map<std::string, int> &enchMap) {
  if (reqVal.isList()) {
    for (const nbt::Tag &ep : reqVal.asList()) {
      if (!ep.isCompound())
        return false;
      const nbt::Tag *enchs = ep.get("enchantments");
      const nbt::Tag *levels = ep.get("levels");
      bool found = false;
      for (const auto &[eid, lvl] : enchMap) {
        if (enchs && !matchIdOrHolderSet(*enchs, eid))
          continue;
        if (levels && !matchLockCount(*levels, lvl))
          continue;
        found = true;
        break;
      }
      if (!found)
        return false;
    }
    return true;
  }
  if (reqVal.isCompound()) {
    for (const auto &[k, v] : reqVal.asCompound()) {
      auto it = enchMap.find(canonicalLockId(k));
      if (it == enchMap.end() || !matchLockCount(v, it->second))
        return false;
    }
    return true;
  }
  return false;
}

bool matchLockAttributeModifierEntry(const nbt::Tag &predTag,
                                     const nbt::Tag &entryTag) {
  if (!predTag.isCompound() || !entryTag.isCompound())
    return false;
  if (const nbt::Tag *attrPred = predTag.get("attribute")) {
    const nbt::Tag *actualAttr = entryTag.get("type");
    if (!actualAttr)
      actualAttr = entryTag.get("attribute");
    if (!actualAttr || !actualAttr->isString() ||
        !matchIdOrHolderSet(*attrPred, actualAttr->asStringView())) {
      return false;
    }
  }
  if (const nbt::Tag *idPred = predTag.get("id");
      idPred && idPred->isString()) {
    const nbt::Tag *actualId = entryTag.get("id");
    if (!actualId || !actualId->isString() ||
        canonicalLockId(actualId->asStringView()) !=
            canonicalLockId(idPred->asStringView())) {
      return false;
    }
  }
  if (const nbt::Tag *amtPred = predTag.get("amount")) {
    const nbt::Tag *actualAmt = entryTag.get("amount");
    if (!actualAmt || !actualAmt->isNumeric())
      return false;
    const double amt = actualAmt->isInteger()
                           ? static_cast<double>(actualAmt->asNumber())
                           : actualAmt->asReal();
    if (!matchLockDoubleBounds(*amtPred, amt))
      return false;
  }
  if (const nbt::Tag *opPred = predTag.get("operation");
      opPred && opPred->isString()) {
    const nbt::Tag *actualOp = entryTag.get("operation");
    if (!actualOp || !actualOp->isString() ||
        actualOp->asStringView() != opPred->asStringView()) {
      return false;
    }
  }
  if (const nbt::Tag *slotPred = predTag.get("slot");
      slotPred && slotPred->isString()) {
    const nbt::Tag *actualSlot = entryTag.get("slot");
    const std::string_view slotView =
        (actualSlot && actualSlot->isString()) ? actualSlot->asStringView()
                                               : std::string_view("any");
    if (slotView != slotPred->asStringView())
      return false;
  }
  return true;
}

bool matchLockFireworkExplosion(const nbt::Tag &predTag,
                                const FireworkExplosionData &ex) {
  if (!predTag.isCompound())
    return false;
  static constexpr std::array<std::string_view, 5> kShapes{
      "small_ball", "large_ball", "star", "creeper", "burst"};
  if (const nbt::Tag *shapeTag = predTag.get("shape");
      shapeTag && shapeTag->isString()) {
    const std::string_view actualShape =
        ex.shape < kShapes.size() ? kShapes[ex.shape] : std::string_view{};
    if (actualShape != shapeTag->asStringView())
      return false;
  }
  if (const nbt::Tag *twinkleTag = predTag.get("has_twinkle");
      twinkleTag && twinkleTag->isInteger()) {
    if ((twinkleTag->asNumber() != 0) != ex.hasTwinkle)
      return false;
  }
  if (const nbt::Tag *trailTag = predTag.get("has_trail");
      trailTag && trailTag->isInteger()) {
    if ((trailTag->asNumber() != 0) != ex.hasTrail)
      return false;
  }
  return true;
}

bool matchLockComponentSubPredicate(const std::string &normKey,
                                    const nbt::Tag &reqVal,
                                    const ItemStack &held,
                                    const nbt::Tag *heldComps) {
  if (normKey == "minecraft:damage") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *damageComp = heldComps->get("minecraft:damage");
    if (!damageComp || !damageComp->isInteger())
      return false;
    const int dmg = static_cast<int>(damageComp->asNumber());
    int maxDmg = 0;
    if (const nbt::Tag *maxDmgComp = heldComps->get("minecraft:max_damage");
        maxDmgComp && maxDmgComp->isInteger()) {
      maxDmg = static_cast<int>(maxDmgComp->asNumber());
    }
    if (reqVal.isInteger())
      return dmg == reqVal.asNumber();
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *durTag = reqVal.get("durability")) {
      if (!matchLockCount(*durTag, maxDmg - dmg))
        return false;
    }
    if (const nbt::Tag *dmgTag = reqVal.get("damage")) {
      if (!matchLockCount(*dmgTag, dmg))
        return false;
    }
    return true;
  }
  if (normKey == "minecraft:enchantments") {
    const auto *ench = held.components
                           ? held.components->get<ComponentId::Enchantments>()
                           : nullptr;
    if (!ench || ench->empty())
      return reqVal.isList() && reqVal.asList().empty();
    return matchLockEnchantments(reqVal, *ench);
  }
  if (normKey == "minecraft:stored_enchantments") {
    const auto *ench =
        held.components
            ? held.components->get<ComponentId::StoredEnchantments>()
            : nullptr;
    if (!ench || ench->empty())
      return reqVal.isList() && reqVal.asList().empty();
    return matchLockEnchantments(reqVal, *ench);
  }
  if (normKey == "minecraft:custom_data") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *actual = heldComps->get("minecraft:custom_data");
    if (!actual)
      return false;
    if (reqVal.isString()) {
      command::StringReader sr(reqVal.asStringView());
      command::CommandSyntaxError err;
      auto parsed = command::parseSnbtCompound(sr, &err);
      if (!parsed || sr.canRead())
        return false;
      return nbtSubsetMatches(*parsed, *actual);
    }
    return nbtSubsetMatches(reqVal, *actual);
  }
  if (normKey == "minecraft:potion_contents") {
    const auto *pc = held.components
                         ? held.components->get<ComponentId::PotionContents>()
                         : nullptr;
    if (!pc || pc->potionId.empty())
      return false;
    const nbt::Tag *potSpec = &reqVal;
    if (reqVal.isCompound()) {
      if (const nbt::Tag *p = reqVal.get("potion"))
        potSpec = p;
      else
        return nbtSubsetMatches(reqVal, heldComps && heldComps->isCompound()
                                            ? *heldComps->get(normKey)
                                            : nbt::Tag{});
    }
    return matchIdOrHolderSet(*potSpec, pc->potionId);
  }
  if (normKey == "minecraft:attribute_modifiers") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *actual = heldComps->get("minecraft:attribute_modifiers");
    std::vector<nbt::Tag> entries;
    if (actual) {
      if (actual->isList())
        entries = actual->asList();
      else if (actual->isCompound()) {
        if (const nbt::Tag *mods = actual->get("modifiers");
            mods && mods->isList())
          entries = mods->asList();
      }
    }
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *modsPred = reqVal.get("modifiers")) {
      return matchLockCollectionPredicate(*modsPred, entries,
                                          matchLockAttributeModifierEntry);
    }
    return true;
  }
  if (normKey == "minecraft:container") {
    if (!held.components)
      return false;
    std::vector<ItemStack> nonEmpty;
    if (const auto *ci = held.components->get<ComponentId::Container>()) {
      for (const ItemStack &it : *ci) {
        if (!it.empty())
          nonEmpty.push_back(it);
      }
    }
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *itemsPred = reqVal.get("items")) {
      return matchLockCollectionPredicate(*itemsPred, nonEmpty,
                                          matchLockItemPredicateTag);
    }
    return true;
  }
  if (normKey == "minecraft:bundle_contents") {
    if (!held.components)
      return false;
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *itemsPred = reqVal.get("items")) {
      static const ItemStackList kEmptyList;
      const auto *bc = held.components->get<ComponentId::BundleContents>();
      return matchLockCollectionPredicate(*itemsPred, bc ? *bc : kEmptyList,
                                          matchLockItemPredicateTag);
    }
    return true;
  }
  if (normKey == "minecraft:written_book_content") {
    const auto *bookPtr =
        held.components ? held.components->get<ComponentId::WrittenBookContent>()
                        : nullptr;
    if (!bookPtr)
      return false;
    const WrittenBookContent &book = *bookPtr;
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *author = reqVal.get("author");
        author && author->isString() && author->asStringView() != book.author) {
      return false;
    }
    if (const nbt::Tag *title = reqVal.get("title");
        title && title->isString() && title->asStringView() != book.title) {
      return false;
    }
    if (const nbt::Tag *gen = reqVal.get("generation");
        gen && !matchLockCount(*gen, book.generation)) {
      return false;
    }
    if (const nbt::Tag *res = reqVal.get("resolved");
        res && res->isInteger() && ((res->asNumber() != 0) != book.resolved)) {
      return false;
    }
    if (const nbt::Tag *pagesPred = reqVal.get("pages")) {
      return matchLockCollectionPredicate(
          *pagesPred, book.pages,
          [](const nbt::Tag &req, const std::string &page) {
            if (req.isString())
              return req.asStringView() == page;
            if (auto txt = DataFixer::textComponentTagToString(req))
              return *txt == page;
            return false;
          });
    }
    return true;
  }
  if (normKey == "minecraft:writable_book_content") {
    if (!held.components)
      return false;
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *pagesPred = reqVal.get("pages")) {
      static const std::vector<std::string> kEmptyPages;
      const auto *wb = held.components->get<ComponentId::WritableBookContent>();
      return matchLockCollectionPredicate(
          *pagesPred, wb ? wb->pages : kEmptyPages,
          [](const nbt::Tag &req, const std::string &page) {
            return req.isString() && req.asStringView() == page;
          });
    }
    return true;
  }
  if (normKey == "minecraft:fireworks") {
    const auto *fwPtr = held.components
                            ? held.components->get<ComponentId::Fireworks>()
                            : nullptr;
    if (!fwPtr)
      return false;
    const FireworksData &fw = *fwPtr;
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *dur = reqVal.get("flight_duration");
        dur && !matchLockCount(*dur, fw.flightDuration)) {
      return false;
    }
    if (const nbt::Tag *expPred = reqVal.get("explosions")) {
      return matchLockCollectionPredicate(*expPred, fw.explosions,
                                          matchLockFireworkExplosion);
    }
    return true;
  }
  if (normKey == "minecraft:firework_explosion") {
    const auto *fe = held.components
                         ? held.components->get<ComponentId::FireworkExplosion>()
                         : nullptr;
    if (!fe)
      return false;
    return matchLockFireworkExplosion(reqVal, *fe);
  }
  if (normKey == "minecraft:trim") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *actual = heldComps->get("minecraft:trim");
    if (!actual || !actual->isCompound())
      return false;
    if (!reqVal.isCompound())
      return false;
    if (const nbt::Tag *mat = reqVal.get("material")) {
      const nbt::Tag *am = actual->get("material");
      if (!am || !am->isString() || !matchIdOrHolderSet(*mat, am->asStringView()))
        return false;
    }
    if (const nbt::Tag *pat = reqVal.get("pattern")) {
      const nbt::Tag *ap = actual->get("pattern");
      if (!ap || !ap->isString() || !matchIdOrHolderSet(*pat, ap->asStringView()))
        return false;
    }
    return true;
  }
  if (normKey == "minecraft:jukebox_playable") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *actual = heldComps->get("minecraft:jukebox_playable");
    if (!actual)
      return false;
    if (reqVal.isCompound()) {
      if (const nbt::Tag *songPred = reqVal.get("song")) {
        const nbt::Tag *actualSong =
            actual->isCompound() ? actual->get("song") : actual;
        if (!actualSong || !actualSong->isString() ||
            !matchIdOrHolderSet(*songPred, actualSong->asStringView())) {
          return false;
        }
      }
      return true;
    }
    return *actual == reqVal;
  }
  if (normKey == "minecraft:villager/variant") {
    if (!heldComps || !heldComps->isCompound())
      return false;
    const nbt::Tag *actual = heldComps->get("minecraft:villager/variant");
    return actual && actual->isString() &&
           matchIdOrHolderSet(reqVal, actual->asStringView());
  }
  if (!heldComps || !heldComps->isCompound())
    return false;
  const nbt::Tag *actual = heldComps->get(normKey);
  if (!actual)
    return false;
  if (reqVal.isCompound() && reqVal.asCompound().empty())
    return true;
  return *actual == reqVal;
}

nbt::Tag normalizeLockTextComponentTag(const nbt::Tag &tag) {
  if (tag.isCompound()) {
    const auto &c = tag.asCompound();
    if (c.size() == 1) {
      if (const nbt::Tag *text = tag.get("text"); text && text->isString())
        return *text;
    }
  }
  return tag;
}

nbt::Tag buildEffectiveItemComponentsMap(const ItemStack &held) {
  nbt::Tag effective = nbt::Tag::makeCompound();
  if (held.empty())
    return effective;
  auto applyLayer = [&](const nbt::Tag *layer) {
    if (!layer || !layer->isCompound())
      return;
    for (const auto &[rawKey, val] : layer->asCompound()) {
      if (rawKey.empty() || rawKey.front() == '!')
        continue;
      const std::string normKey = canonicalLockId(rawKey);
      if (itemIsComponentRemoved(held, normKey))
        continue;
      effective.put(normKey, val);
    }
  };
  const nbt::Tag &prototype = detail::itemPrototypeData();
  applyLayer(prototype.get("common"));
  if (const nbt::Tag *items = prototype.get("items"))
    applyLayer(items->get(held.id()));
  const nbt::Tag encoded = encodeItemStackNbt(held, true);
  applyLayer(encoded.get("components"));
  return effective;
}

std::optional<nbt::Tag> normalizeLockRequiredComponent(
    const ItemStack &held, const std::string &normKey, const nbt::Tag &reqVal) {
  if (normKey == "minecraft:custom_name" || normKey == "minecraft:item_name")
    return normalizeLockTextComponentTag(reqVal);
  nbt::Tag probe = nbt::Tag::makeCompound();
  probe.put("id", nbt::Tag::makeString(std::string(held.id())));
  probe.put("count", nbt::Tag::makeInt(1));
  nbt::Tag comps = nbt::Tag::makeCompound();
  comps.put(normKey, reqVal);
  probe.put("components", std::move(comps));
  if (auto decoded = decodeItemStackNbt(probe)) {
    const nbt::Tag reencoded = encodeItemStackNbt(*decoded, true);
    if (const nbt::Tag *reComps = reencoded.get("components");
        reComps && reComps->isCompound()) {
      if (const nbt::Tag *norm = reComps->get(normKey))
        return *norm;
    }
  }
  return reqVal;
}

bool lockComponentTagsEqual(const std::string &normKey, const nbt::Tag &actual,
                            const nbt::Tag &expected) {
  if (normKey == "minecraft:custom_name" || normKey == "minecraft:item_name") {
    return normalizeLockTextComponentTag(actual) ==
           normalizeLockTextComponentTag(expected);
  }
  if (actual == expected)
    return true;
  if (actual.isInteger() && expected.isInteger())
    return actual.asNumber() == expected.asNumber();
  if ((actual.isFloat() || actual.isDouble()) &&
      (expected.isFloat() || expected.isDouble()))
    return actual.asReal() == expected.asReal();
  return false;
}

} // namespace

bool canUnlockContainer(const std::optional<nbt::Tag> &lockKey,
                        const ItemStack &held) {
  if (!lockKey.has_value() || lockKey->isEnd())
    return true;
  if (lockKey->isString()) {
    const std::string_view secret = lockKey->asStringView();
    if (secret.empty())
      return true;
    const nbt::Tag *cnTag =
        held.components ? held.components->customNameTag() : nullptr;
    return !held.empty() && cnTag && cnTag->isString() &&
           cnTag->asStringView() == secret;
  }
  if (!lockKey->isCompound())
    return false;
  const auto &root = lockKey->asCompound();
  if (root.empty())
    return true;
  if (const nbt::Tag *items = lockKey->get("items")) {
    if (!matchLockItemSet(*items, held))
      return false;
  }
  if (const nbt::Tag *count = lockKey->get("count")) {
    if (!matchLockCount(*count, held.empty() ? 0 : held.count))
      return false;
  }
  std::optional<nbt::Tag> effectiveComps;
  auto getEffectiveComps = [&]() -> const nbt::Tag & {
    if (!effectiveComps)
      effectiveComps = buildEffectiveItemComponentsMap(held);
    return *effectiveComps;
  };
  if (const nbt::Tag *components = lockKey->get("components")) {
    if (!components->isCompound())
      return false;
    const auto &reqMap = components->asCompound();
    if (!reqMap.empty()) {
      if (held.empty())
        return false;
      const nbt::Tag &heldComps = getEffectiveComps();
      for (const auto &[rawKey, reqVal] : reqMap) {
        const std::string normKey = canonicalLockId(rawKey);
        const nbt::Tag *actual = heldComps.get(normKey);
        if (!actual)
          return false;
        const auto expected = normalizeLockRequiredComponent(held, normKey, reqVal);
        if (!expected || !lockComponentTagsEqual(normKey, *actual, *expected))
          return false;
      }
    }
  }
  if (const nbt::Tag *predicates = lockKey->get("predicates");
      predicates && predicates->isCompound() &&
      !predicates->asCompound().empty()) {
    if (held.empty())
      return false;
    const nbt::Tag &heldComps = getEffectiveComps();
    for (const auto &[rawKey, reqVal] : predicates->asCompound()) {
      const std::string normKey = canonicalLockId(rawKey);
      if (!matchLockComponentSubPredicate(normKey, reqVal, held, &heldComps))
        return false;
    }
  }
  return true;
}

std::shared_ptr<BlockEntity> loadBlockEntityFromNbt(const nbt::Tag &tag,
                                                    const BlockState &state) {
  if (!tag.isCompound())
    return nullptr;
  const nbt::Tag *idTag = tag.get("id");
  const std::string rawId =
      (idTag && idTag->isString()) ? idTag->asString() : "";

  auto readCoord = [&](const char *key) -> int {
    const nbt::Tag *t = tag.get(key);
    return (t && t->isInteger()) ? static_cast<int>(t->asNumber()) : 0;
  };
  const Pos pos{readCoord("x"), readCoord("y"), readCoord("z")};

  BlockEntityType type = blockEntityTypeById(rawId);
  if (type == BlockEntityType::Unknown && rawId == "DUMMY") {
    type = blockEntityTypeForBlock(state);
  }
  if (type == BlockEntityType::Unknown) {
    return std::make_shared<UnknownBlockEntity>(pos, rawId, tag, state);
  }
  if (blockEntityTypeForBlock(state) != type) {
    return nullptr;
  }
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(type);
  if (!desc.create)
    return nullptr;
  std::shared_ptr<BlockEntity> be = desc.create(pos, state);
  if (!be)
    return nullptr;
  if (desc.loadAdditional)
    desc.loadAdditional(*be, tag);
  captureExtraFields(*be, tag, desc.knownNbtFields);
  return be;
}

void removeBlockEntityComponentsFromTag(BlockEntityType type, nbt::Tag &tag) {
  if (!tag.isCompound())
    return;
  tag.erase("components");
  if (isContainerBlockEntityType(type)) {
    tag.erase("CustomName");
    tag.erase("lock");
    tag.erase("Items");
    if (isRandomizableContainerBlockEntityType(type)) {
      tag.erase("LootTable");
      tag.erase("LootTableSeed");
    }
    return;
  }
  switch (type) {
  case BlockEntityType::Beehive:
    tag.erase("bees");
    break;
  case BlockEntityType::Skull:
    tag.erase("profile");
    tag.erase("note_block_sound");
    tag.erase("custom_name");
    break;
  case BlockEntityType::DecoratedPot:
    tag.erase("sherds");
    tag.erase("item");
    break;
  case BlockEntityType::Banner:
    tag.erase("patterns");
    tag.erase("CustomName");
    break;
  case BlockEntityType::Beacon:
    tag.erase("CustomName");
    tag.erase("lock");
    break;
  case BlockEntityType::EnchantingTable:
    tag.erase("CustomName");
    break;
  case BlockEntityType::Campfire:
  case BlockEntityType::ChiseledBookshelf:
  case BlockEntityType::Shelf:
    tag.erase("Items");
    break;
  default:
    break;
  }
}

BlockState applyBlockStateComponent(const BlockState &placedState,
                                    const ItemStack &stack) {
  const auto *bs = stack.components
                       ? stack.components->get<ComponentId::BlockState>()
                       : nullptr;
  if (!bs || bs->empty() || !placedState.isSchemaState()) {
    return placedState;
  }
  const Block &block = placedState.block();
  const StateDefinition &def = block.stateDefinition();
  std::uint32_t variant = placedState.variant();
  for (const auto &[propName, propVal] : *bs) {
    std::uint32_t nextVariant = variant;
    if (def.with(variant, propName, propVal, nextVariant))
      variant = nextVariant;
  }
  if (variant == placedState.variant())
    return placedState;
  return BlockState::fromId(block.firstState() + variant);
}

bool applyTypedBlockEntityData(World &world, Pos pos,
                               const BlockState &placedState,
                               const ItemStack &stack, bool allowOpOnly) {
  if (!stack.components ||
      itemIsComponentRemoved(stack, "minecraft:block_entity_data")) {
    return false;
  }
  const nbt::Tag *customData =
      stack.components->getExtra(ComponentId::BlockEntityData);
  if (!customData || !customData->isCompound())
    return false;
  const nbt::Tag *idTag = customData->get("id");
  if (!idTag || !idTag->isString() || idTag->asStringView().empty())
    return false;
  const BlockEntityType dataType = blockEntityTypeById(idTag->asStringView());
  const BlockEntityType blockType = blockEntityTypeForBlock(placedState);
  if (dataType == BlockEntityType::Unknown ||
      blockType == BlockEntityType::Unknown || blockType != dataType) {
    return false;
  }
  if (blockEntityTypeOnlyOpCanSetNbt(blockType) && !allowOpOnly)
    return false;

  auto be = world.getBlockEntity(pos);
  if (!be) {
    if (isContainerBlockEntityType(blockType))
      ensureContainerBlockEntity(world, pos, placedState);
    else
      world.ensureBlockEntity(pos, placedState);
    be = world.getBlockEntity(pos);
  }
  if (!be || be->type != blockType)
    return false;

  nbt::Tag entityTag = saveBlockEntityWithId(*be);
  entityTag.erase("id");
  entityTag.erase("x");
  entityTag.erase("y");
  entityTag.erase("z");
  const nbt::Tag oldTag = entityTag;

  auto mergeCompounds = [](auto &self, nbt::Tag &dst, const nbt::Tag &src,
                           bool skipMeta) -> void {
    if (!src.isCompound())
      return;
    if (!dst.isCompound())
      dst = nbt::Tag::makeCompound();
    for (const auto &[k, v] : src.asCompound()) {
      if (skipMeta && (k == "id" || k == "x" || k == "y" || k == "z"))
        continue;
      if (v.isCompound()) {
        if (nbt::Tag *existing = dst.get(k); existing && existing->isCompound()) {
          self(self, *existing, v, false);
          continue;
        }
      }
      dst.put(k, v);
    }
  };
  mergeCompounds(mergeCompounds, entityTag, *customData, true);
  if (entityTag == oldTag)
    return false;

  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(blockType);
  be->cachedState = placedState;
  if (desc.loadAdditional)
    desc.loadAdditional(*be, entityTag);
  be->extraNbt.reset();
  captureExtraFields(*be, entityTag, desc.knownNbtFields);
  if (auto *container = blockEntityCast<ContainerBlockEntity>(be.get())) {
    container->setChanged(world);
    world.notifyBlockEntityUpdate(pos);
  } else {
    if (desc.notifyMutation)
      desc.notifyMutation(world, pos);
    if (desc.clientSynced())
      world.notifyBlockEntityUpdate(pos);
  }
  return true;
}

void applyItemComponentsToBlockEntity(BlockEntity &entity,
                                      const ItemStack &stack) {
  if (!stack.components || stack.components->empty())
    return;
  const ItemComponentData &comp = *stack.components;
  const nbt::Tag encoded = encodeItemStackNbt(stack, true);
  const nbt::Tag *compsTag = encoded.get("components");
  auto findComp = [&](std::string_view key) -> const nbt::Tag * {
    if (!compsTag || !compsTag->isCompound())
      return nullptr;
    const nbt::Tag *val = compsTag->get(key);
    return (val && !val->isEnd()) ? val : nullptr;
  };
  auto extractCustomNameTag = [&]() -> std::optional<nbt::Tag> {
    if (const nbt::Tag *cnTag = comp.customNameTag(); cnTag && !cnTag->isEnd()) {
      if (!cnTag->isString() || !cnTag->asStringView().empty())
        return *cnTag;
    }
    if (const nbt::Tag *cn = findComp("minecraft:custom_name"))
      return *cn;
    return std::nullopt;
  };
  auto parseContainerLoot = [](const nbt::Tag &lootTag,
                               std::optional<std::string> &tableOut,
                               std::int64_t &seedOut) {
    if (!lootTag.isCompound())
      return;
    const nbt::Tag *lt = lootTag.get("loot_table");
    if (!lt || !lt->isString() || lt->asStringView().empty())
      return;
    tableOut = lt->asString();
    seedOut = 0;
    if (const nbt::Tag *sd = lootTag.get("seed"); sd && sd->isInteger())
      seedOut = sd->asNumber();
  };

  std::vector<std::string_view> implicitKeys{
      "minecraft:block_entity_data",
      "minecraft:block_state",
  };
  auto markImplicit = [&](std::string_view key) {
    implicitKeys.push_back(key);
  };

  if (isContainerBlockEntityType(entity.type)) {
    auto &container = static_cast<ContainerBlockEntity &>(entity);
    const bool isRandomizable =
        isRandomizableContainerBlockEntityType(entity.type);
    markImplicit("minecraft:custom_name");
    markImplicit("minecraft:lock");
    markImplicit("minecraft:container");
    if (isRandomizable)
      markImplicit("minecraft:container_loot");

    if (auto nameTag = extractCustomNameTag()) {
      if (!entity.extraNbt || !entity.extraNbt->isCompound()) {
        entity.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      }
      setCompoundField(*entity.extraNbt, "CustomName", std::move(*nameTag));
    }
    if (const nbt::Tag *lockTag = findComp("minecraft:lock")) {
      container.lockKey = *lockTag;
    }
    if (const auto *ci = comp.get<ComponentId::Container>();
        ci && !ci->empty()) {
      const std::size_t n = std::min<std::size_t>(
          ci->size(), static_cast<std::size_t>(container.containerSize()));
      for (std::size_t i = 0; i < n; ++i) {
        if (!(*ci)[i].empty())
          container.setItem(static_cast<int>(i), (*ci)[i]);
      }
    }
    if (isRandomizable) {
      if (const nbt::Tag *lootTag = findComp("minecraft:container_loot")) {
        std::optional<std::string> table;
        std::int64_t seed = 0;
        parseContainerLoot(*lootTag, table, seed);
        if (table)
          container.setLootTable(std::move(table), seed);
      }
    }
  } else if (entity.type == BlockEntityType::Beehive) {
    auto &hive = static_cast<BeehiveBlockEntity &>(entity);
    markImplicit("minecraft:bees");
    if (const nbt::Tag *beesTag = findComp("minecraft:bees")) {
      const nbt::Tag *listTag = nullptr;
      if (beesTag->isList()) {
        listTag = beesTag;
      } else if (beesTag->isCompound()) {
        if (const nbt::Tag *inner = beesTag->get("bees");
            inner && inner->isList()) {
          listTag = inner;
        }
      }
      if (listTag) {
        hive.bees.clear();
        for (const nbt::Tag &entry : listTag->asList()) {
          if (entry.isCompound())
            hive.bees.push_back(entry);
        }
      }
    }
  } else if (entity.type == BlockEntityType::Skull) {
    auto &skull = static_cast<SkullBlockEntity &>(entity);
    markImplicit("minecraft:profile");
    markImplicit("minecraft:note_block_sound");
    markImplicit("minecraft:custom_name");
    if (const nbt::Tag *profileTag = findComp("minecraft:profile"))
      skull.profile = *profileTag;
    if (const nbt::Tag *soundTag = findComp("minecraft:note_block_sound");
        soundTag && soundTag->isString() && !soundTag->asStringView().empty()) {
      skull.noteBlockSound = soundTag->asString();
    }
    if (auto nameTag = extractCustomNameTag())
      skull.customName = std::move(*nameTag);
  } else if (entity.type == BlockEntityType::DecoratedPot) {
    auto &pot = static_cast<DecoratedPotBlockEntity &>(entity);
    markImplicit("minecraft:pot_decorations");
    markImplicit("minecraft:container");
    markImplicit("minecraft:container_loot");
    if (const nbt::Tag *decTag = findComp("minecraft:pot_decorations");
        decTag && decTag->isList()) {
      pot.sherds = {};
      pot.hasSherds = true;
      const auto &list = decTag->asList();
      for (std::size_t i = 0; i < list.size() && i < pot.sherds.size(); ++i) {
        if (list[i].isString())
          pot.sherds[i] = list[i].asString();
      }
      if (pot.decorationsEmpty())
        pot.hasSherds = false;
    }
    if (const auto *ci = comp.get<ComponentId::Container>();
        ci && !ci->empty() && !(*ci)[0].empty())
      pot.item = (*ci)[0];
    if (const nbt::Tag *lootTag = findComp("minecraft:container_loot")) {
      parseContainerLoot(*lootTag, pot.lootTable, pot.lootTableSeed);
    }
  } else if (entity.type == BlockEntityType::Banner) {
    auto &banner = static_cast<BannerBlockEntity &>(entity);
    markImplicit("minecraft:banner_patterns");
    markImplicit("minecraft:custom_name");
    if (const nbt::Tag *patternsTag = findComp("minecraft:banner_patterns")) {
      banner.patterns.clear();
      banner.rawPatterns.reset();
      bool parsed = patternsTag->isList();
      if (parsed) {
        std::vector<BannerPatternLayer> layers;
        for (const nbt::Tag &entry : patternsTag->asList()) {
          if (!entry.isCompound()) {
            parsed = false;
            break;
          }
          BannerPatternLayer layer;
          if (const nbt::Tag *pat = entry.get("pattern")) {
            if (pat->isString())
              layer.patternId = pat->asString();
            else if (const nbt::Tag *id = pat->get("id"); id && id->isString())
              layer.patternId = id->asString();
          }
          if (const nbt::Tag *col = entry.get("color"); col && col->isString())
            layer.color = col->asString();
          if (layer.patternId.empty()) {
            parsed = false;
            break;
          }
          layers.push_back(std::move(layer));
        }
        if (parsed)
          banner.patterns = std::move(layers);
      }
      if (!parsed)
        banner.rawPatterns = *patternsTag;
    }
    if (auto nameTag = extractCustomNameTag())
      banner.customName = std::move(*nameTag);
  } else if (entity.type == BlockEntityType::Beacon) {
    auto &beacon = static_cast<BeaconBlockEntity &>(entity);
    markImplicit("minecraft:custom_name");
    markImplicit("minecraft:lock");
    if (auto nameTag = extractCustomNameTag())
      beacon.customName = std::move(*nameTag);
    if (const nbt::Tag *lockTag = findComp("minecraft:lock"))
      beacon.lockKey = *lockTag;
  } else if (entity.type == BlockEntityType::EnchantingTable) {
    auto &table = static_cast<EnchantingTableBlockEntity &>(entity);
    markImplicit("minecraft:custom_name");
    if (auto nameTag = extractCustomNameTag())
      table.customName = std::move(*nameTag);
  } else if (entity.type == BlockEntityType::Campfire) {
    auto &campfire = static_cast<CampfireBlockEntity &>(entity);
    markImplicit("minecraft:container");
    if (const auto *ci = comp.get<ComponentId::Container>()) {
      const std::size_t n =
          std::min<std::size_t>(ci->size(), campfire.items.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (!(*ci)[i].empty())
          campfire.items[i] = (*ci)[i];
      }
    }
  } else if (entity.type == BlockEntityType::ChiseledBookshelf) {
    auto &shelf = static_cast<ChiseledBookShelfBlockEntity &>(entity);
    markImplicit("minecraft:container");
    if (const auto *ci = comp.get<ComponentId::Container>()) {
      const std::size_t n =
          std::min<std::size_t>(ci->size(), shelf.items.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (!(*ci)[i].empty())
          shelf.items[i] = (*ci)[i];
      }
    }
  } else if (entity.type == BlockEntityType::Shelf) {
    auto &shelf = static_cast<ShelfBlockEntity &>(entity);
    markImplicit("minecraft:container");
    if (const auto *ci = comp.get<ComponentId::Container>()) {
      const std::size_t n =
          std::min<std::size_t>(ci->size(), shelf.items.size());
      for (std::size_t i = 0; i < n; ++i) {
        if (!(*ci)[i].empty())
          shelf.items[i] = (*ci)[i];
      }
    }
  }

  if (compsTag && compsTag->isCompound()) {
    nbt::Tag residual = nbt::Tag::makeCompound();
    for (const auto &[rawKey, val] : compsTag->asCompound()) {
      if (rawKey.empty() || rawKey.front() == '!' || val.isEnd())
        continue;
      const std::string key = canonicalLockId(rawKey);
      bool isImplicit = false;
      for (std::string_view imp : implicitKeys) {
        if (imp == key) {
          isImplicit = true;
          break;
        }
      }
      if (!isImplicit)
        setCompoundField(residual, key, val);
    }
    if (!residual.asCompound().empty()) {
      if (!entity.extraNbt || !entity.extraNbt->isCompound()) {
        entity.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      }
      nbt::Tag merged = nbt::Tag::makeCompound();
      if (const nbt::Tag *existing = entity.extraNbt->get("components");
          existing && existing->isCompound()) {
        merged = *existing;
      }
      for (const auto &[k, v] : residual.asCompound())
        setCompoundField(merged, k, v);
      setCompoundField(*entity.extraNbt, "components", std::move(merged));
    }
  }
}

} // namespace tuff
