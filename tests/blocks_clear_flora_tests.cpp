#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/light/light.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "blocks_clear_flora_tests FAILED: " << message << '\n';
    std::abort();
  }
}

void setupLoadedArea(World &world) {
  for (int cx = -1; cx <= 2; ++cx)
    for (int cz = -1; cz <= 2; ++cz)
      world.loadChunk(cx, cz);
}

void flushLighting(World &world) {
  if (world.lightService()) {
    world.lightService()->waitIdleForTesting();
    world.lightService()->drainPublished();
  }
}

struct EventRecorder {
  int blockChanges = 0;
  std::vector<std::string> sounds;
  void attach(World &world) {
    world.observers().gameEventObserver = [this](GameEventId id, Vec3,
                                                 const GameEventContext &) {
      if (id == GameEventId::BlockChange)
        ++blockChanges;
    };
    world.observers().soundObserver = [this](const SoundBroadcast &s) {
      sounds.push_back(s.soundId);
    };
  }
  void clear() {
    blockChanges = 0;
    sounds.clear();
  }
};

int countDroppedItems(World &world, std::string_view itemId) {
  int total = 0;
  for (const auto &e : world.entities) {
    if (!e || e->isRemoved())
      continue;
    if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
      if (ie->item.id() == itemId)
        total += ie->item.count;
    }
  }
  return total;
}

void clearItems(World &world) {
  for (const auto &e : world.entities) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get()))
      ie->discard();
  }
}

BlockPlaceContext makePlaceCtx(Pos target,
                               Direction horiz = Direction::North,
                               bool sneaking = false,
                               const ItemStack *held = nullptr,
                               float yaw = 180.0f, float pitch = 0.0f) {
  BlockPlaceContext ctx;
  ctx.clickedPos = target.relative(Direction::Down);
  ctx.targetPos = target;
  ctx.clickedFace = Direction::Up;
  ctx.horizontalFacing = horiz;
  ctx.playerYaw = yaw;
  ctx.playerPitch = pitch;
  ctx.sneaking = sneaking;
  ctx.heldItem = held;
  return ctx;
}

// ---------------------------------------------------------------------------
// Group 1a: FlowerPotBlock (39 blocks)
// ---------------------------------------------------------------------------
void testGroup1FlowerPotBlock() {
  World world;
  setupLoadedArea(world);
  EventRecorder events;
  events.attach(world);

  struct PotCase {
    const Block *potted;
    const Item *plant;
  };
  static constexpr std::array<PotCase, 38> kCases{{
      {&Blocks::POTTED_TORCHFLOWER, &Items::TORCHFLOWER},
      {&Blocks::POTTED_OAK_SAPLING, &Items::OAK_SAPLING},
      {&Blocks::POTTED_SPRUCE_SAPLING, &Items::SPRUCE_SAPLING},
      {&Blocks::POTTED_BIRCH_SAPLING, &Items::BIRCH_SAPLING},
      {&Blocks::POTTED_JUNGLE_SAPLING, &Items::JUNGLE_SAPLING},
      {&Blocks::POTTED_ACACIA_SAPLING, &Items::ACACIA_SAPLING},
      {&Blocks::POTTED_CHERRY_SAPLING, &Items::CHERRY_SAPLING},
      {&Blocks::POTTED_DARK_OAK_SAPLING, &Items::DARK_OAK_SAPLING},
      {&Blocks::POTTED_PALE_OAK_SAPLING, &Items::PALE_OAK_SAPLING},
      {&Blocks::POTTED_MANGROVE_PROPAGULE, &Items::MANGROVE_PROPAGULE},
      {&Blocks::POTTED_FERN, &Items::FERN},
      {&Blocks::POTTED_DANDELION, &Items::DANDELION},
      {&Blocks::POTTED_GOLDEN_DANDELION, &Items::GOLDEN_DANDELION},
      {&Blocks::POTTED_POPPY, &Items::POPPY},
      {&Blocks::POTTED_BLUE_ORCHID, &Items::BLUE_ORCHID},
      {&Blocks::POTTED_ALLIUM, &Items::ALLIUM},
      {&Blocks::POTTED_AZURE_BLUET, &Items::AZURE_BLUET},
      {&Blocks::POTTED_RED_TULIP, &Items::RED_TULIP},
      {&Blocks::POTTED_ORANGE_TULIP, &Items::ORANGE_TULIP},
      {&Blocks::POTTED_WHITE_TULIP, &Items::WHITE_TULIP},
      {&Blocks::POTTED_PINK_TULIP, &Items::PINK_TULIP},
      {&Blocks::POTTED_OXEYE_DAISY, &Items::OXEYE_DAISY},
      {&Blocks::POTTED_CORNFLOWER, &Items::CORNFLOWER},
      {&Blocks::POTTED_LILY_OF_THE_VALLEY, &Items::LILY_OF_THE_VALLEY},
      {&Blocks::POTTED_WITHER_ROSE, &Items::WITHER_ROSE},
      {&Blocks::POTTED_RED_MUSHROOM, &Items::RED_MUSHROOM},
      {&Blocks::POTTED_BROWN_MUSHROOM, &Items::BROWN_MUSHROOM},
      {&Blocks::POTTED_DEAD_BUSH, &Items::DEAD_BUSH},
      {&Blocks::POTTED_CACTUS, &Items::CACTUS},
      {&Blocks::POTTED_BAMBOO, &Items::BAMBOO},
      {&Blocks::POTTED_CRIMSON_FUNGUS, &Items::CRIMSON_FUNGUS},
      {&Blocks::POTTED_WARPED_FUNGUS, &Items::WARPED_FUNGUS},
      {&Blocks::POTTED_CRIMSON_ROOTS, &Items::CRIMSON_ROOTS},
      {&Blocks::POTTED_WARPED_ROOTS, &Items::WARPED_ROOTS},
      {&Blocks::POTTED_AZALEA_BUSH, &Items::AZALEA},
      {&Blocks::POTTED_FLOWERING_AZALEA_BUSH, &Items::FLOWERING_AZALEA},
      {&Blocks::POTTED_OPEN_EYEBLOSSOM, &Items::OPEN_EYEBLOSSOM},
      {&Blocks::POTTED_CLOSED_EYEBLOSSOM, &Items::CLOSED_EYEBLOSSOM},
  }};

  const Pos potPos{2, 64, 2};
  world.rawSetBlock({2, 63, 2}, Blocks::STONE.defaultState());
  world.rawSetBlock(potPos, Blocks::FLOWER_POT.defaultState());

  for (const auto &c : kCases) {
    events.clear();
    ItemStack plantHeld = itemStack(*c.plant, 2);
    bool consume = false;
    BlockUseContext ctx;
    ctx.heldItem = &plantHeld;
    ctx.consumeHeldItem = &consume;
    ctx.creative = false;

    require(Blocks::FLOWER_POT.useItemOn(world, potPos, world.getBlock(potPos), ctx),
            "empty flower pot accepts every 26.1 potted plant item");
    require(world.getBlock(potPos).is(*c.potted),
            "empty flower pot transitions to exact potted_* variant");
    require(consume && events.blockChanges >= 1,
            "inserting into pot consumes item and emits BlockChange");

    // Non-empty pot with another valid plant item returns true without consuming/changing.
    consume = false;
    ItemStack otherHeld = itemStack(Items::POPPY, 1);
    ctx.heldItem = &otherHeld;
    require(world.getBlock(potPos).block().useItemOn(
                world, potPos, world.getBlock(potPos), ctx),
            "non-empty pot returns CONSUME for valid plant items");
    require(!consume && world.getBlock(potPos).is(*c.potted),
            "non-empty pot does not consume item or replace contents");

    // Non-pottable item falls through (TRY_WITH_EMPTY_HAND -> false).
    ItemStack stoneHeld = itemStack(Items::STONE, 1);
    ctx.heldItem = &stoneHeld;
    require(!world.getBlock(potPos).block().useItemOn(
                world, potPos, world.getBlock(potPos), ctx),
            "potted block falls through to useWithoutItem on non-pottable item");

    // Extract back via useWithoutItem.
    events.clear();
    ItemStack gave;
    BlockUseContext extractCtx;
    extractCtx.giveItem = [&](const ItemStack &s) {
      gave = s;
      return true;
    };
    require(world.getBlock(potPos).block().useWithoutItem(
                world, potPos, world.getBlock(potPos), extractCtx),
            "potted block extracts plant via useWithoutItem");
    require(world.getBlock(potPos).is(Blocks::FLOWER_POT) &&
                gave.item() == c.plant && gave.count == 1 &&
                events.blockChanges >= 1,
            "extraction restores empty flower_pot and gives 1 plant item");
  }

  // Creative insertion does not mark consumeHeldItem.
  ItemStack creativeHeld = itemStack(Items::DANDELION, 1);
  bool creativeConsume = false;
  BlockUseContext creativeCtx;
  creativeCtx.heldItem = &creativeHeld;
  creativeCtx.consumeHeldItem = &creativeConsume;
  creativeCtx.creative = true;
  require(Blocks::FLOWER_POT.useItemOn(world, potPos, world.getBlock(potPos),
                                       creativeCtx) &&
              !creativeConsume,
          "creative insertion into flower_pot leaves consumeHeldItem false");

  // Full inventory on extract drops item in world; empty pot useWithoutItem returns true.
  BlockUseContext fullInvCtx;
  fullInvCtx.giveItem = [](const ItemStack &) { return false; };
  clearItems(world);
  require(Blocks::POTTED_DANDELION.useWithoutItem(
              world, potPos, world.getBlock(potPos), fullInvCtx),
          "potted block drops item when giveItem refuses");
  require(countDroppedItems(world, "minecraft:dandelion") == 1 &&
              world.getBlock(potPos).is(Blocks::FLOWER_POT),
          "declined giveItem spawns plant item in world");
  require(Blocks::FLOWER_POT.useWithoutItem(world, potPos,
                                            world.getBlock(potPos), fullInvCtx) &&
              world.getBlock(potPos).is(Blocks::FLOWER_POT),
          "empty flower_pot useWithoutItem is CONSUME no-op");

  // Flower pot does not pop when block below breaks (FlowerPotBlock inherits Block.canSurvive).
  world.setBlock({2, 63, 2}, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(potPos).is(Blocks::FLOWER_POT),
          "flower_pot remains floating when support below is removed");

  // Loot drops on potted block include pot + plant.
  clearItems(world);
  world.rawSetBlock(potPos, Blocks::POTTED_OAK_SAPLING.defaultState());
  world.dropBlockLoot(potPos, world.getBlock(potPos));
  require(countDroppedItems(world, "minecraft:flower_pot") == 1 &&
              countDroppedItems(world, "minecraft:oak_sapling") == 1,
          "potted_oak_sapling loot drops flower_pot + oak_sapling");
}

