// Native menu clicks/buttons, world ticks and the scheduled crafter entry point.
#include "../bridge/action.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/local_player_menu.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/level/world.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::plugin;

void check(bool ok, const char *msg) {
  if (!ok)
    throw std::runtime_error(msg);
}

struct Fixture final : ActionSink {
  World world;
  uint32_t kind = 0;
  bool veto = false;
  unsigned vetoAt = 0;
  std::optional<double> edit;
  unsigned before = 0, committed = 0, failed = 0;
  uint64_t id = 0;
  double original = 0;
  uint32_t flags = 0;
  std::string item, detail;

  Fixture() {
    world.loadChunk(0, 0);
    uint64_t mask = 0;
    for (auto k : {TP_CRAFT, TP_SMELT, TP_FUEL, TP_TRADE, TP_ENCHANT})
      mask |= uint64_t{1} << k;
    bindActions(world, this, mask);
  }
  ~Fixture() { bindActions(world, nullptr, 0); }
  void identify(Action &a, Entity *e) override { a.uuid = e->uuid; }
  bool decide(Action &a) override {
    check(a.kind == kind && a.id && a.id != id && &a.world == &world, "unexpected event");
    check(a.mutableFields == TP_EDIT_VALUE && a.minValue == 1 &&
          a.maxValue >= a.value, "edit bounds");
    ++before;
    id = a.id;
    original = a.value;
    flags = a.flags;
    item = a.text;
    detail = a.data;
    if (edit)
      a.value = *edit;
    return !veto && before != vetoAt;
  }
  bool action(const Action &a, bool after, bool success) override {
    check(after && a.id == id && a.kind == kind && !veto, "after pairing");
    if (success) {
      ++committed;
      check(a.value == edit.value_or(original), "after value");
    } else {
      ++failed;
    }
    return true;
  }
};

void furnace() {
  Fixture f;
  auto &w = f.world;
  Pos pos{4, 64, 4};
  w.setBlock(pos, Blocks::FURNACE.defaultState(), 3);
  auto be = furnaceEntityAt(w, pos);
  be->setItem(0, itemStack(Items::RAW_IRON, 2));
  be->setItem(1, itemStack(Items::COAL));
  f.kind = TP_FUEL;
  f.veto = true;
  w.tick();
  check(f.before == 1 && f.original == 1600 && be->getItem(1).count == 1 &&
        !be->litTimeRemaining && !be->cookingTimer, "veto ignition");
  f.veto = false;
  f.edit = 500;
  w.tick();
  check(f.committed == 1 && be->litTimeRemaining == 500 && be->litTotalTime == 500 &&
        be->getItem(1).empty() && be->cookingTimer == 1, "edited ignition");
  f.kind = TP_SMELT;
  f.veto = true;
  f.edit.reset();
  be->cookingTimer = 199;
  w.tick();
  check(f.before == 3 && be->getItem(0).count == 2 && be->getItem(2).empty() &&
        be->recipesUsed.empty() && !be->cookingTimer, "veto smelt");
  f.veto = false;
  be->setItem(2, itemStack(Items::IRON_INGOT, 62));
  be->cookingTimer = 199;
  f.edit = 3;
  w.tick();
  check(f.failed == 1 && be->getItem(0).count == 2 && be->getItem(2).count == 62 &&
        be->recipesUsed.empty(), "capacity guard");
  f.edit = 2;
  be->cookingTimer = 199;
  w.tick();
  check(f.committed == 2 && be->getItem(0).count == 1 && be->getItem(2).count == 64 &&
        be->recipesUsed.at(f.detail) == 1, "edited smelt");
  w.tick();
  check(f.before == 5, "full output");
}

void sponge() {
  Fixture f;
  Pos pos{4, 64, 4};
  f.world.setBlock(pos, Blocks::FURNACE.defaultState(), 3);
  auto be = furnaceEntityAt(f.world, pos);
  be->setItem(0, itemStack(Items::WET_SPONGE));
  be->setItem(1, itemStack(Items::LAVA_BUCKET));
  f.kind = TP_FUEL;
  f.world.tick();
  f.kind = TP_SMELT;
  f.veto = true;
  be->cookingTimer = be->cookingTotalTime - 1;
  f.world.tick();
  check(f.before == 2 && be->getItem(0).is(Items::WET_SPONGE) &&
        be->getItem(1).is(Items::BUCKET) && be->getItem(2).empty(),
        "veto keeps dry bucket");
  bindActions(f.world, nullptr, 0);
  be->cookingTimer = be->cookingTotalTime - 1;
  f.world.tick();
  check(f.before == 2 && be->getItem(0).empty() &&
        be->getItem(1).is(Items::WATER_BUCKET) && be->getItem(2).is(Items::SPONGE),
        "unbound native sponge result");
}

