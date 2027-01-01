#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include <cassert>
#include <cmath>
#include <type_traits>
#include <vector>
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;

namespace {

void loadFlatArea(World &world, int minCx = -1, int maxCx = 2, int minCz = -1,
                  int maxCz = 2, int floorY = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, floorY, cz * 16 + lz},
                         defaultState("stone"), 2);
        }
      }
    }
  }
}

static_assert(std::is_base_of_v<LivingEntity, Avatar> && std::is_abstract_v<Avatar>);
static_assert(std::is_base_of_v<Avatar, Player> && std::is_abstract_v<Player>);
static_assert(std::is_base_of_v<Player, ServerPlayer>);

void testPlayerLayers() {
  World world;
  loadFlatArea(world, 0, 0, 0, 0);
  auto server = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64, 4.5}, "Layers");
  Player &player = *server;
  Avatar &avatar = player;
  assert(avatar.isPlayer() && avatar.getMainArm() == 1);
  avatar.setMainArm(0);
  assert(server->entityData().get<int>(ServerPlayer::kDataPlayerMainHandId) == 0);
  server->entityData().set(Avatar::kDataPlayerModeCustomisationId, std::int8_t{5});
  assert(avatar.isModelPartShown(5) && !avatar.isModelPartShown(3));
  const auto dying = avatar.getDimensions(Pose::Dying);
  assert(dying.fixed && dying.width == 0.2f && dying.height == 0.2f &&
         dying.eyeHeight == 1.62f);

  world.addEntity(server);
  player.takeXpDelay = 3;
  player.cooldowns.addCooldown(std::string("minecraft:stone"), 3);
  server->wardenSpawnTracker.cooldownTicks = 3;
  server->invulnerableTime = 3;
  world.tick();
  assert(player.takeXpDelay == 2 && player.timeSinceRest == 1);
  assert(player.cooldowns.remainingTicks("minecraft:stone") == 2);
  assert(player.attackStrengthTicker == 1);
  assert(server->wardenSpawnTracker.cooldownTicks == 2);
  assert(server->invulnerableTime == 2);

  player.inventory[3] = itemStack("minecraft:stone", 7);
  player.syncInventoryFromSession(player.inventory, 3);
  assert(server->getItemBySlot(EquipmentSlot::MainHand).count == 7);
  player.setEnderChestItem(26, itemStack("minecraft:diamond", 2));
  world.tick();
  assert(player.attackStrengthTicker == 0);
  auto saved = PlayerDataStorage::encodePlayer(*server);
  ServerPlayer restored(world);
  PlayerDataStorage::decodePlayer(restored, saved);
  assert(restored.position.x == player.position.x &&
         restored.position.y == player.position.y &&
         restored.position.z == player.position.z);
  assert(restored.selectedSlot == 3 && restored.getInventoryItem(3).count == 7);
  assert(restored.getItemBySlot(EquipmentSlot::MainHand).count == 7);
  assert(restored.getEnderChestItem(26).count == 2);
  assert(restored.wardenSpawnTracker.cooldownTicks == 1);
}

