#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void buildFloor(World &world, int minChunkX, int maxChunkX, int minChunkZ,
                int maxChunkZ, int y = 63) {
  for (int cx = minChunkX; cx <= maxChunkX; ++cx) {
    for (int cz = minChunkZ; cz <= maxChunkZ; ++cz) {
      world.loadChunk(cx, cz);
      for (int x = cx * 16; x < cx * 16 + 16; ++x) {
        for (int z = cz * 16; z < cz * 16 + 16; ++z) {
          world.rawSetBlock(Pos{x, y, z}, Blocks::STONE.defaultState());
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

void buildFloor(World &world, int y = 63) {
  buildFloor(world, -1, 1, -1, 1, y);
}

std::shared_ptr<Villager> spawnVillager(World &world, Vec3 pos) {
  auto mob = createMob(world, "minecraft:villager");
  auto v = std::dynamic_pointer_cast<Villager>(mob);
  require(v != nullptr, "createMob(minecraft:villager) must return Villager");
  v->setPos(pos);
  v->oldPosition = pos;
  v->setYHeadRot(v->yaw);
  world.addEntity(v);
  return v;
}

std::shared_ptr<ZombieVillager> spawnZombieVillager(World &world, Vec3 pos) {
  auto mob = createMob(world, "minecraft:zombie_villager");
  auto zv = std::dynamic_pointer_cast<ZombieVillager>(mob);
  require(zv != nullptr,
          "createMob(minecraft:zombie_villager) must return ZombieVillager");
  zv->setPos(pos);
  zv->oldPosition = pos;
  zv->setYHeadRot(zv->yaw);
  world.addEntity(zv);
  return zv;
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = false;
  world.addEntity(player);
  return player;
}

BlockState bedHeadState() {
  return Blocks::RED_BED.defaultState()
      .with("part", "head")
      .with("facing", "north")
      .with("occupied", "false");
}

void tickWorld(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i) {
    world.tick();
  }
}

// ===========================================================================
// 1. GossipContainer
// ===========================================================================
void testGossipContainer() {
  const EntityUuid playerUuid{1, 2, 3, 4};
  GossipContainer gc;

  // Below kDiscardThreshold (2) is discarded.
  gc.add(playerUuid, GossipType::MinorPositive, 1);
  require(gc.empty(), "gossip < kDiscardThreshold must be discarded");

  // Weights: MajorPositive(+5, max 20), MinorPositive(+1, max 25),
  // Trading(+1, max 25), MinorNegative(-1, max 200), MajorNegative(-5, max 100).
  gc.add(playerUuid, GossipType::MajorPositive, 30); // clamped to 20 -> +100
  gc.add(playerUuid, GossipType::MinorPositive, 10); // +10
  gc.add(playerUuid, GossipType::Trading, 5);        // +5
  gc.add(playerUuid, GossipType::MinorNegative, 10); // -10
  require(gc.getReputation(playerUuid) == 105,
          "gossip reputation must equal weighted sum (100+10+5-10=105)");

  // Daily decay: MajorPositive decayPerDay=0, MinorPositive=1, Trading=2,
  // MinorNegative=20 -> discarded (<2).
  gc.decay();
  // MajorPositive=20 (+100), MinorPositive=9 (+9), Trading=3 (+3),
  // MinorNegative=0 (10-20 < 2 -> 0).
  require(gc.getReputation(playerUuid) == 112,
          "gossip decay must match per-type decayPerDay");

  // Transfer penalty via transferFrom:
  GossipContainer dst;
  Random rng(42);
  dst.transferFrom(gc, rng, 10);
  // MajorPositive decayPerTransfer=20 -> 20-20 = 0 (not transferred),
  // MinorPositive decayPerTransfer=5 -> 9-5 = 4 (transferred),
  // Trading decayPerTransfer=20 -> 3-20 = 0 (not transferred).
  require(dst.getReputation(playerUuid) == 4,
          "transferFrom must apply decayPerTransfer penalty");

  // NBT roundtrip
  const nbt::Tag saved = gc.save();
  GossipContainer loaded;
  loaded.load(saved);
  require(loaded.getReputation(playerUuid) == 112,
          "GossipContainer NBT roundtrip must preserve reputation");
  std::cout << "test 1 (GossipContainer) ok\n";
}

// ===========================================================================
// 2. MerchantOffers & VillagerTrades
// ===========================================================================
void testMerchantOffersAndTrades() {
  Random rng(12345);
  const std::array<VillagerProfessionId, 13> professions{
      VillagerProfessionId::Armorer,      VillagerProfessionId::Butcher,
      VillagerProfessionId::Cartographer, VillagerProfessionId::Cleric,
      VillagerProfessionId::Farmer,       VillagerProfessionId::Fisherman,
      VillagerProfessionId::Fletcher,     VillagerProfessionId::Leatherworker,
      VillagerProfessionId::Librarian,    VillagerProfessionId::Mason,
      VillagerProfessionId::Shepherd,     VillagerProfessionId::Toolsmith,
      VillagerProfessionId::Weaponsmith,
  };
  for (VillagerProfessionId prof : professions) {
    MerchantOffers offers;
    for (int lvl = kMinVillagerLevel; lvl <= kMaxVillagerLevel; ++lvl) {
      const std::size_t before = offers.offers.size();
      populateVillagerOffersForLevel(prof, VillagerTypeId::Plains, lvl, offers,
                                     rng);
      require(offers.offers.size() > before,
              "every profession must populate offers at every level 1..5");
    }
    for (const MerchantOffer &offer : offers.offers) {
      require(!offer.baseCostA.empty() && !offer.result.empty(),
              "trade offer must have valid costA and result");
    }
  }

  // Demand & special price clamping + executeTrade
  World world(-64, 320);
  buildFloor(world);
  auto villager = spawnVillager(world, {8.5, 64.0, 8.5});
  villager->setProfession(VillagerProfessionId::Librarian);
  MerchantOffers custom;
  MerchantOffer offer;
  offer.baseCostA = itemStack("minecraft:emerald", 10);
  offer.result = itemStack("minecraft:bookshelf", 1);
  offer.maxUses = 2;
  offer.xp = 5;
  offer.priceMultiplier = 0.2f;
  offer.demand = 5;            // demandDiff = floor(10 * 5 * 0.2) = 10 -> 20
  offer.specialPriceDiff = -50; // clamped down to 1!
  custom.offers.push_back(offer);
  villager->setOffers(custom);

  require(villager->offers().offers[0].getCostA().count == 1,
          "getCostA must clamp to minimum 1");
  villager->mutableOffers().offers[0].specialPriceDiff = 0;
  require(villager->offers().offers[0].getCostA().count == 20,
          "getCostA must include demand markup (10 + 10 = 20)");

  ItemStack slotA = itemStack("minecraft:emerald", 25);
  ItemStack slotB;
  ItemStack out;
  require(villager->executeTrade(world, 0, slotA, slotB, out, nullptr),
          "executeTrade must succeed when satisfied");
  require(slotA.count == 5 && out.id() == "minecraft:bookshelf" && out.count == 1,
          "executeTrade must consume costA and produce result");
  require(villager->offers().offers[0].uses == 1,
          "executeTrade must increment uses");
  require(villager->getVillagerXp() == 5,
          "executeTrade must award villager xp");

  // Offers NBT roundtrip
  const nbt::Tag saved = villager->offers().save();
  const MerchantOffers loaded = MerchantOffers::load(saved);
  require(loaded.offers.size() == 1 && loaded.offers[0].uses == 1 &&
              loaded.offers[0].demand == 5,
          "MerchantOffers NBT roundtrip failed");

  auto legacy = offer.save();
  legacy.erase("priceMultiplier");
  legacy.erase("specialPrice");
  const auto legacyOffer = MerchantOffer::load(legacy);
  require(legacyOffer && legacyOffer->priceMultiplier == 0.0f &&
              legacyOffer->getCostA().count == 10,
          "offers without priceMultiplier must ignore demand");

  auto &twoCosts = villager->mutableOffers().offers[0];
  twoCosts.costB = ItemStack(Items::BOOK, 3);
  slotA = ItemStack(Items::BOOK, 4);
  slotB = ItemStack(Items::EMERALD, 19);
  require(!villager->executeTrade(world, 0, slotA, slotB, out) &&
              slotA.count == 4 && slotB.count == 19 && twoCosts.uses == 1,
          "unmatched reversed payment must leave both slots and uses intact");
  slotB.count = 25;
  require(villager->executeTrade(world, 0, slotA, slotB, out) &&
              slotA.count == 1 && slotB.count == 5 && twoCosts.uses == 2 &&
              villager->getVillagerXp() == 10,
          "reversed payment must consume each cost from its matching slot");

  Random reference(122);
  Random tradeRandom(122);
  const int enchantingLevel = 5 + reference.nextInt(15);
  MerchantOffer equipment;
  equipment.baseCostA = ItemStack(Items::EMERALD);
  equipment.result = ItemStack(Items::IRON_PICKAXE);
  const auto expected = EnchantmentHelper::enchantItem(
      reference, equipment.result, enchantingLevel,
      [](const EnchantmentSpec &spec) {
        return enchantmentInTag(spec, "#minecraft:on_traded_equipment");
      });
  require(enchantTradeEquipment(equipment, tradeRandom) && expected.components &&
              equipment.result.components &&
              equipment.result.components->get<ComponentId::Enchantments>() && expected.components->get<ComponentId::Enchantments>() &&
              *equipment.result.components->get<ComponentId::Enchantments>() ==
                  *expected.components->get<ComponentId::Enchantments>() &&
              equipment.baseCostA.count == 1 + enchantingLevel,
          "enchanted trade must use sampled levels for modifiers and price");
  equipment.result = ItemStack(Items::POTATO);
  require(!enchantTradeEquipment(equipment, tradeRandom),
          "equipment offers must be rejected when enchanting adds nothing");
  std::cout << "test 2 (MerchantOffers & VillagerTrades) ok\n";
}

// ===========================================================================
// 3. Schedule & Sensors
// ===========================================================================
void testScheduleAndSensors() {
  // Adult schedule
  require(villagerActivityAtDayTime(0, false) == Activity::Rest, "0=Rest");
  require(villagerActivityAtDayTime(10, false) == Activity::Idle, "10=Idle");
  require(villagerActivityAtDayTime(2000, false) == Activity::Work, "2000=Work");
  require(villagerActivityAtDayTime(9000, false) == Activity::Meet, "9000=Meet");
  require(villagerActivityAtDayTime(11000, false) == Activity::Idle,
          "11000=Idle");
  require(villagerActivityAtDayTime(12000, false) == Activity::Rest,
          "12000=Rest");

  // Baby schedule
  require(villagerActivityAtDayTime(0, true) == Activity::Rest, "baby 0=Rest");
  require(villagerActivityAtDayTime(10, true) == Activity::Idle,
          "baby 10=Idle");
  require(villagerActivityAtDayTime(3000, true) == Activity::Play,
          "baby 3000=Play");
  require(villagerActivityAtDayTime(6000, true) == Activity::Idle,
          "baby 6000=Idle");
  require(villagerActivityAtDayTime(10000, true) == Activity::Play,
          "baby 10000=Play");
  require(villagerActivityAtDayTime(12000, true) == Activity::Rest,
          "baby 12000=Rest");

  // VillagerHostilesSensor <= 8m vs > 8m
  {
    World world(-64, 320);
    buildFloor(world);
    auto v = spawnVillager(world, {8.5, 64.0, 8.5});
    v->ensureAiInitialized();
    auto zombie = createMob(world, "minecraft:zombie");
    zombie->setPos({18.5, 64.0, 8.5}); // 10m away (> 8m)
    zombie->oldPosition = zombie->position;
    world.addEntity(zombie);

    std::vector<std::weak_ptr<Entity>> visibleList{zombie};
    v->brain().setMemory(
        MemoryModuleType::NearestVisibleLivingEntities,
        std::make_shared<NearestVisibleLivingEntities>(visibleList));
    VillagerHostilesSensor hostilesSensor(1);
    hostilesSensor.attachBrain(&v->brain());
    hostilesSensor.doTick(world, *v);
    require(!v->brain().hasMemoryValue(MemoryModuleType::NearestHostile),
            "hostile > 8m must be ignored by VillagerHostilesSensor");

    zombie->setPos({13.5, 64.0, 8.5}); // 5m away (<= 8m)
    hostilesSensor.doTick(world, *v);
    require(v->brain().hasMemoryValue(MemoryModuleType::NearestHostile),
            "hostile <= 8m must be detected by VillagerHostilesSensor");
  }

  // GolemSensor 599t TTL
  {
    World world(-64, 320);
    buildFloor(world);
    auto v = spawnVillager(world, {8.5, 64.0, 8.5});
    v->ensureAiInitialized();
    auto golem = createMob(world, "minecraft:iron_golem");
    golem->setPos({10.5, 64.0, 8.5});
    golem->oldPosition = golem->position;
    world.addEntity(golem);

    v->brain().setMemory(MemoryModuleType::NearestLivingEntities,
                         std::vector<std::weak_ptr<Entity>>{golem});

    GolemSensor golemSensor(1);
    golemSensor.attachBrain(&v->brain());
    golemSensor.doTick(world, *v);
    require(v->brain().hasMemoryValue(MemoryModuleType::GolemDetectedRecently),
            "GolemSensor must set GolemDetectedRecently");
    require(
        v->brain().getTimeUntilExpiry(MemoryModuleType::GolemDetectedRecently) ==
            GolemSensor::kGolemDetectedTtl,
        "GolemDetectedRecently TTL must be 599");
  }
  std::cout << "test 3 (Schedule & Sensors) ok\n";
}

// ===========================================================================
// 4. POI Binding, Profession Acquisition & Locking, Death Release
// ===========================================================================
void testPoiBindingProfessionAndLocking() {
  World world(-64, 320);
  buildFloor(world);
  world.setDayTime(1500); // Idle window

  const Pos bedPos{6, 64, 8};
  const Pos lecternPos{10, 64, 8};
  world.setBlock(bedPos, bedHeadState(), 3);
  world.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 3);

  require(world.pois().existsAtPosition(PoiTypeId::Home,
                                        {bedPos.x, bedPos.y, bedPos.z}),
          "bed head must register Home POI");
  require(
      world.pois().existsAtPosition(PoiTypeId::Librarian,
                                    {lecternPos.x, lecternPos.y, lecternPos.z}),
      "lectern must register Librarian POI");

  auto v = spawnVillager(world, {9.5, 64.0, 8.5});
  // AcquirePoi can retry after a failed route while the villager wanders.
  for (int tick = 0; tick < 200; ++tick) {
    world.tick();
    if (v->brain().hasMemoryValue(MemoryModuleType::Home) &&
        v->brain().hasMemoryValue(MemoryModuleType::JobSite))
      break;
  }

  require(v->brain().hasMemoryValue(MemoryModuleType::Home),
          "villager must claim Home bed POI");
  require(world.pois().freeTickets({bedPos.x, bedPos.y, bedPos.z}) == 0,
          "Home POI ticket must be acquired");
  require(v->profession() == VillagerProfessionId::Librarian,
          "villager near lectern must acquire Librarian profession");
  require(v->brain().hasMemoryValue(MemoryModuleType::JobSite),
          "Librarian must hold JobSite memory");
  require(!v->getOffers(world).offers.empty(),
          "Librarian must have Novice offers");

  // Breaking lectern while xp == 0 resets profession to None.
  world.setBlock(lecternPos, Blocks::AIR.defaultState(), 3);
  tickWorld(world, 5);
  require(v->profession() == VillagerProfessionId::None,
          "breaking JobSite at xp == 0 must reset profession to None");
  require(!v->brain().hasMemoryValue(MemoryModuleType::JobSite),
          "JobSite memory must be erased when workstation breaks");

  // Place lectern again, re-acquire Librarian, then trade (xp > 0).
  world.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 3);
  tickWorld(world, 200);
  require(v->profession() == VillagerProfessionId::Librarian,
          "villager must re-acquire Librarian");

  v->setVillagerXp(10);
  // Break lectern again -> xp > 0 locks profession!
  world.setBlock(lecternPos, Blocks::AIR.defaultState(), 3);
  tickWorld(world, 5);
  require(v->profession() == VillagerProfessionId::Librarian,
          "breaking JobSite at xp > 0 must lock Librarian profession");

  // Death releases remaining POI tickets (Home bed).
  require(world.pois().freeTickets({bedPos.x, bedPos.y, bedPos.z}) == 0,
          "Home bed ticket still held before death");
  v->hurtServer(world, DamageSource::fromKind(DamageKind::GenericKill), 100.0f);
  require(!v->isAlive(), "villager must die");
  require(world.pois().freeTickets({bedPos.x, bedPos.y, bedPos.z}) == 1,
          "death must release Home POI ticket");
  std::cout << "test 4 (POI Binding, Profession Acquisition & Locking) ok\n";
}

// ===========================================================================
// 5. Daily Work/Restock & Sleep
// ===========================================================================
void testWorkRestockAndSleep() {
  World world(-64, 320);
  buildFloor(world);

  const Pos lecternPos{8, 64, 8};
  const Pos bedPos{10, 64, 8};
  world.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 3);
  world.setBlock(bedPos, bedHeadState(), 3);

  auto v = spawnVillager(world, {8.5, 64.0, 9.5});
  v->ensureAiInitialized();
  v->setProfession(VillagerProfessionId::Librarian);
  world.pois().acquireTicket({lecternPos.x, lecternPos.y, lecternPos.z});
  world.pois().acquireTicket({bedPos.x, bedPos.y, bedPos.z});
  v->brain().setMemory(MemoryModuleType::JobSite,
                       BrainGlobalPos{world.dimensionId(), lecternPos});
  v->brain().setMemory(MemoryModuleType::Home,
                       BrainGlobalPos{world.dimensionId(), bedPos});

  MerchantOffers offers;
  MerchantOffer o;
  o.baseCostA = itemStack("minecraft:emerald", 5);
  o.result = itemStack("minecraft:book", 1);
  o.maxUses = 4;
  o.uses = 4; // out of stock!
  offers.offers.push_back(o);
  v->setOffers(offers);

  // Work window (dayTime = 3000) -> restocks up to 2/day
  world.setDayTime(3000);
  // WorkAtPoi uses game time, not the daytime schedule, for its first gate.
  const double speed =
      v->attributes().ensure(AttributeId::MovementSpeed).baseValue();
  v->attributes().setBaseValue(AttributeId::MovementSpeed, 0.0);
  tickWorld(world, 299);
  require(v->offers().offers[0].isOutOfStock(), "cannot work before GT 300");
  tickWorld(world, 30);
  require(v->brain().isActive(Activity::Work),
          "villager with JobSite must be in Work at dayTime 3000");
  require(v->offers().offers[0].uses == 0 && !v->offers().offers[0].isOutOfStock(),
          "villager must restock during Work window near JobSite");
  require(v->numberOfRestocksToday() == 1, "first restock must increment count");

  // Deplete again immediately -> within 2400 ticks, cannot restock yet
  v->mutableOffers().offers[0].setToOutOfStock();
  tickWorld(world, 10);
  require(v->offers().offers[0].isOutOfStock(),
          "cannot restock second time before 2400 ticks");

  // Advance > 2400 ticks (+ WorkAtPoi 300t cooldown) within same day -> 2nd restock succeeds
  tickWorld(world, 2800);
  require(v->offers().offers[0].uses == 0 &&
              v->numberOfRestocksToday() == 2,
          "2nd restock after 2400 ticks must succeed");

  // 3rd restock on same day blocked
  v->mutableOffers().offers[0].setToOutOfStock();
  tickWorld(world, 2450);
  require(v->offers().offers[0].isOutOfStock(),
          "max 2 restocks per day must be enforced");

  // Rest window (dayTime = 13000) -> walks to Home bed & sleeps!
  v->setPos({10.5, 64.0, 9.5});
  v->attributes().setBaseValue(AttributeId::MovementSpeed, speed);
  world.setDayTime(13000);
  tickWorld(world, 10);
  require(v->brain().isActive(Activity::Rest),
          "villager must be in Rest at dayTime 13000");
  require(v->isSleeping() && v->pose() == Pose::Sleeping,
          "villager near Home bed must sleep in Rest window");
  require(v->brain().hasMemoryValue(MemoryModuleType::LastSlept),
          "sleeping must record LastSlept");

  // Morning (dayTime = 1000) -> wakes up!
  world.setDayTime(1000);
  tickWorld(world, 5);
  require(!v->isSleeping() && v->pose() != Pose::Sleeping,
          "villager must wake up in morning");
  require(v->brain().hasMemoryValue(MemoryModuleType::LastWoken),
          "waking up must record LastWoken");
  std::cout << "test 5 (Daily Work/Restock & Sleep) ok\n";
}

// ===========================================================================
// 6. Breeding & Food Sharing
// ===========================================================================
void testRestockDayRollover() {
  World world(-64, 320);
  Villager villager;
  MerchantOffer offer;
  offer.baseCostA = ItemStack(Items::EMERALD);
  offer.result = ItemStack(Items::BREAD);
  offer.uses = 1;
  villager.setOffers(MerchantOffers{{offer}});

  world.setDayTime(23999);
  require(villager.shouldRestock(world), "day zero must allow the first restock");
  villager.restock(world);
  world.setGameTime(2401);
  villager.mutableOffers().offers[0].uses = 1;
  require(villager.shouldRestock(world), "day zero must allow the second restock");
  villager.restock(world);
  villager.mutableOffers().offers[0].uses = 1;
  world.setDayTime(24000);
  require(!villager.shouldRestock(world) && villager.numberOfRestocksToday() == 2,
          "the rollover from day zero must preserve the restock count");
  world.setDayTime(48000);
  require(villager.shouldRestock(world) && villager.numberOfRestocksToday() == 0,
          "the rollover from a positive day index must reset restocks");
}

void testCourtshipRequiresVisiblePartner() {
  World world(-64, 320);
  buildFloor(world);
  world.setDayTime(1000);
  auto parent = spawnVillager(world, {8.25, 64.0, 8.5});
  auto partner = spawnVillager(world, {10.25, 64.0, 8.5});
  parent->setFoodLevel(12);
  partner->setFoodLevel(12);
  parent->refreshBrain(world);

  auto &brain = parent->brain();
  const auto refreshVisibility = [&] {
    brain.setMemory(MemoryModuleType::NearestVisibleLivingEntities,
                    std::make_shared<NearestVisibleLivingEntities>(
                        std::vector<std::weak_ptr<Entity>>{partner}));
  };
  brain.setMemory(MemoryModuleType::BreedTarget, std::weak_ptr<Entity>{partner});
  refreshVisibility();
  parent->customServerAiStep(world);
  require(brain.hasMemoryValue(MemoryModuleType::BreedTarget),
          "villagers must court a visible partner");

  world.setBlock(Pos{9, 64, 8}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{9, 65, 8}, Blocks::STONE.defaultState(), 3);
  world.setGameTime(1);
  refreshVisibility();
  parent->customServerAiStep(world);
  require(!brain.hasMemoryValue(MemoryModuleType::BreedTarget) &&
              parent->foodLevel() == 12 && partner->foodLevel() == 12,
          "courtship must end when the visibility memory loses the partner");
}

void testBreedingAndFoodSharing() {
  // 6a. Without unclaimed Home bed, willing villagers do NOT breed.
  {
    World world(-64, 320);
    buildFloor(world);
    world.setDayTime(1000); // Idle

    auto p1 = spawnVillager(world, {8.5, 64.0, 8.5});
    auto p2 = spawnVillager(world, {9.5, 64.0, 8.5});
    p1->setFoodLevel(12);
    p2->setFoodLevel(12);
    require(p1->canBreed() && p2->canBreed(), "parents must be willing");

    tickWorld(world, 360);
    int villagerCount = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<Villager *>(e.get()) != nullptr)
        ++villagerCount;
    }
    require(villagerCount == 2,
            "villagers must NOT breed without an unclaimed Home bed");
  }

  // 6b. With unclaimed Home bed, willing villagers breed baby and consume 12 food each.
  {
    World world(-64, 320);
    buildFloor(world);
    world.setDayTime(1000); // Idle

    const Pos bed1{4, 64, 8};
    const Pos bed2{5, 64, 8};
    const Pos bed3{6, 64, 8};
    world.setBlock(bed1, bedHeadState(), 3);
    world.setBlock(bed2, bedHeadState(), 3);
    world.setBlock(bed3, bedHeadState(), 3);

    auto p1 = spawnVillager(world, {8.5, 64.0, 8.5});
    auto p2 = spawnVillager(world, {9.5, 64.0, 8.5});
    p1->ensureAiInitialized();
    p2->ensureAiInitialized();
    world.pois().acquireTicket({bed1.x, bed1.y, bed1.z});
    world.pois().acquireTicket({bed2.x, bed2.y, bed2.z});
    p1->brain().setMemory(MemoryModuleType::Home,
                          BrainGlobalPos{world.dimensionId(), bed1});
    p2->brain().setMemory(MemoryModuleType::Home,
                          BrainGlobalPos{world.dimensionId(), bed2});
    p1->setFoodLevel(12);
    p2->setFoodLevel(12);

    tickWorld(world, 360);

    int babies = 0;
    for (const auto &e : world.entities) {
      if (auto *v = dynamic_cast<Villager *>(e.get())) {
        if (v->isBaby())
          ++babies;
      }
    }
    require(babies == 1, "willing villagers + free bed must breed 1 baby");
    require(p1->foodLevel() == 0 && p2->foodLevel() == 0,
            "breeding must consume 12 foodLevel from each parent");
    require(p1->getAge() == 6000 || p1->getAge() > 5000,
            "parents must get breed cooldown");
  }

  // 6c. Food sharing: excess food villager tosses food to hungry villager.
  {
    World world(-64, 320);
    buildFloor(world);
    world.setDayTime(1000); // Idle

    auto giver = spawnVillager(world, {8.5, 64.0, 8.5});
    auto receiver = spawnVillager(world, {9.5, 64.0, 8.5});
    giver->setFoodLevel(12); // already full, so inventory bread stays for sharing
    giver->addToInventory(itemStack("minecraft:bread", 36)); // > 18 -> throws half
    require(giver->hasExcessFood() && receiver->wantsMoreFood(),
            "preconditions for food sharing");

    tickWorld(world, 140);
    require(giver->countItemInInventory("minecraft:bread") < 36,
            "giver with excess food must toss food to hungry villager");
    require(receiver->foodLevel() > 0 ||
                receiver->countItemInInventory("minecraft:bread") > 0,
            "receiver must receive or pick up shared food");
  }
  std::cout << "test 6 (Breeding & Food Sharing) ok\n";
}