// ---------------------------------------------------------------------------
// Group 1b: Flowers, Bushes & Dry Vegetation (31 blocks)
// ---------------------------------------------------------------------------
void testGroup1FlowersBushesDryVeg() {
  World world;
  setupLoadedArea(world);

  const Pos pos{4, 64, 4};
  const Pos below{4, 63, 4};

  // All standard VegetationBlock flowers + short_grass/fern/bush/firefly_bush
  static constexpr std::array<const Block *, 20> kStandardVeg{{
      &Blocks::DANDELION,       &Blocks::GOLDEN_DANDELION,
      &Blocks::TORCHFLOWER,     &Blocks::POPPY,
      &Blocks::BLUE_ORCHID,     &Blocks::ALLIUM,
      &Blocks::AZURE_BLUET,     &Blocks::RED_TULIP,
      &Blocks::ORANGE_TULIP,    &Blocks::WHITE_TULIP,
      &Blocks::PINK_TULIP,      &Blocks::OXEYE_DAISY,
      &Blocks::CORNFLOWER,      &Blocks::LILY_OF_THE_VALLEY,
      &Blocks::OPEN_EYEBLOSSOM, &Blocks::CLOSED_EYEBLOSSOM,
      &Blocks::SHORT_GRASS,     &Blocks::FERN,
      &Blocks::BUSH,            &Blocks::FIREFLY_BUSH,
  }};
  for (const Block *blk : kStandardVeg) {
    world.rawSetBlock(below, Blocks::STONE.defaultState());
    require(!blk->getStateForPlacement(world, makePlaceCtx(pos)).has_value() &&
                !blk->canSurvive(world, pos, blk->defaultState()),
            "vegetation/flower rejects stone support");
    world.rawSetBlock(below, Blocks::GRASS_BLOCK.defaultState());
    require(blk->getStateForPlacement(world, makePlaceCtx(pos)).has_value(),
            "vegetation/flower accepts grass_block support");
    world.rawSetBlock(pos, blk->defaultState());
    world.setBlock(below, Blocks::AIR.defaultState(), 3);
    require(world.getBlock(pos).isAir(),
            "vegetation/flower breaks on updateShape when support destroyed");
  }

  // WitherRoseBlock: tag + entityInside
  world.rawSetBlock(below, Blocks::SOUL_SAND.defaultState());
  require(Blocks::WITHER_ROSE.getStateForPlacement(world, makePlaceCtx(pos))
              .has_value(),
          "wither_rose places on soul_sand");
  world.rawSetBlock(pos, Blocks::WITHER_ROSE.defaultState());
  world.setBlock(below, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(pos).isAir(), "wither_rose breaks without support");

  world.rawSetBlock(below, Blocks::NETHERRACK.defaultState());
  world.rawSetBlock(pos, Blocks::WITHER_ROSE.defaultState());
  StepBasedInsideBlockEffectApplier collector;

  world.difficulty = Difficulty::Normal;
  auto zombie = std::make_shared<Mob>("minecraft:zombie");
  zombie->setPos(pos.x + 0.5, pos.y, pos.z + 0.5);
  Blocks::WITHER_ROSE.entityInside(world, pos, world.getBlock(pos), *zombie,
                                   collector, true);
  require(zombie->hasEffect(MobEffectId::Wither) &&
              zombie->getEffect(MobEffectId::Wither)->duration == 40,
          "wither_rose applies 40-tick Wither effect in Normal difficulty");

  auto peacefulMob = std::make_shared<Mob>("minecraft:zombie");
  world.difficulty = Difficulty::Peaceful;
  Blocks::WITHER_ROSE.entityInside(world, pos, world.getBlock(pos),
                                   *peacefulMob, collector, true);
  require(!peacefulMob->hasEffect(MobEffectId::Wither),
          "wither_rose does nothing in Peaceful difficulty");

  world.difficulty = Difficulty::Normal;
  auto invulnMob = std::make_shared<Mob>("minecraft:zombie");
  invulnMob->setInvulnerable(true);
  Blocks::WITHER_ROSE.entityInside(world, pos, world.getBlock(pos), *invulnMob,
                                   collector, true);
  require(!invulnMob->hasEffect(MobEffectId::Wither),
          "wither_rose skips invulnerable entity");

  auto creativePlayer = std::make_shared<ServerPlayer>(
      world, Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}, "C");
  creativePlayer->creative = true;
  Blocks::WITHER_ROSE.entityInside(world, pos, world.getBlock(pos),
                                   *creativePlayer, collector, true);
  require(!creativePlayer->hasEffect(MobEffectId::Wither),
          "wither_rose skips creative player");

  auto witherSkel = std::make_shared<WitherSkeleton>();
  Blocks::WITHER_ROSE.entityInside(world, pos, world.getBlock(pos), *witherSkel,
                                   collector, true);
  require(!witherSkel->hasEffect(MobEffectId::Wither),
          "wither_rose does not affect WitherSkeleton");

  // LilyPadBlock: water/ice + empty above + Boat smash
  const Pos lily{6, 64, 6};
  const Pos lilyBelow{6, 63, 6};
  world.rawSetBlock(lily, Blocks::AIR.defaultState());
  world.rawSetBlock(lilyBelow, Blocks::WATER.defaultState());
  require(Blocks::LILY_PAD.getStateForPlacement(world, makePlaceCtx(lily))
              .has_value(),
          "lily_pad places on source water");
  world.rawSetBlock(lilyBelow,
                    Blocks::WATER.defaultState().with("level", "3"));
  require(!Blocks::LILY_PAD.canSurvive(world, lily,
                                       Blocks::LILY_PAD.defaultState()),
          "lily_pad rejects flowing water");
  world.rawSetBlock(lilyBelow, Blocks::ICE.defaultState());
  require(Blocks::LILY_PAD.canSurvive(world, lily,
                                      Blocks::LILY_PAD.defaultState()),
          "lily_pad survives on ice");
  world.rawSetBlock(lily, Blocks::LILY_PAD.defaultState());
  world.setBlock(lilyBelow, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(lily).isAir(), "lily_pad breaks when ice removed");

  world.rawSetBlock(lilyBelow, Blocks::WATER.defaultState());
  world.rawSetBlock(lily, Blocks::LILY_PAD.defaultState());
  clearItems(world);
  auto boat = std::make_shared<Boat>(
      world, Vec3{lily.x + 0.5, static_cast<double>(lily.y), lily.z + 0.5});
  Blocks::LILY_PAD.entityInside(world, lily, world.getBlock(lily), *boat,
                                collector, true);
  require(world.getBlock(lily).isAir() &&
              countDroppedItems(world, "minecraft:lily_pad") == 1,
          "Boat colliding with lily_pad smashes and drops it");

  // Dry vegetation, Azalea, Nether roots/sprouts, CactusFlower
  for (const Block *dry :
       {&Blocks::DEAD_BUSH, &Blocks::SHORT_DRY_GRASS, &Blocks::TALL_DRY_GRASS}) {
    world.rawSetBlock(below, Blocks::SAND.defaultState());
    require(dry->getStateForPlacement(world, makePlaceCtx(pos)).has_value(),
            "dry vegetation accepts sand");
    world.rawSetBlock(below, Blocks::AIR.defaultState());
    require(!dry->canSurvive(world, pos, dry->defaultState()),
            "dry vegetation rejects air");
  }
  for (const Block *az : {&Blocks::AZALEA, &Blocks::FLOWERING_AZALEA}) {
    world.rawSetBlock(below, Blocks::CLAY.defaultState());
    require(az->getStateForPlacement(world, makePlaceCtx(pos)).has_value(),
            "azalea accepts clay");
    world.rawSetBlock(below, Blocks::STONE.defaultState());
    require(!az->canSurvive(world, pos, az->defaultState()),
            "azalea rejects stone");
  }
  world.rawSetBlock(below, Blocks::CRIMSON_NYLIUM.defaultState());
  require(Blocks::CRIMSON_ROOTS.canSurvive(
              world, pos, Blocks::CRIMSON_ROOTS.defaultState()),
          "crimson_roots survives on crimson_nylium");
  world.rawSetBlock(below, Blocks::WARPED_NYLIUM.defaultState());
  require(Blocks::WARPED_ROOTS.canSurvive(world, pos,
                                          Blocks::WARPED_ROOTS.defaultState()) &&
              Blocks::NETHER_SPROUTS.canSurvive(
                  world, pos, Blocks::NETHER_SPROUTS.defaultState()),
          "warped_roots and nether_sprouts survive on warped_nylium");
  world.rawSetBlock(below, Blocks::STONE.defaultState());
  require(!Blocks::NETHER_SPROUTS.canSurvive(
              world, pos, Blocks::NETHER_SPROUTS.defaultState()),
          "nether_sprouts rejects stone");

  world.rawSetBlock(below, Blocks::CACTUS.defaultState());
  require(Blocks::CACTUS_FLOWER.getStateForPlacement(world, makePlaceCtx(pos))
              .has_value(),
          "cactus_flower accepts cactus");
  world.rawSetBlock(below, Blocks::OAK_FENCE.defaultState());
  require(Blocks::CACTUS_FLOWER.canSurvive(
              world, pos, Blocks::CACTUS_FLOWER.defaultState()),
          "cactus_flower accepts center-sturdy fence");
  world.rawSetBlock(pos, Blocks::CACTUS_FLOWER.defaultState());
  world.setBlock(below, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(pos).isAir(),
          "cactus_flower breaks when below breaks");
}