void variants() {
  for (bool blast : {true, false}) {
    Fixture f;
    auto &w = f.world;
    Pos pos{4, 64, 4};
    w.setBlock(pos, (blast ? Blocks::BLAST_FURNACE : Blocks::SMOKER).defaultState(), 3);
    auto be = furnaceEntityAt(w, pos);
    be->setItem(0, itemStack(blast ? Items::RAW_IRON : Items::BEEF));
    be->setItem(1, itemStack(Items::LAVA_BUCKET));
    f.kind = TP_FUEL;
    f.edit = 32768;
    w.tick();
    check(f.failed == 1 && f.original == 10000 && be->getItem(1).is(Items::LAVA_BUCKET) &&
          be->litTimeRemaining == 0, "fuel overflow and half time");
    f.edit = 120;
    w.tick();
    check(be->getItem(1).is(Items::BUCKET) && be->litTimeRemaining == 120,
          "fuel remainder");
    f.edit.reset();
    f.kind = TP_SMELT;
    for (int i = 0; i < 99; ++i)
      w.tick();
    check(f.committed == 2 && be->getItem(0).empty() && be->getItem(2).count == 1 &&
          be->getItem(2).is(blast ? Items::IRON_INGOT : Items::COOKED_BEEF),
          "blast/smoker native ticks");
  }
}

void automatic() {
  Fixture f;
  auto &w = f.world;
  Pos pos{4, 64, 4}, dest{5, 64, 4};
  w.setBlock(dest, Blocks::BREWING_STAND.defaultState(), 3);
  w.setBlock(pos, Blocks::CRAFTER.defaultState().with("orientation", "east_up"), 3);
  auto c = crafterEntityAt(w, pos);
  auto stand = brewingStandEntityAt(w, dest);
  for (int slot : {0, 2, 4})
    c->setItem(slot, itemStack(Items::GLASS));
  Random rng(7);
  f.kind = TP_CRAFT;
  f.veto = true;
  crafterTick(w, pos, w.getBlock(pos), rng);
  check(f.before == 1 && f.original == 3 && f.flags == 0 && stand->getItem(0).empty() &&
        !c->craftingTicksRemaining && c->getItem(4).count == 1, "veto crafter");
  f.veto = false;
  f.edit = 2;
  crafterTick(w, pos, w.getBlock(pos), rng);
  check(f.committed == 1 && stand->getItem(0).is(Items::GLASS_BOTTLE) &&
        stand->getItem(0).count == 2, "crafter output");
  for (int slot : {0, 2, 4})
    check(c->getItem(slot).empty(), "crafter payment");
}

void manual() {
  Fixture f;
  ServerPlayer p(f.world, {4, 64, 4});
  auto m = net::createLocalMenu(f.world, p);
  auto &state = *p.menus;
  state.craftingGrid[0] = itemStack(Items::OAK_LOG, 2);
  f.kind = TP_CRAFT;
  f.veto = true;
  m->click(0, 0, 0);
  check(f.before == 1 && f.flags == 2 && f.original == 4 && state.carriedItem.empty() &&
        state.craftingGrid[0].count == 2, "veto manual");
  f.veto = false;
  for (double invalid : {0., 5., 1.5, std::numeric_limits<double>::quiet_NaN()}) {
    f.edit = invalid;
    m->click(0, 0, 0);
  }
  check(f.failed == 4 && state.craftingGrid[0].count == 2 && state.carriedItem.empty(),
        "invalid edits");
  f.edit = 2;
  m->click(0, 0, 0);
  check(f.committed == 1 && state.craftingGrid[0].count == 1 &&
        state.carriedItem.is(Items::OAK_PLANKS) && state.carriedItem.count == 2,
        "manual output");
}