// ===========================================================================
// 7. Iron Golem Summoning (Panic & Gossip)
// ===========================================================================
void testIronGolemSummoning() {
  // 7a. 3 panicked Villagers with recent LastSlept + Zombie -> IronGolem
  {
    World world(-64, 320);
    buildFloor(world);
    world.setDayTime(1000);
    world.setGameTime(70);

    std::vector<std::shared_ptr<Villager>> villagers;
    for (int i = 0; i < 3; ++i) {
      auto v = spawnVillager(world, {8.0 + i * 0.8, 64.0, 8.5});
      v->ensureAiInitialized();
      v->brain().setMemory(MemoryModuleType::LastSlept, world.gameTime());
      villagers.push_back(v);
    }
    auto zombie = createMob(world, "minecraft:zombie");
    zombie->setPos({9.0, 64.0, 10.5});
    zombie->oldPosition = zombie->position;
    zombie->setNoAi(true);
    world.addEntity(zombie);

    tickWorld(world, 29);
    require(std::none_of(world.entities.begin(), world.entities.end(),
                         [](const auto &entity) {
                           return dynamic_cast<IronGolem *>(entity.get()) != nullptr;
                         }),
            "panic must wait until the next 100-tick boundary to summon");
    tickWorld(world, 1);

    int golemCount = 0;
    for (const auto &e : world.entities) {
      if (auto *g = dynamic_cast<IronGolem *>(e.get())) {
        require(!g->isPlayerCreated(),
                "summoned IronGolem must have !isPlayerCreated()");
        ++golemCount;
      }
    }
    require(golemCount == 1,
            "3 panicked villagers with LastSlept must summon exactly 1 IronGolem");
    for (const auto &v : villagers) {
      require(v->brain().hasMemoryValue(MemoryModuleType::GolemDetectedRecently),
              "summoning must set GolemDetectedRecently on nearby villagers");
    }

    // Subsequent ticks do NOT summon a duplicate golem while GolemDetectedRecently is active.
    tickWorld(world, 120);
    int golemCountAfter = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<IronGolem *>(e.get()) != nullptr)
        ++golemCountAfter;
    }
    require(golemCountAfter == 1,
            "GolemDetectedRecently must prevent duplicate golem spawn");
  }

  // 7b. 5 gossiping Villagers at Meet -> IronGolem
  {
    World world(-64, 320);
    buildFloor(world);
    world.setDayTime(9500); // Meet window
    const Pos bellPos{8, 64, 8};
    world.setBlock(bellPos, Blocks::BELL.defaultState(), 3);

    for (int i = 0; i < 5; ++i) {
      auto v = spawnVillager(world, {8.0 + (i % 3) * 0.6, 64.0, 9.5 + (i / 3) * 0.6});
      v->ensureAiInitialized();
      v->brain().setMemory(MemoryModuleType::MeetingPoint,
                           BrainGlobalPos{world.dimensionId(), bellPos});
      v->brain().setMemory(MemoryModuleType::LastSlept, world.gameTime());
    }

    tickWorld(world, 60);

    int golemCount = 0;
    for (const auto &e : world.entities) {
      if (dynamic_cast<IronGolem *>(e.get()) != nullptr)
        ++golemCount;
    }
    require(golemCount == 1,
            "5 gossiping villagers at Meet must summon 1 IronGolem");
  }
  std::cout << "test 7 (Iron Golem Summoning) ok\n";
}

