#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::command;

void require(bool cond, std::string_view msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

bool hasMsgKey(const Source &src, std::string_view key) {
  for (const auto &m : src.messages) {
    if (m.key == key)
      return true;
  }
  return false;
}

bool hasLevelEvent(const std::vector<LevelEventBroadcast> &events, int eventId,
                   std::optional<Pos> pos = std::nullopt,
                   std::optional<int> data = std::nullopt) {
  for (const auto &e : events) {
    if (e.type != eventId)
      continue;
    if (pos.has_value() && !(e.pos == *pos))
      continue;
    if (data.has_value() && e.data != *data)
      continue;
    return true;
  }
  return false;
}

ContainerBlockEntity *containerAt(World &world, Pos pos) {
  return blockEntityCast<ContainerBlockEntity>(world.getBlockEntity(pos).get());
}

int stackDamage(const ItemStack &s) noexcept {
  return s.components ? s.components->damage : 0;
}

Source makeAdminSource(int perm, std::string name, World *world, Vec3 pos) {
  Source s;
  s.permissionLevel = perm;
  s.name = std::move(name);
  s.world = world;
  s.position = pos;
  return s;
}

void triggerDispenserAt(World &world, Pos dispPos, Direction facing,
                        ItemStack stack,
                        std::vector<LevelEventBroadcast> *outEvents = nullptr) {
  std::vector<LevelEventBroadcast> localEvents;
  if (outEvents) {
    outEvents->clear();
    world.observers().levelEventObserver =
        [outEvents](const LevelEventBroadcast &ev) { outEvents->push_back(ev); };
  }
  world.setBlock(
      dispPos, Blocks::DISPENSER.defaultState().with("facing", directionName(facing)),
      3);
  auto disp = dispenserEntityAt(world, dispPos);
  require(disp != nullptr, "DispenserBlockEntity created");
  for (int i = 0; i < disp->containerSize(); ++i)
    disp->setItem(i, ItemStack{});
  if (!stack.empty())
    disp->setItem(0, std::move(stack));
  Random rng(12345ULL);
  dispenserTick(world, dispPos, world.getBlock(dispPos), rng);
  world.observers().levelEventObserver = {};
}

template <typename T> int countEntitiesOfType(const World &world) {
  int n = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && dynamic_cast<const T *>(e.get()) != nullptr)
      ++n;
  }
  return n;
}

// ---------------------------------------------------------------------------
// 1. Dispenser Behaviors & LevelEvents
// ---------------------------------------------------------------------------

