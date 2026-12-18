#include "tuff/core/json.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <iomanip>
#include <mutex>
#include <sstream>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tuff::command {
namespace {

World *resolveWorld(const Context &ctx, const Source &src) noexcept {
  return src.world ? src.world : ctx.world;
}

Scoreboard *resolveScoreboard(const Context &ctx, const Source &src) noexcept {
  if (ctx.scoreboard)
    return ctx.scoreboard;
  if (World *w = resolveWorld(ctx, src))
    return &w->scoreboard();
  return nullptr;
}

BossBarManager *resolveBossBarManager(const Context &ctx, const Source &src) {
  World *callerWorld = resolveWorld(ctx, src);
  if (ctx.worlds) {
    World *primary = nullptr;
    if (DimensionLevel *ow = ctx.worlds->overworld(); ow && ow->world) {
      primary = ow->world.get();
    } else {
      for (const auto &level : ctx.worlds->levels()) {
        if (level && level->world) {
          primary = level->world.get();
          break;
        }
      }
    }
    if (primary) {
      for (const auto &level : ctx.worlds->levels()) {
        if (level && level->world && level->world.get() != primary)
          BossBarManager::shareWithPrimary(*level->world, *primary);
      }
      if (callerWorld && callerWorld != primary)
        BossBarManager::shareWithPrimary(*callerWorld, *primary);
      return &BossBarManager::forWorld(*primary);
    }
  }
  if (callerWorld)
    return &BossBarManager::forWorld(*callerWorld);
  return nullptr;
}

std::vector<ServerPlayer *>
collectOnlineBossBarPlayers(const Context &ctx, const Source &src,
                            const CustomBossBar &bar) {
  std::vector<World *> worlds;
  auto addWorld = [&](World *w) {
    if (!w)
      return;
    if (std::find(worlds.begin(), worlds.end(), w) == worlds.end())
      worlds.push_back(w);
  };
  if (ctx.worlds) {
    for (const auto &level : ctx.worlds->levels()) {
      if (level && level->world)
        addWorld(level->world.get());
    }
  }
  addWorld(resolveWorld(ctx, src));

  std::vector<ServerPlayer *> online;
  std::set<std::string> seenUuids;
  for (World *w : worlds) {
    for (const auto &ent : w->entities) {
      if (!ent || !ent->isPlayer() || ent->isRemoved())
        continue;
      auto *p = static_cast<ServerPlayer *>(ent.get());
      const std::string uuidStr = formatBossBarUuid(p->uuid);
      if (bar.players.contains(uuidStr) && seenUuids.insert(uuidStr).second) {
        online.push_back(p);
      }
    }
  }
  return online;
}

std::string normalizeResourceId(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

World *findEntityWorld(const Context &ctx, const Source &src,
                       const Entity *target) {
  if (!target)
    return resolveWorld(ctx, src);
  if (src.world) {
    for (const auto &ent : src.world->entities) {
      if (ent.get() == target)
        return src.world;
    }
  }
  if (ctx.worlds) {
    for (const auto &level : ctx.worlds->levels()) {
      if (!level || !level->world)
        continue;
      for (const auto &ent : level->world->entities) {
        if (ent.get() == target)
          return level->world.get();
      }
    }
  }
  return resolveWorld(ctx, src);
}

std::string componentToPlainText(const nbt::Tag &tag) {
  if (tag.isString())
    return tag.asString();
  if (tag.isCompound()) {
    std::string out;
    if (const nbt::Tag *t = tag.get("text"); t && t->isString())
      out += t->asString();
    else if (const nbt::Tag *tr = tag.get("translate"); tr && tr->isString())
      out += tr->asString();
    if (const nbt::Tag *extra = tag.get("extra"); extra && extra->isList()) {
      for (const nbt::Tag &part : extra->asList())
        out += componentToPlainText(part);
    }
    return out;
  }
  if (tag.isList()) {
    std::string out;
    for (const nbt::Tag &part : tag.asList())
      out += componentToPlainText(part);
    return out;
  }
  return stringifyNbt(tag);
}

int wrapInt32Add(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) +
                          static_cast<std::int64_t>(b));
}

int wrapInt32Sub(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) -
                          static_cast<std::int64_t>(b));
}

int wrapInt32Mul(int a, int b) noexcept {
  return static_cast<int>(static_cast<std::int64_t>(a) *
                          static_cast<std::int64_t>(b));
}

int floorDivInt(int a, int b) noexcept {
  if (b == 0)
    return a;
  const std::int64_t q = static_cast<std::int64_t>(a) / b;
  const std::int64_t r = static_cast<std::int64_t>(a) % b;
  return static_cast<int>((r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q);
}

int floorModInt(int a, int b) noexcept {
  if (b == 0)
    return a;
  return static_cast<int>(static_cast<std::int64_t>(a) -
                          static_cast<std::int64_t>(floorDivInt(a, b)) * b);
}

// ---------------------------------------------------------------------------
// 1. /item helpers
// ---------------------------------------------------------------------------

bool readBlockSlotItem(World &world, Pos pos, const ItemSlotInput &slot,
                       ItemStack &out, std::string &errKey) {
  if (!world.isLoaded(pos)) {
    errKey = "commands.item.target.not_a_container";
    return false;
  }
  const auto be = world.getBlockEntity(pos);
  const auto *container = blockEntityCast<ContainerBlockEntity>(be.get());
  if (!container) {
    errKey = "commands.item.target.not_a_container";
    return false;
  }
  if (slot.kind != ItemSlotInput::Kind::Container || slot.index < 0 ||
      slot.index >= container->containerSize()) {
    errKey = "commands.item.target.no_such_slot";
    return false;
  }
  out = container->getItem(slot.index);
  return true;
}

bool writeBlockSlotItem(World &world, Pos pos, const ItemSlotInput &slot,
                        const ItemStack &stack, std::string &errKey) {
  if (!world.isLoaded(pos)) {
    errKey = "commands.item.target.not_a_container";
    return false;
  }
  const auto be = world.getBlockEntity(pos);
  auto *container = blockEntityCast<ContainerBlockEntity>(be.get());
  if (!container) {
    errKey = "commands.item.target.not_a_container";
    return false;
  }
  if (slot.kind != ItemSlotInput::Kind::Container || slot.index < 0 ||
      slot.index >= container->containerSize()) {
    errKey = "commands.item.target.no_such_slot";
    return false;
  }
  container->setItem(slot.index, stack);
  container->setChanged(world);
  return true;
}

bool readEntitySlotItem(Entity &entity, const ItemSlotInput &slot,
                        ItemStack &out) {
  if (entity.isPlayer()) {
    auto &player = static_cast<ServerPlayer &>(entity);
    switch (slot.kind) {
    case ItemSlotInput::Kind::Hotbar:
      if (slot.index < 0 || slot.index >= 9)
        return false;
      out = player.getInventoryItem(slot.index);
      return true;
    case ItemSlotInput::Kind::Inventory:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      out = player.getInventoryItem(9 + slot.index);
      return true;
    case ItemSlotInput::Kind::Container:
      if (slot.index < 0 || slot.index >= 41)
        return false;
      out = player.getInventoryItem(slot.index);
      return true;
    case ItemSlotInput::Kind::EnderChest:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      out = player.getEnderChestItem(slot.index);
      return true;
    case ItemSlotInput::Kind::Armor:
    case ItemSlotInput::Kind::Weapon:
      out = player.getItemBySlot(slot.equipmentSlot);
      return true;
    default:
      return false;
    }
  }
  if (entity.isItemEntity()) {
    if (slot.kind == ItemSlotInput::Kind::Contents && slot.index == 0) {
      out = static_cast<ItemEntity &>(entity).item;
      return true;
    }
    return false;
  }
  if (auto *living = dynamic_cast<LivingEntity *>(&entity)) {
    if (slot.kind == ItemSlotInput::Kind::Armor ||
        slot.kind == ItemSlotInput::Kind::Weapon ||
        slot.kind == ItemSlotInput::Kind::Saddle) {
      out = living->getItemBySlot(slot.equipmentSlot);
      return true;
    }
  }
  return false;
}

bool writeEntitySlotItem(Entity &entity, const ItemSlotInput &slot,
                         const ItemStack &stack) {
  if (entity.isPlayer()) {
    auto &player = static_cast<ServerPlayer &>(entity);
    switch (slot.kind) {
    case ItemSlotInput::Kind::Hotbar:
      if (slot.index < 0 || slot.index >= 9)
        return false;
      player.setInventoryItem(slot.index, stack);
      return true;
    case ItemSlotInput::Kind::Inventory:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      player.setInventoryItem(9 + slot.index, stack);
      return true;
    case ItemSlotInput::Kind::Container:
      if (slot.index < 0 || slot.index >= 41)
        return false;
      player.setInventoryItem(slot.index, stack);
      return true;
    case ItemSlotInput::Kind::EnderChest:
      if (slot.index < 0 || slot.index >= 27)
        return false;
      player.setEnderChestItem(slot.index, stack);
      return true;
    case ItemSlotInput::Kind::Armor:
    case ItemSlotInput::Kind::Weapon:
      player.setItemSlot(slot.equipmentSlot, stack);
      return true;
    default:
      return false;
    }
  }
  if (entity.isItemEntity()) {
    if (slot.kind == ItemSlotInput::Kind::Contents && slot.index == 0) {
      auto &ie = static_cast<ItemEntity &>(entity);
      if (stack.empty()) {
        ie.discard();
      } else {
        ie.item = stack;
        ie.syncDataFields();
      }
      return true;
    }
    return false;
  }
  if (auto *living = dynamic_cast<LivingEntity *>(&entity)) {
    if (slot.kind == ItemSlotInput::Kind::Armor ||
        slot.kind == ItemSlotInput::Kind::Weapon ||
        slot.kind == ItemSlotInput::Kind::Saddle) {
      living->setItemSlot(slot.equipmentSlot, stack);
      return true;
    }
  }
  return false;
}

int executeItemSetBlock(Source &src, World *w, Pos pos,
                        const ItemSlotInput &slot, const ItemStack &stack) {
  if (!w) {
    src.failure("commands.item.target.not_a_container");
    return 0;
  }
  std::string errKey;
  if (!writeBlockSlotItem(*w, pos, slot, stack, errKey)) {
    src.failure(errKey, {std::to_string(pos.x), std::to_string(pos.y),
                         std::to_string(pos.z), slot.canonical});
    return 0;
  }
  src.success("commands.item.block.set.success",
              {std::to_string(pos.x), std::to_string(pos.y),
               std::to_string(pos.z), slot.canonical},
              true);
  return 1;
}

int executeItemSetEntities(Source &src, const std::vector<Entity *> &targets,
                           const ItemSlotInput &slot, const ItemStack &stack) {
  if (targets.empty()) {
    src.failure("argument.entity.notfound.entity");
    return 0;
  }
  int updated = 0;
  for (Entity *e : targets) {
    if (e && writeEntitySlotItem(*e, slot, stack))
      ++updated;
  }
  if (updated == 0) {
    src.failure("commands.item.target.no_such_slot", {slot.canonical});
    return 0;
  }
  if (updated == 1) {
    src.success("commands.item.entity.set.success.single",
                {slot.canonical, entityScoreboardName(*targets.front())}, true);
  } else {
    src.success("commands.item.entity.set.success.multiple",
                {slot.canonical, std::to_string(updated)}, true);
  }
  return updated;
}

// ---------------------------------------------------------------------------
// 2. /data helpers (Block / Entity / Storage)
// ---------------------------------------------------------------------------

bool nbtEqualRecursive(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asString() == b.asString();
  case 9: {
    const auto &la = a.asList();
    const auto &lb = b.asList();
    if (la.size() != lb.size())
      return false;
    for (std::size_t i = 0; i < la.size(); ++i) {
      if (!nbtEqualRecursive(la[i], lb[i]))
        return false;
    }
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    for (const auto &[k, v] : ca) {
      const nbt::Tag *ov = cb.get(k);
      if (!ov || !nbtEqualRecursive(v, *ov))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return false;
  }
}

void mergeCompoundNbt(nbt::Tag &dst, const nbt::Tag &src) {
  if (!dst.isCompound() || !src.isCompound())
    return;
  for (const auto &[key, val] : src.asCompound()) {
    nbt::Tag *existing = dst.get(key);
    if (existing && existing->isCompound() && val.isCompound()) {
      mergeCompoundNbt(*existing, val);
    } else {
      dst.put(key, val);
    }
  }
}

nbt::Tag buildPlayerDataNbt(const ServerPlayer &player) {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("UUID", nbt::Tag::makeIntArray({player.uuid[0], player.uuid[1],
                                          player.uuid[2], player.uuid[3]}));
  tag.put("Pos", nbt::Tag::makeList(
                     6, {nbt::Tag::makeDouble(player.position.x),
                         nbt::Tag::makeDouble(player.position.y),
                         nbt::Tag::makeDouble(player.position.z)}));
  tag.put("Motion", nbt::Tag::makeList(
                        6, {nbt::Tag::makeDouble(player.deltaMovement.x),
                            nbt::Tag::makeDouble(player.deltaMovement.y),
                            nbt::Tag::makeDouble(player.deltaMovement.z)}));
  tag.put("Rotation", nbt::Tag::makeList(
                          5, {nbt::Tag::makeFloat(player.yaw),
                              nbt::Tag::makeFloat(player.pitch)}));
  tag.put("OnGround", nbt::Tag::makeByte(player.onGround ? 1 : 0));
  tag.put("Health", nbt::Tag::makeFloat(player.health()));
  tag.put("foodLevel", nbt::Tag::makeInt(player.foodData.foodLevel));
  tag.put("foodSaturationLevel",
          nbt::Tag::makeFloat(player.foodData.saturationLevel));
  tag.put("XpLevel", nbt::Tag::makeInt(player.experienceLevel));
  tag.put("XpTotal", nbt::Tag::makeInt(player.totalExperience));
  tag.put("XpP", nbt::Tag::makeFloat(player.experienceProgress));
  tag.put("SelectedItemSlot", nbt::Tag::makeInt(player.selectedSlot));
  tag.put("playerGameType", nbt::Tag::makeInt(player.effectiveGameMode()));
  if (!player.commandTags.empty()) {
    std::vector<nbt::Tag> tags;
    tags.reserve(player.commandTags.size());
    for (const std::string &t : player.commandTags)
      tags.push_back(nbt::Tag::makeString(t));
    tag.put("Tags", nbt::Tag::makeList(8, std::move(tags)));
  }
  const ItemStack &selected = player.getInventoryItem(player.selectedSlot);
  if (!selected.empty())
    tag.put("SelectedItem", encodeItemStackNbt(selected, true));

  std::vector<nbt::Tag> invList;
  auto pushInv = [&](int wireSlot, const ItemStack &st) {
    if (st.empty())
      return;
    nbt::Tag entry = encodeItemStackNbt(st, true);
    entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(wireSlot)));
    invList.push_back(std::move(entry));
  };
  for (int i = 0; i < 36; ++i)
    pushInv(i, player.getInventoryItem(i));
  for (int i = 0; i < 4; ++i)
    pushInv(100 + i, player.getInventoryItem(36 + i));
  pushInv(-106, player.getInventoryItem(40));
  tag.put("Inventory", nbt::Tag::makeList(
                           invList.empty() ? 0 : 10, std::move(invList)));

  std::vector<nbt::Tag> ecList;
  for (int i = 0; i < 27; ++i) {
    const ItemStack &st = player.getEnderChestItem(i);
    if (st.empty())
      continue;
    nbt::Tag entry = encodeItemStackNbt(st, true);
    entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(i)));
    ecList.push_back(std::move(entry));
  }
  tag.put("EnderItems",
          nbt::Tag::makeList(ecList.empty() ? 0 : 10, std::move(ecList)));

  player.addAdditionalSaveData(tag);
  return tag;
}

double numericAsDouble(const nbt::Tag &tag) noexcept {
  return tag.isInteger() ? static_cast<double>(tag.asNumber()) : tag.asReal();
}

std::optional<Vec3> readDoubleVec3(const nbt::Tag *tag) {
  if (!tag || !tag->isList() || tag->asList().size() != 3)
    return std::nullopt;
  const auto &l = tag->asList();
  if (!l[0].isNumeric() || !l[1].isNumeric() || !l[2].isNumeric())
    return std::nullopt;
  return Vec3{numericAsDouble(l[0]), numericAsDouble(l[1]),
              numericAsDouble(l[2])};
}

bool applyEntityDataInPlace(World &world, Entity &entity, const nbt::Tag &tag,
                            std::string &error) {
  if (entity.isPlayer()) {
    error = "commands.data.entity.invalid";
    return false;
  }
  if (!tag.isCompound()) {
    error = "commands.data.merge.failed";
    return false;
  }
  if (const auto pos = readDoubleVec3(tag.get("Pos")))
    entity.setPos(*pos);
  if (const auto motion = readDoubleVec3(tag.get("Motion"))) {
    entity.deltaMovement = *motion;
    ++entity.motionRevision;
  }
  if (const nbt::Tag *rot = tag.get("Rotation");
      rot && rot->isList() && rot->asList().size() == 2) {
    const auto &rl = rot->asList();
    if (rl[0].isNumeric() && rl[1].isNumeric()) {
      entity.yaw = static_cast<float>(numericAsDouble(rl[0]));
      entity.pitch = static_cast<float>(numericAsDouble(rl[1]));
      entity.setYHeadRot(entity.yaw);
    }
  }
  if (const nbt::Tag *og = tag.get("OnGround"); og && og->isNumeric())
    entity.onGround = og->asNumber() != 0;
  if (const nbt::Tag *fr = tag.get("Fire"); fr && fr->isNumeric())
    entity.remainingFireTicks = static_cast<int>(fr->asNumber());
  if (const nbt::Tag *fd = tag.get("fall_distance"); fd && fd->isNumeric())
    entity.fallDistance = numericAsDouble(*fd);
  if (const nbt::Tag *air = tag.get("Air"); air && air->isNumeric())
    entity.setAirSupply(static_cast<int>(air->asNumber()));
  if (const nbt::Tag *pc = tag.get("PortalCooldown"); pc && pc->isNumeric())
    entity.portalCooldown = static_cast<int>(pc->asNumber());
  if (const nbt::Tag *iv = tag.get("Invulnerable"); iv && iv->isNumeric())
    entity.setInvulnerable(iv->asNumber() != 0);
  if (const nbt::Tag *ng = tag.get("NoGravity"); ng && ng->isNumeric())
    entity.setNoGravity(ng->asNumber() != 0);
  if (const nbt::Tag *si = tag.get("Silent"); si && si->isNumeric())
    entity.setSilent(si->asNumber() != 0);
  if (const nbt::Tag *inv = tag.get("Invisible"); inv && inv->isNumeric())
    entity.setInvisible(inv->asNumber() != 0);
  if (const nbt::Tag *gl = tag.get("Glowing"); gl && gl->isNumeric())
    entity.setGlowingTag(gl->asNumber() != 0);
  if (const nbt::Tag *tf = tag.get("TicksFrozen"); tf && tf->isNumeric())
    entity.setTicksFrozen(static_cast<int>(tf->asNumber()));
  if (const nbt::Tag *vf = tag.get("HasVisualFire"); vf && vf->isNumeric())
    entity.setHasVisualFire(vf->asNumber() != 0);
  if (const nbt::Tag *cn = tag.get("CustomName"); cn && cn->isString())
    entity.setCustomName(cn->asString());
  else
    entity.setCustomName(std::nullopt);
  if (const nbt::Tag *cnv = tag.get("CustomNameVisible");
      cnv && cnv->isNumeric()) {
    entity.setCustomNameVisible(cnv->asNumber() != 0);
  } else {
    entity.setCustomNameVisible(false);
  }

  entity.commandTags.clear();
  if (const nbt::Tag *tags = tag.get("Tags"); tags && tags->isList()) {
    for (const nbt::Tag &entry : tags->asList()) {
      if (entry.isString() && !entry.asStringView().empty())
        entity.commandTags.insert(entry.asString());
    }
  }

  bool unsupported = false;
  if (!entity.readAdditionalSaveDataChecked(world, tag, unsupported, error)) {
    if (!unsupported) {
      if (error.empty())
        error = "commands.data.entity.invalid";
      return false;
    }
    entity.readAdditionalSaveData(tag);
  }

  entity.extraNbt.reset();
  std::string encErr;
  nbt::Tag coreTag = entity_codec::encodeEntityNbt(entity, encErr);
  nbt::Tag extras = nbt::Tag::makeCompound();
  int extraCount = 0;
  for (const auto &[k, v] : tag.asCompound()) {
    if (k == "id" || k == "UUID" || k == "FallDistance")
      continue;
    if (!coreTag.isCompound() || !coreTag.contains(k)) {
      extras.put(k, v);
      ++extraCount;
    }
  }
  if (extraCount > 0)
    entity.extraNbt = std::make_unique<nbt::Tag>(std::move(extras));
  entity.syncDataFields();
  return true;
}

enum class DataTargetKind : std::uint8_t { Block, EntityTarget, Storage };

struct DataAccessor {
  DataTargetKind kind = DataTargetKind::Storage;
  World *world = nullptr;
  Pos blockPos{};
  Entity *entity = nullptr;
  std::string storageId;

  bool read(nbt::Tag &out, std::string &errKey) const {
    if (!world) {
      errKey = "commands.data.block.invalid";
      return false;
    }
    switch (kind) {
    case DataTargetKind::Block: {
      if (!world->isLoaded(blockPos)) {
        errKey = "commands.data.block.invalid";
        return false;
      }
      const auto be = world->getBlockEntity(blockPos);
      if (!be) {
        errKey = "commands.data.block.invalid";
        return false;
      }
      out = saveBlockEntityWithId(*be);
      return out.isCompound();
    }
    case DataTargetKind::EntityTarget: {
      if (!entity || entity->isRemoved()) {
        errKey = "argument.entity.notfound.entity";
        return false;
      }
      if (entity->isPlayer()) {
        out = buildPlayerDataNbt(static_cast<const ServerPlayer &>(*entity));
        return true;
      }
      std::string err;
      out = entity_codec::encodeEntityNbt(*entity, err);
      if (!out.isCompound()) {
        errKey = "commands.data.entity.invalid";
        return false;
      }
      return true;
    }
    case DataTargetKind::Storage: {
      const std::string norm = normalizeResourceId(storageId);
      auto it = world->commandStorage.find(norm);
      if (it != world->commandStorage.end() && it->second.isCompound())
        out = it->second;
      else
        out = nbt::Tag::makeCompound();
      return true;
    }
    }
    return false;
  }

  bool write(const nbt::Tag &data, std::string &errKey) const {
    if (!world) {
      errKey = "commands.data.block.invalid";
      return false;
    }
    switch (kind) {
    case DataTargetKind::Block: {
      if (!world->isLoaded(blockPos)) {
        errKey = "commands.data.block.invalid";
        return false;
      }
      const BlockState state = world->getBlock(blockPos);
      if (!state.block().hasBlockEntity()) {
        errKey = "commands.data.block.invalid";
        return false;
      }
      nbt::Tag full = data.isCompound() ? data : nbt::Tag::makeCompound();
      full.put("x", nbt::Tag::makeInt(blockPos.x));
      full.put("y", nbt::Tag::makeInt(blockPos.y));
      full.put("z", nbt::Tag::makeInt(blockPos.z));
      const auto &desc =
          blockEntityTypeDesc(state.block().blockEntityType());
      if (!desc.id.empty())
        full.put("id", nbt::Tag::makeString(desc.id));
      auto be = loadBlockEntityFromNbt(full, state);
      if (!be) {
        errKey = "commands.data.block.invalid";
        return false;
      }
      world->setBlockEntity(std::move(be));
      world->notifyBlockEntityUpdate(blockPos);
      return true;
    }
    case DataTargetKind::EntityTarget: {
      if (!entity || entity->isRemoved()) {
        errKey = "argument.entity.notfound.entity";
        return false;
      }
      if (entity->isPlayer()) {
        errKey = "commands.data.entity.invalid";
        return false;
      }
      return applyEntityDataInPlace(*world, *entity, data, errKey);
    }
    case DataTargetKind::Storage: {
      world->commandStorage[normalizeResourceId(storageId)] =
          data.isCompound() ? data : nbt::Tag::makeCompound();
      return true;
    }
    }
    return false;
  }

  const char *getSuccessKey(bool withPath, bool withScale) const noexcept {
    switch (kind) {
    case DataTargetKind::Block:
      return withScale ? "commands.data.block.get"
                       : (withPath ? "commands.data.block.query"
                                   : "commands.data.block.query");
    case DataTargetKind::EntityTarget:
      return withScale ? "commands.data.entity.get"
                       : (withPath ? "commands.data.entity.query"
                                   : "commands.data.entity.query");
    case DataTargetKind::Storage:
      return withScale ? "commands.data.storage.get"
                       : (withPath ? "commands.data.storage.query"
                                   : "commands.data.storage.query");
    }
    return "commands.data.storage.query";
  }

  const char *modifiedKey() const noexcept {
    switch (kind) {
    case DataTargetKind::Block:
      return "commands.data.block.modified";
    case DataTargetKind::EntityTarget:
      return "commands.data.entity.modified";
    case DataTargetKind::Storage:
      return "commands.data.storage.modified";
    }
    return "commands.data.storage.modified";
  }
};

std::optional<DataAccessor> resolveDataAccessor(const Context &ctx,
                                                const Source &src,
                                                const CommandContext &cc,
                                                DataTargetKind kind,
                                                std::string_view argName,
                                                std::string &errKey) {
  World *w = resolveWorld(ctx, src);
  DataAccessor acc;
  acc.kind = kind;
  acc.world = w;
  switch (kind) {
  case DataTargetKind::Block:
    acc.blockPos = cc.getCoords(argName).resolveBlockPos(src);
    break;
  case DataTargetKind::EntityTarget: {
    CommandSyntaxError selErr;
    Entity *e = cc.getSelector(argName).findSingleEntity(ctx, src, &selErr);
    if (!e) {
      errKey = selErr.key.empty() ? "argument.entity.notfound.entity"
                                  : selErr.key;
      return std::nullopt;
    }
    acc.entity = e;
    acc.world = findEntityWorld(ctx, src, e);
    break;
  }
  case DataTargetKind::Storage:
    acc.storageId = cc.getString(argName);
    break;
  }
  return acc;
}

// Matches Java String.length() (UTF-16 code unit count):
// BMP code points (U+0000..U+FFFF) count as 1 unit; supplementary code points
// (U+10000..U+10FFFF, 4-byte UTF-8) count as 2 units (surrogate pair).
int utf16CodeUnitLength(std::string_view utf8) noexcept {
  int units = 0;
  std::size_t i = 0;
  const std::size_t n = utf8.size();
  while (i < n) {
    const auto b0 = static_cast<unsigned char>(utf8[i]);
    if (b0 < 0x80) {
      ++units;
      ++i;
    } else if ((b0 & 0xE0) == 0xC0 && i + 1 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80) {
      ++units;
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(utf8[i + 2]) & 0xC0) == 0x80) {
      ++units;
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(utf8[i + 2]) & 0xC0) == 0x80 &&
               (static_cast<unsigned char>(utf8[i + 3]) & 0xC0) == 0x80) {
      units += 2;
      i += 4;
    } else {
      ++units;
      ++i;
    }
  }
  return units;
}

