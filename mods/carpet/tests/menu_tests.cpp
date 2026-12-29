#include "player_commands.hpp"
#include "player_persistence.hpp"
#include <tuff/network/session.hpp>
#include <tuff/world/entity/mob/villager.hpp>
#include <tuff/world/entity/npc/merchant_offers.hpp>
#include <tuff/world/level/map_data.hpp>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::carpet;
void check(bool ok, const std::string &msg) {
  if (!ok)
    throw std::runtime_error(msg);
}

struct Fixture {
  World world;
  Dispatcher dispatcher;
  Context ctx;
  Source src;
  const Pos target{4,65,7};
  Fixture() {
    installPlayer(dispatcher);
    ctx.world = src.world = &world;
    ctx.createLocalMenu = net::createLocalMenu;
    src.permissionLevel = 2;
    src.position = {4.5,64,4.5};
    world.loadChunk(0,0);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.setBlock({x,63,z}, defaultState("stone"), 2);
    run("spawn in survival");
  }
  FakePlayer &bot() {
    auto *p = dynamic_cast<FakePlayer *>(findPlayer(ctx, src, "Bot"));
    check(p != nullptr, "missing bot");
    return *p;
  }
  void run(std::string line, bool expected = true) {
    src.hadFailure = false;
    int r = dispatcher.run("player Bot " + line, src, ctx);
    check((r > 0 && !src.hadFailure) == expected, "command " + line);
  }
  std::string view() { return bot().screens()->describe(); }
  void open(std::string name) {
    world.setBlock({4,64,7}, defaultState("stone"), 3);
    world.setBlock(target, defaultState(name), 3);
    run("look at 4.5 65.22 7.5");
    run("use");
    world.tick();
    check(view().starts_with("minecraft:" + name + " "), name + " open: " + view());
    run("menu");
  }
  int count(std::string id) {
    int n = 0;
    for (const auto &s : bot().inventory)
      if (s.id() == id)
        n += s.count;
    return n;
  }
};

void crafting() {
  Fixture f;
  f.bot().setInventoryItem(0, itemStack("minecraft:oak_log", 2));
  f.open("crafting_table");
  f.run("click 37");
  f.run("click 1 right");
  f.run("click 37");
  check(f.view().find("[0]=minecraft:oak_planks*4") != std::string::npos, "recipe " + f.view());
  f.run("quickMove 0");
  check(f.count("minecraft:oak_planks") == 4 && f.count("minecraft:oak_log") == 1, "craft once");
  f.run("click 37");
  f.run("click 2");
  f.world.setBlock(f.target, airState(), 3);
  f.run("click 2", false);
  check(f.count("minecraft:oak_log") == 1 && f.count("minecraft:oak_planks") == 4, "no result duplication");
  f.run("click 36");
  f.run("click 1");
  f.run("quickMove 0");
  check(f.count("minecraft:oak_planks") == 8, "2x2 crafting");
}

void trade() {
  Fixture f;
  auto trader = std::make_shared<Villager>();
  trader->setPos({4.5,64,6.5});
  auto data = trader->getVillagerData();
  data.profession = static_cast<int>(VillagerProfessionId::Farmer);
  trader->setVillagerData(data);
  // An untraded novice without a job site loses the profession on its first AI tick.
  trader->setVillagerXp(1);
  MerchantOffer offer;
  offer.baseCostA = itemStack("minecraft:emerald", 2);
  offer.costB = itemStack("minecraft:paper", 1);
  offer.result = itemStack("minecraft:apple", 3);
  offer.maxUses = 1;
  offer.xp = 3;
  MerchantOffers offers;
  offers.offers.push_back(offer);
  trader->setOffers(offers);
  f.run("look at 4.5 64.9 6.5");
  f.world.addEntity(trader);
  f.bot().setInventoryItem(0, itemStack("minecraft:emerald", 5));
  f.bot().setInventoryItem(1, itemStack("minecraft:paper", 2));
  f.run("use");
  f.world.tick();
  check(trader->isTrading() && f.view().find("offer[0]") != std::string::npos, "trade open " + f.view());
  f.run("selectTrade 1", false);
  f.run("selectTrade 0");
  check(f.count("minecraft:emerald") == 0 && f.bot().pendingMenuItems().size() == 2, "trade costs");
  f.run("quickMove 2");
  f.run("selectTrade 0", false);
  f.run("quickMove 2", false);
  check(trader->getVillagerXp() == 4 && trader->getOffers(f.world).offers[0].uses == 1, "stock + xp");
  f.run("close");
  check(!trader->isTrading() && f.count("minecraft:emerald") == 3 &&
        f.count("minecraft:apple") == 3 && f.count("minecraft:paper") == 1, "payment + remainder");
}

