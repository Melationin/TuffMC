#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"

namespace tuff::detail {
void cauldronReceiveDrip(World &world, Pos pos, const Fluid &fluid);
}

#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

World makeLoadedWorld(int minCx = -2, int maxCx = 9, int minCz = -2,
                      int maxCz = 9) {
  World world(-64, 320);
  for (int cx = minCx; cx <= maxCx; ++cx)
    for (int cz = minCz; cz <= maxCz; ++cz)
      world.loadChunk(cx, cz);
  return world;
}

void testCauldrons() {
  World world = makeLoadedWorld(0, 1, 0, 1);
  world.random.setSeed(101);
  const Pos p{4, 64, 4};

  // Floor for comparator & entity tests.
  world.setBlock(p.relative(Direction::Down), Blocks::STONE.defaultState(), 3);
  world.setBlock(p, Blocks::CAULDRON.defaultState(), 3);
  assert(Blocks::CAULDRON.getAnalogOutputSignal(
             world, p, world.getBlock(p), Direction::North) == 0);

  // Use water potion on empty cauldron -> water_cauldron[level=1], gives glass_bottle.
  {
    std::vector<ItemStack> inventory(9);
    ItemStack waterBottle =
        makePotionStack("minecraft:potion", "minecraft:water", 1);
    inventory[0] = waterBottle;
    bool consumeHeld = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &inventory[0];
    ctx.consumeHeldItem = &consumeHeld;
    ctx.selectedHotbarSlot = 0;
    ctx.getHotbarSlot = [&](int slot) { return inventory[slot]; };
    ctx.setHotbarSlot = [&](int slot, ItemStack s) {
      inventory[slot] = std::move(s);
    };
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).is(Blocks::WATER_CAULDRON));
    assert(world.getBlock(p).getView("level") == "1");
    assert(inventory[0].id() == "minecraft:glass_bottle");
    assert(!consumeHeld);
  }

  // Empty bucket on level=1 fails; glass_bottle fills water potion & empties cauldron.
  {
    ItemStack bucket = itemStack("minecraft:bucket", 1);
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &bucket;
    assert(!world.getBlock(p).block().useItemOn(world, p, world.getBlock(p),
                                                ctx));
    assert(world.getBlock(p).is(Blocks::WATER_CAULDRON));

    std::vector<ItemStack> inventory(9);
    inventory[0] = itemStack("minecraft:glass_bottle", 1);
    ctx.heldItem = &inventory[0];
    ctx.selectedHotbarSlot = 0;
    ctx.getHotbarSlot = [&](int slot) { return inventory[slot]; };
    ctx.setHotbarSlot = [&](int slot, ItemStack s) {
      inventory[slot] = std::move(s);
    };
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).is(Blocks::CAULDRON));
    assert(inventory[0].id() == "minecraft:potion");
    assert(potionIsWaterOnly(inventory[0]));
  }

  // Water bucket fills to level=3; dyed leather armor, banner, colored shulker wash 1 level each.
  {
    ItemStack waterBucket = itemStack("minecraft:water_bucket", 1);
    std::vector<ItemStack> inv(9);
    inv[0] = waterBucket;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &inv[0];
    ctx.selectedHotbarSlot = 0;
    ctx.getHotbarSlot = [&](int slot) { return inv[slot]; };
    ctx.setHotbarSlot = [&](int slot, ItemStack s) { inv[slot] = std::move(s); };
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).is(Blocks::WATER_CAULDRON));
    assert(world.getBlock(p).getView("level") == "3");
    assert(inv[0].id() == "minecraft:bucket");

    // 1) Dyed leather tunic: 3 -> 2
    ItemStack tunic = itemStack("minecraft:leather_chestplate", 1);
    auto tunicComp = std::make_shared<ItemComponentData>();
    tunicComp->set<ComponentId::DyedColor>(0xFF0000u);
    tunic.components = std::move(tunicComp);
    inv[1] = tunic;
    ctx.heldItem = &inv[1];
    ctx.selectedHotbarSlot = 1;
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(!inv[1].components || !inv[1].components->has(ComponentId::DyedColor));
    assert(world.getBlock(p).getView("level") == "2");

    // 2) Banner with 2 patterns: 2 -> 1, pops last layer
    ItemStack banner = itemStack("minecraft:white_banner", 1);
    std::vector<nbt::Tag> layers;
    nbt::Tag p1 = nbt::Tag::makeCompound();
    p1.put("pattern", nbt::Tag::makeString("minecraft:stripe_top"));
    p1.put("color", nbt::Tag::makeString("red"));
    nbt::Tag p2 = nbt::Tag::makeCompound();
    p2.put("pattern", nbt::Tag::makeString("minecraft:cross"));
    p2.put("color", nbt::Tag::makeString("blue"));
    layers.emplace_back(std::move(p1));
    layers.emplace_back(std::move(p2));
    auto bannerComp = std::make_shared<ItemComponentData>();
    bannerComp->setExtra("minecraft:banner_patterns",
        nbt::Tag::makeList(10, std::move(layers)));
    banner.components = std::move(bannerComp);
    inv[2] = banner;
    ctx.heldItem = &inv[2];
    ctx.selectedHotbarSlot = 2;
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).getView("level") == "1");
    assert(inv[2].components);
    const auto &remLayers =
        inv[2].components->getExtra("minecraft:banner_patterns")
            ->asList();
    assert(remLayers.size() == 1);
    assert(remLayers[0].get("color")->asString() == "red");

    // 3) Colored shulker box preserving containerItems: 1 -> empty cauldron
    ItemStack shulker = itemStack("minecraft:red_shulker_box", 1);
    auto shulkerComp = std::make_shared<ItemComponentData>();
    shulkerComp->getOrEmplace<ComponentId::Container>().push_back(itemStack("minecraft:diamond", 3));
    shulker.components = std::move(shulkerComp);
    inv[3] = shulker;
    ctx.heldItem = &inv[3];
    ctx.selectedHotbarSlot = 3;
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).is(Blocks::CAULDRON));
    assert(inv[3].id() == "minecraft:shulker_box");
    assert(inv[3].components && inv[3].components->get<ComponentId::Container>() && inv[3].components->get<ComponentId::Container>()->size() == 1);
    assert((*inv[3].components->get<ComponentId::Container>())[0].id() == "minecraft:diamond");
  }

  // Underwater blocks filling with lava/powder_snow bucket.
  {
    world.setBlock(p.relative(Direction::Up), Blocks::WATER.defaultState(), 3);
    std::vector<ItemStack> inv(9);
    inv[0] = itemStack("minecraft:lava_bucket", 1);
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &inv[0];
    ctx.selectedHotbarSlot = 0;
    ctx.getHotbarSlot = [&](int slot) { return inv[slot]; };
    ctx.setHotbarSlot = [&](int slot, ItemStack s) { inv[slot] = std::move(s); };
    assert(world.getBlock(p).block().useItemOn(world, p, world.getBlock(p), ctx));
    assert(world.getBlock(p).is(Blocks::CAULDRON));
    assert(inv[0].id() == "minecraft:lava_bucket");
    world.setBlock(p.relative(Direction::Up), Blocks::AIR.defaultState(), 3);
  }

  // Lava cauldron & powder_snow cauldron buckets + entityInside burning extinguish & lava hurt.
  {
    world.setBlock(p, Blocks::POWDER_SNOW_CAULDRON.defaultState().with("level", "2"),
                   3);
    auto pig = std::make_shared<Pig>();
    pig->setPos(p.x + 0.5, p.y + 0.3, p.z + 0.5);
    pig->igniteForTicks(100);
    assert(pig->isOnFire());
    StepBasedInsideBlockEffectApplier applier;
    applier.advanceStep(0);
    Blocks::POWDER_SNOW_CAULDRON.entityInside(world, p, world.getBlock(p), *pig,
                                              applier, true);
    applier.applyAndClear(*pig, world);
    assert(!pig->isOnFire());
    assert(world.getBlock(p).is(Blocks::WATER_CAULDRON));
    assert(world.getBlock(p).getView("level") == "1");

    // Lava cauldron hurts & ignites + clears freeze.
    world.setBlock(p, Blocks::LAVA_CAULDRON.defaultState(), 3);
    assert(Blocks::LAVA_CAULDRON.getAnalogOutputSignal(
               world, p, world.getBlock(p), Direction::North) == 3);
    pig->setTicksFrozen(50);
    const float hpBefore = pig->health();
    applier.advanceStep(0);
    Blocks::LAVA_CAULDRON.entityInside(world, p, world.getBlock(p), *pig,
                                       applier, true);
    applier.applyAndClear(*pig, world);
    assert(pig->ticksFrozen() == 0);
    assert(pig->isOnFire());
    assert(pig->health() < hpBefore);
  }

  // Dripstone fills cauldron via cauldronReceiveDrip and via cauldron tick.
  {
    world.setBlock(p, Blocks::CAULDRON.defaultState(), 3);
    detail::cauldronReceiveDrip(world, p, Fluids::lava());
    assert(world.getBlock(p).is(Blocks::LAVA_CAULDRON));

    world.setBlock(p, Blocks::CAULDRON.defaultState(), 3);
    const Pos tip{p.x, p.y + 3, p.z};
    const Pos root{p.x, p.y + 4, p.z};
    world.setBlock({p.x, p.y + 5, p.z}, Blocks::WATER.defaultState(), 2);
    world.setBlock(root, Blocks::DRIPSTONE_BLOCK.defaultState(), 2);
    world.setBlock(tip,
                   Blocks::POINTED_DRIPSTONE.defaultState()
                       .with("vertical_direction", "down")
                       .with("thickness", "tip")
                       .with("waterlogged", "false"),
                   2);
    Blocks::CAULDRON.tick(world, p, world.getBlock(p), world.random);
    assert(world.getBlock(p).is(Blocks::WATER_CAULDRON));
    assert(world.getBlock(p).getView("level") == "1");
    Blocks::WATER_CAULDRON.tick(world, p, world.getBlock(p), world.random);
    assert(world.getBlock(p).getView("level") == "2");
  }

  std::printf("  [PASS] testCauldrons\n");
}