int executeDataGet(Source &src, const DataAccessor &acc, const NbtPath *path,
                   std::optional<double> scale) {
  nbt::Tag root;
  std::string errKey;
  if (!acc.read(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  if (!path) {
    src.success(acc.getSuccessKey(false, false), {stringifyNbt(root)}, false);
    return 1;
  }
  const std::vector<nbt::Tag> matches = path->evaluate(root);
  if (matches.empty()) {
    src.failure("commands.data.get.invalid", {path->raw});
    return 0;
  }
  if (matches.size() > 1) {
    src.failure("commands.data.get.multiple", {path->raw});
    return 0;
  }
  const nbt::Tag &val = matches.front();
  if (scale.has_value()) {
    if (!val.isNumeric()) {
      src.failure("commands.data.get.unknown", {path->raw});
      return 0;
    }
    const int result =
        static_cast<int>(std::floor(numericAsDouble(val) * (*scale)));
    src.success(acc.getSuccessKey(true, true),
                {path->raw, std::to_string(result)}, false);
    return result;
  }
  src.success(acc.getSuccessKey(true, false), {path->raw, stringifyNbt(val)},
              false);
  if (val.isNumeric()) {
    return val.isInteger() ? static_cast<int>(val.asNumber())
                           : static_cast<int>(std::floor(val.asReal()));
  }
  if (val.isString())
    return utf16CodeUnitLength(val.asStringView());
  if (val.isList())
    return static_cast<int>(val.asList().size());
  if (val.isCompound())
    return static_cast<int>(val.asCompound().size());
  if (val.isByteArray())
    return static_cast<int>(val.asBytes().size());
  if (val.isIntArray())
    return static_cast<int>(val.asInts().size());
  if (val.isLongArray())
    return static_cast<int>(val.asLongs().size());
  return 1;
}

int executeDataMerge(Source &src, const DataAccessor &acc,
                     const nbt::Tag &patch) {
  nbt::Tag root;
  std::string errKey;
  if (!acc.read(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  nbt::Tag updated = root;
  mergeCompoundNbt(updated, patch);
  if (nbtEqualRecursive(root, updated)) {
    src.failure("commands.data.merge.failed");
    return 0;
  }
  if (!acc.write(updated, errKey)) {
    src.failure(errKey);
    return 0;
  }
  src.success(acc.modifiedKey(), {}, true);
  return 1;
}

int executeDataRemove(Source &src, const DataAccessor &acc,
                      const NbtPath &path) {
  nbt::Tag root;
  std::string errKey;
  if (!acc.read(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  const int removed = path.remove(root);
  if (removed == 0) {
    src.failure("commands.data.merge.failed");
    return 0;
  }
  if (!acc.write(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  src.success(acc.modifiedKey(), {}, true);
  return removed;
}

enum class DataModifyOp : std::uint8_t { Set, Merge, Prepend, Append, Insert };

int executeDataModify(Source &src, const DataAccessor &dst,
                      const NbtPath &targetPath, DataModifyOp op, int insertIdx,
                      const std::vector<nbt::Tag> &sources) {
  if (sources.empty()) {
    src.failure("commands.data.get.invalid");
    return 0;
  }
  nbt::Tag root;
  std::string errKey;
  if (!dst.read(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  const nbt::Tag before = root;
  int ops = 0;
  try {
    switch (op) {
    case DataModifyOp::Set:
      // Java DataCommands.java:112 uses Iterables.getLast(source).
      ops = targetPath.set(root, sources.back());
      break;
    case DataModifyOp::Merge: {
      // Java DataCommands.java:113-142: combine all source compounds in order,
      // reject any non-compound source or non-compound target.
      nbt::Tag combinedSources = nbt::Tag::makeCompound();
      for (const nbt::Tag &sourceTag : sources) {
        if (!sourceTag.isCompound()) {
          src.failure("commands.data.modify.expected_object");
          return 0;
        }
        mergeCompoundNbt(combinedSources, sourceTag);
      }
      auto targets = targetPath.getOrCreate(root, nbt::Tag::makeCompound());
      for (nbt::Tag *t : targets) {
        if (!t || !t->isCompound()) {
          src.failure("commands.data.modify.expected_object");
          return 0;
        }
        const nbt::Tag prev = *t;
        mergeCompoundNbt(*t, combinedSources);
        if (!nbtEqualRecursive(prev, *t))
          ++ops;
      }
      break;
    }
    case DataModifyOp::Append:
      ops = targetPath.insert(-1, root, sources);
      break;
    case DataModifyOp::Prepend:
      ops = targetPath.insert(0, root, sources);
      break;
    case DataModifyOp::Insert:
      ops = targetPath.insert(insertIdx, root, sources);
      break;
    }
  } catch (const std::exception &ex) {
    const std::string_view msg = ex.what();
    if (msg.starts_with("commands.") || msg.starts_with("arguments."))
      src.failure(std::string(msg));
    else
      src.failure("commands.data.modify.invalid_index");
    return 0;
  }
  if (ops < 0) {
    src.failure("commands.data.modify.invalid_index");
    return 0;
  }
  if (ops == 0 || nbtEqualRecursive(before, root)) {
    src.failure("commands.data.merge.failed");
    return 0;
  }
  if (!dst.write(root, errKey)) {
    src.failure(errKey);
    return 0;
  }
  src.success(dst.modifiedKey(), {}, true);
  return ops;
}

LiteralBuilder buildDataModifySourceBranch(DataTargetKind dstKind,
                                           std::string_view dstArg,
                                           DataModifyOp op, bool hasInsertIdx) {
  auto finishWithSources =
      [=](Source &src, const Context &ctx, const CommandContext &cc,
          const std::vector<nbt::Tag> &sources) -> int {
    std::string errKey;
    auto dstAcc = resolveDataAccessor(ctx, src, cc, dstKind, dstArg, errKey);
    if (!dstAcc) {
      src.failure(errKey);
      return 0;
    }
    const int idx = hasInsertIdx ? cc.getInt("index") : 0;
    return executeDataModify(src, *dstAcc, cc.getNbtPath("targetPath"), op,
                             idx, sources);
  };

  auto makeFromProvider = [=](DataTargetKind srcKind, std::string_view litName,
                              std::string_view argName,
                              Node::ArgumentKind argKind) {
    return literal(std::string(litName))
        .then(argument(std::string(argName), argKind)
                  .executes([=](const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    std::string errKey;
                    auto srcAcc = resolveDataAccessor(ctx, src, cc, srcKind,
                                                      argName, errKey);
                    if (!srcAcc) {
                      src.failure(errKey);
                      return 0;
                    }
                    nbt::Tag root;
                    if (!srcAcc->read(root, errKey)) {
                      src.failure(errKey);
                      return 0;
                    }
                    return finishWithSources(src, ctx, cc, {std::move(root)});
                  })
                  .then(argument("sourcePath", Node::ArgumentKind::NbtPath)
                            .executes([=](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              std::string errKey;
                              auto srcAcc = resolveDataAccessor(
                                  ctx, src, cc, srcKind, argName, errKey);
                              if (!srcAcc) {
                                src.failure(errKey);
                                return 0;
                              }
                              nbt::Tag root;
                              if (!srcAcc->read(root, errKey)) {
                                src.failure(errKey);
                                return 0;
                              }
                              const std::vector<nbt::Tag> vals =
                                  cc.getNbtPath("sourcePath").evaluate(root);
                              return finishWithSources(src, ctx, cc, vals);
                            })));
  };

  const char *opName = "set";
  switch (op) {
  case DataModifyOp::Set:
    opName = "set";
    break;
  case DataModifyOp::Merge:
    opName = "merge";
    break;
  case DataModifyOp::Prepend:
    opName = "prepend";
    break;
  case DataModifyOp::Append:
    opName = "append";
    break;
  case DataModifyOp::Insert:
    opName = "insert";
    break;
  }

  auto tagAsText = [](const nbt::Tag &tag, std::string &out) -> bool {
    if (tag.isString()) {
      out = tag.asString();
      return true;
    }
    if (tag.isNumeric()) {
      out = stringifyNbt(tag);
      return true;
    }
    return false;
  };

  auto convertTagsToStrings =
      [=](Source &src, const std::vector<nbt::Tag> &rawTags,
          std::optional<int> startOpt, std::optional<int> endOpt,
          std::vector<nbt::Tag> &out) -> bool {
    out.clear();
    out.reserve(rawTags.size());
    for (const nbt::Tag &t : rawTags) {
      std::string s;
      if (!tagAsText(t, s)) {
        src.failure("commands.data.modify.expected_value");
        return false;
      }
      if (startOpt.has_value()) {
        const int len = static_cast<int>(s.size());
        const int absStart = *startOpt >= 0 ? *startOpt : len + *startOpt;
        const int absEnd =
            endOpt.has_value() ? (*endOpt >= 0 ? *endOpt : len + *endOpt) : len;
        if (absStart < 0 || absEnd > len || absStart > absEnd) {
          src.failure("commands.data.modify.invalid_substring",
                      {std::to_string(absStart), std::to_string(absEnd)});
          return false;
        }
        s = s.substr(static_cast<std::size_t>(absStart),
                     static_cast<std::size_t>(absEnd - absStart));
      }
      out.push_back(nbt::Tag::makeString(std::move(s)));
    }
    return true;
  };

  auto makeStringProvider = [=](DataTargetKind srcKind,
                                std::string_view litName,
                                std::string_view argName,
                                Node::ArgumentKind argKind) {
    auto runString = [=](const Context &ctx, Source &src,
                         const CommandContext &cc, bool hasSourcePath,
                         std::optional<int> startOpt,
                         std::optional<int> endOpt) -> int {
      std::string errKey;
      auto srcAcc = resolveDataAccessor(ctx, src, cc, srcKind, argName, errKey);
      if (!srcAcc) {
        src.failure(errKey);
        return 0;
      }
      nbt::Tag root;
      if (!srcAcc->read(root, errKey)) {
        src.failure(errKey);
        return 0;
      }
      std::vector<nbt::Tag> raw;
      if (hasSourcePath)
        raw = cc.getNbtPath("sourcePath").evaluate(root);
      else
        raw.push_back(std::move(root));
      if (raw.empty()) {
        src.failure("commands.data.get.invalid");
        return 0;
      }
      std::vector<nbt::Tag> converted;
      if (!convertTagsToStrings(src, raw, startOpt, endOpt, converted))
        return 0;
      return finishWithSources(src, ctx, cc, converted);
    };

    return literal(std::string(litName))
        .then(
            argument(std::string(argName), argKind)
                .executes([=](const Context &ctx, Source &src,
                              const CommandContext &cc) -> int {
                  return runString(ctx, src, cc, false, std::nullopt,
                                   std::nullopt);
                })
                .then(
                    argument("sourcePath", Node::ArgumentKind::NbtPath)
                        .executes([=](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                          return runString(ctx, src, cc, true, std::nullopt,
                                           std::nullopt);
                        })
                        .then(
                            argument("start", Node::ArgumentKind::Integer)
                                .executes([=](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  return runString(ctx, src, cc, true,
                                                   cc.getInt("start"),
                                                   std::nullopt);
                                })
                                .then(argument("end",
                                               Node::ArgumentKind::Integer)
                                          .executes([=](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            return runString(
                                                ctx, src, cc, true,
                                                cc.getInt("start"),
                                                cc.getInt("end"));
                                          })))));
  };

  auto buildTerminals = [&]() {
    auto valNode = literal("value").then(
        argument("value", Node::ArgumentKind::NbtTag)
            .executes([=](const Context &ctx, Source &src,
                          const CommandContext &cc) -> int {
              return finishWithSources(src, ctx, cc, {cc.getNbt("value")});
            }));
    auto fromNode =
        literal("from")
            .then(makeFromProvider(DataTargetKind::Block, "block",
                                   "sourcePosition",
                                   Node::ArgumentKind::BlockPos))
            .then(makeFromProvider(DataTargetKind::EntityTarget, "entity",
                                   "source", Node::ArgumentKind::EntitySingle))
            .then(makeFromProvider(DataTargetKind::Storage, "storage",
                                   "source", Node::ArgumentKind::Identifier));
    auto stringNode =
        literal("string")
            .then(makeStringProvider(DataTargetKind::Block, "block",
                                     "sourcePosition",
                                     Node::ArgumentKind::BlockPos))
            .then(makeStringProvider(DataTargetKind::EntityTarget, "entity",
                                     "source", Node::ArgumentKind::EntitySingle))
            .then(makeStringProvider(DataTargetKind::Storage, "storage",
                                     "source", Node::ArgumentKind::Identifier));
    return std::tuple{std::move(valNode), std::move(fromNode),
                      std::move(stringNode)};
  };

  auto [valBranch, fromBranch, stringBranch] = buildTerminals();
  if (hasInsertIdx) {
    return literal(opName).then(argument("index", Node::ArgumentKind::Integer)
                                    .then(std::move(valBranch))
                                    .then(std::move(fromBranch))
                                    .then(std::move(stringBranch)));
  }
  return literal(opName)
      .then(std::move(valBranch))
      .then(std::move(fromBranch))
      .then(std::move(stringBranch));
}

// ---------------------------------------------------------------------------
// 3. /function & /schedule helpers
// ---------------------------------------------------------------------------

std::string stringifyMacroTag(const nbt::Tag &tag) {
  switch (tag.type()) {
  case 1: // Byte
  case 2: // Short
  case 3: // Int
  case 4: // Long
    return std::to_string(tag.asNumber());
  case 5:   // Float
  case 6: { // Double
    std::ostringstream oss;
    oss << std::setprecision(15) << tag.asReal();
    return oss.str();
  }
  case 8: // String
    return tag.asString();
  default:
    return stringifyNbt(tag);
  }
}

bool isValidMacroVarName(std::string_view name) noexcept {
  if (name.empty())
    return false;
  for (unsigned char c : name) {
    if (!std::isalnum(c) && c != '_')
      return false;
  }
  return true;
}

bool instantiateMacroLine(std::string_view templateLine,
                          const nbt::Tag *macroArgs, std::string_view fnId,
                          std::string &outExpanded, std::string &outErrKey,
                          std::vector<std::string> &outErrArgs) {
  if (!macroArgs || !macroArgs->isCompound()) {
    outErrKey = "commands.function.error.missing_arguments";
    outErrArgs = {std::string(fnId)};
    return false;
  }
  outExpanded.clear();
  std::size_t start = 0;
  std::size_t varCount = 0;
  std::size_t pos = templateLine.find('$');
  while (pos != std::string_view::npos) {
    if (pos + 1 < templateLine.size() && templateLine[pos + 1] == '(') {
      outExpanded.append(templateLine.substr(start, pos - start));
      const std::size_t endParen = templateLine.find(')', pos + 2);
      if (endParen == std::string_view::npos) {
        outErrKey = "commands.function.instantiationFailure";
        outErrArgs = {std::string(fnId), "Unterminated macro variable"};
        return false;
      }
      const std::string_view varName =
          templateLine.substr(pos + 2, endParen - (pos + 2));
      if (!isValidMacroVarName(varName)) {
        outErrKey = "commands.function.instantiationFailure";
        outErrArgs = {std::string(fnId),
                      "Invalid macro variable name '" + std::string(varName) +
                          "'"};
        return false;
      }
      const nbt::Tag *val = macroArgs->get(varName);
      if (!val) {
        outErrKey = "commands.function.error.missing_argument";
        outErrArgs = {std::string(fnId), std::string(varName)};
        return false;
      }
      outExpanded.append(stringifyMacroTag(*val));
      ++varCount;
      start = endParen + 1;
      pos = templateLine.find('$', start);
    } else {
      pos = templateLine.find('$', pos + 1);
    }
  }
  if (varCount == 0) {
    outErrKey = "commands.function.instantiationFailure";
    outErrArgs = {std::string(fnId), "No variables in macro"};
    return false;
  }
  if (start < templateLine.size())
    outExpanded.append(templateLine.substr(start));
  if (outExpanded.size() > 2000000) {
    outErrKey = "commands.function.instantiationFailure";
    outErrArgs = {std::string(fnId), "Expanded macro line exceeds 2000000"};
    return false;
  }
  return true;
}

std::string_view trimAsciiWs(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
    s.remove_suffix(1);
  }
  return s;
}

bool checkParseMinBounds(const Node &node, double value) noexcept {
  if (node.hasMinimum)
    return value >= node.minimum;
  if (!node.hasMaximum && (node.minimum != 0.0 || node.maximum != 0.0))
    return value >= node.minimum;
  return true;
}

bool checkParseMaxBounds(const Node &node, double value) noexcept {
  if (node.hasMaximum)
    return value <= node.maximum;
  if (!node.hasMinimum && (node.minimum != 0.0 || node.maximum != 0.0))
    return value <= node.maximum;
  return true;
}

bool canParseArgumentNode(const Node &node, StringReader &reader,
                          const Source &source) {
  const std::size_t start = reader.cursor();
  CommandSyntaxError err;
  bool isGreedy = false;

  switch (node.argumentKind) {
  case Node::ArgumentKind::Bool:
    if (!reader.readBoolean(&err))
      return false;
    break;
  case Node::ArgumentKind::Float: {
    auto v = reader.readFloat(&err);
    if (!v)
      return false;
    if (!checkParseMinBounds(node, static_cast<double>(*v)) ||
        !checkParseMaxBounds(node, static_cast<double>(*v))) {
      if (node.hasMinimum && *v < static_cast<float>(node.minimum)) {
        reader.setCursor(start);
        return false;
      }
      if (node.hasMaximum && *v > static_cast<float>(node.maximum)) {
        reader.setCursor(start);
        return false;
      }
      if (!node.hasMinimum && !node.hasMaximum &&
          (node.minimum != 0.0 || node.maximum != 0.0) &&
          (*v < static_cast<float>(node.minimum) ||
           *v > static_cast<float>(node.maximum))) {
        reader.setCursor(start);
        return false;
      }
    }
    break;
  }
  case Node::ArgumentKind::Double: {
    auto v = reader.readDouble(&err);
    if (!v || !checkParseMinBounds(node, *v) || !checkParseMaxBounds(node, *v)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::Integer: {
    auto v = reader.readInt(&err);
    if (!v || !checkParseMinBounds(node, static_cast<double>(*v)) ||
        !checkParseMaxBounds(node, static_cast<double>(*v))) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::Long: {
    auto v = reader.readLong(&err);
    if (!v || !checkParseMinBounds(node, static_cast<double>(*v)) ||
        !checkParseMaxBounds(node, static_cast<double>(*v))) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::StringWord:
    if (reader.readUnquotedString().empty()) {
      reader.setCursor(start);
      return false;
    }
    break;
  case Node::ArgumentKind::StringQuotable: {
    if (!reader.canRead())
      return false;
    const bool quoted = StringReader::isQuotedStringStart(reader.peek());
    auto s = reader.readString(&err);
    if (!s || (!quoted && s->empty())) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::StringGreedy:
  case Node::ArgumentKind::Message:
    if (reader.getRemaining().empty())
      return false;
    reader.setCursor(reader.totalLength());
    isGreedy = true;
    break;
  case Node::ArgumentKind::EntitySingle:
  case Node::ArgumentKind::Entities:
  case Node::ArgumentKind::PlayerSingle:
  case Node::ArgumentKind::Players: {
    const bool singleOnly =
        (node.argumentKind == Node::ArgumentKind::EntitySingle ||
         node.argumentKind == Node::ArgumentKind::PlayerSingle);
    const bool playersOnly =
        (node.argumentKind == Node::ArgumentKind::PlayerSingle ||
         node.argumentKind == Node::ArgumentKind::Players);
    auto sel = parseEntitySelector(reader, singleOnly, playersOnly, &err);
    if (!sel)
      return false;
    if (sel->usesSelector && source.permissionLevel < 2) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::BlockPos:
    if (!parseBlockPos(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::ColumnPos:
    if (!parseColumnPos(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Vec3:
    if (!parseVec3(reader, true, &err))
      return false;
    break;
  case Node::ArgumentKind::Vec2:
    if (!parseVec2(reader, true, &err))
      return false;
    break;
  case Node::ArgumentKind::BlockState:
    if (!parseBlockStateInput(reader, true, &err))
      return false;
    break;
  case Node::ArgumentKind::BlockPredicate:
    if (!parseBlockPredicateInput(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::ItemStack:
    if (!parseItemInput(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::ItemPredicate:
    if (!parseItemPredicateInput(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Color:
    if (!parseColor(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::NbtCompoundTag:
    if (!parseSnbtCompound(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::NbtTag:
    if (!parseSnbtTag(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Swizzle:
    if (!parseSwizzle(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Rotation:
    if (!parseRotation(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::EntityAnchor:
    if (!parseEntityAnchor(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::IntRange:
    if (!parseIntRange(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::FloatRange:
    if (!parseFloatRange(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Dimension:
  case Node::ArgumentKind::Identifier:
    if (!reader.readIdentifier(&err))
      return false;
    break;
  case Node::ArgumentKind::GameMode:
    if (!parseGameMode(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Time:
    if (!parseTimeDuration(reader, static_cast<int>(node.minimum), &err))
      return false;
    break;
  case Node::ArgumentKind::Particle:
    if (!parseParticleInput(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Resource:
  case Node::ArgumentKind::ResourceKey: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    if (!node.resourceValues.empty() && !node.resourceValues.contains(*id)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::ResourceOrTag: {
    bool isTag = false;
    if (reader.canRead() && reader.peek() == '#') {
      isTag = true;
      reader.skip();
    }
    auto id = reader.readIdentifier(&err);
    if (!id) {
      reader.setCursor(start);
      return false;
    }
    if (!isTag && !node.resourceValues.empty() &&
        !node.resourceValues.contains(*id)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::Uuid:
    if (!parseUuid(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Angle:
    if (!parseAngle(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::TemplateRotation:
    if (!parseTemplateRotation(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::TemplateMirror:
    if (!parseTemplateMirror(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Component:
  case Node::ArgumentKind::Style: {
    auto tag = parseSnbtTag(reader, &err);
    if (!tag || (node.argumentKind == Node::ArgumentKind::Style &&
                 !tag->isCompound())) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::NbtPath:
    if (!parseNbtPath(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Objective:
  case Node::ArgumentKind::Team:
    if (reader.readUnquotedString().empty())
      return false;
    break;
  case Node::ArgumentKind::ObjectiveCriteria: {
    const std::size_t s = reader.cursor();
    while (reader.canRead() && reader.peek() != ' ')
      reader.skip();
    const std::string_view crit =
        std::string_view(reader.string()).substr(s, reader.cursor() - s);
    if (!isValidObjectiveCriteria(crit)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::Operation:
    if (!parseScoreOperation(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::ScoreboardSlot:
    if (!parseDisplaySlot(reader.readUnquotedString())) {
      reader.setCursor(start);
      return false;
    }
    break;
  case Node::ArgumentKind::ScoreHolderSingle:
  case Node::ArgumentKind::ScoreHolderMultiple: {
    auto sh = parseScoreHolder(
        reader, node.argumentKind == Node::ArgumentKind::ScoreHolderMultiple,
        &err);
    if (!sh)
      return false;
    if (sh->selector && sh->selector->usesSelector &&
        source.permissionLevel < 2) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::ItemSlot:
    if (!parseItemSlot(reader, &err))
      return false;
    break;
  case Node::ArgumentKind::Function: {
    if (reader.canRead() && reader.peek() == '#')
      reader.skip();
    if (!reader.readIdentifier(&err)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  }

  if (!isGreedy && reader.canRead() && reader.peek() != ' ') {
    reader.setCursor(start);
    return false;
  }
  return true;
}

bool canParseNodeRecursive(const Node *node, StringReader &reader,
                           const Source &source, int redirectDepth) {
  if (!node || redirectDepth > 64)
    return false;
  while (reader.canRead() && reader.peek() == ' ')
    reader.skip();
  if (!reader.canRead())
    return node->executable();

  const std::size_t tokenPos = reader.cursor();
  std::size_t wordEnd = tokenPos;
  while (wordEnd < reader.totalLength() && reader.string()[wordEnd] != ' ')
    ++wordEnd;
  const std::string_view literalWord =
      std::string_view(reader.string()).substr(tokenPos, wordEnd - tokenPos);

  for (const auto &child : node->children) {
    if (child->kind != Node::Kind::Literal || child->name != literalWord)
      continue;
    if (child->requirement && !child->requirement(source))
      continue;
    reader.setCursor(wordEnd);
    if (canParseNodeRecursive(child.get(), reader, source, redirectDepth))
      return true;
    reader.setCursor(tokenPos);
  }

  for (const auto &child : node->children) {
    if (child->kind != Node::Kind::Argument)
      continue;
    if (child->requirement && !child->requirement(source))
      continue;
    if (!canParseArgumentNode(*child, reader, source)) {
      reader.setCursor(tokenPos);
      continue;
    }
    if (canParseNodeRecursive(child.get(), reader, source, redirectDepth))
      return true;
    reader.setCursor(tokenPos);
  }

  if (node->redirectTarget != nullptr) {
    const Node *target = node->redirectTarget;
    if (target->requirement && !target->requirement(source))
      return false;
    if (canParseNodeRecursive(target, reader, source, redirectDepth + 1))
      return true;
    reader.setCursor(tokenPos);
  }
  return false;
}

bool canParseCommandLine(const Dispatcher &dispatcher, std::string_view line,
                         const Source &source) {
  const Node &root = dispatcher.root();
  if (root.requirement && !root.requirement(source))
    return false;
  StringReader reader(line);
  while (reader.canRead() && reader.peek() == ' ')
    reader.skip();
  if (!reader.canRead())
    return false;
  return canParseNodeRecursive(&root, reader, source, 0);
}

struct FunctionRunResult {
  bool found = false;
  bool hasReturn = false;
  bool returnSuccess = false;
  int returnValue = 0;
  int commandsRun = 0;
  bool instantiationFailed = false;
};

const std::vector<std::string> *findFunctionCommands(const Context &ctx,
                                                     World &world,
                                                     std::string_view id) {
  if (const auto *cmds = world.findFunction(id))
    return cmds;
  if (ctx.worlds && ctx.worlds->overworld() && ctx.worlds->overworld()->world &&
      ctx.worlds->overworld()->world.get() != &world) {
    return ctx.worlds->overworld()->world->findFunction(id);
  }
  return nullptr;
}

const std::vector<std::string> *findFunctionTagList(const Context &ctx,
                                                    World &world,
                                                    std::string_view tagId) {
  if (const auto *entries = world.findFunctionTag(tagId))
    return entries;
  if (ctx.worlds && ctx.worlds->overworld() && ctx.worlds->overworld()->world &&
      ctx.worlds->overworld()->world.get() != &world) {
    return ctx.worlds->overworld()->world->findFunctionTag(tagId);
  }
  return nullptr;
}

bool collectTagFunctionIds(const Context &ctx, World &world,
                           std::string_view tagId,
                           std::vector<std::string> &outIds,
                           std::unordered_set<std::string> &visitedTags) {
  const std::string key = normalizeResourceId(tagId);
  if (!visitedTags.insert(key).second)
    return true;
  const auto *entries = findFunctionTagList(ctx, world, tagId);
  if (!entries)
    return false;
  for (const std::string &entry : *entries) {
    if (entry.starts_with('#')) {
      (void)collectTagFunctionIds(ctx, world, entry.substr(1), outIds,
                                  visitedTags);
    } else {
      outIds.push_back(entry);
    }
  }
  return true;
}

bool prepareSingleFunctionLines(const Dispatcher &dispatcher,
                                const Source &compileSrc, std::string_view id,
                                const std::vector<std::string> &cmds,
                                const nbt::Tag *macroArgs,
                                std::vector<std::string> &outLines,
                                Source *errorReportSrc) {
  struct PreparedLine {
    std::string text;
    bool isMacro = false;
  };
  std::vector<PreparedLine> prepared;
  prepared.reserve(cmds.size());
  bool hasMacro = false;

  for (std::size_t i = 0; i < cmds.size(); ++i) {
    std::string line(trimAsciiWs(cmds[i]));
    if (!line.empty() && line.back() == '\\') {
      do {
        line.pop_back();
        if (i + 1 >= cmds.size()) {
          if (errorReportSrc) {
            errorReportSrc->failure("commands.function.instantiationFailure",
                                    {std::string(id),
                                     "Line continuation at end of file"});
          }
          return false;
        }
        line.append(trimAsciiWs(cmds[++i]));
      } while (!line.empty() && line.back() == '\\');
    }
    std::string_view trimmed = trimAsciiWs(line);
    if (trimmed.empty() || trimmed.front() == '#')
      continue;
    if (trimmed.front() == '$') {
      hasMacro = true;
      std::string expanded;
      std::string errKey;
      std::vector<std::string> errArgs;
      if (!instantiateMacroLine(trimmed.substr(1), macroArgs, id, expanded,
                                errKey, errArgs)) {
        if (errorReportSrc)
          errorReportSrc->failure(std::move(errKey), std::move(errArgs));
        return false;
      }
      prepared.push_back({std::move(expanded), true});
    } else {
      prepared.push_back({std::string(trimmed), false});
    }
  }

  // Java MacroFunction.java:138-183: instantiate and parse ALL expanded lines
  // before executing line 0 so parse failure produces zero side effects.
  if (hasMacro) {
    for (const PreparedLine &pl : prepared) {
      if (pl.isMacro) {
        // Java MacroFunction.MacroEntry.instantiate (MacroFunction.java:173-183):
        // parse the substituted command as supplied without skipping `#`
        // comments, empty expansions, or stripping a leading `/`.
        const std::string_view rawLine(pl.text);
        if (!canParseCommandLine(dispatcher, rawLine, compileSrc)) {
          if (errorReportSrc) {
            errorReportSrc->failure("commands.function.error.parse",
                                    {std::string(id), std::string(rawLine),
                                     "Invalid macro command"});
          }
          return false;
        }
      } else {
        std::string_view lineView = trimAsciiWs(pl.text);
        if (lineView.empty() || lineView.front() == '#')
          continue;
        if (lineView.front() == '/')
          lineView.remove_prefix(1);
        if (!canParseCommandLine(dispatcher, lineView, compileSrc)) {
          if (errorReportSrc) {
            errorReportSrc->failure("commands.function.error.parse",
                                    {std::string(id), std::string(lineView),
                                     "Invalid macro command"});
          }
          return false;
        }
      }
    }
  }

  outLines.clear();
  outLines.reserve(prepared.size());
  for (PreparedLine &pl : prepared)
    outLines.push_back(std::move(pl.text));
  return true;
}

FunctionRunResult executePreparedFunctionLines(
    const Dispatcher &dispatcher, const Context &ctx, World &world,
    Source fnSrc, const std::vector<std::string> &preparedLines,
    bool chargeCallCost = true) {
  FunctionRunResult result;
  result.found = true;

  if (!fnSrc.executionBudget) {
    auto budget = std::make_shared<Source::ExecutionBudget>();
    const int limit = ctx.gameRules ? ctx.gameRules->maxCommandChainLength
                                    : world.rules.maxCommandChainLength;
    const int forkLim = ctx.gameRules ? ctx.gameRules->maxCommandForks
                                      : world.rules.maxCommandForks;
    budget->remainingCommands = std::max(1, limit);
    budget->forkLimit = std::max(0, forkLim);
    fnSrc.executionBudget = std::move(budget);
  }
  auto &budget = *fnSrc.executionBudget;
  // Java CallFunction.execute (CallFunction.java:25) charges 1 quota per call.
  // When invoked via Dispatcher::run("function ..."), Dispatcher::run has
  // already charged 1 quota for the /function command itself, so avoid
  // double-charging on the first function entry.
  if (budget.exhausted || (chargeCallCost && budget.remainingCommands <= 0)) {
    budget.exhausted = true;
    return result;
  }
  if (chargeCallCost) {
    --budget.remainingCommands;
  }
  if (budget.remainingCommands <= 0) {
    budget.exhausted = true;
    return result;
  }

  fnSrc.world = &world;
  fnSrc.resultCallback = {};
  fnSrc.hadFailure = false;
  fnSrc.isReturnChain = false;
  auto frame = std::make_shared<Source::ReturnFrame>();
  fnSrc.returnFrame = frame;

  for (const std::string &pl : preparedLines) {
    if (frame->returned)
      break;
    if (budget.exhausted || budget.remainingCommands <= 0) {
      budget.exhausted = true;
      break;
    }
    std::string_view lineView = trimAsciiWs(pl);
    if (lineView.empty() || lineView.front() == '#')
      continue;
    if (lineView.front() == '/')
      lineView.remove_prefix(1);
    Source lineSrc = fnSrc;
    lineSrc.messages.clear();
    const int beforeBudget = budget.remainingCommands;
    const int res = dispatcher.run(lineView, lineSrc, ctx);
    const bool commandExecuted = (budget.remainingCommands < beforeBudget);
    if (!commandExecuted) {
      --budget.remainingCommands;
    }
    if (budget.remainingCommands <= 0)
      budget.exhausted = true;
    // Count commands that actually executed (including nested `/function` or
    // `/scoreboard players get` returning negative values such as -5 or -1).
    if (commandExecuted || res >= 0 || frame->returned)
      ++result.commandsRun;
    if (frame->returned)
      break;
  }

  if (frame->returned) {
    result.hasReturn = true;
    result.returnSuccess = frame->success;
    result.returnValue = frame->value;
  }
  return result;
}

FunctionRunResult runFunctionImpl(const Dispatcher &dispatcher,
                                  const Context &ctx, World &world,
                                  const Source &baseSrc, std::string_view id,
                                  bool isTag, int depth,
                                  bool returnParentFrame = false,
                                  const nbt::Tag *macroArgs = nullptr,
                                  Source *errorReportSrc = nullptr) {
  FunctionRunResult result;
  if (depth > 512)
    return result;

  Source fnSrc = baseSrc;
  fnSrc.world = &world;
  const bool dispatcherAlreadyCharged = (fnSrc.executionBudget != nullptr);
  if (!fnSrc.executionBudget) {
    auto budget = std::make_shared<Source::ExecutionBudget>();
    const int limit = ctx.gameRules ? ctx.gameRules->maxCommandChainLength
                                    : world.rules.maxCommandChainLength;
    const int forkLim = ctx.gameRules ? ctx.gameRules->maxCommandForks
                                      : world.rules.maxCommandForks;
    budget->remainingCommands = std::max(1, limit);
    budget->forkLimit = std::max(0, forkLim);
    fnSrc.executionBudget = std::move(budget);
  }

  Source compileSrc = fnSrc;
  if (compileSrc.permissionLevel < 2)
    compileSrc.permissionLevel = 2;

  if (isTag) {
    std::string_view tagId = id.starts_with('#') ? id.substr(1) : id;
    std::vector<std::string> fnIds;
    std::unordered_set<std::string> visitedTags;
    if (!collectTagFunctionIds(ctx, world, tagId, fnIds, visitedTags))
      return result; // found = false
    result.found = true;

    // Instantiate and pre-parse functions in tag order (matching Java
    // FunctionCommand.java:127-142, 166-216 + CustomCommandExecutor.java:20-27):
    // if a later member fails instantiation/pre-parsing, stop queuing further
    // members and report the error, while still executing all earlier valid
    // functions already queued before the failure.
    std::vector<std::vector<std::string>> preparedFunctions;
    preparedFunctions.reserve(fnIds.size());
    bool hadInstantiationFailure = false;
    for (const std::string &fnId : fnIds) {
      const auto *cmds = findFunctionCommands(ctx, world, fnId);
      if (!cmds)
        continue;
      std::vector<std::string> preparedLines;
      if (!prepareSingleFunctionLines(dispatcher, compileSrc, fnId, *cmds,
                                      macroArgs, preparedLines,
                                      errorReportSrc)) {
        hadInstantiationFailure = true;
        break;
      }
      preparedFunctions.push_back(std::move(preparedLines));
    }

    if (preparedFunctions.empty()) {
      result.instantiationFailed = hadInstantiationFailure;
      return result;
    }

    if (preparedFunctions.size() == 1 && !hadInstantiationFailure) {
      return executePreparedFunctionLines(dispatcher, ctx, world, fnSrc,
                                          preparedFunctions.front(),
                                          !dispatcherAlreadyCharged);
    }

    bool anyReturn = false;
    int returnSum = 0;
    for (std::size_t idx = 0; idx < preparedFunctions.size(); ++idx) {
      const auto &preparedLines = preparedFunctions[idx];
      if (fnSrc.executionBudget->exhausted ||
          fnSrc.executionBudget->remainingCommands <= 0) {
        fnSrc.executionBudget->exhausted = true;
        break;
      }
      const bool chargeCost = (idx > 0) || !dispatcherAlreadyCharged;
      const FunctionRunResult sub = executePreparedFunctionLines(
          dispatcher, ctx, world, fnSrc, preparedLines, chargeCost);
      result.commandsRun += sub.commandsRun;
      if (sub.hasReturn) {
        if (returnParentFrame) {
          // Java CallFunction(..., returnParentFrame=true): first return
          // discards the enclosing frame and skips remaining functions.
          result.hasReturn = true;
          result.returnSuccess = sub.returnSuccess;
          result.returnValue = sub.returnValue;
          result.instantiationFailed = hadInstantiationFailure;
          return result;
        }
        // Java FunctionCommand.queueFunctionsNoReturn Accumulator: sums
        // returned values across functions in a tag (failure contributes 0).
        anyReturn = true;
        returnSum += (sub.returnSuccess ? sub.returnValue : 0);
      }
    }
    if (hadInstantiationFailure) {
      result.instantiationFailed = true;
      return result;
    }
    if (anyReturn) {
      result.hasReturn = true;
      result.returnSuccess = true;
      result.returnValue = returnSum;
    }
    return result;
  }

  const auto *cmds = findFunctionCommands(ctx, world, id);
  if (!cmds)
    return result; // found = false
  result.found = true;

  std::vector<std::string> preparedLines;
  if (!prepareSingleFunctionLines(dispatcher, compileSrc, id, *cmds, macroArgs,
                                  preparedLines, errorReportSrc)) {
    result.instantiationFailed = true;
    return result;
  }
  return executePreparedFunctionLines(dispatcher, ctx, world, fnSrc,
                                      preparedLines, !dispatcherAlreadyCharged);
}

// ---------------------------------------------------------------------------
// 4. /advancement helpers
// ---------------------------------------------------------------------------

struct ResolvedAdvancement {
  std::string id;
  std::optional<std::string> parent;
  std::vector<std::string> criteria;
  std::vector<std::vector<std::string>> requirements;
  adv::AdvancementRewards rewards;
};

const adv::AdvancementRegistry &defaultVanillaAdvancements() {
  static const adv::AdvancementRegistry kBuiltin =
      adv::AdvancementRegistry::createBuiltinVanilla();
  return kBuiltin;
}

std::map<std::string, ResolvedAdvancement, std::less<>>
buildResolvedAdvancementMap(const Context &ctx, const World &world) {
  std::map<std::string, ResolvedAdvancement, std::less<>> out;
  const adv::AdvancementRegistry &builtin = defaultVanillaAdvancements();

  auto populateFromRich = [](const adv::AdvancementDefinition &rdef) {
    ResolvedAdvancement res;
    res.id = rdef.id;
    res.parent = rdef.parent;
    res.criteria.reserve(rdef.criteria.size());
    for (const auto &[cname, _] : rdef.criteria)
      res.criteria.push_back(cname);
    res.requirements = rdef.effectiveRequirements();
    res.rewards = rdef.rewards;
    return res;
  };

  for (const auto &[id, def] : world.advancements()) {
    ResolvedAdvancement res;
    res.id = def.id;
    res.parent = def.parent;
    res.criteria = def.criteria;
    const adv::AdvancementDefinition *rich =
        ctx.advancementRegistry ? ctx.advancementRegistry->get(def.id) : nullptr;
    if (!rich)
      rich = builtin.get(def.id);
    if (rich) {
      const auto effReq = rich->effectiveRequirements();
      bool allReferencedKnown = !effReq.empty();
      for (const auto &group : effReq) {
        for (const std::string &cname : group) {
          if (std::find(res.criteria.begin(), res.criteria.end(), cname) ==
              res.criteria.end()) {
            allReferencedKnown = false;
            break;
          }
        }
        if (!allReferencedKnown)
          break;
      }
      if (allReferencedKnown) {
        res.requirements = effReq;
      }
      res.rewards = rich->rewards;
    }
    if (res.requirements.empty()) {
      for (const std::string &c : res.criteria)
        res.requirements.push_back({c});
    }
    out[res.id] = std::move(res);
  }

  if (ctx.advancementRegistry) {
    for (const auto &[id, rdef] : ctx.advancementRegistry->all()) {
      out[rdef.id] = populateFromRich(rdef);
    }
  }
  return out;
}

void collectAdvancementTreeNodes(
    const std::map<std::string, ResolvedAdvancement, std::less<>> &all,
    std::string_view rootId, bool includeAncestors, bool includeRoot,
    bool includeDescendants,
    std::vector<const ResolvedAdvancement *> &out) {
  const std::string normRoot = normalizeResourceId(rootId);
  const auto findAdv = [&](std::string_view id) -> const ResolvedAdvancement * {
    const auto it = all.find(normalizeResourceId(id));
    return it == all.end() ? nullptr : &it->second;
  };
  const ResolvedAdvancement *start = findAdv(normRoot);
  if (!start)
    return;
  std::unordered_set<std::string> visited;
  auto pushNode = [&](const ResolvedAdvancement *def) {
    if (def && visited.insert(def->id).second)
      out.push_back(def);
  };
  if (includeAncestors) {
    const ResolvedAdvancement *cur =
        start->parent ? findAdv(*start->parent) : nullptr;
    while (cur && visited.insert(cur->id).second) {
      out.push_back(cur);
      cur = cur->parent ? findAdv(*cur->parent) : nullptr;
    }
  }
  if (includeRoot)
    pushNode(start);
  if (includeDescendants) {
    std::vector<std::string> queue{start->id};
    for (std::size_t qi = 0; qi < queue.size(); ++qi) {
      const std::string &parentId = queue[qi];
      for (const auto &[_, cand] : all) {
        if (cand.parent && *cand.parent == parentId) {
          if (visited.insert(cand.id).second) {
            out.push_back(&cand);
            queue.push_back(cand.id);
          }
        }
      }
    }
  }
}

// Matches AdvancementRequirements.test (AdvancementRequirements.java:40-52):
// outer list is AND, inner list is OR.
bool isAdvancementDone(const ResolvedAdvancement &def,
                       const AdvancementProgress &prog) {
  if (def.requirements.empty())
    return false;
  for (const auto &orGroup : def.requirements) {
    bool anyMet = false;
    for (const std::string &criterion : orGroup) {
      if (prog.obtainedCriteria.contains(criterion)) {
        anyMet = true;
        break;
      }
    }
    if (!anyMet)
      return false;
  }
  return true;
}

// Matches AdvancementRewards.grant (AdvancementRewards.java:37-85).
void grantAdvancementRewards(const Context &ctx, World &world,
                             ServerPlayer &player,
                             const ResolvedAdvancement &def) {
  if (def.rewards.empty())
    return;
  if (def.rewards.experience != 0) {
    player.giveExperiencePoints(def.rewards.experience);
  }
  if (!def.rewards.loot.empty()) {
    LootParams params;
    params.world = &world;
    params.origin = player.position;
    params.thisEntity = &player;
    LootContext lootCtx =
        LootContext::Builder(params).withRegistry(&world.lootTables()).create();
    for (const std::string &tableId : def.rewards.loot) {
      const LootTable *table = world.lootTables().find(tableId);
      if (!table)
        continue;
      for (ItemStack &stack : table->getRandomItems(lootCtx)) {
        if (stack.empty())
          continue;
        int remaining = stack.count;
        if (player.onItemPickup) {
          const int accepted = player.onItemPickup(stack);
          remaining = std::max(0, stack.count - accepted);
        } else {
          for (int slot = 0; slot < 36 && remaining > 0; ++slot) {
            const ItemStack &cur = player.getInventoryItem(slot);
            if (!cur.empty() && cur.isSameItemSameComponents(stack)) {
              const int maxSt = std::max(1, cur.maxStackSize());
              const int space = maxSt - cur.count;
              if (space > 0) {
                ItemStack updated = cur;
                const int add = std::min(space, remaining);
                updated.count += add;
                player.setInventoryItem(slot, std::move(updated));
                remaining -= add;
              }
            }
          }
          for (int slot = 0; slot < 36 && remaining > 0; ++slot) {
            if (player.getInventoryItem(slot).empty()) {
              ItemStack placed = stack;
              const int maxSt = std::max(1, placed.maxStackSize());
              placed.count = std::min(maxSt, remaining);
              remaining -= placed.count;
              player.setInventoryItem(slot, std::move(placed));
            }
          }
        }
        if (remaining > 0) {
          ItemStack dropped = stack;
          dropped.count = remaining;
          world.spawnItemAt(player.position, dropped, false);
        }
      }
    }
  }
  if (!def.rewards.recipes.empty() && ctx.modifyRecipes) {
    for (const std::string &recipeId : def.rewards.recipes) {
      (void)ctx.modifyRecipes(player, recipeId, true);
    }
  }
  if (def.rewards.function && !def.rewards.function->empty() &&
      ctx.dispatcher) {
    Source fnSrc;
    fnSrc.permissionLevel = 2;
    fnSrc.silent = true;
    fnSrc.world = &world;
    fnSrc.entity = &player;
    fnSrc.position = player.position;
    fnSrc.yaw = player.yaw;
    fnSrc.pitch = player.pitch;
    fnSrc.name = player.username;
    (void)runFunctionImpl(*ctx.dispatcher, ctx, world, fnSrc,
                          *def.rewards.function, false, 0);
  }
}

bool grantAdvancementNode(const Context &ctx, World &world,
                          ServerPlayer &player,
                          const ResolvedAdvancement &def,
                          std::optional<std::string_view> singleCriterion) {
  AdvancementProgress &prog = player.advancements[def.id];
  const bool wasDone = prog.done;
  bool changed = false;
  if (singleCriterion.has_value()) {
    const bool known = std::find(def.criteria.begin(), def.criteria.end(),
                                 *singleCriterion) != def.criteria.end();
    if (!known)
      return false;
    if (prog.obtainedCriteria.insert(std::string(*singleCriterion)).second)
      changed = true;
  } else {
    for (const std::string &c : def.criteria) {
      if (prog.obtainedCriteria.insert(c).second)
        changed = true;
    }
  }
  const bool nowDone = isAdvancementDone(def, prog);
  if (nowDone && !wasDone) {
    prog.done = true;
    changed = true;
    grantAdvancementRewards(ctx, world, player, def);
  }
  return changed;
}

bool revokeAdvancementNode(ServerPlayer &player,
                           const ResolvedAdvancement &def,
                           std::optional<std::string_view> singleCriterion) {
  auto it = player.advancements.find(def.id);
  if (it == player.advancements.end())
    return false;
  AdvancementProgress &prog = it->second;
  bool changed = false;
  if (singleCriterion.has_value()) {
    if (prog.obtainedCriteria.erase(std::string(*singleCriterion)) > 0)
      changed = true;
  } else {
    if (!prog.obtainedCriteria.empty() || prog.done) {
      prog.obtainedCriteria.clear();
      changed = true;
    }
  }
  if (prog.done && !isAdvancementDone(def, prog)) {
    prog.done = false;
    changed = true;
  }
  if (prog.obtainedCriteria.empty() && !prog.done)
    player.advancements.erase(it);
  return changed;
}

// ---------------------------------------------------------------------------
// 5. /execute store & score helpers
// ---------------------------------------------------------------------------

enum class StoreNumericType : std::uint8_t {
  Byte,
  Short,
  Int,
  Long,
  Float,
  Double,
};

std::int32_t javaDoubleToInt(double d) noexcept {
  if (std::isnan(d))
    return 0;
  if (d <= static_cast<double>(std::numeric_limits<std::int32_t>::min()))
    return std::numeric_limits<std::int32_t>::min();
  if (d >= static_cast<double>(std::numeric_limits<std::int32_t>::max()))
    return std::numeric_limits<std::int32_t>::max();
  return static_cast<std::int32_t>(std::trunc(d));
}

std::int64_t javaDoubleToLong(double d) noexcept {
  if (std::isnan(d))
    return 0;
  constexpr double kMinLong = -9223372036854775808.0;
  constexpr double kMaxLongExclusive = 9223372036854775808.0;
  if (d <= kMinLong)
    return std::numeric_limits<std::int64_t>::min();
  if (d >= kMaxLongExclusive)
    return std::numeric_limits<std::int64_t>::max();
  return static_cast<std::int64_t>(std::trunc(d));
}

nbt::Tag convertStoredNumber(StoreNumericType type, int value, double scale) {
  // Java ExecuteCommand.java:299-395 uses Java's narrowing primitive casts
  // (JLS §5.1.3: truncation toward zero; double->short/byte narrows via int).
  const double scaled = static_cast<double>(value) * scale;
  switch (type) {
  case StoreNumericType::Byte:
    return nbt::Tag::makeByte(
        static_cast<std::int8_t>(static_cast<std::uint8_t>(javaDoubleToInt(scaled))));
  case StoreNumericType::Short:
    return nbt::Tag::makeShort(static_cast<std::int16_t>(
        static_cast<std::uint16_t>(javaDoubleToInt(scaled))));
  case StoreNumericType::Int:
    return nbt::Tag::makeInt(javaDoubleToInt(scaled));
  case StoreNumericType::Long:
    return nbt::Tag::makeLong(javaDoubleToLong(scaled));
  case StoreNumericType::Float:
    return nbt::Tag::makeFloat(static_cast<float>(scaled));
  case StoreNumericType::Double:
    return nbt::Tag::makeDouble(scaled);
  }
  return nbt::Tag::makeInt(javaDoubleToInt(scaled));
}

bool compareScores(int lhs, std::string_view cmp, int rhs) noexcept {
  if (cmp == "<")
    return lhs < rhs;
  if (cmp == "<=")
    return lhs <= rhs;
  if (cmp == "=")
    return lhs == rhs;
  if (cmp == ">")
    return lhs > rhs;
  if (cmp == ">=")
    return lhs >= rhs;
  return false;
}

template <typename CountFn>
auto makeNumericConditionalTerminal(const Node &execRoot, bool expected,
                                    CountFn fn) {
  // Matches ExecuteCommand.java:691-699,747-768:
  // intermediate `if/unless ... run ...` acts as a boolean gate (count > 0),
  // while terminal `if ...` returns the actual match count (`pass_count`) and
  // terminal `unless ...` fails with `fail_count` when count > 0.
  return [execRoot = &execRoot, expected, fn = std::move(fn)](auto builder) {
    return std::move(builder)
        .fork(*execRoot,
              [expected, fn](const Context &ctx, const Source &src,
                             const CommandContext &cc) -> std::vector<Source> {
                const bool matched = (fn(ctx, src, cc) > 0);
                if (matched == expected)
                  return {src};
                return {};
              })
        .executes([expected, fn](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
          const int count = fn(ctx, src, cc);
          if (expected) {
            if (count > 0) {
              src.success("commands.execute.conditional.pass_count",
                          {std::to_string(count)}, false);
              return count;
            }
            src.failure("commands.execute.conditional.fail");
            return 0;
          }
          if (count == 0) {
            src.success("commands.execute.conditional.pass", {}, false);
            return 1;
          }
          src.failure("commands.execute.conditional.fail_count",
                      {std::to_string(count)});
          return 0;
        });
  };
}

template <typename PredicateFn>
auto makeConditionalTerminal(const Node &execRoot, bool expected,
                             PredicateFn fn) {
  return [execRoot = &execRoot, expected,
          fn = std::move(fn)](auto builder) {
    return std::move(builder)
        .fork(*execRoot,
              [expected, fn](const Context &ctx, const Source &src,
                             const CommandContext &cc)
                  -> std::vector<Source> {
                if (fn(ctx, src, cc) == expected)
                  return {src};
                return {};
              })
        .executes([expected, fn](const Context &ctx, Source &src,
                                 const CommandContext &cc) -> int {
          const bool ok = (fn(ctx, src, cc) == expected);
          if (ok) {
            src.success("commands.execute.conditional.pass", {}, false);
            return 1;
          }
          src.failure("commands.execute.conditional.fail");
          return 0;
        });
  };
}

JsonMutVal nbtTagToJsonValue(JsonMutDoc &doc, const nbt::Tag &tag) {
  switch (tag.type()) {
  case 1: // Byte (boolean/byte)
    if (tag.asNumber() == 0 || tag.asNumber() == 1)
      return doc.makeBool(tag.asNumber() != 0);
    return doc.makeInt(tag.asNumber());
  case 2: // Short
  case 3: // Int
  case 4: // Long
    return doc.makeInt(tag.asNumber());
  case 5: // Float
  case 6: // Double
    return doc.makeDouble(tag.asReal());
  case 8: // String
    return doc.makeString(tag.asStringView());
  case 9: { // List
    JsonMutVal arr = doc.makeArray();
    for (const nbt::Tag &el : tag.asList())
      arr.push(nbtTagToJsonValue(doc, el));
    return arr;
  }
  case 10: { // Compound
    JsonMutVal obj = doc.makeObject();
    for (const auto &[k, v] : tag.asCompound())
      obj.put(k, nbtTagToJsonValue(doc, v));
    return obj;
  }
  default:
    return doc.makeNull();
  }
}

bool resolveItemModifierFns(World &world, std::string_view rawSpec,
                            std::vector<LootFunctionNode> &outFns,
                            std::string &outErr) {
  std::string_view trimmed = trimAsciiWs(rawSpec);
  if (trimmed.empty()) {
    outErr = "commands.item.modifier.unknown";
    return false;
  }
  if (trimmed.front() == '{' || trimmed.front() == '[') {
    std::string parseErr;
    if (parseLootItemModifierJson(trimmed, outFns, parseErr))
      return true;
    StringReader sr(trimmed);
    CommandSyntaxError snbtErr;
    if (auto tag = parseSnbtTag(sr, &snbtErr); tag && !sr.canRead()) {
      JsonMutDoc jsonDoc;
      const std::string json = nbtTagToJsonValue(jsonDoc, *tag).serialize();
      if (parseLootItemModifierJson(json, outFns, parseErr))
        return true;
    }
    outErr = "commands.item.modifier.unknown";
    return false;
  }
  const auto *found =
      world.lootTables().findItemModifier(normalizeResourceId(trimmed));
  if (!found) {
    outErr = "commands.item.modifier.unknown";
    return false;
  }
  outFns = *found;
  return true;
}

ItemStack applyItemModifierToStack(World &world, const Source &src,
                                   const std::vector<LootFunctionNode> &fns,
                                   ItemStack stack) {
  LootParams params;
  params.world = &world;
  params.origin = src.position;
  params.thisEntity = src.entity;
  LootContext lootCtx =
      LootContext::Builder(params).withRegistry(&world.lootTables()).create();
  ItemStack out = applyLootFunctions(fns, std::move(stack), lootCtx);
  if (!out.empty() && out.item()) {
    out.count = std::min(out.count, std::max(1, out.maxStackSize()));
  }
  return out;
}

} // namespace

int executeWorldFunction(World &world, std::string_view id, bool isTag) {
  static const Dispatcher *const kDefaultDispatcher = []() {
    auto *d = new Dispatcher();
    registerVanillaCommands(*d);
    return d;
  }();
  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &world.scoreboard();
  ctx.gameRules = &world.rules;
  ctx.dispatcher = kDefaultDispatcher;
  Source src;
  src.permissionLevel = 2;
  src.silent = true;
  src.world = &world;
  src.name = "Server";
  const FunctionRunResult res =
      runFunctionImpl(*kDefaultDispatcher, ctx, world, src, id, isTag, 0);
  if (!res.found || res.instantiationFailed)
    return 0;
  return res.hasReturn ? (res.returnSuccess ? res.returnValue : 0)
                       : res.commandsRun;
}

LiteralBuilder addExecuteScoreAndDataConditionals(const Node &execRoot,
                                                  LiteralBuilder parent,
                                                  bool expected) {
  auto makeScoreCompare = [&](const char *opLiteral) {
    auto eval = [op = std::string_view(opLiteral)](
                    const Context &ctx, const Source &src,
                    const CommandContext &cc) -> bool {
      const Scoreboard *sb = resolveScoreboard(ctx, src);
      if (!sb)
        return false;
      const auto tNames = cc.getScoreHolder("target").resolve(ctx, src);
      const auto sNames = cc.getScoreHolder("source").resolve(ctx, src);
      if (tNames.size() != 1 || sNames.size() != 1)
        return false;
      const Objective *to = sb->getObjective(cc.getString("targetObjective"));
      const Objective *so = sb->getObjective(cc.getString("sourceObjective"));
      if (!to || !so)
        return false;
      const Score *ts = sb->getPlayerScoreInfo(tNames.front(), to->name);
      const Score *ss = sb->getPlayerScoreInfo(sNames.front(), so->name);
      if (!ts || !ss)
        return false;
      return compareScores(ts->value, op, ss->value);
    };
    return literal(opLiteral).then(
        argument("source", Node::ArgumentKind::ScoreHolderSingle)
            .then(makeConditionalTerminal(execRoot, expected, eval)(
                argument("sourceObjective", Node::ArgumentKind::Objective))));
  };

  auto matchRangeEval = [](const Context &ctx, const Source &src,
                           const CommandContext &cc) -> bool {
    const Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return false;
    const auto tNames = cc.getScoreHolder("target").resolve(ctx, src);
    if (tNames.size() != 1)
      return false;
    const Objective *to = sb->getObjective(cc.getString("targetObjective"));
    if (!to)
      return false;
    const Score *ts = sb->getPlayerScoreInfo(tNames.front(), to->name);
    if (!ts)
      return false;
    return cc.getRange("range").matches(static_cast<double>(ts->value));
  };

  auto dataBlockCount = [](const Context &ctx, const Source &src,
                           const CommandContext &cc) -> int {
    std::string err;
    auto acc = resolveDataAccessor(ctx, src, cc, DataTargetKind::Block, "pos",
                                   err);
    nbt::Tag root;
    if (!acc || !acc->read(root, err))
      return 0;
    return cc.getNbtPath("path").countMatching(root);
  };
  auto dataEntityCount = [](const Context &ctx, const Source &src,
                            const CommandContext &cc) -> int {
    std::string err;
    auto acc = resolveDataAccessor(ctx, src, cc, DataTargetKind::EntityTarget,
                                   "target", err);
    nbt::Tag root;
    if (!acc || !acc->read(root, err))
      return 0;
    return cc.getNbtPath("path").countMatching(root);
  };
  auto dataStorageCount = [](const Context &ctx, const Source &src,
                             const CommandContext &cc) -> int {
    std::string err;
    auto acc = resolveDataAccessor(ctx, src, cc, DataTargetKind::Storage,
                                   "source", err);
    nbt::Tag root;
    if (!acc || !acc->read(root, err))
      return 0;
    return cc.getNbtPath("path").countMatching(root);
  };
  auto predicateIdEval = [](const Context &ctx, const Source &src,
                            const CommandContext &cc) -> bool {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return false;
    const LootConditionNode *pred =
        w->lootTables().findPredicate(normalizeResourceId(cc.getString("predicate")));
    if (!pred)
      return false;
    LootParams params;
    params.world = w;
    params.origin = src.position;
    params.thisEntity = src.entity;
    LootContext lootCtx =
        LootContext::Builder(params).withRegistry(&w->lootTables()).create();
    return evaluateLootCondition(*pred, lootCtx);
  };
  auto predicateInlineEval = [](const Context &ctx, const Source &src,
                                const CommandContext &cc) -> bool {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return false;
    LootConditionNode pred;
    std::string parseErr;
    const std::string_view raw = cc.rawInput("predicate");
    if (!parseLootPredicateJson(raw, pred, parseErr)) {
      JsonMutDoc jsonDoc;
      const std::string json =
          nbtTagToJsonValue(jsonDoc, cc.getNbt("predicate")).serialize();
      if (!parseLootPredicateJson(json, pred, parseErr))
        return false;
    }
    LootParams params;
    params.world = w;
    params.origin = src.position;
    params.thisEntity = src.entity;
    LootContext lootCtx =
        LootContext::Builder(params).withRegistry(&w->lootTables()).create();
    return evaluateLootCondition(pred, lootCtx);
  };
  auto functionCheckEval = [](const Context &ctx, const Source &src,
                              const CommandContext &cc) -> std::optional<bool> {
    World *w = resolveWorld(ctx, src);
    if (!w || !ctx.dispatcher)
      return std::nullopt;
    const std::string &raw = cc.getString("name");
    const bool isTag = raw.starts_with('#');
    const std::string_view id =
        isTag ? std::string_view(raw).substr(1) : std::string_view(raw);
    Source fnSrc = src.withSuppressedOutput(true);
    if (fnSrc.permissionLevel < 2)
      fnSrc.permissionLevel = 2;
    const FunctionRunResult res = runFunctionImpl(
        *ctx.dispatcher, ctx, *w, fnSrc, id, isTag, 0, true);
    if (!res.found || res.instantiationFailed)
      return std::nullopt;
    // Java ExecuteCommand.java:1023-1059: FallthroughTask reports failure (0)
    // when no /return ran; `if function` checks returned value != 0.
    return res.hasReturn && res.returnSuccess && res.returnValue != 0;
  };

  return std::move(parent)
      .then(
          literal("score").then(
              argument("target", Node::ArgumentKind::ScoreHolderSingle)
                  .then(argument("targetObjective",
                                 Node::ArgumentKind::Objective)
                            .then(makeScoreCompare("<"))
                            .then(makeScoreCompare("<="))
                            .then(makeScoreCompare("="))
                            .then(makeScoreCompare(">"))
                            .then(makeScoreCompare(">="))
                            .then(literal("matches").then(
                                makeConditionalTerminal(execRoot, expected,
                                                        matchRangeEval)(
                                    argument("range",
                                             Node::ArgumentKind::IntRange)))))))
      .then(literal("data")
                .then(literal("block").then(
                    argument("pos", Node::ArgumentKind::BlockPos)
                        .then(makeNumericConditionalTerminal(
                            execRoot, expected, dataBlockCount)(argument(
                            "path", Node::ArgumentKind::NbtPath)))))
                .then(literal("entity").then(
                    argument("target", Node::ArgumentKind::EntitySingle)
                        .then(makeNumericConditionalTerminal(
                            execRoot, expected, dataEntityCount)(argument(
                            "path", Node::ArgumentKind::NbtPath)))))
                .then(literal("storage").then(
                    argument("source", Node::ArgumentKind::Identifier)
                        .then(makeNumericConditionalTerminal(
                            execRoot, expected, dataStorageCount)(argument(
                            "path", Node::ArgumentKind::NbtPath))))))
      .then(literal("predicate")
                .then(makeConditionalTerminal(execRoot, expected,
                                              predicateIdEval)(
                    argument("predicate", Node::ArgumentKind::Identifier)))
                .then(makeConditionalTerminal(execRoot, expected,
                                              predicateInlineEval)(
                    argument("predicate", Node::ArgumentKind::NbtCompoundTag))))
      .then(literal("function").then(
          argument("name", Node::ArgumentKind::Function)
              .fork(execRoot,
                    [expected, functionCheckEval](
                        const Context &ctx, const Source &src,
                        const CommandContext &cc) -> std::vector<Source> {
                      const auto res = functionCheckEval(ctx, src, cc);
                      if (res.has_value() && *res == expected)
                        return {src};
                      return {};
                    })
              .executes([expected, functionCheckEval](
                            const Context &ctx, Source &src,
                            const CommandContext &cc) -> int {
                const auto res = functionCheckEval(ctx, src, cc);
                if (res.has_value() && *res == expected) {
                  src.success("commands.execute.conditional.pass", {}, false);
                  return 1;
                }
                src.failure("commands.execute.conditional.fail");
                return 0;
              })));
}

LiteralBuilder buildExecuteStoreBranch(const Node &execRoot, bool storeResult) {
  auto makeStoreDataLeaf = [&](DataTargetKind kind, std::string_view targetArg,
                               const char *typeLit, StoreNumericType numType) {
    return literal(typeLit).then(
        argument("scale", Node::ArgumentKind::Double)
            .redirect(execRoot,
                      [kind, targetArg = std::string(targetArg), numType,
                       storeResult](const Context &ctx, const Source &src,
                                    const CommandContext &cc)
                          -> std::vector<Source> {
                        std::string err;
                        auto acc = resolveDataAccessor(ctx, src, cc, kind,
                                                       targetArg, err);
                        if (!acc)
                          return {};
                        const NbtPath path = cc.getNbtPath("path");
                        const double scale = cc.getDouble("scale");
                        return {src.withResultCallback(
                            [acc = *acc, path, numType, scale,
                             storeResult](bool ok, int res) {
                              nbt::Tag root;
                              std::string rwErr;
                              if (!acc.read(root, rwErr))
                                return;
                              const int val = storeResult ? res : (ok ? 1 : 0);
                              path.set(root,
                                       convertStoredNumber(numType, val, scale));
                              acc.write(root, rwErr);
                            })};
                      }));
  };

  auto wrapStoreDataTypes = [&](DataTargetKind kind, const char *litName,
                                const char *argName,
                                Node::ArgumentKind argKind) {
    return literal(litName).then(
        argument(argName, argKind)
            .then(argument("path", Node::ArgumentKind::NbtPath)
                      .then(makeStoreDataLeaf(kind, argName, "byte",
                                              StoreNumericType::Byte))
                      .then(makeStoreDataLeaf(kind, argName, "short",
                                              StoreNumericType::Short))
                      .then(makeStoreDataLeaf(kind, argName, "int",
                                              StoreNumericType::Int))
                      .then(makeStoreDataLeaf(kind, argName, "long",
                                              StoreNumericType::Long))
                      .then(makeStoreDataLeaf(kind, argName, "float",
                                              StoreNumericType::Float))
                      .then(makeStoreDataLeaf(kind, argName, "double",
                                              StoreNumericType::Double))));
  };

  auto makeStoreBossBarLeaf = [&](const char *litName, bool storeIntoValue) {
    return literal(litName).redirect(
        execRoot,
        [storeIntoValue, storeResult](const Context &ctx, const Source &src,
                                      const CommandContext &cc)
            -> std::vector<Source> {
          BossBarManager *mgr = resolveBossBarManager(ctx, src);
          const std::string id = normalizeResourceId(cc.getString("id"));
          if (!mgr || !mgr->get(id))
            return {};
          return {src.withResultCallback(
              [mgr, id, storeIntoValue, storeResult](bool ok, int res) {
                CustomBossBar *bar = mgr->get(id);
                if (!bar)
                  return;
                const int val = storeResult ? res : (ok ? 1 : 0);
                if (storeIntoValue) {
                  bar->value = val;
                } else {
                  // Matches Java CustomBossEvent.setMax + ExecuteCommand.storeValue:
                  // pass the integer directly without clamping; CustomBossBar::progress()
                  // safely returns 0.0f when max <= 0.
                  bar->max = val;
                }
                mgr->notifyUpdated(id, 2);
              })};
        });
  };

  return literal(storeResult ? "result" : "success")
      .then(literal("score").then(
          argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
              .then(argument("objective", Node::ArgumentKind::Objective)
                        .redirect(execRoot,
                                  [storeResult](const Context &ctx,
                                                const Source &src,
                                                const CommandContext &cc)
                                      -> std::vector<Source> {
                                    Scoreboard *sb = resolveScoreboard(ctx, src);
                                    if (!sb)
                                      return {};
                                    Objective *obj = sb->getObjective(
                                        cc.getString("objective"));
                                    if (!obj)
                                      return {};
                                    const std::vector<std::string> holders =
                                        cc.getScoreHolder("targets").resolve(
                                            ctx, src);
                                    const std::string objName = obj->name;
                                    return {src.withResultCallback(
                                        [sb, holders, objName,
                                         storeResult](bool ok, int res) {
                                          const int v =
                                              storeResult ? res : (ok ? 1 : 0);
                                          for (const std::string &h : holders) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, objName)) {
                                              sc->value = v;
                                            }
                                          }
                                        })};
                                  }))))
      .then(literal("bossbar").then(
          argument("id", Node::ArgumentKind::Identifier)
              .then(makeStoreBossBarLeaf("value", true))
              .then(makeStoreBossBarLeaf("max", false))))
      .then(wrapStoreDataTypes(DataTargetKind::Block, "block", "targetPos",
                               Node::ArgumentKind::BlockPos))
      .then(wrapStoreDataTypes(DataTargetKind::EntityTarget, "entity", "target",
                               Node::ArgumentKind::EntitySingle))
      .then(wrapStoreDataTypes(DataTargetKind::Storage, "storage", "target",
                               Node::ArgumentKind::Identifier));
}

// ---------------------------------------------------------------------------
// 1. /item
// ---------------------------------------------------------------------------

void registerItemCommand(Dispatcher &dispatcher) {
  // Matches ItemInput.createItemStack (ItemInput.java:21-28):
  // fail with `arguments.item.overstacked` when count exceeds maxStackSize.
  auto createValidatedItemStack = [](Source &src, const ItemInput &itemInput,
                                     int count, ItemStack &out) -> bool {
    out = itemInput.createStack(count);
    if (out.empty() || !out.item())
      return true;
    const int maxStack = std::max(1, out.maxStackSize());
    if (count > maxStack) {
      src.failure("arguments.item.overstacked",
                  {std::string(out.item()->name()), std::to_string(maxStack)});
      return false;
    }
    return true;
  };

  auto buildBlockTarget = [createValidatedItemStack]() {
    return literal("block").then(
        argument("pos", Node::ArgumentKind::BlockPos)
            .then(
                argument("slot", Node::ArgumentKind::ItemSlot)
                    .then(literal("with").then(
                        argument("item", Node::ArgumentKind::ItemStack)
                            .executes([createValidatedItemStack](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              World *w = resolveWorld(ctx, src);
                              const Pos pos =
                                  cc.getCoords("pos").resolveBlockPos(src);
                              ItemStack stack;
                              if (!createValidatedItemStack(
                                      src, cc.getItem("item"), 1, stack)) {
                                return 0;
                              }
                              return executeItemSetBlock(
                                  src, w, pos, cc.getItemSlot("slot"),
                                  std::move(stack));
                            })
                            .then(argument("count",
                                           Node::ArgumentKind::Integer)
                                      .bounds(1.0, 99.0)
                                      .executes([createValidatedItemStack](
                                                    const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                                    -> int {
                                        World *w = resolveWorld(ctx, src);
                                        const Pos pos =
                                            cc.getCoords("pos")
                                                .resolveBlockPos(src);
                                        ItemStack stack;
                                        if (!createValidatedItemStack(
                                                src, cc.getItem("item"),
                                                cc.getInt("count"), stack)) {
                                          return 0;
                                        }
                                        return executeItemSetBlock(
                                            src, w, pos,
                                            cc.getItemSlot("slot"),
                                            std::move(stack));
                                      }))))
                    .then(
                        literal("from")
                            .then(literal("block").then(
                                argument("source",
                                         Node::ArgumentKind::BlockPos)
                                    .then(argument("sourceSlot",
                                                   Node::ArgumentKind::ItemSlot)
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                World *w =
                                                    resolveWorld(ctx, src);
                                                if (!w)
                                                  return 0;
                                                const Pos srcPos =
                                                    cc.getCoords("source")
                                                        .resolveBlockPos(src);
                                                ItemStack copied;
                                                std::string errKey;
                                                if (!readBlockSlotItem(
                                                        *w, srcPos,
                                                        cc.getItemSlot(
                                                            "sourceSlot"),
                                                        copied, errKey)) {
                                                  src.failure(errKey);
                                                  return 0;
                                                }
                                                const Pos dstPos =
                                                    cc.getCoords("pos")
                                                        .resolveBlockPos(src);
                                                return executeItemSetBlock(
                                                    src, w, dstPos,
                                                    cc.getItemSlot("slot"),
                                                    copied);
                                              }))))
                            .then(literal("entity").then(
                                argument("source",
                                         Node::ArgumentKind::EntitySingle)
                                    .then(argument("sourceSlot",
                                                   Node::ArgumentKind::ItemSlot)
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                CommandSyntaxError selErr;
                                                Entity *srcEnt =
                                                    cc.getSelector("source")
                                                        .findSingleEntity(
                                                            ctx, src, &selErr);
                                                if (!srcEnt) {
                                                  src.failure(
                                                      selErr.key.empty()
                                                          ? "argument.entity.notfound.entity"
                                                          : selErr.key);
                                                  return 0;
                                                }
                                                ItemStack copied;
                                                if (!readEntitySlotItem(
                                                        *srcEnt,
                                                        cc.getItemSlot(
                                                            "sourceSlot"),
                                                        copied)) {
                                                  src.failure(
                                                      "commands.item.source.no_such_slot");
                                                  return 0;
                                                }
                                                World *w =
                                                    resolveWorld(ctx, src);
                                                const Pos dstPos =
                                                    cc.getCoords("pos")
                                                        .resolveBlockPos(src);
                                                return executeItemSetBlock(
                                                    src, w, dstPos,
                                                    cc.getItemSlot("slot"),
                                                    copied);
                                              })))))));
  };

  auto buildEntityTarget = [createValidatedItemStack]() {
    return literal("entity").then(
        argument("targets", Node::ArgumentKind::Entities)
            .then(
                argument("slot", Node::ArgumentKind::ItemSlot)
                    .then(literal("with").then(
                        argument("item", Node::ArgumentKind::ItemStack)
                            .executes([createValidatedItemStack](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              ItemStack stack;
                              if (!createValidatedItemStack(
                                      src, cc.getItem("item"), 1, stack)) {
                                return 0;
                              }
                              return executeItemSetEntities(
                                  src,
                                  cc.getSelector("targets").findEntities(ctx,
                                                                         src),
                                  cc.getItemSlot("slot"), std::move(stack));
                            })
                            .then(argument("count",
                                           Node::ArgumentKind::Integer)
                                      .bounds(1.0, 99.0)
                                      .executes([createValidatedItemStack](
                                                    const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                                    -> int {
                                        ItemStack stack;
                                        if (!createValidatedItemStack(
                                                src, cc.getItem("item"),
                                                cc.getInt("count"), stack)) {
                                          return 0;
                                        }
                                        return executeItemSetEntities(
                                            src,
                                            cc.getSelector("targets")
                                                .findEntities(ctx, src),
                                            cc.getItemSlot("slot"),
                                            std::move(stack));
                                      }))))
                    .then(
                        literal("from")
                            .then(literal("block").then(
                                argument("source",
                                         Node::ArgumentKind::BlockPos)
                                    .then(argument("sourceSlot",
                                                   Node::ArgumentKind::ItemSlot)
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                World *w =
                                                    resolveWorld(ctx, src);
                                                if (!w)
                                                  return 0;
                                                const Pos srcPos =
                                                    cc.getCoords("source")
                                                        .resolveBlockPos(src);
                                                ItemStack copied;
                                                std::string errKey;
                                                if (!readBlockSlotItem(
                                                        *w, srcPos,
                                                        cc.getItemSlot(
                                                            "sourceSlot"),
                                                        copied, errKey)) {
                                                  src.failure(errKey);
                                                  return 0;
                                                }
                                                return executeItemSetEntities(
                                                    src,
                                                    cc.getSelector("targets")
                                                        .findEntities(ctx, src),
                                                    cc.getItemSlot("slot"),
                                                    copied);
                                              }))))
                            .then(literal("entity").then(
                                argument("source",
                                         Node::ArgumentKind::EntitySingle)
                                    .then(argument("sourceSlot",
                                                   Node::ArgumentKind::ItemSlot)
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                CommandSyntaxError selErr;
                                                Entity *srcEnt =
                                                    cc.getSelector("source")
                                                        .findSingleEntity(
                                                            ctx, src, &selErr);
                                                if (!srcEnt) {
                                                  src.failure(
                                                      selErr.key.empty()
                                                          ? "argument.entity.notfound.entity"
                                                          : selErr.key);
                                                  return 0;
                                                }
                                                ItemStack copied;
                                                if (!readEntitySlotItem(
                                                        *srcEnt,
                                                        cc.getItemSlot(
                                                            "sourceSlot"),
                                                        copied)) {
                                                  src.failure(
                                                      "commands.item.source.no_such_slot");
                                                  return 0;
                                                }
                                                return executeItemSetEntities(
                                                    src,
                                                    cc.getSelector("targets")
                                                        .findEntities(ctx, src),
                                                    cc.getItemSlot("slot"),
                                                    copied);
                                              })))))));
  };

  auto buildModifyBlockTarget = []() {
    return literal("block").then(
        argument("pos", Node::ArgumentKind::BlockPos)
            .then(argument("slot", Node::ArgumentKind::ItemSlot)
                      .then(argument("modifier", Node::ArgumentKind::StringGreedy)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  World *w = resolveWorld(ctx, src);
                                  if (!w) {
                                    src.failure("commands.item.target.not_a_container");
                                    return 0;
                                  }
                                  std::vector<LootFunctionNode> fns;
                                  std::string modErr;
                                  if (!resolveItemModifierFns(
                                          *w, cc.getString("modifier"), fns,
                                          modErr)) {
                                    src.failure(modErr,
                                                {cc.getString("modifier")});
                                    return 0;
                                  }
                                  const Pos pos =
                                      cc.getCoords("pos").resolveBlockPos(src);
                                  const ItemSlotInput slot =
                                      cc.getItemSlot("slot");
                                  ItemStack existing;
                                  std::string errKey;
                                  if (!readBlockSlotItem(*w, pos, slot, existing,
                                                         errKey)) {
                                    src.failure(errKey,
                                                {std::to_string(pos.x),
                                                 std::to_string(pos.y),
                                                 std::to_string(pos.z),
                                                 slot.canonical});
                                    return 0;
                                  }
                                  const ItemStack modified =
                                      applyItemModifierToStack(*w, src, fns,
                                                               std::move(existing));
                                  return executeItemSetBlock(src, w, pos, slot,
                                                             modified);
                                }))));
  };

  auto buildModifyEntityTarget = []() {
    return literal("entity").then(
        argument("targets", Node::ArgumentKind::Entities)
            .then(argument("slot", Node::ArgumentKind::ItemSlot)
                      .then(argument("modifier", Node::ArgumentKind::StringGreedy)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  World *w = resolveWorld(ctx, src);
                                  if (!w)
                                    return 0;
                                  std::vector<LootFunctionNode> fns;
                                  std::string modErr;
                                  if (!resolveItemModifierFns(
                                          *w, cc.getString("modifier"), fns,
                                          modErr)) {
                                    src.failure(modErr,
                                                {cc.getString("modifier")});
                                    return 0;
                                  }
                                  const auto targets =
                                      cc.getSelector("targets").findEntities(ctx,
                                                                             src);
                                  if (targets.empty()) {
                                    src.failure("argument.entity.notfound.entity");
                                    return 0;
                                  }
                                  const ItemSlotInput slot =
                                      cc.getItemSlot("slot");
                                  int updated = 0;
                                  for (Entity *e : targets) {
                                    if (!e)
                                      continue;
                                    ItemStack existing;
                                    if (!readEntitySlotItem(*e, slot, existing))
                                      continue;
                                    ItemStack modified =
                                        applyItemModifierToStack(
                                            *w, src, fns, std::move(existing));
                                    if (writeEntitySlotItem(*e, slot, modified))
                                      ++updated;
                                  }
                                  if (updated == 0) {
                                    src.failure("commands.item.target.no_changes",
                                                {slot.canonical});
                                    return 0;
                                  }
                                  src.success(
                                      updated == 1
                                          ? "commands.item.entity.set.success.single"
                                          : "commands.item.entity.set.success.multiple",
                                      {std::to_string(updated), slot.canonical},
                                      true);
                                  return updated;
                                }))));
  };

  dispatcher.registerCommand(
      literal("item")
          .requiresPermission(2)
          .then(literal("replace")
                    .then(buildBlockTarget())
                    .then(buildEntityTarget()))
          .then(literal("modify")
                    .then(buildModifyBlockTarget())
                    .then(buildModifyEntityTarget())));
}

// ---------------------------------------------------------------------------
// 2. /scoreboard
// ---------------------------------------------------------------------------

void registerScoreboardCommand(Dispatcher &dispatcher) {
  auto listObjectivesFn = [](const Context &ctx, Source &src,
                             const CommandContext &) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    const auto list = sb->listObjectives();
    if (list.empty()) {
      src.success("commands.scoreboard.objectives.list.empty", {}, false);
    } else {
      src.success("commands.scoreboard.objectives.list.success",
                  {std::to_string(list.size())}, false);
    }
    return static_cast<int>(list.size());
  };

  auto addObjectiveFn = [](const Context &ctx, Source &src,
                           const CommandContext &cc,
                           bool hasDisplay) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    const std::string &name = cc.getString("objective");
    const std::string &criteria = cc.getString("criteria");
    const std::string display =
        hasDisplay ? componentToPlainText(cc.getNbt("displayName")) : name;
    std::string errKey;
    Objective *obj = sb->addObjective(
        name, criteria, display, defaultRenderTypeForCriteria(criteria), false,
        {}, &errKey);
    if (!obj) {
      src.failure(errKey.empty() ? "commands.scoreboard.objectives.add.duplicate"
                                 : errKey);
      return 0;
    }
    src.success("commands.scoreboard.objectives.add.success",
                {std::string(obj->effectiveDisplayName())}, true);
    return static_cast<int>(sb->listObjectives().size());
  };

  auto objectivesModify =
      literal("modify").then(
          argument("objective", Node::ArgumentKind::Objective)
              .then(literal("displayname").then(
                  argument("displayName", Node::ArgumentKind::Component)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->displayName =
                            componentToPlainText(cc.getNbt("displayName"));
                        src.success(
                            "commands.scoreboard.objectives.modify.displayname",
                            {obj->name, obj->displayName}, true);
                        return 0;
                      })))
              .then(
                  literal("rendertype")
                      .then(literal("hearts").executes([](const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->renderType = ScoreRenderType::Hearts;
                        src.success(
                            "commands.scoreboard.objectives.modify.rendertype",
                            {}, true);
                        return 0;
                      }))
                      .then(literal("integer").executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->renderType = ScoreRenderType::Integer;
                        src.success(
                            "commands.scoreboard.objectives.modify.rendertype",
                            {}, true);
                        return 0;
                      })))
              .then(literal("displayautoupdate").then(
                  argument("value", Node::ArgumentKind::Bool)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->displayAutoUpdate = cc.getBool("value");
                        src.success(
                            "commands.scoreboard.objectives.modify.displayAutoUpdate",
                            {}, true);
                        return 0;
                      })))
              .then(
                  literal("numberformat")
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->numberFormat = {};
                        return 0;
                      })
                      .then(literal("blank").executes([](const Context &ctx,
                                                         Source &src,
                                                         const CommandContext
                                                             &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        Objective *obj =
                            sb ? sb->getObjective(cc.getString("objective"))
                               : nullptr;
                        if (!obj) {
                          src.failure("arguments.objective.notFound",
                                      {cc.getString("objective")});
                          return 0;
                        }
                        obj->numberFormat = {ScoreNumberFormat::Kind::Blank,
                                             {}};
                        return 0;
                      }))
                      .then(literal("fixed").then(
                          argument("component", Node::ArgumentKind::Component)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                obj->numberFormat = {
                                    ScoreNumberFormat::Kind::Fixed,
                                    cc.getNbt("component")};
                                return 0;
                              })))
                      .then(literal("styled").then(
                          argument("style", Node::ArgumentKind::Style)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                obj->numberFormat = {
                                    ScoreNumberFormat::Kind::Styled,
                                    cc.getNbt("style")};
                                return 0;
                              })))));

  auto objectivesNode =
      literal("objectives")
          .then(literal("list").executes(listObjectivesFn))
          .then(
              literal("add").then(
                  argument("objective", Node::ArgumentKind::Objective)
                      .then(
                          argument("criteria",
                                   Node::ArgumentKind::ObjectiveCriteria)
                              .executes([addObjectiveFn](
                                            const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                                return addObjectiveFn(ctx, src, cc, false);
                              })
                              .then(argument("displayName",
                                             Node::ArgumentKind::Component)
                                        .executes(
                                            [addObjectiveFn](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                                -> int {
                                              return addObjectiveFn(ctx, src,
                                                                    cc, true);
                                            })))))
          .then(literal("remove").then(
              argument("objective", Node::ArgumentKind::Objective)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    const std::string &name = cc.getString("objective");
                    const Objective *obj = sb ? sb->getObjective(name) : nullptr;
                    if (!obj) {
                      src.failure("arguments.objective.notFound", {name});
                      return 0;
                    }
                    const std::string display(obj->effectiveDisplayName());
                    sb->removeObjective(name);
                    src.success("commands.scoreboard.objectives.remove.success",
                                {display}, true);
                    return static_cast<int>(sb->listObjectives().size());
                  })))
          .then(
              literal("setdisplay")
                  .then(
                      argument("slot", Node::ArgumentKind::ScoreboardSlot)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            Scoreboard *sb = resolveScoreboard(ctx, src);
                            const auto slot =
                                parseDisplaySlot(cc.getString("slot"));
                            if (!sb || !slot)
                              return 0;
                            if (sb->getDisplayObjective(*slot) == nullptr) {
                              src.failure(
                                  "commands.scoreboard.objectives.display.alreadyEmpty");
                              return 0;
                            }
                            sb->setDisplayObjective(*slot, "");
                            src.success(
                                "commands.scoreboard.objectives.display.cleared",
                                {std::string(displaySlotName(*slot))}, true);
                            return 0;
                          })
                          .then(argument("objective",
                                         Node::ArgumentKind::Objective)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      Scoreboard *sb =
                                          resolveScoreboard(ctx, src);
                                      const auto slot = parseDisplaySlot(
                                          cc.getString("slot"));
                                      if (!sb || !slot)
                                        return 0;
                                      const Objective *obj = sb->getObjective(
                                          cc.getString("objective"));
                                      if (!obj) {
                                        src.failure(
                                            "arguments.objective.notFound",
                                            {cc.getString("objective")});
                                        return 0;
                                      }
                                      if (sb->getDisplayObjective(*slot) ==
                                          obj) {
                                        src.failure(
                                            "commands.scoreboard.objectives.display.alreadySet");
                                        return 0;
                                      }
                                      sb->setDisplayObjective(*slot, obj->name);
                                      src.success(
                                          "commands.scoreboard.objectives.display.set",
                                          {std::string(displaySlotName(*slot)),
                                           std::string(
                                               obj->effectiveDisplayName())},
                                          true);
                                      return 0;
                                    }))))
          .then(std::move(objectivesModify));

  auto playersDisplayNode =
      literal("display")
          .then(
              literal("name").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj) {
                                  src.failure("arguments.objective.notFound",
                                              {cc.getString("objective")});
                                  return 0;
                                }
                                const auto holders =
                                    cc.getScoreHolder("targets").resolve(ctx,
                                                                         src);
                                for (const std::string &h : holders) {
                                  if (Score *s = sb->getOrCreatePlayerScore(
                                          h, obj->name)) {
                                    s->display.reset();
                                  }
                                }
                                return static_cast<int>(holders.size());
                              })
                              .then(argument("name",
                                             Node::ArgumentKind::Component)
                                        .executes(
                                            [](const Context &ctx, Source &src,
                                               const CommandContext &cc)
                                                -> int {
                                              Scoreboard *sb =
                                                  resolveScoreboard(ctx, src);
                                              Objective *obj =
                                                  sb ? sb->getObjective(
                                                           cc.getString(
                                                               "objective"))
                                                     : nullptr;
                                              if (!obj) {
                                                src.failure(
                                                    "arguments.objective.notFound",
                                                    {cc.getString(
                                                        "objective")});
                                                return 0;
                                              }
                                              const auto holders =
                                                  cc.getScoreHolder("targets")
                                                      .resolve(ctx, src);
                                              const std::string text =
                                                  componentToPlainText(
                                                      cc.getNbt("name"));
                                              for (const std::string &h :
                                                   holders) {
                                                if (Score *s =
                                                        sb->getOrCreatePlayerScore(
                                                            h, obj->name)) {
                                                  s->display = text;
                                                }
                                              }
                                              return static_cast<int>(
                                                  holders.size());
                                            })))))
          .then(
              literal("numberformat").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                Scoreboard *sb = resolveScoreboard(ctx, src);
                                Objective *obj =
                                    sb ? sb->getObjective(
                                             cc.getString("objective"))
                                       : nullptr;
                                if (!obj)
                                  return 0;
                                const auto holders =
                                    cc.getScoreHolder("targets").resolve(ctx,
                                                                         src);
                                for (const std::string &h : holders) {
                                  if (Score *s = sb->getOrCreatePlayerScore(
                                          h, obj->name)) {
                                    s->numberFormat = {};
                                  }
                                }
                                return static_cast<int>(holders.size());
                              })
                              .then(literal("blank").executes(
                                  [](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                                    Scoreboard *sb =
                                        resolveScoreboard(ctx, src);
                                    Objective *obj =
                                        sb ? sb->getObjective(
                                                 cc.getString("objective"))
                                           : nullptr;
                                    if (!obj)
                                      return 0;
                                    const auto holders =
                                        cc.getScoreHolder("targets").resolve(
                                            ctx, src);
                                    for (const std::string &h : holders) {
                                      if (Score *s = sb->getOrCreatePlayerScore(
                                              h, obj->name)) {
                                        s->numberFormat = {
                                            ScoreNumberFormat::Kind::Blank, {}};
                                      }
                                    }
                                    return static_cast<int>(holders.size());
                                  }))
                              .then(literal("fixed").then(
                                  argument("component",
                                           Node::ArgumentKind::Component)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                                    -> int {
                                        Scoreboard *sb =
                                            resolveScoreboard(ctx, src);
                                        Objective *obj =
                                            sb ? sb->getObjective(
                                                     cc.getString("objective"))
                                               : nullptr;
                                        if (!obj)
                                          return 0;
                                        const auto holders =
                                            cc.getScoreHolder("targets")
                                                .resolve(ctx, src);
                                        const nbt::Tag &comp =
                                            cc.getNbt("component");
                                        for (const std::string &h : holders) {
                                          if (Score *s =
                                                  sb->getOrCreatePlayerScore(
                                                      h, obj->name)) {
                                            s->numberFormat = {
                                                ScoreNumberFormat::Kind::Fixed,
                                                comp};
                                          }
                                        }
                                        return static_cast<int>(holders.size());
                                      })))
                              .then(literal("styled").then(
                                  argument("style", Node::ArgumentKind::Style)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                                    -> int {
                                        Scoreboard *sb =
                                            resolveScoreboard(ctx, src);
                                        Objective *obj =
                                            sb ? sb->getObjective(
                                                     cc.getString("objective"))
                                               : nullptr;
                                        if (!obj)
                                          return 0;
                                        const auto holders =
                                            cc.getScoreHolder("targets")
                                                .resolve(ctx, src);
                                        const nbt::Tag &st = cc.getNbt("style");
                                        for (const std::string &h : holders) {
                                          if (Score *s =
                                                  sb->getOrCreatePlayerScore(
                                                      h, obj->name)) {
                                            s->numberFormat = {
                                                ScoreNumberFormat::Kind::Styled,
                                                st};
                                          }
                                        }
                                        return static_cast<int>(holders.size());
                                      }))))));

  auto playersNode =
      literal("players")
          .then(
              literal("list")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto tracked = sb->getTrackedPlayers();
                    if (tracked.empty()) {
                      src.success("commands.scoreboard.players.list.empty", {},
                                  false);
                    } else {
                      src.success("commands.scoreboard.players.list.success",
                                  {std::to_string(tracked.size())}, false);
                    }
                    return static_cast<int>(tracked.size());
                  })
                  .then(argument("target",
                                 Node::ArgumentKind::ScoreHolderSingle)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              Scoreboard *sb = resolveScoreboard(ctx, src);
                              if (!sb)
                                return 0;
                              const auto names =
                                  cc.getScoreHolder("target").resolve(ctx, src);
                              if (names.size() != 1) {
                                src.failure(
                                    "argument.entity.notfound.entity");
                                return 0;
                              }
                              const auto scores =
                                  sb->listPlayerScores(names.front());
                              if (scores.empty()) {
                                src.success(
                                    "commands.scoreboard.players.list.entity.empty",
                                    {names.front()}, false);
                              } else {
                                src.success(
                                    "commands.scoreboard.players.list.entity.success",
                                    {std::to_string(scores.size()),
                                     names.front()},
                                    false);
                              }
                              return static_cast<int>(scores.size());
                            })))
          .then(
              literal("get").then(
                  argument("target", Node::ArgumentKind::ScoreHolderSingle)
                      .then(argument("objective",
                                     Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  const Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("target").resolve(ctx,
                                                                          src);
                                  if (names.size() != 1) {
                                    src.failure(
                                        "argument.entity.notfound.entity");
                                    return 0;
                                  }
                                  const Score *sc = sb->getPlayerScoreInfo(
                                      names.front(), obj->name);
                                  if (!sc) {
                                    src.failure(
                                        "commands.scoreboard.players.get.null",
                                        {obj->name, names.front()});
                                    return 0;
                                  }
                                  src.success(
                                      "commands.scoreboard.players.get.success",
                                      {names.front(),
                                       std::to_string(sc->value), obj->name},
                                      false);
                                  return sc->value;
                                }))))
          .then(
              literal("set").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int val = cc.getInt("score");
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = val;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.set.success.single"
                                                  : "commands.scoreboard.players.set.success.multiple",
                                              {std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(val)},
                                              true);
                                          return val *
                                                 static_cast<int>(names.size());
                                        })))))
          .then(
              literal("add").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .min(0.0)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int delta = cc.getInt("score");
                                          int sum = 0;
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = wrapInt32Add(
                                                  sc->value, delta);
                                              sum += sc->value;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.add.success.single"
                                                  : "commands.scoreboard.players.add.success.multiple",
                                              {std::to_string(delta),
                                               std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(sum)},
                                              true);
                                          return sum;
                                        })))))
          .then(
              literal("remove").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("objective", Node::ArgumentKind::Objective)
                              .then(argument("score",
                                             Node::ArgumentKind::Integer)
                                        .min(0.0)
                                        .executes([](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                                      -> int {
                                          Scoreboard *sb =
                                              resolveScoreboard(ctx, src);
                                          if (!sb)
                                            return 0;
                                          Objective *obj = sb->getObjective(
                                              cc.getString("objective"));
                                          if (!obj) {
                                            src.failure(
                                                "arguments.objective.notFound",
                                                {cc.getString("objective")});
                                            return 0;
                                          }
                                          if (obj->readOnly ||
                                              isReadOnlyObjectiveCriteria(
                                                  obj->criteria)) {
                                            src.failure(
                                                "arguments.objective.readonly",
                                                {obj->name});
                                            return 0;
                                          }
                                          const auto names =
                                              cc.getScoreHolder("targets")
                                                  .resolve(ctx, src);
                                          if (names.empty()) {
                                            src.failure(
                                                "argument.scoreHolder.empty");
                                            return 0;
                                          }
                                          const int delta = cc.getInt("score");
                                          int sum = 0;
                                          for (const std::string &h : names) {
                                            if (Score *sc =
                                                    sb->getOrCreatePlayerScore(
                                                        h, obj->name)) {
                                              sc->value = wrapInt32Sub(
                                                  sc->value, delta);
                                              sum += sc->value;
                                            }
                                          }
                                          src.success(
                                              names.size() == 1
                                                  ? "commands.scoreboard.players.remove.success.single"
                                                  : "commands.scoreboard.players.remove.success.multiple",
                                              {std::to_string(delta),
                                               std::string(
                                                   obj->effectiveDisplayName()),
                                               names.size() == 1
                                                   ? names.front()
                                                   : std::to_string(
                                                         names.size()),
                                               std::to_string(sum)},
                                              true);
                                          return sum;
                                        })))))
          .then(
              literal("reset").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cc) -> int {
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        if (!sb)
                          return 0;
                        const auto names =
                            cc.getScoreHolder("targets").resolve(ctx, src);
                        for (const std::string &h : names)
                          sb->resetAllPlayerScores(h);
                        src.success(
                            names.size() == 1
                                ? "commands.scoreboard.players.reset.all.single"
                                : "commands.scoreboard.players.reset.all.multiple",
                            {names.size() == 1
                                 ? names.front()
                                 : std::to_string(names.size())},
                            true);
                        return static_cast<int>(names.size());
                      })
                      .then(argument("objective", Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  const Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("targets").resolve(ctx,
                                                                           src);
                                  for (const std::string &h : names)
                                    sb->resetSinglePlayerScore(h, obj->name);
                                  src.success(
                                      names.size() == 1
                                          ? "commands.scoreboard.players.reset.specific.single"
                                          : "commands.scoreboard.players.reset.specific.multiple",
                                      {std::string(obj->effectiveDisplayName()),
                                       names.size() == 1
                                           ? names.front()
                                           : std::to_string(names.size())},
                                      true);
                                  return static_cast<int>(names.size());
                                }))))
          .then(
              literal("enable").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(argument("objective",
                                     Node::ArgumentKind::Objective)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  if (!sb)
                                    return 0;
                                  Objective *obj = sb->getObjective(
                                      cc.getString("objective"));
                                  if (!obj) {
                                    src.failure("arguments.objective.notFound",
                                                {cc.getString("objective")});
                                    return 0;
                                  }
                                  if (obj->criteria != "trigger") {
                                    src.failure(
                                        "commands.scoreboard.players.enable.invalid");
                                    return 0;
                                  }
                                  const auto names =
                                      cc.getScoreHolder("targets").resolve(ctx,
                                                                           src);
                                  int enabled = 0;
                                  for (const std::string &h : names) {
                                    if (Score *sc = sb->getOrCreatePlayerScore(
                                            h, obj->name)) {
                                      if (sc->locked) {
                                        sc->locked = false;
                                        ++enabled;
                                      }
                                    }
                                  }
                                  if (enabled == 0) {
                                    src.failure(
                                        "commands.scoreboard.players.enable.failed");
                                    return 0;
                                  }
                                  src.success(
                                      names.size() == 1
                                          ? "commands.scoreboard.players.enable.success.single"
                                          : "commands.scoreboard.players.enable.success.multiple",
                                      {std::string(obj->effectiveDisplayName()),
                                       names.size() == 1
                                           ? names.front()
                                           : std::to_string(names.size())},
                                      true);
                                  return enabled;
                                }))))
          .then(
              literal("operation").then(
                  argument("targets", Node::ArgumentKind::ScoreHolderMultiple)
                      .then(
                          argument("targetObjective",
                                   Node::ArgumentKind::Objective)
                              .then(
                                  argument("operation",
                                           Node::ArgumentKind::Operation)
                                      .then(
                                          argument("source",
                                                   Node::ArgumentKind::
                                                       ScoreHolderMultiple)
                                              .then(argument(
                                                        "sourceObjective",
                                                        Node::ArgumentKind::
                                                            Objective)
                                                        .executes([](const Context
                                                                         &ctx,
                                                                     Source
                                                                         &src,
                                                                     const CommandContext
                                                                         &cc)
                                                                      -> int {
                                                          Scoreboard *sb =
                                                              resolveScoreboard(
                                                                  ctx, src);
                                                          if (!sb)
                                                            return 0;
                                                          Objective *tObj =
                                                              sb->getObjective(
                                                                  cc.getString(
                                                                      "targetObjective"));
                                                          Objective *sObj =
                                                              sb->getObjective(
                                                                  cc.getString(
                                                                      "sourceObjective"));
                                                          if (!tObj || !sObj) {
                                                            src.failure(
                                                                "arguments.objective.notFound");
                                                            return 0;
                                                          }
                                                          const ScoreOperation op =
                                                              cc.getOperation(
                                                                  "operation");
                                                          if (tObj->readOnly ||
                                                              isReadOnlyObjectiveCriteria(
                                                                  tObj->criteria)) {
                                                            src.failure(
                                                                "arguments.objective.readonly",
                                                                {tObj->name});
                                                            return 0;
                                                          }
                                                          if (op == ScoreOperation::Swap &&
                                                              (sObj->readOnly ||
                                                               isReadOnlyObjectiveCriteria(
                                                                   sObj->criteria))) {
                                                            src.failure(
                                                                "arguments.objective.readonly",
                                                                {sObj->name});
                                                            return 0;
                                                          }
                                                          const auto tNames =
                                                              cc.getScoreHolder(
                                                                    "targets")
                                                                  .resolve(ctx,
                                                                           src);
                                                          const auto sNames =
                                                              cc.getScoreHolder(
                                                                    "source")
                                                                  .resolve(ctx,
                                                                           src);
                                                          if (tNames.empty() ||
                                                              sNames.empty()) {
                                                            src.failure(
                                                                "argument.scoreHolder.empty");
                                                            return 0;
                                                          }
                                                          int sum = 0;
                                                          for (const std::string
                                                                   &th :
                                                               tNames) {
                                                            Score *ts =
                                                                sb->getOrCreatePlayerScore(
                                                                    th,
                                                                    tObj->name);
                                                            if (!ts)
                                                              continue;
                                                            for (const std::string
                                                                     &sh :
                                                                 sNames) {
                                                              Score *ss =
                                                                  sb->getOrCreatePlayerScore(
                                                                      sh,
                                                                      sObj->name);
                                                              if (!ss)
                                                                continue;
                                                              switch (op) {
                                                              case ScoreOperation::
                                                                  Assign:
                                                                ts->value =
                                                                    ss->value;
                                                                break;
                                                              case ScoreOperation::
                                                                  Add:
                                                                ts->value =
                                                                    wrapInt32Add(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Subtract:
                                                                ts->value =
                                                                    wrapInt32Sub(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Multiply:
                                                                ts->value =
                                                                    wrapInt32Mul(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Divide:
                                                                if (ss->value ==
                                                                    0) {
                                                                  src.failure(
                                                                      "arguments.operation.div0");
                                                                  return 0;
                                                                }
                                                                ts->value =
                                                                    floorDivInt(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Modulo:
                                                                if (ss->value ==
                                                                    0) {
                                                                  src.failure(
                                                                      "arguments.operation.div0");
                                                                  return 0;
                                                                }
                                                                ts->value =
                                                                    floorModInt(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Min:
                                                                ts->value =
                                                                    std::min(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Max:
                                                                ts->value =
                                                                    std::max(
                                                                        ts->value,
                                                                        ss->value);
                                                                break;
                                                              case ScoreOperation::
                                                                  Swap:
                                                                std::swap(
                                                                    ts->value,
                                                                    ss->value);
                                                                break;
                                                              }
                                                            }
                                                            sum += ts->value;
                                                          }
                                                          src.success(
                                                              tNames.size() == 1
                                                                  ? "commands.scoreboard.players.operation.success.single"
                                                                  : "commands.scoreboard.players.operation.success.multiple",
                                                              {std::string(
                                                                   tObj->effectiveDisplayName()),
                                                               tNames.size() == 1
                                                                   ? tNames
                                                                         .front()
                                                                   : std::to_string(
                                                                         tNames
                                                                             .size()),
                                                               std::to_string(
                                                                   sum)},
                                                              true);
                                                          return sum;
                                                        })))))))
          .then(std::move(playersDisplayNode));

  dispatcher.registerCommand(literal("scoreboard")
                                 .requiresPermission(2)
                                 .then(std::move(objectivesNode))
                                 .then(std::move(playersNode)));
}

// ---------------------------------------------------------------------------
// 3. /team
// ---------------------------------------------------------------------------

void registerTeamCommand(Dispatcher &dispatcher) {
  auto resolveTeam = [](const Context &ctx, Source &src,
                        std::string_view name) -> PlayerTeam * {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    PlayerTeam *team = sb ? sb->getPlayerTeam(name) : nullptr;
    if (!team)
      src.failure("team.notFound", {std::string(name)});
    return team;
  };

  auto addTeamFn = [](const Context &ctx, Source &src, const CommandContext &cc,
                      bool hasDisplay) -> int {
    Scoreboard *sb = resolveScoreboard(ctx, src);
    if (!sb)
      return 0;
    std::string errKey;
    PlayerTeam *team = sb->addPlayerTeam(cc.getString("team"), &errKey);
    if (!team) {
      src.failure(errKey.empty() ? "commands.team.add.duplicate" : errKey);
      return 0;
    }
    if (hasDisplay)
      team->displayName = componentToPlainText(cc.getNbt("displayName"));
    src.success("commands.team.add.success",
                {std::string(team->effectiveDisplayName())}, true);
    return static_cast<int>(sb->listPlayerTeams().size());
  };

  auto modifyNode =
      literal("modify").then(
          argument("team", Node::ArgumentKind::Team)
              .then(literal("displayName").then(
                  argument("displayName", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->displayName =
                            componentToPlainText(cc.getNbt("displayName"));
                        src.success("commands.team.option.name.success",
                                    {t->name, t->displayName}, true);
                        return 0;
                      })))
              .then(literal("color").then(
                  argument("value", Node::ArgumentKind::Color)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->color = cc.getString("value");
                        src.success("commands.team.option.color.success",
                                    {t->name, t->color}, true);
                        return 0;
                      })))
              .then(literal("friendlyFire").then(
                  argument("allowed", Node::ArgumentKind::Bool)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->allowFriendlyFire = cc.getBool("allowed");
                        src.success(
                            t->allowFriendlyFire
                                ? "commands.team.option.friendlyfire.enabled"
                                : "commands.team.option.friendlyfire.disabled",
                            {t->name}, true);
                        return 0;
                      })))
              .then(literal("seeFriendlyInvisibles").then(
                  argument("allowed", Node::ArgumentKind::Bool)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->canSeeFriendlyInvisibles = cc.getBool("allowed");
                        src.success(
                            t->canSeeFriendlyInvisibles
                                ? "commands.team.option.seeFriendlyInvisibles.enabled"
                                : "commands.team.option.seeFriendlyInvisibles.disabled",
                            {t->name}, true);
                        return 0;
                      })))
              .then(
                  literal("nametagVisibility")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->nameTagVisibility = TeamVisibility::Never;
                        return 0;
                      }))
                      .then(literal("hideForOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->nameTagVisibility =
                                      TeamVisibility::HideForOtherTeams;
                                  return 0;
                                }))
                      .then(literal("hideForOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->nameTagVisibility =
                                      TeamVisibility::HideForOwnTeam;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->nameTagVisibility = TeamVisibility::Always;
                        return 0;
                      })))
              .then(
                  literal("deathMessageVisibility")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->deathMessageVisibility = TeamVisibility::Never;
                        return 0;
                      }))
                      .then(literal("hideForOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->deathMessageVisibility =
                                      TeamVisibility::HideForOtherTeams;
                                  return 0;
                                }))
                      .then(literal("hideForOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->deathMessageVisibility =
                                      TeamVisibility::HideForOwnTeam;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->deathMessageVisibility = TeamVisibility::Always;
                        return 0;
                      })))
              .then(
                  literal("collisionRule")
                      .then(literal("never").executes([resolveTeam](
                                                          const Context &ctx,
                                                          Source &src,
                                                          const CommandContext
                                                              &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->collisionRule = TeamCollisionRule::Never;
                        return 0;
                      }))
                      .then(literal("pushOwnTeam")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->collisionRule =
                                      TeamCollisionRule::PushOwnTeam;
                                  return 0;
                                }))
                      .then(literal("pushOtherTeams")
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  t->collisionRule =
                                      TeamCollisionRule::PushOtherTeams;
                                  return 0;
                                }))
                      .then(literal("always").executes([resolveTeam](
                                                           const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->collisionRule = TeamCollisionRule::Always;
                        return 0;
                      })))
              .then(literal("prefix").then(
                  argument("prefix", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->prefix = componentToPlainText(cc.getNbt("prefix"));
                        src.success("commands.team.option.prefix.success",
                                    {t->prefix}, true);
                        return 0;
                      })))
              .then(literal("suffix").then(
                  argument("suffix", Node::ArgumentKind::Component)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        t->suffix = componentToPlainText(cc.getNbt("suffix"));
                        src.success("commands.team.option.suffix.success",
                                    {t->suffix}, true);
                        return 0;
                      }))));

  dispatcher.registerCommand(
      literal("team")
          .requiresPermission(2)
          .then(
              literal("list")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto teams = sb->listPlayerTeams();
                    src.success(teams.empty()
                                    ? "commands.team.list.teams.empty"
                                    : "commands.team.list.teams.success",
                                {std::to_string(teams.size())}, false);
                    return static_cast<int>(teams.size());
                  })
                  .then(argument("team", Node::ArgumentKind::Team)
                            .executes([resolveTeam](const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                          -> int {
                              PlayerTeam *t =
                                  resolveTeam(ctx, src, cc.getString("team"));
                              if (!t)
                                return 0;
                              src.success(
                                  t->players.empty()
                                      ? "commands.team.list.members.empty"
                                      : "commands.team.list.members.success",
                                  {std::string(t->effectiveDisplayName()),
                                   std::to_string(t->players.size())},
                                  false);
                              return static_cast<int>(t->players.size());
                            })))
          .then(
              literal("add").then(
                  argument("team", Node::ArgumentKind::Team)
                      .executes([addTeamFn](const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                        return addTeamFn(ctx, src, cc, false);
                      })
                      .then(argument("displayName",
                                     Node::ArgumentKind::Component)
                                .executes([addTeamFn](const Context &ctx,
                                                      Source &src,
                                                      const CommandContext &cc)
                                              -> int {
                                  return addTeamFn(ctx, src, cc, true);
                                }))))
          .then(literal("remove").then(
              argument("team", Node::ArgumentKind::Team)
                  .executes([resolveTeam](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    PlayerTeam *t = resolveTeam(ctx, src, cc.getString("team"));
                    if (!t)
                      return 0;
                    const std::string display(t->effectiveDisplayName());
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    sb->removePlayerTeam(t->name);
                    src.success("commands.team.remove.success", {display},
                                true);
                    return static_cast<int>(sb->listPlayerTeams().size());
                  })))
          .then(literal("empty").then(
              argument("team", Node::ArgumentKind::Team)
                  .executes([resolveTeam](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    PlayerTeam *t = resolveTeam(ctx, src, cc.getString("team"));
                    if (!t)
                      return 0;
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    const int cleared = sb->emptyTeam(t->name);
                    if (cleared == 0) {
                      src.failure("commands.team.empty.unchanged");
                      return 0;
                    }
                    src.success("commands.team.empty.success",
                                {std::to_string(cleared),
                                 std::string(t->effectiveDisplayName())},
                                true);
                    return cleared;
                  })))
          .then(
              literal("join").then(
                  argument("team", Node::ArgumentKind::Team)
                      .executes([resolveTeam](const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                        PlayerTeam *t =
                            resolveTeam(ctx, src, cc.getString("team"));
                        if (!t)
                          return 0;
                        if (!src.entity) {
                          src.failure("permissions.requires.entity");
                          return 0;
                        }
                        Scoreboard *sb = resolveScoreboard(ctx, src);
                        const std::string member =
                            entityScoreboardName(*src.entity);
                        sb->addPlayerToTeam(member, t->name);
                        src.success("commands.team.join.success.single",
                                    {member,
                                     std::string(t->effectiveDisplayName())},
                                    true);
                        return 1;
                      })
                      .then(argument("members",
                                     Node::ArgumentKind::ScoreHolderMultiple)
                                .executes([resolveTeam](
                                              const Context &ctx, Source &src,
                                              const CommandContext &cc) -> int {
                                  PlayerTeam *t = resolveTeam(
                                      ctx, src, cc.getString("team"));
                                  if (!t)
                                    return 0;
                                  Scoreboard *sb = resolveScoreboard(ctx, src);
                                  const auto members =
                                      cc.getScoreHolder("members").resolve(
                                          ctx, src);
                                  for (const std::string &m : members)
                                    sb->addPlayerToTeam(m, t->name);
                                  src.success(
                                      members.size() == 1
                                          ? "commands.team.join.success.single"
                                          : "commands.team.join.success.multiple",
                                      {members.size() == 1
                                           ? members.front()
                                           : std::to_string(members.size()),
                                       std::string(t->effectiveDisplayName())},
                                      true);
                                  return static_cast<int>(members.size());
                                }))))
          .then(literal("leave").then(
              argument("members", Node::ArgumentKind::ScoreHolderMultiple)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    Scoreboard *sb = resolveScoreboard(ctx, src);
                    if (!sb)
                      return 0;
                    const auto members =
                        cc.getScoreHolder("members").resolve(ctx, src);
                    if (members.empty()) {
                      src.failure("argument.scoreHolder.empty");
                      return 0;
                    }
                    for (const std::string &m : members) {
                      (void)sb->removePlayerFromTeam(m);
                    }
                    src.success(
                        members.size() == 1
                            ? "commands.team.leave.success.single"
                            : "commands.team.leave.success.multiple",
                        {members.size() == 1
                             ? members.front()
                             : std::to_string(members.size())},
                        true);
                    // Matches TeamCommand.leaveTeam (TeamCommand.java:197-211):
                    // returns members.size(), even if some weren't in a team.
                    return static_cast<int>(members.size());
                  })))
          .then(std::move(modifyNode)));
}

