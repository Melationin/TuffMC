#include "player_commands.hpp"
#include <tuff/world/entity/item/item_entity.hpp>
#include <tuff/world/entity/mob/allay.hpp>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::carpet;

void check(bool ok, const std::string &message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Fixture {
  World world;
  Dispatcher dispatcher;
  Context ctx;
  Source src;

  Fixture() {
    installPlayer(dispatcher);
    ctx.world = src.world = &world;
    src.permissionLevel = 2;
    src.position = {4.5, 64, 4.5};
    world.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z)
        world.setBlock({x, 63, z}, defaultState("stone"), 2);
  }

  void run(std::string line, bool expected = true) {
    src.hadFailure = false;
    const int result = dispatcher.run("player " + line, src, ctx);
    check(expected ? result == 1 && !src.hadFailure : result < 0 || (result == 0 && src.hadFailure),
          "unexpected result " + std::to_string(result) + " for " + line);
  }

  FakePlayer &bot() {
    auto *p = dynamic_cast<FakePlayer *>(findPlayer(ctx, src, "Bot"));
    check(p != nullptr, "missing Bot");
    return *p;
  }
};

void commands() {
  Fixture f;
  auto human = std::make_shared<ServerPlayer>(f.world, Vec3{10, 64, 10}, "User");
  f.world.addEntity(human);
  human->zza = 1;
  for (auto cmd : {"USER spawn", "uSer kill", "User stop", "User move left", "User hotbar 3"})
    f.run(cmd, false);
  check(!human->isRemoved() && human->zza == 1 && human->xxa == 0 &&
        human->selectedSlot == 0, "human changed");
  f.src.permissionLevel = 1;
  f.run("Bot spawn", false);
  f.src.permissionLevel = 2;
  f.run("Bot spawn at 32 64 32", false);
  f.run("Bot spawn in invalid", false);
  f.run("abcdefghijklmnopq spawn", false);
  f.src.yaw = 30;
  f.run("Bot spawn at ~1 ~ ~ facing ~60 20");
  auto &p = f.bot();
  check(p.position.x == 5.5 && p.position.z == 4.5 && p.yaw == 90 &&
        p.pitch == 20 && p.creative && p.permissionLevel == 0, "spawn pose or permissions");
  f.run("bot spawn", false);
  f.run("Bot look ~10 ~-5");
  check(p.yaw == 40 && p.pitch == -5, "look relative to command source");
  f.run("bot hotbar 10", false);
  f.run("bot attack interval 0", false);
  f.src.permissionLevel = 1;
  f.run("bot kill", false);
  f.src.permissionLevel = 2;
  f.run("bOt kill");
  check(p.isRemoved() && !findPlayer(f.ctx, f.src, "Bot"), "kill");
  f.run("Bot spawn");
  check(f.bot().position.x == 4.5 && f.bot().yaw == 30, "spawn defaults");
}

void permissions() {
  Fixture f;
  f.src.permissionLevel = 0;
  commandPlayer = "true";
  f.run("Bot spawn in creative", false);
  f.run("Bot spawn at 4 64 4 facing 0 0 in minecraft:overworld in creative", false);
  f.run("Bot spawn");
  check(!f.bot().creative, "non-op gained creative");
  commandPlayer = "false";
  f.src.permissionLevel = 4;
  f.run("Bot kill", false);
  commandPlayer = "3";
  f.src.permissionLevel = 2;
  f.run("Bot swapHands", false);
  f.src.permissionLevel = 3;
  f.run("Bot kill");
  commandPlayer = "ops";
}

void directions() {
  Fixture f;
  f.run("Bot spawn");
  auto &p = f.bot();
  f.run("Bot turn left");
  check(p.yaw == -90, "turn left");
  f.run("Bot turn back");
  check(p.yaw == 90, "turn back");
  f.run("Bot turn right");
  f.run("Bot turn 15 100");
  check(p.yaw == 195 && p.pitch == 90, "turn degrees and clamp");
  f.run("Bot look at 7.5 65.62 4.5");
  check(std::abs(p.yaw + 90) < 0.001 && std::abs(p.pitch) < 0.01, "look at eye level");
  f.run("Bot look at 4.5 63 4.5");
  check(p.pitch == 90, "look down at position");
}