// ===========================================================================
// IronGolem's spawn obstruction differs deliberately from Mob's liquid test.
// Source: 26.1 IronGolem.checkSpawnObstruction / NaturalSpawner.
void testIronGolemSpawnObstruction() {
  World world(-64, 320);
  buildFloor(world);
  auto golem = createMob(world, "minecraft:iron_golem");
  require(dynamic_cast<IronGolem *>(golem.get()) != nullptr,
          "spawn obstruction test must use an IronGolem through Mob dispatch");
  golem->setPos({8.5, 64.0, 8.5});
  const Pos feet{8, 64, 8};
  const Pos below{8, 63, 8};
  require(golem->checkSpawnObstruction(world), "dry stone platform must pass");

  for (const char *level : {"0", "1", "7", "8"}) {
    world.rawSetBlock(feet, Blocks::WATER.defaultState().with("level", level));
    require(golem->checkSpawnObstruction(world),
            "feet water, including flowing/falling water, must pass");
  }
  auto ordinaryMob = createMob(world, "minecraft:zombie");
  ordinaryMob->setPos(golem->position);
  require(!ordinaryMob->checkSpawnObstruction(world),
          "ordinary mobs must retain their liquid obstruction rule");
  for (int dy : {1, 2}) {
    const Pos above{feet.x, feet.y + dy, feet.z};
    world.rawSetBlock(above, Blocks::WATER.defaultState());
    require(!golem->checkSpawnObstruction(world),
            "water in either of the two upper cells must fail");
    world.rawSetBlock(above, Blocks::AIR.defaultState());
  }

  for (const Block *blocked : {&Blocks::STONE, &Blocks::REDSTONE_WIRE,
                               &Blocks::LAVA, &Blocks::WITHER_ROSE,
                               &Blocks::RAIL}) {
    world.rawSetBlock(feet, blocked->defaultState());
    require(!golem->checkSpawnObstruction(world),
            "feet must retain solid/signal/dangerous/prevent-spawn predicates: " +
                blocked->name());
  }
  world.rawSetBlock(feet, Blocks::WATER.defaultState());
  for (int dy : {1, 2}) {
    const Pos above{feet.x, feet.y + dy, feet.z};
    for (const Block *blocked : {&Blocks::STONE, &Blocks::REDSTONE_WIRE,
                                 &Blocks::LAVA, &Blocks::WITHER_ROSE,
                                 &Blocks::RAIL}) {
      world.rawSetBlock(above, blocked->defaultState());
      require(!golem->checkSpawnObstruction(world),
              "upper cells must retain all empty-spawn predicates");
    }
    world.rawSetBlock(above, Blocks::AIR.defaultState());
  }

  for (const Block *unsupported : {&Blocks::AIR, &Blocks::SOUL_SAND,
                                   &Blocks::MUD}) {
    world.rawSetBlock(below, unsupported->defaultState());
    require(!golem->checkSpawnObstruction(world),
            "support must have a full collision face at the upper boundary");
  }
  world.rawSetBlock(below, Blocks::STONE_SLAB.defaultState().with("type", "bottom"));
  require(!golem->checkSpawnObstruction(world), "bottom slab must fail support");
  world.rawSetBlock(below, Blocks::STONE_SLAB.defaultState().with("type", "top"));
  require(golem->checkSpawnObstruction(world), "top slab must support spawning");
  world.rawSetBlock(below, Blocks::OAK_LEAVES.defaultState());
  require(golem->checkSpawnObstruction(world),
          "full leaves collision face must pass despite non-sturdy block support");
  world.rawSetBlock(below, Blocks::STONE.defaultState());

  world.rawSetBlock(feet, Blocks::STONE_SLAB.defaultState()
                                .with("type", "bottom")
                                .with("waterlogged", "true"));
  require(golem->checkSpawnObstruction(world),
          "feet fluid override must also apply to waterlogged partial blocks");
  require(!world.noCollision(golem->boundingBox()),
          "caller AABB check must still reject an intersecting partial block");
  world.rawSetBlock(feet, Blocks::WATER.defaultState());

  // Peripheral fluid in the wide AABB is not a central-column spawn veto.
  world.rawSetBlock(Pos{9, 65, 8}, Blocks::WATER.defaultState());
  require(golem->checkSpawnObstruction(world), "off-column water must pass");
  auto blocker = createMob(world, "minecraft:iron_golem");
  blocker->setPos(golem->position);
  blocker->blocksBuilding = true;
  world.addEntity(blocker);
  require(!golem->checkSpawnObstruction(world), "blocking entity must veto spawn");
  blocker->blocksBuilding = false;
  require(golem->checkSpawnObstruction(world), "non-blocking entity must not veto");
  blocker->blocksBuilding = true;
  blocker->discard();
  require(golem->checkSpawnObstruction(world), "removed entity must not veto");
  std::cout << "IronGolem spawn obstruction (26.1 shallow water) ok\n";
}