void testBubbleColumnAndMagma() {
  World world = makeLoadedWorld(0, 2, 0, 2);
  const Pos base{20, 64, 20};
  const Pos w1{20, 65, 20};
  const Pos w2{20, 66, 20};

  // Water above magma_block schedules 20-tick check -> drag=true column.
  world.setBlock(base, Blocks::MAGMA_BLOCK.defaultState(), 3);
  world.setBlock(w1, Blocks::WATER.defaultState(), 3);
  world.setBlock(w2, Blocks::WATER.defaultState(), 3);
  assert(world.hasScheduledTick(w1, Blocks::WATER));
  for (int t = 0; t < 20; ++t)
    world.tick(true);
  assert(world.getBlock(w1).is(Blocks::BUBBLE_COLUMN));
  assert(world.getBlock(w1).getView("drag") == "true");
  assert(world.getBlock(w2).is(Blocks::BUBBLE_COLUMN));
  assert(world.getBlock(w2).getView("drag") == "true");

  // Swapping to soul_sand updates column in 5 ticks to drag=false.
  world.setBlock(base, Blocks::SOUL_SAND.defaultState(), 3);
  assert(world.hasScheduledTick(w1, Blocks::BUBBLE_COLUMN));
  for (int t = 0; t < 5; ++t)
    world.tick(true);
  assert(world.getBlock(w1).is(Blocks::BUBBLE_COLUMN));
  assert(world.getBlock(w1).getView("drag") == "false");
  assert(world.getBlock(w2).getView("drag") == "false");

  // Removing support reverts column to water in 5 ticks.
  world.setBlock(base, Blocks::STONE.defaultState(), 3);
  assert(!Blocks::BUBBLE_COLUMN.canSurvive(world, w1, world.getBlock(w1)));
  for (int t = 0; t < 5; ++t)
    world.tick(true);
  assert(world.getBlock(w1).is(Blocks::WATER));
  assert(world.getBlock(w2).is(Blocks::WATER));

  // MagmaBlock stepOn: hurts Pig, ignored when sneaking or fire-immune.
  world.setBlock(base, Blocks::MAGMA_BLOCK.defaultState(), 3);
  auto pig = std::make_shared<Pig>();
  pig->setPos(base.x + 0.5, base.y + 1.0, base.z + 0.5);
  const float beforeHp = pig->health();
  Blocks::MAGMA_BLOCK.stepOn(world, base, world.getBlock(base), *pig);
  assert(pig->health() == beforeHp - 1.0f);

  pig->hurtTime = 0;
  pig->invulnerableTime = 0;
  pig->setShiftKeyDown(true);
  const float sneakHp = pig->health();
  Blocks::MAGMA_BLOCK.stepOn(world, base, world.getBlock(base), *pig);
  assert(pig->health() == sneakHp);

  auto blaze = createEntityById(world, "minecraft:blaze",
                                {base.x + 0.5, base.y + 1.0, base.z + 0.5});
  assert(blaze);
  auto *blazeLiving = dynamic_cast<LivingEntity *>(blaze.get());
  assert(blazeLiving);
  const float blazeHp = blazeLiving->health();
  Blocks::MAGMA_BLOCK.stepOn(world, base, world.getBlock(base), *blaze);
  assert(blazeLiving->health() == blazeHp);

  std::printf("  [PASS] testBubbleColumnAndMagma\n");
}

void testPowderSnowIceAndSnowLayer() {
  World world = makeLoadedWorld(1, 3, 1, 3);

  // Powder snow: entityInside freezes & melts on burning entity; fallOn negates damage.
  {
    const Pos ps{30, 64, 30};
    world.setBlock(ps, Blocks::POWDER_SNOW.defaultState(), 3);
    auto pig = std::make_shared<Pig>();
    pig->setPos(ps.x + 0.5, ps.y + 0.2, ps.z + 0.5);
    StepBasedInsideBlockEffectApplier applier;
    applier.advanceStep(0);
    Blocks::POWDER_SNOW.entityInside(world, ps, world.getBlock(ps), *pig,
                                     applier, true);
    applier.applyAndClear(*pig, world);
    assert(pig->ticksFrozen() == 1);

    const float hpBeforeFall = pig->health();
    Blocks::POWDER_SNOW.fallOn(world, ps, world.getBlock(ps), *pig, 20.0);
    assert(pig->health() == hpBeforeFall);

    pig->igniteForTicks(60);
    applier.advanceStep(0);
    Blocks::POWDER_SNOW.entityInside(world, ps, world.getBlock(ps), *pig,
                                     applier, true);
    applier.applyAndClear(*pig, world);
    assert(world.getBlock(ps).isAir());
    assert(!pig->isOnFire());
  }

  // Ice: playerDestroy converts to water above stone; air in waterEvaporates; air above air.
  {
    const Pos icePos{34, 64, 34};
    world.setBlock(icePos.relative(Direction::Down),
                   Blocks::STONE.defaultState(), 3);
    world.setBlock(icePos, Blocks::AIR.defaultState(), 3);
    Blocks::ICE.playerDestroy(world, icePos, Blocks::ICE.defaultState());
    assert(world.getBlock(icePos).is(Blocks::WATER));

    world.setBlock(icePos.relative(Direction::Down),
                   Blocks::AIR.defaultState(), 3);
    world.setBlock(icePos, Blocks::AIR.defaultState(), 3);
    Blocks::ICE.playerDestroy(world, icePos, Blocks::ICE.defaultState());
    assert(world.getBlock(icePos).isAir());

    World netherWorld(netherDimensionType(), 100000, "minecraft:the_nether");
    netherWorld.loadChunk(icePos.x >> 4, icePos.z >> 4);
    netherWorld.setBlock(icePos.relative(Direction::Down),
                         Blocks::NETHERRACK.defaultState(), 3);
    netherWorld.setBlock(icePos, Blocks::STONE.defaultState(), 3);
    Blocks::ICE.playerDestroy(netherWorld, icePos, Blocks::ICE.defaultState());
    assert(netherWorld.getBlock(icePos).isAir());
  }

  // Snow layer: canSurvive tags, updateShape, stacking placement up to 8.
  {
    const Pos sp{38, 65, 38};
    world.setBlock(sp.relative(Direction::Down), Blocks::ICE.defaultState(), 3);
    assert(!Blocks::SNOW.canSurvive(world, sp, Blocks::SNOW.defaultState()));
    world.setBlock(sp.relative(Direction::Down),
                   Blocks::SOUL_SAND.defaultState(), 3);
    assert(Blocks::SNOW.canSurvive(world, sp, Blocks::SNOW.defaultState()));

    world.setBlock(sp.relative(Direction::Down), Blocks::STONE.defaultState(),
                   3);
    world.setBlock(sp, Blocks::SNOW.defaultState().with("layers", "2"), 3);

    ItemStack snowItem = itemStack("minecraft:snow", 1);
    BlockPlaceContext placeUp;
    placeUp.clickedPos = sp;
    placeUp.targetPos = sp;
    placeUp.clickedFace = Direction::Up;
    placeUp.replacingClickedOnBlock = true;
    placeUp.heldItem = &snowItem;
    assert(Blocks::SNOW.canBeReplaced(world.getBlock(sp), placeUp));
    auto next = Blocks::SNOW.getStateForPlacement(world, placeUp);
    assert(next && next->getView("layers") == "3");

    BlockPlaceContext placeSide = placeUp;
    placeSide.clickedFace = Direction::North;
    assert(!Blocks::SNOW.canBeReplaced(world.getBlock(sp), placeSide));

    const BlockState maxSnow = Blocks::SNOW.defaultState().with("layers", "8");
    assert(!Blocks::SNOW.canBeReplaced(maxSnow, placeUp));

    // Unsupported snow pops in updateShape.
    world.setBlock(sp.relative(Direction::Down), Blocks::AIR.defaultState(), 3);
    assert(world.getBlock(sp).isAir());
  }

  std::printf("  [PASS] testPowderSnowIceAndSnowLayer\n");
}