void testDispenserBehaviors() {
  std::cout << "Running testDispenserBehaviors...\n";
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(-1, 0);
  world.loadChunk(0, -1);
  world.setDifficulty(Difficulty::Normal);

  std::vector<LevelEventBroadcast> events;

  // All 17 shulker boxes have custom dispense behaviors
  for (const Item *item : allItems()) {
    if (!item)
      continue;
    if (const Block *pb = item->primaryBlock(); pb && pb->isShulkerBox()) {
      require(hasCustomDispenseBehavior(item),
              std::string("Shulker box has custom dispense behavior: ") +
                  item->name());
    }
  }

  // Shulker box placement (air below -> facing East; solid below -> facing Up)
  {
    const Pos dispPos{2, 66, 2};
    const Pos targetPos{3, 66, 2};
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);
    world.setBlock(targetPos.relative(Direction::Down), Blocks::AIR.defaultState(),
                   3);

    ItemComponentData comp;
    comp.customName = "PackedBox";
    comp.containerItems.resize(27);
    comp.containerItems[0] = itemStack(Items::DIAMOND, 3);
    comp.extraComponents["minecraft:lock"] = nbt::Tag::makeString("SecretKey");
    ItemStack shulkerItem =
        withItemComponents(itemStack(Items::RED_SHULKER_BOX, 1), std::move(comp));

    triggerDispenserAt(world, dispPos, Direction::East, shulkerItem, &events);
    const BlockState placed = world.getBlock(targetPos);
    require(placed.is(Blocks::RED_SHULKER_BOX), "Shulker box placed");
    require(placed.getView("facing", "") == "east",
            "Shulker box faces dispenser direction when air below");
    auto *be = containerAt(world, targetPos);
    require(be != nullptr, "ShulkerBoxBlockEntity created");
    require(be->getItem(0).is(Items::DIAMOND) && be->getItem(0).count == 3,
            "Shulker box items copied from components");
    require(be->extraNbt && be->extraNbt->get("CustomName") &&
                be->extraNbt->get("CustomName")->asString() == "PackedBox",
            "Shulker box CustomName copied");
    require(be->isLocked() && be->lockKey->asString() == "SecretKey",
            "Shulker box lock copied");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_DISPENSE, dispPos,
                          0),
            "Shulker box emits 1000");
    require(hasLevelEvent(events, LevelEvents::PARTICLES_SHOOT_SMOKE, dispPos,
                          static_cast<int>(Direction::East)),
            "Shulker box emits 2000");

    // Blocked placement emits fail 1001 and keeps item
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::BLUE_SHULKER_BOX, 1), &events);
    require(world.getBlock(targetPos).is(Blocks::RED_SHULKER_BOX),
            "Blocked shulker does not overwrite");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dispPos, 0),
            "Blocked shulker emits 1001");
    require(dispenserEntityAt(world, dispPos)
                ->getItem(0)
                .is(Items::BLUE_SHULKER_BOX),
            "Blocked shulker remains in dispenser");

    // Solid below -> faces up
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);
    world.setBlock(targetPos.relative(Direction::Down), Blocks::STONE.defaultState(),
                   3);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::BLUE_SHULKER_BOX, 1), &events);
    require(world.getBlock(targetPos).is(Blocks::BLUE_SHULKER_BOX) &&
                world.getBlock(targetPos).getView("facing", "") == "up",
            "Shulker box faces up when solid below");
  }

  // Lingering potion & Firework rocket
  {
    const Pos dispPos{5, 66, 5};
    world.setBlock(dispPos.relative(Direction::North), Blocks::AIR.defaultState(),
                   3);
    ItemComponentData pcomp;
    pcomp.potionId = "minecraft:healing";
    triggerDispenserAt(
        world, dispPos, Direction::North,
        withItemComponents(itemStack(Items::LINGERING_POTION, 1), std::move(pcomp)),
        &events);
    require(countEntitiesOfType<ThrownLingeringPotion>(world) >= 1,
            "Dispensing lingering_potion spawns ThrownLingeringPotion");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_PROJECTILE_LAUNCH,
                          dispPos, 0),
            "Lingering potion emits 1002");
    require(hasLevelEvent(events, LevelEvents::PARTICLES_SHOOT_SMOKE, dispPos,
                          static_cast<int>(Direction::North)),
            "Lingering potion emits 2000");

    triggerDispenserAt(world, dispPos, Direction::South,
                       itemStack(Items::FIREWORK_ROCKET, 1), &events);
    require(countEntitiesOfType<FireworkRocketEntity>(world) >= 1,
            "Dispensing firework_rocket spawns FireworkRocketEntity");
    require(hasLevelEvent(events, LevelEvents::SOUND_FIREWORK_SHOOT, dispPos, 0),
            "Firework rocket emits 1004");
    require(hasLevelEvent(events, LevelEvents::PARTICLES_SHOOT_SMOKE, dispPos,
                          static_cast<int>(Direction::South)),
            "Firework rocket emits 2000");
  }

  // Honeycomb waxing copper & sign
  {
    const Pos dispPos{8, 66, 2};
    const Pos targetPos{9, 66, 2};
    world.setBlock(targetPos, Blocks::COPPER_BLOCK.defaultState(), 3);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::HONEYCOMB, 2), &events);
    require(world.getBlock(targetPos).is(Blocks::WAXED_COPPER_BLOCK),
            "Honeycomb waxes copper block");
    require(dispenserEntityAt(world, dispPos)->getItem(0).count == 1,
            "Honeycomb decrements by 1");
    require(hasLevelEvent(events, LevelEvents::PARTICLES_AND_SOUND_WAX_ON,
                          targetPos, 0),
            "Honeycomb emits 3003 wax-on event");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_DISPENSE, dispPos,
                          0),
            "Honeycomb emits 1000");

    // Vanilla 26.1 HoneycombItem does NOT register a sign-waxing dispenser
    // behavior (only blocks in HONEYCOMB_WAXABLES via Waxable / copper blocks):
    // dispensing honeycomb at a sign falls back to default item ejection.
    world.setBlock(targetPos.relative(Direction::Down), Blocks::STONE.defaultState(),
                   3);
    world.setBlock(targetPos, Blocks::OAK_SIGN.defaultState(), 3);
    auto sign = signEntityAt(world, targetPos);
    require(sign && !sign->isWaxed, "Sign starts unwaxed");
    const int beforeSignItems = countEntitiesOfType<ItemEntity>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::HONEYCOMB, 1), &events);
    sign = signEntityAt(world, targetPos);
    require(sign && !sign->isWaxed, "Honeycomb dispenser does not wax sign");
    require(countEntitiesOfType<ItemEntity>(world) > beforeSignItems,
            "Honeycomb falls back to default item dispense on sign");
    require(dispenserEntityAt(world, dispPos)->getItem(0).empty(),
            "Honeycomb ejected from dispenser on sign");
  }

  // Brush brushing adult Armadillo for armadillo_scute
  {
    const Pos dispPos{2, 66, 8};
    const Pos targetPos{3, 66, 8};
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);
    auto armadillo = std::make_shared<Armadillo>();
    armadillo->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                       targetPos.z + 0.5});
    world.addEntity(armadillo);

    const int beforeItems = countEntitiesOfType<ItemEntity>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::BRUSH, 1), &events);
    require(countEntitiesOfType<ItemEntity>(world) > beforeItems,
            "Brushing armadillo drops armadillo_scute");
    const ItemStack brushAfter = dispenserEntityAt(world, dispPos)->getItem(0);
    require(brushAfter.is(Items::BRUSH) && stackDamage(brushAfter) == 16,
            "Brush takes 16 durability damage");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_DISPENSE, dispPos,
                          0),
            "Brush emits 1000");

    // No armadillo -> fail 1001
    armadillo->discard();
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::BRUSH, 1), &events);
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dispPos, 0),
            "Brush without armadillo emits 1001");
  }

  // Glowstone charging Respawn Anchor
  {
    const Pos dispPos{6, 66, 8};
    const Pos targetPos{7, 66, 8};
    world.setBlock(targetPos,
                   Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "0"),
                   3);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::GLOWSTONE, 2), &events);
    require(propertyValue(world.getBlock(targetPos), PropertyKind::Charges, 0) == 1,
            "Glowstone charges respawn anchor 0 -> 1");
    require(dispenserEntityAt(world, dispPos)->getItem(0).count == 1,
            "Glowstone consumed");

    world.setBlock(targetPos,
                   Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "4"),
                   3);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::GLOWSTONE, 1), &events);
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dispPos, 0),
            "Full respawn anchor fails glowstone dispense with 1001");
    require(dispenserEntityAt(world, dispPos)->getItem(0).count == 1,
            "Glowstone not consumed when anchor full");
  }

  // Water bottle -> Mud conversion
  {
    const Pos dispPos{10, 66, 8};
    const Pos targetPos{11, 66, 8};
    world.setBlock(targetPos, Blocks::COARSE_DIRT.defaultState(), 3);
    ItemComponentData wcomp;
    wcomp.potionId = "minecraft:water";
    triggerDispenserAt(
        world, dispPos, Direction::East,
        withItemComponents(itemStack(Items::POTION, 1), std::move(wcomp)),
        &events);
    require(world.getBlock(targetPos).is(Blocks::MUD),
            "Water bottle converts coarse_dirt to mud");
    require(dispenserEntityAt(world, dispPos)->getItem(0).is(Items::GLASS_BOTTLE),
            "Water bottle leaves glass_bottle in dispenser");
  }

  // Beehive shears + glass bottle
  {
    const Pos dispPos{12, 66, 8};
    const Pos targetPos{13, 66, 8};
    world.setBlock(targetPos,
                   Blocks::BEEHIVE.defaultState().with(PropertyKind::HoneyLevel,
                                                       std::uint8_t{5}),
                   3);
    const int beforeItems = countEntitiesOfType<ItemEntity>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::SHEARS, 1), &events);
    require(propertyValue(world.getBlock(targetPos), PropertyKind::HoneyLevel,
                          -1) == 0,
            "Shears resets beehive honey_level to 0");
    require(countEntitiesOfType<ItemEntity>(world) > beforeItems,
            "Shears spawns honeycomb drops from beehive");
    require(stackDamage(dispenserEntityAt(world, dispPos)->getItem(0)) == 1,
            "Shears takes 1 durability damage on beehive");

    world.setBlock(targetPos,
                   Blocks::BEE_NEST.defaultState().with(PropertyKind::HoneyLevel,
                                                        std::uint8_t{5}),
                   3);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::GLASS_BOTTLE, 1), &events);
    require(propertyValue(world.getBlock(targetPos), PropertyKind::HoneyLevel,
                          -1) == 0,
            "Glass bottle resets bee_nest honey_level to 0");
    require(dispenserEntityAt(world, dispPos)->getItem(0).is(Items::HONEY_BOTTLE),
            "Glass bottle fills honey_bottle from bee_nest");
  }

  // Shears cutting entity leash
  {
    const Pos dispPos{2, 66, 12};
    const Pos targetPos{3, 66, 12};
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);
    auto pig = std::make_shared<Pig>();
    pig->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                 targetPos.z + 0.5});
    pig->setLeashed(true);
    world.addEntity(pig);
    const int beforeItems = countEntitiesOfType<ItemEntity>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::SHEARS, 1), &events);
    require(!pig->isLeashed(), "Shears cuts pig leash");
    require(countEntitiesOfType<ItemEntity>(world) > beforeItems,
            "Shears drops lead when cutting leash");
    pig->discard();
  }

  // Chest onto tamed Mule + Saddle onto Mule + Body armor onto Wolf/HappyGhast/Nautilus
  {
    const Pos dispPos{6, 66, 12};
    const Pos targetPos{7, 66, 12};
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);

    auto mule = std::make_shared<Mule>();
    mule->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                  targetPos.z + 0.5});
    mule->setTamed(true);
    world.addEntity(mule);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::CHEST, 1), &events);
    require(mule->hasChest(), "Dispenser equips chest onto tamed Mule");
    require(dispenserEntityAt(world, dispPos)->getItem(0).empty(),
            "Chest consumed on Mule");

    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::SADDLE, 1), &events);
    require(mule->isSaddled(), "Dispenser equips saddle onto tamed Mule");
    mule->discard();

    auto wolf = std::make_shared<Wolf>();
    wolf->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                  targetPos.z + 0.5});
    wolf->setTame(true, false);
    world.addEntity(wolf);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::WOLF_ARMOR, 1), &events);
    require(wolf->getItemBySlot(EquipmentSlot::Body).is(Items::WOLF_ARMOR),
            "Dispenser equips wolf_armor onto tamed Wolf");
    wolf->discard();

    auto ghast = std::make_shared<HappyGhast>();
    ghast->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                   targetPos.z + 0.5});
    world.addEntity(ghast);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::WHITE_HARNESS, 1), &events);
    require(ghast->getItemBySlot(EquipmentSlot::Body).is(Items::WHITE_HARNESS),
            "Dispenser equips harness onto HappyGhast");
    ghast->discard();

    auto nautilus = std::make_shared<ZombieNautilus>();
    nautilus->setPos({targetPos.x + 0.5, static_cast<double>(targetPos.y),
                      targetPos.z + 0.5});
    nautilus->setTamed(true);
    world.addEntity(nautilus);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::COPPER_NAUTILUS_ARMOR, 1), &events);
    require(nautilus->getItemBySlot(EquipmentSlot::Body)
                .is(Items::COPPER_NAUTILUS_ARMOR),
            "Dispenser equips copper_nautilus_armor onto ZombieNautilus");
    nautilus->discard();
  }

  // Carved pumpkin summoning Copper Golem
  {
    const Pos dispPos{10, 66, 12};
    const Pos targetPos{11, 66, 12};
    world.setBlock(targetPos, Blocks::AIR.defaultState(), 3);
    world.setBlock(targetPos.relative(Direction::Down),
                   Blocks::COPPER_BLOCK.defaultState(), 3);
    const int before = countEntitiesOfType<CopperGolem>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::CARVED_PUMPKIN, 1), &events);
    require(countEntitiesOfType<CopperGolem>(world) == before + 1,
            "Carved pumpkin over copper_block spawns CopperGolem");
    require(world.getBlock(targetPos.relative(Direction::Down))
                .is(Blocks::COPPER_CHEST),
            "Copper block turns into copper_chest");
  }

  // Wither skeleton skull summoning Wither when T-shape complete
  {
    const Pos dispPos{2, 75, 2};
    // T-shape along Z axis centered at (3, 75, 3):
    // mid row y=74: z=2,3,4 soul_sand; bot row y=73: z=3 soul_sand, z=2,4 air
    for (int y = 73; y <= 75; ++y)
      for (int z = 1; z <= 5; ++z)
        world.setBlock({3, y, z}, Blocks::AIR.defaultState(), 3);
    world.setBlock({3, 73, 3}, Blocks::SOUL_SAND.defaultState(), 3);
    world.setBlock({3, 74, 2}, Blocks::SOUL_SAND.defaultState(), 3);
    world.setBlock({3, 74, 3}, Blocks::SOUL_SAND.defaultState(), 3);
    world.setBlock({3, 74, 4}, Blocks::SOUL_SAND.defaultState(), 3);
    world.setBlock({3, 75, 3}, Blocks::WITHER_SKELETON_SKULL.defaultState(), 3);
    world.setBlock({3, 75, 4}, Blocks::WITHER_SKELETON_SKULL.defaultState(), 3);

    const int beforeWither = countEntitiesOfType<WitherBoss>(world);
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::WITHER_SKELETON_SKULL, 1), &events);
    require(countEntitiesOfType<WitherBoss>(world) == beforeWither + 1,
            "3rd wither skull dispensed completes T-shape and summons WitherBoss");
    require(dispenserEntityAt(world, dispPos)->getItem(0).empty(),
            "Wither skull consumed");

    // Incomplete base -> fails with 1001 if no armor target
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::WITHER_SKELETON_SKULL, 1), &events);
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dispPos, 0),
            "Wither skull without base or armor target emits 1001");
  }

  // Underwater bonemeal
  {
    const Pos dispPos{6, 60, 2};
    const Pos targetPos{7, 60, 2};
    for (int dx = -2; dx <= 2; ++dx) {
      for (int dz = -2; dz <= 2; ++dz) {
        world.setBlock({targetPos.x + dx, 59, targetPos.z + dz},
                       Blocks::SAND.defaultState(), 3);
        world.setBlock({targetPos.x + dx, 60, targetPos.z + dz},
                       Blocks::WATER.defaultState(), 3);
        world.setBlock({targetPos.x + dx, 61, targetPos.z + dz},
                       Blocks::WATER.defaultState(), 3);
      }
    }
    triggerDispenserAt(world, dispPos, Direction::East,
                       itemStack(Items::BONE_MEAL, 1), &events);
    require(hasLevelEvent(events, LevelEvents::PARTICLES_AND_SOUND_PLANT_GROWTH,
                          targetPos, 15),
            "Underwater bonemeal emits 1505 plant growth");
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_DISPENSE, dispPos,
                          0),
            "Underwater bonemeal emits 1000");
    require(dispenserEntityAt(world, dispPos)->getItem(0).empty(),
            "Underwater bonemeal consumed");
  }

  // Empty dispenser & empty dropper fail 1001
  {
    const Pos dispPos{14, 66, 2};
    triggerDispenserAt(world, dispPos, Direction::East, ItemStack{}, &events);
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dispPos, 0),
            "Empty dispenser emits 1001");

    events.clear();
    world.observers().levelEventObserver =
        [&events](const LevelEventBroadcast &ev) { events.push_back(ev); };
    const Pos dropPos{14, 66, 4};
    world.setBlock(dropPos,
                   Blocks::DROPPER.defaultState().with("facing", "east"), 3);
    Random rng(77ULL);
    dropperTick(world, dropPos, world.getBlock(dropPos), rng);
    world.observers().levelEventObserver = {};
    require(hasLevelEvent(events, LevelEvents::SOUND_DISPENSER_FAIL, dropPos, 0),
            "Empty dropper emits 1001");
  }
}