void stations() {
  for (std::string name : {"smithing_table", "cartography_table", "grindstone",
                           "loom", "enchanting_table", "brewing_stand", "beacon",
                           "furnace", "blast_furnace", "smoker"}) {
    Fixture f;
    f.open(name);
    f.run("close");
    check(f.view().starts_with("inventory"), "close " + name);
  }
  Fixture stone;
  stone.bot().setInventoryItem(0, itemStack("minecraft:stone", 2));
  stone.open("stonecutter");
  stone.run("quickMove 29");
  stone.run("button 65535", false);
  stone.run("button 0");
  check(stone.view().find("[1]=") != std::string::npos, "cut preview " + stone.view());
  stone.run("quickMove 1");
  check(stone.count("minecraft:stone") < 2, "paid stone");

  Fixture anvil;
  anvil.bot().experienceLevel = 20;
  anvil.bot().setInventoryItem(0, itemStack("minecraft:iron_sword", 1));
  anvil.open("anvil");
  anvil.run("quickMove 30");
  anvil.run("rename New sword");
  anvil.run("quickMove 2");
  check(anvil.bot().experienceLevel < 20 && anvil.count("minecraft:iron_sword") == 1, "rename costs xp");

  Fixture c;
  c.open("crafter");
  c.run("crafter 3 disable");
  check(c.view().find("disabled=3") != std::string::npos, "disable");
  c.run("crafter 3 enable");
  c.run("close");
  c.bot().setInventoryItem(0, itemStack("minecraft:iron_ore", 1));
  c.open("furnace");
  c.run("quickMove 30");
  check(c.world.containerEntity(c.target)->getItem(0).is(Items::IRON_ORE), "furnace input");
  c.run("close");
  c.bot().setInventoryItem(0, itemStack("minecraft:blaze_powder", 2));
  c.open("brewing_stand");
  c.run("quickMove 32");
  check(c.count("minecraft:blaze_powder") == 0, "brewing stand");
}

void storage() {
  Fixture f;
  f.bot().setInventoryItem(0, itemStack("minecraft:diamond", 2));
  f.open("ender_chest");
  f.run("quickMove 54");
  f.run("close");
  check(f.bot().enderChestInventory()[0].count == 2 && f.count("minecraft:diamond") == 0, "ender");
  f.open("ender_chest");
  f.run("quickMove 0");
  check(f.count("minecraft:diamond") == 2, "take ender");

  Fixture carts;
  auto cart = std::make_shared<MinecartHopper>(carts.world, Vec3{4.5,64,6.5});
  cart->enabled = false;
  cart->setContainerItem(0, itemStack("minecraft:stone", 7));
  carts.world.addEntity(cart);
  carts.run("look at 4.5 64.4 6.5");
  carts.run("use");
  carts.world.tick();
  carts.run("quickMove 0");
  check(carts.count("minecraft:stone") == 7, "minecart");
  cart->discard();
  carts.run("quickMove 40", false);
}