void testDripleavesAndDripstone() {
  World world = makeLoadedWorld(2, 5, 2, 5);

  // BigDripleaf: placement, stem conversion when stacked, tilt chain, redstone reset, projectile hit.
  {
    const Pos base{50, 64, 50};
    const Pos leaf1{50, 65, 50};
    const Pos leaf2{50, 66, 50};
    world.setBlock(base, Blocks::CLAY.defaultState(), 3);
    BlockPlaceContext ctx;
    ctx.targetPos = leaf1;
    ctx.horizontalFacing = Direction::South;
    auto s1 = Blocks::BIG_DRIPLEAF.getStateForPlacement(world, ctx);
    assert(s1 && s1->getView("facing") == "north");
    assert(Blocks::BIG_DRIPLEAF.canSurvive(world, leaf1, *s1));
    world.setBlock(leaf1, *s1, 3);

    // Placing second big_dripleaf on top turns leaf1 into big_dripleaf_stem!
    world.setBlock(leaf2, Blocks::BIG_DRIPLEAF.defaultState().with("facing", "north"), 3);
    assert(world.getBlock(leaf1).is(Blocks::BIG_DRIPLEAF_STEM));
    assert(Blocks::BIG_DRIPLEAF_STEM.canSurvive(world, leaf1,
                                                world.getBlock(leaf1)));

    // Tilt cycle on leaf2 via entityInside.
    auto pig = std::make_shared<Pig>();
    pig->onGround = true;
    pig->setPos(leaf2.x + 0.5, leaf2.y + 0.9375, leaf2.z + 0.5);
    StepBasedInsideBlockEffectApplier applier;
    applier.advanceStep(0);
    Blocks::BIG_DRIPLEAF.entityInside(world, leaf2, world.getBlock(leaf2), *pig,
                                      applier, true);
    applier.applyAndClear(*pig, world);
    assert(world.getBlock(leaf2).getView("tilt") == "unstable");
    for (int t = 0; t < 10; ++t)
      world.tick(true);
    assert(world.getBlock(leaf2).getView("tilt") == "partial");
    for (int t = 0; t < 10; ++t)
      world.tick(true);
    assert(world.getBlock(leaf2).getView("tilt") == "full");
    for (int t = 0; t < 100; ++t)
      world.tick(true);
    assert(world.getBlock(leaf2).getView("tilt") == "none");

    // Projectile hit immediately tilts to full.
    auto arrow = std::make_shared<Arrow>();
    BlockHitResult hit{true, leaf2, Direction::Up,
                       Vec3{leaf2.x + 0.5, leaf2.y + 0.9, leaf2.z + 0.5},
                       false};
    Blocks::BIG_DRIPLEAF.onProjectileHit(world, world.getBlock(leaf2), hit,
                                         *arrow);
    assert(world.getBlock(leaf2).getView("tilt") == "full");

    // Redstone power resets tilt to none.
    world.setBlock(leaf2.relative(Direction::East),
                   Blocks::REDSTONE_BLOCK.defaultState(), 3);
    assert(world.getBlock(leaf2).getView("tilt") == "none");
    world.setBlock(leaf2.relative(Direction::East), Blocks::AIR.defaultState(),
                   3);

    // Breaking top leaf pops stem in 1 tick.
    world.setBlock(leaf2, Blocks::AIR.defaultState(), 3);
    assert(world.hasScheduledTick(leaf1, Blocks::BIG_DRIPLEAF_STEM));
    world.tick(true);
    assert(world.getBlock(leaf1).isAir());
  }

  // SmallDripleaf: 2-block placement & updateShape / creative destroy.
  {
    const Pos base{56, 64, 56};
    const Pos lower{56, 65, 56};
    const Pos upper{56, 66, 56};
    world.setBlock(base, Blocks::STONE.defaultState(), 3);
    assert(!Blocks::SMALL_DRIPLEAF.canSurvive(
        world, lower, Blocks::SMALL_DRIPLEAF.defaultState()));
    world.setBlock(base, Blocks::CLAY.defaultState(), 3);
    assert(Blocks::SMALL_DRIPLEAF.canSurvive(
        world, lower, Blocks::SMALL_DRIPLEAF.defaultState()));

    BlockPlaceContext ctx;
    ctx.targetPos = lower;
    ctx.horizontalFacing = Direction::East;
    auto placed = Blocks::SMALL_DRIPLEAF.getStateForPlacement(world, ctx);
    assert(placed && placed->getView("half") == "lower");
    world.setBlock(lower, *placed, 3);
    Blocks::SMALL_DRIPLEAF.setPlacedBy(world, lower, *placed);
    assert(world.getBlock(upper).is(Blocks::SMALL_DRIPLEAF));
    assert(world.getBlock(upper).getView("half") == "upper");

    // Breaking upper in creative cleans lower.
    Blocks::SMALL_DRIPLEAF.playerWillDestroy(world, upper,
                                             world.getBlock(upper), true);
    world.removeBlock(upper);
    assert(world.getBlock(lower).isAir());
  }

  // PointedDripstone: placement thickness chain, tip_merge, falling stalactite, stalagmite damage.
  {
    const Pos ceil{62, 70, 62};
    const Pos d1{62, 69, 62};
    const Pos d2{62, 68, 62};
    const Pos d3{62, 67, 62};
    const Pos d4{62, 66, 62};
    world.setBlock(ceil, Blocks::STONE.defaultState(), 3);

    BlockPlaceContext pctx;
    pctx.playerPitch = -45.0f;
    pctx.targetPos = d1;
    auto s1 = Blocks::POINTED_DRIPSTONE.getStateForPlacement(world, pctx);
    assert(s1 && s1->getView("vertical_direction") == "down" &&
           s1->getView("thickness") == "tip");
    world.setBlock(d1, *s1, 3);

    pctx.targetPos = d2;
    auto s2 = Blocks::POINTED_DRIPSTONE.getStateForPlacement(world, pctx);
    assert(s2 && s2->getView("thickness") == "tip");
    world.setBlock(d2, *s2, 3);
    assert(world.getBlock(d1).getView("thickness") == "frustum");

    pctx.targetPos = d3;
    auto s3 = Blocks::POINTED_DRIPSTONE.getStateForPlacement(world, pctx);
    assert(s3 && s3->getView("thickness") == "tip");
    world.setBlock(d3, *s3, 3);
    assert(world.getBlock(d1).getView("thickness") == "base");
    assert(world.getBlock(d2).getView("thickness") == "frustum");

    pctx.targetPos = d4;
    auto s4 = Blocks::POINTED_DRIPSTONE.getStateForPlacement(world, pctx);
    assert(s4 && s4->getView("thickness") == "tip");
    world.setBlock(d4, *s4, 3);
    assert(world.getBlock(d1).getView("thickness") == "base");
    assert(world.getBlock(d2).getView("thickness") == "middle");
    assert(world.getBlock(d3).getView("thickness") == "frustum");

    // Removing ceiling schedules 2-tick fall -> spawns falling_block entities.
    world.setBlock(ceil, Blocks::AIR.defaultState(), 3);
    assert(world.hasScheduledTick(d1, Blocks::POINTED_DRIPSTONE));
    world.tick(true);
    world.tick(true);
    assert(world.getBlock(d1).isAir());
    assert(world.getBlock(d2).isAir());
    assert(world.getBlock(d3).isAir());
    assert(world.getBlock(d4).isAir());
    int fallingCount = 0;
    for (const auto &e : world.entities) {
      if (e && e->typeName() == "minecraft:falling_block")
        ++fallingCount;
    }
    assert(fallingCount == 4);

    // Stalagmite fall damage: (fallDistance + 2.5) * 2.
    const Pos floorPos{66, 64, 66};
    world.setBlock(floorPos, Blocks::STONE.defaultState(), 3);
    world.setBlock(floorPos.relative(Direction::Up),
                   Blocks::POINTED_DRIPSTONE.defaultState()
                       .with("vertical_direction", "up")
                       .with("thickness", "tip"),
                   3);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{66.5, 66.0, 66.5});
    player->creative = false;
    const float hp0 = player->health();
    Blocks::POINTED_DRIPSTONE.fallOn(
        world, floorPos.relative(Direction::Up),
        world.getBlock(floorPos.relative(Direction::Up)), *player, 4.0);
    // (4.0 + 2.5 - 3.0) * 2.0 = 7 damage (ceil/exact 7.0)
    assert(player->health() < hp0 - 4.0f);
  }

  std::printf("  [PASS] testDripleavesAndDripstone\n");
}

