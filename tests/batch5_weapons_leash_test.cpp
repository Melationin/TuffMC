#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace tuff {
bool debugStickSelectProperty(World &world, ServerPlayer &player,
                              ItemStack &stack, Pos pos, const BlockState &state,
                              bool backward = false);
} // namespace tuff

namespace {
using namespace tuff;

#define B5_CHECK(cond)                                                         \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " #cond     \
                << "\n";                                                       \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

void loadFlatFloor(World &world, int minX = -16, int maxX = 16, int y = 63,
                   int minZ = -16, int maxZ = 16) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz)
      world.loadChunk(cx, cz);
  }
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z)
      world.setBlock(Pos{x, y, z}, Blocks::STONE.defaultState(), 18);
  }
}

std::shared_ptr<ServerPlayer> makePlayer(World &world, Vec3 pos,
                                         bool creative = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, "Tester");
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  player->tick(world);
  player->attackStrengthTicker = 100;
  return player;
}

class TestLeashKnot final : public Entity {
public:
  explicit TestLeashKnot(Pos pos) : Entity("minecraft:leash_knot") {
    setPos(static_cast<double>(pos.x) + 0.5,
           static_cast<double>(pos.y) + 0.375,
           static_cast<double>(pos.z) + 0.5);
    oldPosition = position;
    refreshDimensions();
  }
  void tick(World &) override {}
};

void testMissingAttributes() {
  struct ExpectedAttr {
    AttributeId id;
    std::string_view name;
    double defVal;
    double minVal;
    double maxVal;
    bool syncable;
  };
  static constexpr ExpectedAttr kExpected[] = {
      {AttributeId::BlockBreakSpeed, "minecraft:block_break_speed", 1.0, 0.0,
       1024.0, true},
      {AttributeId::CameraDistance, "minecraft:camera_distance", 4.0, 0.0, 32.0,
       true},
      {AttributeId::EntityInteractionRange,
       "minecraft:entity_interaction_range", 3.0, 0.0, 64.0, true},
      {AttributeId::MiningEfficiency, "minecraft:mining_efficiency", 0.0, 0.0,
       1024.0, true},
      {AttributeId::SpawnReinforcements, "minecraft:spawn_reinforcements", 0.0,
       0.0, 1.0, false},
      {AttributeId::SubmergedMiningSpeed, "minecraft:submerged_mining_speed",
       0.2, 0.0, 20.0, true},
      {AttributeId::SweepingDamageRatio, "minecraft:sweeping_damage_ratio", 0.0,
       0.0, 1.0, true},
      {AttributeId::TemptRange, "minecraft:tempt_range", 10.0, 0.0, 2048.0,
       false},
      {AttributeId::WaypointReceiveRange, "minecraft:waypoint_receive_range",
       0.0, 0.0, 60000000.0, false},
  };

  for (const auto &e : kExpected) {
    const auto &def = attributeDef(e.id);
    B5_CHECK(def.name == e.name);
    B5_CHECK(std::abs(def.defaultValue - e.defVal) < 1e-9);
    B5_CHECK(std::abs(def.minValue - e.minVal) < 1e-9);
    B5_CHECK(std::abs(def.maxValue - e.maxVal) < 1e-9);
    B5_CHECK(def.syncable == e.syncable);
    B5_CHECK(attributeIdFromName(e.name) == e.id);
    B5_CHECK(attributeIdFromName(e.name.substr(10)) == e.id);
  }

  World world;
  loadFlatFloor(world);
  auto living = std::make_shared<LivingEntity>("minecraft:pig");
  B5_CHECK(living->attributes().hasAttribute(AttributeId::CameraDistance));
  B5_CHECK(
      living->attributes().hasAttribute(AttributeId::EntityInteractionRange));
  B5_CHECK(std::abs(living->attributeValue(AttributeId::CameraDistance) - 4.0) <
           1e-9);
  B5_CHECK(std::abs(living->attributeValue(AttributeId::EntityInteractionRange) -
                    3.0) < 1e-9);

  auto survival = makePlayer(world, {0.5, 64.0, 0.5}, false);
  B5_CHECK(survival->attributes().hasAttribute(AttributeId::BlockBreakSpeed));
  B5_CHECK(
      survival->attributes().hasAttribute(AttributeId::SubmergedMiningSpeed));
  B5_CHECK(survival->attributes().hasAttribute(AttributeId::MiningEfficiency));
  B5_CHECK(
      survival->attributes().hasAttribute(AttributeId::SweepingDamageRatio));
  B5_CHECK(
      survival->attributes().hasAttribute(AttributeId::WaypointReceiveRange));
  B5_CHECK(std::abs(survival->entityInteractionRange() - 3.0) < 1e-9);
  B5_CHECK(std::abs(survival->blockInteractionRange() - 4.5) < 1e-9);
  B5_CHECK(std::abs(survival->attributeValue(AttributeId::WaypointReceiveRange) -
                    60000000.0) < 1e-3);

  auto creativePlayer = makePlayer(world, {2.5, 64.0, 0.5}, true);
  B5_CHECK(std::abs(creativePlayer->entityInteractionRange() - 5.0) < 1e-9);
  B5_CHECK(std::abs(creativePlayer->blockInteractionRange() - 5.0) < 1e-9);

  // MiningEfficiency + SweepingDamageRatio via enchantments + SubmergedMiningSpeed
  ItemStack pick =
      withItemEnchantment(itemStack(Items::DIAMOND_PICKAXE, 1),
                          "minecraft:efficiency", 3);
  survival->setItemSlot(EquipmentSlot::MainHand, pick);
  B5_CHECK(std::abs(survival->attributeValue(AttributeId::MiningEfficiency) -
                    10.0) < 1e-9); // 3^2 + 1
  const float baseSpeed =
      survival->getDestroySpeed(Blocks::STONE.defaultState());
  B5_CHECK(baseSpeed > 15.0f); // 8.0 + 10.0 = 18.0
  survival->attributes().setBaseValue(AttributeId::BlockBreakSpeed, 2.0);
  B5_CHECK(std::abs(survival->getDestroySpeed(Blocks::STONE.defaultState()) -
                    baseSpeed * 2.0f) < 1e-4f);

  ItemStack sword =
      withItemEnchantment(itemStack(Items::DIAMOND_SWORD, 1),
                          "minecraft:sweeping_edge", 3);
  survival->setItemSlot(EquipmentSlot::MainHand, sword);
  B5_CHECK(std::abs(survival->sweepingDamageRatio() - 0.75f) < 1e-5f);
  std::cout << "[batch5] attributes ok\n";
}

