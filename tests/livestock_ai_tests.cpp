#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/ai/goal/animal_goals.hpp"
#include "redstone/world/entity/entity_codec.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/item/item.hpp"
#include "redstone/world/level/world.hpp"
#ifdef REDSTONE_HAVE_PROTOCOL
#include "redstone/network/session.hpp"
#include "redstone/world/level/world_observers.hpp"
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace redstone;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "livestock_ai_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define CHECK(cond) require((cond), #cond, __LINE__)

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          bool creative = false,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

void testPigTemptBreedFollowAndGrowth() {
  // Part A: Pig food & tempt items (carrot/potato/beetroot/carrot_on_a_stick, not wheat).
  {
    World world;
    world.setSeed(1001);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

    auto pigMob = createMob(world, "minecraft:pig");
    auto *pig = dynamic_cast<Pig *>(pigMob.get());
    CHECK(pig != nullptr);
    CHECK(pig->isFood(itemStack("minecraft:carrot", 1)));
    CHECK(pig->isFood(itemStack("minecraft:potato", 1)));
    CHECK(pig->isFood(itemStack("minecraft:beetroot", 1)));
    CHECK(!pig->isFood(itemStack("minecraft:wheat", 1)));
    CHECK(!pig->isFood(itemStack("minecraft:carrot_on_a_stick", 1)));

    pig->setPos({0.5, 64.0, 0.5});
    pig->onGround = true;
    pig->setPersistenceRequired();
    world.addEntity(pigMob);

    auto player = spawnPlayer(world, {6.5, 64.0, 0.5}, false, "PigTempt");
    // Wheat must not tempt pigs.
    player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:wheat", 1));
    for (int i = 0; i < 20; ++i) {
      world.tick();
    }
    const double distWithWheat = pig->distanceToSqr(*player);
    CHECK(distWithWheat > 25.0);

    // carrot_on_a_stick in OffHand tempts pig closer.
    player->setItemSlot(EquipmentSlot::MainHand, {});
    player->setItemSlot(EquipmentSlot::OffHand,
                        itemStack("minecraft:carrot_on_a_stick", 1));
    for (int i = 0; i < 80; ++i) {
      world.tick();
    }
    CHECK(pig->distanceToSqr(*player) < 16.0);

    // Beetroot in MainHand also tempts pig.
    player->setPos({-5.5, 64.0, 0.5});
    world.synchronizeEntityAfterMove(*player, {6.5, 64.0, 0.5});
    player->setItemSlot(EquipmentSlot::OffHand, {});
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:beetroot", 1));
    for (int i = 0; i < 100; ++i) {
      world.tick();
    }
    CHECK(pig->distanceToSqr(*player) < 16.0);
  }

  // Part B: Feeding two adult pigs -> event 18 -> BreedGoal spawns baby -> FollowParentGoal & growth.
  {
    World world;
    world.setSeed(1002);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

    std::vector<std::pair<int, std::uint8_t>> events;
    world.observers().entityEventObserver = [&](int eid, std::uint8_t ev) {
      events.emplace_back(eid, ev);
    };

    auto pigA = std::dynamic_pointer_cast<Pig>(createMob(world, "minecraft:pig"));
    auto pigB = std::dynamic_pointer_cast<Pig>(createMob(world, "minecraft:pig"));
    CHECK(pigA != nullptr && pigB != nullptr);
    pigA->setPos({0.5, 64.0, 0.5});
    pigA->onGround = true;
    pigA->setPersistenceRequired();
    pigB->setPos({4.5, 64.0, 0.5});
    pigB->onGround = true;
    pigB->setPersistenceRequired();
    world.addEntity(pigA);
    world.addEntity(pigB);

    auto feeder = spawnPlayer(world, {2.5, 64.0, 2.5}, false, "Feeder");
    feeder->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:carrot", 4));

    CHECK(pigA->interact(world, *feeder));
    CHECK(feeder->getItemBySlot(EquipmentSlot::MainHand).count == 3);
    CHECK(pigA->isInLove());

    CHECK(pigB->interact(world, *feeder));
    CHECK(feeder->getItemBySlot(EquipmentSlot::MainHand).count == 2);
    CHECK(pigB->isInLove());

    // Event 18 emitted on feeding both pigs.
    int heartEvents = 0;
    for (const auto &[eid, ev] : events) {
      if ((eid == pigA->id || eid == pigB->id) && ev == 18) {
        ++heartEvents;
      }
    }
    CHECK(heartEvents >= 2);

    // Clear player's item so TemptGoal does not distract from breeding.
    feeder->setItemSlot(EquipmentSlot::MainHand, {});

    std::shared_ptr<Pig> baby;
    for (int i = 0; i < 120; ++i) {
      world.tick();
      for (const auto &e : world.entities) {
        if (auto candidate = std::dynamic_pointer_cast<Pig>(e)) {
          if (candidate.get() != pigA.get() && candidate.get() != pigB.get()) {
            baby = candidate;
            break;
          }
        }
      }
      if (baby) {
        break;
      }
    }
    CHECK(baby != nullptr);
    CHECK(baby->isBaby());
    CHECK(baby->getAge() < 0);
    CHECK(!pigA->isInLove() && !pigB->isInLove());
    CHECK(pigA->getAge() > 5000 && pigB->getAge() > 5000);

    // Place baby 10 blocks away from pigA and verify FollowParentGoal brings it closer.
    pigA->setNoAi(true);
    pigB->setPos({40.0, 64.0, 40.0});
    world.synchronizeEntityAfterMove(*pigB, pigB->position);
    baby->setPos({10.5, 64.0, 0.5});
    world.synchronizeEntityAfterMove(*baby, baby->position);
    const double startDistSqr = baby->distanceToSqr(*pigA);
    for (int i = 0; i < 80; ++i) {
      world.tick();
    }
    CHECK(baby->distanceToSqr(*pigA) < startDistSqr - 4.0);

    // Feeding baby speeds up growth, and ticking age to 0 turns it into adult.
    const int ageBeforeFeed = baby->getAge();
    feeder->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:potato", 2));
    CHECK(baby->interact(world, *feeder));
    CHECK(feeder->getItemBySlot(EquipmentSlot::MainHand).count == 1);
    CHECK(baby->getAge() > ageBeforeFeed);

    baby->setAge(-3);
    CHECK(baby->isBaby());
    for (int i = 0; i < 5; ++i) {
      world.tick();
    }
    CHECK(!baby->isBaby());
    CHECK(baby->getAge() == 0);
    CHECK(!baby->entityData().get<bool>(Mob::kDataBabyId));

    // NBT round-trip preserves InLove & Age.
    pigA->setInLoveTime(321);
    pigA->setAge(0);
    std::string err;
    nbt::Tag nbtTag = entity_codec::encodeEntityNbt(*pigA, err);
    CHECK(nbtTag.type == 10);
    auto decoded = entity_codec::decodeEntityNbt(world, nbtTag);
    CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto decodedPig = std::dynamic_pointer_cast<Pig>(decoded.entity);
    CHECK(decodedPig != nullptr);
    CHECK(decodedPig->getInLoveTime() == 321);
  }
}