void testPortalAnchorAndDragonEgg() {
  // 1) EndPortalFrame 5x5 inward ring lights 3x3 EndPortal.
  {
    World world = makeLoadedWorld(4, 6, 4, 6);
    const int cx = 80, y = 64, cz = 80;
    auto placeFrame = [&](int dx, int dz, std::string_view facing, bool eye) {
      world.setBlock({cx + dx, y, cz + dz},
                     Blocks::END_PORTAL_FRAME.defaultState()
                         .with("facing", facing)
                         .with("eye", eye ? "true" : "false"),
                     2);
    };
    for (int d = -1; d <= 1; ++d) {
      placeFrame(d, -2, "south", true);
      placeFrame(d, 2, "north", d != 1); // leave one without eye
      placeFrame(-2, d, "east", true);
      placeFrame(2, d, "west", true);
    }
    world.setBlock({cx, y, cz}, Blocks::TORCH.defaultState(), 2);

    std::vector<ItemStack> inv(9);
    inv[0] = itemStack("minecraft:ender_eye", 2);
    bool consumeHeld = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &inv[0];
    ctx.consumeHeldItem = &consumeHeld;
    const Pos lastFrame{cx + 1, y, cz + 2};
    assert(Blocks::END_PORTAL_FRAME.useItemOn(
        world, lastFrame, world.getBlock(lastFrame), ctx));
    assert(consumeHeld);
    assert(world.getBlock(lastFrame).getView("eye") == "true");
    assert(Blocks::END_PORTAL_FRAME.getAnalogOutputSignal(
               world, lastFrame, world.getBlock(lastFrame), Direction::North) ==
           15);
    for (int dx = -1; dx <= 1; ++dx) {
      for (int dz = -1; dz <= 1; ++dz) {
        assert(world.getBlock({cx + dx, y, cz + dz}).is(Blocks::END_PORTAL));
      }
    }
  }

  // 2) RespawnAnchor charge & Nether respawn vs Overworld explosion.
  {
    World nether(netherDimensionType(), 100000, "minecraft:the_nether");
    nether.loadChunk(0, 0);
    const Pos anchorPos{10, 64, 10};
    nether.setBlock(anchorPos, Blocks::RESPAWN_ANCHOR.defaultState(), 3);
    ItemStack glowstone = itemStack("minecraft:glowstone", 5);
    bool consumeHeld = false;
    BlockUseContext itemCtx;
    itemCtx.creative = false;
    itemCtx.heldItem = &glowstone;
    itemCtx.consumeHeldItem = &consumeHeld;
    assert(Blocks::RESPAWN_ANCHOR.useItemOn(
        nether, anchorPos, nether.getBlock(anchorPos), itemCtx));
    assert(consumeHeld);
    assert(nether.getBlock(anchorPos).getView("charges") == "1");

    auto sp = std::make_shared<ServerPlayer>(nether, Vec3{10.5, 65.0, 10.5});
    BlockUseContext handCtx;
    handCtx.sourceEntity = sp.get();
    assert(Blocks::RESPAWN_ANCHOR.useWithoutItem(
        nether, anchorPos, nether.getBlock(anchorPos), handCtx));
    assert(sp->respawnPos && *sp->respawnPos == anchorPos);
    assert(sp->respawnDimensionId == "minecraft:the_nether");

    World overworld(overworldDimensionType(), 100000, "minecraft:overworld");
    overworld.loadChunk(0, 0);
    overworld.setBlock(anchorPos,
                       Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "1"),
                       3);
    overworld.setBlock(anchorPos.relative(Direction::East),
                       Blocks::DIRT.defaultState(), 3);
    BlockUseContext owCtx;
    assert(Blocks::RESPAWN_ANCHOR.useWithoutItem(
        overworld, anchorPos, overworld.getBlock(anchorPos), owCtx));
    assert(overworld.getBlock(anchorPos).isAir());
    assert(overworld.getBlock(anchorPos.relative(Direction::East)).isAir());
  }

  // 3) DragonEgg teleport & 5-tick fall delay.
  {
    World world = makeLoadedWorld(-2, 2, -2, 2);
    for (int x = -20; x <= 20; ++x)
      for (int z = -20; z <= 20; ++z)
        world.setBlock({x, 63, z}, Blocks::STONE.defaultState(), 2);
    const Pos eggPos{0, 64, 0};
    world.setBlock(eggPos, Blocks::DRAGON_EGG.defaultState(), 3);
    BlockUseContext ctx;
    assert(Blocks::DRAGON_EGG.useWithoutItem(world, eggPos,
                                             world.getBlock(eggPos), ctx));
    assert(world.getBlock(eggPos).isAir());
    int foundEggs = 0;
    for (int x = -16; x <= 16; ++x)
      for (int y = 56; y <= 72; ++y)
        for (int z = -16; z <= 16; ++z)
          if (world.getBlock({x, y, z}).is(Blocks::DRAGON_EGG))
            ++foundEggs;
    assert(foundEggs == 1);

    const Pos fallStart{10, 70, 10};
    world.setBlock(fallStart, Blocks::DRAGON_EGG.defaultState(), 3);
    assert(world.hasScheduledTick(fallStart, Blocks::DRAGON_EGG));
    for (int t = 0; t < 4; ++t)
      world.tick(true);
    assert(world.getBlock(fallStart).is(Blocks::DRAGON_EGG));
    world.tick(true);
    assert(world.getBlock(fallStart).isAir());
  }

  std::printf("  [PASS] testPortalAnchorAndDragonEgg\n");
}

