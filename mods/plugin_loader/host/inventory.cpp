#include "inventory.hpp"
#include "game.hpp"
#ifdef TUFF_INVENTORY_FIXTURE
#include "../tests/inventory_access.hpp"
#else
#include "access.hpp"
#endif
#include "network/container_menu/menu_internal.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/vehicle/vehicle.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/world_border.hpp"
#include <cstring>
#include <limits>
#include <map>
#include <tuple>

namespace tuff::plugin {
namespace {
using nbt::Tag;
constexpr uint32_t patchLimit = 1u << 20;
constexpr auto dataKey = "minecraft:custom_data";
constexpr auto pluginKey = "tuff:plugin_data";

TpStatus decode(const TpItemStack *input, ItemStack &result) {
  if (!input || input->id.size > 256 || input->components.size > patchLimit ||
      (input->id.size && !input->id.data) ||
      (input->components.size && !input->components.data))
    return TP_INVALID;
  if (!input->count) {
    result = {};
    return input->id.size || input->components.size ? TP_INVALID : TP_OK;
  }
  if (!input->id.size || input->count > 99)
    return TP_INVALID;
  const std::string_view id(input->id.data, input->id.size);
  auto tag = Tag::makeCompound();
  tag.put("id", Tag::makeString(id));
  tag.put("count", Tag::makeInt(input->count));
  try {
    if (input->components.size) {
      auto patch = nbt::readNetworkAny(
          {reinterpret_cast<const uint8_t *>(input->components.data), input->components.size},
          nullptr, nbt::kDefaultNetworkQuotaBytes, 64);
      if (!patch.isCompound())
        return TP_INVALID;
      if (auto *data = patch.get(dataKey); data && !data->isCompound())
        return TP_INVALID;
      if (!patch.asCompound().empty())
        tag.put("components", std::move(patch));
    }
    auto item = decodeItemStackNbt(tag);
    if (!item || item->empty() || item->id() != id || id == "minecraft:air" ||
        item->count > item->maxStackSize() ||
        (item->maxStackSize() > 1 && item->maxDamage() > 0))
      return TP_INVALID;
    // Some codecs normalize defaults, drop transient fields or accept a
    // different numeric width. Do not present a lossy conversion as success.
    if (encodeItemStackNbt(*item) != tag)
      return TP_UNSUPPORTED;
    result = std::move(*item);
    return TP_OK;
  } catch (const nbt::Error &) {
    return TP_INVALID;
  }
}

TpStatus output(const ItemStack &item, TpItemStack *out, char *buf, uint32_t *cap) {
  if (!out || !cap)
    return TP_INVALID;
  if (item.empty()) {
    *cap = 0;
    *out = {};
    return TP_OK;
  }
  const auto id = item.id();
  auto tag = encodeItemStackNbt(item);
  std::vector<uint8_t> bytes;
  if (auto *patch = tag.get("components"))
    bytes = nbt::writeNetworkAny(*patch);
  if (bytes.size() > patchLimit || id.size() > 256)
    return TP_UNSUPPORTED;
  TpItemStack value{borrow(id),
                    {reinterpret_cast<const char *>(bytes.data()), uint32_t(bytes.size())},
                    uint32_t(item.count), uint32_t(item.maxStackSize())};
  ItemStack roundTrip;
  if (decode(&value, roundTrip) != TP_OK || roundTrip != item)
    return TP_UNSUPPORTED;
  const auto available = *cap;
  *cap = uint32_t(id.size() + bytes.size());
  if (!buf || available < *cap)
    return TP_SHORT;
  std::memcpy(buf, id.data(), id.size());
  value.id.data = buf;
  if (!bytes.empty())
    std::memcpy(buf + id.size(), bytes.data(), bytes.size());
  value.components.data = buf + id.size();
  *out = value;
  return TP_OK;
}

TpStatus TP_CALL inspect(void *ctx, const TpItemStack *in, TpItemStack *out,
                         char *buf, uint32_t *cap) {
  return access(ctx, false, [&](Game &, const std::string &) -> TpStatus {
    ItemStack item;
    if (auto rc = decode(in, item); rc != TP_OK)
      return rc;
    return output(item, out, buf, cap);
  });
}

TpStatus TP_CALL similar(void *ctx, const TpItemStack *a, const TpItemStack *b,
                         uint32_t *equal) {
  return access(ctx, false, [&](Game &, const std::string &) -> TpStatus {
    if (!equal)
      return TP_INVALID;
    ItemStack left, right;
    if (auto rc = decode(a, left); rc != TP_OK)
      return rc;
    if (auto rc = decode(b, right); rc != TP_OK)
      return rc;
    *equal = left.isSameItemSameComponents(right);
    return TP_OK;
  });
}

bool validKey(TpString key) {
  return key.data && key.size && key.size <= 64 &&
         std::string_view(key.data, key.size).find_first_not_of(
             "abcdefghijklmnopqrstuvwxyz0123456789._-/") == std::string_view::npos;
}

TpStatus TP_CALL dataGet(void *ctx, const TpItemStack *in, TpString key,
                         char *buf, uint32_t *cap) {
  return access(ctx, false, [&](Game &, const std::string &plugin) -> TpStatus {
    if (!cap || !validKey(key))
      return TP_INVALID;
    ItemStack item;
    if (auto rc = decode(in, item); rc != TP_OK)
      return rc;
    auto tag = encodeItemStackNbt(item);
    const Tag *node = &tag;
    for (std::string_view name : std::array<std::string_view, 5>{
             "components", dataKey, pluginKey, plugin, {key.data, key.size}}) {
      if (!node->isCompound())
        return TP_CONFLICT;
      node = node->get(name);
      if (!node)
        return TP_NOT_LOADED;
    }
    if (!node->isByteArray())
      return TP_CONFLICT;
    const auto &bytes = node->asBytes();
    const auto available = *cap;
    *cap = uint32_t(bytes.size());
    if (!bytes.empty()) {
      if (!buf || available < *cap)
        return TP_SHORT;
      std::memcpy(buf, bytes.data(), bytes.size());
    }
    return TP_OK;
  });
}

TpStatus TP_CALL dataSet(void *ctx, const TpItemStack *in, TpString key,
                         const TpString *value, TpItemStack *out, char *buf, uint32_t *cap) {
  // Pure value transformation. The caller commits via a slot replacement.
  return access(ctx, false, [&](Game &, const std::string &plugin) -> TpStatus {
    if (!validKey(key) || !out || !cap ||
        (value && (value->size > 65536 || (value->size && !value->data))))
      return TP_INVALID;
    ItemStack item;
    if (auto rc = decode(in, item); rc != TP_OK)
      return rc;
    if (item.empty())
      return TP_INVALID;
    auto tag = encodeItemStackNbt(item);
    const std::array<std::string_view, 4> path{"components", dataKey, pluginKey, plugin};
    std::array<Tag *, 5> nodes{&tag};
    for (size_t i = 0; i < path.size(); ++i) {
      auto *child = nodes[i]->get(path[i]);
      if (!child) {
        if (!value)
          return output(item, out, buf, cap);
        if (i == 1 && nodes[i]->contains("!minecraft:custom_data"))
          return TP_CONFLICT;
        child = &nodes[i]->put(std::string(path[i]), Tag::makeCompound());
      }
      if (!child->isCompound())
        return TP_CONFLICT;
      nodes[i + 1] = child;
    }
    const std::string name(key.data, key.size);
    auto &space = *nodes.back();
    if (auto *v = space.get(name); v && !v->isByteArray())
      return TP_CONFLICT;
    if (value) {
      std::vector<int8_t> bytes(value->size);
      if (value->size)
        std::memcpy(bytes.data(), value->data, value->size);
      space.put(name, Tag::makeByteArray(std::move(bytes)));
    } else if (space.erase(name)) {
      for (size_t i = path.size(); i && nodes[i]->asCompound().empty(); --i)
        nodes[i - 1]->erase(path[i - 1]);
    }
    auto changed = decodeItemStackNbt(tag);
    if (!changed || encodeItemStackNbt(*changed) != tag)
      return TP_UNSUPPORTED;
    return output(*changed, out, buf, cap);
  });
}

TpStatus replacement(const ItemStack &actual, const TpItemStack *expected,
                     const TpItemStack *next, ItemStack &after) {
  ItemStack before;
  if (auto rc = decode(expected, before); rc != TP_OK)
    return rc;
  if (actual != before || encodeItemStackNbt(actual) != encodeItemStackNbt(before))
    return TP_CONFLICT;
  return decode(next, after);
}

thread_local const net::Registry *inventoryRegistry = nullptr;

// Fail before mutation for patches without a protocol 775 representation.
template<class Encode>
TpStatus checkWire(const ItemStack &next, Encode encode, bool basicOnly = false) {
  if (next.empty())
    return TP_OK;
  const auto tag = encodeItemStackNbt(next);
  if (auto *patch = tag.get("components")) {
    for (const auto &[key, value] : patch->asCompound()) {
      std::string_view name = key;
      if (name.starts_with('!'))
        name.remove_prefix(1);
      auto id = net::dataComponentIdByName(name);
      if (!id || !net::isComponentWireSupported(*id))
        return TP_UNSUPPORTED;
      // Minimal hosts without ProtocolData cannot validate registry references.
      if (basicOnly && name != dataKey && name != "minecraft:max_stack_size")
        return TP_UNSUPPORTED;
    }
  }
  try {
    net::Writer check;
    encode(check);
  } catch (const net::ProtocolError &) {
    return TP_UNSUPPORTED;
  }
  return TP_OK;
}

// Same-coordinate replacement may reset modCount to the very same value.
// Track ownership (including allocator reuse) only for the current world tick.
struct ContainerIdentities {
  int64_t tick = 0;
  using Weak = std::weak_ptr<ContainerBlockEntity>;
  std::map<Weak, uint64_t, std::owner_less<Weak>> entries;

