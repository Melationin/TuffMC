#include "player_commands.hpp"
#include "player_persistence.hpp"
#include <tuff/world/entity/item/item_entity.hpp>
#include <tuff/world/item/item_nbt_codec.hpp>
#include <tuff/world/level/player_data_storage.hpp>
#include <tuff/world/level/saved_data.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::carpet;
namespace fs = std::filesystem;

void check(bool ok, const std::string &label) {
  if (!ok)
    throw std::runtime_error(label);
}

struct Scratch {
  fs::path root = fs::temp_directory_path() /
      ("tuff-carpet-inventory-" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Scratch() { check(fs::create_directory(root), "create scratch world"); }
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

struct Server {
  World world;
  Dispatcher dispatcher;
  Context context;
  Source source;
  FakePlayerPersistence inventories;

  explicit Server(const fs::path &path, bool readOnly = false)
      : inventories(path, readOnly) {
    installPlayer(dispatcher);
    context.world = source.world = &world;
    source.permissionLevel = 2;
    source.position = {4.5, 64, 4.5};
    world.loadChunk(0, 0);
    world.setBlock({4, 63, 4}, defaultState("stone"), 2);
  }

  void command(std::string line, bool expected = true) {
    source.hadFailure = false;
    const auto rc = dispatcher.run("player " + line, source, context);
    check((rc > 0 && !source.hadFailure) == expected, line);
  }

  FakePlayer &spawn(std::string name = "Bot", std::string mode = "survival") {
    command(name + " spawn in " + mode);
    auto *player = dynamic_cast<FakePlayer *>(findPlayer(context, source, name));
    check(player != nullptr, "missing " + name);
    return *player;
  }
};

std::string bytes(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  check(input.good(), "open " + path.string());
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void roundTrip(const fs::path &root) {
  ItemComponentData components;
  components.getOrEmplace<ComponentId::BlockState>()["honey_level"] = "4";
  const auto named = withItemComponents(itemStack("minecraft:bee_nest", 3),
                                        std::move(components));
  const auto file = root / "carpet/fake_players/player-bot.dat";
  PlayerDataStorage humans(root);
  const auto humanFile = humans.playerFilePath("00000000-0000-0000-0000-000000000001");
  {
    Server server(root);
    ServerPlayer human(server.world, {1, 64, 1}, "Bot");
    human.setInventoryItem(0, itemStack("minecraft:gold_ingot", 17));
    humans.save("00000000-0000-0000-0000-000000000001", human);
    auto before = bytes(humanFile);
    auto &p = server.spawn();
    check(p.getInventoryItem(0).empty(), "ignored human playerdata");
    server.command("Bot hotbar 4");
    p.setInventoryItem(3, named);
    p.setInventoryItem(35, itemStack("minecraft:dirt", 42));
    p.setInventoryItem(36, itemStack("minecraft:iron_boots", 1));
    p.setInventoryItem(37, itemStack("minecraft:iron_leggings", 1));
    p.setInventoryItem(38, itemStack("minecraft:iron_chestplate", 1));
    p.setInventoryItem(39, itemStack("minecraft:iron_helmet", 1));
    p.setInventoryItem(40, itemStack("minecraft:shield", 1));
    p.enderChestInventory()[26] = named;
    p.experienceLevel = 12;
    p.totalExperience = 223;
    p.experienceProgress = 0.25f;
    p.enchantmentSeed = -42;
    auto items = p.inventory;
    server.command("Bot kill");
    check(fs::exists(file), "save on discard");
    server.source.position = {7.5, 65, 7.5};
    auto &again = server.spawn("bOT", "creative");
    check(again.creative && again.position.x == 7.5 && again.position.y == 65 &&
          again.permissionLevel == 0, "spawn pose and permissions retained");
    check(again.inventory == items && again.selectedSlot == 3 &&
          again.getItemBySlot(EquipmentSlot::MainHand) == named &&
          again.getItemBySlot(EquipmentSlot::Head) == items[39] &&
          again.getItemBySlot(EquipmentSlot::OffHand) == items[40], "slots and equipment");
    check(again.enderChestInventory()[26] == named && again.experienceLevel == 12 &&
          again.totalExperience == 223 && again.experienceProgress == 0.25f &&
          again.enchantmentSeed == -42, "ender chest and XP");
    check(server.spawn("Other").inventory[3].empty(), "independent names");
    again.setInventoryItem(35, itemStack("minecraft:dirt", 21));
    check(server.inventories.saveAll(server.context), "autosave");
    check(fs::exists(file.string() + "_old"), "previous snapshot retained");
    check(bytes(humanFile) == before, "human data unchanged");
  }
  const auto saved = bytes(file);
  const auto old = bytes(file.string() + "_old");
  {
    Server server(root, true);
    auto &p = server.spawn();
    check(p.inventory[35].count == 21 && p.inventory[3] == named, "restart load");
    p.setInventoryItem(35, {});
    check(server.inventories.saveAll(server.context), "read-only autosave");
    server.command("Bot kill");
    auto &again = server.spawn("BOT");
    check(again.inventory[35].empty() && again.inventory[3] == named,
          "read-only respawn must not duplicate removed items");
    check(bytes(file) == saved && bytes(file.string() + "_old") == old, "read-only removal");
  }
  {
    Server server(root);
    auto &p = server.spawn();
    check(p.inventory[35].count == 21, "read-only changes not committed");
    server.world.rules.keepInventory = true;
    p.setHealth(0);
    server.world.tick();
    auto &kept = server.spawn();
    check(kept.inventory[3] == named && kept.experienceLevel == 12, "keepInventory death");
    server.world.rules.keepInventory = false;
    kept.setHealth(0);
    server.world.tick();
    auto &lost = server.spawn();
    check(lost.inventory == std::array<ItemStack, 41>{} && lost.totalExperience == 0 &&
          lost.experienceLevel == 0 && lost.experienceProgress == 0 &&
          lost.enderChestInventory()[26] == named, "death clears inventory but not ender chest");
  }
}

void menuRecovery(const fs::path &root) {
  const auto path = root / "carpet/fake_players/player-full.dat";
  {
    Server server(root);
    auto &p = server.spawn("Full");
    for (int slot = 0; slot < 36; ++slot)
      p.setInventoryItem(slot, itemStack("minecraft:stone", 64));
    p.setInventoryItem(0, itemStack("minecraft:gold_ingot", 63));
    check(server.inventories.saveAll(server.context), "save near-full inventory");
  }
  // Simulate a restart after an autosave with pending inputs. One item fits,
  // the remainder must become a world drop, never a silently truncated stack.
  auto data = saved_data::readGzipNbt(path);
  check(data && data->value.get("MenuItems") && data->value.get("MenuItems")->isList(),
        "separate menu item list");
  data->value.put("MenuItems", nbt::Tag::makeList(
      10, {encodeItemStackNbt(itemStack("minecraft:gold_ingot", 5))}));
  saved_data::writeGzipNbtAtomic(path, *data, true);
  for (bool readOnly : {true, false}) {
    Server server(root, readOnly);
    auto &p = server.spawn("Full");
    auto drops = [&] {
      int count = 0;
      for (const auto &entity : server.world.entities)
        if (auto *drop = dynamic_cast<ItemEntity *>(entity.get());
            drop && !drop->isRemoved() && drop->item.id() == "minecraft:gold_ingot")
          count += drop->item.count;
      return count;
    };
    check(p.inventory[0].count == 64 && drops() == 4, "recover overflow after world add");
    server.command("Full kill");
    check(server.spawn("full").inventory[0].count == 64 && drops() == 4,
          "do not replay restored menu drops on respawn");
  }
}

void damaged(const fs::path &root) {
  const auto file = root / "carpet/fake_players/player-bot.dat";
  const auto backup = file.string() + "_old";
  const auto old = bytes(backup);
  auto valid = saved_data::readGzipNbt(file);
  check(valid.has_value(), "fixture profile");
  {
    Server server(root);
    auto &p = server.spawn();
    p.setInventoryItem(2, itemStack("minecraft:stone", 13));
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "broken";
    check(!server.inventories.saveAll(server.context), "detect corruption after join");
    server.command("Bot kill");
    server.command("Bot spawn", false);
    check(bytes(file) == "broken" && bytes(backup) == old, "preserve primary and backup");
    saved_data::writeGzipNbtAtomic(file, *valid, false);
    check(server.spawn().inventory[2].count == 13, "retry pending removal after repair");
  }
  auto bad = *valid;
  bad.value.erase("Inventory");
  saved_data::writeGzipNbtAtomic(file, bad, false);
  const auto before = bytes(file);
  for (bool readOnly : {true, false}) {
    Server server(root, readOnly);
    server.command("Bot spawn", false);
    check(!findPlayer(server.context, server.source, "Bot"), "damaged profile must abort spawn");
    check(bytes(file) == before, "no blank profile overwrite");
  }
  fs::remove(file);
  Server server(root);
  server.command("Bot spawn", false);
  check(!fs::exists(file) && fs::exists(backup), "orphan backup requires explicit recovery");
}
} // namespace

int main() try {
  Scratch scratch;
  roundTrip(scratch.root);
  menuRecovery(scratch.root);
  damaged(scratch.root);
  std::cout << "Carpet persistence tests passed\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
