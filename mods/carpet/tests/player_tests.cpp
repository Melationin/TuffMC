#include "player_commands.hpp"
#include <tuff/world/entity/player_block_interaction.hpp>
#include "world/block/placement_directions.hpp"
#include <tuff/world/entity/item/item_entity.hpp>
#include <tuff/world/entity/mob/allay.hpp>
#include <iostream>
#include <sstream>
#include <tuff/world/block/entity/piston.hpp>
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

void namedDeaths() {
  Fixture f;
  auto log = [&](bool clean, bool messages) {
    cleanLogs = clean;
    f.world.rules.showDeathMessages = messages;
    auto mob = std::make_shared<Allay>();
    mob->setPos({5,64,5});
    mob->setCustomName("Spike");
    f.world.addEntity(mob);
    std::ostringstream output;
    auto *old = std::clog.rdbuf(output.rdbuf());
    mob->die(f.world, DamageSource::fromKind(DamageKind::Generic));
    std::clog.rdbuf(old);
    return output.str().find("Spike") != std::string::npos;
  };
  check(!log(false,true) && !log(true,false) && log(true,true), "named death rule and gamerule");
  cleanLogs = false;
}

void pushFlight(bool enabled, bool box) {
  Fixture f;
  f.run("Bot spawn in creative");
  auto &p = f.bot();
  creativeNoClip = enabled;
  p.flying = true;
  syncPhysics(p);
  if (box) {
    const Pos pos{4,63,4};
    f.world.setBlock(pos, defaultState("shulker_box").with("facing", "up"), 3);
    auto shulker = f.world.getBlockEntity<ShulkerBoxBlockEntity>(pos);
    check(bool(shulker), "missing shulker box");
    shulker->animationStatus = ShulkerAnimationStatus::Opening;
    f.world.tick();
    check(shulker->progress > 0 && (enabled ? p.position.y == 64 : p.position.y > 64),
          "shulker displacement");
  } else {
    const Pos pos{4,64,4};
    f.world.setBlock(pos, defaultState("moving_piston").with("facing", "east"), 3);
    f.world.setPistonEntity(pos, std::make_shared<PistonMovingBlockEntity>(
        pos, defaultState("stone"), Direction::East, false, false));
    pistonTickBlockEntities(f.world);
    check(enabled ? p.position.x == 4.5 : p.position.x < 4.5, "piston displacement");
  }
  creativeNoClip = false;
}

void creativePhysics() {
  Fixture f;
  f.run("Bot spawn in creative");
  auto &p = f.bot();
  p.flying = true;
  p.onGround = true;
  creativeNoClip = true;
  f.world.tick();
  check(p.noPhysics && !p.onGround && !p.isSpectator() && !p.canUsePortal(true),
        "creative flight must phase without becoming spectator");
  p.setInventoryItem(0, itemStack("minecraft:stone", 4));
  auto place = [&] {
    PlayerBlockInteraction(f.world, p).useOn({{4,63,4}, Direction::Up, .5,1,.5,false}, 0);
    return f.world.getBlock({4,64,4}).is(Blocks::STONE);
  };
  check(place(), "creative flight may place in self");
  f.world.setBlock({4,64,4}, defaultState("air"), 3);
  auto other = std::make_shared<ServerPlayer>(f.world, p.position, "Other");
  f.world.addEntity(other);
  check(!place(), "another player must still obstruct placement");
  other->setPos({9,64,9});
  p.flying = false;
  syncPhysics(p);
  check(!p.noPhysics && p.canUsePortal(false) && !place(), "landing restores collision");
  p.flying = true;
  p.creative = false;
  syncPhysics(p);
  check(!p.noPhysics, "survival flight must not phase");
  creativeNoClip = false;
  BlockPlaceContext ctx;
  ctx.sourceEntity = &p;
  ctx.playerYaw = p.yaw = 90;
  p.setYHeadRot(0);
  check(placementDirections(ctx)[0] == Direction::South, "view yaw before aiStep");
  placementRotationFix = true;
  check(placementDirections(ctx)[0] == Direction::West, "current yaw when fixed");
  placementRotationFix = false;
  const Aabb target{25,64,4,26,66,5};
  check(!inBlockRange({.5,.5,.5},{31,0,0},5) && !p.isWithinEntityInteractionRange(target,0),
        "ordinary reach");
  antiCheatDisabled = true;
  check(inBlockRange({.5,.5,.5},{31,0,0},5) && !inBlockRange({.5,.5,.5},{32,0,0},5)
        && p.isWithinEntityInteractionRange(target,0), "extended reach strict limit");
  antiCheatDisabled = false;
}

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
  check(p.yaw == -5 && p.pitch == 40, "look relative to command source");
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

