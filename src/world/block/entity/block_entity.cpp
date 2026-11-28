#include "redstone/world/block/entity/block_entity.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/block/entity/piston.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/level/block_entity_tickers.hpp"
#include "redstone/world/level/world.hpp"
#include "redstone/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace redstone {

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
  compound.type = 10;
  if (auto it = compound.compound.find(key); it != compound.compound.end()) {
    it->second = std::move(value);
    return;
  }
  compound.compoundOrder.push_back(key);
  compound.compound.emplace(std::move(key), std::move(value));
}

nbt::Tag makeIntTag(std::uint8_t type, std::int64_t value) {
  nbt::Tag tag;
  tag.type = type;
  tag.number = value;
  return tag;
}

nbt::Tag makeFloatTag(float value) {
  nbt::Tag tag;
  tag.type = 5;
  tag.real = value;
  return tag;
}

nbt::Tag makeStringTag(std::string value) {
  nbt::Tag tag;
  tag.type = 8;
  tag.text = std::move(value);
  return tag;
}

void setPosFields(nbt::Tag &out, Pos pos) {
  setCompoundField(out, "x", makeIntTag(3, pos.x));
  setCompoundField(out, "y", makeIntTag(3, pos.y));
  setCompoundField(out, "z", makeIntTag(3, pos.z));
}

nbt::Tag encodeBlockStateTag(const BlockState &state) {
  nbt::Tag tag;
  tag.type = 10;
  const BlockState effective = state.isAir() ? airState() : state;
  setCompoundField(
      tag, "Name",
      makeStringTag(effective.isAir() ? "minecraft:air" : effective.name()));
  const auto props = effective.properties();
  if (!props.empty()) {
    nbt::Tag ptag;
    ptag.type = 10;
    for (const auto &[k, v] : props)
      setCompoundField(ptag, k, makeStringTag(v));
    setCompoundField(tag, "Properties", std::move(ptag));
  }
  return tag;
}