void results() {
  auto place = [](Fixture &f, int from, int to) {
    f.run("click " + std::to_string(from));
    f.run("click " + std::to_string(to));
  };
  {
    Fixture f;
    f.open("smithing_table");
    f.bot().setInventoryItem(0, itemStack(Items::NETHERITE_UPGRADE_SMITHING_TEMPLATE, 1));
    f.bot().setInventoryItem(1, itemStack(Items::DIAMOND_SWORD, 1));
    f.bot().setInventoryItem(2, itemStack(Items::NETHERITE_INGOT, 1));
    for (int i = 0; i < 3; ++i)
      place(f, 31 + i, i);
    f.run("quickMove 3");
    check(f.count("minecraft:netherite_sword") == 1 && f.bot().pendingMenuItems().empty(), "upgrade");
  }
  {
    Fixture f;
    f.open("loom");
    f.bot().setInventoryItem(0, itemStack(Items::WHITE_BANNER, 1));
    f.bot().setInventoryItem(1, itemStack(Items::RED_DYE, 1));
    place(f, 31, 0);
    place(f, 32, 1);
    f.run("button 0");
    f.run("quickMove 3");
    check(f.count("minecraft:white_banner") == 1 && f.bot().pendingMenuItems().empty(), "loom");
  }
  {
    Fixture f;
    f.open("cartography_table");
    const int id = f.world.allocateMapId(MapItemSavedData::createFresh(0, 0, 0, true, false));
    f.bot().setInventoryItem(0, withItemMapId(itemStack(Items::FILLED_MAP, 1), id));
    f.bot().setInventoryItem(1, itemStack(Items::MAP, 1));
    place(f, 30, 0);
    place(f, 31, 1);
    f.run("quickMove 2");
    check(f.count("minecraft:filled_map") == 2 && f.bot().pendingMenuItems().empty(), "map copy");
  }
  {
    Fixture f;
    f.open("grindstone");
    f.bot().setInventoryItem(0, withItemEnchantment(itemStack(Items::IRON_SWORD, 1), "minecraft:sharpness", 2));
    place(f, 30, 0);
    f.run("quickMove 2");
    check(f.count("minecraft:iron_sword") == 1 && f.bot().pendingMenuItems().empty(), "grind");
  }
  {
    Fixture f;
    f.bot().experienceLevel = 30;
    f.bot().enchantmentSeed = 1234;
    f.open("enchanting_table");
    f.bot().setInventoryItem(0, itemStack(Items::DIAMOND_SWORD, 1));
    f.bot().setInventoryItem(1, itemStack(Items::LAPIS_LAZULI, 3));
    place(f, 29, 0);
    place(f, 30, 1);
    f.run("button 0");
    f.run("close");
    check(f.bot().experienceLevel == 29 && f.count("minecraft:lapis_lazuli") == 2, "enchant");
  }
  {
    Fixture f;
    f.open("beacon");
    f.bot().setInventoryItem(0, itemStack(Items::EMERALD, 1));
    place(f, 28, 0);
    f.run("beacon 0");
    check(f.bot().pendingMenuItems().empty() && !f.count("minecraft:emerald"), "beacon payment");
  }
  {
    Fixture f;
    f.world.setBlock(f.target, defaultState("lectern").with("has_book", "true"), 2);
    auto lectern = f.world.getBlockEntity<LecternBlockEntity>(f.target);
    check(bool(lectern), "lectern entity");
    ItemComponentData book;
    book.getOrEmplace<ComponentId::WritableBookContent>().pages = {"one","two"};
    lectern->setBook(withItemComponents(itemStack("minecraft:writable_book", 1), book));
    f.run("look at 4.5 65.5 7.5");
    f.run("use");
    f.world.tick();
    f.run("button 2");
    check(lectern->page == 1, "turn page");
    f.run("button 3");
    check(f.count("minecraft:writable_book") == 1 && !lectern->hasBook(), "take book");
  }
}

void drag() {
  Fixture f;
  f.open("chest");
  f.bot().setInventoryItem(0, itemStack(Items::APPLE, 6));
  f.run("click 54");
  f.run("click -999 drag 0");
  f.run("click 1 drag 1");
  f.run("click 3 drag 1");
  f.run("click -999 drag 2");
  auto chest = f.world.containerEntity(f.target);
  check(chest->getItem(1).count == 3 && chest->getItem(3).count == 3 &&
        f.bot().pendingMenuItems().empty(), "split drag");
  f.run("click 1 offhand");
  check(f.bot().inventory[40].count == 3 && chest->getItem(1).empty(), "swap offhand");
  f.run("click 3 swap 2");
  check(f.bot().inventory[1].count == 3 && chest->getItem(3).empty(), "swap hotbar");
  f.run("click 63", false);
  f.run("click -1", false);
  f.run("button 0", false);
}

void saveMenu() {
  namespace fs = std::filesystem;
  const auto path = fs::temp_directory_path() /
      ("tuff-menu-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  {
    FakePlayerPersistence store(path, false);
    Fixture f;
    f.bot().setInventoryItem(0, itemStack("minecraft:oak_log", 3));
    f.open("crafting_table");
    f.run("click 37");
    f.run("click 1 right");
    auto before = f.view();
    check(store.saveAll(f.ctx) && f.view() == before && f.bot().pendingMenuItems().size() == 2,
          "autosave must not close or store preview");
  }
  {
    FakePlayerPersistence store(path, false);
    Fixture f;
    check(f.count("minecraft:oak_log") == 3 && !f.count("minecraft:oak_planks"), "recover grid and cursor");
    f.open("crafting_table");
    f.run("quickMove 37");
    f.run("kill");
    f.world.tick();
    f.run("spawn in survival");
    check(f.count("minecraft:oak_log") == 3 && !f.count("minecraft:oak_planks"), "kill returns input");
  }
  fs::remove_all(path);
}
} // namespace

int main() {
  int failed = 0;
  for (auto test : {crafting, trade, stations, results, storage, drag, saveMenu}) {
    try { test(); }
    catch (const std::exception &e) { ++failed; std::cerr << e.what() << '\n'; }
  }
  return failed;
}