// ---------------------------------------------------------------------------
// 4. /data
// ---------------------------------------------------------------------------

void registerDataCommand(Dispatcher &dispatcher) {
  auto makeGetBranch = [](DataTargetKind kind, std::string_view argName) {
    return argument(std::string(argName),
                    kind == DataTargetKind::Block
                        ? Node::ArgumentKind::BlockPos
                        : (kind == DataTargetKind::EntityTarget
                               ? Node::ArgumentKind::EntitySingle
                               : Node::ArgumentKind::Identifier))
        .executes([kind, argName = std::string(argName)](
                      const Context &ctx, Source &src,
                      const CommandContext &cc) -> int {
          std::string errKey;
          auto acc = resolveDataAccessor(ctx, src, cc, kind, argName, errKey);
          if (!acc) {
            src.failure(errKey);
            return 0;
          }
          return executeDataGet(src, *acc, nullptr, std::nullopt);
        })
        .then(argument("path", Node::ArgumentKind::NbtPath)
                  .executes([kind, argName = std::string(argName)](
                                const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    std::string errKey;
                    auto acc = resolveDataAccessor(ctx, src, cc, kind, argName,
                                                   errKey);
                    if (!acc) {
                      src.failure(errKey);
                      return 0;
                    }
                    return executeDataGet(src, *acc, &cc.getNbtPath("path"),
                                          std::nullopt);
                  })
                  .then(argument("scale", Node::ArgumentKind::Double)
                            .executes([kind, argName = std::string(argName)](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              std::string errKey;
                              auto acc = resolveDataAccessor(
                                  ctx, src, cc, kind, argName, errKey);
                              if (!acc) {
                                src.failure(errKey);
                                return 0;
                              }
                              return executeDataGet(src, *acc,
                                                    &cc.getNbtPath("path"),
                                                    cc.getDouble("scale"));
                            })));
  };

  auto makeMergeBranch = [](DataTargetKind kind, std::string_view argName) {
    return argument(std::string(argName),
                    kind == DataTargetKind::Block
                        ? Node::ArgumentKind::BlockPos
                        : (kind == DataTargetKind::EntityTarget
                               ? Node::ArgumentKind::EntitySingle
                               : Node::ArgumentKind::Identifier))
        .then(argument("nbt", Node::ArgumentKind::NbtCompoundTag)
                  .executes([kind, argName = std::string(argName)](
                                const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    std::string errKey;
                    auto acc = resolveDataAccessor(ctx, src, cc, kind, argName,
                                                   errKey);
                    if (!acc) {
                      src.failure(errKey);
                      return 0;
                    }
                    return executeDataMerge(src, *acc, cc.getNbt("nbt"));
                  }));
  };

  auto makeRemoveBranch = [](DataTargetKind kind, std::string_view argName) {
    return argument(std::string(argName),
                    kind == DataTargetKind::Block
                        ? Node::ArgumentKind::BlockPos
                        : (kind == DataTargetKind::EntityTarget
                               ? Node::ArgumentKind::EntitySingle
                               : Node::ArgumentKind::Identifier))
        .then(argument("path", Node::ArgumentKind::NbtPath)
                  .executes([kind, argName = std::string(argName)](
                                const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    std::string errKey;
                    auto acc = resolveDataAccessor(ctx, src, cc, kind, argName,
                                                   errKey);
                    if (!acc) {
                      src.failure(errKey);
                      return 0;
                    }
                    return executeDataRemove(src, *acc, cc.getNbtPath("path"));
                  }));
  };

  auto makeModifyBranch = [](DataTargetKind kind, std::string_view argName) {
    return argument(std::string(argName),
                    kind == DataTargetKind::Block
                        ? Node::ArgumentKind::BlockPos
                        : (kind == DataTargetKind::EntityTarget
                               ? Node::ArgumentKind::EntitySingle
                               : Node::ArgumentKind::Identifier))
        .then(argument("targetPath", Node::ArgumentKind::NbtPath)
                  .then(buildDataModifySourceBranch(
                      kind, argName, DataModifyOp::Set, false))
                  .then(buildDataModifySourceBranch(
                      kind, argName, DataModifyOp::Merge, false))
                  .then(buildDataModifySourceBranch(
                      kind, argName, DataModifyOp::Prepend, false))
                  .then(buildDataModifySourceBranch(
                      kind, argName, DataModifyOp::Append, false))
                  .then(buildDataModifySourceBranch(
                      kind, argName, DataModifyOp::Insert, true)));
  };

  dispatcher.registerCommand(
      literal("data")
          .requiresPermission(2)
          .then(literal("get")
                    .then(literal("block").then(
                        makeGetBranch(DataTargetKind::Block, "targetPos")))
                    .then(literal("entity").then(
                        makeGetBranch(DataTargetKind::EntityTarget, "target")))
                    .then(literal("storage").then(
                        makeGetBranch(DataTargetKind::Storage, "target"))))
          .then(literal("merge")
                    .then(literal("block").then(
                        makeMergeBranch(DataTargetKind::Block, "targetPos")))
                    .then(literal("entity").then(makeMergeBranch(
                        DataTargetKind::EntityTarget, "target")))
                    .then(literal("storage").then(
                        makeMergeBranch(DataTargetKind::Storage, "target"))))
          .then(literal("remove")
                    .then(literal("block").then(
                        makeRemoveBranch(DataTargetKind::Block, "targetPos")))
                    .then(literal("entity").then(makeRemoveBranch(
                        DataTargetKind::EntityTarget, "target")))
                    .then(literal("storage").then(
                        makeRemoveBranch(DataTargetKind::Storage, "target"))))
          .then(literal("modify")
                    .then(literal("block").then(
                        makeModifyBranch(DataTargetKind::Block, "targetPos")))
                    .then(literal("entity").then(makeModifyBranch(
                        DataTargetKind::EntityTarget, "target")))
                    .then(literal("storage").then(
                        makeModifyBranch(DataTargetKind::Storage, "target")))));
}