void testMaceSmashAndWindBurst() {
  // 1. Piecewise smash bonus + density + breach + AoE knockback + sound + LevelEvent 2013
  {
    World world;
    loadFlatFloor(world);
    std::vector<int> levelEvents;
    std::vector<std::string> sounds;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      levelEvents.push_back(ev.type);
    };
    world.observers().soundObserver = [&](const SoundBroadcast &sb) {
      sounds.push_back(sb.soundId);
    };

    auto player = makePlayer(world, {0.5, 64.5, 0.5}, false);
    player->onGround = false;
    player->setSprinting(true); // suppress critical multiplier to verify exact smash sum
    player->fallDistance = 2.0; // <= 3: 4 * 2 = 8 bonus
    player->deltaMovement = {0.0, -0.5, 0.0};
    ItemStack mace = itemStack(Items::MACE, 1);
    mace = withItemEnchantment(mace, "minecraft:density", 2);
    player->setItemSlot(EquipmentSlot::MainHand, mace);

    auto target = std::make_shared<LivingEntity>("minecraft:zombie");
    target->attributes().ensure(AttributeId::MaxHealth).setBaseValue(200.0);
    target->setHealth(200.0f);
    target->setPos({0.5, 64.0, 2.0});
    target->onGround = true;
    world.addEntity(target);

    auto bystander = std::make_shared<LivingEntity>("minecraft:cow");
    bystander->setPos({2.0, 64.0, 2.0});
    bystander->onGround = true;
    world.addEntity(bystander);

    auto farMob = std::make_shared<LivingEntity>("minecraft:cow");
    farMob->setPos({10.0, 64.0, 2.0});
    farMob->onGround = true;
    world.addEntity(farMob);

    B5_CHECK(player->attack(world, *target));
    // Raw mace damage = 1 + 5 = 6; smash bonus = 4*2 = 8; density 2 * 0.5 * 2 = 2 => 16
    B5_CHECK(std::abs((200.0f - target->health()) - 16.0f) < 1e-4f);
    B5_CHECK(player->fallDistance == 0.0);
    B5_CHECK(player->deltaMovement.y >= 0.01);
    B5_CHECK(bystander->deltaMovement.y > 0.5);
    B5_CHECK(bystander->deltaMovement.x > 0.1);
    B5_CHECK(farMob->deltaMovement.lengthSqr() < 1e-9);
    B5_CHECK(std::find(levelEvents.begin(), levelEvents.end(),
                       LevelEvents::PARTICLES_SMASH_ATTACK) != levelEvents.end());
    B5_CHECK(std::find(sounds.begin(), sounds.end(),
                       "minecraft:item.mace.smash_ground") != sounds.end());
  }

  // 2. Heavy fall (> 5 & > 8 blocks) + breach + wind_burst + main-target Fire Aspect / Thorns
  {
    World world;
    loadFlatFloor(world);
    std::vector<std::string> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &sb) {
      sounds.push_back(sb.soundId);
    };

    auto player = makePlayer(world, {0.5, 64.5, 0.5}, false);
    player->onGround = false;
    player->fallDistance = 10.0; // 22 + (10 - 8) = 24 bonus
    player->deltaMovement = {0.0, -0.8, 0.0};
    ItemStack mace = itemStack(Items::MACE, 1);
    mace = withItemEnchantment(mace, "minecraft:breach", 4);
    mace = withItemEnchantment(mace, "minecraft:wind_burst", 3);
    mace = withItemEnchantment(mace, "minecraft:fire_aspect", 1);
    player->setItemSlot(EquipmentSlot::MainHand, mace);

    auto target = std::make_shared<LivingEntity>("minecraft:zombie");
    target->attributes().ensure(AttributeId::MaxHealth).setBaseValue(200.0);
    target->attributes().ensure(AttributeId::Armor).setBaseValue(20.0);
    target->setHealth(200.0f);
    target->setPos({0.5, 64.0, 2.0});
    target->onGround = true;
    world.addEntity(target);

    B5_CHECK(player->attack(world, *target));
    // Raw 6 + 24 = 30 damage. With armor 20 (fraction reduced by 4*0.15 = 0.60),
    // target takes much more damage than unbreached.
    B5_CHECK((200.0f - target->health()) > 20.0f);
    B5_CHECK(target->isOnFire()); // Fire Aspect invoked on primary target
    B5_CHECK(player->deltaMovement.y > 0.5); // Wind Burst III upward impulse
    B5_CHECK(std::find(sounds.begin(), sounds.end(),
                       "minecraft:item.mace.smash_ground_heavy") != sounds.end());
    B5_CHECK(std::find(sounds.begin(), sounds.end(),
                       "minecraft:entity.wind_charge.wind_burst") != sounds.end());
  }

  // 3. Wind Burst scaling 1 < 2 < 3
  {
    auto measureWindBurstY = [](int lvl) {
      World world;
      loadFlatFloor(world);
      auto p = makePlayer(world, {0.5, 64.5, 0.5}, false);
      p->onGround = false;
      p->fallDistance = 3.0;
      p->deltaMovement = {0.0, -0.4, 0.0};
      p->setItemSlot(EquipmentSlot::MainHand,
                     withItemEnchantment(itemStack(Items::MACE, 1),
                                         "minecraft:wind_burst", lvl));
      auto target = std::make_shared<LivingEntity>("minecraft:zombie");
      target->setPos({0.5, 64.0, 2.0});
      target->onGround = true;
      world.addEntity(target);
      B5_CHECK(p->attack(world, *target));
      return p->deltaMovement.y;
    };
    const double y1 = measureWindBurstY(1);
    const double y2 = measureWindBurstY(2);
    const double y3 = measureWindBurstY(3);
    B5_CHECK(y1 > 0.3 && y2 > y1 && y3 > y2);
  }
  std::cout << "[batch5] mace + wind_burst ok\n";
}