// ---------------------------------------------------------------------------
// Group 2: Cluster / Petal / Litter (3) + DoublePlant / TallFlower (7)
// ---------------------------------------------------------------------------
void testGroup2ClustersAndDoublePlants() {
  World world;
  setupLoadedArea(world);

  // PinkPetals & Wildflowers
  const Pos bedPos{8, 64, 4};
  const Pos bedBelow{8, 63, 4};
  world.rawSetBlock(bedBelow, Blocks::GRASS_BLOCK.defaultState());
  for (const Block *bed : {&Blocks::PINK_PETALS, &Blocks::WILDFLOWERS}) {
    world.rawSetBlock(bedPos, Blocks::AIR.defaultState());
    const Item *item = itemForBlock(*bed);
    require(item != nullptr, "flower_bed item exists");
    ItemStack stack = itemStack(*item, 4);
    auto st1 = bed->getStateForPlacement(
        world, makePlaceCtx(bedPos, Direction::East, false, &stack));
    require(st1 && st1->getView("flower_amount") == "1" &&
                st1->getView("facing") == "west",
            "flower_bed initial placement uses opposite facing and amount=1");
    world.setBlock(bedPos, *st1, 3);
    require(bed->canBeReplaced(world.getBlock(bedPos),
                               makePlaceCtx(bedPos, Direction::North, false, &stack)),
            "flower_bed amount < 4 replaceable by same item when not sneaking");
    require(!bed->canBeReplaced(world.getBlock(bedPos),
                                makePlaceCtx(bedPos, Direction::North, true, &stack)),
            "flower_bed not replaceable when sneaking");
    for (int expected = 2; expected <= 4; ++expected) {
      auto next = bed->getStateForPlacement(
          world, makePlaceCtx(bedPos, Direction::North, false, &stack));
      require(next &&
                  next->getView("flower_amount") == std::to_string(expected) &&
                  next->getView("facing") == "west",
              "flower_bed placement increments flower_amount keeping facing");
      world.setBlock(bedPos, *next, 3);
    }
    require(!bed->canBeReplaced(world.getBlock(bedPos),
                                makePlaceCtx(bedPos, Direction::North, false, &stack)),
            "flower_bed at 4 cannot be replaced");
    world.setBlock(bedBelow, Blocks::AIR.defaultState(), 3);
    require(world.getBlock(bedPos).isAir(),
            "flower_bed pops when support breaks");
    world.rawSetBlock(bedBelow, Blocks::GRASS_BLOCK.defaultState());
  }

  // LeafLitter: segment_amount & faceSturdy(Up)
  const Pos litPos{10, 64, 4};
  const Pos litBelow{10, 63, 4};
  world.rawSetBlock(litBelow, Blocks::OAK_FENCE.defaultState());
  require(!Blocks::LEAF_LITTER.canSurvive(world, litPos,
                                          Blocks::LEAF_LITTER.defaultState()),
          "leaf_litter rejects non-sturdy oak_fence below");
  world.rawSetBlock(litBelow, Blocks::STONE.defaultState());
  ItemStack litItem = itemStack(Items::LEAF_LITTER, 4);
  auto l1 = Blocks::LEAF_LITTER.getStateForPlacement(
      world, makePlaceCtx(litPos, Direction::South, false, &litItem));
  require(l1 && l1->getView("segment_amount") == "1" &&
              l1->getView("facing") == "north",
          "leaf_litter places on sturdy face with segment_amount=1");
  world.setBlock(litPos, *l1, 3);
  auto l2 = Blocks::LEAF_LITTER.getStateForPlacement(
      world, makePlaceCtx(litPos, Direction::South, false, &litItem));
  require(l2 && l2->getView("segment_amount") == "2",
          "leaf_litter increments segment_amount");
  world.setBlock(litPos, *l2, 3);
  world.setBlock(litBelow, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(litPos).isAir(), "leaf_litter breaks without sturdy below");

  // DoublePlantBlock (3) & TallFlowerBlock (4)
  static constexpr std::array<const Block *, 7> kDoubles{{
      &Blocks::TALL_GRASS, &Blocks::LARGE_FERN, &Blocks::PITCHER_PLANT,
      &Blocks::SUNFLOWER, &Blocks::LILAC, &Blocks::ROSE_BUSH, &Blocks::PEONY,
  }};
  const Pos dpPos{12, 64, 4};
  const Pos dpBelow{12, 63, 4};
  const Pos dpAbove{12, 65, 4};
  for (const Block *dp : kDoubles) {
    world.rawSetBlock(dpBelow, Blocks::GRASS_BLOCK.defaultState());
    world.rawSetBlock(dpPos, Blocks::AIR.defaultState());
    world.rawSetBlock(dpAbove, Blocks::STONE.defaultState());
    require(!dp->getStateForPlacement(world, makePlaceCtx(dpPos)).has_value(),
            "double plant placement rejected when upper blocked");
    world.rawSetBlock(dpAbove, Blocks::AIR.defaultState());
    const Pos topEdge{12, world.maxY() - 1, 4};
    world.rawSetBlock({12, world.maxY() - 2, 4},
                      Blocks::GRASS_BLOCK.defaultState());
    require(!dp->getStateForPlacement(world, makePlaceCtx(topEdge)).has_value(),
            "double plant rejected at max build height");

    auto placed = dp->getStateForPlacement(world, makePlaceCtx(dpPos));
    require(placed && placed->getView("half") == "lower",
            "double plant getStateForPlacement yields half=lower");
    world.setBlock(dpPos, *placed, 11);
    dp->setPlacedBy(world, dpPos, *placed);
    require(world.getBlock(dpAbove).is(*dp) &&
                world.getBlock(dpAbove).getView("half") == "upper",
            "double plant setPlacedBy places upper half");

    // Creative upper destroy suppresses bottom drop & removes both halves.
    clearItems(world);
    dp->playerWillDestroy(world, dpAbove, world.getBlock(dpAbove), true);
    world.removeBlock(dpAbove);
    require(world.getBlock(dpPos).isAir() && world.getBlock(dpAbove).isAir() &&
                countDroppedItems(world, dp->name()) == 0,
            "creative upper destroy removes lower without drop");
  }

  // TallFlower survival break upper drops exactly 1 flower via lower updateOrDestroy.
  world.rawSetBlock(dpBelow, Blocks::GRASS_BLOCK.defaultState());
  world.rawSetBlock(dpPos, Blocks::SUNFLOWER.defaultState().with("half", "lower"));
  world.rawSetBlock(dpAbove, Blocks::SUNFLOWER.defaultState().with("half", "upper"));
  clearItems(world);
  Blocks::SUNFLOWER.playerWillDestroy(world, dpAbove, world.getBlock(dpAbove),
                                      false);
  world.removeBlock(dpAbove);
  require(world.getBlock(dpPos).isAir() &&
              countDroppedItems(world, "minecraft:sunflower") == 1,
          "survival breaking upper sunflower drops exactly 1 item");
  world.rawSetBlock(dpPos, Blocks::SUNFLOWER.defaultState().with("half", "lower"));
  clearItems(world);
  require(Blocks::SUNFLOWER.isValidBonemealTarget(
              world, dpPos, world.getBlock(dpPos)) &&
              Blocks::SUNFLOWER.performBonemeal(
                  world, dpPos, world.getBlock(dpPos)) &&
              countDroppedItems(world, "minecraft:sunflower") == 1,
          "tall flower bonemeal drops 1 item copy");
  world.rawSetBlock(dpPos, Blocks::PITCHER_PLANT.defaultState());
  require(!Blocks::PITCHER_PLANT.isValidBonemealTarget(
              world, dpPos, world.getBlock(dpPos)),
          "pitcher_plant is DoublePlantBlock and rejects bonemeal");
}

// ---------------------------------------------------------------------------
// Group 3: Saplings (9) & Leaves (11)
// ---------------------------------------------------------------------------
void testGroup3SaplingsAndLeaves() {
  World world;
  setupLoadedArea(world);
  const Pos pos{2, 64, 8};
  const Pos below{2, 63, 8};

  for (const Block *sap : {&Blocks::OAK_SAPLING, &Blocks::SPRUCE_SAPLING,
                           &Blocks::BIRCH_SAPLING, &Blocks::JUNGLE_SAPLING,
                           &Blocks::ACACIA_SAPLING, &Blocks::CHERRY_SAPLING,
                           &Blocks::DARK_OAK_SAPLING, &Blocks::PALE_OAK_SAPLING}) {
    world.rawSetBlock(below, Blocks::STONE.defaultState());
    require(!sap->getStateForPlacement(world, makePlaceCtx(pos)).has_value(),
            "sapling rejects stone");
    world.rawSetBlock(below, Blocks::DIRT.defaultState());
    require(sap->getStateForPlacement(world, makePlaceCtx(pos)).has_value(),
            "sapling places on dirt");
    world.rawSetBlock(pos, sap->defaultState());
    world.setBlock(below, Blocks::AIR.defaultState(), 3);
    require(world.getBlock(pos).isAir(), "sapling breaks when support removed");
  }

  // MangrovePropagule: planted + hanging + MangroveLeaves bonemeal
  const Pos leavesPos{4, 67, 8};
  const Pos hangPos{4, 66, 8};
  world.rawSetBlock(leavesPos, Blocks::MANGROVE_LEAVES.defaultState());
  world.rawSetBlock(hangPos, Blocks::AIR.defaultState());
  require(Blocks::MANGROVE_LEAVES.isValidBonemealTarget(
              world, leavesPos, world.getBlock(leavesPos)),
          "mangrove_leaves valid bonemeal target when air below");
  require(Blocks::MANGROVE_LEAVES.performBonemeal(
              world, leavesPos, world.getBlock(leavesPos)),
          "mangrove_leaves bonemeal succeeds");
  const BlockState hung = world.getBlock(hangPos);
  require(hung.is(Blocks::MANGROVE_PROPAGULE) &&
              hung.getView("hanging") == "true" && hung.getView("age") == "0",
          "mangrove_leaves bonemeal spawns hanging propagule age=0");
  world.setBlock(leavesPos, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(hangPos).isAir(),
          "hanging propagule breaks when mangrove_leaves removed");

  world.rawSetBlock({4, 63, 8}, Blocks::CLAY.defaultState());
  world.rawSetBlock({4, 64, 8}, Blocks::WATER.defaultState());
  auto mpPlace = Blocks::MANGROVE_PROPAGULE.getStateForPlacement(
      world, makePlaceCtx({4, 64, 8}));
  require(mpPlace && mpPlace->getView("waterlogged") == "true" &&
              mpPlace->getView("age") == "4",
          "mangrove_propagule places waterlogged with age=4 on clay");
}