  uint64_t identify(const std::shared_ptr<ContainerBlockEntity> &entity) {
    if (!entity)
      return 0;
    static thread_local uint64_t next = 1;
    auto [it, inserted] = entries.try_emplace(Weak{entity}, next);
    if (inserted)
      ++next;
    return it->second;
  }
};

TpStatus describeContainer(World &world, TpHandle handle, TpWorldPos where,
                           ResolvedContainerView &storage, TpContainerView &out) {
  const Pos pos{where.x, where.y, where.z};
  auto check = [&](Pos p) -> TpStatus {
    if (p.x < -30000000 || p.x >= 30000000 || p.z < -30000000 || p.z >= 30000000 ||
        p.y < world.minY() || p.y >= world.maxY())
      return TP_INVALID;
    return world.isLoaded(p) ? TP_OK : TP_NOT_LOADED;
  };
  if (auto rc = check(pos); rc != TP_OK)
    return rc;
  const auto state = world.getBlock(pos);
  const auto type = blockEntityTypeForBlock(state);
  uint32_t kind;
  switch (type) {
  case BlockEntityType::Chest: kind = TP_STORAGE_CHEST; break;
  case BlockEntityType::TrappedChest: kind = TP_STORAGE_TRAPPED_CHEST; break;
  case BlockEntityType::Barrel: kind = TP_STORAGE_BARREL; break;
  case BlockEntityType::Hopper: kind = TP_STORAGE_HOPPER; break;
  default: return TP_UNSUPPORTED;
  }
  const bool paired = isAnyChestBlock(state) && state.getView("type", "single") != "single";
  const Pos other = paired ? chestConnectedBlockPos(pos, state) : pos;
  if (paired) {
    if (auto rc = check(other); rc != TP_OK)
      return rc;
  }
  storage = resolveContainerView(world, pos, true, false);
  if (!storage.valid() || bool(storage.second) != paired)
    return TP_STALE;
  const bool left = paired && state.getView("type") == "left";
  auto validate = [&](const ContainerBlockEntity &c, Pos expected) -> TpStatus {
    if (c.removed || c.pos != expected || c.type != type ||
        c.containerSize() != (kind == TP_STORAGE_HOPPER ? 5 : 27))
      return TP_STALE;
    return c.lootTable ? TP_UNSUPPORTED : TP_OK;
  };
  if (auto rc = validate(*storage.first, left ? other : pos); rc != TP_OK)
    return rc;
  if (paired) {
    if (auto rc = validate(*storage.second, left ? pos : other); rc != TP_OK)
      return rc;
  }
  static thread_local std::map<uint32_t, ContainerIdentities> worlds;
  auto &ids = worlds[handle.slot];
  if (ids.tick != world.gameTime()) {
    ids.entries.clear();
    ids.tick = world.gameTime();
  }
  out = {handle, where, kind, uint32_t(storage.size()), ids.tick,
         ids.identify(storage.first), ids.identify(storage.second),
         storage.first->modCount, storage.second ? storage.second->modCount : 0};
  return TP_OK;
}

TpStatus TP_CALL containerView(void *ctx, TpHandle handle, TpWorldPos pos, TpContainerView *out) {
  return access(ctx, false, [&](Game &game, const std::string &) -> TpStatus {
    if (!out)
      return TP_INVALID;
    auto *world = game.world(handle);
    ResolvedContainerView storage;
    return world ? describeContainer(*world, handle, pos, storage, *out) : TP_STALE;
  });
}

auto revision(const TpContainerView &v) {
  return std::tie(v.tick, v.kind, v.slots, v.first_identity, v.second_identity,
                  v.first_revision, v.second_revision);
}

template<class Fn>
TpStatus withContainer(Game &game, const TpContainerView &v, uint32_t slot, Fn fn) {
  auto *world = game.world(v.world);
  if (!world || v.tick != world->gameTime())
    return TP_STALE;
  ResolvedContainerView storage;
  TpContainerView now{};
  if (auto rc = describeContainer(*world, v.world, v.pos, storage, now); rc != TP_OK)
    return rc == TP_UNSUPPORTED ? TP_STALE : rc;
  if (revision(v) != revision(now))
    return TP_STALE;
  if (slot >= now.slots)
    return TP_INVALID;
  return fn(*world, storage);
}

TpStatus TP_CALL containerRead(void *ctx, const TpContainerView *v, uint32_t slot,
                               TpItemStack *out, char *buf, uint32_t *cap) {
  return access(ctx, false, [&](Game &game, const std::string &) -> TpStatus {
    if (!v || !out || !cap)
      return TP_INVALID;
    return withContainer(game, *v, slot, [&](World &, ResolvedContainerView &storage) {
      return output(storage.getItem(slot), out, buf, cap);
    });
  });
}

TpStatus TP_CALL containerReplace(void *ctx, const TpContainerView *v, uint32_t slot,
                                  const TpItemStack *expected, const TpItemStack *next) {
  return access(ctx, true, [&](Game &game, const std::string &) -> TpStatus {
    if (!v || !expected || !next)
      return TP_INVALID;
    return withContainer(game, *v, slot, [&](World &world, ResolvedContainerView &storage) -> TpStatus {
      if (!world.worldBorder().isWithinBounds(storage.first->pos) ||
          (storage.second && !world.worldBorder().isWithinBounds(storage.second->pos)))
        return TP_DENIED;
      ItemStack after;
      if (auto rc = replacement(storage.getItem(slot), expected, next, after); rc != TP_OK)
        return rc;
      const int firstSize = storage.first->containerSize();
      const bool second = int(slot) >= firstSize;
      const auto &target = second ? storage.second : storage.first;
      const int local = second ? int(slot) - firstSize : int(slot);
      if (!after.empty() && (!target->canPlaceItem(local, after) ||
                             after.count > target->maxStackSize(after)))
        return TP_DENIED;
      auto encode = [&](net::Writer &w) {
        if (inventoryRegistry)
          net::writeItemStack(w, *inventoryRegistry, after);
      };
      if (auto rc = checkWire(after, encode, !inventoryRegistry); rc != TP_OK)
        return rc;
      storage.setItem(world, slot, after);
      storage.setChanged(world);
      return TP_OK;
    });
  });
}

// Borrow the same live state as Session. The adapter never opens/closes a
// window or advances Session's private player-inventory packet sequence.
class Inventory final : private net::MenuController {
public:
  Inventory(net::Session &client, const std::shared_ptr<ServerPlayer> &player)
      : MenuController(client.world(), &client, player->position, player->menus) {
    playerEntity_ = player;
    phase_ = client.phase();
  }

