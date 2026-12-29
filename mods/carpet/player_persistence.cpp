#include "player_persistence.hpp"
#include "common.hpp"
#include "fake_player.hpp"
#include <tuff/world/item/item_nbt_codec.hpp>
#include <tuff/world/level/saved_data.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>

namespace tuff::carpet {
namespace {
namespace fs = std::filesystem;
using nbt::Tag;

std::string keyFor(std::string name) {
  if (name.empty() || name.size() > 16 ||
      name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
          std::string::npos)
    throw std::runtime_error("invalid fake player name");
  for (auto &c : name)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c + ('a' - 'A'));
  return name;
}

const Tag &field(const Tag &root, std::string_view key) {
  if (root.isCompound())
    if (auto *tag = root.get(key))
      return *tag;
  throw std::runtime_error("missing " + std::string(key));
}

int integer(const Tag &root, std::string_view key, int min, int max) {
  const auto &tag = field(root, key);
  if (!tag.isInteger() || tag.asNumber() < min || tag.asNumber() > max)
    throw std::runtime_error("invalid " + std::string(key));
  return static_cast<int>(tag.asNumber());
}

// Use the same stack codec and sparse Slot entries as PlayerDataStorage.
// Its decoder accepts 36..40 for armor/offhand. Keep just one copy of these
// slots and never load UUID, position, mode, abilities or health from disk.
template <size_t N>
Tag encodeSlots(const std::array<ItemStack, N> &slots) {
  std::vector<Tag> entries;
  for (size_t i = 0; i < N; ++i) {
    if (slots[i].empty())
      continue;
    auto item = encodeItemStackNbt(slots[i]);
    item.put("Slot", Tag::makeByte(static_cast<std::int8_t>(i)));
    entries.push_back(std::move(item));
  }
  return Tag::makeList(10, std::move(entries));
}

ItemStack decodeStack(const Tag &entry) {
  const int count = integer(entry, "count", 1, 99);
  const auto &id = field(entry, "id");
  auto item = decodeItemStackNbt(entry);
  if (!id.isString() || !item || item->empty() ||
      item->count != count || item->id() != id.asStringView())
    throw std::runtime_error("invalid item stack");
  return std::move(*item);
}

template <size_t N>
std::array<ItemStack, N> decodeSlots(const Tag &list) {
  std::array<ItemStack, N> slots{};
  if (!list.isList() || list.asList().size() > N)
    throw std::runtime_error("invalid slot list");
  for (const Tag &entry : list.asList()) {
    const int slot = integer(entry, "Slot", 0, N - 1);
    if (!slots[slot].empty())
      throw std::runtime_error("duplicate stack in slot " + std::to_string(slot));
    slots[slot] = decodeStack(entry);
  }
  return slots;
}

nbt::RootTag snapshot(const FakePlayer &player, const World &level, const std::string &key) {
  // discard() also marks healthy /player kill and duplicate-login bots removed.
  // Only actual death without keepInventory invalidates carried items and XP.
  const bool lost = player.isDeadOrDying() && !level.rules.keepInventory;
  auto data = Tag::makeCompound();
  data.put("DataVersion", Tag::makeInt(SavedData::kDefaultDataVersion));
  data.put("CarpetInventoryVersion", Tag::makeInt(1));
  data.put("Name", Tag::makeString(key));
  data.put("Inventory", lost ? Tag::makeList(10) : encodeSlots(player.inventory));
  data.put("EnderItems", encodeSlots(player.enderChestInventory()));
  // Do not close live menus or insert into a full inventory on autosave.
  // Only temporary input/cursor stacks belong here, not previews or chest slots.
  std::vector<Tag> menu;
  if (!lost)
    for (const auto &stack : player.pendingMenuItems())
      if (!stack.empty())
        menu.push_back(encodeItemStackNbt(stack));
  data.put("MenuItems", Tag::makeList(10, std::move(menu)));
  data.put("SelectedItemSlot", Tag::makeInt(player.selectedSlot));
  data.put("XpLevel", Tag::makeInt(lost ? 0 : player.experienceLevel));
  data.put("XpTotal", Tag::makeInt(lost ? 0 : player.totalExperience));
  data.put("XpP", Tag::makeFloat(lost ? 0.0f : player.experienceProgress));
  data.put("XpSeed", Tag::makeInt(player.enchantmentSeed));
  return {"", std::move(data)};
}

std::vector<ItemStack> validateAndApply(const Tag &data, const std::string &key,
                                        FakePlayer *player) {
  const auto &name = field(data, "Name");
  if (!name.isString() || name.asStringView() != key)
    throw std::runtime_error("wrong fake player name");
  integer(data, "CarpetInventoryVersion", 1, 1);
  integer(data, "DataVersion", 1, SavedData::kDefaultDataVersion);
  const int selected = integer(data, "SelectedItemSlot", 0, 8);
  const int level = integer(data, "XpLevel", 0, std::numeric_limits<int>::max());
  const int total = integer(data, "XpTotal", 0, std::numeric_limits<int>::max());
  const int seed = integer(data, "XpSeed", std::numeric_limits<int>::min(),
                           std::numeric_limits<int>::max());
  const auto &xp = field(data, "XpP");
  if (!xp.isFloat() || !std::isfinite(xp.asReal()) || xp.asReal() < 0 || xp.asReal() > 1)
    throw std::runtime_error("invalid XP progress");
  auto inventory = decodeSlots<41>(field(data, "Inventory"));
  auto ender = decodeSlots<27>(field(data, "EnderItems"));
  const auto &pending = field(data, "MenuItems");
  if (!pending.isList())
    throw std::runtime_error("invalid menu inventory");
  std::vector<ItemStack> menu;
  for (const auto &entry : pending.asList())
    menu.push_back(decodeStack(entry));
  if (!player)
    return {};
  player->syncInventoryFromSession(inventory, selected);
  player->enderChestInventory() = std::move(ender);
  player->experienceLevel = level;
  player->totalExperience = total;
  player->experienceProgress = static_cast<float>(xp.asReal());
  player->enchantmentSeed = seed;
  return menu;
}
} // namespace