void modesAndSuggestions() {
  Fixture f;
  f.run("Bot spawn in spectator");
  auto &p = f.bot();
  check(p.isSpectator() && p.flying && p.noPhysics && !p.mayBuild && !p.creative,
        "spectator abilities");
  auto suggests = [&](std::string line, std::string value) {
    auto choices = f.dispatcher.suggestions(line, f.src).texts;
    check(std::count(choices.begin(), choices.end(), value) == 1, "missing suggestion " + value);
  };
  for (auto name : {"Steve", "Alex", "Bot"})
    suggests("player ", name);
  suggests("player Bot dropS", "dropStack");
  suggests("player Bot swap", "swapHands");
  suggests("player Bot spawn in ", "adventure");
  p.setInventoryItem(0, itemStack("minecraft:stone", 2));
  f.run("Bot drop once");
  f.world.tick();
  check(!p.dropAction.interval && p.getInventoryItem(0).count == 2,
        "spectator consumes action without executing");
  f.run("Bot kill");
  f.run("Bot spawn in adventure");
  check(f.bot().adventure && !f.bot().mayBuild && !f.bot().flying &&
        !f.bot().creative && !f.bot().isSpectator(), "adventure abilities");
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
  check(p.yaw == 280 && p.pitch == 15, "turn degrees and clamp");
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
  f.run("Bot use once");
  f.world.tick();
  check(!p.isUsingItem() && p.getInventoryItem(0).count == 2, "once releases same tick");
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

  Fixture special;
  special.run("Bot spawn in survival");
  auto &bot = special.bot();
  const Pos clicked{4, 65, 7}, target{4, 65, 6};
  special.world.setBlock(clicked, defaultState("stone"), 3);
  auto useOnce = [&] {
    special.run("Bot use");
    special.world.tick();
  };

  // The old simple placement path excluded all block entities.
  ItemComponentData hive;
  hive.getOrEmplace<ComponentId::BlockState>()["honey_level"] = "3";
  bot.setInventoryItem(0, withItemComponents(itemStack("minecraft:bee_nest", 1),
                                             std::move(hive)));
  useOnce();
  check(special.world.getBlock(target).is(Blocks::BEE_NEST) &&
        special.world.getBlock(target).getView("honey_level") == "3" &&
        special.world.getBlockEntity<BeehiveBlockEntity>(target) &&
        bot.getInventoryItem(0).empty(), "place bee nest with block state and block entity");

  special.world.setBlock(target, defaultState("air"), 3);
  bot.mayBuild = false;
  bot.setInventoryItem(0, itemStack("minecraft:dirt", 2));
  useOnce();
  check(special.world.getBlock(target).isAir() && bot.getInventoryItem(0).count == 2,
        "adventure placement requires can_place_on");
  ItemComponentData allowed;
  auto predicate = nbt::Tag::makeCompound();
  predicate.put("blocks", nbt::Tag::makeString("minecraft:stone"));
  allowed.setExtra("minecraft:can_place_on", std::move(predicate));
  bot.setInventoryItem(0, withItemComponents(itemStack("minecraft:dirt", 2),
                                             std::move(allowed)));
  useOnce();
  check(special.world.getBlock(target).is(Blocks::DIRT) && bot.getInventoryItem(0).count == 1,
        "adventure placement checks clicked stone, not adjacent air");

  bot.mayBuild = true;
  special.world.setBlock({4, 65, 5}, defaultState("stone"), 3);
  bot.setInventoryItem(0, itemStack("minecraft:stone", 2));
  useOnce();
  check(special.world.getBlock({4, 65, 4}).isAir() && bot.getInventoryItem(0).count == 2,
        "solid placement intersecting player must not consume a block");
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

void actionTiming() {
  Fixture f;
  f.run("Bot spawn");
  auto &p = f.bot();
  const Pos lever{4, 65, 7}, wall{4, 65, 6};
  f.world.setBlock({4, 65, 8}, defaultState("stone"), 3);
  f.world.setBlock(lever, defaultState("lever").with("face", "wall").with("facing", "north"), 3);
  f.world.setBlock(wall, defaultState("stone"), 3);
  auto powered = [&] { return f.world.getBlock(lever).getView("powered") == "true"; };
  f.run("Bot attack once");
  f.run("Bot use once");
  f.world.tick();
  check(f.world.getBlock(wall).isAir() && powered(), "retry use behind broken block");
  f.run("Bot use interval 1");
  f.run("Bot attack interval 2");
  for (int i = 0; i < 4; ++i) {
    f.world.tick();
    check(powered() == (i % 2 == 1) && p.attackAction.remaining == 2,
          "interval 1 taps each tick and suspends attack countdown");
  }
  f.run("Bot use interval 3");
  f.world.tick();
  check(p.attackAction.remaining == 1, "waiting use should not suspend attack");
  f.run("Bot stop");
  f.run("Bot jump continuous");
  f.world.tick();
  check(p.jumping, "held jump input");
  f.run("Bot jump interval 2");
  check(!p.jumping, "replacement releases held jump immediately");
  f.world.tick();
  check(!p.jumping, "jump interval waiting");
  f.world.tick();
  check(p.jumping, "jump interval due");
  f.world.tick();
  check(!p.jumping, "jump interval released");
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

void mining() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  const Pos target{4, 65, 7};
  f.world.setBlock(target, defaultState("stone"), 3);
  p.setInventoryItem(0, itemStack("minecraft:diamond_pickaxe"));
  f.world.tick();
  p.mayBuild = false;
  f.run("Bot attack continuous");
  for (int i = 0; i < 12; ++i)
    f.world.tick();
  check(f.world.getBlock(target).is(Blocks::STONE), "adventure break denied");
  p.mayBuild = true;
  for (int i = 0; i < 3; ++i)
    f.world.tick();
  f.run("Bot stop");
  for (int i = 0; i < 10; ++i)
    f.world.tick();
  check(f.world.getBlock(target).is(Blocks::STONE) &&
        p.getInventoryItem(0).damageValue() == 0, "stop aborts survival mining");
  f.run("Bot attack continuous");
  for (int i = 0; i < 20 && !f.world.getBlock(target).isAir(); ++i)
    f.world.tick();
  check(f.world.getBlock(target).isAir() && p.getInventoryItem(0).damageValue() == 1,
        "mine stone once with wear");
  int count = 0;
  for (const auto &entity : f.world.entities)
    if (auto *drop = dynamic_cast<ItemEntity *>(entity.get());
        drop && drop->item.id() == "minecraft:cobblestone")
      count += drop->item.count;
  check(count == 1, "survival harvest drops once");

  Fixture creative;
  creative.run("Bot spawn in creative");
  creative.world.setBlock(target, defaultState("stone"), 3);
  creative.run("Bot attack");
  creative.world.tick();
  check(creative.world.getBlock(target).isAir(), "instant creative mining");
  creative.world.setBlock(target, defaultState("command_block"), 3);
  creative.run("Bot attack continuous");
  for (int i = 0; i < 10; ++i)
    creative.world.tick();
  check(creative.world.getBlock(target).is(Blocks::COMMAND_BLOCK), "game master protection");
}

void localPolicy() {
  Fixture f;
  const Pos target{4, 65, 7};
  f.world.worldSpawn = {4, 63, 4};
  bool operators = true;
  f.ctx.spawnProtected = [&](const World &w, Pos pos) {
    return operators && withinSpawnProtection(w, w.dimensionId(), pos, 3);
  };
  f.run("Bot spawn in creative");
  auto &p = f.bot();
  f.world.setBlock(target, defaultState("stone"), 3);
  f.run("Bot attack");
  f.world.tick();
  check(f.world.getBlock(target).is(Blocks::STONE), "creative bot respects protected edge");
  p.setInventoryItem(0, itemStack("minecraft:dirt", 1));
  f.run("Bot use");
  f.world.tick();
  check(f.world.getBlock({4, 65, 6}).isAir(), "no placement against protected block");
  f.run("Bot stop");
  operators = false;
  f.run("Bot attack continuous");
  for (int i = 0; i < 5; ++i)
    f.world.tick();
  check(f.world.getBlock(target).is(Blocks::STONE), "stop reset creative hit delay");
  f.world.tick();
  check(f.world.getBlock(target).isAir(), "operator changes update protection");
}

void localMenus() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto cart = std::make_shared<MinecartHopper>(f.world, Vec3{4.5, 64, 6.5});
  cart->enabled = false;
  cart->setContainerItem(0, itemStack("minecraft:stone", 7));
  f.world.addEntity(cart);
  f.run("Bot look at 4.5 64.4 6.5");
  f.run("Bot use");
  f.world.tick();
  f.run("Bot quickMove 0");
  check(cart->getContainerItem(0).empty() && f.bot().getInventoryItem(8).count == 7,
        "open hopper minecart and take items");
  cart->discard();
  f.run("Bot quickMove 40", false);
  check(f.bot().getInventoryItem(8).count == 7, "discarded cart cannot accept items");

  Fixture bed;
  bed.run("Bot spawn in survival");
  bed.world.setDayTime(14000);
  auto state = defaultState("red_bed").with("facing", "south");
  bed.world.setBlock({4, 64, 6}, state.with("part", "foot"), 2);
  bed.world.setBlock({4, 64, 7}, state.with("part", "head"), 2);
  bed.run("Bot look at 4.5 64.3 6.5");
  bed.run("Bot use");
  bed.world.tick();
  check(bed.bot().isSleeping() && bed.bot().respawnPos == Pos{4,64,7}, "sleep at bed head");
}