void inventoryActions() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  p.setInventoryItem(0, itemStack("minecraft:stone", 6));
  p.setInventoryItem(40, itemStack("minecraft:diamond", 3));
  f.run("Bot swapHands");
  check(p.getInventoryItem(0).count == 6, "early swap");
  f.world.tick();
  check(p.getInventoryItem(0).id() == "minecraft:diamond" &&
        p.getInventoryItem(40).count == 6, "swapHands");
  f.run("Bot drop offhand");
  check(p.getInventoryItem(40).count == 5, "drop offhand");
  int drops = 0;
  for (auto *e : f.world.entitiesIn(p.boundingBox().inflate(2))) {
    if (auto *it = dynamic_cast<ItemEntity *>(e)) {
      ++drops;
      check(it->item.count == 1 && it->item.id() == "minecraft:stone" &&
            it->pickupDelay == 40 && it->thrower == p.uuid && it->deltaMovement.z > 0,
            "drop metadata or direction");
    }
  }
  check(drops == 1, "drop did not spawn exactly one item");
  f.run("Bot dropStack 41", false);
  f.run("Bot drop interval 2");
  f.world.tick();
  check(p.getInventoryItem(0).count == 3, "early interval drop");
  f.world.tick();
  check(p.getInventoryItem(0).count == 2, "interval drop");
  f.run("Bot stop");
  f.world.tick();
  f.world.tick();
  check(p.getInventoryItem(0).count == 2, "stop did not cancel drop");
  f.run("Bot dropStack 40");
  check(p.getInventoryItem(40).empty(), "numeric dropStack");
  p.setInventoryItem(9, itemStack("minecraft:apple", 2));
  f.run("Bot drop all");
  check(p.getInventoryItem(0).count == 1 && p.getInventoryItem(9).count == 1,
        "drop all should take one per slot");
  f.run("Bot dropStack all");
  check(p.getInventoryItem(0).empty() && p.getInventoryItem(9).empty(), "dropStack all");
}

void mounts() {
  Fixture f;
  f.run("Bot spawn");
  auto &p = f.bot();
  auto human = std::make_shared<ServerPlayer>(f.world, Vec3{4.6, 64, 4.5}, "User");
  f.world.addEntity(human);
  f.run("Bot mount anything", false);
  f.run("User mount", false);
  f.run("User drop all", false);
  f.run("User swapHands", false);
  auto cart = std::make_shared<Minecart>(f.world, Vec3{6, 64, 4.5});
  f.world.addEntity(cart);
  f.run("Bot mount");
  check(p.getVehicle() == cart && cart->isVehicle(), "minecart mount");
  f.run("Bot dismount");
  check(!p.isPassenger() && !cart->isVehicle(), "dismount");
  f.run("Bot mount anything");
  f.run("Bot kill");
  check(!cart->isVehicle() && !human->isPassenger(), "kill leaves rider");
}

int countType(Fixture &f, std::string_view type) {
  int count = 0;
  for (auto *e : f.world.entitiesIn(f.bot().boundingBox().inflate(12)))
    if (!e->isRemoved() && e->typeName() == type)
      ++count;
  return count;
}

void heldItems() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  p.setInventoryItem(40, itemStack("minecraft:snowball", 2));
  f.run("Bot use");
  f.world.tick();
  check(p.getInventoryItem(40).count == 1 && countType(f, "minecraft:snowball") == 1,
        "offhand snowball");
  p.setInventoryItem(40, {});
  p.setInventoryItem(0, itemStack("minecraft:apple", 2));
  p.foodData.foodLevel = 10;
  f.run("Bot use continuous");
  f.world.tick();
  check(p.isUsingItem() && p.foodData.foodLevel == 10, "food consumed instantly");
  f.run("Bot stop");
  check(!p.isUsingItem() && p.getInventoryItem(0).count == 2, "stop eating");
  f.run("Bot use continuous");
  for (int i = 0; i < 32; ++i)
    f.world.tick();
  check(p.foodData.foodLevel == 14 && p.getInventoryItem(0).count == 1, "eat apple");
  f.run("Bot stop");
  p.setInventoryItem(0, itemStack("minecraft:bow", 1));
  p.setInventoryItem(9, itemStack("minecraft:arrow", 2));
  f.run("Bot use continuous");
  for (int i = 0; i < 21; ++i)
    f.world.tick();
  check(p.isUsingItem() && p.getInventoryItem(9).count == 2, "bow charge");
  f.run("Bot stop");
  check(!p.isUsingItem() && p.getInventoryItem(9).count == 1 &&
        countType(f, "minecraft:arrow") == 1, "bow release");
}

void useEntity() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  auto allay = std::make_shared<Allay>();
  allay->setPos({4.5, 65.4, 6.5});
  f.world.addEntity(allay);
  p.setInventoryItem(0, itemStack("minecraft:diamond", 2));
  f.run("Bot use");
  f.world.tick();
  check(p.getInventoryItem(0).count == 1 &&
        allay->getItemBySlot(EquipmentSlot::MainHand).id() == "minecraft:diamond",
        "allay did not receive one diamond");
}