void testSpearAndLunge() {
  // 1. Piercing stabAttack (extended reach, piercing line hit, wall block, lunge)
  {
    World world;
    loadFlatFloor(world);
    std::vector<std::string> sounds;
    world.observers().soundObserver = [&](const SoundBroadcast &sb) {
      sounds.push_back(sb.soundId);
    };

    auto player = makePlayer(world, {0.5, 64.0, 0.5}, false);
    player->yaw = 0.0f; // looking +Z
    player->pitch = 0.0f;
    player->foodData.foodLevel = 20;
    ItemStack spear =
        withItemEnchantment(itemStack(Items::DIAMOND_SPEAR, 1),
                            "minecraft:lunge", 2);
    player->setItemSlot(EquipmentSlot::MainHand, spear);

    // Two aligned zombies within Spear reach (min 2.0, max 4.5), one beyond max reach
    auto z1 = std::make_shared<LivingEntity>("minecraft:zombie");
    z1->setPos({0.5, 64.0, 3.0});
    world.addEntity(z1);

    auto z2 = std::make_shared<LivingEntity>("minecraft:zombie");
    z2->setPos({0.5, 64.0, 4.2});
    world.addEntity(z2);

    auto zTooFar = std::make_shared<LivingEntity>("minecraft:zombie");
    zTooFar->setPos({0.5, 64.0, 8.0});
    world.addEntity(zTooFar);

    B5_CHECK(player->performPiercingAttack(world, EquipmentSlot::MainHand));
    B5_CHECK(z1->health() < 20.0f);
    B5_CHECK(z2->health() < 20.0f);
    B5_CHECK(zTooFar->health() == 20.0f);
    // Lunge II forward horizontal dash along +Z: 0.458 * 2 = 0.916
    B5_CHECK(player->deltaMovement.z > 0.8);
    B5_CHECK(std::abs(player->deltaMovement.y) < 1e-6);
    B5_CHECK(player->foodData.exhaustionLevel >= 8.0f);
    B5_CHECK(std::find(sounds.begin(), sounds.end(),
                       "minecraft:item.spear.lunge_2") != sounds.end());
  }

  // 2. Lunge blocked when foodLevel < 7
  {
    World world;
    loadFlatFloor(world);
    auto player = makePlayer(world, {0.5, 64.0, 0.5}, false);
    player->yaw = 0.0f;
    player->pitch = 0.0f;
    player->foodData.foodLevel = 6;
    player->setItemSlot(EquipmentSlot::MainHand,
                        withItemEnchantment(itemStack(Items::IRON_SPEAR, 1),
                                            "minecraft:lunge", 3));
    B5_CHECK(player->performPiercingAttack(world, EquipmentSlot::MainHand));
    B5_CHECK(player->deltaMovement.lengthSqr() < 1e-9);
  }

  // 3. Kinetic charge (right-click hold + velocity-scaled jab + dismount)
  {
    World world;
    loadFlatFloor(world);
    auto player = makePlayer(world, {0.5, 64.0, 0.5}, false);
    player->yaw = 0.0f;
    player->pitch = 0.0f;
    player->deltaMovement = {0.0, 0.0, 0.8}; // 16.0 blocks/s (> 9.0 dismount & 4.6 dmg threshold)
    ItemStack nethSpear = itemStack(Items::NETHERITE_SPEAR, 1);
    player->setItemSlot(EquipmentSlot::MainHand, nethSpear);

    auto mount = std::make_shared<LivingEntity>("minecraft:horse");
    mount->setPos({0.5, 64.0, 3.5});
    world.addEntity(mount);

    auto rider = std::make_shared<LivingEntity>("minecraft:zombie");
    rider->attributes().ensure(AttributeId::MaxHealth).setBaseValue(100.0);
    rider->setHealth(100.0f);
    rider->setPos({0.5, 65.0, 3.5});
    world.addEntity(rider);
    B5_CHECK(rider->startRiding(*mount, true, false));
    B5_CHECK(rider->isPassenger());

    ItemUseParams up;
    up.player = player.get();
    up.eyePos = player->eyePosition();
    up.yaw = player->yaw;
    up.pitch = player->pitch;
    B5_CHECK(useItemInAir(world, nethSpear, up).outcome ==
             InteractionOutcome::Consume);
    B5_CHECK(player->isUsingItem());

    // Netherite spear delay = 8 ticks; keep player near target and tick 12 times
    for (int t = 0; t < 12; ++t) {
      player->setPos({0.5, 64.0, 0.5});
      player->deltaMovement = {0.0, 0.0, 0.8};
      world.tick();
    }
    B5_CHECK(!rider->isPassenger()); // Dismounted by kinetic jab!
    B5_CHECK(rider->health() < 100.0f);
    // Base (1 + 4 = 5) + floor(16.0 * 1.2 = 19.2) = 24 damage
    B5_CHECK(std::abs((100.0f - rider->health()) - 24.0f) < 1e-4f);
  }
  std::cout << "[batch5] spear + kinetic + lunge ok\n";
}