// ---------------------------------------------------------------------------
// 2. LockCode Container Locks
// ---------------------------------------------------------------------------

void testLockCode(const std::filesystem::path &scratchDir) {
  std::cout << "Running testLockCode...\n";
  World world;
  world.loadChunk(0, 0);
  const Pos chestPos{1, 64, 1};
  world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
  auto *chest = containerAt(world, chestPos);
  require(chest != nullptr, "Chest entity created");

  chest->lockKey = nbt::Tag::makeString("AlphaKey");
  require(chest->isLocked(), "Chest reports locked");

  const ItemStack wrongKey = withItemCustomName(itemStack(Items::PAPER, 1), "Nope");
  const ItemStack rightKey =
      withItemCustomName(itemStack(Items::PAPER, 1), "AlphaKey");
  require(!chest->canUnlock(ItemStack{}, false), "Empty hand cannot unlock");
  require(!chest->canUnlock(wrongKey, false), "Wrong name cannot unlock");
  require(chest->canUnlock(rightKey, false), "Matching LockCode unlocks");
  require(chest->canUnlock(ItemStack{}, true), "Spectator bypasses LockCode");

  // Save/load round-trip via BlockEntity codec
  const nbt::Tag saved = saveBlockEntityWithId(*chest);
  require(saved.get("lock") && saved.get("lock")->asString() == "AlphaKey",
          "ContainerBlockEntity saves 'lock' tag");
  auto loadedBase = loadBlockEntityFromNbt(saved, chest->cachedState);
  auto *loadedChest = blockEntityCast<ContainerBlockEntity>(loadedBase.get());
  require(loadedChest && loadedChest->isLocked() &&
              loadedChest->canUnlock(rightKey, false) &&
              !loadedChest->canUnlock(wrongKey, false),
          "ContainerBlockEntity restores 'lock' tag");

  // Beacon shares exact same canUnlockContainer helper
  BeaconBlockEntity beacon;
  beacon.lockKey = nbt::Tag::makeString("AlphaKey");
  require(beacon.canUnlock(rightKey) && !beacon.canUnlock(wrongKey),
          "BeaconBlockEntity shares LockCode unlock semantics");
  (void)scratchDir;
}