std::optional<BlockState> decodeBlockStateTag(const nbt::Tag &tag) {
  if (tag.type != 10)
    return std::nullopt;
  const nbt::Tag *nameTag = tag.get("Name");
  if (!nameTag || nameTag->type != 8 || nameTag->text.empty())
    return std::nullopt;
  const Block *block = findBlockByName(nameTag->text);
  if (!block || !block->supported())
    return std::nullopt;
  std::map<std::string, std::string> props;
  if (const nbt::Tag *ptag = tag.get("Properties")) {
    if (ptag->type != 10)
      return std::nullopt;
    for (const auto &[k, v] : ptag->compound) {
      if (v.type != 8)
        return std::nullopt;
      props.emplace(k, v.text);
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
  if (src.type != 10 || src.compound.empty())
    return;
  auto appendExtra = [&](const std::string &key, const nbt::Tag &val) {
    if (key == "id" || key == "x" || key == "y" || key == "z" ||
        containsKey(knownKeys, key)) {
      return;
    }
    if (!be.extraNbt) {
      be.extraNbt = std::make_unique<nbt::Tag>();
      be.extraNbt->type = 10;
    }
    setCompoundField(*be.extraNbt, key, val);
  };
  if (!src.compoundOrder.empty()) {
    for (const std::string &key : src.compoundOrder) {
      if (auto it = src.compound.find(key); it != src.compound.end())
        appendExtra(key, it->second);
    }
    for (const auto &[key, val] : src.compound) {
      if (!be.extraNbt || !be.extraNbt->compound.contains(key))
        appendExtra(key, val);
    }
  } else {
    for (const auto &[key, val] : src.compound)
      appendExtra(key, val);
  }
}

constexpr std::array<std::string_view, 5> kPistonNbtFields{
    "blockState", "facing", "progress", "extending", "source"};
constexpr std::array<std::string_view, 3> kContainerNbtFields{
    "Items", "LootTable", "LootTableSeed"};
constexpr std::array<std::string_view, 4> kHopperNbtFields{
    "Items", "LootTable", "LootTableSeed", "TransferCooldown"};
constexpr std::array<std::string_view, 1> kComparatorNbtFields{
    "OutputSignal"};
constexpr std::array<std::string_view, 5> kBrewingStandNbtFields{
    "Items", "LootTable", "LootTableSeed", "BrewTime", "Fuel"};
constexpr std::array<std::string_view, 8> kFurnaceNbtFields{
    "Items",
    "LootTable",
    "LootTableSeed",
    "cooking_time_spent",
    "cooking_total_time",
    "lit_time_remaining",
    "lit_total_time",
    "RecipesUsed"};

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
  if (const nbt::Tag *bs = in.get("blockState"); bs && bs->type == 10) {
    if (auto decoded = decodeBlockStateTag(*bs))
      p.movedState = *decoded;
  }
  if (const nbt::Tag *facing = in.get("facing");
      facing && facing->type >= 1 && facing->type <= 4) {
    if (facing->number >= 0 && facing->number <= 5)
      p.direction = static_cast<Direction>(facing->number);
  }
  if (const nbt::Tag *prog = in.get("progress");
      prog && (prog->type == 5 || prog->type == 6) && std::isfinite(prog->real)) {
    p.progress = p.progressO = static_cast<float>(prog->real);
  }
  if (const nbt::Tag *ext = in.get("extending");
      ext && ext->type >= 1 && ext->type <= 4) {
    p.extending = ext->number != 0;
  }
  if (const nbt::Tag *src = in.get("source");
      src && src->type >= 1 && src->type <= 4) {
    p.source = src->number != 0;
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
  (tickers.tickingPistonBlockEntities ? tickers.pendingPistonTickers
                                      : tickers.pistonTickers)
      .push_back(std::move(slot));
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
  if (c.trySaveLootTable(out))
    return;
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 10;
  for (int slot = 0; slot < c.containerSize(); ++slot) {
    const ItemStack &stack = c.getItem(slot);
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(stack, true);
    setCompoundField(entry, "Slot", makeIntTag(1, slot));
    list.list.push_back(std::move(entry));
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
  nbt::Tag recipesTag;
  recipesTag.type = 10;
  for (const auto &[recipeId, count] : furnace.recipesUsed)
    setCompoundField(recipesTag, recipeId, makeIntTag(3, count));
  setCompoundField(out, "RecipesUsed", std::move(recipesTag));
}

void containerLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &c = static_cast<ContainerBlockEntity &>(be);
  for (int i = 0; i < c.containerSize(); ++i)
    c.removeItemNoUpdate(i);
  if (c.tryLoadLootTable(in))
    return;
  if (const nbt::Tag *items = in.get("Items"); items && items->type == 9) {
    for (const nbt::Tag &entry : items->list) {
      if (entry.type != 10)
        continue;
      const nbt::Tag *slotTag = entry.get("Slot");
      if (!slotTag || slotTag->type < 1 || slotTag->type > 4)
        continue;
      const int slot =
          slotTag->type == 1
              ? static_cast<int>(static_cast<std::uint8_t>(slotTag->number))
              : static_cast<int>(slotTag->number);
      if (slot < 0 || slot >= c.containerSize())
        continue;
      if (auto decoded = decodeItemStackNbt(entry); decoded && !decoded->empty())
        c.setItem(slot, *decoded);
    }
  }
}

void hopperLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  containerLoadAdditional(be, in);
  auto &hopper = static_cast<HopperBlockEntity &>(be);
  if (const nbt::Tag *cd = in.get("TransferCooldown");
      cd && cd->type >= 1 && cd->type <= 4) {
    hopper.cooldownTime = static_cast<int>(cd->number);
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
      bt && bt->type >= 1 && bt->type <= 4) {
    stand.brewTime = static_cast<int>(bt->number);
  } else {
    stand.brewTime = 0;
  }
  if (stand.brewTime > 0) {
    stand.brewingIngredient = std::string(stand.getItem(3).id());
  } else {
    stand.brewingIngredient.clear();
  }
  if (const nbt::Tag *fuelTag = in.get("Fuel");
      fuelTag && fuelTag->type >= 1 && fuelTag->type <= 4) {
    stand.fuel = static_cast<int>(fuelTag->number);
  } else {
    stand.fuel = 0;
  }
}

void furnaceLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  containerLoadAdditional(be, in);
  auto &furnace = static_cast<AbstractFurnaceBlockEntity &>(be);
  auto readIntField = [&](const char *key, int fallback = 0) {
    const nbt::Tag *tag = in.get(key);
    return (tag && tag->type >= 1 && tag->type <= 4)
               ? static_cast<int>(tag->number)
               : fallback;
  };
  furnace.cookingTimer = readIntField("cooking_time_spent", 0);
  furnace.cookingTotalTime = readIntField("cooking_total_time", 0);
  furnace.litTimeRemaining = readIntField("lit_time_remaining", 0);
  furnace.litTotalTime = readIntField("lit_total_time", 0);
  furnace.recipesUsed.clear();
  if (const nbt::Tag *ru = in.get("RecipesUsed"); ru && ru->type == 10) {
    for (const auto &[recipeId, val] : ru->compound) {
      if (val.type >= 1 && val.type <= 4 && val.number > 0)
        furnace.recipesUsed[recipeId] = static_cast<int>(val.number);
    }
  }
}