void testIronGolemSummoningInShallowWater() {
  World world(-64, 320);
  buildFloor(world);
  world.setGameTime(100);
  // Cover every XZ candidate in the caller's +/-8 search around (8,64,8).
  // rawSetBlock keeps the input fixed without advancing fluid simulation.
  for (int x = 0; x <= 16; ++x) {
    for (int z = 0; z <= 16; ++z) {
      world.rawSetBlock(Pos{x, 64, z},
                        Blocks::WATER.defaultState().with("level", "3"));
    }
  }
  std::vector<std::shared_ptr<Villager>> villagers;
  for (int i = 0; i < 3; ++i) {
    auto v = spawnVillager(world, {8.5 + i * 0.5, 64.0, 8.5});
    v->ensureAiInitialized();
    v->brain().setMemory(MemoryModuleType::LastSlept, world.gameTime());
    villagers.push_back(std::move(v));
  }
  require(villagers[0]->spawnGolemIfNeeded(world, world.gameTime(), 3),
          "villager summoning entry point must spawn on a shallow-water platform");
  int count = 0;
  for (const auto &entity : world.entities) {
    if (const auto *g = dynamic_cast<const IronGolem *>(entity.get())) {
      ++count;
      require(!g->isPlayerCreated() && g->blockPosition().y == 64 &&
                  world.getBlock(g->blockPosition()).is(Blocks::WATER),
              "summoned golem must stand in the water layer and not be player-created");
    }
  }
  require(count == 1, "water platform must produce exactly one golem");
  for (const auto &v : villagers) {
    require(v->brain().hasMemoryValue(MemoryModuleType::GolemDetectedRecently),
            "water-platform summoning must notify nearby villagers");
    require(!v->spawnGolemIfNeeded(world, world.gameTime(), 3),
            "recent detection must prevent duplicate water-platform summons");
  }
  std::cout << "IronGolem villager summoning in shallow water ok\n";
}

