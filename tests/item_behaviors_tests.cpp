#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/mob/villager.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/entity/projectiles.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/item/item_use.hpp"
#include "redstone/world/item/potion.hpp"
#include "redstone/world/level/world.hpp"
#ifdef REDSTONE_HAVE_PROTOCOL
#include "redstone/network/session.hpp"
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace redstone;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "item_behaviors_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define CHECK(cond) require((cond), #cond, __LINE__)

void loadFloor(World &world, int minCx = -1, int maxCx = 1, int minCz = -1,
               int maxCz = 1) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, 63, cz * 16 + lz},
                         Blocks::STONE.defaultState(), 18);
        }
      }
    }
  }
}

std::shared_ptr<ServerPlayer> makePlayer(World &world, Vec3 pos,
                                         bool creative = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, "Tester");
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

void testPotionRegistryAndPotions() {
  const auto potions = allPotions();
  CHECK(potions.size() == 46);
  CHECK(potions.front().registryId == 0);
  CHECK(potions.front().name == "minecraft:water");
  CHECK(potions.front().isWater());
  CHECK(potions.back().registryId == 45);
  CHECK(potions.back().name == "minecraft:infested");

  for (int id = 0; id < 46; ++id) {
    const PotionDef *byId = potionByRegistryId(id);
    CHECK(byId != nullptr);
    CHECK(byId->registryId == id);
    const PotionDef *byFull = potionByName(byId->name);
    CHECK(byFull == byId);
    const std::string_view shortName = byId->name.substr(10);
    CHECK(potionByName(shortName) == byId);
  }
  CHECK(potionByRegistryId(-1) == nullptr);
  CHECK(potionByRegistryId(46) == nullptr);
  CHECK(potionByName("minecraft:nonexistent") == nullptr);

  // Drinkable PotionItem + glass_bottle remainder
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemStack swift = makePotionStack("minecraft:potion", "swiftness", 1);
  CHECK(swift.components && swift.components->potionId == "minecraft:swiftness");
  ItemUseParams up;
  up.eyePos = {4.5, 65.62, 4.5};
  up.player = player.get();
  up.creative = false;
  auto res = useItemInAir(world, swift, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(swift.id() == "minecraft:glass_bottle");
  CHECK(swift.count == 1);
  CHECK(player->hasEffect(MobEffectId::Speed));

  // MilkBucketItem clears active effects and returns bucket
  ItemStack milk = itemStack(Items::MILK_BUCKET, 1);
  res = useItemInAir(world, milk, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(milk.id() == "minecraft:bucket");
  CHECK(!player->hasEffect(MobEffectId::Speed));

  // LingeringPotionItem throws ThrownLingeringPotion and spawns AreaEffectCloud
  ItemStack lingering =
      makePotionStack("minecraft:lingering_potion", "healing", 1);
  res = useItemInAir(world, lingering, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(lingering.empty());
  auto *thrownLingering =
      dynamic_cast<ThrownLingeringPotion *>(world.entities.back().get());
  CHECK(thrownLingering != nullptr);
  thrownLingering->setPos({4.5, 64.2, 5.5});
  thrownLingering->deltaMovement = {0.0, -0.5, 0.0};
  for (int t = 0; t < 5 && !thrownLingering->isRemoved(); ++t)
    world.tick();
  CHECK(thrownLingering->isRemoved());
  CHECK(dynamic_cast<AreaEffectCloud *>(world.entities.back().get()) != nullptr);

  // SplashPotionItem throw + splash (undead heal/harm inversion + water fire extinguish)
  player->setHealth(10.0f);
  auto zombie = createMob(world, "minecraft:zombie");
  CHECK(zombie != nullptr);
  zombie->setPos({4.5, 64.0, 6.5});
  zombie->setHealth(20.0f);
  world.addEntity(zombie);

  ItemStack splashHeal =
      makePotionStack("minecraft:splash_potion", "minecraft:healing", 1);
  up.pitch = 90.0f;
  res = useItemInAir(world, splashHeal, up);
  CHECK(res.outcome == InteractionOutcome::Success);
  CHECK(splashHeal.empty());
  auto *thrownHeal =
      dynamic_cast<ThrownPotion *>(world.entities.back().get());
  CHECK(thrownHeal != nullptr);
  CHECK(thrownHeal->effects().size() == 1);
  CHECK(thrownHeal->effects()[0].effect == MobEffectId::InstantHealth);
  // Move thrown potion directly near player & zombie and tick to hit ground
  thrownHeal->setPos({4.5, 64.2, 5.5});
  thrownHeal->deltaMovement = {0.0, -0.5, 0.0};
  for (int t = 0; t < 5 && !thrownHeal->isRemoved(); ++t)
    world.tick();
  CHECK(thrownHeal->isRemoved());
  CHECK(player->health() > 10.0f);
  CHECK(zombie->health() < 20.0f);

  // InstantDamage heals undead and hurts living
  const float zombieBeforeHarm = zombie->health();
  const float playerBeforeHarm = player->health();
  auto harmPotion = std::make_shared<ThrownPotion>(
      makePotionStack("minecraft:splash_potion", "minecraft:harming", 1));
  harmPotion->setPos({4.5, 64.2, 5.5});
  harmPotion->deltaMovement = {0.0, -0.5, 0.0};
  world.addEntity(harmPotion);
  for (int t = 0; t < 5 && !harmPotion->isRemoved(); ++t)
    world.tick();
  CHECK(harmPotion->isRemoved());
  CHECK(zombie->health() > zombieBeforeHarm);
  CHECK(player->health() < playerBeforeHarm);

  // Water splash potion extinguishes burning mob
  world.setBlock({4, 68, 6}, Blocks::STONE.defaultState(), 3);
  zombie->igniteForTicks(200);
  CHECK(zombie->isOnFire());
  auto waterPotion = std::make_shared<ThrownPotion>(
      makePotionStack("minecraft:splash_potion", "minecraft:water", 1));
  waterPotion->setPos({4.5, 64.2, 6.5});
  waterPotion->deltaMovement = {0.0, -0.5, 0.0};
  world.addEntity(waterPotion);
  for (int t = 0; t < 5 && !waterPotion->isRemoved(); ++t)
    world.tick();
  CHECK(waterPotion->isRemoved());
  CHECK(!zombie->isOnFire());
}

void testSpawnEggsAndMobBuckets() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {2.5, 64.0, 2.5}, false);

  // useOn block for multiple spawn egg varieties + customName transfer
  const std::pair<const Item *, std::string_view> eggs[] = {
      {&Items::PIG_SPAWN_EGG, "minecraft:pig"},
      {&Items::VILLAGER_SPAWN_EGG, "minecraft:villager"},
      {&Items::PIGLIN_SPAWN_EGG, "minecraft:piglin"},
      {&Items::ENDERMAN_SPAWN_EGG, "minecraft:enderman"},
      {&Items::SHULKER_SPAWN_EGG, "minecraft:shulker"},
  };
  ItemUseOnParams on;
  on.clickedFace = Direction::Up;
  on.creative = false;
  on.player = player.get();
  int xCursor = 4;
  for (const auto &[eggItem, expectedMob] : eggs) {
    ItemStack egg = withItemCustomName(itemStack(*eggItem, 2), "Pet");
    on.clickedPos = {xCursor, 63, 4};
    const std::size_t before = world.entities.size();
    const auto res = useItemOnBlock(world, egg, on);
    CHECK(res.outcome == InteractionOutcome::Success);
    CHECK(egg.count == 1);
    CHECK(world.entities.size() == before + 1);
    Entity *spawned = world.entities.back().get();
    CHECK(spawned->typeName() == expectedMob);
    CHECK(spawned->customName() && *spawned->customName() == "Pet");
    ++xCursor;
  }

  // Unsupported spawn egg fails cleanly
  ItemStack wardenEgg = itemStack(Items::WARDEN_SPAWN_EGG, 1);
  on.clickedPos = {10, 63, 4};
  CHECK(useItemOnBlock(world, wardenEgg, on).outcome ==
        InteractionOutcome::Fail);
  CHECK(wardenEgg.count == 1);

  // Spawn egg use on water
  world.setBlock({2, 63, 10}, Blocks::WATER.defaultState(), 3);
  ItemUseParams waterUp;
  waterUp.eyePos = {2.5, 65.62, 10.5};
  waterUp.pitch = 90.0f;
  waterUp.player = player.get();
  ItemStack codEgg = itemStack(Items::COD_SPAWN_EGG, 1);
  CHECK(useItemInAir(world, codEgg, waterUp).outcome ==
        InteractionOutcome::Success);
  CHECK(codEgg.empty());
  auto *spawnedCod = dynamic_cast<Cod *>(world.entities.back().get());
  CHECK(spawnedCod != nullptr);

  // interactLivingEntity on adult Pig spawns baby Pig
  auto adultPig = std::dynamic_pointer_cast<Pig>(createMob(world, "minecraft:pig"));
  CHECK(adultPig != nullptr);
  adultPig->setPos({6.5, 64.0, 10.5});
  world.addEntity(adultPig);
  ItemStack pigEgg = withItemCustomName(itemStack(Items::PIG_SPAWN_EGG, 1), "Piglet");
  const std::size_t beforeBaby = world.entities.size();
  const auto babyRes = interactItemOnLivingEntity(
      world, pigEgg, *player, *adultPig, false);
  CHECK(babyRes.outcome == InteractionOutcome::Success);
  CHECK(pigEgg.empty());
  CHECK(world.entities.size() == beforeBaby + 1);
  auto *babyPig = dynamic_cast<Pig *>(world.entities.back().get());
  CHECK(babyPig != nullptr && babyPig->isBaby());
  CHECK(babyPig->customName() && *babyPig->customName() == "Piglet");

  // MobBucketItem placing water + Cod(fromBucket == true) + bucket remainder
  world.setBlock({8, 63, 10}, Blocks::STONE.defaultState(), 3);
  world.setBlock({8, 64, 10}, Blocks::AIR.defaultState(), 3);
  waterUp.eyePos = {8.5, 66.0, 10.5};
  waterUp.pitch = 90.0f;
  ItemStack codBucket =
      withItemCustomName(itemStack(Items::COD_BUCKET, 1), "Nemo");
  CHECK(useItemInAir(world, codBucket, waterUp).outcome ==
        InteractionOutcome::Success);
  CHECK(codBucket.id() == "minecraft:bucket");
  CHECK(world.getBlock({8, 64, 10}).is(Blocks::WATER));
  auto *bucketedCod = dynamic_cast<Cod *>(world.entities.back().get());
  CHECK(bucketedCod != nullptr && bucketedCod->fromBucket());
  CHECK(bucketedCod->customName() && *bucketedCod->customName() == "Nemo");

  // AbstractFish::interact scooping Cod with water_bucket into cod_bucket
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack(Items::WATER_BUCKET, 1));
  CHECK(bucketedCod->interact(world, *player));
  CHECK(bucketedCod->isRemoved());
  const ItemStack &scooped = player->getItemBySlot(EquipmentSlot::MainHand);
  CHECK(scooped.id() == "minecraft:cod_bucket");
  CHECK(scooped.components && scooped.components->customName &&
        *scooped.components->customName == "Nemo");
}