void testCowTemptPanicAndBreed() {
  World world;
  world.setSeed(2001);
  fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -20, 20, 63, -20, 20);

  auto cowA = std::dynamic_pointer_cast<Cow>(createMob(world, "minecraft:cow"));
  auto cowB = std::dynamic_pointer_cast<Cow>(createMob(world, "minecraft:cow"));
  auto mooshroom =
      std::dynamic_pointer_cast<Cow>(createMob(world, "minecraft:mooshroom"));
  CHECK(cowA != nullptr && cowB != nullptr && mooshroom != nullptr);
  CHECK(cowA->isFood(itemStack("minecraft:wheat", 1)));
  CHECK(!cowA->isFood(itemStack("minecraft:carrot", 1)));

  cowA->setPos({0.5, 64.0, 0.5});
  cowA->onGround = true;
  cowA->setPersistenceRequired();
  cowB->setPos({1.5, 64.0, 0.5});
  cowB->onGround = true;
  cowB->setPersistenceRequired();
  world.addEntity(cowA);
  world.addEntity(cowB);

  auto player = spawnPlayer(world, {6.5, 64.0, 0.5}, false, "CowTester");
  player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:carrot", 1));
  for (int i = 0; i < 20; ++i) {
    world.tick();
  }
  CHECK(cowA->distanceToSqr(*player) > 25.0);

  player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:wheat", 4));
  for (int i = 0; i < 60; ++i) {
    world.tick();
  }
  CHECK(cowA->distanceToSqr(*player) < 16.0);

  // Feed both cows to breed a baby cow.
  CHECK(cowA->interact(world, *player));
  CHECK(cowB->interact(world, *player));
  player->setItemSlot(EquipmentSlot::MainHand, {});
  std::shared_ptr<Cow> calf;
  for (int i = 0; i < 120; ++i) {
    world.tick();
    for (const auto &e : world.entities) {
      if (auto c = std::dynamic_pointer_cast<Cow>(e)) {
        if (c.get() != cowA.get() && c.get() != cowB.get()) {
          calf = c;
          break;
        }
      }
    }
    if (calf)
      break;
  }
  CHECK(calf != nullptr);
  CHECK(calf->isBaby());
  CHECK(calf->typeName() == "minecraft:cow");

  // Attacking cowA triggers PanicGoal (speed 2.0) and clears inLove.
  cowA->setAge(0);
  cowA->setInLove(world, player.get());
  CHECK(cowA->isInLove());
  const Vec3 beforeHurtPos = cowA->position;
  CHECK(cowA->hurtServer(
      world, DamageSource::fromKind(DamageKind::PlayerAttack, player.get()),
      1.0f));
  CHECK(!cowA->isInLove());
  bool sawPanic = false;
  for (int i = 0; i < 30; ++i) {
    world.tick();
    if (cowA->isPanicking())
      sawPanic = true;
  }
  CHECK(sawPanic);
  CHECK((cowA->position - beforeHurtPos).lengthSqr() > 1.0);
}