void cauldron() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  f.world.setBlock({4, 65, 7}, defaultState("cauldron"), 3);
  p.setInventoryItem(40, itemStack("minecraft:water_bucket", 1));
  f.run("Bot use");
  f.world.tick();
  check(f.world.getBlock({4, 65, 7}).nameView() == "minecraft:water_cauldron" &&
        p.getInventoryItem(40).id() == "minecraft:bucket" && p.getInventoryItem(0).empty(),
        "offhand bucket should fill cauldron");
}

void placement() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  f.world.setBlock({4, 65, 7}, defaultState("stone"), 3);
  p.setInventoryItem(0, itemStack("minecraft:dirt", 2));
  f.run("Bot use");
  f.world.tick();
  check(f.world.getBlock({4, 65, 6}).nameView() == "minecraft:dirt" &&
        p.getInventoryItem(0).count == 1, "place held block");
  p.setInventoryItem(0, itemStack("minecraft:flint_and_steel", 1));
  f.world.setBlock({4, 64, 5}, defaultState("stone"), 3);
  f.run("Bot use");
  f.world.tick();
  check(f.world.getBlock({4, 65, 5}).nameView() == "minecraft:fire", "use flint and steel");
}

void movement() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  check(!p.creative && !p.isClientAuthoritative(), "survival bot");
  check(p.entityInteractionRange() == 3 && p.blockInteractionRange() == 4.5, "survival reach");
  f.run("Bot move forward");
  f.run("Bot move left");
  f.run("Bot sprint");
  f.run("Bot sneak");
  f.world.tick();
  check(p.zza == 0.3f && p.xxa == 0.3f && !p.isSprinting() && p.isShiftKeyDown(),
        "diagonal sneaking");
  f.run("Bot sprint");
  check(!p.isShiftKeyDown() && p.isSprinting(), "sprint cancels sneak");
  f.run("Bot move");
  check(!p.zza && !p.xxa && !p.isSprinting(), "clear movement");
  f.run("Bot move forward");
  for (int i = 0; i < 8; ++i)
    f.world.tick();
  check(p.position.z > 5 && p.onGround, "forward movement");
  f.run("Bot jump once");
  f.world.tick();
  check(p.position.y > 64, "jump");
  f.run("Bot sprint");
  f.run("Bot attack continuous");
  f.run("Bot use continuous");
  f.run("Bot jump continuous");
  f.run("Bot stop");
  check(!p.isSprinting() && !p.isShiftKeyDown() && !p.zza && !p.xxa &&
        !p.attackAction.interval && !p.jumpAction.interval && !p.useAction.interval,
        "stop actions");
  for (int i = 0; i < 30; ++i)
    f.world.tick();
  check(p.onGround && p.position.y == 64, "land after stop");
}

void interaction() {
  Fixture f;
  f.run("Bot spawn");
  auto &p = f.bot();
  const Pos lever{4, 65, 7};
  f.world.setBlock({4, 65, 8}, defaultState("stone"), 3);
  f.world.setBlock(lever, defaultState("lever").with("face", "wall").with("facing", "north"), 3);
  auto powered = [&] { return f.world.getBlock(lever).getView("powered") == "true"; };
  p.setInventoryItem(0, itemStack("minecraft:dirt", 2));
  f.run("Bot use interval 2");
  f.world.tick();
  check(!powered(), "use early");
  f.world.tick();
  check(powered() && p.getInventoryItem(0).count == 2, "held block overrides lever");
  p.setInventoryItem(0, {});
  f.run("Bot stop");
  f.world.tick();
  f.world.tick();
  check(powered(), "stop did not cancel use");
  f.run("Bot use");
  f.world.tick();
  check(!powered(), "lever did not turn off");
  f.run("Bot use continuous");
  for (int i = 0; i < 5; ++i) {
    f.world.tick();
    check(powered() == (i < 4), "continuous use cooldown");
  }
  f.run("Bot stop");
  auto target = std::make_shared<LivingEntity>("minecraft:zombie");
  target->setPos({4.5, 64, 6.5});
  f.world.addEntity(target);
  const float hp = target->health();
  f.world.setBlock({4, 65, 5}, defaultState("stone"), 3);
  f.run("Bot attack");
  f.world.tick();
  check(target->health() == hp, "attack through wall");
  f.world.setBlock({4, 65, 5}, defaultState("air"), 3);
  f.run("Bot use once");
  f.run("Bot attack continuous");
  f.world.tick();
  check(!powered() && target->health() == hp && p.attackStrengthTicker == 1,
        "entity occlusion or held attack");
  f.run("Bot attack once");
  f.world.tick();
  check(target->health() < hp && p.attackStrengthTicker <= 1, "attack missed");
}