void testCowDyeNameTagShearsAndCarvedPumpkin() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {3.5, 64.0, 3.5}, false);

  // Cow::interact milking
  auto cow = createMob(world, "minecraft:cow");
  CHECK(cow != nullptr);
  cow->setPos({4.5, 64.0, 3.5});
  world.addEntity(cow);
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::BUCKET, 1));
  CHECK(cow->interact(world, *player));
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).id() ==
        "minecraft:milk_bucket");

  // Mooshroom::interact stew
  auto mooshroom = createMob(world, "minecraft:mooshroom");
  CHECK(mooshroom != nullptr);
  mooshroom->setPos({5.5, 64.0, 3.5});
  world.addEntity(mooshroom);
  player->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::BOWL, 1));
  CHECK(mooshroom->interact(world, *player));
  CHECK(player->getItemBySlot(EquipmentSlot::MainHand).id() ==
        "minecraft:mushroom_stew");

  // DyeItem dyeing Sheep & NameTagItem naming mob
  auto sheep =
      std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
  CHECK(sheep != nullptr);
  sheep->setPos({6.5, 64.0, 3.5});
  sheep->setColor(0); // white
  world.addEntity(sheep);

  ItemStack redDye = itemStack(Items::RED_DYE, 2);
  CHECK(interactItemOnLivingEntity(world, redDye, *player, *sheep, false)
            .outcome == InteractionOutcome::Success);
  CHECK(sheep->color() == 14);
  CHECK(redDye.count == 1);

  ItemStack tag = withItemCustomName(itemStack(Items::NAME_TAG, 2), "Woolly");
  CHECK(interactItemOnLivingEntity(world, tag, *player, *sheep, false).outcome ==
        InteractionOutcome::Success);
  CHECK(tag.count == 1);
  CHECK(sheep->customName() && *sheep->customName() == "Woolly");
  CHECK(sheep->isPersistenceRequired());

  // ShearsItem::useOn carving Pumpkin -> CarvedPumpkin + 4 pumpkin_seeds
  world.setBlock({10, 64, 4}, Blocks::PUMPKIN.defaultState(), 3);
  ItemStack shears = itemStack(Items::SHEARS, 1);
  ItemUseOnParams on;
  on.clickedPos = {10, 64, 4};
  on.clickedFace = Direction::North;
  on.player = player.get();
  const std::size_t beforeSeeds = world.entities.size();
  CHECK(useItemOnBlock(world, shears, on).outcome ==
        InteractionOutcome::Success);
  CHECK(world.getBlock({10, 64, 4}).is(Blocks::CARVED_PUMPKIN));
  CHECK(world.getBlock({10, 64, 4}).getView("facing") == "north");
  CHECK(shears.damageValue() == 1);
  CHECK(world.entities.size() == beforeSeeds + 1);
  auto *seedDrop = dynamic_cast<ItemEntity *>(world.entities.back().get());
  CHECK(seedDrop != nullptr && seedDrop->item.id() == "minecraft:pumpkin_seeds" &&
        seedDrop->item.count == 4);

  // CarvedPumpkin manual placement -> SnowGolem
  world.setBlock({0, 64, 0}, Blocks::SNOW_BLOCK.defaultState(), 3);
  world.setBlock({0, 65, 0}, Blocks::SNOW_BLOCK.defaultState(), 3);
  const std::size_t beforeSnowGolem = world.entities.size();
  world.setBlock({0, 66, 0}, Blocks::CARVED_PUMPKIN.defaultState(), 11);
  CHECK(world.entities.size() == beforeSnowGolem + 1);
  auto *snowGolem = dynamic_cast<SnowGolem *>(world.entities.back().get());
  CHECK(snowGolem != nullptr);
  CHECK(world.getBlock({0, 64, 0}).isAir());
  CHECK(world.getBlock({0, 65, 0}).isAir());
  CHECK(world.getBlock({0, 66, 0}).isAir());

  // CarvedPumpkin manual placement -> IronGolem (T-pattern)
  world.setBlock({-5, 64, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-5, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-6, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  world.setBlock({-4, 65, 0}, Blocks::IRON_BLOCK.defaultState(), 3);
  const std::size_t beforeIronGolem = world.entities.size();
  world.setBlock({-5, 66, 0}, Blocks::CARVED_PUMPKIN.defaultState(), 11);
  CHECK(world.entities.size() == beforeIronGolem + 1);
  auto *ironGolem = dynamic_cast<IronGolem *>(world.entities.back().get());
  CHECK(ironGolem != nullptr && ironGolem->isPlayerCreated());
  CHECK(world.getBlock({-5, 64, 0}).isAir());
  CHECK(world.getBlock({-5, 65, 0}).isAir());
  CHECK(world.getBlock({-6, 65, 0}).isAir());
  CHECK(world.getBlock({-4, 65, 0}).isAir());
  CHECK(world.getBlock({-5, 66, 0}).isAir());
}

void testBowCrossbowTridentAndArmorSwap() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {5.5, 64.0, 5.5}, false);

  ItemStack arrows = itemStack(Items::ARROW, 5);
  ItemUseParams up;
  up.eyePos = {5.5, 65.62, 5.5};
  up.yaw = 0.0f;
  up.pitch = 0.0f;
  up.creative = false;
  up.player = player.get();
  up.findOrConsumeProjectile = [&](bool consume) -> std::optional<ItemStack> {
    if (arrows.empty())
      return std::nullopt;
    ItemStack single = arrows;
    single.count = 1;
    if (consume) {
      --arrows.count;
      if (arrows.count <= 0)
        arrows = {};
    }
    return single;
  };

  // BowItem: partial vs full draw + arrow consumption + durability
  ItemStack bow = itemStack(Items::BOW, 1);
  CHECK(useItemInAir(world, bow, up).outcome == InteractionOutcome::Consume);

  // Too short draw (< 0.1 power) does not fire
  CHECK(releaseUsingItem(world, bow, up, 0).outcome == InteractionOutcome::Pass);
  CHECK(arrows.count == 5);

  // Short draw (4 ticks) -> non-crit arrow, slower than full draw
  CHECK(releaseUsingItem(world, bow, up, 4).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 4);
  CHECK(bow.damageValue() == 1);
  auto *shortArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(shortArrow != nullptr && !shortArrow->isCritArrow());
  const double shortSpeed = shortArrow->deltaMovement.length();

  // Full draw (20 ticks) -> crit arrow, faster speed
  CHECK(releaseUsingItem(world, bow, up, 20).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 3);
  CHECK(bow.damageValue() == 2);
  auto *critArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(critArrow != nullptr && critArrow->isCritArrow());
  CHECK(critArrow->deltaMovement.length() > shortSpeed * 2.0);

  // CrossbowItem: <25t does not charge; 25t charges; use fires 3.15 speed
  ItemStack crossbow = itemStack(Items::CROSSBOW, 1);
  CHECK(useItemInAir(world, crossbow, up).outcome == InteractionOutcome::Consume);
  CHECK(releaseUsingItem(world, crossbow, up, 24).outcome ==
        InteractionOutcome::Pass);
  CHECK(releaseUsingItem(world, crossbow, up, 25).outcome ==
        InteractionOutcome::Success);
  CHECK(arrows.count == 2);
  CHECK(crossbow.components && crossbow.components->chargedProjectiles.size() == 1);

  CHECK(useItemInAir(world, crossbow, up).outcome == InteractionOutcome::Consume);
  CHECK(crossbow.components && crossbow.components->chargedProjectiles.empty());
  CHECK(crossbow.damageValue() == 1);
  auto *cbArrow = dynamic_cast<Arrow *>(world.entities.back().get());
  CHECK(cbArrow != nullptr && cbArrow->isCritArrow());
  CHECK(std::abs(cbArrow->deltaMovement.length() - 3.15) < 0.15);

  // TridentItem: <10t pass, >=10t throw ThrownTrident
  ItemStack trident = itemStack(Items::TRIDENT, 1);
  CHECK(useItemInAir(world, trident, up).outcome == InteractionOutcome::Consume);
  CHECK(releaseUsingItem(world, trident, up, 9).outcome ==
        InteractionOutcome::Pass);
  CHECK(releaseUsingItem(world, trident, up, 10).outcome ==
        InteractionOutcome::Success);
  CHECK(trident.empty());
  auto *thrownTrident =
      dynamic_cast<ThrownTrident *>(world.entities.back().get());
  CHECK(thrownTrident != nullptr);

  // Armor quick-swap on right-click
  ItemUseParams eqUp;
  eqUp.player = player.get();
  eqUp.creative = false;
  ItemStack helmet = itemStack(Items::IRON_HELMET, 1);
  CHECK(useItemInAir(world, helmet, eqUp).outcome ==
        InteractionOutcome::Success);
  CHECK(helmet.empty());
  CHECK(player->getItemBySlot(EquipmentSlot::Head).id() == "minecraft:iron_helmet");

  ItemStack chest = itemStack(Items::GOLDEN_CHESTPLATE, 1);
  CHECK(useItemInAir(world, chest, eqUp).outcome ==
        InteractionOutcome::Success);
  CHECK(chest.empty());
  CHECK(player->getItemBySlot(EquipmentSlot::Chest).id() ==
        "minecraft:golden_chestplate");
}