void testSheepEatGrassShearAndBreed() {
  // Part A: EatBlockGoal eats short_grass and grass_block -> dirt, broadcasts event 10, regrows wool.
  {
    World world;
    world.setSeed(3001);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -8, 8, 63, -8, 8);
    world.setBlock(Pos{0, 64, 0}, Blocks::SHORT_GRASS.defaultState(), 18);

    std::vector<std::pair<int, std::uint8_t>> events;
    world.observers().entityEventObserver = [&](int eid, std::uint8_t ev) {
      events.emplace_back(eid, ev);
    };

    auto sheep =
        std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
    CHECK(sheep != nullptr);
    sheep->setPos({0.5, 64.0, 0.5});
    sheep->onGround = true;
    sheep->setSheared(true);
    sheep->setBaby(true); // baby EatBlockGoal chance is 1/25 per goal-tick
    world.addEntity(sheep);
    const int initialBabyAge = sheep->getAge();

    // Drive EatBlockGoal directly as well as via ticks to avoid flakiness while testing full goal lifecycle.
    EatBlockGoal eatGoal(*sheep);
    bool started = false;
    for (int attempt = 0; attempt < 500 && !started; ++attempt) {
      if (eatGoal.canUse(world)) {
        eatGoal.start(world);
        started = true;
      }
    }
    CHECK(started);
    CHECK(eatGoal.getEatAnimationTick() == Goal::adjustedTickDelay(40));
    bool sawEvent10 = false;
    for (const auto &[eid, ev] : events) {
      if (eid == sheep->id && ev == 10)
        sawEvent10 = true;
    }
    CHECK(sawEvent10);

    while (eatGoal.canContinueToUse(world)) {
      eatGoal.tick(world);
    }
    CHECK(world.getBlock(Pos{0, 64, 0}).isAir());
    CHECK(!sheep->isSheared());
    CHECK(sheep->getAge() > initialBabyAge); // baby aged up by 60 seconds

    // Now test grass_block -> dirt below sheep when no short_grass at feet.
    sheep->setSheared(true);
    sheep->setPos({2.5, 64.0, 2.5});
    bool started2 = false;
    for (int attempt = 0; attempt < 500 && !started2; ++attempt) {
      if (eatGoal.canUse(world)) {
        eatGoal.start(world);
        started2 = true;
      }
    }
    CHECK(started2);
    while (eatGoal.canContinueToUse(world)) {
      eatGoal.tick(world);
    }
    CHECK(world.getBlock(Pos{2, 63, 2}).is(Blocks::DIRT));
    CHECK(!sheep->isSheared());
  }

  // Part B: Shearing with shears, DATA_WOOL_ID, wool ItemEntity drops, breeding, NBT round-trip.
  {
    World world;
    world.setSeed(3002);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -12, 12, 63, -12, 12);

    auto sheepA =
        std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
    auto sheepB =
        std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
    CHECK(sheepA != nullptr && sheepB != nullptr);
    sheepA->finalizeSpawn(world, EntitySpawnReason::Natural);
    CHECK(sheepA->color() < 16);
    sheepA->setColor(6); // pink
    sheepB->setColor(11); // blue
    sheepA->setPos({0.5, 64.0, 0.5});
    sheepA->onGround = true;
    sheepA->setPersistenceRequired();
    sheepB->setPos({2.5, 64.0, 0.5});
    sheepB->onGround = true;
    sheepB->setPersistenceRequired();
    world.addEntity(sheepA);
    world.addEntity(sheepB);

    auto player = spawnPlayer(world, {1.5, 64.0, 2.5}, false, "Shearer");
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:shears", 1));
    CHECK(sheepA->interact(world, *player));
    CHECK(sheepA->isSheared());
    CHECK((sheepA->entityData().get<std::int8_t>(Sheep::kDataWoolId) & 0x10) !=
          0);
    CHECK(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 1);

    // Already sheared sheep cannot be sheared again.
    CHECK(!sheepA->interact(world, *player));

    int pinkWoolDrops = 0;
    for (const auto &e : world.entities) {
      if (auto *item = dynamic_cast<ItemEntity *>(e.get())) {
        if (item->item.id() == "minecraft:pink_wool") {
          pinkWoolDrops += item->item.count;
        }
      }
    }
    CHECK(pinkWoolDrops >= 1 && pinkWoolDrops <= 3);

    // Breed sheepA & sheepB -> lamb inherits one of parents' colors (6 or 11).
    player->setItemSlot(EquipmentSlot::MainHand,
                        itemStack("minecraft:wheat", 2));
    CHECK(sheepA->interact(world, *player));
    CHECK(sheepB->interact(world, *player));
    player->setItemSlot(EquipmentSlot::MainHand, {});

    std::shared_ptr<Sheep> lamb;
    for (int i = 0; i < 120; ++i) {
      world.tick();
      for (const auto &e : world.entities) {
        if (auto s = std::dynamic_pointer_cast<Sheep>(e)) {
          if (s.get() != sheepA.get() && s.get() != sheepB.get()) {
            lamb = s;
            break;
          }
        }
      }
      if (lamb)
        break;
    }
    CHECK(lamb != nullptr);
    CHECK(lamb->isBaby());
    CHECK(lamb->color() == 6 || lamb->color() == 11);

    // NBT round-trip preserves Color & Sheared.
    std::string err;
    nbt::Tag tag = entity_codec::encodeEntityNbt(*sheepA, err);
    CHECK(tag.type == 10);
    auto decoded = entity_codec::decodeEntityNbt(world, tag);
    CHECK(decoded.status == entity_codec::DecodeStatus::Ok);
    auto decodedSheep = std::dynamic_pointer_cast<Sheep>(decoded.entity);
    CHECK(decodedSheep != nullptr);
    CHECK(decodedSheep->isSheared());
    CHECK(decodedSheep->color() == 6);
  }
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