  TpStatus describe(TpHandle player, uint64_t body, TpInventoryView &v) {
    v = {};
    v.player = player;
    v.body = body;
    v.tick = world_->gameTime();
    v.selected = playerSelectedSlot();
    v.slots = activeMenuSlotCount();
    v.menu_type = -1;
    if (!openContainer_) {
      v.kind = TP_MENU_PLAYER;
      v.top_slots = 9;
      return TP_OK;
    }
    const auto &m = *openContainer_;
    v.window_id = m.containerId;
    v.menu_type = m.menuTypeId;
    v.state_id = m.stateId;
    v.top_slots = m.slotCount;
    v.x = m.pos.x;
    v.y = m.pos.y;
    v.z = m.pos.z;
    if (m.isVehicleInventoryMenu) {
      vehicle_ = findOpenVehicle();
      if (!vehicle_)
        return TP_STALE;
      v.vehicle_id = m.vehicleEntityId;
      v.kind = m.isMountMenu ? TP_MENU_MOUNT : TP_MENU_VEHICLE;
      if (!m.isMountMenu) {
        cargo_ = dynamic_cast<ContainerEntity *>(vehicle_);
        if (!cargo_ || cargo_->containerSize() != m.slotCount)
          return TP_STALE;
      }
    } else if (m.isMerchantMenu) {
      if (!findOpenMerchant())
        return TP_STALE;
      v.kind = TP_MENU_TRADE;
      v.vehicle_id = m.merchantEntityId;
    } else if (!world_->isLoaded(m.pos)) {
      return TP_NOT_LOADED;
    } else if (m.isEnderChestMenu) {
      if (!world_->getBlock(m.pos).is(Blocks::ENDER_CHEST) ||
          !isWithinBlockInteractionRange(m.pos, 4.0))
        return TP_STALE;
      v.kind = TP_MENU_ENDER;
    } else if (m.isLecternMenu) {
      auto lectern = lecternEntityAt(*world_, m.pos);
      if (!lectern || !lectern->hasBook())
        return TP_STALE;
      v.kind = TP_MENU_LECTERN;
      v.slots = 1;
    } else if (m.isCraftingMenu || m.isEnchantmentMenu || m.isBeaconMenu ||
               net::menu_internal::isTransientStationMenu(m.stationKind)) {
      v.kind = TP_MENU_STATION;
    } else {
      if (!playerContainer_.valid(*world_, *playerEntity_))
        return TP_STALE;
      auto &view = click_.view;
      view = resolveContainerView(*world_, m.pos, false);
      if (!playerContainer_.matches(view) || view.size() != m.slotCount)
        return TP_STALE;
      click_.externalCount = m.slotCount;
      click_.totalSlots = v.slots;
      click_.stationKind = m.stationKind;
      v.kind = view.second ? TP_MENU_DOUBLE : TP_MENU_BLOCK;
      v.first_revision = view.first->modCount;
      if (view.second)
        v.second_revision = view.second->modCount;
    }
    return TP_OK;
  }