void testShoulderParrots() {
  World world;
  loadFlatArea(world, 0, 0, 0, 0);
  const Vec3 pos{4.5, 64.0, 4.5};
  auto player = std::make_shared<ServerPlayer>(world, pos, "Owner");
  player->creative = false;
  world.addEntity(player);
  player->onGround = true;
  auto spawnBird = [&](int variant) {
    auto bird = std::make_shared<Parrot>();
    bird->setPos(pos);
    bird->setVariantId(variant);
    world.addEntity(bird);
    bird->tame(*player);
    return bird;
  };

  using Variant = std::optional<std::uint32_t>;
  constexpr auto left = ServerPlayer::kDataShoulderParrotLeftId;
  constexpr auto right = ServerPlayer::kDataShoulderParrotRightId;
  auto first = spawnBird(0);
  // Keep movement/AI out of the cooldown measurement, then run the real selector.
  first->setNoAi(true);
  first->setNoGravity(true);
  for (int i = 0; i < 100; ++i)
    first->tick(world);
  assert(!first->canSitOnShoulder());
  first->tick(world);
  assert(first->canSitOnShoulder());
  first->setNoAi(false);
  first->setNoGravity(false);
  first->setPos(pos);
  first->setInSittingPose(false);
  player->flying = true;
  first->goalSelector().tick(world);
  assert(!first->isRemoved());
  player->flying = false;
  player->onGround = false;
  first->goalSelector().tick(world);
  assert(!first->isRemoved());
  player->onGround = true;
  world.setGameTime(100);
  first->goalSelector().tick(world);
  assert(first->isRemoved() && !world.hasEntityUuid(first->uuid));
  assert(player->entityData().get<Variant>(left) == 0u);
  assert(!player->entityData().get<Variant>(right));

  world.setGameTime(110);
  auto second = spawnBird(4);
  const bool landed = second->setEntityOnShoulder(world, *player);
  assert(landed && second->isRemoved() && !world.hasEntityUuid(second->uuid));
  assert(player->entityData().get<Variant>(right) == 4u);
  auto third = spawnBird(2);
  const bool full = third->setEntityOnShoulder(world, *player);
  assert(!full && !third->isRemoved());
  const auto saved = PlayerDataStorage::encodePlayer(*player);
  assert(saved.value.contains("ShoulderEntityLeft"));
  assert(saved.value.contains("ShoulderEntityRight"));

  world.setGameTime(130);
  const auto damage = DamageSource::fromKind(DamageKind::Generic);
  player->hurtServer(world, damage, 1.0f);
  assert(!world.hasEntityUuid(first->uuid) && !world.hasEntityUuid(second->uuid));
  world.setGameTime(131);
  player->setInvulnerable(true);
  player->hurtServer(world, damage, 1.0f);
  assert(!world.hasEntityUuid(first->uuid) && !world.hasEntityUuid(second->uuid));
  player->setInvulnerable(false);
  const auto beforeRelease = player->entityData().revision();
  // Even if the previous hit still blocks health loss, the parrots dismount.
  player->hurtServer(world, damage, 1.0f);
  assert(!player->entityData().get<Variant>(left));
  assert(!player->entityData().get<Variant>(right));
  int clearedSlots = 0;
  for (const auto &entry : player->entityData().dirtySince(beforeRelease)) {
    if (entry.id == left || entry.id == right) {
      assert(entry.serializer == EntityDataSerializer::OptionalUnsignedInt);
      assert(!std::get<Variant>(entry.value));
      ++clearedSlots;
    }
  }
  assert(clearedSlots == 2);
  int restored = 0;
  for (Entity *entity : world.entitiesIn(player->boundingBox().inflate(2.0))) {
    auto *bird = dynamic_cast<Parrot *>(entity);
    if (!bird || bird == third.get())
      continue;
    assert(bird->uuid == first->uuid || bird->uuid == second->uuid);
    assert(bird->variantId() == (bird->uuid == first->uuid ? 0 : 4));
    assert(bird->isTame() && bird->isOwnedBy(*player));
    assert(!bird->canSitOnShoulder());
    assert(bird->position.y == player->position.y + 0.7f);
    ++restored;
  }
  assert(restored == 2);
  const auto cleared = PlayerDataStorage::encodePlayer(
      *player, "minecraft:overworld", false, &saved);
  assert(!cleared.value.contains("ShoulderEntityLeft"));
  assert(!cleared.value.contains("ShoulderEntityRight"));

  World reload;
  loadFlatArea(reload, 0, 0, 0, 0);
  auto owner = std::make_shared<ServerPlayer>(reload, pos, "Owner");
  PlayerDataStorage::decodePlayer(*owner, saved);
  reload.addEntity(owner);
  assert(owner->entityData().get<Variant>(left) == 0u);
  assert(owner->entityData().get<Variant>(right) == 4u);
  // The seating timestamp is transient. Water on the first tick after login
  // releases both birds when the world clock is already beyond tick 20.
  reload.setGameTime(111);
  reload.setBlock({4, 64, 4}, defaultState("water"), 2);
  owner->tick(reload);
  assert(owner->isInWater());
  assert(reload.hasEntityUuid(first->uuid) && reload.hasEntityUuid(second->uuid));
  assert(owner->getShoulderEntityLeft().asCompound().empty());
  assert(owner->getShoulderEntityRight().asCompound().empty());
  assert(!owner->entityData().get<Variant>(left));
  assert(!owner->entityData().get<Variant>(right));

  // Player.startAutoSpinAttack must release immediately, before the next tick.
  auto partial = nbt::Tag::makeCompound();
  partial.put("id", nbt::Tag::makeString("minecraft:parrot"));
  partial.put("Variant", nbt::Tag::makeInt(7));
  player->onGround = true;
  const bool seated = player->setEntityOnShoulder(world, std::move(partial));
  assert(seated && player->entityData().get<Variant>(left) == 4u);
  world.setGameTime(152);
  player->startAutoSpinAttack(20, 8.0f, itemStack("minecraft:trident", 1));
  assert(player->isAutoSpinAttack());
  assert(!player->entityData().get<Variant>(left));
  int birds = 0;
  for (Entity *entity : world.entitiesIn(player->boundingBox().inflate(2.0)))
    if (dynamic_cast<Parrot *>(entity))
      ++birds;
  assert(birds == 4);
}