void testSpecialFoodsAndTotemOfUndying() {
  World world;
  loadFloor(world);
  auto player = makePlayer(world, {4.5, 64.0, 4.5}, false);
  ItemUseParams up;
  up.player = player.get();
  up.creative = false;

  // Golden apple
  ItemStack gapple = itemStack(Items::GOLDEN_APPLE, 1);
  CHECK(useItemInAir(world, gapple, up).outcome == InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Regeneration));
  CHECK(player->hasEffect(MobEffectId::Absorption));
  CHECK(player->absorptionAmount() > 0.0f);

  // Enchanted golden apple
  player->removeAllEffects();
  ItemStack egapple = itemStack(Items::ENCHANTED_GOLDEN_APPLE, 1);
  CHECK(useItemInAir(world, egapple, up).outcome ==
        InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Resistance));
  CHECK(player->hasEffect(MobEffectId::FireResistance));
  CHECK(player->absorptionAmount() >= 16.0f);

  // Pufferfish + Honey bottle Poison cure
  player->removeAllEffects();
  player->foodData.foodLevel = 5;
  ItemStack puffer = itemStack(Items::PUFFERFISH, 1);
  CHECK(useItemInAir(world, puffer, up).outcome == InteractionOutcome::Consume);
  CHECK(player->hasEffect(MobEffectId::Poison));
  CHECK(player->hasEffect(MobEffectId::Hunger));
  CHECK(player->hasEffect(MobEffectId::Nausea));

  ItemStack honey = itemStack(Items::HONEY_BOTTLE, 1);
  CHECK(useItemInAir(world, honey, up).outcome == InteractionOutcome::Consume);
  CHECK(!player->hasEffect(MobEffectId::Poison));
  CHECK(honey.id() == "minecraft:glass_bottle");

  // Chorus fruit random teleport + cooldown
  player->setPos({4.5, 64.0, 4.5});
  const Vec3 beforeChorus = player->position;
  ItemStack chorus = itemStack(Items::CHORUS_FRUIT, 1);
  CHECK(useItemInAir(world, chorus, up).outcome == InteractionOutcome::Consume);
  CHECK(player->cooldowns.isOnCooldown("minecraft:chorus_fruit"));
  CHECK((player->position - beforeChorus).lengthSqr() > 1.0e-6);

  // Totem of Undying death protection
  player->removeAllEffects();
  player->setHealth(4.0f);
  player->setAbsorptionAmount(0.0f);
  player->setItemSlot(EquipmentSlot::OffHand,
                      itemStack(Items::TOTEM_OF_UNDYING, 1));
  const bool hurt = player->hurtServer(
      world, DamageSource::fromKind(DamageKind::Generic), 50.0f);
  CHECK(hurt);
  CHECK(player->isAlive());
  CHECK(player->health() == 1.0f);
  CHECK(player->getItemBySlot(EquipmentSlot::OffHand).empty());
  CHECK(player->hasEffect(MobEffectId::Regeneration));
  CHECK(player->hasEffect(MobEffectId::Absorption));
  CHECK(player->hasEffect(MobEffectId::FireResistance));
}