// ---------------------------------------------------------------------------
// Group 4: Mushrooms, Fungi, Nylium, HugeMushroom, Hanging, SporeBlossom, ResinClump
// ---------------------------------------------------------------------------
void testGroup4MushroomsHangingResin() {
  World world;
  setupLoadedArea(world);
  world.enableLighting();

  const Pos mushPos{8, 80, 8};
  world.rawSetBlock({8, 79, 8}, Blocks::STONE.defaultState());
  flushLighting(world);
  require(!Blocks::RED_MUSHROOM.canSurvive(world, mushPos,
                                           Blocks::RED_MUSHROOM.defaultState()),
          "red_mushroom fails survival under bright sky on stone");
  world.rawSetBlock({8, 79, 8}, Blocks::MYCELIUM.defaultState());
  require(Blocks::RED_MUSHROOM.canSurvive(world, mushPos,
                                          Blocks::RED_MUSHROOM.defaultState()),
          "red_mushroom survives on mycelium regardless of sky light");

  // Dark room mushroom on stone vs glass
  for (int x = 6; x <= 10; ++x)
    for (int y = 38; y <= 43; ++y)
      for (int z = 6; z <= 10; ++z)
        world.rawSetBlock({x, y, z},
                          (x == 6 || x == 10 || y == 38 || y == 43 ||
                           z == 6 || z == 10)
                              ? Blocks::STONE.defaultState()
                              : Blocks::AIR.defaultState());
  const Pos darkMush{8, 40, 8};
  world.rawSetBlock({8, 39, 8}, Blocks::STONE.defaultState());
  flushLighting(world);
  require(Blocks::BROWN_MUSHROOM
              .getStateForPlacement(world, makePlaceCtx(darkMush))
              .has_value(),
          "brown_mushroom places on dark solid stone");
  world.rawSetBlock({8, 39, 8}, Blocks::GLASS.defaultState());
  require(!Blocks::BROWN_MUSHROOM.canSurvive(
              world, darkMush, Blocks::BROWN_MUSHROOM.defaultState()),
          "brown_mushroom rejects non-solid-render glass even in dark");

  // NetherFungus
  world.rawSetBlock({8, 63, 12}, Blocks::CRIMSON_NYLIUM.defaultState());
  require(Blocks::CRIMSON_FUNGUS
              .getStateForPlacement(world, makePlaceCtx({8, 64, 12}))
              .has_value(),
          "crimson_fungus accepts crimson_nylium");
  world.rawSetBlock({8, 63, 12}, Blocks::STONE.defaultState());
  require(!Blocks::WARPED_FUNGUS.canSurvive(
              world, {8, 64, 12}, Blocks::WARPED_FUNGUS.defaultState()),
          "warped_fungus rejects stone");

  // HugeMushroomBlock 6-face connections
  const Pos hm{12, 64, 12};
  world.rawSetBlock(hm.relative(Direction::Up),
                    Blocks::RED_MUSHROOM_BLOCK.defaultState());
  auto hmState = Blocks::RED_MUSHROOM_BLOCK.getStateForPlacement(
      world, makePlaceCtx(hm));
  require(hmState && hmState->getView("up") == "false" &&
              hmState->getView("north") == "true",
          "huge mushroom hides face adjacent to same block");
  world.setBlock(hm, *hmState, 3);
  world.setBlock(hm.relative(Direction::North),
                 Blocks::RED_MUSHROOM_BLOCK.defaultState(), 3);
  require(world.getBlock(hm).getView("north") == "false",
          "huge mushroom updateShape hides face on new same neighbor");

  // HangingRoots, PaleHangingMoss, SporeBlossom
  const Pos ceil{14, 70, 12};
  const Pos hang{14, 69, 12};
  world.rawSetBlock(ceil, Blocks::STONE.defaultState());
  require(Blocks::HANGING_ROOTS
              .getStateForPlacement(world, makePlaceCtx(hang))
              .has_value(),
          "hanging_roots places below sturdy stone");
  world.rawSetBlock(hang, Blocks::HANGING_ROOTS.defaultState());
  world.setBlock(ceil, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(hang).isAir(), "hanging_roots breaks without ceiling");

  world.rawSetBlock(ceil, Blocks::STONE.defaultState());
  auto moss1 = Blocks::PALE_HANGING_MOSS.getStateForPlacement(
      world, makePlaceCtx(hang));
  require(moss1 && moss1->getView("tip") == "true",
          "pale_hanging_moss starts as tip=true");
  world.setBlock(hang, *moss1, 3);
  require(Blocks::PALE_HANGING_MOSS.performBonemeal(
              world, hang, world.getBlock(hang)),
          "pale_hanging_moss bonemeal extends below");
  require(world.getBlock(hang).getView("tip") == "false" &&
              world.getBlock({14, 68, 12}).getView("tip") == "true",
          "pale_hanging_moss updateShape clears tip above new moss");
  world.setBlock(ceil, Blocks::AIR.defaultState(), 3);
  world.tick(); // scheduled 1-tick drop
  require(world.getBlock(hang).isAir(),
          "pale_hanging_moss drops on scheduled tick after ceiling removed");

  world.rawSetBlock(ceil, Blocks::OAK_FENCE.defaultState());
  require(Blocks::SPORE_BLOSSOM
              .getStateForPlacement(world, makePlaceCtx(hang))
              .has_value(),
          "spore_blossom accepts center-sturdy fence ceiling");
  world.rawSetBlock(hang, Blocks::WATER.defaultState());
  require(!Blocks::SPORE_BLOSSOM.canSurvive(
              world, hang, Blocks::SPORE_BLOSSOM.defaultState()),
          "spore_blossom cannot survive in water");

  // ResinClump: multiface
  const Pos resinPos{16, 64, 12};
  world.rawSetBlock(resinPos.relative(Direction::North),
                    Blocks::STONE.defaultState());
  world.rawSetBlock(resinPos.relative(Direction::East),
                    Blocks::STONE.defaultState());
  auto rPlace = Blocks::RESIN_CLUMP.getStateForPlacement(
      world, makePlaceCtx(resinPos, Direction::North, false, nullptr, 180.0f, 0.0f));
  require(rPlace && rPlace->getView("north") == "true",
          "resin_clump attaches to sturdy face in looking direction");
  world.setBlock(resinPos, *rPlace, 3);
  ItemStack resinStack = itemStack(Items::RESIN_CLUMP, 1);
  require(Blocks::RESIN_CLUMP.canBeReplaced(
              world.getBlock(resinPos),
              makePlaceCtx(resinPos, Direction::East, false, &resinStack)),
          "resin_clump replaceable when vacant faces exist");
  world.setBlock(resinPos.relative(Direction::North), Blocks::AIR.defaultState(),
                 3);
  require(world.getBlock(resinPos).isAir(),
          "resin_clump breaks when last attached face removed");
}