void pickup() {
  Fixture f;
  f.run("Bot spawn in survival");
  f.run("Bot hotbar 4");
  auto &p = f.bot();
  p.setInventoryItem(3, itemStack("minecraft:stone", 62));
  p.setInventoryItem(40, itemStack("minecraft:stone", 63));
  auto item = std::make_shared<ItemEntity>(f.world, p.position, itemStack("minecraft:stone", 8));
  item->pickupDelay = 0;
  f.world.addEntity(item);
  f.world.tick();
  check(item->isRemoved() && p.getInventoryItem(3).count == 64 &&
        p.getInventoryItem(40).count == 64 && p.getInventoryItem(0).count == 5,
        "pickup order");
  for (int slot = 0; slot < 36; ++slot)
    p.setInventoryItem(slot, itemStack("minecraft:stone", slot == 3 ? 62 : 64));
  auto rest = std::make_shared<ItemEntity>(f.world, p.position,
                                          itemStack("minecraft:stone", 7), Vec3{});
  rest->setTarget(EntityUuid{1, 2, 3, 4});
  f.world.addEntity(rest);
  f.world.tick();
  check(p.getInventoryItem(3).count == 62 && rest->item.count == 7, "owner restriction");
  rest->setTarget(p.uuid);
  f.world.tick();
  check(!rest->isRemoved() && rest->item.count == 5 && p.getInventoryItem(3).count == 64,
        "survival partial pickup");
  f.world.tick();
  check(!rest->isRemoved() && rest->item.count == 5, "full survival inventory");
}

struct MemoryStore final : RawChunkStore {
  StoreReadResult readChunk(const ChunkTicketPos &) override { return {StoreReadStatus::Missing}; }
  StoreWriteResult writeChunk(const ChunkTicketPos &, std::span<const std::uint8_t>, int) override {
    return {true};
  }
};

void dimensions() {
  ServerWorldSet levels;
  auto dimension = std::make_unique<DimensionLevel>();
  dimension->stem.id = "minecraft:the_nether";
  dimension->world = std::make_unique<World>();
  dimension->world->loadChunk(0, 0);
  levels.levels().push_back(std::move(dimension));
  Fixture f;
  f.ctx.worlds = &levels;
  f.run("Bot spawn at 4.5 64 4.5 facing 90 0 in minecraft:the_nether in survival");
  check(f.world.players().empty() && !f.bot().creative, "wrong spawn dimension");
  f.run("bot spawn", false);
  f.run("bot kill");
  check(!findPlayer(f.ctx, f.src, "bot"), "cross-dimension kill");
}

void tickets() {
  Fixture f;
  WorldChunkManager manager(f.world, std::make_shared<MemoryStore>(), 2, 2);
  f.ctx.chunkManagerForWorld = [&](World *w) { return w == &f.world ? &manager : nullptr; };
  f.run("Bot spawn at -0.5 64 32");
  const auto &players = manager.ticketSources().players();
  check(players.size() == 1 && players.begin()->second.center == ChunkTicketPos{-1, 2},
        "spawn ticket");
  f.world.tick();
  check(f.bot().position.y == 64 && f.bot().deltaMovement.y == 0, "unloaded spawn fell");
  f.bot().setPos({4.5, 64, 4.5});
  f.world.tick();
  check(players.begin()->second.center == ChunkTicketPos{0, 0}, "move ticket");
  f.run("Bot kill");
  check(players.empty(), "ticket leak");
  manager.addPlayer(1, {0, 0});
  f.run("Bot spawn in survival");
  check(players.size() == 2, "real ticket overwritten");
  f.bot().setPos({4.5, double(f.world.maxY() + 1), 4.5});
  f.world.tick();
  check(f.bot().deltaMovement.y < 0, "above build limit stalled");
  f.bot().setHealth(0);
  f.world.tick();
  check(!findPlayer(f.ctx, f.src, "Bot") && players.size() == 1 && players.contains(1),
        "death must release only the bot ticket");
  manager.removePlayer(1);
}
} // namespace

int main() try {
  commands();
  permissions();
  directions();
  inventoryActions();
  mounts();
  heldItems();
  placement();
  useEntity();
  cauldron();
  movement();
  interaction();
  pickup();
  dimensions();
  tickets();
  std::cout << "Carpet player tests passed\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