// ---------------------------------------------------------------------------
// 3. GameRules (15 new + 5 exposed + legacy migration + limits)
// ---------------------------------------------------------------------------

void testGameRulesAndLimits(const std::filesystem::path &scratchDir) {
  std::cout << "Running testGameRulesAndLimits...\n";
  WorldGameRules defaults;
  require(defaults.allowEnteringNetherUsingPortals == true, "default allow_entering");
  require(defaults.elytraMovementCheck == true, "default elytra_movement_check");
  require(defaults.enderPearlsVanishOnDeath == true, "default ender_pearls");
  require(defaults.immediateRespawn == false, "default immediate_respawn");
  require(defaults.limitedCrafting == false, "default limited_crafting");
  require(defaults.locatorBar == true, "default locator_bar");
  require(defaults.logAdminCommands == true, "default log_admin_commands");
  require(defaults.maxBlockModifications == 32768, "default max_block_modifications");
  require(defaults.maxCommandForks == 65536, "default max_command_forks");
  require(defaults.playerMovementCheck == true, "default player_movement_check");
  require(defaults.projectilesCanBreakBlocks == true, "default projectiles_can_break_blocks");
  require(defaults.respawnRadius == 10, "default respawn_radius");
  require(defaults.showAdvancementMessages == true, "default show_advancement_messages");
  require(defaults.showDeathMessages == true, "default show_death_messages");
  require(defaults.spectatorsGenerateChunks == true, "default spectators_generate_chunks");
  require(defaults.commandBlockOutput == true, "default command_block_output");
  require(defaults.spawnerBlocksWork == true, "default spawner_blocks_work");
  require(defaults.commandBlocksWork == true, "default command_blocks_work");
  require(defaults.sendCommandFeedback == true, "default send_command_feedback");
  require(defaults.maxCommandChainLength == 65536, "default max_command_sequence_length");

  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.loadChunk(0, 0);
  WorldGameRules ctxRules;
  Context ctx;
  ctx.world = &world;
  ctx.gameRules = &ctxRules;
  Source admin = makeAdminSource(2, "admin", &world, {0.0, 64.0, 0.0});

  const struct {
    const char *name;
    bool newVal;
  } kBoolRules[] = {
      {"allow_entering_nether_using_portals", false},
      {"elytra_movement_check", false},
      {"ender_pearls_vanish_on_death", false},
      {"immediate_respawn", true},
      {"limited_crafting", true},
      {"locator_bar", false},
      {"log_admin_commands", false},
      {"player_movement_check", false},
      {"projectiles_can_break_blocks", false},
      {"show_advancement_messages", false},
      {"show_death_messages", false},
      {"spectators_generate_chunks", false},
      {"command_block_output", false},
      {"spawner_blocks_work", false},
      {"command_blocks_work", false},
      {"send_command_feedback", false},
  };
  for (const auto &entry : kBoolRules) {
    const std::string cmd = std::string("gamerule ") + entry.name + " " +
                            (entry.newVal ? "true" : "false");
    const int r = dispatcher.run(cmd, admin, ctx);
    require(r == (entry.newVal ? 1 : 0), std::string("set ") + entry.name);
    require(dispatcher.run(std::string("gamerule ") + entry.name, admin, ctx) ==
                (entry.newVal ? 1 : 0),
            std::string("query ") + entry.name);
  }
  require(dispatcher.run("gamerule max_block_modifications 1234", admin, ctx) ==
              1234,
          "set max_block_modifications");
  require(dispatcher.run("gamerule max_command_forks 42", admin, ctx) == 42,
          "set max_command_forks");
  require(dispatcher.run("gamerule max_command_sequence_length 99", admin, ctx) ==
              99,
          "set max_command_sequence_length");
  require(dispatcher.run("gamerule respawn_radius 25", admin, ctx) == 25,
          "set respawn_radius");

  // Save and load round-trip
  const std::filesystem::path worldDir = scratchDir / "gamerules_world";
  std::filesystem::remove_all(worldDir);
  saveWorldGameRules(worldDir, world.rules);
  const WorldGameRules reloaded = loadWorldGameRules(gameRulesPath(worldDir));
  require(!reloaded.allowEnteringNetherUsingPortals &&
              !reloaded.elytraMovementCheck &&
              !reloaded.enderPearlsVanishOnDeath && reloaded.immediateRespawn &&
              reloaded.limitedCrafting && !reloaded.locatorBar &&
              !reloaded.logAdminCommands && !reloaded.playerMovementCheck &&
              !reloaded.projectilesCanBreakBlocks &&
              !reloaded.showAdvancementMessages && !reloaded.showDeathMessages &&
              !reloaded.spectatorsGenerateChunks &&
              !reloaded.commandBlockOutput && !reloaded.spawnerBlocksWork &&
              !reloaded.commandBlocksWork && !reloaded.sendCommandFeedback &&
              reloaded.maxBlockModifications == 1234 &&
              reloaded.maxCommandForks == 42 &&
              reloaded.maxCommandChainLength == 99 &&
              reloaded.respawnRadius == 25,
          "All 20 GameRules round-trip through game_rules.dat");

  // Legacy level.dat migration including inverted booleans & aliases
  nbt::RootTag legacyRoot;
  legacyRoot.value = nbt::Tag::makeCompound();
  nbt::Tag data = nbt::Tag::makeCompound();
  nbt::Tag legacyRules = nbt::Tag::makeCompound();
  legacyRules.put("disableElytraMovementCheck", nbt::Tag::makeString("true"));
  legacyRules.put("disablePlayerMovementCheck", nbt::Tag::makeString("true"));
  legacyRules.put("enableCommandBlocks", nbt::Tag::makeString("false"));
  legacyRules.put("spawnerBlocksEnabled", nbt::Tag::makeString("false"));
  legacyRules.put("commandModificationBlockLimit",
                  nbt::Tag::makeString("2048"));
  legacyRules.put("maxCommandChainLength", nbt::Tag::makeString("512"));
  legacyRules.put("maxCommandForkCount", nbt::Tag::makeString("128"));
  legacyRules.put("spawnRadius", nbt::Tag::makeString("17"));
  legacyRules.put("announceAdvancements", nbt::Tag::makeString("false"));
  legacyRules.put("doImmediateRespawn", nbt::Tag::makeString("true"));
  legacyRules.put("doLimitedCrafting", nbt::Tag::makeString("true"));
  data.put("GameRules", std::move(legacyRules));
  legacyRoot.value.put("Data", std::move(data));
  const WorldGameRules migrated = loadWorldGameRulesFromLevel(legacyRoot);
  require(!migrated.elytraMovementCheck && !migrated.playerMovementCheck,
          "Inverted legacy movement checks migrated properly");
  require(!migrated.commandBlocksWork && !migrated.spawnerBlocksWork &&
              migrated.maxBlockModifications == 2048 &&
              migrated.maxCommandChainLength == 512 &&
              migrated.maxCommandForks == 128 && migrated.respawnRadius == 17 &&
              !migrated.showAdvancementMessages && migrated.immediateRespawn &&
              migrated.limitedCrafting,
          "Legacy aliases migrated properly");

  // Enforce max_block_modifications in /fill and /clone
  require(dispatcher.run("gamerule max_block_modifications 4", admin, ctx) == 4,
          "Set max_block_modifications=4");
  admin.messages.clear();
  require(dispatcher.run("fill 0 64 0 4 64 0 minecraft:stone", admin, ctx) == 0 &&
              hasMsgKey(admin, "commands.fill.toobig"),
          "/fill enforces max_block_modifications=4 (5 blocks rejected)");
  require(dispatcher.run("fill 0 64 0 3 64 0 minecraft:stone", admin, ctx) == 4,
          "/fill allows 4 blocks when max_block_modifications=4");
  admin.messages.clear();
  require(dispatcher.run("clone 0 64 0 4 64 0 0 65 0", admin, ctx) == 0 &&
              hasMsgKey(admin, "commands.clone.toobig"),
          "/clone enforces max_block_modifications=4 (5 blocks rejected)");
  require(dispatcher.run("clone 0 64 0 3 64 0 0 65 0", admin, ctx) == 4,
          "/clone allows 4 blocks when max_block_modifications=4");
  require(dispatcher.run("gamerule max_block_modifications 32768", admin, ctx) ==
              32768,
          "Restore max_block_modifications=32768");
}

