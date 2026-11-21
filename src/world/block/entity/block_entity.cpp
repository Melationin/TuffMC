#include "redstone/world/block/entity/block_entity.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/block/entity/piston.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/level/engine.hpp"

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

nbt::Tag makeByteTag(std::int8_t value) {
  nbt::Tag tag;
  tag.type = 1;
  tag.number = value;
  return tag;
}

nbt::Tag makeIntTag(std::int32_t value) {
  nbt::Tag tag;
  tag.type = 3;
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

std::span<const std::string_view>
knownFieldsForType(BlockEntityType type) noexcept {
  static constexpr std::array<std::string_view, 5> kPistonKeys{
      "blockState", "facing", "progress", "extending", "source"};
  static constexpr std::array<std::string_view, 1> kContainerKeys{"Items"};
  static constexpr std::array<std::string_view, 2> kHopperKeys{
      "Items", "TransferCooldown"};
  static constexpr std::array<std::string_view, 1> kComparatorKeys{
      "OutputSignal"};
  switch (type) {
  case BlockEntityType::Piston:
    return kPistonKeys;
  case BlockEntityType::Chest:
  case BlockEntityType::TrappedChest:
  case BlockEntityType::Barrel:
  case BlockEntityType::Dispenser:
  case BlockEntityType::Dropper:
    return kContainerKeys;
  case BlockEntityType::Hopper:
    return kHopperKeys;
  case BlockEntityType::Comparator:
    return kComparatorKeys;
  default:
    return {};
  }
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
                   makeByteTag(static_cast<std::int8_t>(p.direction)));
  setCompoundField(out, "progress", makeFloatTag(p.progressO));
  setCompoundField(out, "extending", makeByteTag(p.extending ? 1 : 0));
  setCompoundField(out, "source", makeByteTag(p.source ? 1 : 0));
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

bool pistonBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  pistonSaveAdditional(be, out);
  return true;
}