void tableShift() {
  Fixture f;
  Pos pos{5, 64, 4};
  f.world.setBlock(pos, Blocks::CRAFTING_TABLE.defaultState(), 3);
  ServerPlayer p(f.world, {4, 64, 4});
  auto m = net::createLocalMenu(f.world, p);
  m->openBlock(pos);
  auto &state = *p.menus;
  state.carriedItem = itemStack(Items::OAK_LOG, 3);
  m->click(1, 0, 0);
  check(state.openContainer.has_value(), "crafting table still open");
  auto &slots = state.openContainer->craftingSlots;
  check(slots[0].count == 4 && !f.before, "preview is not a craft");
  f.kind = TP_CRAFT;
  f.vetoAt = 2;
  f.edit = 2;
  check(m->click(0, 0, 1) && f.before == 2 && f.committed == 1 &&
        f.flags == 3 && slots[1].count == 2 && slots[0].count == 4,
        "one decision per table shift batch");
  int planks = 0;
  for (const auto &s : p.inventory)
    if (s.is(Items::OAK_PLANKS))
      planks += s.count;
  check(planks == 2, "shift yield");
}

void trade() {
  Fixture f;
  auto p = std::make_shared<ServerPlayer>(f.world, Vec3{4, 64, 4});
  auto m = net::createLocalMenu(f.world, *p);
  auto v = std::make_shared<Villager>();
  v->position = p->position;
  f.world.addEntity(v);
  MerchantOffer offer;
  offer.baseCostA = itemStack(Items::EMERALD, 2);
  offer.costB = itemStack(Items::PAPER);
  offer.result = itemStack(Items::APPLE, 3);
  v->mutableOffers().offers = {offer};
  v->setTradingPlayer(p);
  m->openTrade(*v);
  f.kind = TP_TRADE;
  auto &state = *p->menus;
  state.carriedItem = offer.costB;
  m->click(0, 0, 0);
  state.carriedItem = offer.baseCostA;
  m->click(1, 0, 0);
  check(state.openContainer.has_value(), "merchant still open");
  auto &slots = state.openContainer->merchantSlots;
  f.veto = true;
  m->click(2, 0, 0);
  check(f.before == 1 && v->offers().offers[0].uses == 0 && slots[0].count == 1 &&
        slots[1].count == 2 && state.carriedItem.empty(), "trade veto");
  f.veto = false;
  f.edit = 2;
  m->click(2, 0, 0);
  check(f.committed == 1 && v->offers().offers[0].uses == 1 && slots[0].empty() &&
        slots[1].empty() && state.carriedItem.count == 2 && state.carriedItem.is(Items::APPLE),
        "trade payment and use");
  m->close();
}

void enchant() {
  Fixture f;
  Pos pos{5, 64, 4};
  f.world.setBlock(pos, Blocks::ENCHANTING_TABLE.defaultState(), 3);
  ServerPlayer p(f.world, {4, 64, 4});
  p.creative = false;
  p.experienceLevel = 30;
  p.enchantmentSeed = 42;
  auto m = net::createLocalMenu(f.world, p);
  m->openBlock(pos);
  auto &state = *p.menus;
  state.carriedItem = itemStack(Items::DIAMOND_SWORD);
  m->click(0, 0, 0);
  state.carriedItem = itemStack(Items::LAPIS_LAZULI, 3);
  m->click(1, 0, 0);
  check(state.openContainer.has_value(), "enchanting table still open");
  auto &slots = state.openContainer->transientSlots;
  f.kind = TP_ENCHANT;
  f.veto = true;
  check(!m->button(2) && f.before == 1 && p.experienceLevel == 30 &&
        p.enchantmentSeed == 42 && slots[1].count == 3 &&
        !EnchantmentHelper::hasAnyEnchantments(slots[0]), "enchant veto");
  auto roll = f.detail;
  f.veto = false;
  f.edit = 1;
  check(m->button(2) && f.committed == 1 && p.experienceLevel == 29 &&
        slots[1].count == 2 && EnchantmentHelper::hasAnyEnchantments(slots[0]) &&
        !roll.empty() && roll == f.detail, "enchant charge and roll");
}
} // namespace

int main() {
  furnace();
  sponge();
  variants();
  automatic();
  manual();
  tableShift();
  trade();
  enchant();
  std::cout << "craft events passed\n";
}