// ---------------------------------------------------------------------------
// 5. /function
// ---------------------------------------------------------------------------

void registerFunctionCommand(Dispatcher &dispatcher) {
  auto executeFn = [](const Context &ctx, Source &src, const CommandContext &cc,
                      const nbt::Tag *macroArgs) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w || !ctx.dispatcher) {
      src.failure("commands.function.unknown", {cc.getString("name")});
      return 0;
    }
    const std::string &raw = cc.getString("name");
    const bool isTag = raw.starts_with('#');
    const std::string_view id =
        isTag ? std::string_view(raw).substr(1) : std::string_view(raw);
    const FunctionRunResult res = runFunctionImpl(
        *ctx.dispatcher, ctx, *w, src, id, isTag, 0, src.isReturnChain,
        macroArgs, &src);
    if (!res.found) {
      src.failure(isTag ? "arguments.function.tag.unknown"
                        : "commands.function.unknown",
                  {std::string(id)});
      return 0;
    }
    if (res.instantiationFailed) {
      if (src.isReturnChain && res.hasReturn) {
        if (!res.returnSuccess) {
          src.hadFailure = true;
          return 0;
        }
        return res.returnValue;
      }
      src.hadFailure = true;
      return 0;
    }
    if (res.hasReturn) {
      if (!res.returnSuccess) {
        src.hadFailure = true;
        return 0;
      }
      src.success(isTag ? "commands.function.success.multiple"
                        : "commands.function.success.single",
                  {std::to_string(res.commandsRun), std::string(id)}, true);
      return res.returnValue;
    }
    // Function completed without executing `/return`.
    if (src.isReturnChain) {
      // Java FunctionCommand.queueFunctionsAsReturn queues FallthroughTask,
      // which calls frame.returnFailure() (not originalSource.callback()).
      src.resultCallback = {};
      src.hadFailure = true;
      return 0;
    }
    // Java FunctionCommand.queueFunctionsNoReturn never invokes originalCallback
    // when no `/return` executed, so `/execute store` is not overwritten.
    src.resultCallback = {};
    src.success(isTag ? "commands.function.success.multiple"
                      : "commands.function.success.single",
                {std::to_string(res.commandsRun), std::string(id)}, true);
    return 0;
  };

  auto makeWithSourceBranch = [executeFn](DataTargetKind kind,
                                          const char *litName,
                                          const char *argName,
                                          Node::ArgumentKind argKind) {
    auto runWithAccessor = [executeFn, kind, argName = std::string(argName)](
                               const Context &ctx, Source &src,
                               const CommandContext &cc, bool hasPath) -> int {
      std::string errKey;
      auto acc = resolveDataAccessor(ctx, src, cc, kind, argName, errKey);
      if (!acc) {
        src.failure(errKey);
        return 0;
      }
      nbt::Tag root;
      if (!acc->read(root, errKey)) {
        src.failure(errKey);
        return 0;
      }
      const nbt::Tag *compoundPtr = &root;
      if (hasPath) {
        const std::vector<const nbt::Tag *> matches =
            cc.getNbtPath("path").get(root);
        if (matches.empty()) {
          src.failure("commands.data.get.invalid");
          return 0;
        }
        if (matches.size() > 1) {
          src.failure("commands.data.get.multiple");
          return 0;
        }
        compoundPtr = matches.front();
      }
      if (!compoundPtr || !compoundPtr->isCompound()) {
        src.failure("commands.function.error.argument_not_compound");
        return 0;
      }
      return executeFn(ctx, src, cc, compoundPtr);
    };

    return literal(litName).then(
        argument(argName, argKind)
            .executes([runWithAccessor](const Context &ctx, Source &src,
                                        const CommandContext &cc) -> int {
              return runWithAccessor(ctx, src, cc, false);
            })
            .then(argument("path", Node::ArgumentKind::NbtPath)
                      .executes([runWithAccessor](
                                    const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
                        return runWithAccessor(ctx, src, cc, true);
                      })));
  };

  dispatcher.registerCommand(
      literal("function")
          .requiresPermission(2)
          .then(
              argument("name", Node::ArgumentKind::Function)
                  .executes([executeFn](const Context &ctx, Source &src,
                                        const CommandContext &cc) -> int {
                    return executeFn(ctx, src, cc, nullptr);
                  })
                  .then(argument("arguments", Node::ArgumentKind::NbtCompoundTag)
                            .executes([executeFn](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              const nbt::Tag &args = cc.getNbt("arguments");
                              return executeFn(ctx, src, cc, &args);
                            }))
                  .then(
                      literal("with")
                          .then(makeWithSourceBranch(DataTargetKind::Block,
                                                     "block", "sourcePos",
                                                     Node::ArgumentKind::BlockPos))
                          .then(makeWithSourceBranch(
                              DataTargetKind::EntityTarget, "entity", "source",
                              Node::ArgumentKind::EntitySingle))
                          .then(makeWithSourceBranch(
                              DataTargetKind::Storage, "storage", "source",
                              Node::ArgumentKind::Identifier)))));
}