void containerPreRemove(World &world, Pos pos, const BlockState &,
                        BlockEntity &be, bool dropItems) {
  auto &container = static_cast<ContainerBlockEntity &>(be);
  if (dropItems) {
    container.unpackLootTable(world, nullptr);
    dropContainerContents(world, pos, container);
  }
  container.removed = true;
  container.wakeWatchers(world);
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
  container.wakeWatchers(world);
}

void trappedChestPreRemove(World &world, Pos pos, const BlockState &oldState,
                           BlockEntity &be, bool dropItems) {
  containerPreRemove(world, pos, oldState, be, dropItems);
  world.updateNeighborsAt(pos, Blocks::TRAPPED_CHEST);
  world.updateNeighborsAt(pos.relative(Direction::Down), Blocks::TRAPPED_CHEST);
}

void containerOnDetach(World &world, BlockEntity &be) {
  static_cast<ContainerBlockEntity &>(be).wakeWatchers(world);
}

bool hopperUnregisterTicker(World &world, Pos pos) {
  auto &tickers = world.blockEntityTickers();
  if (auto it = tickers.containerTickerSlots.find(pos);
      it != tickers.containerTickerSlots.end()) {
    it->second->removed = true;
    tickers.containerTickerSlots.erase(it);
    return true;
  }
  return false;
}

void hopperOnBlockStateUpdated(World &world, Pos pos, const BlockState &state,
                               const std::shared_ptr<BlockEntity> &entity) {
  if (auto *h = blockEntityCast<HopperBlockEntity>(entity.get())) {
    h->facing = directionFromString(state.getView("facing", "down"));
    world.registerContainerTicker(
        pos, blockEntityCast<ContainerBlockEntity>(entity));
  }
}

void trappedChestOnOpenCountChanged(World &world, Pos pos,
                                    const BlockState &state,
                                    ContainerBlockEntity &) {
  world.updateNeighborsAt(pos, state.block());
  world.updateNeighborsAt(pos.relative(Direction::Down), state.block());
}