void testPressurePlatesAndRedstoneOre() {
  World world;
  loadFlatArea(world);

  const Pos woodPlate{2, 64, 2};
  const Pos stonePlate{4, 64, 2};
  const Pos orePos{6, 63, 2};
  world.setBlock(woodPlate, defaultState("oak_pressure_plate"), 3);
  world.setBlock(stonePlate, defaultState("stone_pressure_plate"), 3);
  world.setBlock(orePos, defaultState("redstone_ore"), 3);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "P");
  world.addEntity(player);

  // Move onto oak pressure plate.
  player->applyClientMovement(world, {2.5, 64.0, 2.5}, 0.0f, 0.0f, true);
  assert(world.getBlock(woodPlate).getView("powered") == "true");

  // Move onto stone pressure plate (must also trigger for LivingEntity/ServerPlayer).
  player->applyClientMovement(world, {4.5, 64.0, 2.5}, 0.0f, 0.0f, true);
  assert(world.getBlock(stonePlate).getView("powered") == "true");

  // Sneaking over redstone_ore must NOT light it.
  player->setShiftKeyDown(true);
  player->applyClientMovement(world, {6.5, 64.0, 2.5}, 0.0f, 0.0f, true);
  assert(world.getBlock(orePos).getView("lit") == "false");

  // Standing up and stepping on redstone_ore MUST light it.
  player->setShiftKeyDown(false);
  player->applyClientMovement(world, {6.5, 64.0, 2.5}, 0.0f, 0.0f, true);
  assert(world.getBlock(orePos).getView("lit") == "true");
}

void testTripwireHooksActivation() {
  World world;
  loadFlatArea(world);

  world.setBlock({1, 64, 5}, defaultState("stone"), 3);
  world.setBlock({5, 64, 5}, defaultState("stone"), 3);
  world.setBlock(
      {2, 64, 5},
      defaultState("tripwire_hook").with("facing", "east").with("attached", "true"),
      3);
  world.setBlock(
      {4, 64, 5},
      defaultState("tripwire_hook").with("facing", "west").with("attached", "true"),
      3);
  world.setBlock({3, 64, 5},
                 defaultState("tripwire")
                     .with("attached", "true")
                     .with("east", "true")
                     .with("west", "true"),
                 3);
  for (int i = 0; i < 4; ++i)
    world.tick();

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "P");
  world.addEntity(player);
  player->applyClientMovement(world, {3.5, 64.0, 5.5}, 0.0f, 0.0f, true);
  assert(world.getBlock({3, 64, 5}).getView("powered") == "true");
  assert(world.getBlock({2, 64, 5}).getView("powered") == "true");
  assert(world.getBlock({4, 64, 5}).getView("powered") == "true");

  // Move off tripwire and advance scheduled check (10 ticks).
  player->applyClientMovement(world, {0.5, 64.0, 0.5}, 0.0f, 0.0f, true);
  for (int i = 0; i < 12; ++i)
    world.tick();
  assert(world.getBlock({3, 64, 5}).getView("powered") == "false");
}