void joinPlayer(net::Session &session, const net::ProtocolData &data,
                const std::string &name) {
  net::Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(net::frame(0, out.data));

  out = {};
  out.string(name);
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
  session.receive(
      net::frame(data.packet("play", "serverbound", "accept_teleportation"),
                 out.data));
}

void testProtocol775LivestockHooks(const std::filesystem::path &protocolDir) {
  const net::ProtocolData data(protocolDir);
  const int entityEventId = data.packet("play", "clientbound", "entity_event");
  const int setInvId =
      data.packet("play", "clientbound", "set_player_inventory");

  World world;
  world.setSeed(4001);
  fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

  net::ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.playerId = world.allocateEntityId();
  opts.spawnPlayerEntity = true;

  net::Session session(world, data, opts);
  world.observers().entityAddedObserver = [&](const Entity &e) { session.entityAdded(e); };
  world.observers().entityRemovedObserver = [&](int id) { session.entityRemoved(id); };
  world.observers().entityTrackingBroadcastObserver = [&]() { session.broadcastEntities(); };
  world.observers().entityEventObserver = [&](int id, std::uint8_t ev) {
    session.sendEntityEvent(id, ev);
  };

  joinPlayer(session, data, "Rancher");
  CHECK(session.playerEntity() != nullptr);

  auto cow = std::dynamic_pointer_cast<Cow>(createMob(world, "minecraft:cow"));
  cow->setPos({5.5, 64.0, 4.5});
  cow->onGround = true;
  cow->setPersistenceRequired();
  world.addEntity(cow);

  world.tick();
  session.tick();
  (void)drainPackets(session);

  // Give player wheat via creative slot packet before switching to survival,
  // then switch carried slot to slot 2.
  {
    net::Writer cw;
    cw.i16(38); // hotbar slot 2 -> inventory index 2
    cw.varInt(3);
    cw.varInt(data.registry.itemId("minecraft:wheat"));
    cw.varInt(0);
    cw.varInt(0);
    session.receive(net::frame(
        data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));

    session.setGameMode(0); // survival so feeding decrements stack

    net::Writer carry;
    carry.i16(2);
    session.receive(net::frame(
        data.packet("play", "serverbound", "set_carried_item"), carry.data));
    CHECK(session.playerEntity()->getItemBySlot(EquipmentSlot::MainHand).id() ==
          "minecraft:wheat");
    CHECK(
        session.playerEntity()->getItemBySlot(EquipmentSlot::MainHand).count ==
        3);
    (void)drainPackets(session);
  }

  // Right-click cow via serverbound interact packet -> love + entity_event(18) + hotbar decrement.
  {
    net::Writer interact;
    interact.varInt(cow->id);
    interact.varInt(0); // MainHand
    interact.u8(0);     // zero LpVec3
    interact.bool_(false);
    session.receive(
        net::frame(data.packet("play", "serverbound", "interact"), interact.data));
    CHECK(cow->isInLove());
    CHECK(
        session.playerEntity()->getItemBySlot(EquipmentSlot::MainHand).count ==
        2);
    CHECK(session.inventory()[2].count == 2);

    const auto pkts = drainPackets(session);
    bool gotHeartEvent = false;
    bool gotSlotUpdate = false;
    for (const auto &p : pkts) {
      if (p.id == entityEventId) {
        net::Reader r(p.payload);
        if (r.i32() == cow->id && r.u8() == 18 && r.empty())
          gotHeartEvent = true;
      }
      if (p.id == setInvId) {
        net::Reader r(p.payload);
        if (r.varInt() == 2)
          gotSlotUpdate = true;
      }
    }
    CHECK(gotHeartEvent);
    CHECK(gotSlotUpdate);
  }

  // Left-click cow via serverbound attack packet -> hurt, knockback, clears love, triggers panic.
  {
    const float hpBefore = cow->health();
    net::Writer atk;
    atk.varInt(cow->id);
    session.receive(
        net::frame(data.packet("play", "serverbound", "attack"), atk.data));
    CHECK(cow->health() < hpBefore);
    CHECK(!cow->isInLove());
    CHECK(cow->lastHurtByMob() == session.playerEntity());

    bool panicked = false;
    for (int i = 0; i < 20; ++i) {
      world.tick();
      if (cow->isPanicking())
        panicked = true;
    }
    CHECK(panicked);
  }

  // Direct broadcastEntityEvent(10) propagates entity_event packet for tracked entity.
  {
    (void)drainPackets(session);
    world.broadcastEntityEvent(*cow, 10);
    const auto pkts = drainPackets(session);
    bool gotEvent10 = false;
    for (const auto &p : pkts) {
      if (p.id == entityEventId) {
        net::Reader r(p.payload);
        if (r.i32() == cow->id && r.u8() == 10 && r.empty())
          gotEvent10 = true;
      }
    }
    CHECK(gotEvent10);
  }
}
#endif

} // namespace

int main(int argc, char **argv) {
  testPigTemptBreedFollowAndGrowth();
  testCowTemptPanicAndBreed();
  testSheepEatGrassShearAndBreed();
#ifdef REDSTONE_HAVE_PROTOCOL
  if (argc >= 2 && std::filesystem::exists(argv[1])) {
    testProtocol775LivestockHooks(argv[1]);
  }
#else
  (void)argc;
  (void)argv;
#endif
  std::cout << "All livestock_ai_tests passed!\n";
  return 0;
}