// ---------------------------------------------------------------------------
// Container callbacks
// ---------------------------------------------------------------------------
std::shared_ptr<BlockEntity> createChest(Pos pos, const BlockState &state) {
  auto be = std::make_shared<ChestBlockEntity>(pos, false);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createTrappedChest(Pos pos,
                                                const BlockState &state) {
  auto be = std::make_shared<ChestBlockEntity>(pos, true);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createBarrel(Pos pos, const BlockState &state) {
  auto be = std::make_shared<BarrelBlockEntity>(pos);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createDispenser(Pos pos, const BlockState &state) {
  auto be = std::make_shared<DispenserBlockEntity>(pos, false);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createDropper(Pos pos, const BlockState &state) {
  auto be = std::make_shared<DispenserBlockEntity>(pos, true);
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
  nbt::Tag list;
  list.type = 9;
  list.listElementType = 10;
  for (int slot = 0; slot < c.containerSize(); ++slot) {
    const ItemStack &stack = c.getItem(slot);
    if (stack.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(stack, true);
    setCompoundField(entry, "Slot", makeByteTag(static_cast<std::int8_t>(slot)));
    list.list.push_back(std::move(entry));
  }
  setCompoundField(out, "Items", std::move(list));
  if (be.type == BlockEntityType::Hopper) {
    const auto &hopper = static_cast<const HopperBlockEntity &>(be);
    setCompoundField(out, "TransferCooldown", makeIntTag(hopper.cooldownTime));
  }
}

void containerLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &c = static_cast<ContainerBlockEntity &>(be);
  for (int i = 0; i < c.containerSize(); ++i)
    c.removeItemNoUpdate(i);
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
  if (be.type == BlockEntityType::Hopper) {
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
}

void containerPreRemove(World &world, Pos pos, const BlockState &oldState,
                        BlockEntity &be, bool dropItems) {
  auto &container = static_cast<ContainerBlockEntity &>(be);
  if (dropItems)
    dropContainerContents(world, pos, container);
  container.removed = true;
  container.wakeWatchers(world);
  if (oldState.is(Blocks::TRAPPED_CHEST)) {
    world.updateNeighborsAt(pos, Blocks::TRAPPED_CHEST);
    world.updateNeighborsAt(pos.relative(Direction::Down),
                            Blocks::TRAPPED_CHEST);
  }
}

int containerAnalogOutputFn(World &world, Pos pos, const BlockState &state,
                            const BlockEntity &) {
  return containerComparatorSignal(world, pos, state);
}

// ---------------------------------------------------------------------------
// Comparator callbacks
// ---------------------------------------------------------------------------
std::shared_ptr<BlockEntity> createComparator(Pos pos,
                                              const BlockState &state) {
  return std::make_shared<ComparatorBlockEntity>(pos, state, 0);
}

void comparatorSaveAdditional(const BlockEntity &be, nbt::Tag &out) {
  const auto &comp = static_cast<const ComparatorBlockEntity &>(be);
  setCompoundField(out, "OutputSignal", makeIntTag(comp.outputSignal));
}

void comparatorLoadAdditional(BlockEntity &be, const nbt::Tag &in) {
  auto &comp = static_cast<ComparatorBlockEntity &>(be);
  if (const nbt::Tag *sig = in.get("OutputSignal");
      sig && sig->type >= 1 && sig->type <= 4) {
    comp.outputSignal = static_cast<int>(sig->number);
  }
}

int comparatorAnalogOutputFn(World &, Pos, const BlockState &,
                             const BlockEntity &be) {
  return static_cast<const ComparatorBlockEntity &>(be).outputSignal;
}

bool noUpdateTag(const BlockEntity &, nbt::Tag &) { return false; }

int zeroAnalogOutput(World &, Pos, const BlockState &, const BlockEntity &) {
  return 0;
}

// ---------------------------------------------------------------------------
// Static descriptor table indexed by uint8_t(BlockEntityType)
// ---------------------------------------------------------------------------
constexpr auto kTypeDescs = std::array<BlockEntityTypeDesc,
                                       static_cast<std::size_t>(
                                           BlockEntityType::Count)>{
    BlockEntityTypeDesc{
        BlockEntityType::Unknown,
        "",
        0,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        &noUpdateTag,
        &zeroAnalogOutput,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Piston,
        "minecraft:piston",
        BlockEntityFlags::HasCustomTicker | BlockEntityFlags::ClientSynced,
        &createPiston,
        &pistonSaveAdditional,
        &pistonLoadAdditional,
        &pistonPreRemove,
        &pistonBuildUpdateTag,
        &zeroAnalogOutput,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Chest,
        "minecraft:chest",
        blockEntityFlag(BlockEntityFlags::IsContainer),
        &createChest,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::TrappedChest,
        "minecraft:trapped_chest",
        blockEntityFlag(BlockEntityFlags::IsContainer),
        &createTrappedChest,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Barrel,
        "minecraft:barrel",
        blockEntityFlag(BlockEntityFlags::IsContainer),
        &createBarrel,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Dispenser,
        "minecraft:dispenser",
        blockEntityFlag(BlockEntityFlags::IsContainer),
        &createDispenser,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Dropper,
        "minecraft:dropper",
        blockEntityFlag(BlockEntityFlags::IsContainer),
        &createDropper,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Hopper,
        "minecraft:hopper",
        BlockEntityFlags::IsContainer | BlockEntityFlags::HasCustomTicker,
        &createHopper,
        &containerSaveAdditional,
        &containerLoadAdditional,
        &containerPreRemove,
        &noUpdateTag,
        &containerAnalogOutputFn,
        nullptr,
    },
    BlockEntityTypeDesc{
        BlockEntityType::Comparator,
        "minecraft:comparator",
        0,
        &createComparator,
        &comparatorSaveAdditional,
        &comparatorLoadAdditional,
        nullptr,
        &noUpdateTag,
        &comparatorAnalogOutputFn,
        nullptr,
    },
};

} // namespace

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
  if (state.isAir())
    return BlockEntityType::Unknown;
  if (state.is(Blocks::MOVING_PISTON))
    return BlockEntityType::Piston;
  if (state.is(Blocks::TRAPPED_CHEST))
    return BlockEntityType::TrappedChest;
  if (state.block().isChest())
    return BlockEntityType::Chest;
  if (state.is(Blocks::BARREL))
    return BlockEntityType::Barrel;
  if (state.is(Blocks::DISPENSER))
    return BlockEntityType::Dispenser;
  if (state.is(Blocks::DROPPER))
    return BlockEntityType::Dropper;
  if (state.is(Blocks::HOPPER))
    return BlockEntityType::Hopper;
  if (state.is(Blocks::COMPARATOR))
    return BlockEntityType::Comparator;
  return BlockEntityType::Unknown;
}

nbt::Tag saveBlockEntityWithId(const BlockEntity &be) {
  if (be.type == BlockEntityType::Unknown) {
    const auto &unk = static_cast<const UnknownBlockEntity &>(be);
    nbt::Tag out = unk.rawNbt;
    out.type = 10;
    if (!unk.rawId.empty())
      setCompoundField(out, "id", makeStringTag(unk.rawId));
    setCompoundField(out, "x", makeIntTag(be.pos.x));
    setCompoundField(out, "y", makeIntTag(be.pos.y));
    setCompoundField(out, "z", makeIntTag(be.pos.z));
    return out;
  }

  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
  nbt::Tag out;
  if (be.extraNbt && be.extraNbt->type == 10)
    out = *be.extraNbt;
  out.type = 10;
  setCompoundField(out, "id", makeStringTag(std::string(desc.id)));
  setCompoundField(out, "x", makeIntTag(be.pos.x));
  setCompoundField(out, "y", makeIntTag(be.pos.y));
  setCompoundField(out, "z", makeIntTag(be.pos.z));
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
  captureExtraFields(*be, tag, knownFieldsForType(type));
  return be;
}

} // namespace redstone