void barrelOnOpenCountChanged(World &world, Pos pos, const BlockState &state,
                              ContainerBlockEntity &entity) {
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
      sig && sig->type >= 1 && sig->type <= 4) {
    comp.outputSignal = static_cast<int>(sig->number);
  }
}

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
        &containerPreRemove) {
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

// ---------------------------------------------------------------------------
// Static descriptor table indexed by uint8_t(BlockEntityType)
// ---------------------------------------------------------------------------
constexpr auto kTypeDescs = std::array<BlockEntityTypeDesc,
                                       static_cast<std::size_t>(
                                           BlockEntityType::Count)>{
    BlockEntityTypeDesc{
        .type = BlockEntityType::Unknown,
        .id = "",
        .flags = 0,
        .buildUpdateTag = &noUpdateTag,
        .analogOutput = &zeroAnalogOutput,
        .notifyMutation = &defaultNotifyMutation,
    },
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
    makeContainerDesc(BlockEntityType::Chest, "minecraft:chest",
                      &createSimpleBlockEntity<ChestBlockEntity, false>, 2, 5,
                      "Chest", "Large Chest"),
    makeContainerDesc(BlockEntityType::TrappedChest, "minecraft:trapped_chest",
                      &createSimpleBlockEntity<ChestBlockEntity, true>, 2, 5,
                      "Trapped Chest", "Large Chest",
                      &trappedChestOnOpenCountChanged, &trappedChestPreRemove),
    makeContainerDesc(BlockEntityType::Barrel, "minecraft:barrel",
                      &createSimpleBlockEntity<BarrelBlockEntity>, 2, 5,
                      "Barrel", "Barrel", &barrelOnOpenCountChanged),
    makeContainerDesc(BlockEntityType::Dispenser, "minecraft:dispenser",
                      &createSimpleBlockEntity<DispenserBlockEntity, false>, 6,
                      6, "Dispenser", "Dispenser"),
    makeContainerDesc(BlockEntityType::Dropper, "minecraft:dropper",
                      &createSimpleBlockEntity<DispenserBlockEntity, true>, 6,
                      6, "Dropper", "Dropper"),
    makeHopperDesc(),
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
    makeContainerDesc(BlockEntityType::ShulkerBox, "minecraft:shulker_box",
                      &createSimpleBlockEntity<ShulkerBoxBlockEntity>, 20, 20,
                      "Shulker Box", "Shulker Box", nullptr,
                      &shulkerBoxPreRemove),
    makeBrewingStandDesc(),
    makeFurnaceDesc<BlockEntityType::Furnace>("minecraft:furnace", 14,
                                              "Furnace"),
    makeFurnaceDesc<BlockEntityType::BlastFurnace>("minecraft:blast_furnace",
                                                   10, "Blast Furnace"),
    makeFurnaceDesc<BlockEntityType::Smoker>("minecraft:smoker", 22, "Smoker"),
};

} // namespace

namespace detail {
void bindBlockEntityType(Block &block) {
  if (&block == &Blocks::MOVING_PISTON)
    block.blockEntityType_ = BlockEntityType::Piston;
  else if (&block == &Blocks::TRAPPED_CHEST)
    block.blockEntityType_ = BlockEntityType::TrappedChest;
  else if (block.isChest())
    block.blockEntityType_ = BlockEntityType::Chest;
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
  else
    block.blockEntityType_ = BlockEntityType::Unknown;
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

BlockEntityType blockEntityTypeForBlock(const BlockState &state) noexcept {
  return state.block().blockEntityType();
}

nbt::Tag saveBlockEntityWithId(const BlockEntity &be) {
  if (be.type == BlockEntityType::Unknown) {
    const auto &unk = static_cast<const UnknownBlockEntity &>(be);
    nbt::Tag out = unk.rawNbt;
    out.type = 10;
    if (!unk.rawId.empty())
      setCompoundField(out, "id", makeStringTag(unk.rawId));
    setPosFields(out, be.pos);
    return out;
  }

  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
  nbt::Tag out;
  if (be.extraNbt && be.extraNbt->type == 10)
    out = *be.extraNbt;
  out.type = 10;
  setCompoundField(out, "id", makeStringTag(std::string(desc.id)));
  setPosFields(out, be.pos);
  if (desc.saveAdditional)
    desc.saveAdditional(be, out);
  return out;
}

std::shared_ptr<BlockEntity> loadBlockEntityFromNbt(const nbt::Tag &tag,
                                                    const BlockState &state) {
  if (tag.type != 10)
    return nullptr;
  const nbt::Tag *idTag = tag.get("id");
  const std::string rawId = (idTag && idTag->type == 8) ? idTag->text : "";

  auto readCoord = [&](const char *key) -> int {
    const nbt::Tag *t = tag.get(key);
    return (t && t->type >= 1 && t->type <= 4) ? static_cast<int>(t->number)
                                               : 0;
  };
  const Pos pos{readCoord("x"), readCoord("y"), readCoord("z")};

  const BlockEntityType type = blockEntityTypeById(rawId);
  if (type == BlockEntityType::Unknown) {
    return std::make_shared<UnknownBlockEntity>(pos, rawId, tag, state);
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

} // namespace redstone