// ---------------------------------------------------------------------------
// 4. Commands, /execute Additions, and /data modify string
// ---------------------------------------------------------------------------

void testNewCommandsAndExecute() {
  std::cout << "Running testNewCommandsAndExecute...\n";
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  Scoreboard scoreboard;
  StopwatchStore stopwatches;
  std::int64_t fakeNowMs = 1000;
  stopwatches.clockMs = [&]() { return fakeNowMs; };

  int idleTimeoutSet = -1;
  ServerPlayer *cameraPlayer = nullptr;
  Entity *cameraTarget = reinterpret_cast<Entity *>(0x1);
  bool cameraCallbackCalled = false;
  int recipeCalls = 0;
  bool lastRecipeGive = false;
  std::string lastRecipeId;

  Context ctx;
  ctx.world = &world;
  ctx.scoreboard = &scoreboard;
  ctx.stopwatches = &stopwatches;
  ctx.setPlayerIdleTimeout = [&](int m) { idleTimeoutSet = m; };
  ctx.setPlayerCamera = [&](ServerPlayer &p, Entity *t) {
    cameraCallbackCalled = true;
    cameraPlayer = &p;
    cameraTarget = t;
  };
  ctx.modifyRecipes = [&](ServerPlayer &, std::string_view id, bool give) -> int {
    ++recipeCalls;
    lastRecipeId = std::string(id);
    lastRecipeGive = give;
    return 1;
  };

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "alex");
  world.addEntity(player);
  Source admin = makeAdminSource(3, "alex", &world, {2.5, 64.0, 2.5});
  admin.entity = player.get();

  // /random
  {
    const int val = dispatcher.run("random value 1..10", admin, ctx);
    require(val >= 1 && val <= 10, "/random value 1..10 in range");
    const int r1 = dispatcher.run("random value 1..1000 test:seq", admin, ctx);
    dispatcher.run("random reset test:seq 12345 true true", admin, ctx);
    const int s1 = dispatcher.run("random value 1..1000 test:seq", admin, ctx);
    dispatcher.run("random reset test:seq 12345 true true", admin, ctx);
    const int s2 = dispatcher.run("random value 1..1000 test:seq", admin, ctx);
    require(s1 == s2 && s1 >= 1 && s1 <= 1000 && r1 >= 1 && r1 <= 1000,
            "/random reset deterministic repeatability");
    admin.messages.clear();
    require(dispatcher.run("random roll 5..5", admin, ctx) == 0 &&
                hasMsgKey(admin, "commands.random.error.range_too_small"),
            "/random rejects size-1 range");
    require(dispatcher.run("random reset *", admin, ctx) >= 1,
            "/random reset * clears sequences");
  }

  // /return + /function short-circuiting + execute store
  {
    dispatcher.run("scoreboard objectives add res dummy", admin, ctx);
    world.registerFunction(
        "test:ret_val",
        {"scoreboard players set @s res 1", "return 42",
         "scoreboard players set @s res 99"});
    require(dispatcher.run("execute store result score @s res run function test:ret_val",
                           admin, ctx) == 42,
            "/return 42 sets function return value");
    require(scoreboard.getPlayerScoreInfo("alex", "res")->value == 42,
            "execute store result receives /return 42 and stops remaining lines");

    world.registerFunction(
        "test:ret_fail",
        {"return fail", "scoreboard players set @s res 77"});
    require(dispatcher.run("execute store success score @s res run function test:ret_fail",
                           admin, ctx) == 0,
            "/return fail sets failure");
    require(scoreboard.getPlayerScoreInfo("alex", "res")->value == 0,
            "/return fail stores success=0 and stops remaining lines");

    world.registerFunction(
        "test:ret_run",
        {"return run scoreboard players get @s res",
         "scoreboard players set @s res 888"});
    dispatcher.run("scoreboard players set @s res 17", admin, ctx);
    require(dispatcher.run("function test:ret_run", admin, ctx) == 17,
            "/return run propagates inner command result and short-circuits");
    require(scoreboard.getPlayerScoreInfo("alex", "res")->value == 17,
            "Lines after /return run did not run");
  }

  // /rotate
  {
    require(dispatcher.run("rotate @s 90 15", admin, ctx) == 1,
            "/rotate <target> <rot>");
    require(std::abs(player->yaw - 90.0f) < 0.01f &&
                std::abs(player->pitch - 15.0f) < 0.01f,
            "/rotate updated yaw and pitch");
    auto pig = std::make_shared<Pig>();
    pig->setPos({10.5, 64.0, 2.5});
    world.addEntity(pig);
    require(dispatcher.run("rotate @s facing 10.5 65.62 2.5", admin, ctx) == 1,
            "/rotate facing pos");
    require(std::abs(player->yaw - (-90.0f)) < 1.0f,
            "/rotate facing +X faces East (-90 yaw)");
    require(dispatcher.run("rotate @s facing entity @e[type=pig,limit=1] feet",
                           admin, ctx) == 1,
            "/rotate facing entity");
    pig->discard();
  }

  // /fillbiome + /execute if biome
  {
    require(dispatcher.run("fillbiome 0 60 0 11 71 11 minecraft:desert", admin,
                           ctx) > 0,
            "/fillbiome sets desert");
    require(world.getNoiseBiome(1, 16, 1) == "minecraft:desert",
            "World::getNoiseBiome reflects /fillbiome desert");
    require(world.getBiome({6, 66, 6}) == "minecraft:desert",
            "World::getBiome reflects /fillbiome desert");
    require(dispatcher.run("execute if biome 6 66 6 minecraft:desert", admin,
                           ctx) == 1,
            "execute if biome matches desert");
    require(dispatcher.run("execute unless biome 6 66 6 minecraft:plains",
                           admin, ctx) == 1,
            "execute unless biome plains passes");
    require(dispatcher.run(
                "fillbiome 0 60 0 11 71 11 minecraft:forest replace minecraft:desert",
                admin, ctx) > 0,
            "/fillbiome replace filter works");
    require(world.getBiome({6, 66, 6}) == "minecraft:forest",
            "/fillbiome replace changed desert to forest");
    require(dispatcher.run("execute if biome 6 66 6 #minecraft:is_forest",
                           admin, ctx) == 1,
            "execute if biome matches #minecraft:is_forest tag");
  }

  // /spectate
  {
    auto zombie = createEntityById(world, "minecraft:zombie", {4.5, 64.0, 4.5});
    world.addEntity(zombie);
    player->spectator = false;
    admin.messages.clear();
    require(dispatcher.run("spectate @e[type=zombie,limit=1] alex", admin,
                           ctx) == 0 &&
                hasMsgKey(admin, "commands.spectate.not_spectator"),
            "/spectate rejects non-spectator player");
    player->spectator = true;
    require(dispatcher.run("spectate @e[type=zombie,limit=1] alex", admin,
                           ctx) == 1 &&
                cameraCallbackCalled && cameraPlayer == player.get() &&
                cameraTarget == zombie.get(),
            "/spectate invokes camera callback on spectator");
    require(dispatcher.run("spectate", admin, ctx) == 1 &&
                cameraTarget == nullptr,
            "/spectate with no args stops spectating");
    player->spectator = false;
    zombie->discard();
  }

  // /swing
  {
    int animatedId = -1;
    std::uint8_t animatedAction = 255;
    world.observers().entityAnimateObserver = [&](int eid, std::uint8_t act) {
      animatedId = eid;
      animatedAction = act;
    };
    require(dispatcher.run("swing @s offhand", admin, ctx) == 1 &&
                animatedId == player->id && animatedAction == 3,
            "/swing offhand emits action 3");
    require(dispatcher.run("swing @s mainhand", admin, ctx) == 1 &&
                animatedAction == 0,
            "/swing mainhand emits action 0");
    world.observers().entityAnimateObserver = {};
  }

  // /stopwatch + /execute if stopwatch
  {
    require(dispatcher.run("stopwatch create test:race", admin, ctx) == 1,
            "/stopwatch create");
    require(dispatcher.run("stopwatch create test:race", admin, ctx) == 0,
            "duplicate /stopwatch create fails");
    fakeNowMs = 3500; // elapsed = 2.500s
    require(dispatcher.run("stopwatch query test:race 10", admin, ctx) == 25,
            "/stopwatch query scale 10 returns 25");
    require(dispatcher.run("execute if stopwatch test:race 2.0..3.0", admin,
                           ctx) == 1,
            "execute if stopwatch passes in range");
    require(dispatcher.run("execute unless stopwatch test:race 5.0..6.0", admin,
                           ctx) == 1,
            "execute unless stopwatch passes out of range");
    require(dispatcher.run("stopwatch restart test:race", admin, ctx) == 1,
            "/stopwatch restart");
    require(dispatcher.run("stopwatch query test:race", admin, ctx) == 0,
            "/stopwatch query after restart is 0s");
    require(dispatcher.run("stopwatch remove test:race", admin, ctx) == 1,
            "/stopwatch remove");
    require(dispatcher.run("stopwatch query test:race", admin, ctx) == 0,
            "removed stopwatch query fails");
  }

  // /setidletimeout
  {
    require(dispatcher.run("setidletimeout 15", admin, ctx) == 15 &&
                idleTimeoutSet == 15,
            "/setidletimeout sets minutes");
    require(dispatcher.run("setidletimeout 0", admin, ctx) == 0 &&
                idleTimeoutSet == 0,
            "/setidletimeout 0 disables");
  }

  // /recipe
  {
    require(dispatcher.run("recipe give alex minecraft:stick", admin, ctx) == 1 &&
                recipeCalls == 1 && lastRecipeGive &&
                lastRecipeId == "minecraft:stick",
            "/recipe give specific");
    require(dispatcher.run("recipe take alex *", admin, ctx) == 1 &&
                recipeCalls == 2 && !lastRecipeGive && lastRecipeId == "*",
            "/recipe take *");
  }

  // /execute positioned over + summon + on + if items
  {
    world.setBlock({7, 70, 7}, Blocks::STONE.defaultState(), 3);
    world.setBlock({7, 71, 7}, Blocks::OAK_LEAVES.defaultState(), 3);
    world.setBlock({7, 72, 7}, Blocks::AIR.defaultState(), 3);
    require(dispatcher.run("execute positioned 7.5 40.0 7.5 positioned over "
                           "world_surface if block ~ ~-1 ~ minecraft:oak_leaves",
                           admin, ctx) == 1,
            "positioned over world_surface lands above leaves");
    require(dispatcher.run("execute positioned 7.5 40.0 7.5 positioned over "
                           "motion_blocking_no_leaves if block ~ ~-1 ~ "
                           "minecraft:stone",
                           admin, ctx) == 1,
            "positioned over motion_blocking_no_leaves lands above stone");

    require(dispatcher.run("execute summon minecraft:zombie run tag @s add exec_spawned",
                           admin, ctx) == 1,
            "execute summon creates entity and runs command as @s");
    require(dispatcher.run("execute if entity @e[tag=exec_spawned]", admin,
                           ctx) == 1,
            "summoned entity received tag");

    // execute on: owner, leasher, target, attacker, vehicle, controller, passengers, origin
    auto tamedWolf = std::make_shared<Wolf>();
    tamedWolf->setPos({5.5, 64.0, 5.5});
    tamedWolf->setTame(true, false);
    tamedWolf->setOwnerUuid(player->uuid);
    tamedWolf->setLeashed(true);
    tamedWolf->setLeashHolderUuid(player->uuid);
    tamedWolf->commandTags.insert("rel_wolf");
    world.addEntity(tamedWolf);

    auto targetMob = std::make_shared<Pig>();
    targetMob->setPos({6.5, 64.0, 5.5});
    targetMob->commandTags.insert("rel_pig");
    world.addEntity(targetMob);
    tamedWolf->setTarget(targetMob);
    tamedWolf->setLastHurtByMob(player);

    auto rider = std::make_shared<Pig>();
    rider->setPos({5.5, 65.0, 5.5});
    rider->commandTags.insert("rel_rider");
    world.addEntity(rider);
    rider->startRiding(*tamedWolf);

    auto proj = std::make_shared<ThrownPotion>(itemStack(Items::SPLASH_POTION, 1));
    proj->setPos({5.5, 66.0, 5.5});
    proj->setOwnerUuid(player->uuid);
    proj->commandTags.insert("rel_proj");
    world.addEntity(proj);

    require(dispatcher.run("execute as @e[tag=rel_wolf] on owner if entity @s[name=alex]",
                           admin, ctx) == 1,
            "execute on owner");
    require(dispatcher.run("execute as @e[tag=rel_wolf] on leasher if entity @s[name=alex]",
                           admin, ctx) == 1,
            "execute on leasher");
    require(dispatcher.run("execute as @e[tag=rel_wolf] on target if entity @s[tag=rel_pig]",
                           admin, ctx) == 1,
            "execute on target");
    require(dispatcher.run("execute as @e[tag=rel_wolf] on attacker if entity @s[name=alex]",
                           admin, ctx) == 1,
            "execute on attacker");
    require(dispatcher.run("execute as @e[tag=rel_rider] on vehicle if entity @s[tag=rel_wolf]",
                           admin, ctx) == 1,
            "execute on vehicle");
    require(dispatcher.run("execute as @e[tag=rel_wolf] on passengers if entity @s[tag=rel_rider]",
                           admin, ctx) == 1,
            "execute on passengers");
    require(dispatcher.run("execute as @e[tag=rel_proj] on origin if entity @s[name=alex]",
                           admin, ctx) == 1,
            "execute on origin");

    // if items entity & block
    player->setInventoryItem(0, itemStack(Items::DIAMOND, 5));
    const Pos chestPos{1, 64, 1};
    world.setBlock(chestPos, Blocks::CHEST.defaultState(), 3);
    containerAt(world, chestPos)->setItem(2, itemStack(Items::EMERALD, 3));
    require(dispatcher.run("execute if items entity @s container.* minecraft:diamond",
                           admin, ctx) == 5,
            "execute if items entity container.* returns total count");
    require(dispatcher.run("execute if items block 1 64 1 container.2 minecraft:emerald",
                           admin, ctx) == 3,
            "execute if items block returns count");
    require(dispatcher.run("execute unless items block 1 64 1 container.0 minecraft:emerald",
                           admin, ctx) == 1,
            "execute unless items block passes when slot empty");
  }

  // /data modify ... string ...
  {
    world.commandStorage["test:str"] = nbt::Tag::makeCompound();
    world.commandStorage["test:str"].put("raw", nbt::Tag::makeString("HelloWorld"));
    world.commandStorage["test:str"].put("num", nbt::Tag::makeInt(12345));

    require(dispatcher.run(
                "data modify storage test:str out1 set string storage test:str raw 5",
                admin, ctx) == 1,
            "data modify string start only");
    require(world.commandStorage["test:str"].get("out1")->asString() == "World",
            "substring(5) == World");

    require(dispatcher.run(
                "data modify storage test:str out2 set string storage test:str raw 0 5",
                admin, ctx) == 1,
            "data modify string start end");
    require(world.commandStorage["test:str"].get("out2")->asString() == "Hello",
            "substring(0,5) == Hello");

    require(dispatcher.run(
                "data modify storage test:str out3 set string storage test:str raw -5 -1",
                admin, ctx) == 1,
            "data modify string negative indices");
    require(world.commandStorage["test:str"].get("out3")->asString() == "Worl",
            "substring(-5,-1) == Worl");

    require(dispatcher.run(
                "data modify storage test:str out4 set string storage test:str num 1 4",
                admin, ctx) == 1,
            "data modify string numeric tag stringification");
    require(world.commandStorage["test:str"].get("out4")->asString() == "234",
            "numeric substring(1,4) == 234");

    admin.messages.clear();
    require(dispatcher.run(
                "data modify storage test:str out5 set string storage test:str raw 6 2",
                admin, ctx) == 0 &&
                hasMsgKey(admin, "commands.data.modify.invalid_substring"),
            "data modify string invalid range rejected");
  }
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path scratch =
      argc >= 2 ? std::filesystem::path(argv[1])
                : (std::filesystem::temp_directory_path() /
                   "tuff_batch5_dispenser_cmds_rules");
  std::filesystem::create_directories(scratch);

  testDispenserBehaviors();
  testLockCode(scratch);
  testGameRulesAndLimits(scratch);
  testNewCommandsAndExecute();

  std::cout << "ALL batch5_dispenser_cmds_rules checks PASSED.\n";
  return 0;
}