// ---------------------------------------------------------------------------
// 6. /schedule
// ---------------------------------------------------------------------------

void registerScheduleCommand(Dispatcher &dispatcher) {
  auto scheduleFn = [](const Context &ctx, Source &src,
                       const CommandContext &cc, bool replace) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return 0;
    const int delay = cc.getInt("time");
    if (delay < 1) {
      src.failure("commands.schedule.same_tick");
      return 0;
    }
    const std::string &raw = cc.getString("function");
    const bool isTag = raw.starts_with('#');
    const std::string_view cleanId =
        isTag ? std::string_view(raw).substr(1) : std::string_view(raw);
    World *serverOverworld =
        (ctx.worlds && ctx.worlds->overworld() && ctx.worlds->overworld()->world)
            ? ctx.worlds->overworld()->world.get()
            : nullptr;
    if (isTag) {
      const bool found =
          w->findFunctionTag(cleanId) != nullptr ||
          (serverOverworld &&
           serverOverworld->findFunctionTag(cleanId) != nullptr);
      if (!found) {
        src.failure("arguments.function.tag.unknown", {std::string(cleanId)});
        return 0;
      }
    } else {
      const auto *cmds = w->findFunction(cleanId);
      if (!cmds && serverOverworld)
        cmds = serverOverworld->findFunction(cleanId);
      if (!cmds) {
        src.failure("commands.function.unknown", {std::string(cleanId)});
        return 0;
      }
      // Matches ScheduleCommand.java:86-88: reject a direct macro function
      // BEFORE mutating or replacing any existing scheduled entry.
      bool isMacroFn = false;
      for (std::size_t i = 0; i < cmds->size(); ++i) {
        std::string line(trimAsciiWs((*cmds)[i]));
        while (!line.empty() && line.back() == '\\' && i + 1 < cmds->size()) {
          line.pop_back();
          line.append(trimAsciiWs((*cmds)[++i]));
        }
        const std::string_view trimmed = trimAsciiWs(line);
        if (trimmed.empty() || trimmed.front() == '#')
          continue;
        if (trimmed.front() == '$') {
          isMacroFn = true;
          break;
        }
      }
      if (isMacroFn) {
        src.failure("commands.schedule.macro");
        return 0;
      }
    }
    const std::int64_t baseTime =
        serverOverworld ? serverOverworld->gameTime() : w->gameTime();
    const std::int64_t targetTick = baseTime + delay;
    if (ctx.worlds && !w->sharedScheduledFunctions()) {
      ctx.worlds->scheduledFunctions().schedule(raw, targetTick, isTag, replace);
    } else {
      w->scheduleFunction(raw, targetTick, isTag, replace);
    }
    src.success(isTag ? "commands.schedule.created.tag"
                      : "commands.schedule.created.function",
                {raw, std::to_string(delay), std::to_string(targetTick)}, true);
    // Matches 26.1 ScheduleCommand.schedule (ScheduleCommand.java:107):
    // return Math.floorMod(tickTime, Integer.MAX_VALUE).
    constexpr std::int64_t kMaxInt = 2147483647LL;
    return static_cast<int>(((targetTick % kMaxInt) + kMaxInt) % kMaxInt);
  };

  dispatcher.registerCommand(
      literal("schedule")
          .requiresPermission(2)
          .then(
              literal("function").then(
                  argument("function", Node::ArgumentKind::Function)
                      .then(argument("time", Node::ArgumentKind::Time)
                                .min(1.0)
                                .executes([scheduleFn](const Context &ctx,
                                                       Source &src,
                                                       const CommandContext &cc)
                                              -> int {
                                  return scheduleFn(ctx, src, cc, true);
                                })
                                .then(literal("append").executes(
                                    [scheduleFn](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                        -> int {
                                      return scheduleFn(ctx, src, cc, false);
                                    }))
                                .then(literal("replace").executes(
                                    [scheduleFn](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                        -> int {
                                      return scheduleFn(ctx, src, cc, true);
                                    })))))
          .then(literal("clear").then(
              argument("function", Node::ArgumentKind::Function)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    World *w = resolveWorld(ctx, src);
                    if (!w)
                      return 0;
                    const std::string &fn = cc.getString("function");
                    const int cleared =
                        (ctx.worlds && !w->sharedScheduledFunctions())
                            ? ctx.worlds->scheduledFunctions().clear(fn)
                            : w->clearScheduledFunction(fn);
                    if (cleared == 0) {
                      src.failure("commands.schedule.cleared.failure", {fn});
                      return 0;
                    }
                    src.success("commands.schedule.cleared.success",
                                {std::to_string(cleared), fn}, true);
                    return cleared;
                  }))));
}