// ---------------------------------------------------------------------------
// Group 5: Crops, Farmland & Dirt Path (15 blocks)
// ---------------------------------------------------------------------------
void testGroup5CropsFarmlandDirtPath() {
  World world;
  setupLoadedArea(world);
  world.enableLighting();

  const Pos farmPos{2, 63, 18};
  const Pos cropPos{2, 64, 18};
  world.rawSetBlock(farmPos, Blocks::FARMLAND.defaultState());
  flushLighting(world);

  // Light >= 8 vs dark room
  for (const Block *c : {&Blocks::WHEAT, &Blocks::CARROTS, &Blocks::POTATOES,
                         &Blocks::BEETROOTS, &Blocks::TORCHFLOWER_CROP}) {
    require(c->getStateForPlacement(world, makePlaceCtx(cropPos)).has_value(),
            "crop places on farmland in daylight");
    world.rawSetBlock(cropPos, c->defaultState());
    world.setBlock(farmPos, Blocks::AIR.defaultState(), 3);
    require(world.getBlock(cropPos).isAir(), "crop breaks when farmland removed");
    world.rawSetBlock(farmPos, Blocks::FARMLAND.defaultState());
  }

  // Torchflower bonemeal: 0 -> 1 -> TORCHFLOWER
  world.rawSetBlock(cropPos, Blocks::TORCHFLOWER_CROP.defaultState());
  require(Blocks::TORCHFLOWER_CROP.isValidBonemealTarget(
              world, cropPos, world.getBlock(cropPos)),
          "torchflower_crop accepts bonemeal");
  require(Blocks::TORCHFLOWER_CROP.performBonemeal(
              world, cropPos, world.getBlock(cropPos)),
          "torchflower_crop bonemeal step 1 succeeds");
  require(world.getBlock(cropPos).is(Blocks::TORCHFLOWER_CROP) &&
              world.getBlock(cropPos).getView("age") == "1",
          "torchflower_crop bonemeal 0->1");
  require(Blocks::TORCHFLOWER_CROP.performBonemeal(
              world, cropPos, world.getBlock(cropPos)),
          "torchflower_crop bonemeal step 2 succeeds");
  require(world.getBlock(cropPos).is(Blocks::TORCHFLOWER),
          "torchflower_crop bonemeal 1->torchflower");

  // Ravager crop trample
  auto rav = createMob(world, "minecraft:ravager");
  StepBasedInsideBlockEffectApplier collector;
  world.rawSetBlock(cropPos, Blocks::WHEAT.defaultState());
  world.rules.mobGriefing = false;
  Blocks::WHEAT.entityInside(world, cropPos, world.getBlock(cropPos), *rav,
                             collector, true);
  require(world.getBlock(cropPos).is(Blocks::WHEAT),
          "ravager respects mobGriefing=false");
  world.rules.mobGriefing = true;
  clearItems(world);
  Blocks::WHEAT.entityInside(world, cropPos, world.getBlock(cropPos), *rav,
                             collector, true);
  require(world.getBlock(cropPos).isAir(),
          "ravager destroys wheat when mobGriefing=true");

  // PitcherCrop: multi-stage & bonemeal
  world.rawSetBlock(cropPos, Blocks::PITCHER_CROP.defaultState());
  for (int targetAge = 1; targetAge <= 4; ++targetAge) {
    require(Blocks::PITCHER_CROP.isValidBonemealTarget(
                world, cropPos, world.getBlock(cropPos)),
            "pitcher_crop valid bonemeal target while age < 4");
    require(Blocks::PITCHER_CROP.performBonemeal(
                world, cropPos, world.getBlock(cropPos)),
            "pitcher_crop bonemeal succeeds");
    require(world.getBlock(cropPos).getView("age") == std::to_string(targetAge),
            "pitcher_crop advances age step");
    if (targetAge >= 3) {
      const BlockState up = world.getBlock(cropPos.relative(Direction::Up));
      require(up.is(Blocks::PITCHER_CROP) && up.getView("half") == "upper",
              "pitcher_crop age >= 3 creates upper half");
    }
  }
  require(!Blocks::PITCHER_CROP.isValidBonemealTarget(
              world, cropPos, world.getBlock(cropPos)),
          "pitcher_crop age 4 is not valid bonemeal target");
  Blocks::PITCHER_CROP.playerWillDestroy(
      world, cropPos.relative(Direction::Up),
      world.getBlock(cropPos.relative(Direction::Up)), true);
  world.removeBlock(cropPos.relative(Direction::Up));
  require(world.getBlock(cropPos).isAir(),
          "creative destroying pitcher upper clears lower");

  // Cocoa: attaches horizontally to jungle_log
  const Pos logPos{6, 65, 18};
  const Pos cocoaPos{6, 65, 17}; // north of log -> facing=south
  world.rawSetBlock(logPos, Blocks::JUNGLE_LOG.defaultState());
  auto cocoaPlaced = Blocks::COCOA.getStateForPlacement(
      world, makePlaceCtx(cocoaPos, Direction::South, false, nullptr, 0.0f, 0.0f));
  require(cocoaPlaced && cocoaPlaced->getView("facing") == "south",
          "cocoa picks horizontal facing toward jungle_log");
  world.setBlock(cocoaPos, *cocoaPlaced, 3);
  world.setBlock(logPos, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(cocoaPos).isAir(),
          "cocoa breaks when jungle_log removed");

  // SweetBerryBush: slow + damage >= 0.003 + Fox/Bee immunity
  const Pos bushPos{8, 64, 18};
  world.rawSetBlock({8, 63, 18}, Blocks::GRASS_BLOCK.defaultState());
  world.rawSetBlock(bushPos, Blocks::SWEET_BERRY_BUSH.defaultState().with("age", "2"));
  auto z = createMob(world, "minecraft:pig");
  z->invulnerableTime = 0;
  z->setPos(bushPos.x + 0.5, bushPos.y, bushPos.z + 0.5);
  z->oldPosition = {bushPos.x + 0.4, static_cast<double>(bushPos.y),
                    bushPos.z + 0.5};
  const float hp0 = z->health();
  Blocks::SWEET_BERRY_BUSH.entityInside(world, bushPos, world.getBlock(bushPos),
                                        *z, collector, true);
  require(z->health() == hp0 - 1.0f,
          "moving mob in age=2 sweet_berry_bush takes 1.0 berry damage");

  auto stationary = std::make_shared<Mob>("minecraft:zombie");
  stationary->setPos(bushPos.x + 0.5, bushPos.y, bushPos.z + 0.5);
  stationary->oldPosition = stationary->position;
  Blocks::SWEET_BERRY_BUSH.entityInside(world, bushPos, world.getBlock(bushPos),
                                        *stationary, collector, true);
  require(stationary->health() == stationary->maxHealth(),
          "stationary mob in sweet_berry_bush takes no damage");

  auto fox = createMob(world, "minecraft:fox");
  fox->setPos(bushPos.x + 0.5, bushPos.y, bushPos.z + 0.5);
  fox->oldPosition = {bushPos.x + 0.3, static_cast<double>(bushPos.y),
                      bushPos.z + 0.5};
  Blocks::SWEET_BERRY_BUSH.entityInside(world, bushPos, world.getBlock(bushPos),
                                        *fox, collector, true);
  require(fox->health() == fox->maxHealth(),
          "fox is immune to sweet_berry_bush damage");

  auto bee = createMob(world, "minecraft:bee");
  bee->setPos(bushPos.x + 0.5, bushPos.y, bushPos.z + 0.5);
  bee->oldPosition = {bushPos.x + 0.3, static_cast<double>(bushPos.y),
                      bushPos.z + 0.5};
  Blocks::SWEET_BERRY_BUSH.entityInside(world, bushPos, world.getBlock(bushPos),
                                        *bee, collector, true);
  require(bee->health() == bee->maxHealth(),
          "bee is immune to sweet_berry_bush damage");

  // NetherWart + Stem + AttachedStem
  const Pos wartPos{10, 64, 18};
  world.rawSetBlock({10, 63, 18}, Blocks::SOUL_SAND.defaultState());
  require(Blocks::NETHER_WART
              .getStateForPlacement(world, makePlaceCtx(wartPos))
              .has_value(),
          "nether_wart places on soul_sand");
  world.rawSetBlock(wartPos, Blocks::NETHER_WART.defaultState());
  world.setBlock({10, 63, 18}, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(wartPos).isAir(), "nether_wart pops without soul_sand");

  const Pos stemPos{12, 64, 18};
  world.rawSetBlock({12, 63, 18}, Blocks::FARMLAND.defaultState());
  world.rawSetBlock({13, 64, 18}, Blocks::PUMPKIN.defaultState());
  world.rawSetBlock(stemPos,
                    Blocks::ATTACHED_PUMPKIN_STEM.defaultState().with("facing", "east"));
  world.setBlock({13, 64, 18}, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(stemPos).is(Blocks::PUMPKIN_STEM) &&
              world.getBlock(stemPos).getView("age") == "7",
          "attached_pumpkin_stem reverts to pumpkin_stem[age=7] when pumpkin broken");

  // Farmland & DirtPath: placement fallback, updateShape tick, fallOn trample
  const Pos fmTest{14, 63, 18};
  world.rawSetBlock({14, 64, 18}, Blocks::STONE.defaultState());
  auto fmFallback = Blocks::FARMLAND.getStateForPlacement(
      world, makePlaceCtx(fmTest));
  require(fmFallback && fmFallback->is(Blocks::DIRT),
          "farmland under solid stone places as dirt");
  world.rawSetBlock({14, 64, 18}, Blocks::AIR.defaultState());
  world.rawSetBlock(fmTest, Blocks::FARMLAND.defaultState());
  auto trampler = std::make_shared<Mob>("minecraft:zombie");
  trampler->setPos(fmTest.x + 0.5, fmTest.y + 15.0 / 16.0, fmTest.z + 0.5);
  world.addEntity(trampler);
  Blocks::FARMLAND.fallOn(world, fmTest, world.getBlock(fmTest), *trampler, 10.0);
  require(world.getBlock(fmTest).is(Blocks::DIRT) &&
              trampler->position.y >= fmTest.y + 1.0,
          "farmland fallOn tramples to dirt and pushes entity up");

  const Pos dpTest{16, 63, 18};
  world.rawSetBlock({16, 64, 18}, Blocks::OAK_FENCE_GATE.defaultState());
  require(Blocks::DIRT_PATH.canSurvive(world, dpTest,
                                       Blocks::DIRT_PATH.defaultState()),
          "dirt_path survives under fence_gate");
  world.rawSetBlock({16, 64, 18}, Blocks::STONE.defaultState());
  auto dpFallback = Blocks::DIRT_PATH.getStateForPlacement(
      world, makePlaceCtx(dpTest));
  require(dpFallback && dpFallback->is(Blocks::DIRT),
          "dirt_path under stone places as dirt");
  world.rawSetBlock({16, 64, 18}, Blocks::AIR.defaultState());
  world.rawSetBlock(dpTest, Blocks::DIRT_PATH.defaultState());
  world.setBlock({16, 64, 18}, Blocks::STONE.defaultState(), 3);
  world.tick(); // scheduled 1-tick turn to dirt
  require(world.getBlock(dpTest).is(Blocks::DIRT),
          "dirt_path turns to dirt on scheduled tick after solid placed above");
}