void testMiscSpecialBlocks() {
  World world = makeLoadedWorld(6, 9, 6, 9);

  // Redstone ore: useItemOn lights it; stepOn lights it; randomTick clears it.
  {
    const Pos orePos{100, 64, 100};
    world.setBlock(orePos, Blocks::REDSTONE_ORE.defaultState(), 3);
    ItemStack stick = itemStack("minecraft:stick", 1);
    BlockUseContext ctx;
    ctx.heldItem = &stick;
    ctx.clickedFace = Direction::Up;
    assert(Blocks::REDSTONE_ORE.useItemOn(
        world, orePos, world.getBlock(orePos), ctx));
    assert(world.getBlock(orePos).getView("lit") == "true");

    // Placeable stone item passes (returns false) while still lighting deepslate ore.
    const Pos deepPos{102, 64, 102};
    world.setBlock(deepPos, Blocks::DEEPSLATE_REDSTONE_ORE.defaultState(), 3);
    ItemStack stoneItem = itemStack("minecraft:stone", 1);
    ctx.heldItem = &stoneItem;
    assert(!Blocks::DEEPSLATE_REDSTONE_ORE.useItemOn(
        world, deepPos, world.getBlock(deepPos), ctx));
    assert(world.getBlock(deepPos).getView("lit") == "true");

    struct LocalRandomTickAccess final : RandomTickAccess {
      explicit LocalRandomTickAccess(World &w) : w(w) {}
      World &w;
      BlockState getBlock(Pos pos) const override { return w.getBlock(pos); }
      std::optional<bool> isFullFluid(Pos) const override {
        return std::nullopt;
      }
      std::optional<bool> isWaterFluid(Pos) const override {
        return std::nullopt;
      }
      std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
        return std::nullopt;
      }
      std::optional<int> maxLocalRawBrightness(Pos) const override {
        return std::nullopt;
      }
      std::optional<bool> isSnowySetting(Pos) const override {
        return std::nullopt;
      }
      void setBlockAndUpdate(Pos pos, BlockState state) override {
        w.setBlock(pos, state, 3);
      }
      void setBlock(Pos pos, BlockState state, int flags) override {
        w.setBlock(pos, state, flags);
      }
      std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
        return std::nullopt;
      }
    };
    LocalRandomTickAccess access(world);
    Blocks::DEEPSLATE_REDSTONE_ORE.randomTick(
        access, deepPos, world.getBlock(deepPos), world.random);
    assert(world.getBlock(deepPos).getView("lit") == "false");
  }

  // Scaffolding: horizontal stability distance & collapse into falling_block.
  {
    const Pos ground{110, 63, 110};
    const Pos sc0{110, 64, 110};
    const Pos sc1{111, 64, 110};
    world.setBlock(ground, Blocks::STONE.defaultState(), 3);
    BlockPlaceContext pctx;
    pctx.targetPos = sc0;
    auto st0 = Blocks::SCAFFOLDING.getStateForPlacement(world, pctx);
    assert(st0 && st0->getView("distance") == "0" &&
           st0->getView("bottom") == "false");
    world.setBlock(sc0, *st0, 3);

    pctx.targetPos = sc1;
    auto st1 = Blocks::SCAFFOLDING.getStateForPlacement(world, pctx);
    assert(st1 && st1->getView("distance") == "1" &&
           st1->getView("bottom") == "true");
    world.setBlock(sc1, *st1, 3);

    const Pos farPos{117, 64, 110};
    assert(!Blocks::SCAFFOLDING.canSurvive(
        world, farPos, Blocks::SCAFFOLDING.defaultState()));
    world.setBlock(farPos,
                   Blocks::SCAFFOLDING.defaultState().with("distance", "7"), 3);
    world.tick(true);
    assert(world.getBlock(farPos).isAir());
    bool foundFalling = false;
    for (const auto &e : world.entities) {
      if (e && e->typeName() == "minecraft:falling_block")
        foundFalling = true;
    }
    assert(foundFalling);
  }

  // Light block: creative useWithoutItem cycles level 15 -> 0 -> 1, waterlogged placement.
  {
    const Pos lp{120, 64, 120};
    world.setBlock(lp, Blocks::WATER.defaultState(), 3);
    BlockPlaceContext pctx;
    pctx.targetPos = lp;
    auto lstate = Blocks::LIGHT.getStateForPlacement(world, pctx);
    assert(lstate && lstate->getView("waterlogged") == "true");
    world.setBlock(lp, *lstate, 3);

    BlockUseContext uctx;
    uctx.creative = false;
    assert(Blocks::LIGHT.useWithoutItem(world, lp, world.getBlock(lp), uctx));
    assert(world.getBlock(lp).getView("level") == "15");
    uctx.creative = true;
    uctx.permissionLevel = 2;
    assert(Blocks::LIGHT.useWithoutItem(world, lp, world.getBlock(lp), uctx));
    assert(world.getBlock(lp).getView("level") == "0");
    assert(Blocks::LIGHT.useWithoutItem(world, lp, world.getBlock(lp), uctx));
    assert(world.getBlock(lp).getView("level") == "1");
  }

  // Barrier: waterlogged placement.
  {
    const Pos bp{122, 64, 122};
    world.setBlock(bp, Blocks::WATER.defaultState(), 3);
    BlockPlaceContext pctx;
    pctx.targetPos = bp;
    auto bstate = Blocks::BARRIER.getStateForPlacement(world, pctx);
    assert(bstate && bstate->getView("waterlogged") == "true");
  }

  // End rod: clickedFace & opposite flip when placed onto existing same-facing end rod.
  {
    const Pos er1{124, 64, 124};
    const Pos er2{124, 65, 124};
    BlockPlaceContext pctx;
    pctx.targetPos = er1;
    pctx.clickedFace = Direction::Up;
    auto e1 = Blocks::END_ROD.getStateForPlacement(world, pctx);
    assert(e1 && e1->getView("facing") == "up");
    world.setBlock(er1, *e1, 3);

    pctx.targetPos = er2;
    pctx.clickedFace = Direction::Up;
    auto e2 = Blocks::END_ROD.getStateForPlacement(world, pctx);
    assert(e2 && e2->getView("facing") == "down");
  }

  // Infested deepslate: axis placement + Silverfish spawnAfterBreak without silk touch.
  {
    const Pos ip{126, 64, 126};
    BlockPlaceContext pctx;
    pctx.targetPos = ip;
    pctx.clickedFace = Direction::East;
    auto is = Blocks::INFESTED_DEEPSLATE.getStateForPlacement(world, pctx);
    assert(is && is->getView("axis") == "x");

    world.rules.mobDrops = true;
    ItemStack pick = itemStack("minecraft:diamond_pickaxe", 1);
    Blocks::INFESTED_DEEPSLATE.spawnAfterBreak(
        world, ip, Blocks::INFESTED_DEEPSLATE.defaultState(), pick, true);
    int silverfishCount = 0;
    for (const auto &e : world.entities) {
      if (e && e->typeName() == "minecraft:silverfish")
        ++silverfishCount;
    }
    assert(silverfishCount == 1);
  }

  // Sculk block: drops 1 XP when broken without silk touch.
  {
    const Pos sp{128, 64, 128};
    ItemStack emptyTool;
    Blocks::SCULK.spawnAfterBreak(world, sp, Blocks::SCULK.defaultState(),
                                  emptyTool, true);
    int xpTotal = 0;
    for (const auto &e : world.entities) {
      if (auto *orb = dynamic_cast<ExperienceOrb *>(e.get())) {
        if (orb->position.x >= sp.x && orb->position.x <= sp.x + 1 &&
            orb->position.z >= sp.z && orb->position.z <= sp.z + 1) {
          xpTotal += orb->xpValue;
        }
      }
    }
    assert(xpTotal == 1);
  }

  // Sculk vein: canSurvive & updateShape face stripping.
  {
    const Pos floor{130, 63, 130};
    const Pos veinPos{130, 64, 130};
    world.setBlock(floor, Blocks::STONE.defaultState(), 3);
    const BlockState veinDown =
        Blocks::SCULK_VEIN.defaultState().with("down", "true");
    assert(Blocks::SCULK_VEIN.canSurvive(world, veinPos, veinDown));
    assert(!Blocks::SCULK_VEIN.canSurvive(
        world, veinPos, Blocks::SCULK_VEIN.defaultState()));
    world.setBlock(veinPos, veinDown, 3);
    world.setBlock(floor, Blocks::AIR.defaultState(), 3);
    assert(world.getBlock(veinPos).isAir());
  }

  // TripwireHook + Tripwire basic hookup & playerWillDestroy slot exists.
  {
    assert(Blocks::TRIPWIRE.interactionBehaviours().playerWillDestroy !=
           nullptr);
    const Pos h1{136, 64, 136};
    const Pos w1{136, 64, 137};
    const Pos h2{136, 64, 138};
    world.setBlock(h1.relative(Direction::North), Blocks::STONE.defaultState(),
                   3);
    world.setBlock(h2.relative(Direction::South), Blocks::STONE.defaultState(),
                   3);
    world.setBlock(h1,
                   Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "south"),
                   3);
    world.setBlock(h2,
                   Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "north"),
                   3);
    world.setBlock(w1,
                   Blocks::TRIPWIRE.defaultState()
                       .with("north", "true")
                       .with("south", "true"),
                   3);
    assert(world.getBlock(h1).getView("attached") == "true");
    assert(world.getBlock(h2).getView("attached") == "true");
  }

  std::printf("  [PASS] testMiscSpecialBlocks\n");
}