// ---------------------------------------------------------------------------
// 7. /title
// ---------------------------------------------------------------------------

void registerTitleCommand(Dispatcher &dispatcher) {
  auto sendToTargets = [](const Context &ctx, Source &src,
                          const CommandContext &cc, TitleAction action,
                          bool hasTitle, int fadeIn = -1, int stay = -1,
                          int fadeOut = -1) -> int {
    const auto players = cc.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    const nbt::Tag comp = hasTitle ? cc.getNbt("title") : nbt::Tag{};
    for (ServerPlayer *p : players) {
      World *pw = findEntityWorld(ctx, src, p);
      if (!pw)
        continue;
      TitleBroadcast msg;
      msg.targetEntityId = p->id;
      msg.action = action;
      msg.component = comp;
      msg.fadeIn = fadeIn;
      msg.stay = stay;
      msg.fadeOut = fadeOut;
      pw->sendTitle(msg);
    }
    src.success("commands.title.show.title", {std::to_string(players.size())},
                true);
    return static_cast<int>(players.size());
  };

  dispatcher.registerCommand(
      literal("title").requiresPermission(2).then(
          argument("targets", Node::ArgumentKind::Players)
              .then(literal("clear").executes(
                  [sendToTargets](const Context &ctx, Source &src,
                                  const CommandContext &cc) -> int {
                    return sendToTargets(ctx, src, cc, TitleAction::Clear,
                                         false);
                  }))
              .then(literal("reset").executes(
                  [sendToTargets](const Context &ctx, Source &src,
                                  const CommandContext &cc) -> int {
                    return sendToTargets(ctx, src, cc, TitleAction::Reset,
                                         false);
                  }))
              .then(literal("title").then(
                  argument("title", Node::ArgumentKind::Component)
                      .executes([sendToTargets](const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                    -> int {
                        return sendToTargets(ctx, src, cc, TitleAction::Title,
                                             true);
                      })))
              .then(literal("subtitle").then(
                  argument("title", Node::ArgumentKind::Component)
                      .executes([sendToTargets](const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                    -> int {
                        return sendToTargets(ctx, src, cc,
                                             TitleAction::Subtitle, true);
                      })))
              .then(literal("actionbar").then(
                  argument("title", Node::ArgumentKind::Component)
                      .executes([sendToTargets](const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                    -> int {
                        return sendToTargets(ctx, src, cc,
                                             TitleAction::ActionBar, true);
                      })))
              .then(literal("times").then(
                  argument("fadeIn", Node::ArgumentKind::Time)
                      .min(0.0)
                      .then(argument("stay", Node::ArgumentKind::Time)
                                .min(0.0)
                                .then(argument("fadeOut",
                                               Node::ArgumentKind::Time)
                                          .min(0.0)
                                          .executes([sendToTargets](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            return sendToTargets(
                                                ctx, src, cc,
                                                TitleAction::Times, false,
                                                cc.getInt("fadeIn"),
                                                cc.getInt("stay"),
                                                cc.getInt("fadeOut"));
                                          })))))));
}

// ---------------------------------------------------------------------------
// 8. /tellraw
// ---------------------------------------------------------------------------

void registerTellRawCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("tellraw").requiresPermission(2).then(
          argument("targets", Node::ArgumentKind::Players)
              .then(argument("message", Node::ArgumentKind::Component)
                        .executes([](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                          const EntitySelector &targets =
                              cc.getSelector("targets");
                          if (targets.usesSelector && src.permissionLevel < 2) {
                            src.failure("argument.entity.selector.not_allowed");
                            return 0;
                          }
                          const auto players = targets.findPlayers(ctx, src);
                          if (players.empty()) {
                            src.failure("argument.entity.notfound.player");
                            return 0;
                          }
                          const nbt::Tag &comp = cc.getNbt("message");
                          for (ServerPlayer *p : players) {
                            if (World *pw = findEntityWorld(ctx, src, p))
                              pw->sendSystemMessage(p->id, comp, false);
                          }
                          return static_cast<int>(players.size());
                        }))));
}

// ---------------------------------------------------------------------------
// 9. /spreadplayers
// ---------------------------------------------------------------------------

void registerSpreadPlayersCommand(Dispatcher &dispatcher) {
  auto executeSpread = [](const Context &ctx, Source &src,
                          const CommandContext &cc,
                          std::optional<int> maxHeightOpt) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return 0;
    const Vec3 centerVec = cc.getCoords("center").resolve(src);
    const double cx = centerVec.x;
    const double cz = centerVec.z;
    const double spreadDist = static_cast<double>(cc.getFloat("spreadDistance"));
    const double maxRange = static_cast<double>(cc.getFloat("maxRange"));
    const bool respectTeams = cc.getBool("respectTeams");
    const auto targets = cc.getSelector("targets").findEntities(ctx, src);
    if (targets.empty()) {
      src.failure("argument.entity.notfound.entity");
      return 0;
    }

    const int maxY = maxHeightOpt.value_or(w->maxY());
    if (maxY < w->minY()) {
      src.failure("commands.spreadplayers.failed.invalid.height",
                  {std::to_string(maxY), std::to_string(w->minY())});
      return 0;
    }

    const Scoreboard *sb = resolveScoreboard(ctx, src);
    struct GroupPos {
      double x = 0.0;
      double z = 0.0;
      std::string teamKey;
      std::vector<Entity *> members;
    };
    std::vector<GroupPos> groups;
    std::unordered_map<std::string, std::size_t> teamToGroup;
    for (Entity *e : targets) {
      if (!e || e->isRemoved())
        continue;
      if (respectTeams && sb) {
        if (const PlayerTeam *t =
                sb->getPlayersTeam(entityScoreboardName(*e))) {
          auto [it, inserted] = teamToGroup.emplace(t->name, groups.size());
          if (inserted) {
            GroupPos g;
            g.teamKey = t->name;
            groups.push_back(std::move(g));
          }
          groups[it->second].members.push_back(e);
          continue;
        }
      }
      GroupPos g;
      g.members.push_back(e);
      groups.push_back(std::move(g));
    }
    if (groups.empty()) {
      src.failure("argument.entity.notfound.entity");
      return 0;
    }

    const double minX = cx - maxRange;
    const double maxX = cx + maxRange;
    const double minZ = cz - maxRange;
    const double maxZ = cz + maxRange;

    std::mt19937_64 rng(static_cast<std::uint64_t>(w->gameTime()) ^
                        0x9E3779B97F4A7C15ULL);
    std::uniform_real_distribution<double> distX(minX, maxX);
    std::uniform_real_distribution<double> distZ(minZ, maxZ);
    for (GroupPos &g : groups) {
      g.x = distX(rng);
      g.z = distZ(rng);
    }

    const double minDistSq = spreadDist * spreadDist;
    bool converged = true;
    for (int iter = 0; iter < 10000; ++iter) {
      bool moved = false;
      for (std::size_t i = 0; i < groups.size(); ++i) {
        double pushX = 0.0;
        double pushZ = 0.0;
        int neighbors = 0;
        for (std::size_t j = 0; j < groups.size(); ++j) {
          if (i == j)
            continue;
          const double dx = groups[i].x - groups[j].x;
          const double dz = groups[i].z - groups[j].z;
          const double d2 = dx * dx + dz * dz;
          if (d2 < minDistSq) {
            ++neighbors;
            if (d2 > 1.0e-9) {
              const double d = std::sqrt(d2);
              const double scale = (spreadDist - d) / d * 0.5;
              pushX += dx * scale;
              pushZ += dz * scale;
            } else {
              pushX += (distX(rng) - cx) * 0.1 + 0.5;
              pushZ += (distZ(rng) - cz) * 0.1 + 0.5;
            }
          }
        }
        if (neighbors > 0) {
          groups[i].x = std::clamp(groups[i].x + pushX, minX, maxX);
          groups[i].z = std::clamp(groups[i].z + pushZ, minZ, maxZ);
          moved = true;
        }
      }
      if (!moved)
        break;
      if (iter == 9999)
        converged = false;
    }

    if (!converged && spreadDist > 0.0 && groups.size() > 1) {
      for (std::size_t i = 0; i < groups.size(); ++i) {
        for (std::size_t j = i + 1; j < groups.size(); ++j) {
          const double dx = groups[i].x - groups[j].x;
          const double dz = groups[i].z - groups[j].z;
          if (dx * dx + dz * dz < minDistSq - 1.0e-4) {
            src.failure(respectTeams ? "commands.spreadplayers.failed.teams"
                                     : "commands.spreadplayers.failed.entities",
                        {std::to_string(groups.size()), std::to_string(cx),
                         std::to_string(cz), std::to_string(spreadDist)});
            return 0;
          }
        }
      }
    }

    auto findLandingY = [&](int bx, int bz) -> std::optional<int> {
      if (!w->isChunkLoaded(bx >> 4, bz >> 4))
        return std::nullopt;
      const int top = std::min(maxY - 1, w->maxY() - 1);
      for (int y = top; y >= w->minY(); --y) {
        const BlockState below = w->getBlock(Pos{bx, y, bz});
        if (!below.isAir() && !isLiquidBlock(below)) {
          const int standY = y + 1;
          if (standY < maxY &&
              w->getBlock(Pos{bx, standY, bz}).isAir() &&
              w->getBlock(Pos{bx, standY + 1, bz}).isAir()) {
            return standY;
          }
          if (standY >= maxY)
            return std::nullopt;
        }
      }
      return std::nullopt;
    };

    std::vector<std::pair<Entity *, Vec3>> placements;
    placements.reserve(targets.size());
    for (const GroupPos &g : groups) {
      const int bx = static_cast<int>(std::floor(g.x));
      const int bz = static_cast<int>(std::floor(g.z));
      const auto standY = findLandingY(bx, bz);
      if (!standY) {
        src.failure(respectTeams ? "commands.spreadplayers.failed.teams"
                                 : "commands.spreadplayers.failed.entities",
                    {std::to_string(groups.size()), std::to_string(cx),
                     std::to_string(cz), std::to_string(spreadDist)});
        return 0;
      }
      const Vec3 dest{static_cast<double>(bx) + 0.5,
                      static_cast<double>(*standY),
                      static_cast<double>(bz) + 0.5};
      for (Entity *e : g.members)
        placements.emplace_back(e, dest);
    }

    for (const auto &[e, dest] : placements) {
      if (ctx.teleportEntity) {
        ctx.teleportEntity(*e, *w, dest, e->yaw, e->pitch);
      } else {
        e->setPos(dest);
        e->oldPosition = dest;
      }
    }
    src.success(respectTeams ? "commands.spreadplayers.success.teams"
                             : "commands.spreadplayers.success.entities",
                {std::to_string(groups.size()), std::to_string(cx),
                 std::to_string(cz)},
                true);
    return static_cast<int>(placements.size());
  };

  dispatcher.registerCommand(
      literal("spreadplayers")
          .requiresPermission(2)
          .then(argument("center", Node::ArgumentKind::Vec2)
                    .then(argument("spreadDistance",
                                   Node::ArgumentKind::Float)
                              .min(0.0)
                              .then(argument("maxRange",
                                             Node::ArgumentKind::Float)
                                        .min(1.0)
                                        .then(argument("respectTeams",
                                                       Node::ArgumentKind::Bool)
                                                  .then(argument(
                                                            "targets",
                                                            Node::ArgumentKind::
                                                                Entities)
                                                            .executes([executeSpread](
                                                                          const Context
                                                                              &ctx,
                                                                          Source
                                                                              &src,
                                                                          const CommandContext
                                                                              &cc)
                                                                          -> int {
                                                              return executeSpread(
                                                                  ctx, src, cc,
                                                                  std::nullopt);
                                                            })))
                                        .then(literal("under").then(
                                            argument("maxHeight",
                                                     Node::ArgumentKind::Integer)
                                                .then(argument(
                                                          "respectTeams",
                                                          Node::ArgumentKind::
                                                              Bool)
                                                          .then(argument(
                                                                    "targets",
                                                                    Node::ArgumentKind::
                                                                        Entities)
                                                                    .executes([executeSpread](
                                                                                  const Context
                                                                                      &ctx,
                                                                                  Source
                                                                                      &src,
                                                                                  const CommandContext
                                                                                      &cc)
                                                                                  -> int {
                                                                      return executeSpread(
                                                                          ctx,
                                                                          src,
                                                                          cc,
                                                                          cc.getInt(
                                                                              "maxHeight"));
                                                                    })))))))));
}

// ---------------------------------------------------------------------------
// 10. /advancement
// ---------------------------------------------------------------------------