// 8. Trading, Level-Up & Reputation
// ===========================================================================
void testTradingLevelUpAndReputation() {
  World world(-64, 320);
  buildFloor(world);
  auto player = spawnPlayer(world, {9.5, 64.0, 8.5});
  auto v = spawnVillager(world, {8.5, 64.0, 8.5});
  v->setProfession(VillagerProfessionId::Cleric);

  MerchantOffers offers;
  MerchantOffer o;
  o.baseCostA = itemStack("minecraft:rotten_flesh", 32);
  o.result = itemStack("minecraft:emerald", 1);
  o.maxUses = 16;
  o.xp = 10; // level 1 -> 2 requires maxXpPerLevel(1) == 10
  o.priceMultiplier = 0.05f;
  offers.offers.push_back(o);
  v->setOffers(offers);

  ItemStack slotA = itemStack("minecraft:rotten_flesh", 32);
  ItemStack slotB;
  ItemStack out;
  require(v->executeTrade(world, 0, slotA, slotB, out, player.get()),
          "trade must succeed");
  require(v->getVillagerXp() == 10, "villager xp must increment to 10");
  require(v->getPlayerReputation(player->uuid) == 0,
          "trade gossip must wait until the next AI step");
  v->mutableOffers().offers[0].xp = 0;
  slotA = ItemStack(Items::ROTTEN_FLESH, 32);
  require(v->executeTrade(world, 0, slotA, slotB, out, player.get()) &&
              v->offers().offers[0].uses == 2,
          "each transaction must update uses before gossip");
  tickWorld(world, 1);
  require(v->getPlayerReputation(player->uuid) == 2,
          "one AI step must add +2 Trading reputation for the last trader");

  // Finish the level-up timer and verify that trade gossip runs only once.
  tickWorld(world, 44);
  require(v->getPlayerReputation(player->uuid) == 2,
          "later AI steps must not repeat trade gossip");
  require(v->villagerLevel() == 2,
          "villager must level up from 1 to 2 after reaching 10 xp");
  require(v->offers().offers.size() > 1,
          "level-up must unlock new level 2 offers");
  require(v->hasEffect(MobEffectId::Regeneration),
          "level-up must grant Regeneration");

  // Trade more to raise Trading reputation so floor(rep * 0.05) >= 1 (rep >= 20)
  for (int i = 0; i < 9; ++i) {
    v->onReputationEventFrom(ReputationEventType::Trade, *player);
  }
  require(v->getPlayerReputation(player->uuid) == 20, "reputation == 20");
  v->updateSpecialPrices(*player);
  require(v->offers().offers[0].getCostA().count == 31,
          "positive Trading reputation (20 * 0.05 = 1) must discount costA 32->31");

  // Hurting villager applies MinorNegative (-25) markup
  v->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, player.get(), player.get()),
      1.0f);
  require(v->getPlayerReputation(player->uuid) == -5,
          "hurting villager must apply -25 MinorNegative (20 - 25 = -5)");
  v->updateSpecialPrices(*player);
  // -floor(-5 * 0.05) = -(-1) = +1
  require(v->offers().offers[0].getCostA().count == 33,
          "negative reputation must mark up costA 32->33");
  std::cout << "test 8 (Trading, Level-Up & Reputation) ok\n";
}

// ===========================================================================
// 9. ZombieVillager Curing
// ===========================================================================
void testZombieVillagerCuring() {
  // 9a. Iron bars & beds accelerate getConversionProgress
  {
    World cleanWorld(-64, 320);
    buildFloor(cleanWorld);
    auto zvClean = spawnZombieVillager(cleanWorld, {8.5, 64.0, 8.5});
    int cleanSum = 0;
    for (int i = 0; i < 2000; ++i) {
      cleanSum += zvClean->getConversionProgress(cleanWorld);
    }
    require(cleanSum == 2000,
            "without iron bars/beds conversion progress must always be 1");

    World boostWorld(-64, 320);
    buildFloor(boostWorld);
    for (int i = 0; i < 14; ++i) {
      boostWorld.setBlock(Pos{6 + (i % 4), 64, 6 + (i / 4)},
                          Blocks::IRON_BARS.defaultState(), 3);
    }
    auto zvBoost = spawnZombieVillager(boostWorld, {8.5, 64.0, 8.5});
    int boostSum = 0;
    for (int i = 0; i < 2000; ++i) {
      boostSum += zvBoost->getConversionProgress(boostWorld);
    }
    require(boostSum > 2000,
            "nearby iron bars/beds must accelerate conversion progress");
  }

  // 9b. Full curing flow: Weakness + Golden Apple -> Cured Villager
  {
    World world(-64, 320);
    buildFloor(world);
    auto player = spawnPlayer(world, {9.5, 64.0, 8.5});
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:golden_apple", 2));

    auto zv = spawnZombieVillager(world, {8.5, 64.0, 8.5});
    zv->setVillagerData(VillagerDataValue{
        static_cast<int>(VillagerTypeId::Desert),
        static_cast<int>(VillagerProfessionId::Armorer), 3});
    zv->setVillagerXp(80);
    zv->addEffect(MobEffectInstance{MobEffectId::Weakness, 600, 0});

    require(zv->interact(world, *player),
            "right-clicking weakened ZombieVillager with golden_apple must start cure");
    require(zv->isConverting(), "ZombieVillager must enter converting state");
    require(zv->conversionTime() >= ZombieVillager::kVillagerConversionWaitMin &&
                zv->conversionTime() <= ZombieVillager::kVillagerConversionWaitMax,
            "ConversionTime must be in [3600..6000]");
    require(player->getItemBySlot(EquipmentSlot::MainHand).count == 1,
            "golden_apple must be consumed");

    // Fast-forward conversion timer to finish cleanly.
    zv->setConversionTime(2);
    tickWorld(world, 3);

    require(zv->isRemoved(), "ZombieVillager must be discarded after conversion");

    std::shared_ptr<Villager> cured;
    for (const auto &e : world.entities) {
      if (auto v = std::dynamic_pointer_cast<Villager>(e); v && !v->isRemoved()) {
        cured = v;
        break;
      }
    }
    require(cured != nullptr, "cured Villager must be spawned in world");
    require(cured->villagerType() == VillagerTypeId::Desert &&
                cured->profession() == VillagerProfessionId::Armorer &&
                cured->villagerLevel() == 3 && cured->getVillagerXp() == 80,
            "cured Villager must preserve VillagerData & Xp");
    require(cured->hasEffect(MobEffectId::Nausea),
            "cured Villager must receive Nausea effect");
    // Reputation: MajorPositive(20 * 5 = 100) + MinorPositive(25 * 1 = 25) = 125
    require(cured->getPlayerReputation(player->uuid) == 125,
            "curing must grant +125 reputation (+20 MajorPositive, +25 MinorPositive)");

    // Discount check
    MerchantOffers offers;
    MerchantOffer o;
    o.baseCostA = itemStack("minecraft:emerald", 20);
    o.result = itemStack("minecraft:iron_chestplate", 1);
    o.priceMultiplier = 0.05f;
    offers.offers.push_back(o);
    cured->setOffers(offers);
    cured->updateSpecialPrices(*player);
    // floor(125 * 0.05) = 6 -> 20 - 6 = 14
    require(cured->offers().offers[0].getCostA().count == 14,
            "cured villager reputation must discount trades");
  }
  std::cout << "test 9 (ZombieVillager Curing) ok\n";
}

// ===========================================================================
// 10. Full Villager & ZombieVillager NBT Roundtrip
// ===========================================================================
void testNbtRoundtrip() {
  World world(-64, 320);
  buildFloor(world);

  const EntityUuid playerUuid{11, 22, 33, 44};
  auto v = spawnVillager(world, {8.5, 64.0, 8.5});
  v->setVillagerData(VillagerDataValue{
      static_cast<int>(VillagerTypeId::Taiga),
      static_cast<int>(VillagerProfessionId::Farmer), 4});
  v->setFoodLevel(19);
  v->setVillagerXp(165);
  v->gossips().add(playerUuid, GossipType::MajorPositive, 10);
  v->addToInventory(itemStack("minecraft:bread", 7));
  MerchantOffers offers;
  MerchantOffer o;
  o.baseCostA = itemStack("minecraft:wheat", 20);
  o.result = itemStack("minecraft:emerald", 1);
  o.uses = 3;
  o.maxUses = 16;
  offers.offers.push_back(o);
  v->setOffers(offers);

  // Trigger restock at gameTime 5000 so LastRestock and RestocksToday are non-zero.
  world.setGameTime(5000);
  world.setDayTime(3000);
  v->restock(world);

  std::string err;
  const nbt::Tag vNbt = entity_codec::encodeEntityNbt(*v, err);
  require(vNbt.type() == 10, "encodeEntityNbt(Villager) failed: " + err);

  const auto decodedV = entity_codec::decodeEntityNbt(world, vNbt);
  require(decodedV.status == entity_codec::DecodeStatus::Ok,
          "decodeEntityNbt(Villager) failed: " + decodedV.detail);
  auto *v2 = dynamic_cast<Villager *>(decodedV.entity.get());
  require(v2 != nullptr, "decoded entity must be Villager");
  require(v2->canPickUpLoot(), "explicit pickup flag survives loading");
  require(v2->villagerType() == VillagerTypeId::Taiga &&
              v2->profession() == VillagerProfessionId::Farmer &&
              v2->villagerLevel() == 4,
          "VillagerData roundtrip mismatch");
  require(v2->foodLevel() == 19 && v2->getVillagerXp() == 165,
          "FoodLevel / Xp roundtrip mismatch");
  require(v2->lastRestockGameTime() == 5000 && v2->numberOfRestocksToday() == 1,
          "LastRestock / RestocksToday roundtrip mismatch");
  require(v2->getPlayerReputation(playerUuid) == 50,
          "Gossips roundtrip mismatch");
  require(v2->countItemInInventory("minecraft:bread") == 7,
          "Inventory roundtrip mismatch");
  require(v2->offers().offers.size() == 1 && v2->offers().offers[0].uses == 0 &&
              v2->offers().offers[0].demand != 0,
          "Offers roundtrip mismatch");

  // ZombieVillager NBT roundtrip
  auto zv = spawnZombieVillager(world, {12.5, 64.0, 12.5});
  zv->setVillagerData(VillagerDataValue{
      static_cast<int>(VillagerTypeId::Snow),
      static_cast<int>(VillagerProfessionId::Toolsmith), 2});
  zv->setVillagerXp(42);
  zv->startConverting(world, playerUuid, 4200);

  const nbt::Tag zvNbt = entity_codec::encodeEntityNbt(*zv, err);
  require(zvNbt.type() == 10, "encodeEntityNbt(ZombieVillager) failed: " + err);
  const auto decodedZv = entity_codec::decodeEntityNbt(world, zvNbt);
  require(decodedZv.status == entity_codec::DecodeStatus::Ok,
          "decodeEntityNbt(ZombieVillager) failed: " + decodedZv.detail);
  auto *zv2 = dynamic_cast<ZombieVillager *>(decodedZv.entity.get());
  require(zv2 != nullptr, "decoded entity must be ZombieVillager");
  require(zv2->isConverting() && zv2->conversionTime() == 4200,
          "ConversionTime roundtrip mismatch");
  require(zv2->conversionStarter() == playerUuid,
          "ConversionPlayer roundtrip mismatch");
  require(zv2->getVillagerData().type == static_cast<int>(VillagerTypeId::Snow) &&
              zv2->getVillagerData().profession ==
                  static_cast<int>(VillagerProfessionId::Toolsmith) &&
              zv2->getVillagerData().level == 2 && zv2->villagerXp() == 42,
          "ZombieVillager VillagerData / Xp roundtrip mismatch");
  std::cout << "test 10 (Villager & ZombieVillager NBT roundtrip) ok\n";
}