struct FakePlayerPersistence::Backend {
  fs::path directory;
  bool readOnly;
  Backend *previous;
  // Failed writes and read-only removals both supersede disk state. Keep the
  // latest inventory until a successful write or the read-only session ends.
  std::map<std::string, nbt::RootTag> pending;

  fs::path pathFor(const std::string &key) const {
    // Prefix also keeps Windows device names (e.g. CON) usable.
    const auto path = directory / ("player-" + key + ".dat");
    auto backup = path;
    backup += "_old";
    for (const auto &part : {directory.parent_path(), directory, path, backup})
      if (fs::is_symlink(fs::symlink_status(part)))
        throw std::runtime_error("refusing symlink in fake player storage");
    return path;
  }

  std::optional<nbt::RootTag> read(const std::string &key) const {
    const auto path = pathFor(key);
    if (auto data = saved_data::readGzipNbt(path))
      return data;
    auto backup = path;
    backup += "_old";
    if (fs::exists(backup))
      throw std::runtime_error("primary missing, inspect .dat_old before restoring");
    return {};
  }

  bool flush(const std::string &key, const nbt::RootTag &data) const {
    try {
      // Recheck before replacing, including corruption after the bot joined.
      const auto previousData = read(key);
      validateAndApply(data.value, key, nullptr);
      if (previousData) {
        if (previousData->value == data.value)
          return true; // Keep the last distinct .dat_old across idle saves.
        validateAndApply(previousData->value, key, nullptr);
      }
      saved_data::writeGzipNbtAtomic(pathFor(key), data, true);
      return true;
    } catch (const std::exception &e) {
      std::cerr << "Carpet: cannot save fake player " << key << ": " << e.what() << '\n';
      return false;
    }
  }

  bool save(FakePlayer &player, World &level) {
    try {
      const auto key = keyFor(player.username);
      auto data = snapshot(player, level, key);
      if (readOnly || !flush(key, data)) {
        pending.insert_or_assign(key, std::move(data));
        return readOnly;
      }
      pending.erase(key);
      return true;
    } catch (const std::exception &e) {
      std::cerr << "Carpet: cannot snapshot " << player.username << ": " << e.what() << '\n';
      return false;
    }
  }
};

thread_local FakePlayerPersistence::Backend *FakePlayerPersistence::active_ = nullptr;

FakePlayerPersistence::FakePlayerPersistence(const fs::path &worldDir, bool readOnly)
    : backend_(std::make_unique<Backend>()) {
  if (!worldDir.empty())
    backend_->directory = worldDir / "carpet" / "fake_players";
  backend_->readOnly = readOnly;
  backend_->previous = active_;
  active_ = backend_.get();
}

FakePlayerPersistence::~FakePlayerPersistence() {
  active_ = backend_->previous;
}

bool loadFakePlayer(FakePlayer &player, std::vector<ItemStack> &menuItems) {
  menuItems.clear();
  auto *store = FakePlayerPersistence::active_;
  if (!store || store->directory.empty())
    return true;
  try {
    const auto key = keyFor(player.username);
    if (auto it = store->pending.find(key); it != store->pending.end()) {
      if (store->readOnly) {
        menuItems = validateAndApply(it->second.value, key, &player);
        return true;
      }
      if (!store->flush(key, it->second))
        return false;
      store->pending.erase(it);
    }
    if (auto data = store->read(key))
      menuItems = validateAndApply(data->value, key, &player);
    return true;
  } catch (const std::exception &e) {
    std::cerr << "Carpet: cannot load fake player " << player.username << ": " << e.what() << '\n';
    return false;
  }
}

void saveRemovedFakePlayer(FakePlayer &player, World &level) {
  auto *store = FakePlayerPersistence::active_;
  if (store && !store->directory.empty())
    store->save(player, level);
}

bool FakePlayerPersistence::saveAll(const command::Context &context) {
  if (backend_->directory.empty() || backend_->readOnly)
    return true;
  for (auto it = backend_->pending.begin(); it != backend_->pending.end();) {
    if (backend_->flush(it->first, it->second))
      it = backend_->pending.erase(it);
    else
      ++it;
  }
  bool ok = true;
  forLevels(context, {}, [&](World &level) {
    for (auto *entity : level.players())
      if (auto *player = dynamic_cast<FakePlayer *>(entity); player && !player->isRemoved())
        ok = backend_->save(*player, level) && ok;
  });
  return ok && backend_->pending.empty();
}
} // namespace tuff::carpet