  TpStatus locate(const TpInventoryView &v, uint32_t &area, uint32_t &slot,
                  ItemStack &item) const {
    if (area == TP_INV_MENU) {
      if (slot >= v.slots)
        return TP_INVALID;
      if (v.kind == TP_MENU_PLAYER && slot >= 5) {
        slot = slot < 9 ? 44 - slot : slot < 36 ? slot : slot < 45 ? slot - 36 : 40;
        area = TP_INV_PLAYER;
      } else if (slot >= v.top_slots && slot < v.top_slots + 36) {
        slot = (slot - v.top_slots + 9) % 36;
        area = TP_INV_PLAYER;
      } else if (v.kind == TP_MENU_ENDER) {
        area = TP_INV_ENDER;
      }
    }
    switch (area) {
    case TP_INV_PLAYER:
      if (slot >= playerInventory().size())
        return TP_INVALID;
      item = playerInventory()[slot];
      break;
    case TP_INV_ENDER:
      if (slot >= playerEntity_->enderChestInventory().size())
        return TP_INVALID;
      item = playerEntity_->enderChestInventory()[slot];
      break;
    case TP_INV_CURSOR:
      if (slot)
        return TP_INVALID;
      item = carriedItem_;
      break;
    case TP_INV_MENU:
      if (cargo_) {
        item = cargo_->getContainerItem(slot);
      } else if (v.kind == TP_MENU_MOUNT) {
        auto *horse = dynamic_cast<AbstractHorse *>(vehicle_);
        if (!horse)
          return TP_STALE;
        if (slot < 2)
          item = horse->getItemBySlot(slot ? EquipmentSlot::Body : EquipmentSlot::Saddle);
        else if (auto *chested = dynamic_cast<AbstractChestedHorse *>(horse))
          item = chested->chestInventory().at(slot - 2);
        else
          return TP_STALE;
      } else if (v.kind == TP_MENU_LECTERN) {
        item = lecternEntityAt(*world_, openContainer_->pos)->book;
      } else {
        item = activeMenuSlotItem(slot);
      }
      break;
    default:
      return TP_INVALID;
    }
    return TP_OK;
  }