void testZombieTargetsVillagerAndSyncSlotIds() {
  // 1. Exact 26.1 SynchedEntityData slot IDs (AgeableMob has slot 17 = AGE_LOCKED).
  static_assert(AgeableMob::kDataAgeLockedId == 17);
  static_assert(AbstractVillager::kDataUnhappyCounter == 18);
  static_assert(Villager::kDataVillagerData == 19);
  static_assert(Villager::kDataVillagerDataFinalized == 20);
  static_assert(ZombieVillager::kDataConvertingId == 19);
  static_assert(ZombieVillager::kDataVillagerData == 20);
  static_assert(ZombieVillager::kDataVillagerDataFinalized == 21);

  World world(-64, 320);
  buildFloor(world);
  world.difficulty = Difficulty::Hard;
  world.setDayTime(18000); // night so zombie does not burn in sunlight

  auto villager = spawnVillager(world, {10.5, 64.0, 10.5});
  const std::uint64_t revBefore = villager->entityData().revision();
  villager->setProfession(VillagerProfessionId::Farmer);
  const auto dirty = villager->entityData().dirtySince(revBefore);
  bool foundVillagerDataSlot19 = false;
  for (const EntityDataEntry &entry : dirty) {
    if (entry.id == 19 &&
        entry.serializer == EntityDataSerializer::VillagerData) {
      const auto &vd = std::get<VillagerDataValue>(entry.value);
      require(vd.profession == static_cast<int>(VillagerProfessionId::Farmer),
              "VillagerData slot 19 profession mismatch");
      foundVillagerDataSlot19 = true;
    }
  }
  require(foundVillagerDataSlot19,
          "Villager profession change must mark 26.1 slot 19 dirty for client sync");

  // 2. Zombie actively targets, attacks, and converts Villager on Hard.
  // Enclose a small pen so the panicking villager (0.5 * 0.75 speed) cannot
  // outrun the zombie (0.23 speed) indefinitely on an open flat floor.
  for (int x = 9; x <= 14; ++x) {
    for (int z = 9; z <= 12; ++z) {
      if (x == 9 || x == 14 || z == 9 || z == 12) {
        world.rawSetBlock(Pos{x, 64, z}, Blocks::STONE.defaultState());
        world.rawSetBlock(Pos{x, 65, z}, Blocks::STONE.defaultState());
      }
    }
  }
  auto zombie =
      std::dynamic_pointer_cast<Zombie>(createMob(world, "minecraft:zombie"));
  require(zombie != nullptr, "createMob(zombie) failed");
  zombie->setPos({12.5, 64.0, 10.5});
  zombie->oldPosition = zombie->position;
  world.addEntity(zombie);

  bool targeted = false;
  bool converted = false;
  for (int t = 0; t < 300; ++t) {
    world.tick();
    if (zombie->getTarget().get() == villager.get())
      targeted = true;
    for (const auto &e : world.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:zombie_villager") {
        converted = true;
        break;
      }
    }
    if (converted)
      break;
  }
  require(targeted, "Zombie must target nearby Villager");
  require(converted,
          "Zombie must attack and convert Villager to ZombieVillager on Hard");
  std::cout << "test 11 (Zombie targets Villager & 26.1 VillagerData slot 19) ok\n";
}

// ===========================================================================
// 12. Bed Wake-Up Relocation in Enclosed Iron Farm Cell
// ===========================================================================
void testBedWakeUpRelocationInEnclosedCell() {
  World world(-64, 320);
  buildFloor(world, -1, 1, -1, 1, 63);

  // Build enclosed 1024-iron-farm-like cell:
  // Bed at (8, 64, 8) [head, north] and (8, 64, 9) [foot, north].
  // Solid stone ceiling directly above bed at (8, 65, 8) and (8, 65, 9).
  // Walkable gold pressure plate on gray concrete at (9, 64, 8) with air above.
  for (int x = 7; x <= 10; ++x) {
    for (int z = 7; z <= 10; ++z) {
      world.setBlock(Pos{x, 63, z}, Blocks::GRAY_CONCRETE.defaultState(), 3);
      world.setBlock(Pos{x, 64, z}, Blocks::STONE.defaultState(), 3);
      world.setBlock(Pos{x, 65, z}, Blocks::STONE.defaultState(), 3);
      world.setBlock(Pos{x, 66, z}, Blocks::STONE.defaultState(), 3);
    }
  }
  world.setBlock(Pos{8, 64, 8},
                 Blocks::RED_BED.defaultState()
                     .with("part", "head")
                     .with("facing", "north")
                     .with("occupied", "false"),
                 3);
  world.setBlock(Pos{8, 64, 9},
                 Blocks::RED_BED.defaultState()
                     .with("part", "foot")
                     .with("facing", "north")
                     .with("occupied", "false"),
                 3);
  // Stand-up slot next to bed: light_weighted_pressure_plate on gray_concrete,
  // with 2 blocks of air above (64 and 65) + ceiling at 66.
  world.setBlock(Pos{9, 64, 8},
                 Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState(), 3);
  world.setBlock(Pos{9, 65, 8}, Blocks::AIR.defaultState(), 3);

  auto v = spawnVillager(world, {9.5, 64.0, 8.5});
  v->ensureAiInitialized();
  world.setDayTime(13000); // Rest
  tickWorld(world, 60);

  require(v->isSleeping() && v->pose() == Pose::Sleeping,
          "villager must sleep in bed inside enclosed cell");
  require(v->health() == 20.0f,
          "sleeping villager must take 0 suffocation damage");

  // Sunrise: switch to morning and run 50 ticks.
  world.setDayTime(1000);
  tickWorld(world, 50);

  require(!v->isSleeping() && v->pose() == Pose::Standing,
          "villager must wake up at sunrise");
  require(std::abs(v->position.x - 9.5) < 0.45 &&
              std::abs(v->position.y - 64.0) < 0.1 &&
              std::abs(v->position.z - 8.5) < 0.45,
          "villager must relocate onto safe stand-up spot (gold pressure plate)");
  require(v->health() == 20.0f && v->invulnerableTime == 0,
          "waking villager must take 0 suffocation damage");
  require(propertyValue(world.getBlock(Pos{8, 64, 8}), PropertyKind::Occupied,
                        0) == 0,
          "bed must be marked unoccupied after wake-up");
  std::cout << "test 12 (Bed Wake-Up Relocation in Enclosed Cell) ok\n";
}