void testS3P1EnvSpecialParity() {
  // S3A-P1-14: Redstone ore has no scheduled shutoff tick; stays lit under
  // randomTickSpeed=0 even after 600+ ticks.
  {
    assert(Blocks::REDSTONE_ORE.behaviours().tick == nullptr);
    assert(Blocks::DEEPSLATE_REDSTONE_ORE.behaviours().tick == nullptr);

    World world = makeLoadedWorld(0, 1, 0, 1);
    world.rules.randomTickSpeed = 0;
    const Pos orePos{4, 63, 4};
    world.rawSetBlock(orePos, Blocks::REDSTONE_ORE.defaultState());
    auto mob = std::make_shared<Mob>("minecraft:zombie");
    mob->setNoAi(true);
    mob->setPos(4.5, 64.0, 4.5);
    mob->onGround = true;
    world.addEntity(mob);
    Blocks::REDSTONE_ORE.stepOn(world, orePos, world.getBlock(orePos), *mob);
    assert(world.getBlock(orePos).getView("lit") == "true");
    for (int t = 0; t < 605; ++t)
      world.tick();
    assert(world.getBlock(orePos).getView("lit") == "true");
  }

  // S3B-P1-5: Falling stalactite sets hurtEntities only on tip / tip_merge.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos ceiling{8, 71, 8};
    const Pos segBase{8, 70, 8};
    const Pos segFrustum{8, 69, 8};
    const Pos segTip{8, 68, 8};
    world.rawSetBlock(ceiling, Blocks::STONE.defaultState());
    world.rawSetBlock(segBase, Blocks::POINTED_DRIPSTONE.defaultState()
                                   .with("vertical_direction", "down")
                                   .with("thickness", "base"));
    world.rawSetBlock(segFrustum, Blocks::POINTED_DRIPSTONE.defaultState()
                                      .with("vertical_direction", "down")
                                      .with("thickness", "frustum"));
    world.rawSetBlock(segTip, Blocks::POINTED_DRIPSTONE.defaultState()
                                  .with("vertical_direction", "down")
                                  .with("thickness", "tip"));
    world.setBlock(ceiling, Blocks::AIR.defaultState(), 3);
    for (int t = 0; t < 3; ++t)
      world.tick();
    int totalSegments = 0;
    int hurtingTips = 0;
    int nonHurtingUpper = 0;
    for (const auto &e : world.entities) {
      if (auto *fb = dynamic_cast<FallingBlockEntity *>(e.get())) {
        if (fb->blockState.is(Blocks::POINTED_DRIPSTONE)) {
          ++totalSegments;
          const std::string_view thick = fb->blockState.getView("thickness");
          if (thick == "tip" || thick == "tip_merge") {
            assert(fb->hurtEntities);
            ++hurtingTips;
          } else {
            assert(!fb->hurtEntities);
            ++nonHurtingUpper;
          }
        }
      }
    }
    assert(totalSegments == 3 && hurtingTips == 1 && nonHurtingUpper == 2);
  }

  // S3B-P1-13: Straight low walls raise their center post for wall_post_override.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos wLeft{14, 64, 14};
    const Pos wMid{15, 64, 14};
    const Pos wRight{16, 64, 14};
    world.setBlock(wLeft, Blocks::COBBLESTONE_WALL.defaultState(), 3);
    world.setBlock(wRight, Blocks::COBBLESTONE_WALL.defaultState(), 3);
    world.setBlock(wMid,
                   world.updateFromNeighbourShapes(
                       wMid, Blocks::COBBLESTONE_WALL.defaultState()),
                   3);
    assert(world.getBlock(wMid).getView("east") == "low");
    assert(world.getBlock(wMid).getView("west") == "low");
    assert(world.getBlock(wMid).getView("up") == "false");

    world.setBlock(wMid.relative(Direction::Up), Blocks::TORCH.defaultState(), 3);
    assert(world.getBlock(wMid).getView("up") == "true");

    world.setBlock(wMid.relative(Direction::Up), Blocks::AIR.defaultState(), 3);
    assert(world.getBlock(wMid).getView("up") == "false");

    world.setBlock(wMid.relative(Direction::Up),
                   Blocks::STONE_PRESSURE_PLATE.defaultState(), 3);
    assert(world.getBlock(wMid).getView("up") == "true");
  }

  // S3B-P1-14: Respawn anchor honors dimension().respawnAnchorWorks rather than
  // hardcoding the Nether ID.
  {
    DimensionTypeSpec safeCustom = overworldDimensionType();
    safeCustom.id = "custom:safe_anchor";
    safeCustom.respawnAnchorWorks = true;
    safeCustom.waterEvaporates = false;
    safeCustom.bedWorks = true;
    World safeWorld(safeCustom, 100000, "custom:safe_anchor");
    safeWorld.loadChunk(0, 0);
    const Pos anchorPos{6, 64, 6};
    safeWorld.setBlock(anchorPos,
                       Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "2"),
                       3);
    auto sp = std::make_shared<ServerPlayer>(safeWorld, Vec3{6.5, 65.0, 6.5});
    BlockUseContext ctx;
    ctx.sourceEntity = sp.get();
    assert(Blocks::RESPAWN_ANCHOR.useWithoutItem(
        safeWorld, anchorPos, safeWorld.getBlock(anchorPos), ctx));
    assert(safeWorld.getBlock(anchorPos).is(Blocks::RESPAWN_ANCHOR));
    assert(sp->respawnPos && *sp->respawnPos == anchorPos);

    DimensionTypeSpec unsafeNether = netherDimensionType();
    unsafeNether.respawnAnchorWorks = false;
    World unsafeWorld(unsafeNether, 100000, "minecraft:the_nether");
    unsafeWorld.loadChunk(0, 0);
    unsafeWorld.setBlock(
        anchorPos, Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "1"), 3);
    BlockUseContext boomCtx;
    assert(Blocks::RESPAWN_ANCHOR.useWithoutItem(
        unsafeWorld, anchorPos, unsafeWorld.getBlock(anchorPos), boomCtx));
    assert(unsafeWorld.getBlock(anchorPos).isAir());
  }

  // S3B-P1-17: Rails reject leaves as structural support (both flat placement
  // and ascending rail raised end).
  {
    World world = makeLoadedWorld(0, 2, 0, 2);
    const Pos leafFloor{20, 64, 20};
    const Pos railOverLeaf{20, 65, 20};
    world.rawSetBlock(leafFloor, Blocks::OAK_LEAVES.defaultState());
    assert(!Blocks::RAIL.canSurvive(world, railOverLeaf,
                                    Blocks::RAIL.defaultState()));

    const Pos stoneFloor{22, 64, 20};
    const Pos ascRail{22, 65, 20};
    const Pos eastLeaf{23, 65, 20};
    world.rawSetBlock(stoneFloor, Blocks::STONE.defaultState());
    assert(Blocks::RAIL.canSurvive(world, ascRail, Blocks::RAIL.defaultState()));
    world.rawSetBlock(eastLeaf, Blocks::OAK_LEAVES.defaultState());
    world.rawSetBlock(
        ascRail, Blocks::RAIL.defaultState().with("shape", "ascending_east"));
    Blocks::RAIL.neighborChanged(world, ascRail, world.getBlock(ascRail),
                                 Blocks::OAK_LEAVES, false);
    assert(world.getBlock(ascRail).isAir());
  }

  // S3B-P1-19: Small dripleaf accepts #minecraft:supports_vegetation under
  // source water (e.g. mud) and copies waterlogging from flowing water.
  {
    World world = makeLoadedWorld(0, 2, 0, 2);
    const Pos mudFloor{26, 64, 20};
    const Pos dripPos{26, 65, 20};
    world.rawSetBlock(mudFloor, Blocks::MUD.defaultState());
    world.rawSetBlock(dripPos, Blocks::WATER.defaultState());
    assert(Blocks::SMALL_DRIPLEAF.canSurvive(
        world, dripPos,
        Blocks::SMALL_DRIPLEAF.defaultState().with("half", "lower")));

    const Pos clayFloor{28, 64, 20};
    const Pos flowLower{28, 65, 20};
    const Pos flowUpper{28, 66, 20};
    world.rawSetBlock(clayFloor, Blocks::CLAY.defaultState());
    world.rawSetBlock(flowLower,
                      Blocks::WATER.defaultState().with("level", "1"));
    world.rawSetBlock(flowUpper,
                      Blocks::WATER.defaultState().with("level", "2"));
    BlockPlaceContext pctx;
    pctx.targetPos = flowLower;
    pctx.horizontalFacing = Direction::North;
    auto placed = Blocks::SMALL_DRIPLEAF.getStateForPlacement(world, pctx);
    assert(placed && placed->getView("waterlogged") == "true");
    world.setBlock(flowLower, *placed, 3);
    Blocks::SMALL_DRIPLEAF.setPlacedBy(world, flowLower, *placed);
    assert(world.getBlock(flowUpper).is(Blocks::SMALL_DRIPLEAF));
    assert(world.getBlock(flowUpper).getView("half") == "upper");
    assert(world.getBlock(flowUpper).getView("waterlogged") == "true");
  }

  std::printf("  [PASS] testS3P1EnvSpecialParity\n");
}