  TpStatus commit(const TpInventoryView &v, uint32_t area, uint32_t slot,
                  const ItemStack &next) {
    if (playerEntity_->isSpectator() || !playerEntity_->isAlive())
      return TP_DENIED;
    if (area == TP_INV_CURSOR || (area == TP_INV_ENDER && v.kind != TP_MENU_ENDER))
      return TP_UNSUPPORTED;
    if (area == TP_INV_MENU && !cargo_) {
      if (!click_.view.valid() || slot >= v.top_slots ||
          (net::menu_internal::isFurnaceType(openContainer_->type) && slot == 2))
        return TP_UNSUPPORTED;
      if (!canPlaceInMenuSlot(click_, slot, next) ||
          !canTakeFromMenuSlot(click_, slot) ||
          next.count > menuSlotMaxStack(click_, slot, next))
        return TP_DENIED;
    }
    if (area == TP_INV_PLAYER && slot >= 36 && slot < 40) {
      net::MenuClickContext armor;
      armor.isPlayerInv = true;
      armor.creativeMode = playerMode() == 1;
      const int menu = 44 - slot;
      if (!canTakeFromMenuSlot(armor, menu) || !canPlaceInMenuSlot(armor, menu, next) ||
          next.count > menuSlotMaxStack(armor, menu, next))
        return TP_DENIED;
    }
    if (auto rc = checkWire(next, [&](net::Writer &w) { stack(w, next); }); rc != TP_OK)
      return rc;
    if (area == TP_INV_PLAYER) {
      playerEntity_->setInventoryItem(slot, next);
      return TP_OK;
    }
    if (openContainer_->stateId == std::numeric_limits<int>::max())
      return TP_BUSY;
    if (area == TP_INV_ENDER) {
      playerEntity_->enderChestInventory()[slot] = next;
      ++openContainer_->stateId;
      sendEnderOrLecternContent();
    } else if (cargo_) {
      cargo_->setContainerItem(slot, next);
      cargo_->setContainerChanged(*world_);
      ++openContainer_->stateId;
      sendVehicleInventoryContent();
    } else {
      setMenuSlot(click_, slot, next);
      click_.view.setChanged(*world_);
      ++openContainer_->stateId;
      sendContainerContent();
    }
    return TP_OK;
  }

private:
  net::MenuClickContext click_;
  Entity *vehicle_ = nullptr;
  ContainerEntity *cargo_ = nullptr;
};

auto revision(const TpInventoryView &v) {
  return std::tie(v.body, v.tick, v.first_revision, v.second_revision,
                  v.window_id, v.state_id, v.menu_type, v.vehicle_id, v.x, v.y,
                  v.z, v.kind, v.slots, v.top_slots, v.selected);
}

template<class Fn>
TpStatus withInventory(Game &game, TpHandle handle, Fn fn) {
  auto *session = game.session(handle);
  auto player = game.resolve(handle);
  if (!session || !player || !player->menus || session->playerEntity() != player ||
      session->phase() != net::Phase::Play || player->isRemoved())
    return TP_STALE;
  Inventory inventory(*session, player);
  TpInventoryView current{};
  if (auto rc = inventory.describe(handle, game.bodyRevision(handle), current); rc != TP_OK)
    return rc;
  return fn(inventory, current);
}

TpStatus TP_CALL view(void *ctx, TpHandle player, TpInventoryView *out) {
  return access(ctx, false, [&](Game &game, const std::string &) -> TpStatus {
    if (!out)
      return TP_INVALID;
    return withInventory(game, player, [&](Inventory &, const TpInventoryView &current) {
      *out = current;
      return TP_OK;
    });
  });
}

TpStatus TP_CALL readSlot(void *ctx, const TpInventoryView *v, uint32_t area,
                          uint32_t slot, TpItemStack *out, char *buf, uint32_t *cap) {
  return access(ctx, false, [&](Game &game, const std::string &) -> TpStatus {
    if (!v || !out || !cap)
      return TP_INVALID;
    return withInventory(game, v->player, [&](Inventory &inv, const TpInventoryView &now) -> TpStatus {
      if (revision(now) != revision(*v))
        return TP_STALE;
      ItemStack item;
      if (auto rc = inv.locate(now, area, slot, item); rc != TP_OK)
        return rc;
      return output(item, out, buf, cap);
    });
  });
}

TpStatus TP_CALL replace(void *ctx, const TpInventoryView *v, uint32_t area,
                         uint32_t slot, const TpItemStack *expected, const TpItemStack *next) {
  return access(ctx, true, [&](Game &game, const std::string &) -> TpStatus {
    if (!v || !expected || !next)
      return TP_INVALID;
    return withInventory(game, v->player, [&](Inventory &inv, const TpInventoryView &now) -> TpStatus {
      if (revision(now) != revision(*v))
        return TP_STALE;
      ItemStack actual, after;
      if (auto rc = inv.locate(now, area, slot, actual); rc != TP_OK)
        return rc;
      if (auto rc = replacement(actual, expected, next, after); rc != TP_OK)
        return rc;
      return inv.commit(now, area, slot, after);
    });
  });
}
} // namespace

TpStatus decodeInventoryItem(const TpItemStack *input, ItemStack &item) {
  return decode(input, item);
}
TpStatus outputInventoryItem(const ItemStack &item, TpItemStack *out, char *buf,
                             uint32_t *cap) {
  return output(item, out, buf, cap);
}

InventoryRegistryBinding::InventoryRegistryBinding(const net::Registry &registry)
    : previous_(inventoryRegistry) {
  inventoryRegistry = &registry;
}
InventoryRegistryBinding::~InventoryRegistryBinding() { inventoryRegistry = previous_; }

void installInventory(TpInventoryApi &api, Game &) {
  api = {{1, 1, sizeof(TpInventoryApi)}, inspect, similar, view, readSlot,
         replace, dataGet, dataSet, containerView, containerRead, containerReplace};
}
} // namespace tuff::plugin