// ---------------------------------------------------------------------------
// Group 6: Aquatic & Growing Plants (18 blocks)
// ---------------------------------------------------------------------------
void testGroup6AquaticAndGrowingPlants() {
  World world;
  setupLoadedArea(world);
  EventRecorder events;
  events.attach(world);

  // Seagrass & TallSeagrass
  const Pos seaBot{2, 62, 24};
  const Pos seaLow{2, 63, 24};
  const Pos seaHigh{2, 64, 24};
  world.rawSetBlock(seaBot, Blocks::SAND.defaultState());
  world.rawSetBlock(seaLow, Blocks::AIR.defaultState());
  require(!Blocks::SEAGRASS.getStateForPlacement(world, makePlaceCtx(seaLow))
               .has_value(),
          "seagrass requires full water to place");
  world.rawSetBlock(seaLow, Blocks::WATER.defaultState());
  world.rawSetBlock(seaHigh, Blocks::WATER.defaultState());
  require(Blocks::SEAGRASS.getStateForPlacement(world, makePlaceCtx(seaLow))
              .has_value(),
          "seagrass places underwater on sand");
  auto tsg = Blocks::TALL_SEAGRASS.getStateForPlacement(
      world, makePlaceCtx(seaLow));
  require(tsg && tsg->getView("half") == "lower",
          "tall_seagrass places when 2 blocks of water available");
  world.setBlock(seaLow, *tsg, 11);
  Blocks::TALL_SEAGRASS.setPlacedBy(world, seaLow, *tsg);
  require(world.getBlock(seaHigh).is(Blocks::TALL_SEAGRASS) &&
              world.getBlock(seaHigh).getView("half") == "upper",
          "tall_seagrass setPlacedBy places upper half");
  Blocks::TALL_SEAGRASS.playerWillDestroy(world, seaHigh,
                                          world.getBlock(seaHigh), true);
  world.removeBlock(seaHigh);
  require(world.getBlock(seaLow).is(Blocks::WATER),
          "creative destroy of tall_seagrass upper restores water at lower");

  // Kelp & KelpPlant
  const Pos kelpBase{4, 62, 24};
  const Pos k1{4, 63, 24};
  const Pos k2{4, 64, 24};
  world.rawSetBlock(kelpBase, Blocks::SAND.defaultState());
  world.rawSetBlock(k1, Blocks::WATER.defaultState());
  world.rawSetBlock(k2, Blocks::WATER.defaultState());
  auto kp1 = Blocks::KELP.getStateForPlacement(world, makePlaceCtx(k1));
  require(kp1 && kp1->is(Blocks::KELP), "kelp places underwater on sand");
  world.setBlock(k1, *kp1, 3);
  world.setBlock(k2, Blocks::KELP.defaultState(), 3);
  require(world.getBlock(k1).is(Blocks::KELP_PLANT),
          "kelp converts to kelp_plant when kelp placed above");
  world.setBlock(k2, Blocks::WATER.defaultState(), 3);
  require(world.getBlock(k1).is(Blocks::KELP),
          "kelp_plant converts back to kelp head when kelp above removed");

  // CaveVines preserving berries + berry harvest
  const Pos cvCeil{6, 70, 24};
  const Pos cvTop{6, 69, 24};
  const Pos cvTip{6, 68, 24};
  world.rawSetBlock(cvCeil, Blocks::STONE.defaultState());
  world.setBlock(cvTop, Blocks::CAVE_VINES.defaultState().with("berries", "true"),
                 3);
  world.setBlock(cvTip, Blocks::CAVE_VINES.defaultState(), 3);
  require(world.getBlock(cvTop).is(Blocks::CAVE_VINES_PLANT) &&
              world.getBlock(cvTop).getView("berries") == "true",
          "cave_vines converts to cave_vines_plant preserving berries=true");

  clearItems(world);
  events.clear();
  BlockUseContext cvUse;
  require(world.getBlock(cvTop).block().useWithoutItem(
              world, cvTop, world.getBlock(cvTop), cvUse),
          "cave_vines_plant with berries harvests on useWithoutItem");
  require(world.getBlock(cvTop).getView("berries") == "false" &&
              countDroppedItems(world, "minecraft:glow_berries") == 1 &&
              events.blockChanges >= 1,
          "cave_vines harvest drops 1 glow_berries, clears berries, emits BlockChange");

  // WeepingVines & TwistingVines head <-> body conversion
  world.rawSetBlock({8, 70, 24}, Blocks::NETHERRACK.defaultState());
  world.setBlock({8, 69, 24}, Blocks::WEEPING_VINES.defaultState(), 3);
  world.setBlock({8, 68, 24}, Blocks::WEEPING_VINES.defaultState(), 3);
  require(world.getBlock({8, 69, 24}).is(Blocks::WEEPING_VINES_PLANT),
          "weeping_vines head->body on downward growth");
  world.rawSetBlock({10, 63, 24}, Blocks::NETHERRACK.defaultState());
  world.setBlock({10, 64, 24}, Blocks::TWISTING_VINES.defaultState(), 3);
  world.setBlock({10, 65, 24}, Blocks::TWISTING_VINES.defaultState(), 3);
  require(world.getBlock({10, 64, 24}).is(Blocks::TWISTING_VINES_PLANT),
          "twisting_vines head->body on upward growth");

  // VineBlock
  const Pos vineWall{12, 65, 23}; // north of {12, 65, 24}
  const Pos vinePos{12, 65, 24};
  world.rawSetBlock(vineWall, Blocks::STONE.defaultState());
  auto vState = Blocks::VINE.getStateForPlacement(
      world, makePlaceCtx(vinePos, Direction::North, false, nullptr, 180.0f, 0.0f));
  require(vState && vState->getView("north") == "true",
          "vine attaches to north sturdy wall");
  world.setBlock(vinePos, *vState, 3);
  world.setBlock(vineWall, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(vinePos).isAir(),
          "vine destroys to air when last face support removed");

  // Bamboo & BambooSapling + Cactus + SugarCane
  const Pos bamDirt{14, 63, 24};
  const Pos bam1{14, 64, 24};
  const Pos bam2{14, 65, 24};
  world.rawSetBlock(bamDirt, Blocks::GRASS_BLOCK.defaultState());
  auto bp1 = Blocks::BAMBOO.getStateForPlacement(world, makePlaceCtx(bam1));
  require(bp1 && bp1->is(Blocks::BAMBOO_SAPLING),
          "placing bamboo item on grass places bamboo_sapling");
  world.setBlock(bam1, *bp1, 3);
  auto bp2 = Blocks::BAMBOO.getStateForPlacement(world, makePlaceCtx(bam2));
  require(bp2 && bp2->is(Blocks::BAMBOO),
          "placing bamboo on bamboo_sapling places bamboo stalk");
  world.setBlock(bam2, *bp2, 3);
  require(world.getBlock(bam1).is(Blocks::BAMBOO),
          "bamboo_sapling converts to bamboo on updateShape");

  const Pos cacPos{16, 64, 24};
  world.rawSetBlock({16, 63, 24}, Blocks::SAND.defaultState());
  world.rawSetBlock(cacPos, Blocks::CACTUS.defaultState());
  auto cacPig = createMob(world, "minecraft:pig");
  cacPig->invulnerableTime = 0;
  StepBasedInsideBlockEffectApplier cacApplier;
  Blocks::CACTUS.entityInside(world, cacPos, world.getBlock(cacPos), *cacPig,
                              cacApplier, true);
  require(cacPig->health() == cacPig->maxHealth() - 1.0f,
          "cactus entityInside deals 1.0 damage");
  world.setBlock({17, 64, 24}, Blocks::STONE.defaultState(), 3);
  world.tick(); // scheduled 1-tick cactus break
  require(world.getBlock(cacPos).isAir(),
          "cactus breaks on scheduled tick after adjacent solid placed");

  const Pos canePos{18, 64, 24};
  world.rawSetBlock({18, 63, 24}, Blocks::SAND.defaultState());
  world.rawSetBlock({19, 63, 24}, Blocks::WATER.defaultState());
  require(Blocks::SUGAR_CANE.getStateForPlacement(world, makePlaceCtx(canePos))
              .has_value(),
          "sugar_cane places on sand beside water");
  world.rawSetBlock(canePos, Blocks::SUGAR_CANE.defaultState());
  world.rawSetBlock({19, 63, 24}, Blocks::AIR.defaultState());
  // Orthogonal shape update next to sugar_cane schedules 1-tick break without water
  world.setBlock({19, 64, 24}, Blocks::STONE.defaultState(), 3);
  world.tick();
  require(world.getBlock(canePos).isAir(),
          "sugar_cane breaks on scheduled tick after water removed and shape updated");
  world.rawSetBlock({19, 64, 24}, Blocks::AIR.defaultState());

  // ChorusPlant & ChorusFlower
  const Pos endPos{20, 63, 24};
  const Pos cpPos{20, 64, 24};
  const Pos cfPos{20, 65, 24};
  world.rawSetBlock(endPos, Blocks::END_STONE.defaultState());
  auto cpPlaced = Blocks::CHORUS_PLANT.getStateForPlacement(
      world, makePlaceCtx(cpPos));
  require(cpPlaced && cpPlaced->getView("down") == "true" &&
              cpPlaced->getView("up") == "false",
          "chorus_plant placement connects down to end_stone");
  world.setBlock(cpPos, *cpPlaced, 3);
  world.setBlock(cfPos, Blocks::CHORUS_FLOWER.defaultState(), 3);
  require(world.getBlock(cpPos).getView("up") == "true",
          "chorus_plant updateShape connects up to chorus_flower");
  world.setBlock(endPos, Blocks::AIR.defaultState(), 3);
  world.tick();
  require(world.getBlock(cpPos).isAir(),
          "chorus_plant collapses on tick 1 without support");
  world.tick();
  require(world.getBlock(cfPos).isAir(),
          "chorus_flower collapses on tick 2 after plant breaks");

  // SeaPickle: 1..4 + waterlogged + non-empty UP face
  const Pos spBase{22, 63, 24};
  const Pos spPos{22, 64, 24};
  world.rawSetBlock(spBase, Blocks::OAK_FENCE.defaultState());
  world.rawSetBlock(spPos, Blocks::AIR.defaultState());
  ItemStack pickleStack = itemStack(Items::SEA_PICKLE, 4);
  auto sp1 = Blocks::SEA_PICKLE.getStateForPlacement(
      world, makePlaceCtx(spPos, Direction::North, false, &pickleStack));
  require(sp1 && sp1->getView("pickles") == "1" &&
              sp1->getView("waterlogged") == "false",
          "sea_pickle places dry on fence top collision shape");
  world.setBlock(spPos, *sp1, 3);
  require(Blocks::SEA_PICKLE.canBeReplaced(
              world.getBlock(spPos),
              makePlaceCtx(spPos, Direction::North, false, &pickleStack)),
          "sea_pickle < 4 replaceable by sea_pickle");
  for (int cnt = 2; cnt <= 4; ++cnt) {
    auto spN = Blocks::SEA_PICKLE.getStateForPlacement(
        world, makePlaceCtx(spPos, Direction::North, false, &pickleStack));
    require(spN && spN->getView("pickles") == std::to_string(cnt) &&
                spN->getView("waterlogged") == "false",
            "sea_pickle increments 1..4 keeping waterlogged");
    world.setBlock(spPos, *spN, 3);
  }
  world.setBlock(spBase, Blocks::AIR.defaultState(), 3);
  require(world.getBlock(spPos).isAir(),
          "sea_pickle breaks when support below removed");
}