// ===========================================================================
// 13. Villager Sensor Scan Rates & RNG Staggering
// ===========================================================================
void testSensorScanRatesAndStaggering() {
  World world(-64, 320);
  std::vector<std::shared_ptr<Villager>> villagers;
  std::vector<std::int64_t> firstSensorDelays;
  for (int i = 0; i < 24; ++i) {
    auto v = spawnVillager(world, {0.5 + i, 64.0, 0.5});
    v->ensureAiInitialized();
    const auto &sensors = v->brain().sensors();
    require(sensors.size() == 8, "Villager must register 8 sensors");
    if (i == 0) {
      const std::array<int, 8> expectedRates{20, 20, 20, 20, 20, 200, 20, 40};
      for (std::size_t s = 0; s < sensors.size(); ++s) {
        require(sensors[s]->scanRate() == expectedRates[s],
                "Villager sensor scanRate must match 26.1");
      }
    }
    firstSensorDelays.push_back(sensors[0]->timeToTick());
    villagers.push_back(std::move(v));
  }

  std::vector<std::int64_t> uniqueDelays = firstSensorDelays;
  std::sort(uniqueDelays.begin(), uniqueDelays.end());
  uniqueDelays.erase(std::unique(uniqueDelays.begin(), uniqueDelays.end()),
                     uniqueDelays.end());
  require(uniqueDelays.size() >= 4,
          "randomlyDelayStart must stagger initial sensor delays across villagers");
  for (std::int64_t d : uniqueDelays) {
    require(d >= 0 && d < 20,
            "staggered sensor initial delay must be in [0, scanRate)");
  }
  std::cout << "test 13 (Villager Sensor Scan Rates & Staggering) ok\n";
}

// ===========================================================================
// 14. Multi-Cycle Day/Night Survival in Iron Farm Cell
// ===========================================================================
void testMultiCycleDayNightSurvival() {
  World world(-64, 320);
  buildFloor(world, -1, 1, -1, 1, 63);

  for (int x = 7; x <= 10; ++x) {
    for (int z = 7; z <= 10; ++z) {
      world.setBlock(Pos{x, 63, z}, Blocks::GRAY_CONCRETE.defaultState(), 3);
      world.setBlock(Pos{x, 64, z}, Blocks::GLASS.defaultState(), 3);
      world.setBlock(Pos{x, 65, z}, Blocks::GLASS.defaultState(), 3);
      world.setBlock(Pos{x, 66, z}, Blocks::STONE.defaultState(), 3);
    }
  }
  world.setBlock(Pos{8, 64, 8},
                 Blocks::RED_BED.defaultState()
                     .with("part", "head")
                     .with("facing", "north")
                     .with("occupied", "false"),
                 3);
  world.setBlock(Pos{8, 64, 9},
                 Blocks::RED_BED.defaultState()
                     .with("part", "foot")
                     .with("facing", "north")
                     .with("occupied", "false"),
                 3);
  world.setBlock(Pos{8, 65, 8}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{8, 65, 9}, Blocks::STONE.defaultState(), 3);
  world.setBlock(Pos{9, 64, 8},
                 Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE.defaultState(), 3);
  world.setBlock(Pos{9, 65, 8}, Blocks::AIR.defaultState(), 3);

  auto v = spawnVillager(world, {9.5, 64.0, 8.5});
  v->ensureAiInitialized();
  world.setDayTime(11950); // right before first sunset (12000)

  bool sawSleep1 = false;
  bool sawWake1 = false;
  bool sawSleep2 = false;
  std::int64_t firstSlept = -1;

  // Run 26,000 ticks (>1 full 24,000-tick day/night cycle across 2 nights).
  for (int t = 0; t < 26000; ++t) {
    world.tick();
    require(v->isAlive() && !v->isRemoved(),
            "villager must survive full 24,000+ tick cycle");
    require(v->health() == 20.0f,
            "villager must take 0 damage across full day/night cycle");
    if (!sawSleep1 && v->isSleeping()) {
      sawSleep1 = true;
      firstSlept = v->brain().getMemoryAs<std::int64_t>(MemoryModuleType::LastSlept).value_or(-1);
    } else if (sawSleep1 && !sawWake1 && !v->isSleeping()) {
      sawWake1 = true;
    } else if (sawWake1 && v->isSleeping()) {
      const auto sleptNow =
          v->brain().getMemoryAs<std::int64_t>(MemoryModuleType::LastSlept);
      if (sleptNow.has_value() && *sleptNow > firstSlept) {
        sawSleep2 = true;
      }
    }
  }

  require(sawSleep1 && sawWake1 && sawSleep2,
          "villager must complete sleep -> wake -> daytime -> second sleep cycle");
  require(v->brain().hasMemoryValue(MemoryModuleType::LastWoken),
          "villager must have LastWoken memory after waking");
  require(std::abs(v->position.x - 8.5) <= 2.5 &&
              std::abs(v->position.z - 8.5) <= 2.5,
          "villager must remain inside valid cell bounds");
  std::cout << "test 14 (Multi-Cycle Day/Night Survival) ok\n";
}

// ===========================================================================
// 15. Lazy NearestVisibleLivingEntities + LOS Cache Parity
// ===========================================================================
void testBrainTargetableRange() {
  World world;
  buildFloor(world);
  auto villager = spawnVillager(world, {8.5, 64.0, 8.5});
  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos({11.5, 64.0, 12.5});
  world.addEntity(zombie);
  auto seen = [&] {
    NearestVisibleLivingEntities visible({zombie});
    return visible.contains(world, *villager, *zombie);
  };
  villager->attributes().setBaseValue(AttributeId::FollowRange, 4.0);
  require(!seen(), "AABB corner outside actual follow range");
  villager->attributes().setBaseValue(AttributeId::FollowRange, 5.0);
  require(seen(), "non-combat target at inclusive range");
  zombie->setInvisible(true);
  require(!seen(), "invisibility should reduce targetable range");
  zombie->setPos({10.5, 64.0, 8.5});
  require(seen(), "minimum visibility range is two blocks");
}

void testFarmerWork() {
  for (int level : {6, 8, 0, 1, 2, 3}) {
    World world;
    world.setSeed(355);
    world.rules.randomTickSpeed = 0;
    buildFloor(world);
    world.setDayTime(3000);
    const Pos site{8, 64, 8};
    const Pos crop{8, 64, 10};
    world.setBlock(site, Blocks::COMPOSTER.defaultState().with(
                             "level", std::to_string(level)), 3);
    auto farmer = spawnVillager(world, {8.5, 64.0, 9.67});
    farmer->ensureAiInitialized();
    if (level == 1) {
      // /summon and saved entities initialize the default brain before reading
      // VillagerData. No setProfession call on the loaded farmer.
      Villager saved;
      saved.setProfession(VillagerProfessionId::Farmer);
      auto tag = nbt::Tag::makeCompound();
      saved.addAdditionalSaveData(tag);
      tag.asCompound().erase("CanPickUpLoot");
      farmer->readAdditionalSaveData(tag);
      require(!farmer->canPickUpLoot(), "missing pickup flag defaults to false");
    } else {
      farmer->setProfession(VillagerProfessionId::Farmer);
    }
    // Prevent wandering away while the secondary POI sensor starts.
    for (int x = 7; x <= 9; ++x)
      for (int z = 8; z <= 10; ++z)
        if (x != 8 || z != 9)
          for (int y = 65; y <= 67; ++y)
            world.setBlock({x, y, z}, Blocks::GLASS.defaultState());
    world.pois().acquireTicket({site.x, site.y, site.z});
    farmer->brain().setMemory(MemoryModuleType::JobSite,
                              BrainGlobalPos{world.dimensionId(), site});
    if (level >= 6) {
      if (level == 6)
        farmer->addToInventory(itemStack("minecraft:wheat_seeds", 30));
      for (int n = 0; n < 500 &&
                      world.getBlock(site).getView("level") == std::to_string(level); ++n)
        world.tick();
      if (level == 6) {
        const int left = farmer->countItemInInventory("minecraft:wheat_seeds");
        require(world.getBlock(site).getView("level") == "7" &&
                    left > 10 && left < 30,
                "composter must stop consuming seeds at level seven");
      } else {
        int dropped = 0;
        for (const auto &e : world.entities)
          if (auto *it = dynamic_cast<ItemEntity *>(e.get());
              it && it->item.is(Items::BONE_MEAL))
            dropped += it->item.count;
        require(world.getBlock(site).getView("level") == "0" && dropped == 1 &&
                    !farmer->countItemInInventory("minecraft:bone_meal"),
                "extract produce into world, not directly into inventory");
      }
      continue;
    }
    world.setBlock({8, 63, 10},
                   Blocks::FARMLAND.defaultState().with("moisture", "7"), 3);
    if (level == 3) {
      // One empty farmland candidate, no seeds. Observe the work behavior
      // before the movement sink consumes the target on the following tick.
      bool targeted = false;
      for (int n = 0; n < 500 && !targeted; ++n) {
        world.tick();
        const auto &brain = farmer->brain();
        targeted = brain.getMemoryAs<Pos>(MemoryModuleType::WalkTarget) == crop &&
                   brain.getMemoryAs<Pos>(MemoryModuleType::LookTarget) == crop;
      }
      require(targeted && !farmer->hasFarmSeeds() && world.getBlock(crop).isAir(),
              "seedless farmer must target empty farmland without planting");
      continue;
    }
    if (level == 2) {
      world.setBlock(crop, Blocks::WHEAT.defaultState(), 3);
      farmer->addToInventory(itemStack("minecraft:bone_meal", 1));
      for (int n = 0; n < 500 && farmer->countItemInInventory("minecraft:bone_meal"); ++n)
        world.tick();
      require(!farmer->countItemInInventory("minecraft:bone_meal") &&
                  world.getBlock(crop).getView("age") != "0",
              "farmer applies stored bone meal to immature crop");
      continue;
    }
    world.rules.blockDrops = level == 0;
    world.setBlock(crop, Blocks::WHEAT.defaultState().with("age", "7"), 3);
    farmer->addToInventory(itemStack("minecraft:wheat_seeds", 1));
    for (int n = 0; n < 500 && !world.getBlock(crop).isAir(); ++n)
      world.tick();
    require(world.getBlock(crop).isAir() &&
                farmer->countItemInInventory("minecraft:wheat_seeds") == 1 &&
                farmer->countItemInInventory("minecraft:wheat") == 0,
            "harvest must leave air and preserve farmer inventory");
    int wheat = 0;
    for (const auto &e : world.entities)
      if (auto *it = dynamic_cast<ItemEntity *>(e.get());
          it && it->item.is(Items::WHEAT))
        wheat += it->item.count;
    require(wheat == (world.rules.blockDrops ? 1 : 0),
            "harvest uses wheat loot table and blockDrops");
    if (level == 1) {
      // The successful harvest above leaves this target active. Keep the
      // farmer fixed during AI steps so navigation cannot cross the boundary.
      const auto workAt = [&](Vec3 pos) {
        farmer->setPos(pos);
        world.setGameTime(world.gameTime() + 1);
        farmer->customServerAiStep(world);
      };
      world.setBlock(crop, Blocks::WHEAT.defaultState().with("age", "7"), 3);
      workAt({8.5, 64.5, 9.5}); // Exactly one block from the crop center.
      require(world.getBlock(crop).is(Blocks::WHEAT),
              "farmer must not harvest at the exact distance limit");
      workAt({8.5, 64.0, 9.67});
      require(world.getBlock(crop).isAir(), "harvest inside the radius");
      workAt({8.5, 64.0, 9.6}); // Horizontal distance 0.9, vertical 0.5.
      require(world.getBlock(crop).isAir() &&
                  farmer->countItemInInventory("minecraft:wheat_seeds") == 1,
              "planting must include vertical distance");
      workAt({8.5, 64.0, 9.67});
    } else {
      world.tick();
    }
    require(world.getBlock(crop).is(Blocks::WHEAT) &&
                !farmer->countItemInInventory("minecraft:wheat_seeds"),
            "plant on the next work tick");
  }
}