void registerAdvancementCommand(Dispatcher &dispatcher) {
  enum class AdvMode : std::uint8_t { Everything, Only, From, Until, Through };

  auto perform = [](const Context &ctx, Source &src, const CommandContext &cc,
                    bool grant, AdvMode mode, bool withCriterion) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return 0;
    const auto players = cc.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }

    const auto allAdv = buildResolvedAdvancementMap(ctx, *w);
    std::vector<const ResolvedAdvancement *> nodes;
    if (mode == AdvMode::Everything) {
      for (const auto &[_, def] : allAdv)
        nodes.push_back(&def);
    } else {
      const std::string &advId = cc.getString("advancement");
      const auto foundIt = allAdv.find(normalizeResourceId(advId));
      if (foundIt == allAdv.end()) {
        src.failure("advancement.advancementNotFound", {advId});
        return 0;
      }
      if (mode == AdvMode::Only) {
        nodes.push_back(&foundIt->second);
      } else if (mode == AdvMode::From) {
        collectAdvancementTreeNodes(allAdv, advId, false, true, true, nodes);
      } else if (mode == AdvMode::Until) {
        collectAdvancementTreeNodes(allAdv, advId, true, true, false, nodes);
      } else if (mode == AdvMode::Through) {
        collectAdvancementTreeNodes(allAdv, advId, true, true, true, nodes);
      }
    }

    const std::optional<std::string_view> criterion =
        withCriterion ? std::optional<std::string_view>(cc.getString("criterion"))
                      : std::nullopt;
    int changedTotal = 0;
    for (ServerPlayer *p : players) {
      for (const ResolvedAdvancement *def : nodes) {
        const bool ch = grant ? grantAdvancementNode(ctx, *w, *p, *def, criterion)
                              : revokeAdvancementNode(*p, *def, criterion);
        if (ch)
          ++changedTotal;
      }
    }

    if (changedTotal == 0) {
      src.failure(grant ? "commands.advancement.grant.many.to.many.failure"
                        : "commands.advancement.revoke.many.to.many.failure");
      return 0;
    }
    src.success(grant ? "commands.advancement.grant.many.to.many.success"
                      : "commands.advancement.revoke.many.to.many.success",
                {std::to_string(nodes.size()), std::to_string(players.size())},
                true);
    return changedTotal;
  };

  auto buildActionBranch = [&](bool grant) {
    return literal(grant ? "grant" : "revoke")
        .then(
            argument("targets", Node::ArgumentKind::Players)
                .then(literal("everything")
                          .executes([perform, grant](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cc)
                                        -> int {
                            return perform(ctx, src, cc, grant,
                                           AdvMode::Everything, false);
                          }))
                .then(
                    literal("only").then(
                        argument("advancement", Node::ArgumentKind::Identifier)
                            .executes([perform, grant](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                              return perform(ctx, src, cc, grant, AdvMode::Only,
                                             false);
                            })
                            .then(argument("criterion",
                                           Node::ArgumentKind::StringWord)
                                      .executes([perform, grant](
                                                    const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cc)
                                                    -> int {
                                        return perform(ctx, src, cc, grant,
                                                       AdvMode::Only, true);
                                      }))))
                .then(literal("from").then(
                    argument("advancement", Node::ArgumentKind::Identifier)
                        .executes([perform, grant](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                      -> int {
                          return perform(ctx, src, cc, grant, AdvMode::From,
                                         false);
                        })))
                .then(literal("until").then(
                    argument("advancement", Node::ArgumentKind::Identifier)
                        .executes([perform, grant](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                      -> int {
                          return perform(ctx, src, cc, grant, AdvMode::Until,
                                         false);
                        })))
                .then(literal("through").then(
                    argument("advancement", Node::ArgumentKind::Identifier)
                        .executes([perform, grant](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cc)
                                      -> int {
                          return perform(ctx, src, cc, grant, AdvMode::Through,
                                         false);
                        }))));
  };

  dispatcher.registerCommand(literal("advancement")
                                 .requiresPermission(2)
                                 .then(buildActionBranch(true))
                                 .then(buildActionBranch(false)));
}

// ---------------------------------------------------------------------------
// 11. /attribute
// ---------------------------------------------------------------------------

namespace {

const std::map<std::string, int> &attributeRegistryValues() {
  static const std::map<std::string, int> kAttrs = {
      {"minecraft:armor", 0},
      {"minecraft:armor_toughness", 1},
      {"minecraft:attack_damage", 2},
      {"minecraft:attack_knockback", 3},
      {"minecraft:attack_speed", 4},
      {"minecraft:block_break_speed", 5},
      {"minecraft:block_interaction_range", 6},
      {"minecraft:burning_time", 7},
      {"minecraft:camera_distance", 8},
      {"minecraft:explosion_knockback_resistance", 9},
      {"minecraft:entity_interaction_range", 10},
      {"minecraft:fall_damage_multiplier", 11},
      {"minecraft:flying_speed", 12},
      {"minecraft:follow_range", 13},
      {"minecraft:gravity", 14},
      {"minecraft:jump_strength", 15},
      {"minecraft:knockback_resistance", 16},
      {"minecraft:luck", 17},
      {"minecraft:max_absorption", 18},
      {"minecraft:max_health", 19},
      {"minecraft:mining_efficiency", 20},
      {"minecraft:movement_efficiency", 21},
      {"minecraft:movement_speed", 22},
      {"minecraft:oxygen_bonus", 23},
      {"minecraft:safe_fall_distance", 24},
      {"minecraft:scale", 25},
      {"minecraft:sneaking_speed", 26},
      {"minecraft:spawn_reinforcements", 27},
      {"minecraft:step_height", 28},
      {"minecraft:submerged_mining_speed", 29},
      {"minecraft:sweeping_damage_ratio", 30},
      {"minecraft:tempt_range", 31},
      {"minecraft:water_movement_efficiency", 32},
      {"minecraft:waypoint_transmit_range", 33},
      {"minecraft:waypoint_receive_range", 34},
  };
  return kAttrs;
}

std::string cmdEntityDisplayName(const Entity &entity) {
  if (const auto *sp = dynamic_cast<const ServerPlayer *>(&entity))
    return sp->username;
  if (const auto &custom = entity.customName(); custom.has_value())
    return *custom;
  return entity.typeName();
}

std::string attributeDescriptionKey(AttributeId id) {
  std::string_view name = attributeDef(id).name;
  if (name.starts_with("minecraft:"))
    name.remove_prefix(10);
  return "attribute.name." + std::string(name);
}

std::string formatCommandNumber(double value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%g", value);
  return buf;
}

float wrapDegreesFloat(float deg) noexcept {
  float f = std::fmod(deg, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

// Matches AttributeMap.resetBaseValue (AttributeMap.java:124-135):
// resolves the entity type's default base value (not the generic Attribute
// registry default), so e.g. a Ghast resets max_health to 10.0.
double entityDefaultAttributeBase(const LivingEntity &living, AttributeId id) {
  if (living.isPlayer()) {
    switch (id) {
    case AttributeId::AttackDamage:
      return 1.0;
    case AttributeId::AttackSpeed:
      return 4.0;
    case AttributeId::MovementSpeed:
      return 0.1;
    case AttributeId::BlockInteractionRange:
      return 4.5;
    case AttributeId::Luck:
      return 0.0;
    case AttributeId::BlockBreakSpeed:
      return 1.0;
    case AttributeId::SubmergedMiningSpeed:
      return 0.2;
    case AttributeId::SneakingSpeed:
      return 0.3;
    case AttributeId::MiningEfficiency:
      return 0.0;
    case AttributeId::SweepingDamageRatio:
      return 0.0;
    case AttributeId::EntityInteractionRange:
      return 3.0;
    case AttributeId::WaypointTransmitRange:
      return 60000000.0;
    case AttributeId::WaypointReceiveRange:
      return 60000000.0;
    default:
      return attributeDef(id).defaultValue;
    }
  }
  if (dynamic_cast<const Mob *>(&living) != nullptr) {
    static constexpr std::size_t kAttrCount =
        static_cast<std::size_t>(AttributeId::Count);
    using BaseTable = std::array<double, kAttrCount>;
    static std::mutex cacheMu;
    static std::unordered_map<std::string, BaseTable> mobDefaultsCache;
    const std::string key = normalizeResourceId(living.typeName());
    {
      std::lock_guard<std::mutex> lock(cacheMu);
      if (auto it = mobDefaultsCache.find(key); it != mobDefaultsCache.end()) {
        return it->second[static_cast<std::size_t>(id)];
      }
    }
    BaseTable table{};
    for (std::size_t i = 0; i < kAttrCount; ++i) {
      table[i] = attributeDef(static_cast<AttributeId>(i)).defaultValue;
    }
    if (const auto proto = createMob(key)) {
      for (std::size_t i = 0; i < kAttrCount; ++i) {
        const auto attrId = static_cast<AttributeId>(i);
        if (const auto *inst = proto->attributes().getInstance(attrId)) {
          table[i] = inst->baseValue();
        }
      }
    } else if (const MobTypeSpec *spec = findMobTypeSpec(key)) {
      table[static_cast<std::size_t>(AttributeId::MaxHealth)] =
          spec->attributes.maxHealth;
      table[static_cast<std::size_t>(AttributeId::MovementSpeed)] =
          spec->attributes.movementSpeed;
      table[static_cast<std::size_t>(AttributeId::FollowRange)] =
          spec->attributes.followRange;
      table[static_cast<std::size_t>(AttributeId::AttackDamage)] =
          spec->attributes.attackDamage;
      table[static_cast<std::size_t>(AttributeId::Armor)] =
          spec->attributes.armor;
      table[static_cast<std::size_t>(AttributeId::StepHeight)] =
          spec->attributes.stepHeight;
    }
    {
      std::lock_guard<std::mutex> lock(cacheMu);
      mobDefaultsCache.try_emplace(key, table);
    }
    return table[static_cast<std::size_t>(id)];
  }
  if (normalizeResourceId(living.typeName()) == "minecraft:armor_stand") {
    // Matches ArmorStand.createAttributes (ArmorStand.java:101-103) and
    // ArmorStand::ArmorStand (armor_stand.cpp:57).
    if (id == AttributeId::StepHeight)
      return 0.0;
    return attributeDef(id).defaultValue;
  }
  return attributeDef(id).defaultValue;
}

void syncMutatedAttribute(LivingEntity &living, AttributeId id) {
  if (id == AttributeId::MaxHealth && living.health() > living.maxHealth()) {
    living.setHealth(living.maxHealth());
  } else if (id == AttributeId::MaxAbsorption &&
             living.absorptionAmount() > living.maxAbsorption()) {
    living.setAbsorptionAmount(living.maxAbsorption());
  } else if (id == AttributeId::Scale) {
    living.refreshDimensions();
  }
}

bool resolveTargetAttribute(const Context &ctx, Source &src,
                            const CommandContext &cc, LivingEntity *&outLiving,
                            AttributeId &outId,
                            AttributeInstance *&outInst) {
  CommandSyntaxError err;
  Entity *target = cc.getSelector("target").findSingleEntity(ctx, src, &err);
  if (!target) {
    src.failure(err.key.empty() ? "argument.entity.notfound.entity" : err.key,
                err.args);
    return false;
  }
  outLiving = dynamic_cast<LivingEntity *>(target);
  if (!outLiving) {
    src.failure("commands.attribute.failed.entity",
                {cmdEntityDisplayName(*target)});
    return false;
  }
  const std::string rawAttr = normalizeResourceId(cc.getString("attribute"));
  const auto parsed = attributeIdFromName(rawAttr);
  if (!parsed) {
    src.failure("commands.attribute.failed.no_attribute",
                {cmdEntityDisplayName(*outLiving), rawAttr});
    return false;
  }
  outId = *parsed;
  outInst = outLiving->attributes().getInstance(outId);
  if (!outInst) {
    src.failure("commands.attribute.failed.no_attribute",
                {cmdEntityDisplayName(*outLiving),
                 attributeDescriptionKey(outId)});
    return false;
  }
  return true;
}

std::vector<ServerPlayer *> collectAllPlayers(const Context &ctx,
                                              const Source &src) {
  std::vector<ServerPlayer *> out;
  auto collect = [&](World *w) {
    if (!w)
      return;
    for (Entity *e : w->players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved())
        continue;
      if (std::find(out.begin(), out.end(), sp) == out.end())
        out.push_back(sp);
    }
  };
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world)
        collect(lvl->world.get());
    }
  }
  collect(resolveWorld(ctx, src));
  return out;
}

} // namespace

void registerAttributeCommand(Dispatcher &dispatcher) {
  auto attrArg =
      argument("attribute", Node::ArgumentKind::Resource)
          .registry("minecraft:attribute", attributeRegistryValues())
          .then(
              literal("get")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    LivingEntity *living = nullptr;
                    AttributeId id{};
                    AttributeInstance *inst = nullptr;
                    if (!resolveTargetAttribute(ctx, src, cc, living, id, inst))
                      return 0;
                    const double val = inst->getValue();
                    src.success("commands.attribute.value.get.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(val)},
                                false);
                    return static_cast<int>(val);
                  })
                  .then(argument("scale", Node::ArgumentKind::Double)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              LivingEntity *living = nullptr;
                              AttributeId id{};
                              AttributeInstance *inst = nullptr;
                              if (!resolveTargetAttribute(ctx, src, cc, living,
                                                          id, inst))
                                return 0;
                              const double val = inst->getValue();
                              const double scale = cc.getDouble("scale");
                              src.success("commands.attribute.value.get.success",
                                          {attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(val)},
                                          false);
                              return static_cast<int>(val * scale);
                            })))
          .then(
              literal("base")
                  .then(
                      literal("get")
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const double base = inst->baseValue();
                            src.success(
                                "commands.attribute.base_value.get.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(base)},
                                false);
                            return static_cast<int>(base);
                          })
                          .then(argument("scale", Node::ArgumentKind::Double)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      LivingEntity *living = nullptr;
                                      AttributeId id{};
                                      AttributeInstance *inst = nullptr;
                                      if (!resolveTargetAttribute(
                                              ctx, src, cc, living, id, inst))
                                        return 0;
                                      const double base = inst->baseValue();
                                      const double scale =
                                          cc.getDouble("scale");
                                      src.success(
                                          "commands.attribute.base_value.get."
                                          "success",
                                          {attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(base)},
                                          false);
                                      return static_cast<int>(base * scale);
                                    })))
                  .then(literal("set").then(
                      argument("value", Node::ArgumentKind::Double)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const double value = cc.getDouble("value");
                            inst->setBaseValue(value);
                            syncMutatedAttribute(*living, id);
                            src.success(
                                "commands.attribute.base_value.set.success",
                                {attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(value)},
                                false);
                            return 1;
                          })))
                  .then(literal("reset").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &cc) -> int {
                        LivingEntity *living = nullptr;
                        AttributeId id{};
                        AttributeInstance *inst = nullptr;
                        if (!resolveTargetAttribute(ctx, src, cc, living, id,
                                                    inst))
                          return 0;
                        const double defVal =
                            entityDefaultAttributeBase(*living, id);
                        inst->setBaseValue(defVal);
                        syncMutatedAttribute(*living, id);
                        src.success(
                            "commands.attribute.base_value.reset.success",
                            {attributeDescriptionKey(id),
                             cmdEntityDisplayName(*living),
                             formatCommandNumber(defVal)},
                            false);
                        return 1;
                      })))
          .then(
              literal("modifier")
                  .then(
                      literal("add").then(
                          argument("id", Node::ArgumentKind::Identifier)
                              .then(
                                  argument("value", Node::ArgumentKind::Double)
                                      .then(
                                          literal("add_value")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::AddValue,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              }))
                                      .then(
                                          literal("add_multiplied_base")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::
                                                            AddMultipliedBase,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              }))
                                      .then(
                                          literal("add_multiplied_total")
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cc) -> int {
                                                LivingEntity *living = nullptr;
                                                AttributeId id{};
                                                AttributeInstance *inst =
                                                    nullptr;
                                                if (!resolveTargetAttribute(
                                                        ctx, src, cc, living,
                                                        id, inst))
                                                  return 0;
                                                const std::string modId =
                                                    normalizeResourceId(
                                                        cc.getString("id"));
                                                if (inst->hasModifier(modId)) {
                                                  src.failure(
                                                      "commands.attribute."
                                                      "failed.modifier_already_"
                                                      "present",
                                                      {modId,
                                                       attributeDescriptionKey(
                                                           id),
                                                       cmdEntityDisplayName(
                                                           *living)});
                                                  return 0;
                                                }
                                                inst->addPermanentModifier(
                                                    AttributeModifier{
                                                        modId,
                                                        cc.getDouble("value"),
                                                        AttributeOp::
                                                            AddMultipliedTotal,
                                                        true});
                                                syncMutatedAttribute(*living,
                                                                     id);
                                                src.success(
                                                    "commands.attribute."
                                                    "modifier.add.success",
                                                    {modId,
                                                     attributeDescriptionKey(
                                                         id),
                                                     cmdEntityDisplayName(
                                                         *living)},
                                                    false);
                                                return 1;
                                              })))))
                  .then(
                      literal("remove").then(
                          argument("id", Node::ArgumentKind::Identifier)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cc) -> int {
                                LivingEntity *living = nullptr;
                                AttributeId id{};
                                AttributeInstance *inst = nullptr;
                                if (!resolveTargetAttribute(ctx, src, cc,
                                                            living, id, inst))
                                  return 0;
                                const std::string modId =
                                    normalizeResourceId(cc.getString("id"));
                                const bool removed =
                                    inst->removeModifier(modId) ||
                                    inst->removeModifier(cc.getString("id"));
                                if (!removed) {
                                  src.failure(
                                      "commands.attribute.failed.no_modifier",
                                      {attributeDescriptionKey(id),
                                       cmdEntityDisplayName(*living), modId});
                                  return 0;
                                }
                                syncMutatedAttribute(*living, id);
                                src.success(
                                    "commands.attribute.modifier.remove."
                                    "success",
                                    {modId, attributeDescriptionKey(id),
                                     cmdEntityDisplayName(*living)},
                                    false);
                                return 1;
                              })))
                  .then(literal("value").then(literal("get").then(
                      argument("id", Node::ArgumentKind::Identifier)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
                            LivingEntity *living = nullptr;
                            AttributeId id{};
                            AttributeInstance *inst = nullptr;
                            if (!resolveTargetAttribute(ctx, src, cc, living,
                                                        id, inst))
                              return 0;
                            const std::string modId =
                                normalizeResourceId(cc.getString("id"));
                            auto mod = inst->getModifier(modId);
                            if (!mod)
                              mod = inst->getModifier(cc.getString("id"));
                            if (!mod) {
                              src.failure(
                                  "commands.attribute.failed.no_modifier",
                                  {attributeDescriptionKey(id),
                                   cmdEntityDisplayName(*living), modId});
                              return 0;
                            }
                            src.success(
                                "commands.attribute.modifier.value.get.success",
                                {modId, attributeDescriptionKey(id),
                                 cmdEntityDisplayName(*living),
                                 formatCommandNumber(mod->amount)},
                                false);
                            return static_cast<int>(mod->amount);
                          })
                          .then(argument("scale", Node::ArgumentKind::Double)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                                  -> int {
                                      LivingEntity *living = nullptr;
                                      AttributeId id{};
                                      AttributeInstance *inst = nullptr;
                                      if (!resolveTargetAttribute(
                                              ctx, src, cc, living, id, inst))
                                        return 0;
                                      const std::string modId =
                                          normalizeResourceId(
                                              cc.getString("id"));
                                      auto mod = inst->getModifier(modId);
                                      if (!mod)
                                        mod =
                                            inst->getModifier(cc.getString("id"));
                                      if (!mod) {
                                        src.failure(
                                            "commands.attribute.failed.no_"
                                            "modifier",
                                            {attributeDescriptionKey(id),
                                             cmdEntityDisplayName(*living),
                                             modId});
                                        return 0;
                                      }
                                      const double scale =
                                          cc.getDouble("scale");
                                      src.success(
                                          "commands.attribute.modifier.value."
                                          "get.success",
                                          {modId, attributeDescriptionKey(id),
                                           cmdEntityDisplayName(*living),
                                           formatCommandNumber(mod->amount)},
                                          false);
                                      return static_cast<int>(mod->amount *
                                                              scale);
                                    }))))));

  dispatcher.registerCommand(
      literal("attribute")
          .requiresPermission(2)
          .then(argument("target", Node::ArgumentKind::EntitySingle)
                    .then(std::move(attrArg))));
}

// ---------------------------------------------------------------------------
// 12. /bossbar
// ---------------------------------------------------------------------------

void registerBossBarCommand(Dispatcher &dispatcher) {
  auto lookupBar = [](const Context &ctx, Source &src,
                      const CommandContext &cc) -> CustomBossBar * {
    BossBarManager *mgr = resolveBossBarManager(ctx, src);
    if (!mgr)
      return nullptr;
    const std::string id = normalizeResourceId(cc.getString("id"));
    CustomBossBar *bar = mgr->get(id);
    if (!bar)
      src.failure("commands.bossbar.unknown", {id});
    return bar;
  };

  auto setColorBranch = [lookupBar](const char *literalName,
                                    BossBarColor color) {
    return literal(literalName)
        .executes([lookupBar, color](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
          CustomBossBar *bar = lookupBar(ctx, src, cc);
          if (!bar)
            return 0;
          if (bar->color == color) {
            src.failure("commands.bossbar.set.color.unchanged");
            return 0;
          }
          bar->color = color;
          if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
            mgr->notifyUpdated(bar->id, 4);
          src.success("commands.bossbar.set.color.success", {bar->displayText},
                      true);
          return 0;
        });
  };

  auto setStyleBranch = [lookupBar](const char *literalName,
                                    BossBarOverlay overlay) {
    return literal(literalName)
        .executes([lookupBar, overlay](const Context &ctx, Source &src,
                                       const CommandContext &cc) -> int {
          CustomBossBar *bar = lookupBar(ctx, src, cc);
          if (!bar)
            return 0;
          if (bar->overlay == overlay) {
            src.failure("commands.bossbar.set.style.unchanged");
            return 0;
          }
          bar->overlay = overlay;
          if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
            mgr->notifyUpdated(bar->id, 4);
          src.success("commands.bossbar.set.style.success", {bar->displayText},
                      true);
          return 0;
        });
  };

  auto setPlayersFn = [lookupBar](const Context &ctx, Source &src,
                                  const CommandContext &cc,
                                  bool hasTargets) -> int {
    CustomBossBar *bar = lookupBar(ctx, src, cc);
    if (!bar)
      return 0;
    std::set<std::string> nextPlayers;
    std::vector<ServerPlayer *> selectedPlayers;
    if (hasTargets) {
      for (ServerPlayer *p :
           cc.getSelector("targets").findPlayers(ctx, src)) {
        if (!p)
          continue;
        const std::string uuidStr = formatBossBarUuid(p->uuid);
        if (nextPlayers.insert(uuidStr).second)
          selectedPlayers.push_back(p);
      }
    }
    if (bar->players == nextPlayers) {
      src.failure("commands.bossbar.set.players.unchanged");
      return 0;
    }
    bar->players = std::move(nextPlayers);
    if (BossBarManager *mgr = resolveBossBarManager(ctx, src))
      mgr->notifyUpdated(bar->id, BossBarManager::kOpSyncPlayers);
    const auto onlinePlayers = collectOnlineBossBarPlayers(ctx, src, *bar);
    if (onlinePlayers.empty()) {
      src.success("commands.bossbar.set.players.success.none",
                  {bar->displayText}, true);
    } else {
      std::string joined;
      for (const ServerPlayer *p : selectedPlayers) {
        if (!joined.empty())
          joined += ", ";
        joined += p->username;
      }
      src.success("commands.bossbar.set.players.success.some",
                  {bar->displayText, std::to_string(selectedPlayers.size()),
                   joined},
                  true);
    }
    return static_cast<int>(onlinePlayers.size());
  };

  dispatcher.registerCommand(
      literal("bossbar")
          .requiresPermission(2)
          .then(
              literal("add").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(argument("name", Node::ArgumentKind::Component)
                                .executes([](const Context &ctx, Source &src,
                                             const CommandContext &cc) -> int {
                                  BossBarManager *mgr =
                                      resolveBossBarManager(ctx, src);
                                  if (!mgr)
                                    return 0;
                                  const std::string id =
                                      normalizeResourceId(cc.getString("id"));
                                  if (mgr->get(id) != nullptr) {
                                    src.failure("commands.bossbar.create.failed",
                                                {id});
                                    return 0;
                                  }
                                  const nbt::Tag &comp = cc.getNbt("name");
                                  const std::string plain =
                                      componentToPlainText(comp);
                                  CustomBossBar *created =
                                      mgr->create(id, comp, plain);
                                  src.success("commands.bossbar.create.success",
                                              {created->displayText}, true);
                                  return static_cast<int>(mgr->size());
                                }))))
          .then(
              literal("remove").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .executes([lookupBar](const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                        CustomBossBar *bar = lookupBar(ctx, src, cc);
                        if (!bar)
                          return 0;
                        const std::string barId = bar->id;
                        const std::string disp = bar->displayText;
                        BossBarManager *mgr = resolveBossBarManager(ctx, src);
                        if (!mgr)
                          return 0;
                        mgr->remove(barId);
                        src.success("commands.bossbar.remove.success", {disp},
                                    true);
                        return static_cast<int>(mgr->size());
                      })))
          .then(literal("list").executes([](const Context &ctx, Source &src,
                                            const CommandContext &) -> int {
            BossBarManager *mgr = resolveBossBarManager(ctx, src);
            if (!mgr)
              return 0;
            const auto bars = mgr->list();
            if (bars.empty()) {
              src.success("commands.bossbar.list.bars.none", {}, false);
              return 0;
            }
            std::string joined;
            for (const CustomBossBar *b : bars) {
              if (!joined.empty())
                joined += ", ";
              joined += b->displayText;
            }
            src.success("commands.bossbar.list.bars.some",
                        {std::to_string(bars.size()), joined}, false);
            return static_cast<int>(bars.size());
          }))
          .then(
              literal("set").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(
                          literal("name").then(
                              argument("name", Node::ArgumentKind::Component)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const nbt::Tag &comp = cc.getNbt("name");
                                    const std::string plain =
                                        componentToPlainText(comp);
                                    if (bar->name == comp &&
                                        bar->displayText == plain) {
                                      src.failure(
                                          "commands.bossbar.set.name."
                                          "unchanged");
                                      return 0;
                                    }
                                    bar->name = comp;
                                    bar->displayText = plain;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 3);
                                    }
                                    src.success(
                                        "commands.bossbar.set.name.success",
                                        {bar->displayText}, true);
                                    return 0;
                                  })))
                      .then(literal("color")
                                .then(setColorBranch("pink", BossBarColor::Pink))
                                .then(setColorBranch("blue", BossBarColor::Blue))
                                .then(setColorBranch("red", BossBarColor::Red))
                                .then(
                                    setColorBranch("green", BossBarColor::Green))
                                .then(setColorBranch("yellow",
                                                     BossBarColor::Yellow))
                                .then(setColorBranch("purple",
                                                     BossBarColor::Purple))
                                .then(setColorBranch("white",
                                                     BossBarColor::White)))
                      .then(literal("style")
                                .then(setStyleBranch("progress",
                                                     BossBarOverlay::Progress))
                                .then(setStyleBranch("notched_6",
                                                     BossBarOverlay::Notched6))
                                .then(setStyleBranch("notched_10",
                                                     BossBarOverlay::Notched10))
                                .then(setStyleBranch("notched_12",
                                                     BossBarOverlay::Notched12))
                                .then(setStyleBranch("notched_20",
                                                     BossBarOverlay::Notched20)))
                      .then(
                          literal("value").then(
                              argument("value", Node::ArgumentKind::Integer)
                                  .min(0)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const int val = cc.getInt("value");
                                    if (bar->value == val) {
                                      src.failure(
                                          "commands.bossbar.set.value."
                                          "unchanged");
                                      return 0;
                                    }
                                    bar->value = val;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 2);
                                    }
                                    src.success(
                                        "commands.bossbar.set.value.success",
                                        {bar->displayText,
                                         std::to_string(val)},
                                        true);
                                    return val;
                                  })))
                      .then(
                          literal("max").then(
                              argument("max", Node::ArgumentKind::Integer)
                                  .min(1)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const int maxVal = cc.getInt("max");
                                    if (bar->max == maxVal) {
                                      src.failure(
                                          "commands.bossbar.set.max.unchanged");
                                      return 0;
                                    }
                                    bar->max = maxVal;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, 2);
                                    }
                                    src.success(
                                        "commands.bossbar.set.max.success",
                                        {bar->displayText,
                                         std::to_string(maxVal)},
                                        true);
                                    return maxVal;
                                  })))
                      .then(
                          literal("visible").then(
                              argument("visible", Node::ArgumentKind::Bool)
                                  .executes([lookupBar](const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                    CustomBossBar *bar =
                                        lookupBar(ctx, src, cc);
                                    if (!bar)
                                      return 0;
                                    const bool vis = cc.getBool("visible");
                                    if (bar->visible == vis) {
                                      src.failure(
                                          vis ? "commands.bossbar.set."
                                                "visibility.unchanged.visible"
                                              : "commands.bossbar.set."
                                                "visibility.unchanged.hidden");
                                      return 0;
                                    }
                                    bar->visible = vis;
                                    if (BossBarManager *mgr =
                                            resolveBossBarManager(ctx, src)) {
                                      mgr->notifyUpdated(bar->id, vis ? 0 : 1);
                                    }
                                    src.success(
                                        vis ? "commands.bossbar.set.visible."
                                              "success.visible"
                                            : "commands.bossbar.set.visible."
                                              "success.hidden",
                                        {bar->displayText}, true);
                                    return 0;
                                  })))
                      .then(
                          literal("players")
                              .executes([setPlayersFn](
                                            const Context &ctx, Source &src,
                                            const CommandContext &cc) -> int {
                                return setPlayersFn(ctx, src, cc, false);
                              })
                              .then(argument("targets",
                                             Node::ArgumentKind::Players)
                                        .executes([setPlayersFn](
                                                      const Context &ctx,
                                                      Source &src,
                                                      const CommandContext &cc)
                                                      -> int {
                                          return setPlayersFn(ctx, src, cc,
                                                              true);
                                        })))))
          .then(
              literal("get").then(
                  argument("id", Node::ArgumentKind::Identifier)
                      .then(literal("value").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success("commands.bossbar.get.value",
                                        {bar->displayText,
                                         std::to_string(bar->value)},
                                        true);
                            return bar->value;
                          }))
                      .then(literal("max").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success("commands.bossbar.get.max",
                                        {bar->displayText,
                                         std::to_string(bar->max)},
                                        true);
                            return bar->max;
                          }))
                      .then(literal("visible").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            src.success(bar->visible
                                            ? "commands.bossbar.get.visible."
                                              "visible"
                                            : "commands.bossbar.get.visible."
                                              "hidden",
                                        {bar->displayText}, true);
                            return bar->visible ? 1 : 0;
                          }))
                      .then(literal("players").executes(
                          [lookupBar](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                            CustomBossBar *bar = lookupBar(ctx, src, cc);
                            if (!bar)
                              return 0;
                            const auto onlinePlayers =
                                collectOnlineBossBarPlayers(ctx, src, *bar);
                            if (onlinePlayers.empty()) {
                              src.success("commands.bossbar.get.players.none",
                                          {bar->displayText}, true);
                              return 0;
                            }
                            std::string joined;
                            for (const ServerPlayer *p : onlinePlayers) {
                              if (!joined.empty())
                                joined += ", ";
                              joined += p->username;
                            }
                            src.success("commands.bossbar.get.players.some",
                                        {bar->displayText,
                                         std::to_string(onlinePlayers.size()),
                                         joined},
                                        true);
                            return static_cast<int>(onlinePlayers.size());
                          })))));
}

// ---------------------------------------------------------------------------
// 13. /me, /msg (/tell, /w), /teammsg (/tm)
// ---------------------------------------------------------------------------

void registerMeCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("me").then(
          argument("action", Node::ArgumentKind::Message)
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cc) -> int {
                const std::string &action = cc.getString("action");
                const std::string senderName =
                    src.entity
                        ? cmdEntityDisplayName(*src.entity)
                        : (src.name.empty() ? std::string("Server") : src.name);
                src.success("chat.type.emote", {senderName, action}, true);
                if (ctx.broadcastChat)
                  ctx.broadcastChat("* " + senderName + " " + action);
                return 1;
              })));
}

void registerMsgCommand(Dispatcher &dispatcher) {
  Node &msgNode = dispatcher.registerCommand(
      literal("msg").then(
          argument("targets", Node::ArgumentKind::Players)
              .then(argument("message", Node::ArgumentKind::Message)
                        .executes([](const Context &ctx, Source &src,
                                     const CommandContext &cc) -> int {
                          const EntitySelector &targets =
                              cc.getSelector("targets");
                          if (targets.usesSelector && src.permissionLevel < 2) {
                            src.failure("argument.entity.selector.not_allowed");
                            return 0;
                          }
                          const auto players = targets.findPlayers(ctx, src);
                          if (players.empty()) {
                            src.failure("argument.entity.notfound.player");
                            return 0;
                          }
                          const std::string &message = cc.getString("message");
                          const std::string senderName =
                              src.entity
                                  ? cmdEntityDisplayName(*src.entity)
                                  : (src.name.empty() ? std::string("Server")
                                                      : src.name);
                          for (ServerPlayer *p : players) {
                            if (World *pw = findEntityWorld(ctx, src, p)) {
                              nbt::Tag comp = nbt::Tag::makeCompound();
                              comp.put("translate",
                                       nbt::Tag::makeString(
                                           "commands.message.display.incoming"));
                              comp.put("with",
                                       nbt::Tag::makeList(
                                           8, {nbt::Tag::makeString(senderName),
                                               nbt::Tag::makeString(message)}));
                              pw->sendSystemMessage(p->id, comp, false);
                            }
                            src.success("commands.message.display.outgoing",
                                        {p->username, message}, false);
                          }
                          return static_cast<int>(players.size());
                        }))));

  dispatcher.registerCommand(literal("tell").redirect(msgNode));
  dispatcher.registerCommand(literal("w").redirect(msgNode));
}