void testS3P2EnvSpecialParity() {
  // S3B-P2-3: Filling an EndPortalFrame calls Block.pushEntitiesUp before
  // writing eye=true, lifting non-spectator entities overlapping the added eye
  // collision volume [4..12, 13..16, 4..12] to pos.y + 1.0 while leaving
  // spectators and rim-only entities untouched.
  {
    World world = makeLoadedWorld(4, 6, 4, 6);
    const Pos framePos{80, 64, 80};
    world.setBlock(framePos,
                   Blocks::END_PORTAL_FRAME.defaultState()
                       .with("facing", "north")
                       .with("eye", "false"),
                   3);

    const double emptyTopY = static_cast<double>(framePos.y) + 13.0 / 16.0;
    const double fullTopY = static_cast<double>(framePos.y) + 1.0;

    auto pigCenter = std::make_shared<Pig>();
    pigCenter->setPos(framePos.x + 0.5, emptyTopY, framePos.z + 0.5);
    world.addEntity(pigCenter);

    auto spectator = std::make_shared<ServerPlayer>(
        world, Vec3{framePos.x + 0.5, emptyTopY, framePos.z + 0.5}, "Spec");
    spectator->spectator = true;
    world.addEntity(spectator);

    // ItemEntity width is 0.25 -> centered at +0.10 spans [-0.025, 0.225],
    // strictly outside the eye X/Z footprint [0.25, 0.75].
    auto rimItem = std::make_shared<ItemEntity>(
        world, Vec3{framePos.x + 0.1, emptyTopY, framePos.z + 0.1},
        itemStack("minecraft:stone", 1), Vec3{});
    world.addEntity(rimItem);

    ItemStack eye = itemStack("minecraft:ender_eye", 1);
    bool consumeHeld = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &eye;
    ctx.consumeHeldItem = &consumeHeld;

    const bool used = Blocks::END_PORTAL_FRAME.useItemOn(
        world, framePos, world.getBlock(framePos), ctx);
    assert(used);
    assert(world.getBlock(framePos).getView("eye") == "true");
    assert(std::abs(pigCenter->position.y - fullTopY) < 1.0e-6);
    assert(std::abs(spectator->position.y - emptyTopY) < 1.0e-6);
    assert(std::abs(rimItem->position.y - emptyTopY) < 1.0e-6);
    (void)used;
    (void)fullTopY;
  }

  std::printf("  [PASS] testS3P2EnvSpecialParity\n");
}