void testLazyNearestVisibleLivingEntitiesParity() {
  World world(-64, 320);
  buildFloor(world, -1, 2, -1, 2, 63);

  // Stone wall at x=10 (blocks LOS to vBehindWall), glass wall at z=10 (blocks
  // COLLIDER clip to vBehindGlass), stone wall at x=5 (blocks zOccluded).
  for (int y = 64; y <= 65; ++y) {
    world.setBlock(Pos{10, y, 8}, Blocks::STONE.defaultState(), 3);
    world.setBlock(Pos{8, y, 10}, Blocks::GLASS.defaultState(), 3);
    world.setBlock(Pos{5, y, 8}, Blocks::STONE.defaultState(), 3);
  }

  auto observer = spawnVillager(world, {8.5, 64.0, 8.5});
  observer->ensureAiInitialized();

  // Open-air entities and occluded entities at varying distances.
  auto vNear = spawnVillager(world, {9.2, 64.0, 8.5}); // dist 0.7, visible
  auto zNear = createMob(world, "minecraft:zombie");
  zNear->setPos({6.5, 64.0, 8.5}); // dist 2.0, visible
  zNear->oldPosition = zNear->position;
  world.addEntity(zNear);

  auto vBaby = spawnVillager(world, {8.5, 64.0, 5.5}); // dist 3.0, visible baby
  vBaby->setAge(Mob::kBabyStartAge);

  auto vBehindWall = spawnVillager(world, {12.5, 64.0, 8.5}); // occluded by stone
  auto vBehindGlass = spawnVillager(world, {8.5, 64.0, 12.5}); // occluded by glass

  auto zOccluded = createMob(world, "minecraft:zombie");
  zOccluded->setPos({4.5, 64.0, 8.5}); // dist 4.0, occluded by stone
  zOccluded->oldPosition = zOccluded->position;
  world.addEntity(zOccluded);

  // Add >8 extra open-air villagers to exercise inline-8 -> overflowCache_ path.
  std::vector<std::shared_ptr<Villager>> extraVillagers;
  for (int i = 0; i < 8; ++i) {
    extraVillagers.push_back(
        spawnVillager(world, {8.5 + (i % 4) * 0.25, 64.0, 7.2 - (i / 4) * 0.25}));
  }

  const auto &sensors = observer->brain().sensors();
  require(sensors.size() == 8, "Villager must register 8 sensors");

  // 1. NearestLivingEntitiesSensor populates lazy memory with ZERO eager LOS calls.
  sensors[0]->doTick(world, *observer);
  auto visible = observer->brain().nearestVisibleLivingEntities();
  require(visible != nullptr && !visible->empty(),
          "NearestVisibleLivingEntities must be populated");
  require(visible->losCacheSize() == 0 && visible->losComputedCount() == 0,
          "NearestLivingEntitiesSensor must NOT eagerly compute LOS");

  // 2. VillagerHostilesSensor evaluates type/distance predicate BEFORE LOS,
  //    stopping at zNear without checking LOS on villagers or zOccluded.
  sensors[4]->doTick(world, *observer);
  const auto hostileMem =
      observer->brain().getMemoryAs<std::weak_ptr<Entity>>(
          MemoryModuleType::NearestHostile);
  require(hostileMem.has_value() && hostileMem->lock().get() == zNear.get(),
          "VillagerHostilesSensor must detect nearest visible hostile zNear");
  require(visible->losComputedCount() == 1 && visible->losCacheSize() == 1,
          "VillagerHostilesSensor must compute LOS only for zNear (predicate-first)");

  // Repeat VillagerHostilesSensor on same snapshot -> 100% cache hit.
  sensors[4]->doTick(world, *observer);
  require(visible->losComputedCount() == 1 && visible->losCacheSize() == 1,
          "Repeated VillagerHostilesSensor query must reuse LOS cache");

  // 3. VillagerBabiesSensor evaluates baby predicate BEFORE LOS, checking only vBaby.
  sensors[6]->doTick(world, *observer);
  const auto babiesMem =
      observer->brain().getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
          MemoryModuleType::VisibleVillagerBabies);
  require(babiesMem.has_value() && babiesMem->size() == 1 &&
              babiesMem->at(0).lock().get() == vBaby.get(),
          "VillagerBabiesSensor must detect only visible baby vBaby");
  require(visible->losComputedCount() == 2 && visible->losCacheSize() == 2,
          "VillagerBabiesSensor must compute LOS only for baby villagers");

  // 4. contains() parity across open air, stone wall, and glass occlusion.
  require(visible->contains(world, *observer, *vNear),
          "open-air villager must be visible");
  require(!visible->contains(world, *observer, *vBehindWall),
          "villager behind stone wall must NOT be visible");
  require(!visible->contains(world, *observer, *vBehindGlass),
          "villager behind glass (COLLIDER clip) must NOT be visible");

  // 5. Lazy findAll matches eager hasLineOfSight reference over all nearby entities
  //    and exercises >8 overflow cache.
  const auto nearbyOpt =
      observer->brain().getMemoryAs<std::vector<std::weak_ptr<Entity>>>(
          MemoryModuleType::NearestLivingEntities);
  require(nearbyOpt.has_value(), "NearestLivingEntities must be present");

  std::vector<Entity *> expectedVisible;
  for (const auto &wp : *nearbyOpt) {
    auto sp = wp.lock();
    if (sp && observer->hasLineOfSight(world, *sp))
      expectedVisible.push_back(sp.get());
  }

  const auto actualVisible =
      visible->findAll(world, *observer, [](const Entity &) { return true; });
  require(actualVisible.size() == expectedVisible.size(),
          "lazy findAll size must match eager hasLineOfSight");
  for (std::size_t i = 0; i < actualVisible.size(); ++i) {
    require(actualVisible[i].lock().get() == expectedVisible[i],
            "lazy findAll order/elements must match eager hasLineOfSight");
  }

  const std::size_t computedAfterAll = visible->losComputedCount();
  require(visible->losCacheSize() == nearbyOpt->size(),
          "overflow cache must hold all queried nearby entities");
  const auto secondFindAll =
      visible->findAll(world, *observer, [](const Entity &) { return true; });
  require(secondFindAll.size() == actualVisible.size(),
          "cached findAll must return identical results");
  require(visible->losComputedCount() == computedAfterAll,
          "second findAll over same snapshot must hit cache with 0 new LOS evaluations");

  std::cout << "test 15 (Lazy NearestVisibleLivingEntities Parity) ok\n";
}

} // namespace

int main() {
  try {
    testGossipContainer();
    testMerchantOffersAndTrades();
    testScheduleAndSensors();
    testPoiBindingProfessionAndLocking();
    testWorkRestockAndSleep();
    testRestockDayRollover();
    testCourtshipRequiresVisiblePartner();
    testBreedingAndFoodSharing();
    testIronGolemSummoning();
    testIronGolemSpawnObstruction();
    testIronGolemSummoningInShallowWater();
    testTradingLevelUpAndReputation();
    testZombieVillagerCuring();
    testNbtRoundtrip();
    testZombieTargetsVillagerAndSyncSlotIds();
    testBedWakeUpRelocationInEnclosedCell();
    testSensorScanRatesAndStaggering();
    testMultiCycleDayNightSurvival();
    testBrainTargetableRange();
    testFarmerWork();
    testLazyNearestVisibleLivingEntitiesParity();
    std::cout << "villager_ai: all tests passed\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "villager_ai FAILED: " << ex.what() << '\n';
    return 1;
  }
}