void testItemAndXpPickup() {
  World world;
  loadFlatArea(world);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "P");
  int pickedAmount = 0;
  player->onItemPickup = [&](const ItemStack &s) {
    pickedAmount += s.count;
    return s.count;
  };
  world.addEntity(player);

  std::vector<std::tuple<int, int, int>> taken;
  world.observers().entityTakenObserver = [&](int collectorId, int targetId, int amount) {
    taken.emplace_back(collectorId, targetId, amount);
  };

  auto item = std::make_shared<ItemEntity>(
      world, Vec3{2.6, 64.0, 2.5}, itemStack("minecraft:redstone", 12));
  item->pickupDelay = 0;
  world.addEntity(item);
  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{2.5, 64.0, 2.6}, 7);
  world.addEntity(orb);

  world.tick();
  assert(pickedAmount == 12);
  assert(player->totalExperience == 7);
  assert(item->isRemoved());
  assert(orb->isRemoved());
  assert(taken.size() == 2);

  // ItemEntity Owner UUID restricts pickup to matching player UUID only.
  auto ownerA = std::make_shared<ServerPlayer>(world, Vec3{6.5, 64.0, 6.5}, "A");
  auto otherB = std::make_shared<ServerPlayer>(world, Vec3{6.5, 64.0, 6.5}, "B");
  int pickedA = 0;
  int pickedB = 0;
  ownerA->onItemPickup = [&](const ItemStack &s) {
    pickedA += s.count;
    return s.count;
  };
  otherB->onItemPickup = [&](const ItemStack &s) {
    pickedB += s.count;
    return s.count;
  };
  world.addEntity(otherB);
  auto ownedItem = std::make_shared<ItemEntity>(
      world, Vec3{6.5, 64.0, 6.5}, itemStack("minecraft:diamond", 3));
  ownedItem->pickupDelay = 0;
  const EntityUuid targetUuid{11, 22, 33, 44};
  ownerA->uuid = targetUuid;
  ownedItem->setTarget(targetUuid);
  world.addEntity(ownedItem);

  world.tick();
  assert(pickedB == 0);
  assert(!ownedItem->isRemoved());

  world.addEntity(ownerA);
  world.tick();
  assert(pickedA == 3);
  assert(pickedB == 0);
  assert(ownedItem->isRemoved());
}

void testPistonPushAndRidingDetectorRail() {
  World world;
  loadFlatArea(world);

  // Piston at (4,64,4) facing east with redstone block.
  world.setBlock({3, 64, 4}, defaultState("redstone_block"), 3);
  world.setBlock({4, 64, 4},
                 defaultState("piston").with("facing", "east"), 3);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64.0, 4.5}, "P");
  world.addEntity(player);

  for (int i = 0; i < 6; ++i)
    world.tick();
  assert(player->position.x > 6.0);

  // Place detector rail + minecart, ride it, verify powered=true, then dismount.
  const Pos railPos{8, 64, 8};
  world.setBlock(railPos, defaultState("detector_rail"), 3);
  auto cart = std::make_shared<Minecart>(world, Vec3{8.5, 64.0625, 8.5});
  world.addEntity(cart);
  assert(player->startRiding(*cart));
  for (int i = 0; i < 12; ++i)
    world.tick();
  assert(world.getBlock(railPos).getView("powered") == "true");
  player->stopRiding();
  assert(!player->isPassenger());
}

void testBedSleepSkipsNight() {
  World world;
  world.setDayTime(14000);
  loadFlatArea(world);
  world.setBlock({3, 64, 3},
                 defaultState("red_bed").with("part", "head"), 3);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 64.0, 3.5}, "P");
  world.addEntity(player);

  int skippedCount = 0;
  world.observers().nightSkippedObserver = [&]() { ++skippedCount; };
  player->timeSinceRest = 80000;
  assert(player->timeSinceRest == 80000);
  assert(player->sleepInBedAt(world, {3, 64, 3}));
  assert(player->isSleeping());
  assert(player->timeSinceRest == 0);
  for (int i = 0; i < ServerPlayer::kSleepDurationTicks; ++i)
    world.tick();
  assert(skippedCount == 1);
  assert(!player->isSleeping());
}