void storage() {
  Fixture f;
  f.run("Bot spawn in survival");
  auto &p = f.bot();
  const Pos pos{4, 65, 7};
  f.world.setBlock(pos, defaultState("chest"), 3);
  auto chest = f.world.containerEntity(pos);
  check(bool(chest), "chest exists");
  chest->setItem(0, itemStack("minecraft:stone", 5));
  p.setInventoryItem(7, itemStack("minecraft:stone", 63));
  f.run("Bot quickMove 0", false);
  f.run("Bot use");
  f.world.tick();
  check(chest->openCount == 1, "open chest");
  f.run("Bot quickMove 0");
  check(chest->getItem(0).empty() && p.getInventoryItem(7).count == 64 &&
        p.getInventoryItem(8).count == 4, "merge before reverse hotbar fill");
  f.run("Bot quickMove 62");
  check(chest->getItem(0).count == 4 && p.getInventoryItem(8).empty(), "put back");
  f.run("Bot stop");
  check(chest->openCount == 1, "stop must leave menus open");
  f.run("Bot close");
  check(chest->openCount == 0, "explicit close");
  f.run("Bot use");
  f.world.tick();
  f.world.setBlock(pos, defaultState("air"), 3);
  f.world.setBlock(pos, defaultState("chest"), 3);
  f.run("Bot quickMove 0", false);
  f.world.tick();
  check(f.world.containerEntity(pos)->openCount == 0, "replacement not opened");
  f.run("Bot use");
  f.world.tick();
  f.run("Bot kill");
  f.world.tick();
  check(f.world.containerEntity(pos)->openCount == 0, "close on removal");
}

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
  tuff::carpet::creativePlayersLoadChunks = false;
  f.world.tick();
  check(players.empty(), "creative chunk tickets disabled");
  tuff::carpet::creativePlayersLoadChunks = true;
  f.world.tick();
  check(players.size() == 1, "creative chunk tickets restored");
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
  namedDeaths();
  for (bool enabled : {false, true}) {
    pushFlight(enabled, false);
    pushFlight(enabled, true);
  }
  creativePhysics();
  commands();
  modesAndSuggestions();
  permissions();
  directions();
  inventoryActions();
  mounts();
  heldItems();
  placement();
  useEntity();
  cauldron();
  movement();
  actionTiming();
  interaction();
  pickup();
  mining();
  storage();
  localPolicy();
  localMenus();
  dimensions();
  tickets();
  std::cout << "Carpet player tests passed\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