void testBatchR1Worker2EnvSpecialParity() {
  // S3A-R-P0-5: Comparator binds updateShape.
  assert(Blocks::COMPARATOR.behaviours().updateShape != nullptr);

  // S3A-R-P1-3: Adventure players (!mayBuild) cannot toggle wire, repeater, or comparator.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos wirePos{2, 64, 2};
    const Pos repPos{4, 64, 2};
    const Pos cmpPos{6, 64, 2};
    world.rawSetBlock({2, 63, 2}, Blocks::STONE.defaultState());
    world.rawSetBlock({4, 63, 2}, Blocks::STONE.defaultState());
    world.rawSetBlock({6, 63, 2}, Blocks::STONE.defaultState());
    world.rawSetBlock(wirePos, Blocks::REDSTONE_WIRE.defaultState());
    world.rawSetBlock(repPos, Blocks::REPEATER.defaultState());
    world.rawSetBlock(cmpPos, Blocks::COMPARATOR.defaultState());

    auto adv = std::make_shared<ServerPlayer>(world, Vec3{4.5, 65.0, 4.5}, "Adv");
    adv->creative = false;
    adv->adventure = true;
    adv->mayBuild = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.sourceEntity = adv.get();

    const BlockState wireBefore = world.getBlock(wirePos);
    const BlockState repBefore = world.getBlock(repPos);
    const BlockState cmpBefore = world.getBlock(cmpPos);
    const bool wireAdv =
        Blocks::REDSTONE_WIRE.useWithoutItem(world, wirePos, wireBefore, ctx);
    const bool repAdv =
        Blocks::REPEATER.useWithoutItem(world, repPos, repBefore, ctx);
    const bool cmpAdv =
        Blocks::COMPARATOR.useWithoutItem(world, cmpPos, cmpBefore, ctx);
    assert(!wireAdv && !repAdv && !cmpAdv);
    assert(world.getBlock(wirePos) == wireBefore);
    assert(world.getBlock(repPos) == repBefore);
    assert(world.getBlock(cmpPos) == cmpBefore);

    adv->mayBuild = true;
    const bool wireOk =
        Blocks::REDSTONE_WIRE.useWithoutItem(world, wirePos, wireBefore, ctx);
    const bool repOk =
        Blocks::REPEATER.useWithoutItem(world, repPos, repBefore, ctx);
    const bool cmpOk =
        Blocks::COMPARATOR.useWithoutItem(world, cmpPos, cmpBefore, ctx);
    assert(wireOk && repOk && cmpOk);
    assert(world.getBlock(repPos).getView("delay") == "2");
    assert(world.getBlock(cmpPos).getView("mode") == "subtract");
    (void)wireAdv;
    (void)repAdv;
    (void)cmpAdv;
    (void)wireOk;
    (void)repOk;
    (void)cmpOk;
  }

  // S3B-P1-21: 4-bite cake (X in [9,15]) blocks BOTH dripstone scheduling and cauldronTick.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos waterPos{10, 69, 10};
    const Pos rootPos{10, 68, 10};
    const Pos tipPos{10, 67, 10};
    const Pos cakePos{10, 66, 10};
    const Pos cauldPos{10, 64, 10};
    world.rawSetBlock(waterPos, Blocks::WATER.defaultState());
    world.rawSetBlock(rootPos, Blocks::DRIPSTONE_BLOCK.defaultState());
    world.rawSetBlock(tipPos, Blocks::POINTED_DRIPSTONE.defaultState()
                                  .with("vertical_direction", "down")
                                  .with("thickness", "tip"));
    world.rawSetBlock(cakePos, Blocks::CAKE.defaultState().with("bites", "4"));
    world.rawSetBlock(cauldPos, Blocks::CAULDRON.defaultState());

    world.rules.randomTickSpeed = 4096;
    world.random.setSeed(17);
    for (int t = 0; t < 30; ++t) {
      world.tick();
      assert(!world.hasScheduledTick(cauldPos, Blocks::CAULDRON));
    }
    Blocks::CAULDRON.tick(world, cauldPos, world.getBlock(cauldPos), world.random);
    assert(world.getBlock(cauldPos).is(Blocks::CAULDRON));

    // Removing the cake lets scheduling and execution succeed.
    world.rawSetBlock(cakePos, Blocks::AIR.defaultState());
    bool scheduled = false;
    for (int t = 0; t < 80 && !scheduled; ++t) {
      world.tick();
      scheduled = world.hasScheduledTick(cauldPos, Blocks::CAULDRON);
    }
    assert(scheduled);
    (void)scheduled;
  }

  // S3B-P1-23: Snow layer survives on leaves (full collision top face),
  // respects CANNOT_SUPPORT_SNOW_LAYER / SUPPORT_OVERRIDE_SNOW_LAYER.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos base{14, 64, 14};
    const Pos snowPos{14, 65, 14};
    const BlockState snow1 = Blocks::SNOW.defaultState();

    world.rawSetBlock(base, Blocks::OAK_LEAVES.defaultState());
    assert(Blocks::SNOW.canSurvive(world, snowPos, snow1));
    world.setBlock(snowPos, snow1, 3);
    assert(world.getBlock(snowPos).is(Blocks::SNOW));

    world.rawSetBlock(base, Blocks::ICE.defaultState());
    assert(!Blocks::SNOW.canSurvive(world, snowPos, snow1));
    world.rawSetBlock(base, Blocks::BARRIER.defaultState());
    assert(!Blocks::SNOW.canSurvive(world, snowPos, snow1));

    world.rawSetBlock(base, Blocks::HONEY_BLOCK.defaultState());
    assert(Blocks::SNOW.canSurvive(world, snowPos, snow1));
    world.rawSetBlock(base, Blocks::SOUL_SAND.defaultState());
    assert(Blocks::SNOW.canSurvive(world, snowPos, snow1));
    world.rawSetBlock(base, Blocks::SNOW.defaultState().with("layers", "8"));
    assert(Blocks::SNOW.canSurvive(world, snowPos, snow1));
  }

  // S3B-P1-25: Offhand single glass bottle on water cauldron replaces offhand
  // slot 40 directly even when main hand is empty and inventory is full.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos cauldPos{18, 64, 18};
    world.rawSetBlock(cauldPos, Blocks::WATER_CAULDRON.defaultState().with("level", "3"));

    std::array<ItemStack, 41> inv{};
    inv[40] = itemStack("minecraft:glass_bottle", 1);
    bool consumeHeld = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.selectedHotbarSlot = 0;
    ctx.heldItem = &inv[40];
    ctx.consumeHeldItem = &consumeHeld;
    ctx.getHotbarSlot = [&](int slot) -> ItemStack {
      return ((slot >= 0 && slot <= 8) || slot == 40) ? inv[slot] : ItemStack{};
    };
    ctx.setHotbarSlot = [&](int slot, ItemStack stack) {
      if ((slot >= 0 && slot <= 8) || slot == 40)
        inv[slot] = std::move(stack);
    };
    ctx.giveItem = [](const ItemStack &) { return false; }; // full inventory

    const bool used = cauldronUseItemOnHand(
        world, cauldPos, world.getBlock(cauldPos), ctx, true);
    assert(used);
    assert(!consumeHeld);
    assert(inv[0].empty());
    assert(inv[40].id() == "minecraft:potion" && potionIsWaterOnly(inv[40]));
    assert(world.getBlock(cauldPos).getView("level") == "2");
    int droppedItems = 0;
    for (const auto &e : world.entities) {
      if (e && !e->isRemoved() && e->typeName() == "minecraft:item")
        ++droppedItems;
    }
    assert(droppedItems == 0);
    (void)used;
    (void)droppedItems;
  }

  // S3B-P1-26: Level-7 composter consumes interaction without requesting held
  // item consumption; level < 7 requests consumption.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos compPos{22, 64, 22};
    const ItemStack hay = itemStack("minecraft:hay_block", 4);

    world.rawSetBlock(compPos, Blocks::COMPOSTER.defaultState().with("level", "7"));
    bool consumeHeld = false;
    BlockUseContext ctx;
    ctx.creative = false;
    ctx.heldItem = &hay;
    ctx.consumeHeldItem = &consumeHeld;
    const bool usedLv7 =
        Blocks::COMPOSTER.useItemOn(world, compPos, world.getBlock(compPos), ctx);
    assert(usedLv7);
    assert(!consumeHeld);
    assert(world.getBlock(compPos).getView("level") == "7");

    world.rawSetBlock(compPos, Blocks::COMPOSTER.defaultState().with("level", "0"));
    consumeHeld = false;
    const bool usedLv0 =
        Blocks::COMPOSTER.useItemOn(world, compPos, world.getBlock(compPos), ctx);
    assert(usedLv0);
    assert(consumeHeld);
    (void)usedLv7;
    (void)usedLv0;
  }

  // S3B-P1-28: Falling scaffolding waterlogs only in exact Fluids::water()
  // (source), NOT flowing water.
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    const Pos floor1{26, 63, 26};
    const Pos land1{26, 64, 26};
    world.rawSetBlock(floor1, Blocks::STONE.defaultState());
    world.rawSetBlock(land1, Blocks::WATER.defaultState().with("level", "1"));
    auto fbFlow = std::make_shared<FallingBlockEntity>(
        world, Vec3{26.5, 64.0, 26.5}, Blocks::SCAFFOLDING.defaultState());
    fbFlow->onGround = true;
    world.addEntity(fbFlow);
    world.tick();
    assert(world.getBlock(land1).is(Blocks::SCAFFOLDING));
    assert(world.getBlock(land1).getView("waterlogged") == "false");

    const Pos floor2{28, 63, 26};
    const Pos land2{28, 64, 26};
    world.rawSetBlock(floor2, Blocks::STONE.defaultState());
    world.rawSetBlock(land2, Blocks::WATER.defaultState());
    auto fbSrc = std::make_shared<FallingBlockEntity>(
        world, Vec3{28.5, 64.0, 26.5}, Blocks::SCAFFOLDING.defaultState());
    fbSrc->onGround = true;
    world.addEntity(fbSrc);
    world.tick();
    assert(world.getBlock(land2).is(Blocks::SCAFFOLDING));
    assert(world.getBlock(land2).getView("waterlogged") == "true");
  }

  // S3C-P1-25 (bed part): Bed bounce suppression checks isShiftKeyDown(),
  // NOT Pose::Crouching / isDiscrete().
  {
    World world = makeLoadedWorld(0, 1, 0, 1);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{30.5, 65.0, 30.5}, "Bed");
    player->setPose(Pose::Crouching);
    player->setShiftKeyDown(false);
    assert(player->isDiscrete());
    player->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::RED_BED.updateEntityMovementAfterFallOn(world, *player);
    assert(player->deltaMovement.y > 0.6);

    player->setShiftKeyDown(true);
    player->deltaMovement = {0.0, -1.0, 0.0};
    Blocks::RED_BED.updateEntityMovementAfterFallOn(world, *player);
    assert(player->deltaMovement.y == 0.0);
  }

  std::printf("  [PASS] testBatchR1Worker2EnvSpecialParity\n");
}

} // namespace

int main() {
  std::printf("Running blocks_clear_env_special_tests...\n");
  testCauldrons();
  testBubbleColumnAndMagma();
  testPowderSnowIceAndSnowLayer();
  testDripleavesAndDripstone();
  testPortalAnchorAndDragonEgg();
  testMiscSpecialBlocks();
  testS3P1EnvSpecialParity();
  testS3P2EnvSpecialParity();
  testBatchR1Worker2EnvSpecialParity();
  std::printf("All blocks_clear_env_special_tests passed.\n");
  return 0;
}