void testVanillaParityUpdateOrders() {
  // S3B-P0-7: GrowingPlantHeadBlock.performBonemeal places the new head FIRST
  // and lets updateShape convert the predecessor head into a body block.
  {
    World world;
    setupLoadedArea(world);
    const Pos base{4, 63, 4};
    const Pos head{4, 64, 4};
    const Pos next{4, 65, 4};
    world.rawSetBlock(base, Blocks::SAND.defaultState());
    world.rawSetBlock(head, Blocks::KELP.defaultState().with("age", "0"));
    world.rawSetBlock(next, Blocks::WATER.defaultState());

    std::vector<std::pair<Pos, const Block *>> writes;
    world.observers().blockUpdateObserver = [&](Pos p, const BlockState &s,
                                                int) {
      writes.emplace_back(p, &s.block());
    };
    require(Blocks::KELP.performBonemeal(world, head, world.getBlock(head)),
            "kelp bonemeal grows upward");
    require(writes.size() >= 2,
            "kelp bonemeal emits head placement then predecessor body update");
    require(writes[0].first == next && writes[0].second == &Blocks::KELP,
            "kelp bonemeal places new head first");
    require(writes[1].first == head && writes[1].second == &Blocks::KELP_PLANT,
            "kelp bonemeal converts old head to kelp_plant via updateShape");
    require(world.getBlock(head).is(Blocks::KELP_PLANT) &&
                world.getBlock(next).is(Blocks::KELP) &&
                world.getBlock(next).getView("age") == "1",
            "kelp final states after bonemeal match vanilla");

    // Twisting vines (grows Up in air).
    const Pos tvBase{8, 63, 4};
    const Pos tvHead{8, 64, 4};
    const Pos tvNext{8, 65, 4};
    world.rawSetBlock(tvBase, Blocks::STONE.defaultState());
    world.rawSetBlock(tvHead,
                      Blocks::TWISTING_VINES.defaultState().with("age", "0"));
    world.rawSetBlock(tvNext, Blocks::AIR.defaultState());
    world.rawSetBlock({8, 66, 4}, Blocks::STONE.defaultState());
    writes.clear();
    world.random.setSeed(777);
    require(Blocks::TWISTING_VINES.performBonemeal(world, tvHead,
                                                   world.getBlock(tvHead)),
            "twisting vines bonemeal grows");
    require(writes.size() >= 2 && writes[0].first == tvNext &&
                writes[0].second == &Blocks::TWISTING_VINES &&
                writes[1].first == tvHead &&
                writes[1].second == &Blocks::TWISTING_VINES_PLANT,
            "twisting vines places new head before predecessor converts to body");
  }

  // S3B-P0-8: Falling concrete powder installs powder first with normal
  // updates, then solidifies via ConcretePowderBlock.onLand using the captured
  // replaced state.
  {
    World world;
    setupLoadedArea(world);
    const Pos floor{12, 62, 4};
    const Pos waterCell{12, 63, 4};
    const Pos startCell{12, 66, 4};
    world.rawSetBlock(floor, Blocks::STONE.defaultState());
    world.rawSetBlock(waterCell, Blocks::WATER.defaultState());
    // Surround waterCell with stone so solidification depends on replaced state.
    world.rawSetBlock({13, 63, 4}, Blocks::STONE.defaultState());
    world.rawSetBlock({11, 63, 4}, Blocks::STONE.defaultState());
    world.rawSetBlock({12, 63, 5}, Blocks::STONE.defaultState());
    world.rawSetBlock({12, 63, 3}, Blocks::STONE.defaultState());

    auto *falling = FallingBlockEntity::fall(
        world, startCell, Blocks::WHITE_CONCRETE_POWDER.defaultState());
    require(falling != nullptr, "falling concrete powder spawned");

    std::vector<const Block *> landSequence;
    world.observers().blockUpdateObserver = [&](Pos p, const BlockState &s,
                                                int) {
      if (p == waterCell)
        landSequence.push_back(&s.block());
    };
    for (int t = 0; t < 40 && !falling->isRemoved(); ++t)
      world.tick();
    require(falling->isRemoved(), "falling concrete powder landed in water");
    require(world.getBlock(waterCell).is(Blocks::WHITE_CONCRETE),
            "concrete powder hardened into white_concrete on landing");
    require(landSequence.size() == 2 &&
                landSequence[0] == &Blocks::WHITE_CONCRETE_POWDER &&
                landSequence[1] == &Blocks::WHITE_CONCRETE,
            "falling concrete powder installs powder first then hardens in onLand");
  }

  // S3B-P0-10: BedBlock.setPlacedBy dispatches foot-side neighbor shape updates
  // after placing the head half so adjacent observers observe the assembled bed.
  {
    World world;
    setupLoadedArea(world);
    const Pos foot{16, 64, 4};
    const Pos head{16, 64, 3}; // facing north
    const Pos obsPos{15, 64, 4};
    world.rawSetBlock({16, 63, 4}, Blocks::STONE.defaultState());
    world.rawSetBlock({16, 63, 3}, Blocks::STONE.defaultState());
    world.rawSetBlock(obsPos,
                      Blocks::OBSERVER.defaultState().with("facing", "east"));

    const BlockState footState = Blocks::RED_BED.defaultState()
                                     .with("facing", "north")
                                     .with("part", "foot")
                                     .with("occupied", "false");
    world.setBlock(foot, footState, 26); // BedItem.placeBlock flag 26
    require(!world.hasScheduledTick(obsPos, Blocks::OBSERVER),
            "initial bed foot write with flag 26 does not prematurely trigger foot observer");
    Blocks::RED_BED.setPlacedBy(world, foot, footState);
    require(world.getBlock(head).is(Blocks::RED_BED) &&
                world.getBlock(head).getView("part") == "head",
            "bedSetPlacedBy installs bed head");
    require(world.hasScheduledTick(obsPos, Blocks::OBSERVER),
            "bedSetPlacedBy dispatches foot-side shape update triggering observer");
  }
}

void testS3BP1FloraAndWorldParity() {
  // S3B-P1-3: Ground-supported scaffolding (distance=0) must not prevent
  // natural leaves from decaying.
  {
    World world;
    setupLoadedArea(world);
    const Pos scPos{4, 64, 4};
    const Pos leafPos{5, 64, 4};
    world.rawSetBlock({4, 63, 4}, Blocks::STONE.defaultState());
    world.rawSetBlock(scPos, Blocks::SCAFFOLDING.defaultState()
                                 .with("distance", "0")
                                 .with("bottom", "false"));
    world.rawSetBlock(leafPos, Blocks::OAK_LEAVES.defaultState()
                                   .with("distance", "7")
                                   .with("persistent", "false"));
    Blocks::OAK_LEAVES.tick(world, leafPos, world.getBlock(leafPos),
                            world.random);
    require(world.getBlock(leafPos).getView("distance") == "7",
            "S3B-P1-3: scaffolding does not supply leaf distance");
  }

  // S3B-P1-4: Frosted ice evaporates to air in ultrawarm/evaporating worlds,
  // and turns into water in normal worlds.
  {
    World normalWorld;
    setupLoadedArea(normalWorld);
    const Pos icePos{4, 64, 4};
    normalWorld.rawSetBlock(icePos,
                            Blocks::FROSTED_ICE.defaultState().with("age", "3"));
    Blocks::FROSTED_ICE.neighborChanged(normalWorld, icePos,
                                        normalWorld.getBlock(icePos),
                                        Blocks::FROSTED_ICE, false);
    require(normalWorld.getBlock(icePos).is(Blocks::WATER),
            "S3B-P1-4: frosted ice melts into water in normal world");

    World dryWorld;
    setupLoadedArea(dryWorld);
    dryWorld.waterEvaporates = true;
    dryWorld.rawSetBlock(icePos,
                         Blocks::FROSTED_ICE.defaultState().with("age", "3"));
    Blocks::FROSTED_ICE.neighborChanged(dryWorld, icePos,
                                        dryWorld.getBlock(icePos),
                                        Blocks::FROSTED_ICE, false);
    require(dryWorld.getBlock(icePos).isAir(),
            "S3B-P1-4: frosted ice evaporates to air when waterEvaporates is true");
  }

  // S3B-P1-6: Mud drying via pointed dripstone lifts standing entities and
  // emits GameEventId::BlockChange.
  {
    World world;
    setupLoadedArea(world);
    const Pos mudPos{6, 67, 6};
    const Pos dripBlockPos{6, 66, 6};
    const Pos tipPos{6, 65, 6};
    world.rawSetBlock(mudPos, Blocks::MUD.defaultState());
    world.rawSetBlock(dripBlockPos, Blocks::DRIPSTONE_BLOCK.defaultState());
    world.rawSetBlock(tipPos, Blocks::POINTED_DRIPSTONE.defaultState()
                                  .with("vertical_direction", "down")
                                  .with("thickness", "tip"));
    auto mob = std::make_shared<Mob>("minecraft:pig");
    mob->setNoAi(true);
    mob->setPos(6.5, 67.0 + 14.0 / 16.0, 6.5);
    mob->onGround = true;
    world.addEntity(mob);

    bool blockChangeEmitted = false;
    world.observers().gameEventObserver = [&](GameEventId id, Vec3 evPos,
                                              const GameEventContext &ctx) {
      if (id == GameEventId::BlockChange &&
          static_cast<int>(evPos.x) == mudPos.x &&
          static_cast<int>(evPos.y) == mudPos.y &&
          static_cast<int>(evPos.z) == mudPos.z &&
          ctx.affectedState && ctx.affectedState->is(Blocks::CLAY)) {
        blockChangeEmitted = true;
      }
    };

    world.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 200 && !world.getBlock(mudPos).is(Blocks::CLAY); ++t)
      world.tick();
    require(world.getBlock(mudPos).is(Blocks::CLAY),
            "S3B-P1-6: pointed dripstone dries mud into clay");
    require(mob->position.y >= 68.0 - 1e-6,
            "S3B-P1-6: mud drying pushes standing entity up onto clay");
    require(blockChangeEmitted,
            "S3B-P1-6: mud drying emits BlockChange game event with clay state");
  }

  // S3B-P1-9: Saplings and grass/mycelium use darkened skylight (skyDarken).
  {
    World world;
    setupLoadedArea(world);
    world.enableLighting();
    for (int x = 6; x <= 12; ++x)
      for (int z = 6; z <= 12; ++z)
        world.rawSetBlock({x, 63, z}, Blocks::DIRT.defaultState());
    const Pos grassPos{8, 63, 8};
    const Pos saplingPos{11, 64, 8};
    world.rawSetBlock(grassPos, Blocks::GRASS_BLOCK.defaultState());
    world.rawSetBlock(saplingPos,
                      Blocks::OAK_SAPLING.defaultState().with("stage", "0"));
    flushLighting(world);

    // Night: raw sky light is 15, darkened brightness is 15 - 11 = 4 (< 9).
    world.setSkyDarken(11);
    world.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 30; ++t)
      world.tick();
    require(world.getBlock(saplingPos).is(Blocks::OAK_SAPLING) &&
                world.getBlock(saplingPos).getView("stage") == "0",
            "S3B-P1-9: sapling does not advance when darkened sky light < 9");
    for (Pos p : {Pos{7, 63, 8}, Pos{9, 63, 8}, Pos{8, 63, 7}, Pos{8, 63, 9}}) {
      require(world.getBlock(p).is(Blocks::DIRT),
              "S3B-P1-9: grass does not spread when darkened sky light < 9");
    }

    // Daytime: darkened brightness is 15 (>= 9); both sapling and grass advance.
    world.setSkyDarken(0);
    bool grassSpread = false;
    bool saplingAdvanced = false;
    for (int t = 0; t < 200 && (!grassSpread || !saplingAdvanced); ++t) {
      world.tick();
      const BlockState s = world.getBlock(saplingPos);
      if (!s.is(Blocks::OAK_SAPLING) || s.getView("stage") == "1")
        saplingAdvanced = true;
      for (int x = 7; x <= 9; ++x)
        for (int z = 7; z <= 9; ++z)
          if ((x != 8 || z != 8) &&
              world.getBlock({x, 63, z}).is(Blocks::GRASS_BLOCK))
            grassSpread = true;
    }
    require(saplingAdvanced,
            "S3B-P1-9: sapling advances once skyDarken restores brightness >= 9");
    require(grassSpread,
            "S3B-P1-9: grass spreads once skyDarken restores brightness >= 9");
  }

  // S3B-P1-10: Farmland drying via randomTick pushes standing entities up.
  {
    World world;
    setupLoadedArea(world);
    const Pos farmPos{12, 64, 12};
    world.rawSetBlock({12, 63, 12}, Blocks::STONE.defaultState());
    world.rawSetBlock(farmPos,
                      Blocks::FARMLAND.defaultState().with("moisture", "0"));
    auto mob = std::make_shared<Mob>("minecraft:pig");
    mob->setNoAi(true);
    mob->setPos(12.5, 64.0 + 15.0 / 16.0, 12.5);
    mob->onGround = true;
    world.addEntity(mob);

    world.rules.randomTickSpeed = 4096;
    for (int t = 0; t < 100 && !world.getBlock(farmPos).is(Blocks::DIRT); ++t)
      world.tick();
    require(world.getBlock(farmPos).is(Blocks::DIRT),
            "S3B-P1-10: dry farmland turns into dirt on random tick");
    require(mob->position.y >= 65.0 - 1e-6,
            "S3B-P1-10: random-tick farmland drying lifts standing entity to y+1");
  }
}