void testLeashPhysicsAndKnot() {
  // 1. Lead attach, observer hook, elastic pull (> 6.0), snap & drop (> 12.0), fence knot
  World world;
  loadFlatFloor(world, -32, 32, 63, -32, 32);
  world.setBlock(Pos{0, 64, 0}, Blocks::OAK_FENCE.defaultState(), 18);

  auto player = makePlayer(world, {2.5, 64.0, 0.5}, false);
  auto cow = std::make_shared<Cow>();
  cow->setPos({3.5, 64.0, 0.5});
  cow->onGround = true;
  world.addEntity(cow);

  std::vector<Entity *> hookHolders;
  cow->onLeashChanged = [&](Entity &, Entity *holder) {
    hookHolders.push_back(holder);
  };

  ItemStack lead = itemStack(Items::LEAD, 2);
  auto res = interactItemOnLivingEntity(world, lead, *player, *cow, false);
  B5_CHECK(res.outcome == InteractionOutcome::Success);
  B5_CHECK(lead.count == 1);
  B5_CHECK(cow->getLeashHolder().get() == player.get());
  B5_CHECK(cow->isLeashed());
  B5_CHECK(hookHolders.size() == 1 && hookHolders[0] == player.get());

  // Elastic spring pull at dist = 8.0 (> 6.0)
  player->setPos({11.5, 64.0, 0.5});
  cow->setPos({3.5, 64.0, 0.5});
  cow->deltaMovement = {};
  cow->tickLeash(world);
  B5_CHECK(cow->deltaMovement.x > 0.1);
  B5_CHECK(cow->getLeashHolder().get() == player.get());

  // Fence knot transfer
  player->setPos({2.5, 64.0, 0.5});
  cow->setPos({2.5, 64.0, 2.0});
  Entity *expectedKnot = nullptr;
  std::shared_ptr<TestLeashKnot> fallbackKnot;
  if (!canCreateEntityById("minecraft:leash_knot")) {
    fallbackKnot = std::make_shared<TestLeashKnot>(Pos{0, 64, 0});
    world.addEntity(fallbackKnot);
    expectedKnot = fallbackKnot.get();
  }
  ItemUseOnParams fenceUse;
  fenceUse.clickedPos = Pos{0, 64, 0};
  fenceUse.clickedFace = Direction::Up;
  fenceUse.player = player.get();
  fenceUse.creative = false;
  ItemStack emptyOrLead = itemStack(Items::LEAD, 1);
  auto fenceRes = useItemOnBlock(world, emptyOrLead, fenceUse);
  B5_CHECK(fenceRes.outcome == InteractionOutcome::Success);
  B5_CHECK(cow->getLeashHolder() != nullptr);
  B5_CHECK(cow->getLeashHolder()->typeName() == "minecraft:leash_knot");
  if (expectedKnot)
    B5_CHECK(cow->getLeashHolder().get() == expectedKnot);

  // NBT round-trip for knot pos leash ([x, y, z]) and UUID leash
  {
    nbt::Tag nbtKnot = nbt::Tag::makeCompound();
    cow->addAdditionalSaveData(nbtKnot);
    const nbt::Tag *lTag = nbtKnot.get("leash");
    B5_CHECK(lTag != nullptr && lTag->isIntArray() &&
             lTag->asInts().size() == 3);
    B5_CHECK(lTag->asInts()[0] == 0 && lTag->asInts()[1] == 64 &&
             lTag->asInts()[2] == 0);

    auto restored = std::make_shared<Cow>();
    restored->readAdditionalSaveData(nbtKnot);
    B5_CHECK(restored->getLeashData().has_value());
    B5_CHECK((restored->getLeashData()->delayedLeashBlockPos == Pos{0, 64, 0}));
  }

  // Re-attach to player and snap when dist > 12.0 (e.g. 15.0), dropping minecraft:lead
  cow->setLeashedTo(*player, true);
  player->setPos({18.5, 64.0, 0.5});
  cow->setPos({3.5, 64.0, 0.5});
  const std::size_t beforeEntities = world.entities.size();
  cow->tickLeash(world);
  B5_CHECK(!cow->getLeashHolder());
  B5_CHECK(!cow->isLeashed());
  B5_CHECK(!hookHolders.empty() && hookHolders.back() == nullptr);
  bool foundDroppedLead = false;
  for (std::size_t i = beforeEntities; i < world.entities.size(); ++i) {
    if (auto *ie = dynamic_cast<ItemEntity *>(world.entities[i].get())) {
      if (ie->item.is(Items::LEAD))
        foundDroppedLead = true;
    }
  }
  B5_CHECK(foundDroppedLead);
  std::cout << "[batch5] leash physics + knot + NBT ok\n";
}