void testPortalDimensionTransfer() {
  ServerWorldSet set;
  auto owLevel = std::make_unique<DimensionLevel>();
  owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                   overworldDimensionType()};
  owLevel->world = std::make_unique<World>();
  owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
  World *overworld = owLevel->world.get();

  auto netherLevel = std::make_unique<DimensionLevel>();
  netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                       netherDimensionType()};
  netherLevel->world = std::make_unique<World>(
      netherDimensionType(), 1000000, "minecraft:the_nether");
  World *nether = netherLevel->world.get();

  set.levels().push_back(std::move(owLevel));
  set.levels().push_back(std::move(netherLevel));

  loadFlatArea(*overworld, -1, 1, -1, 1, 63);
  loadFlatArea(*nether, -1, 1, -1, 1, 63);
  for (int y = 63; y <= 67; ++y) {
    overworld->setBlock({1, y, 2}, defaultState("obsidian"), 3);
    overworld->setBlock({4, y, 2}, defaultState("obsidian"), 3);
  }
  for (int x = 1; x <= 4; ++x) {
    overworld->setBlock({x, 63, 2}, defaultState("obsidian"), 3);
    overworld->setBlock({x, 67, 2}, defaultState("obsidian"), 3);
  }
  assert(overworld->setBlock({2, 64, 2}, Blocks::FIRE.defaultState(), 3));
  for (int y = 63; y <= 67; ++y) {
    nether->setBlock({-1, y, 0}, defaultState("obsidian"), 3);
    nether->setBlock({2, y, 0}, defaultState("obsidian"), 3);
  }
  for (int x = -1; x <= 2; ++x) {
    nether->setBlock({x, 63, 0}, defaultState("obsidian"), 3);
    nether->setBlock({x, 67, 0}, defaultState("obsidian"), 3);
  }
  assert(nether->setBlock({0, 64, 0}, Blocks::FIRE.defaultState(), 3));

  auto player = std::make_shared<ServerPlayer>(*overworld, Vec3{2.5, 64.0, 2.5},
                                               "PortalTester");
  player->creative = false;
  overworld->addEntity(player);
  player->applyClientMovement(*overworld, {2.5, 64.0, 2.5}, 0.0f, 0.0f, true);
  for (int i = 0; i < 85; ++i) {
    set.tick(true, true);
    bool inNether = false;
    for (const auto &e : nether->entities)
      if (e.get() == player.get())
        inNether = true;
    if (inNether)
      break;
  }
  bool foundInNether = false;
  bool foundInOverworld = false;
  for (const auto &e : nether->entities)
    if (e.get() == player.get())
      foundInNether = true;
  for (const auto &e : overworld->entities)
    if (e.get() == player.get())
      foundInOverworld = true;
  assert(foundInNether && !foundInOverworld);
}

void testFallDamageSprintAndElytra() {
  World world;
  loadFlatArea(world, -1, 1, -1, 1, 63);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 72.0, 4.5},
                                               "Mover");
  player->creative = false;
  world.addEntity(player);

  // Fall 7 blocks -> takes fall damage (> 0) and resets fallDistance on landing.
  player->applyClientMovement(world, {4.5, 72.0, 4.5}, 0.0f, 0.0f, false);
  player->applyClientMovement(world, {4.5, 65.0, 4.5}, 0.0f, 0.0f, false);
  assert(std::abs(player->fallDistance - 7.0) < 1e-6);
  player->applyClientMovement(world, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  assert(player->fallDistance == 0.0);
  assert(player->health() < player->maxHealth());

  // SlowFalling & flying negate fall damage and clear fallDistance.
  const float afterFallHealth = player->health();
  player->addEffect(MobEffectInstance{MobEffectId::SlowFalling, 100, 0});
  player->applyClientMovement(world, {4.5, 72.0, 4.5}, 0.0f, 0.0f, false);
  player->applyClientMovement(world, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  assert(player->health() == afterFallHealth);
  player->removeAllEffects();

  player->flying = true;
  player->applyClientMovement(world, {4.5, 72.0, 4.5}, 0.0f, 0.0f, false);
  player->applyClientMovement(world, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  assert(player->health() == afterFallHealth);
  player->flying = false;

  // Sprint adds +30% speed modifier, ground sprinting adds exhaustion, low food stops sprint.
  player->setSprinting(true);
  assert(player->isSprinting());
  assert(std::abs(player->attributeValue(AttributeId::MovementSpeed) - 0.13) <
         1e-6);
  const float beforeEx = player->foodData.exhaustionLevel;
  player->applyClientMovement(world, {8.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  assert(player->foodData.exhaustionLevel > beforeEx + 0.35f);
  player->foodData.foodLevel = 6;
  player->tick(world);
  assert(!player->isSprinting());

  // Elytra: requires airborne + intact glider on chest; landing stops fall flying.
  player->setItemSlot(EquipmentSlot::Chest, itemStack("minecraft:elytra", 1));
  player->applyClientMovement(world, {4.5, 70.0, 4.5}, 0.0f, 0.0f, false);
  assert(player->tryToStartFallFlying(world));
  assert(player->isFallFlying());
  assert(player->pose() == Pose::FallFlying);
  player->applyClientMovement(world, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  assert(!player->isFallFlying());
  assert(player->pose() == Pose::Standing);
}

} // namespace

int main() {
  testPlayerLayers();
  testShoulderParrots();
  testPressurePlatesAndRedstoneOre();
  testTripwireHooksActivation();
  testItemAndXpPickup();
  testPistonPushAndRidingDetectorRail();
  testBedSleepSkipsNight();
  testPortalDimensionTransfer();
  testFallDamageSprintAndElytra();
  return 0;
}