void testS3Batch3FloraParity() {
  // S3B-P2-2: CocoaBlock.getStateForPlacement uses orderedPlacementDirections(ctx),
  // promoting opposite(clickedFace) over raw player look direction.
  {
    World world;
    setupLoadedArea(world);
    const Pos target{6, 65, 17};
    const Pos southLog{6, 65, 18};
    const Pos eastLog{7, 65, 17};
    world.rawSetBlock(southLog, Blocks::JUNGLE_LOG.defaultState());
    world.rawSetBlock(eastLog, Blocks::JUNGLE_LOG.defaultState());

    BlockPlaceContext ctx;
    ctx.clickedPos = eastLog;
    ctx.targetPos = target;
    ctx.clickedFace = Direction::West;
    ctx.horizontalFacing = Direction::South;
    ctx.playerYaw = 0.0f; // raw look order puts South first
    ctx.playerPitch = 0.0f;
    const auto placed = Blocks::COCOA.getStateForPlacement(world, ctx);
    require(placed.has_value() && placed->getView("facing") == "east",
            "S3B-P2-2: cocoa placement promotes opposite(clickedFace) over look direction");
  }

  // S3B-P2-5: growingPlantHeadPos uses dimension build height instead of a
  // hardcoded 384-step cap and respects world.minY()..world.maxY().
  {
    auto verifyFullHeightVine = [](int minY, int maxY) {
      World w(minY, maxY);
      w.loadChunk(0, 0);
      const int x = 4, z = 4;
      w.rawSetBlock({x, minY, z}, Blocks::STONE.defaultState());
      for (int y = minY + 1; y <= maxY - 3; ++y) {
        w.rawSetBlock({x, y, z}, Blocks::TWISTING_VINES_PLANT.defaultState());
      }
      const Pos headPos{x, maxY - 2, z};
      const Pos topPos{x, maxY - 1, z};
      w.rawSetBlock(headPos,
                    Blocks::TWISTING_VINES.defaultState().with("age", "0"));
      w.rawSetBlock(topPos, Blocks::AIR.defaultState());

      const Pos bottomBody{x, minY + 1, z};
      require(Blocks::TWISTING_VINES_PLANT.isValidBonemealTarget(
                  w, bottomBody, w.getBlock(bottomBody)),
              "S3B-P2-5: twisting vine body reaches head across full build height");
      require(Blocks::TWISTING_VINES_PLANT.performBonemeal(
                  w, bottomBody, w.getBlock(bottomBody)),
              "S3B-P2-5: bonemeal from bottom body grows head to maxY - 1");
      require(w.getBlock(topPos).is(Blocks::TWISTING_VINES),
              "S3B-P2-5: head reaches top buildable block");
      require(!Blocks::TWISTING_VINES_PLANT.isValidBonemealTarget(
                  w, bottomBody, w.getBlock(bottomBody)),
              "S3B-P2-5: bonemeal stops at world maxY boundary");
    };

    verifyFullHeightVine(-64, 320);
    verifyFullHeightVine(0, 128);
    if constexpr (kMaxWorldHeight > 384) {
      verifyFullHeightVine(0, kMaxWorldHeight);
    }
  }
}

void testBatchR1Worker2FloraParity() {
  // S3B-P0-11: Survival double-plant playerWillDestroy evaluates loot while
  // both halves still exist in the world so shearing TALL_GRASS / LARGE_FERN
  // from either half yields the 2-item harvest.
  {
    World world;
    setupLoadedArea(world);
    const Pos base{4, 63, 4};
    const Pos low{4, 64, 4};
    const Pos high{4, 65, 4};
    world.rawSetBlock(base, Blocks::GRASS_BLOCK.defaultState());
    const ItemStack shears = itemStack("minecraft:shears", 1);

    auto testShearBothHalves = [&](const Block &plant,
                                   std::string_view expectedDrop) {
      for (const bool breakUpper : {false, true}) {
        world.rawSetBlock(low, plant.defaultState().with("half", "lower"));
        world.rawSetBlock(high, plant.defaultState().with("half", "upper"));
        clearItems(world);
        const Pos target = breakUpper ? high : low;
        plant.playerWillDestroy(world, target, world.getBlock(target), false,
                                shears);
        world.removeBlock(target);
        require(world.getBlock(low).isAir() && world.getBlock(high).isAir(),
                "S3B-P0-11: shearing double plant removes both halves");
        require(countDroppedItems(world, expectedDrop) == 2,
                "S3B-P0-11: shearing either half of tall_grass/large_fern yields 2 items");
      }
    };
    testShearBothHalves(Blocks::TALL_GRASS, "minecraft:short_grass");
    testShearBothHalves(Blocks::LARGE_FERN, "minecraft:fern");

    // Lower sunflower survival break drops exactly 1 sunflower in playerWillDestroy.
    world.rawSetBlock(low, Blocks::SUNFLOWER.defaultState().with("half", "lower"));
    world.rawSetBlock(high, Blocks::SUNFLOWER.defaultState().with("half", "upper"));
    clearItems(world);
    Blocks::SUNFLOWER.playerWillDestroy(world, low, world.getBlock(low), false,
                                        ItemStack{});
    world.removeBlock(low);
    require(world.getBlock(low).isAir() && world.getBlock(high).isAir() &&
                countDroppedItems(world, "minecraft:sunflower") == 1,
            "S3B-P0-11: survival breaking lower sunflower yields 1 sunflower");
  }

  // S3B-P1-22: Flowing lava invalidates adjacent cactus and blocks cactus
  // flower growth.
  {
    World world;
    setupLoadedArea(world);
    const Pos sandPos{8, 63, 8};
    const Pos cactusPos{8, 64, 8};
    const Pos abovePos{8, 65, 8};
    world.rawSetBlock(sandPos, Blocks::SAND.defaultState());
    world.rawSetBlock(cactusPos, Blocks::CACTUS.defaultState().with("age", "8"));
    require(Blocks::CACTUS.canSurvive(world, cactusPos,
                                      world.getBlock(cactusPos)),
            "S3B-P1-22: cactus survives on sand in clear air");

    world.rawSetBlock(cactusPos.relative(Direction::East),
                      Blocks::LAVA.defaultState().with("level", "1"));
    require(!Blocks::CACTUS.canSurvive(world, cactusPos,
                                       world.getBlock(cactusPos)),
            "S3B-P1-22: flowing lava beside cactus invalidates survival");

    // Clear lava beside cactus itself, place flowing lava beside abovePos so
    // cactus survives but flower growth at abovePos must be blocked.
    world.rawSetBlock(cactusPos.relative(Direction::East), airState());
    world.rawSetBlock(abovePos.relative(Direction::East),
                      Blocks::LAVA.defaultState().with("level", "2"));
    world.rules.randomTickSpeed = 4096;
    world.random.setSeed(77);
    for (int t = 0; t < 40; ++t) {
      world.rawSetBlock(cactusPos,
                        Blocks::CACTUS.defaultState().with("age", "8"));
      world.tick();
      require(!world.getBlock(abovePos).is(Blocks::CACTUS_FLOWER),
              "S3B-P1-22: flowing lava blocks cactus flower growth");
    }
  }
}

} // namespace

int main() {
  testGroup1FlowerPotBlock();
  testGroup1FlowersBushesDryVeg();
  testGroup2ClustersAndDoublePlants();
  testGroup3SaplingsAndLeaves();
  testGroup4MushroomsHangingResin();
  testGroup5CropsFarmlandDirtPath();
  testGroup6AquaticAndGrowingPlants();
  testVanillaParityUpdateOrders();
  testS3BP1FloraAndWorldParity();
  testS3Batch3FloraParity();
  testBatchR1Worker2FloraParity();
  std::cout << "blocks_clear_flora tests passed\n";
  return 0;
}