void testP1ItemsAndSwimmingPose() {
  // 1. EnderEye on frame + in air
  {
    World world;
    loadFlatFloor(world);
    world.setBlock(Pos{2, 64, 2}, Blocks::END_PORTAL_FRAME.defaultState(), 18);
    auto player = makePlayer(world, {0.5, 64.0, 0.5}, false);

    ItemStack eye = itemStack(Items::ENDER_EYE, 2);
    ItemUseOnParams uo;
    uo.clickedPos = Pos{2, 64, 2};
    uo.clickedFace = Direction::Up;
    uo.player = player.get();
    uo.creative = false;
    B5_CHECK(useItemOnBlock(world, eye, uo).outcome ==
             InteractionOutcome::Success);
    B5_CHECK(world.getBlock(Pos{2, 64, 2}).getView("eye") == "true");
    B5_CHECK(eye.count == 1);

    ItemUseParams up;
    up.player = player.get();
    up.eyePos = player->eyePosition();
    up.yaw = 0.0f;
    up.pitch = 0.0f;
    auto airRes = useItemInAir(world, eye, up);
    if (canCreateEntityById("minecraft:eye_of_ender")) {
      B5_CHECK(airRes.outcome == InteractionOutcome::Success);
      B5_CHECK(eye.empty());
    } else {
      B5_CHECK(airRes.outcome == InteractionOutcome::Consume);
    }
  }

  // 2. DebugStick cycle & select + creative/op permission guard
  {
    World world;
    loadFlatFloor(world);
    const BlockState initialStair =
        Blocks::OAK_STAIRS.defaultState().with("facing", "north");
    world.setBlock(Pos{1, 64, 1}, initialStair, 18);

    auto player = makePlayer(world, {0.5, 64.0, 0.5}, true);
    player->permissionLevel = 2;
    ItemStack stick = itemStack(Items::DEBUG_STICK, 1);

    // Select property to cycle through oak_stairs properties
    B5_CHECK(debugStickSelectProperty(world, *player, stick, Pos{1, 64, 1},
                                      world.getBlock(Pos{1, 64, 1}), false));
    ItemUseOnParams uo;
    uo.clickedPos = Pos{1, 64, 1};
    uo.clickedFace = Direction::Up;
    uo.player = player.get();
    uo.creative = true;
    B5_CHECK(useItemOnBlock(world, stick, uo).outcome ==
             InteractionOutcome::Success);
    B5_CHECK(world.getBlock(Pos{1, 64, 1}) != initialStair);

    // Non-op or survival rejected
    player->permissionLevel = 0;
    B5_CHECK(useItemOnBlock(world, stick, uo).outcome ==
             InteractionOutcome::Fail);
    player->permissionLevel = 2;
    player->creative = false;
    uo.creative = false;
    B5_CHECK(useItemOnBlock(world, stick, uo).outcome ==
             InteractionOutcome::Fail);
  }

  // 3. SuspiciousStew effects + OminousBottle 32-tick drink
  {
    World world;
    loadFlatFloor(world);
    auto player = makePlayer(world, {0.5, 64.0, 0.5}, false);

    ItemComponentData stewComp;
    std::vector<nbt::Tag> effectsList;
    nbt::Tag eff1 = nbt::Tag::makeCompound();
    eff1.put("id", nbt::Tag::makeString("minecraft:night_vision"));
    eff1.put("duration", nbt::Tag::makeInt(200));
    effectsList.push_back(std::move(eff1));
    stewComp.setExtra("minecraft:suspicious_stew_effects",
        nbt::Tag::makeList(10, std::move(effectsList)));
    ItemStack stew =
        withItemComponents(itemStack(Items::SUSPICIOUS_STEW, 1), stewComp);

    ItemUseParams up;
    up.player = player.get();
    up.creative = false;
    up.mainHand = true;
    B5_CHECK(useItemInAir(world, stew, up).outcome ==
             InteractionOutcome::Consume);
    B5_CHECK(player->hasEffect(MobEffectId::NightVision));
    B5_CHECK(player->getEffect(MobEffectId::NightVision)->duration == 200);
    B5_CHECK(stew.is(Items::BOWL));

    // OminousBottle: 32-tick drink duration before applying BadOmen, preserves other effects
    ItemComponentData bottleComp;
    bottleComp.setExtra("minecraft:ominous_bottle_amplifier",
        nbt::Tag::makeInt(3));
    ItemStack bottle =
        withItemComponents(itemStack(Items::OMINOUS_BOTTLE, 1), bottleComp);
    player->setItemSlot(EquipmentSlot::MainHand, bottle);
    B5_CHECK(useItemInAir(world, bottle, up).outcome ==
             InteractionOutcome::Consume);
    B5_CHECK(player->isUsingItem());
    B5_CHECK(player->useItemRemainingTicks() == 32);
    B5_CHECK(!player->hasEffect(MobEffectId::BadOmen));

    for (int t = 0; t < 31; ++t)
      world.tick();
    B5_CHECK(player->isUsingItem());
    B5_CHECK(!player->hasEffect(MobEffectId::BadOmen));

    world.tick(); // 32nd tick completes drink
    B5_CHECK(!player->isUsingItem());
    B5_CHECK(player->hasEffect(MobEffectId::BadOmen));
    B5_CHECK(player->getEffect(MobEffectId::BadOmen)->amplifier == 3);
    B5_CHECK(player->getEffect(MobEffectId::BadOmen)->duration == 120000);
    B5_CHECK(player->hasEffect(MobEffectId::NightVision)); // Not milk!
    B5_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).empty());
  }

  // 4. Pose::Swimming (underwater sprint + 1-block ceiling crawl)
  {
    World world;
    loadFlatFloor(world);
    // Water pool at x=0..4, y=64..65, z=0..4
    for (int x = 0; x <= 4; ++x) {
      for (int z = 0; z <= 4; ++z) {
        world.setBlock(Pos{x, 64, z}, Blocks::WATER.defaultState(), 18);
        world.setBlock(Pos{x, 65, z}, Blocks::WATER.defaultState(), 18);
      }
    }
    auto player = makePlayer(world, {2.5, 64.0, 2.5}, false);
    player->setSprinting(true);
    world.tick();
    world.tick(); // second tick so wasEyeInWater && isInWater() triggers swimming
    B5_CHECK(player->isSwimming());
    B5_CHECK(player->pose() == Pose::Swimming);
    B5_CHECK(std::abs(player->dimensions().height - 0.6f) < 1e-4f);

    // A swimmer can overlap the pool boundary with dry feet. Entry still
    // requires water at blockPosition, even with submerged eyes last tick.
    player->setPos({5.05, 64.0, 2.5});
    player->baseTick(world);
    B5_CHECK(player->isSwimming());
    player->setSwimming(false);
    player->wasEyeInWater = true;
    B5_CHECK(player->isUnderWater());
    player->updateSwimming(world);
    B5_CHECK(!player->isSwimming());
    player->setPos({2.5, 64.0, 2.5});
    player->baseTick(world);
    player->baseTick(world);
    B5_CHECK(player->isSwimming());
    player->flying = true;
    player->baseTick(world);
    B5_CHECK(!player->isSwimming());
    player->baseTick(world);
    B5_CHECK(!player->isSwimming());

    // 1-block ceiling crawl on dry land (ceiling at y=65 above floor y=63, 1-block gap at y=64)
    auto crawler = makePlayer(world, {10.5, 64.0, 10.5}, false);
    B5_CHECK(crawler->pose() == Pose::Standing);
    world.setBlock(Pos{10, 65, 10}, Blocks::STONE.defaultState(), 18);
    crawler->applyClientMovement(world, {10.5, 64.0, 10.5}, 0.0f, 0.0f, true);
    B5_CHECK(crawler->pose() == Pose::Swimming);
    B5_CHECK(std::abs(crawler->dimensions().height - 0.6f) < 1e-4f);

    // Move out from under ceiling -> returns to Standing
    crawler->applyClientMovement(world, {12.5, 64.0, 10.5}, 0.0f, 0.0f, true);
    B5_CHECK(crawler->pose() == Pose::Standing);
  }
  std::cout << "[batch5] P1 items + Pose::Swimming ok\n";
}

} // namespace

int main() {
  testMissingAttributes();
  testMaceSmashAndWindBurst();
  testSpearAndLunge();
  testLeashPhysicsAndKnot();
  testP1ItemsAndSwimmingPose();
  std::cout << "ALL batch5_weapons_leash tests passed!\n";
  return 0;
}