void registerTeamMsgCommand(Dispatcher &dispatcher) {
  Node &teamMsgNode = dispatcher.registerCommand(
      literal("teammsg").then(
          argument("message", Node::ArgumentKind::Message)
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cc) -> int {
                if (!src.entity) {
                  src.failure("permissions.requires.entity");
                  return 0;
                }
                Scoreboard *sb = resolveScoreboard(ctx, src);
                const std::string senderScoreName =
                    entityScoreboardName(*src.entity);
                const PlayerTeam *team =
                    sb ? sb->getPlayersTeam(senderScoreName) : nullptr;
                if (!team) {
                  src.failure("commands.teammsg.failed.noteam");
                  return 0;
                }
                const std::string &message = cc.getString("message");
                const std::string senderName = cmdEntityDisplayName(*src.entity);
                const std::string teamDisplay(team->effectiveDisplayName());

                const auto allPlayers = collectAllPlayers(ctx, src);
                std::vector<ServerPlayer *> receivers;
                for (ServerPlayer *p : allPlayers) {
                  if (p == src.entity ||
                      sb->getPlayersTeam(entityScoreboardName(*p)) == team) {
                    receivers.push_back(p);
                  }
                }
                for (ServerPlayer *receiver : receivers) {
                  if (World *pw = findEntityWorld(ctx, src, receiver)) {
                    const bool isSender = (receiver == src.entity);
                    nbt::Tag comp = nbt::Tag::makeCompound();
                    comp.put("translate",
                             nbt::Tag::makeString(isSender
                                                      ? "chat.type.team.sent"
                                                      : "chat.type.team.text"));
                    comp.put("with",
                             nbt::Tag::makeList(
                                 8, {nbt::Tag::makeString(teamDisplay),
                                     nbt::Tag::makeString(senderName),
                                     nbt::Tag::makeString(message)}));
                    pw->sendSystemMessage(receiver->id, comp, false);
                  }
                }
                src.success("chat.type.team.sent",
                            {teamDisplay, senderName, message}, false);
                return static_cast<int>(receivers.size());
              })));

  dispatcher.registerCommand(literal("tm").redirect(teamMsgNode));
}

// ---------------------------------------------------------------------------
// 14. /spawnpoint
// ---------------------------------------------------------------------------

void registerSpawnPointCommand(Dispatcher &dispatcher) {
  auto applySpawn = [](const Context &ctx, Source &src,
                       const std::vector<ServerPlayer *> &targets, Pos pos,
                       float yaw, float pitch) -> int {
    if (targets.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    World *w = resolveWorld(ctx, src);
    const std::string dimId =
        w ? w->dimensionId() : std::string("minecraft:overworld");
    const float wrappedYaw = wrapDegreesFloat(yaw);
    const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
    for (ServerPlayer *p : targets) {
      // Matches 26.1 SetSpawnCommand.setSpawn (SetSpawnCommand.java:65):
      // /spawnpoint always marks the respawn config as forced = true.
      p->respawnPos = pos;
      p->respawnDimensionId = dimId;
      p->respawnYaw = wrappedYaw;
      p->respawnPitch = clampedPitch;
      p->respawnForced = true;
    }
    if (targets.size() == 1) {
      src.success("commands.spawnpoint.success.single",
                  {std::to_string(pos.x), std::to_string(pos.y),
                   std::to_string(pos.z), formatCommandNumber(wrappedYaw),
                   formatCommandNumber(clampedPitch), dimId,
                   targets.front()->username},
                  true);
    } else {
      src.success("commands.spawnpoint.success.multiple",
                  {std::to_string(pos.x), std::to_string(pos.y),
                   std::to_string(pos.z), formatCommandNumber(wrappedYaw),
                   formatCommandNumber(clampedPitch), dimId,
                   std::to_string(targets.size())},
                  true);
    }
    return static_cast<int>(targets.size());
  };

  auto floorSrcPos = [](const Source &src) -> Pos {
    return Pos{static_cast<int>(std::floor(src.position.x)),
               static_cast<int>(std::floor(src.position.y)),
               static_cast<int>(std::floor(src.position.z))};
  };

  dispatcher.registerCommand(
      literal("spawnpoint")
          .requiresPermission(2)
          .executes([applySpawn, floorSrcPos](const Context &ctx, Source &src,
                                              const CommandContext &) -> int {
            auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
            if (!sp) {
              src.failure("permissions.requires.player");
              return 0;
            }
            return applySpawn(ctx, src, {sp}, floorSrcPos(src), 0.0f, 0.0f);
          })
          .then(
              argument("targets", Node::ArgumentKind::Players)
                  .executes([applySpawn, floorSrcPos](
                                const Context &ctx, Source &src,
                                const CommandContext &cc) -> int {
                    return applySpawn(
                        ctx, src,
                        cc.getSelector("targets").findPlayers(ctx, src),
                        floorSrcPos(src), 0.0f, 0.0f);
                  })
                  .then(
                      argument("pos", Node::ArgumentKind::BlockPos)
                          .executes([applySpawn](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cc)
                                        -> int {
                            return applySpawn(
                                ctx, src,
                                cc.getSelector("targets").findPlayers(ctx, src),
                                cc.getCoords("pos").resolveBlockPos(src), 0.0f,
                                0.0f);
                          })
                          .then(argument("angle", Node::ArgumentKind::Angle)
                                    .executes([applySpawn](
                                                  const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                                  -> int {
                                      const float yaw = static_cast<float>(
                                          cc.getAngle("angle").resolve(
                                              src.yaw));
                                      return applySpawn(
                                          ctx, src,
                                          cc.getSelector("targets").findPlayers(
                                              ctx, src),
                                          cc.getCoords("pos").resolveBlockPos(
                                              src),
                                          yaw, 0.0f);
                                    }))
                          .then(
                              argument("rotation", Node::ArgumentKind::Rotation)
                                  .executes([applySpawn](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cc)
                                                -> int {
                                    const auto [yaw, pitch] =
                                        cc.getRotation("rotation").resolve(src);
                                    return applySpawn(
                                        ctx, src,
                                        cc.getSelector("targets").findPlayers(
                                            ctx, src),
                                        cc.getCoords("pos").resolveBlockPos(
                                            src),
                                        yaw, pitch);
                                  })))));
}

// ---------------------------------------------------------------------------
// 15. /stopsound
// ---------------------------------------------------------------------------

void registerStopSoundCommand(Dispatcher &dispatcher) {
  static constexpr std::array<std::pair<const char *, SoundSource>, 11>
      kSources = {{
          {"master", SoundSource::Master},
          {"music", SoundSource::Music},
          {"record", SoundSource::Records},
          {"weather", SoundSource::Weather},
          {"block", SoundSource::Blocks},
          {"hostile", SoundSource::Hostile},
          {"neutral", SoundSource::Neutral},
          {"player", SoundSource::Players},
          {"ambient", SoundSource::Ambient},
          {"voice", SoundSource::Voice},
          {"ui", SoundSource::Ui},
      }};

  auto runStop = [](const Context &ctx, Source &src, const CommandContext &cc,
                    std::optional<std::string> sourceName,
                    std::optional<std::uint8_t> sourceId,
                    bool hasSound) -> int {
    const auto players = cc.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    const std::optional<std::string> soundId =
        hasSound ? std::optional<std::string>(
                       normalizeResourceId(cc.getString("sound")))
                 : std::nullopt;
    std::vector<int> playerIds;
    playerIds.reserve(players.size());
    for (const ServerPlayer *p : players) {
      if (p)
        playerIds.push_back(p->id);
    }
    const int affected =
        ctx.stopSound
            ? ctx.stopSound(playerIds,
                            soundId ? std::optional<std::string_view>(*soundId)
                                    : std::nullopt,
                            sourceId)
            : static_cast<int>(players.size());
    if (sourceName.has_value()) {
      if (soundId.has_value()) {
        src.success("commands.stopsound.success.source.sound",
                    {*soundId, *sourceName}, true);
      } else {
        src.success("commands.stopsound.success.source.any", {*sourceName},
                    true);
      }
    } else if (soundId.has_value()) {
      src.success("commands.stopsound.success.sourceless.sound", {*soundId},
                  true);
    } else {
      src.success("commands.stopsound.success.sourceless.any", {}, true);
    }
    return affected;
  };

  ArgumentBuilder targetNode =
      argument("targets", Node::ArgumentKind::Players)
          .executes([runStop](const Context &ctx, Source &src,
                              const CommandContext &cc) -> int {
            return runStop(ctx, src, cc, std::nullopt, std::nullopt, false);
          })
          .then(literal("*").then(
              argument("sound", Node::ArgumentKind::Identifier)
                  .executes([runStop](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                    return runStop(ctx, src, cc, std::nullopt, std::nullopt,
                                   true);
                  })));

  for (const auto &[sourceName, sourceEnum] : kSources) {
    const std::string nameCopy(sourceName);
    const std::uint8_t idCopy = static_cast<std::uint8_t>(sourceEnum);
    targetNode.then(
        literal(nameCopy)
            .executes([runStop, nameCopy, idCopy](
                          const Context &ctx, Source &src,
                          const CommandContext &cc) -> int {
              return runStop(ctx, src, cc, nameCopy, idCopy, false);
            })
            .then(argument("sound", Node::ArgumentKind::Identifier)
                      .executes([runStop, nameCopy, idCopy](
                                    const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
                        return runStop(ctx, src, cc, nameCopy, idCopy, true);
                      })));
  }

  dispatcher.registerCommand(
      literal("stopsound").requiresPermission(2).then(std::move(targetNode)));
}

// ---------------------------------------------------------------------------
// 16. /version
// ---------------------------------------------------------------------------

void registerVersionCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("version").requiresPermission(2).executes(
          [](const Context &, Source &src, const CommandContext &) -> int {
            src.success("commands.version.header", {}, false);
            src.success("commands.version.id", {"26.1"}, false);
            src.success("commands.version.name", {"TuffMC 26.1"}, false);
            src.success("commands.version.data", {"4786"}, false);
            src.success("commands.version.series", {"main"}, false);
            src.success("commands.version.protocol", {"775", "0x307"}, false);
            src.success("commands.version.stable.yes", {}, false);
            return 1;
          }));
}

// ---------------------------------------------------------------------------
// 17. /transfer
// ---------------------------------------------------------------------------

void registerTransferCommand(Dispatcher &dispatcher) {
  auto runTransfer = [](const Context &ctx, Source &src,
                        const std::string &hostname, int port,
                        const std::vector<ServerPlayer *> &players) -> int {
    if (players.empty()) {
      src.failure("commands.transfer.error.no_players");
      return 0;
    }
    std::vector<int> ids;
    ids.reserve(players.size());
    for (const ServerPlayer *p : players) {
      if (p)
        ids.push_back(p->id);
    }
    const int affected = ctx.transferPlayer
                             ? ctx.transferPlayer(ids, hostname, port)
                             : static_cast<int>(ids.size());
    if (players.size() == 1 && players.front()) {
      src.success("commands.transfer.success.single",
                  {players.front()->username, hostname, std::to_string(port)},
                  true);
    } else {
      src.success("commands.transfer.success.multiple",
                  {std::to_string(affected), hostname, std::to_string(port)},
                  true);
    }
    return affected;
  };

  dispatcher.registerCommand(
      literal("transfer")
          .requiresPermission(3)
          .then(
              argument("hostname", Node::ArgumentKind::StringQuotable)
                  .executes([runTransfer](const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                    auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
                    if (!sp) {
                      src.failure("permissions.requires.player");
                      return 0;
                    }
                    return runTransfer(ctx, src, cc.getString("hostname"),
                                       25565, {sp});
                  })
                  .then(
                      argument("port", Node::ArgumentKind::Integer)
                          .bounds(1.0, 65535.0)
                          .executes([runTransfer](
                                        const Context &ctx, Source &src,
                                        const CommandContext &cc) -> int {
                            auto *sp = dynamic_cast<ServerPlayer *>(src.entity);
                            if (!sp) {
                              src.failure("permissions.requires.player");
                              return 0;
                            }
                            return runTransfer(ctx, src,
                                               cc.getString("hostname"),
                                               cc.getInt("port"), {sp});
                          })
                          .then(argument("players", Node::ArgumentKind::Players)
                                    .executes([runTransfer](
                                                  const Context &ctx,
                                                  Source &src,
                                                  const CommandContext &cc)
                                                  -> int {
                                      return runTransfer(
                                          ctx, src, cc.getString("hostname"),
                                          cc.getInt("port"),
                                          cc.getSelector("players").findPlayers(
                                              ctx, src));
                                    })))));
}

// ---------------------------------------------------------------------------
// 18. /fetchprofile
// ---------------------------------------------------------------------------

namespace {

std::string formatEntityUuidCanonical(const std::array<std::int32_t, 4> &w) {
  std::uint32_t w0 = static_cast<std::uint32_t>(w[0]);
  std::uint32_t w1 = static_cast<std::uint32_t>(w[1]);
  std::uint32_t w2 = static_cast<std::uint32_t>(w[2]);
  std::uint32_t w3 = static_cast<std::uint32_t>(w[3]);
  char buf[40];
  std::snprintf(buf, sizeof(buf),
                "%08x-%04x-%04x-%04x-%04x%08x",
                w0,
                (w1 >> 16) & 0xffffu,
                w1 & 0xffffu,
                (w2 >> 16) & 0xffffu,
                w2 & 0xffffu,
                w3);
  return std::string(buf);
}

const ServerPlayer *findOnlinePlayerByName(const Context &ctx, const Source &src,
                                           std::string_view name) {
  auto scan = [&](const World *w) -> const ServerPlayer * {
    if (!w)
      return nullptr;
    for (const auto &ent : w->entities) {
      if (ent && ent->isPlayer() && !ent->isRemoved()) {
        const auto *sp = static_cast<const ServerPlayer *>(ent.get());
        if (sp->username == name)
          return sp;
      }
    }
    return nullptr;
  };
  if (const auto *hit = scan(resolveWorld(ctx, src)))
    return hit;
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world) {
        if (const auto *hit = scan(lvl->world.get()))
          return hit;
      }
    }
  }
  return nullptr;
}

const ServerPlayer *
findOnlinePlayerByUuid(const Context &ctx, const Source &src,
                       const std::array<std::int32_t, 4> &words) {
  auto scan = [&](const World *w) -> const ServerPlayer * {
    if (!w)
      return nullptr;
    for (const auto &ent : w->entities) {
      if (ent && ent->isPlayer() && !ent->isRemoved() && ent->uuid == words) {
        return static_cast<const ServerPlayer *>(ent.get());
      }
    }
    return nullptr;
  };
  if (const auto *hit = scan(resolveWorld(ctx, src)))
    return hit;
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && lvl->world) {
        if (const auto *hit = scan(lvl->world.get()))
          return hit;
      }
    }
  }
  return nullptr;
}

std::optional<std::uint32_t> chatColorNameToRgb(std::string_view name) noexcept {
  struct ColorPair {
    std::string_view name;
    std::uint32_t rgb;
  };
  static constexpr std::array<ColorPair, 16> kColors{{
      {"black", 0x000000},
      {"dark_blue", 0x0000AA},
      {"dark_green", 0x00AA00},
      {"dark_aqua", 0x00AAAA},
      {"dark_red", 0xAA0000},
      {"dark_purple", 0xAA00AA},
      {"gold", 0xFFAA00},
      {"gray", 0xAAAAAA},
      {"dark_gray", 0x555555},
      {"blue", 0x5555FF},
      {"green", 0x55FF55},
      {"aqua", 0x55FFFF},
      {"red", 0xFF5555},
      {"light_purple", 0xFF55FF},
      {"yellow", 0xFFFF55},
      {"white", 0xFFFFFF},
  }};
  for (const auto &c : kColors) {
    if (c.name == name)
      return c.rgb;
  }
  return std::nullopt;
}

std::optional<std::uint32_t> parseHexColorArg(std::string_view raw) noexcept {
  auto hexDigit = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
      return 10 + (c - 'A');
    return -1;
  };
  if (raw.size() == 3) {
    const int r = hexDigit(raw[0]);
    const int g = hexDigit(raw[1]);
    const int b = hexDigit(raw[2]);
    if (r < 0 || g < 0 || b < 0)
      return std::nullopt;
    return static_cast<std::uint32_t>(((r * 17) << 16) | ((g * 17) << 8) |
                                      (b * 17));
  }
  if (raw.size() == 6) {
    std::uint32_t rgb = 0;
    for (char c : raw) {
      const int d = hexDigit(c);
      if (d < 0)
        return std::nullopt;
      rgb = (rgb << 4) | static_cast<std::uint32_t>(d);
    }
    return rgb;
  }
  return std::nullopt;
}

Context::WaypointIcon readEntityWaypointIcon(const Entity &e) {
  Context::WaypointIcon icon;
  if (!e.extraNbt || !e.extraNbt->isCompound())
    return icon;
  const nbt::Tag *tag = e.extraNbt->get("locator_bar_icon");
  if (!tag || !tag->isCompound())
    return icon;
  if (const nbt::Tag *styleTag = tag->get("style");
      styleTag && styleTag->isString()) {
    icon.style = styleTag->asString();
  }
  if (const nbt::Tag *colorTag = tag->get("color");
      colorTag && colorTag->isInt()) {
    icon.color =
        static_cast<std::uint32_t>(colorTag->asNumber()) & 0xFFFFFFu;
  }
  return icon;
}

void writeEntityWaypointIcon(Entity &e, const Context::WaypointIcon &icon) {
  if (!icon.hasData()) {
    if (e.extraNbt && e.extraNbt->isCompound())
      e.extraNbt->erase("locator_bar_icon");
    return;
  }
  if (!e.extraNbt || !e.extraNbt->isCompound())
    e.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("style", nbt::Tag::makeString(icon.style));
  if (icon.color.has_value()) {
    tag.put("color",
            nbt::Tag::makeInt(static_cast<std::int32_t>(*icon.color & 0xFFFFFFu)));
  }
  e.extraNbt->put("locator_bar_icon", std::move(tag));
}

bool isUuidLiveInContext(const Context &ctx, const Source &src,
                         const std::array<std::int32_t, 4> &uuid) {
  auto hasInWorld = [&](const World *w) -> bool {
    if (!w)
      return false;
    for (const auto &ent : w->entities) {
      if (ent && !ent->isRemoved() && ent->uuid == uuid)
        return true;
    }
    return false;
  };
  if (ctx.worlds) {
    for (const auto &lvl : ctx.worlds->levels()) {
      if (lvl && hasInWorld(lvl->world.get()))
        return true;
    }
    return false;
  }
  return hasInWorld(resolveWorld(ctx, src));
}

void pruneOwnedWaypointIcons(const Context &ctx, const Source &src) {
  if (!ctx.ownedWaypointIcons || ctx.ownedWaypointIcons->empty())
    return;
  for (auto it = ctx.ownedWaypointIcons->begin();
       it != ctx.ownedWaypointIcons->end();) {
    if (!isUuidLiveInContext(ctx, src, it->first)) {
      it = ctx.ownedWaypointIcons->erase(it);
    } else {
      ++it;
    }
  }
}

bool isWaypointTransmitter(const Entity &e) {
  if (e.isRemoved() || !e.isLiving())
    return false;
  const auto &living = static_cast<const LivingEntity &>(e);
  const auto *inst =
      living.attributes().getInstance(AttributeId::WaypointTransmitRange);
  return inst != nullptr && inst->getValue() > 0.0;
}

} // namespace

void registerFetchProfileCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("fetchprofile")
          .requiresPermission(2)
          .then(literal("name").then(
              argument("name", Node::ArgumentKind::StringGreedy)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const std::string &name = cc.getString("name");
                    if (ctx.fetchProfile) {
                      return ctx.fetchProfile(src, name, false) ? 1 : 0;
                    }
                    if (const ServerPlayer *sp =
                            findOnlinePlayerByName(ctx, src, name)) {
                      src.success("commands.fetchprofile.name.success",
                                  {sp->username,
                                   formatEntityUuidCanonical(sp->uuid)},
                                  false);
                      return 1;
                    }
                    src.failure("commands.fetchprofile.name.failure", {name});
                    return 0;
                  })))
          .then(literal("id").then(
              argument("id", Node::ArgumentKind::Uuid)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const UuidValue &uuid = cc.getUuid("id");
                    if (ctx.fetchProfile) {
                      return ctx.fetchProfile(src, uuid.canonical, true) ? 1
                                                                         : 0;
                    }
                    if (const ServerPlayer *sp =
                            findOnlinePlayerByUuid(ctx, src, uuid.words)) {
                      src.success("commands.fetchprofile.id.success",
                                  {uuid.canonical, sp->username}, false);
                      return 1;
                    }
                    src.failure("commands.fetchprofile.id.failure",
                                {uuid.canonical});
                    return 0;
                  })))
          .then(literal("entity").then(
              argument("entity", Node::ArgumentKind::EntitySingle)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    CommandSyntaxError err;
                    Entity *ent = cc.getSelector("entity")
                                      .findSingleEntity(ctx, src, &err);
                    if (!ent) {
                      src.failure(err.key.empty()
                                      ? "argument.entity.notfound.entity"
                                      : err.key,
                                  err.args);
                      return 0;
                    }
                    if (!ent->isPlayer()) {
                      src.failure("commands.fetchprofile.no_profile",
                                  {cmdEntityDisplayName(*ent)});
                      return 0;
                    }
                    const auto &sp = static_cast<const ServerPlayer &>(*ent);
                    src.success("commands.fetchprofile.entity.success",
                                {sp.username,
                                 formatEntityUuidCanonical(sp.uuid)},
                                false);
                    return 1;
                  }))));
}

// ---------------------------------------------------------------------------
// 19. /waypoint
// ---------------------------------------------------------------------------

void registerWaypointCommand(Dispatcher &dispatcher) {
  auto mutateWaypoint = [](const Context &ctx, Source &src,
                           const CommandContext &cc, auto mutator) -> bool {
    CommandSyntaxError err;
    Entity *ent =
        cc.getSelector("waypoint").findSingleEntity(ctx, src, &err);
    if (!ent) {
      src.failure(err.key.empty() ? "argument.entity.notfound.entity"
                                  : err.key,
                  err.args);
      return false;
    }
    if (!isWaypointTransmitter(*ent)) {
      src.failure("argument.waypoint.invalid");
      return false;
    }
    pruneOwnedWaypointIcons(ctx, src);
    // Entity extraNbt["locator_bar_icon"] is the single mutable source of truth:
    // external/owned maps are strictly updated as read-only mirrors so a stale
    // context cache can never resurrect a reset made by another context or
    // overwrite entity state.
    Context::WaypointIcon iconCopy = readEntityWaypointIcon(*ent);
    mutator(iconCopy);
    writeEntityWaypointIcon(*ent, iconCopy);
    if (ctx.waypointIcons) {
      if (iconCopy.hasData()) {
        (*ctx.waypointIcons)[ent->uuid] = iconCopy;
      } else {
        ctx.waypointIcons->erase(ent->uuid);
      }
    }
    if (ctx.ownedWaypointIcons) {
      if (iconCopy.hasData()) {
        (*ctx.ownedWaypointIcons)[ent->uuid] = iconCopy;
      } else {
        ctx.ownedWaypointIcons->erase(ent->uuid);
      }
    }
    if (ctx.waypointChanged)
      ctx.waypointChanged(*ent, iconCopy);
    return true;
  };

  dispatcher.registerCommand(
      literal("waypoint")
          .requiresPermission(2)
          .then(literal("list").executes([](const Context &ctx, Source &src,
                                            const CommandContext &) -> int {
            pruneOwnedWaypointIcons(ctx, src);
            World *w = resolveWorld(ctx, src);
            if (!w)
              return 0;
            std::vector<std::string> names;
            for (const auto &ent : w->entities) {
              if (ent && isWaypointTransmitter(*ent))
                names.push_back(cmdEntityDisplayName(*ent));
            }
            if (names.empty()) {
              src.success("commands.waypoint.list.empty", {w->dimensionId()},
                          false);
              return 0;
            }
            std::string joined;
            for (std::size_t i = 0; i < names.size(); ++i) {
              if (i > 0)
                joined += ", ";
              joined += names[i];
            }
            src.success("commands.waypoint.list.success",
                        {std::to_string(names.size()), w->dimensionId(), joined},
                        false);
            return static_cast<int>(names.size());
          }))
          .then(
              literal("modify")
                  .then(
                      argument("waypoint", Node::ArgumentKind::EntitySingle)
                          .then(
                              literal("color")
                                  .then(literal("reset").executes(
                                      [mutateWaypoint](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                                        if (!mutateWaypoint(
                                                ctx, src, cc,
                                                [](Context::WaypointIcon &ic) {
                                                  ic.color.reset();
                                                })) {
                                          return 0;
                                        }
                                        src.success(
                                            "commands.waypoint.modify.color.reset",
                                            {}, false);
                                        return 0;
                                      }))
                                  .then(
                                      literal("hex").then(
                                          argument("color",
                                                   Node::ArgumentKind::StringWord)
                                              .executes([mutateWaypoint](
                                                            const Context &ctx,
                                                            Source &src,
                                                            const CommandContext
                                                                &cc) -> int {
                                                const auto rgb =
                                                    parseHexColorArg(
                                                        cc.getString("color"));
                                                if (!rgb) {
                                                  src.failure(
                                                      "argument.hexcolor.invalid");
                                                  return 0;
                                                }
                                                if (!mutateWaypoint(
                                                        ctx, src, cc,
                                                        [rgb](
                                                            Context::WaypointIcon
                                                                &ic) {
                                                          ic.color = *rgb;
                                                        })) {
                                                  return 0;
                                                }
                                                char hexBuf[8];
                                                std::snprintf(hexBuf,
                                                              sizeof(hexBuf),
                                                              "%06X", *rgb);
                                                src.success(
                                                    "commands.waypoint.modify.color",
                                                    {std::string(hexBuf)},
                                                    false);
                                                return 0;
                                              })))
                                  .then(
                                      argument("color",
                                               Node::ArgumentKind::Color)
                                          .executes([mutateWaypoint](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            const std::string &cname =
                                                cc.getString("color");
                                            const auto rgb =
                                                chatColorNameToRgb(cname);
                                            if (!rgb) {
                                              src.failure(
                                                  "argument.color.invalid",
                                                  {cname});
                                              return 0;
                                            }
                                            if (!mutateWaypoint(
                                                    ctx, src, cc,
                                                    [rgb](
                                                        Context::WaypointIcon
                                                            &ic) {
                                                      ic.color = *rgb;
                                                    })) {
                                              return 0;
                                            }
                                            src.success(
                                                "commands.waypoint.modify.color",
                                                {cname}, false);
                                            return 0;
                                          })))
                          .then(
                              literal("style")
                                  .then(literal("reset").executes(
                                      [mutateWaypoint](
                                          const Context &ctx, Source &src,
                                          const CommandContext &cc) -> int {
                                        if (!mutateWaypoint(
                                                ctx, src, cc,
                                                [](Context::WaypointIcon &ic) {
                                                  ic.style = "minecraft:default";
                                                })) {
                                          return 0;
                                        }
                                        src.success(
                                            "commands.waypoint.modify.style",
                                            {}, false);
                                        return 0;
                                      }))
                                  .then(literal("set").then(
                                      argument("style",
                                               Node::ArgumentKind::Identifier)
                                          .executes([mutateWaypoint](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext
                                                            &cc) -> int {
                                            const std::string styleId =
                                                normalizeResourceId(
                                                    cc.getString("style"));
                                            if (!mutateWaypoint(
                                                    ctx, src, cc,
                                                    [&styleId](
                                                        Context::WaypointIcon
                                                            &ic) {
                                                      ic.style = styleId;
                                                    })) {
                                              return 0;
                                            }
                                            src.success(
                                                "commands.waypoint.modify.style",
                                                {}, false);
                                            return 0;
                                          })))))));
}

// ---------------------------------------------------------------------------
// 20. /dialog
// ---------------------------------------------------------------------------

void registerDialogCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("dialog")
          .requiresPermission(2)
          .then(literal("show").then(
              argument("targets", Node::ArgumentKind::Players)
                  .then(argument("dialog", Node::ArgumentKind::StringGreedy)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cc) -> int {
                              const auto players =
                                  cc.getSelector("targets").findPlayers(ctx,
                                                                        src);
                              if (players.empty()) {
                                src.failure("argument.entity.notfound.player");
                                return 0;
                              }
                              std::vector<int> ids;
                              ids.reserve(players.size());
                              for (const ServerPlayer *p : players) {
                                if (p)
                                  ids.push_back(p->id);
                              }
                              const std::string &dialogSpec =
                                  cc.getString("dialog");
                              const int count =
                                  ctx.showDialog
                                      ? ctx.showDialog(ids, dialogSpec)
                                      : static_cast<int>(ids.size());
                              if (players.size() == 1 && players.front()) {
                                src.success("commands.dialog.show.single",
                                            {players.front()->username}, true);
                              } else {
                                src.success("commands.dialog.show.multiple",
                                            {std::to_string(count)}, true);
                              }
                              return count;
                            }))))
          .then(literal("clear").then(
              argument("targets", Node::ArgumentKind::Players)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cc) -> int {
                    const auto players =
                        cc.getSelector("targets").findPlayers(ctx, src);
                    if (players.empty()) {
                      src.failure("argument.entity.notfound.player");
                      return 0;
                    }
                    std::vector<int> ids;
                    ids.reserve(players.size());
                    for (const ServerPlayer *p : players) {
                      if (p)
                        ids.push_back(p->id);
                    }
                    const int count = ctx.clearDialog
                                          ? ctx.clearDialog(ids)
                                          : static_cast<int>(ids.size());
                    if (players.size() == 1 && players.front()) {
                      src.success("commands.dialog.clear.single",
                                  {players.front()->username}, true);
                    } else {
                      src.success("commands.dialog.clear.multiple",
                                  {std::to_string(count)}, true);
                    }
                    return count;
                  }))));
}

} // namespace tuff::command
