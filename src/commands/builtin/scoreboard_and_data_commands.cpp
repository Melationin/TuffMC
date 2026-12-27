#include "commands/builtin/scoreboard_data_internal.hpp"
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
namespace sb_detail {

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

} // namespace sb_detail

using namespace sb_detail;

namespace {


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
      world->setBlockEntity(be);
      // BlockDataAccessor.setData calls setChanged before the client update.
      // Container mutation also wakes listeners and already notifies comparators.
      if (auto *container = blockEntityCast<ContainerBlockEntity>(be.get())) {
        container->setChanged(*world);
      } else {
        if (desc.notifyMutation)
          desc.notifyMutation(*world, blockPos);
        world->updateNeighbourForOutputSignal(blockPos, state.block());
      }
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
  case Node::ArgumentKind::ResourceKey:
  case Node::ArgumentKind::LootTable: {
    auto id = reader.readIdentifier(&err);
    if (!id)
      return false;
    if (!node.resourceValues.empty() && !node.resourceValues.contains(*id)) {
      reader.setCursor(start);
      return false;
    }
    break;
  }
  case Node::ArgumentKind::ResourceOrTag:
  case Node::ArgumentKind::ResourceOrTagKey: {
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
    std::vector<const ResolvedAdvancement *> queue{start};
    for (std::size_t qi = 0; qi < queue.size(); ++qi) {
      const std::string &parentId = queue[qi]->id;
      for (const auto &[_, cand] : all) {
        if (cand.parent && *cand.parent == parentId) {
          if (visited.insert(cand.id).second) {
            out.push_back(&cand);
            queue.push_back(&cand);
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
        const Vec3 previous = e->position;
        e->setPos(dest);
        e->oldPosition = dest;
        w->synchronizeEntityAfterMove(*e, previous);
        if (auto *item = dynamic_cast<ItemEntity *>(e))
          item->afterTeleport(*w);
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
      auto *live = ctx.playerAdvancements ? ctx.playerAdvancements(*p) : nullptr;
      for (const ResolvedAdvancement *def : nodes) {
        if (live && ctx.advancementRegistry && ctx.advancementRegistry->get(def->id)) {
          const auto &registry = *ctx.advancementRegistry;
          if (criterion)
            changedTotal += grant ? live->grantCriterion(registry, def->id, *criterion)
                                  : live->revokeCriterion(registry, def->id, *criterion);
          else
            changedTotal += grant ? live->grantAdvancement(registry, def->id)
                                  : live->revokeAdvancement(registry, def->id);
          continue;
        }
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


} // namespace tuff::command