#ifdef REDSTONE_HAVE_PROTOCOL
struct CapturedPacket {
  int id = -1;
  net::Bytes payload;
};

std::vector<CapturedPacket> drainPackets(net::Session &session) {
  std::vector<CapturedPacket> packets;
  for (auto &bytes : session.takeOutput()) {
    auto body = net::popFrame(bytes);
    CHECK(body && bytes.empty());
    net::Reader in(*body);
    const int id = in.varInt();
    net::Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(in.pos),
                       body->end());
    packets.push_back({id, std::move(payload)});
  }
  return packets;
}

void joinSession(net::Session &session, const net::ProtocolData &data) {
  net::Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(net::frame(0, out.data));

  out = {};
  out.string("Tester");
  out.raw(net::Uuid{});
  session.receive(net::frame(0, out.data));
  (void)drainPackets(session);

  session.receive(net::frame(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(net::frame(7, out.data));
  (void)drainPackets(session);

  session.receive(net::frame(3, {}));
  CHECK(session.phase() == net::Phase::Play);
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(net::frame(
      data.packet("play", "serverbound", "accept_teleportation"), out.data));
}

void testProtocol775SessionItems(const std::filesystem::path &protoDir) {
  const net::ProtocolData data(protoDir);
  World world;
  loadFloor(world);

  net::ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = world.allocateEntityId();
  opts.spawnPlayerEntity = true;
  net::Session session(world, data, opts);
  joinSession(session, data);
  CHECK(session.playerEntity() != nullptr);

  const int setInvId = data.packet("play", "clientbound", "set_player_inventory");
  const int creativeSlotId =
      data.packet("play", "serverbound", "set_creative_mode_slot");
  const int useItemId = data.packet("play", "serverbound", "use_item");
  const int playerActionId = data.packet("play", "serverbound", "player_action");
  const int interactId = data.packet("play", "serverbound", "interact");

  // 1. creativeSlot + stack round-trip with POTION_CONTENTS (ID 51) & CUSTOM_NAME (ID 6)
  {
    (void)drainPackets(session);
    const PotionDef *healDef = potionByName("minecraft:strong_healing");
    CHECK(healDef != nullptr);

    net::Writer nameComp;
    nameComp.u8(8); // TAG_String
    const std::string customName = "Elixir";
    nameComp.i16(static_cast<std::int16_t>(customName.size()));
    nameComp.raw({reinterpret_cast<const std::uint8_t *>(customName.data()),
                  customName.size()});

    net::Writer potComp;
    potComp.bool_(true);
    potComp.varInt(healDef->registryId);
    potComp.bool_(false);
    potComp.varInt(0);
    potComp.bool_(false);

    net::Writer pkt;
    pkt.i16(36); // hotbar slot 0
    pkt.varInt(1);
    pkt.varInt(data.registry.itemId("minecraft:potion"));
    pkt.varInt(2); // added count
    pkt.varInt(0); // removed count
    pkt.varInt(6); // custom_name
    pkt.varInt(static_cast<int>(nameComp.data.size()));
    pkt.raw(nameComp.data);
    pkt.varInt(51); // potion_contents
    pkt.varInt(static_cast<int>(potComp.data.size()));
    pkt.raw(potComp.data);

    session.receive(net::frame(creativeSlotId, pkt.data));
    const ItemStack &slot0 = session.inventory()[0];
    CHECK(slot0.id() == "minecraft:potion");
    CHECK(slot0.components && slot0.components->customName &&
          *slot0.components->customName == "Elixir");
    CHECK(slot0.components->potionId == "minecraft:strong_healing");

    // Verify clientbound set_player_inventory round-trip encoding
    const auto outPkts = drainPackets(session);
    bool sawEncodedPotion = false;
    for (const auto &p : outPkts) {
      if (p.id == setInvId) {
        net::Reader r(p.payload);
        if (r.varInt() == 0) {
          CHECK(r.varInt() == 1);
          CHECK(r.varInt() == data.registry.itemId("minecraft:potion"));
          CHECK(r.varInt() == 2); // added components
          CHECK(r.varInt() == 0); // removed
          CHECK(r.varInt() == 6);
          CHECK(r.u8() == 8);
          const int len = r.i16();
          const auto bytes = r.raw(len);
          CHECK(std::string(reinterpret_cast<const char *>(bytes.data()),
                            bytes.size()) == "Elixir");
          CHECK(r.varInt() == 51);
          CHECK(r.bool_());
          CHECK(r.varInt() == healDef->registryId);
          CHECK(!r.bool_());
          CHECK(r.varInt() == 0);
          CHECK(!r.bool_());
          CHECK(r.empty());
          sawEncodedPotion = true;
        }
      }
    }
    CHECK(sawEncodedPotion);
  }

  // 2. Creative armor slots 5..8 -> inventory 39..36 + playerEntity equipment sync
  {
    const std::pair<int, std::pair<std::string, EquipmentSlot>> armorCases[] = {
        {5, {"minecraft:iron_helmet", EquipmentSlot::Head}},
        {6, {"minecraft:iron_chestplate", EquipmentSlot::Chest}},
        {7, {"minecraft:iron_leggings", EquipmentSlot::Legs}},
        {8, {"minecraft:iron_boots", EquipmentSlot::Feet}},
    };
    for (const auto &[menuSlot, info] : armorCases) {
      net::Writer pkt;
      pkt.i16(static_cast<std::int16_t>(menuSlot));
      pkt.varInt(1);
      pkt.varInt(data.registry.itemId(info.first));
      pkt.varInt(0);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
      CHECK(session.playerEntity()->getItemBySlot(info.second).id() ==
            info.first);
    }
    CHECK(session.inventory()[39].id() == "minecraft:iron_helmet");
    CHECK(session.inventory()[38].id() == "minecraft:iron_chestplate");
    CHECK(session.inventory()[37].id() == "minecraft:iron_leggings");
    CHECK(session.inventory()[36].id() == "minecraft:iron_boots");
  }

  // 3. Survival RELEASE_USE_ITEM (action 5) bow shot
  {
    // Put bow in hotbar slot 0 (menu 36) and arrows in offhand (menu 45) while creative,
    // then switch to Survival (0) to fire.
    auto setCreative = [&](int menuSlot, const std::string &itemName, int cnt) {
      net::Writer pkt;
      pkt.i16(static_cast<std::int16_t>(menuSlot));
      pkt.varInt(cnt);
      pkt.varInt(data.registry.itemId("minecraft:" + itemName));
      pkt.varInt(0);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
    };
    setCreative(36, "bow", 1);
    setCreative(45, "arrow", 4);
    session.setGameMode(0);

    net::Writer use;
    use.varInt(0);
    use.varInt(1);
    use.f32(0.0f);
    use.f32(0.0f);
    session.receive(net::frame(useItemId, use.data));

    for (int t = 0; t < 20; ++t)
      world.tick();

    const std::size_t beforeBow = world.entities.size();
    net::Writer rel;
    rel.varInt(5); // RELEASE_USE_ITEM
    rel.position({0, 0, 0});
    rel.u8(0);
    rel.varInt(0);
    session.receive(net::frame(playerActionId, rel.data));

    CHECK(world.entities.size() == beforeBow + 1);
    auto *shot = dynamic_cast<Arrow *>(world.entities.back().get());
    CHECK(shot != nullptr && shot->isCritArrow());
    CHECK(session.inventory()[40].count == 3);
    CHECK(session.inventory()[0].damageValue() == 1);
  }

  // 4. playerInteract with DyeItem on Sheep
  {
    auto sheep =
        std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
    CHECK(sheep != nullptr);
    sheep->setPos({5.5, 64.0, 4.5});
    sheep->setColor(0);
    world.addEntity(sheep);

    session.setGameMode(1);
    net::Writer pkt;
    pkt.i16(36);
    pkt.varInt(2);
    pkt.varInt(data.registry.itemId("minecraft:blue_dye"));
    pkt.varInt(0);
    pkt.varInt(0);
    session.receive(net::frame(creativeSlotId, pkt.data));
    session.setGameMode(0);

    net::Writer inter;
    inter.varInt(sheep->id);
    inter.varInt(0);
    inter.u8(0); // zero LpVec3
    inter.bool_(false);
    session.receive(net::frame(interactId, inter.data));
    CHECK(sheep->color() == 11); // blue
    CHECK(session.inventory()[0].count == 1);
  }

  // 5. Dropped ItemEntity & ThrownPotion emit non-default slot 8 ItemStack on spawn,
  //    and Villager profession change sends 26.1 slot 19 VillagerData over wire.
  {
    const int setEntityDataId =
        data.packet("play", "clientbound", "set_entity_data");
    session.broadcastEntities();
    (void)drainPackets(session);

    world.spawnItemAt({6.5, 64.5, 6.5}, "minecraft:diamond", 3);
    auto *dropped = dynamic_cast<ItemEntity *>(world.entities.back().get());
    CHECK(dropped != nullptr);
    const auto nonDefault = dropped->entityData().getNonDefaultValues();
    bool hasItemSlot8 = false;
    for (const EntityDataEntry &entry : nonDefault) {
      if (entry.id == ItemEntity::kDataItemId &&
          entry.serializer == EntityDataSerializer::ItemStack) {
        const auto &st = std::get<ItemStack>(entry.value);
        CHECK(st.id() == "minecraft:diamond" && st.count == 3);
        hasItemSlot8 = true;
      }
    }
    CHECK(hasItemSlot8);

    // Verify wire set_entity_data packet on ItemEntity spawn carries slot 8 ItemStack
    session.broadcastEntities();
    const auto itemPkts = drainPackets(session);
    bool sawItemWireSlot8 = false;
    for (const auto &p : itemPkts) {
      if (p.id == setEntityDataId) {
        net::Reader r(p.payload);
        if (r.varInt() == dropped->id) {
          const std::uint8_t slotId = r.u8();
          const int serId = r.varInt();
          if (slotId == 8 &&
              serId == static_cast<int>(EntityDataSerializer::ItemStack)) {
            CHECK(r.varInt() == 3);
            CHECK(r.varInt() == data.registry.itemId("minecraft:diamond"));
            CHECK(r.varInt() == 0);
            CHECK(r.varInt() == 0);
            CHECK(r.u8() == 0xFF);
            sawItemWireSlot8 = true;
          }
        }
      }
    }
    CHECK(sawItemWireSlot8);

    // Verify wire set_entity_data packet on Villager profession change carries slot 19 VillagerData
    auto villager = std::dynamic_pointer_cast<Villager>(
        createMob(world, "minecraft:villager"));
    CHECK(villager != nullptr);
    villager->setPos({4.5, 64.0, 5.5});
    world.addEntity(villager);
    session.broadcastEntities();
    (void)drainPackets(session);

    villager->setProfession(VillagerProfessionId::Farmer);
    session.broadcastEntities();
    const auto vilPkts = drainPackets(session);
    bool sawVillagerWireSlot19 = false;
    for (const auto &p : vilPkts) {
      if (p.id == setEntityDataId) {
        net::Reader r(p.payload);
        if (r.varInt() == villager->id) {
          while (!r.empty()) {
            const std::uint8_t slotId = r.u8();
            if (slotId == 0xFF)
              break;
            const int serId = r.varInt();
            if (slotId == Villager::kDataVillagerData &&
                serId == static_cast<int>(EntityDataSerializer::VillagerData)) {
              CHECK(slotId == 19);
              CHECK(r.varInt() == static_cast<int>(VillagerTypeId::Plains));
              CHECK(r.varInt() ==
                    static_cast<int>(VillagerProfessionId::Farmer));
              CHECK(r.varInt() == 1);
              sawVillagerWireSlot19 = true;
              break;
            }
          }
        }
      }
    }
    CHECK(sawVillagerWireSlot19);

    auto pot = std::make_shared<ThrownPotion>(
        makePotionStack("minecraft:splash_potion", "minecraft:healing", 1));
    const auto potNonDefault = pot->entityData().getNonDefaultValues();
    bool hasPotSlot8 = false;
    for (const EntityDataEntry &entry : potNonDefault) {
      if (entry.id == ThrowableItemProjectile::kDataItemStackId &&
          entry.serializer == EntityDataSerializer::ItemStack) {
        const auto &st = std::get<ItemStack>(entry.value);
        CHECK(st.id() == "minecraft:splash_potion" && st.components &&
              st.components->potionId == "minecraft:healing");
        hasPotSlot8 = true;
      }
    }
    CHECK(hasPotSlot8);

    // 26.1 shifted AgeableMob / GlowSquid / Witch slot ID checks
    static_assert(Sheep::kDataWoolId == 18);
    static_assert(Wolf::kDataCollarColor == 21);
    static_assert(Cat::kDataCollarColor == 23);
    static_assert(GlowSquid::kDataDarkTicksRemainingId == 18);
    static_assert(Witch::kDataUsingItem == 17);
  }

  // 6. Survival player_action block break obeys hardness timing, requiresCorrectToolForDrops & Silk Touch
  {
    auto clearHotbar0 = [&]() {
      net::Writer pkt;
      pkt.i16(36);
      pkt.varInt(0);
      session.receive(net::frame(creativeSlotId, pkt.data));
    };
    session.playerEntity()->creative = true;
    clearHotbar0();
    world.setBlock({6, 64, 6}, Blocks::DIAMOND_ORE.defaultState(), 3);
    world.setBlock({7, 64, 6}, Blocks::DIAMOND_ORE.defaultState(), 3);
    world.setBlock({8, 64, 6}, Blocks::BEDROCK.defaultState(), 3);
    session.playerEntity()->creative = false;
    session.playerEntity()->onGround = true;
    session.playerEntity()->setItemSlot(EquipmentSlot::MainHand, ItemStack{});

    // Unbreakable block stays intact even after STOP_DESTROY_BLOCK
    net::Writer brkBedrockStart;
    brkBedrockStart.varInt(0);
    brkBedrockStart.position({8, 64, 6});
    brkBedrockStart.u8(1);
    brkBedrockStart.varInt(18);
    session.receive(net::frame(playerActionId, brkBedrockStart.data));
    for (int i = 0; i < 5; ++i) world.tick();
    net::Writer brkBedrockStop;
    brkBedrockStop.varInt(2);
    brkBedrockStop.position({8, 64, 6});
    brkBedrockStop.u8(1);
    brkBedrockStop.varInt(19);
    session.receive(net::frame(playerActionId, brkBedrockStop.data));
    CHECK(world.getBlock({8, 64, 6}).is(Blocks::BEDROCK));

    // Bare hand diamond_ore: hardness=3 -> 1/300 per tick -> needs 210 ticks
    net::Writer brkBareStart;
    brkBareStart.varInt(0);
    brkBareStart.position({6, 64, 6});
    brkBareStart.u8(1);
    brkBareStart.varInt(20);
    session.receive(net::frame(playerActionId, brkBareStart.data));
    for (int i = 0; i < 210; ++i) world.tick();
    const std::size_t beforeBare = world.entities.size();
    net::Writer brkBareStop;
    brkBareStop.varInt(2);
    brkBareStop.position({6, 64, 6});
    brkBareStop.u8(1);
    brkBareStop.varInt(21);
    session.receive(net::frame(playerActionId, brkBareStop.data));
    CHECK(world.getBlock({6, 64, 6}).isAir());
    CHECK(world.entities.size() == beforeBare);

    // Silk Touch diamond pickaxe: 8/90 per tick -> needs 8 ticks (elapsed=7 -> 8*8/90 >= 0.7)
    ItemStack silkPick = withItemEnchantment(
        itemStack("minecraft:diamond_pickaxe", 1), "minecraft:silk_touch", 1);
    session.playerEntity()->setItemSlot(EquipmentSlot::MainHand, silkPick);
    net::Writer brkSilkStart;
    brkSilkStart.varInt(0); // START_DESTROY_BLOCK
    brkSilkStart.position({7, 64, 6});
    brkSilkStart.u8(1);
    brkSilkStart.varInt(22);
    session.receive(net::frame(playerActionId, brkSilkStart.data));
    for (int i = 0; i < 7; ++i) world.tick();
    const std::size_t beforeSilk = world.entities.size();
    net::Writer brkSilkStop;
    brkSilkStop.varInt(2); // STOP_DESTROY_BLOCK
    brkSilkStop.position({7, 64, 6});
    brkSilkStop.u8(1);
    brkSilkStop.varInt(23);
    session.receive(net::frame(playerActionId, brkSilkStop.data));
    CHECK(world.getBlock({7, 64, 6}).isAir());
    CHECK(world.entities.size() == beforeSilk + 1);
    const auto *dropEnt =
        dynamic_cast<const ItemEntity *>(world.entities.back().get());
    CHECK(dropEnt != nullptr && dropEnt->item.id() == "minecraft:diamond_ore" &&
          dropEnt->item.count == 1);
    CHECK(session.playerEntity()->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 1);
    session.playerEntity()->creative = true;
  }
}
#endif

} // namespace

int main(int argc, char **argv) {
  testPotionRegistryAndPotions();
  testSpawnEggsAndMobBuckets();
  testCowDyeNameTagShearsAndCarvedPumpkin();
  testBowCrossbowTridentAndArmorSwap();
  testSpecialFoodsAndTotemOfUndying();
#ifdef REDSTONE_HAVE_PROTOCOL
  if (argc >= 2 && std::filesystem::exists(argv[1])) {
    testProtocol775SessionItems(argv[1]);
  }
#else
  (void)argc;
  (void)argv;
#endif
  std::cout << "All item_behaviors_tests passed!\n";
  return 0;
}
