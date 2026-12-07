// Batch 3 C1/C2 regression tests:
//   C1  ScheduledTickFn carries a Random&, and the dispatch passes the
//       ServerLevel.random equivalent (World::random) verbatim;
//   C2  the 14 new tick bindings, each asserted against 26.1 Java behaviour.
//
// Source of truth: net/minecraft/world/level/block/{BlockBehaviour,FrostedIceBlock,
// BubbleColumnBlock,GrowingPlantBlock,ScaffoldingBlock,BigDripleafBlock,
// BigDripleafStemBlock,FrogspawnBlock,CactusBlock,SugarCaneBlock,FarmlandBlock,
// CoralBlock,DirtPathBlock,HangingMossBlock,LightningRodBlock,TripWireHookBlock}.java
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <utility>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace tuff;

namespace {

// 测试用：确保该坐标所在区块已加载，然后写入方块。
// `World::setBlock` 对未加载区块返回 false 且不写入（与 `Level.setBlock` 一致），
// 因此夹具必须先加载目标区块，否则所有断言都会读到空气。
void put(World &world, Pos pos, const BlockState &state) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.setBlock(pos, state, 0);
}

void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "FAILED: " << message << '\n';
    std::abort();
  }
}

// ---------------------------------------------------------------------------
// C1: the Random& handed to a scheduled tick must be the world random source.
// ---------------------------------------------------------------------------
// FrostedIceBlock.tick is one of the three 26.1 tick overrides that really
// consume RandomSource:
//   if (random.nextInt(3) == 0 || fewerNeighborsThan(level, pos, 4)) { ... }
//   ...
//   level.scheduleTick(pos, this, 20 + random.nextInt(21));
// With six frosted-ice neighbours the fewerNeighborsThan(..., 4) term is false,
// so the very first nextInt(3) decides whether the block melts and the trailing
// nextInt(21) decides the re-schedule delay. Both must come from World::random.
void testFrostedIceTickUsesWorldRandom() {
  const Pos pos{4, 70, 4};
  const auto placeFrostedIceRing = [&pos](World &world) {
    put(world, pos, Blocks::FROSTED_ICE.defaultState().with("age", "0"));
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      put(world, pos.relative(d), Blocks::FROSTED_ICE.defaultState());
    }
  };
  // (a) The tick must actually advance World::random.
  const auto probe = [&](std::int64_t seed, bool dispatch) {
    World world;
    world.setSeed(seed);
    world.loadChunk(0, 0);
    world.random.setSeed(seed);
    placeFrostedIceRing(world);
    if (dispatch)
      Blocks::FROSTED_ICE.tick(world, pos, world.getBlock(pos), world.random);
    return world.random.nextInt();
  };
  bool advanced = false;
  for (std::int64_t seed = 1; seed <= 16; ++seed) {
    if (probe(seed, true) != probe(seed, false))
      advanced = true;
  }
  require(advanced,
          "FrostedIceBlock.tick must advance World::random (C1 random source)");

  // (b) The consumed sequence must be exactly the vanilla one: nextInt(3) for
  // the melt roll, then nextInt(21) for the re-schedule delay.
  for (std::int64_t seed = 100; seed < 108; ++seed) {
    World a;
    a.setSeed(seed);
    a.loadChunk(0, 0);
    a.random.setSeed(seed);
    placeFrostedIceRing(a);
    Blocks::FROSTED_ICE.tick(a, pos, a.getBlock(pos), a.random);
    const auto ticksAfterA = a.scheduledTicks();

    World b;
    b.setSeed(seed);
    b.loadChunk(0, 0);
    b.random.setSeed(seed);
    placeFrostedIceRing(b);
    const int meltRoll = b.random.nextInt(3);
    if (meltRoll != 0) {
      const int delay = 20 + b.random.nextInt(21);
      b.scheduleTick(pos, Blocks::FROSTED_ICE, delay);
      require(!ticksAfterA.empty(),
              "frosted ice re-schedules itself when it does not melt");
      require(ticksAfterA.front().trigger == b.scheduledTicks().front().trigger,
              "FrostedIce tick consumes exactly World::random's sequence");
    }
  }
}

// ---------------------------------------------------------------------------
// C1: every pre-existing binding survived the signature change.
// ---------------------------------------------------------------------------
void testTickSlotSignatures() {
  for (const Block *block :
       {&Blocks::OBSERVER, &Blocks::REDSTONE_TORCH, &Blocks::REDSTONE_WALL_TORCH,
        &Blocks::REPEATER, &Blocks::COMPARATOR, &Blocks::TARGET,
        &Blocks::TRIPWIRE, &Blocks::REDSTONE_LAMP,
        &Blocks::BARREL, &Blocks::DISPENSER, &Blocks::DROPPER,
        &Blocks::COMPOSTER, &Blocks::FIRE, &Blocks::CHORUS_PLANT,
        &Blocks::FROSTED_ICE, &Blocks::RAIL, &Blocks::POWERED_RAIL,
        &Blocks::DETECTOR_RAIL, &Blocks::ACTIVATOR_RAIL}) {
    require(block->behaviours().tick != nullptr,
            "pre-existing tick binding must survive the Random& change");
  }
  require(Blocks::REDSTONE_ORE.behaviours().tick == nullptr &&
              Blocks::DEEPSLATE_REDSTONE_ORE.behaviours().tick == nullptr,
          "redstone ore extinguishes via randomTick only, not scheduled tick");
  require(Blocks::STONE_PRESSURE_PLATE.behaviours().tick != nullptr,
          "pressure plate tick binding (family bound)");
  require(Blocks::STONE_BUTTON.behaviours().tick != nullptr,
          "button tick binding (family bound)");
  require(Blocks::SAND.behaviours().tick != nullptr,
          "falling block tick binding (family bound)");
  require(Blocks::STONE.behaviours().tick == nullptr,
          "stone must not gain a tick slot");
}

// ---------------------------------------------------------------------------
// C2: the new bindings are present, and the blocked ones stay absent.
// ---------------------------------------------------------------------------
void testNewTickBindingsPresent() {
  for (const Block *block :
       {&Blocks::BUBBLE_COLUMN, &Blocks::KELP, &Blocks::KELP_PLANT,
        &Blocks::SCAFFOLDING, &Blocks::BIG_DRIPLEAF,
        &Blocks::BIG_DRIPLEAF_STEM, &Blocks::FROGSPAWN, &Blocks::CACTUS,
        &Blocks::SUGAR_CANE, &Blocks::FARMLAND, &Blocks::TUBE_CORAL_BLOCK,
        &Blocks::TUBE_CORAL, &Blocks::TUBE_CORAL_FAN,
        &Blocks::TUBE_CORAL_WALL_FAN, &Blocks::DIRT_PATH,
        &Blocks::PALE_HANGING_MOSS, &Blocks::LIGHTNING_ROD,
        &Blocks::EXPOSED_LIGHTNING_ROD, &Blocks::WEATHERED_LIGHTNING_ROD,
        &Blocks::OXIDIZED_LIGHTNING_ROD, &Blocks::TRIPWIRE_HOOK}) {
    require(block->behaviours().tick != nullptr, "C2 tick binding must exist");
  }
  // Dead coral has no tick override in 26.1: the tick lives on CoralBlock and
  // on the three live plant classes only.
  require(Blocks::DEAD_TUBE_CORAL.behaviours().tick == nullptr,
          "dead coral must not tick");
  require(Blocks::DEAD_TUBE_CORAL_BLOCK.behaviours().tick == nullptr,
          "dead coral block must not tick");
  // Still blocked on unbuilt mechanisms: the slot must stay empty rather than
  // being filled with a hollow implementation.
  require(Blocks::LECTERN.behaviours().tick != nullptr,
          "lectern binds LecternBlock.tick for 2-tick pulse reset");
  require(Blocks::CREAKING_HEART.behaviours().tick != nullptr,
          "creaking_heart binds CreakingHeartBlock.tick");
  require(Blocks::CHEST.behaviours().tick != nullptr,
          "chest binds recheckOpen tick");
  for (const Block *block :
       {&Blocks::ENDER_CHEST, &Blocks::SCULK_VEIN, &Blocks::TURTLE_EGG}) {
    require(block->behaviours().tick == nullptr,
            "blocked block keeps an empty tick slot");
  }
  // TestBlock.tick：1 刻后 reset() 把 powered 归零（TestBlock.java）。
  require(Blocks::TEST_BLOCK.behaviours().tick != nullptr,
          "test block binds TestBlock.tick");
  require(Blocks::TEST_BLOCK.behaviours().neighborChanged != nullptr,
          "test block binds TestBlock.neighborChanged");
  // CommandBlock.tick（脉冲/循环/链式共用）已实现，三个方块都必须绑定。
  for (const Block *block :
       {&Blocks::COMMAND_BLOCK, &Blocks::REPEATING_COMMAND_BLOCK,
        &Blocks::CHAIN_COMMAND_BLOCK}) {
    require(block->behaviours().tick != nullptr,
            "command block binds CommandBlock.tick");
    require(block->behaviours().neighborChanged != nullptr,
            "command block binds CommandBlock.neighborChanged");
  }
  require(Blocks::CRAFTER.behaviours().tick != nullptr,
          "crafter binds autocraft tick");
  for (const Block *block :
       {&Blocks::SCULK_SENSOR, &Blocks::CALIBRATED_SCULK_SENSOR,
        &Blocks::SCULK_SHRIEKER, &Blocks::SCULK_CATALYST}) {
    require(block->behaviours().tick != nullptr,
            "sculk active/bloom blocks bind tick");
  }
  // 眼花在本轮实现：26.1 EyeblossomBlock.tick 与 randomTick 共用 tryChangingState，
  // 两者都必须有真实槽位（不再是空占位）。
  for (const Block *block :
       {&Blocks::OPEN_EYEBLOSSOM, &Blocks::CLOSED_EYEBLOSSOM}) {
    require(block->behaviours().tick != nullptr &&
                block->behaviours().randomTick != nullptr,
            "eyeblossom binds both tick and randomTick");
  }
}

// ---------------------------------------------------------------------------
// ScaffoldingBlock.tick: recompute DISTANCE/BOTTOM; DISTANCE 7 collapses.
// ---------------------------------------------------------------------------
void testScaffoldingTickCollapses() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 90, 8};
  put(world, pos, Blocks::SCAFFOLDING.defaultState());
  require(world.getBlock(pos).is(Blocks::SCAFFOLDING), "scaffolding placed");
  Blocks::SCAFFOLDING.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).isAir(),
          "suspended scaffolding collapses on its scheduled tick");

  const Pos grounded{4, 70, 4};
  put(world, grounded.relative(Direction::Down), Blocks::STONE.defaultState());
  put(world, grounded, Blocks::SCAFFOLDING.defaultState());
  Blocks::SCAFFOLDING.tick(world, grounded, world.getBlock(grounded),
                           world.random);
  require(world.getBlock(grounded).is(Blocks::SCAFFOLDING),
          "grounded scaffolding survives its scheduled tick");
  require(world.getBlock(grounded).getView("distance") == "0",
          "grounded scaffolding distance becomes 0");
}

// FarmlandBlock.tick: a solid, non-maintaining block above turns it to dirt.
void testFarmlandTickTurnsToDirt() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{2, 64, 2};
  put(world, pos, Blocks::FARMLAND.defaultState());
  put(world, pos.relative(Direction::Up), Blocks::STONE.defaultState());
  Blocks::FARMLAND.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::DIRT),
          "farmland under a solid block turns to dirt on tick");

  const Pos open{6, 64, 6};
  put(world, open, Blocks::FARMLAND.defaultState());
  put(world, open.relative(Direction::Up), Blocks::AIR.defaultState());
  Blocks::FARMLAND.tick(world, open, world.getBlock(open), world.random);
  require(world.getBlock(open).is(Blocks::FARMLAND),
          "farmland under air survives the shape tick");
}

// DirtPathBlock.tick: unconditional turnToDirt.
void testDirtPathTickTurnsToDirt() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{3, 64, 3};
  put(world, pos, Blocks::DIRT_PATH.defaultState());
  Blocks::DIRT_PATH.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::DIRT),
          "dirt path turns to dirt on tick");
}

// CactusBlock.tick / SugarCaneBlock.tick: canSurvive failure destroys.
void testCactusAndSugarCaneTicks() {
  World world;
  world.loadChunk(0, 0);
  const Pos cactus{10, 72, 10};
  put(world, cactus, Blocks::CACTUS.defaultState());
  Blocks::CACTUS.tick(world, cactus, world.getBlock(cactus), world.random);
  require(world.getBlock(cactus).isAir(),
          "floating cactus is destroyed by its tick");

  const Pos grounded{12, 70, 12};
  put(world, grounded.relative(Direction::Down), Blocks::SAND.defaultState());
  put(world, grounded, Blocks::CACTUS.defaultState());
  Blocks::CACTUS.tick(world, grounded, world.getBlock(grounded), world.random);
  require(world.getBlock(grounded).is(Blocks::CACTUS),
          "cactus on sand survives its tick");

  const Pos cane{20, 72, 20};
  put(world, cane, Blocks::SUGAR_CANE.defaultState());
  Blocks::SUGAR_CANE.tick(world, cane, world.getBlock(cane), world.random);
  require(world.getBlock(cane).isAir(), "floating sugar cane is destroyed");

  const Pos caneOk{22, 70, 22};
  put(world, caneOk.relative(Direction::Down), Blocks::DIRT.defaultState());
  put(world, caneOk.relative(Direction::Down).relative(Direction::West),
                 Blocks::WATER.defaultState());
  put(world, caneOk, Blocks::SUGAR_CANE.defaultState());
  Blocks::SUGAR_CANE.tick(world, caneOk, world.getBlock(caneOk), world.random);
  require(world.getBlock(caneOk).is(Blocks::SUGAR_CANE),
          "sugar cane next to water survives its tick");
}

// CoralBlock.tick + the three live coral plant classes.
void testCoralTicksBecomeDead() {
  World world;
  world.loadChunk(0, 0);
  const Pos block{30, 60, 30};
  put(world, block, Blocks::TUBE_CORAL_BLOCK.defaultState());
  Blocks::TUBE_CORAL_BLOCK.tick(world, block, world.getBlock(block),
                                world.random);
  require(world.getBlock(block).is(Blocks::DEAD_TUBE_CORAL_BLOCK),
          "coral block without water dies on tick");

  const Pos wet{34, 60, 34};
  put(world, wet, Blocks::TUBE_CORAL_BLOCK.defaultState());
  put(world, wet.relative(Direction::Up), Blocks::WATER.defaultState());
  Blocks::TUBE_CORAL_BLOCK.tick(world, wet, world.getBlock(wet), world.random);
  require(world.getBlock(wet).is(Blocks::TUBE_CORAL_BLOCK),
          "watered coral block survives its tick");

  // 珊瑚植物/扇的默认状态是 waterlogged=true（26.1 `Blocks.java` 的默认值）；
  // `BaseCoralPlantTypeBlock.scanForWater` 对 waterlogged 直接返回 true，
  // 因此要触发失活必须先按 `getStateForPlacement` 的方式放到干处
  // （waterlogged=false，见 `BaseCoralPlantTypeBlock.java:57-62`）。
  const Pos plant{38, 60, 38};
  put(world, plant,
      Blocks::TUBE_CORAL.defaultState().with("waterlogged", "false"));
  Blocks::TUBE_CORAL.tick(world, plant, world.getBlock(plant), world.random);
  require(world.getBlock(plant).is(Blocks::DEAD_TUBE_CORAL),
          "coral plant without water dies on tick");
  require(world.getBlock(plant).getView("waterlogged") == "false",
          "dead coral plant clears waterlogged");

  const Pos fan{42, 60, 42};
  put(world, fan,
      Blocks::TUBE_CORAL_FAN.defaultState().with("waterlogged", "false"));
  Blocks::TUBE_CORAL_FAN.tick(world, fan, world.getBlock(fan), world.random);
  require(world.getBlock(fan).is(Blocks::DEAD_TUBE_CORAL_FAN),
          "coral fan without water dies on tick");

  // 反向断言：waterlogged=true 的珊瑚植物不会失活。
  const Pos wetPlant{46, 60, 46};
  put(world, wetPlant,
      Blocks::TUBE_CORAL.defaultState().with("waterlogged", "true"));
  Blocks::TUBE_CORAL.tick(world, wetPlant, world.getBlock(wetPlant),
                          world.random);
  require(world.getBlock(wetPlant).is(Blocks::TUBE_CORAL),
          "waterlogged coral plant survives its tick");
}

// LightningRodBlock.tick: POWERED is cleared.
void testLightningRodTickResetsPowered() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{50, 80, 50};
  put(world, pos,
                 Blocks::LIGHTNING_ROD.defaultState().with("powered", "true"));
  Blocks::LIGHTNING_ROD.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).getView("powered") == "false",
          "lightning rod clears POWERED on its tick");
}

// HangingMossBlock.tick: breaks when the face above stops being attachable.
void testHangingMossTickDrops() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{60, 70, 60};
  put(world, pos, Blocks::PALE_HANGING_MOSS.defaultState());
  Blocks::PALE_HANGING_MOSS.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).isAir(),
          "hanging moss without support drops on its tick");

  const Pos supported{62, 70, 62};
  put(world, supported.relative(Direction::Up),
                 Blocks::PALE_MOSS_BLOCK.defaultState());
  put(world, supported, Blocks::PALE_HANGING_MOSS.defaultState());
  Blocks::PALE_HANGING_MOSS.tick(world, supported, world.getBlock(supported),
                                 world.random);
  require(world.getBlock(supported).is(Blocks::PALE_HANGING_MOSS),
          "hanging moss under a sturdy face survives its tick");

  // Bottom slab above pale_hanging_moss: bottom face (Direction::Down) is sturdy -> survives.
  const Pos underBottomSlab{64, 70, 64};
  put(world, underBottomSlab.relative(Direction::Up),
      Blocks::OAK_SLAB.defaultState().with("type", "bottom"));
  put(world, underBottomSlab, Blocks::PALE_HANGING_MOSS.defaultState());
  Blocks::PALE_HANGING_MOSS.tick(world, underBottomSlab,
                                 world.getBlock(underBottomSlab), world.random);
  require(world.getBlock(underBottomSlab).is(Blocks::PALE_HANGING_MOSS),
          "hanging moss under a bottom slab (sturdy bottom face) survives");

  // Top slab above pale_hanging_moss: bottom face (Direction::Down) is not sturdy -> breaks.
  const Pos underTopSlab{66, 70, 66};
  put(world, underTopSlab.relative(Direction::Up),
      Blocks::OAK_SLAB.defaultState().with("type", "top"));
  put(world, underTopSlab, Blocks::PALE_HANGING_MOSS.defaultState());
  Blocks::PALE_HANGING_MOSS.tick(world, underTopSlab,
                                 world.getBlock(underTopSlab), world.random);
  require(world.getBlock(underTopSlab).isAir(),
          "hanging moss under a top slab (non-sturdy bottom face) drops");
}

// BubbleColumnBlock.tick: updateColumn derives DRAG from the block below.
void testBubbleColumnTickUpdatesColumn() {
  World world;
  world.loadChunk(0, 0);
  const Pos base{70, 60, 70};
  put(world, base.relative(Direction::Down), Blocks::SOUL_SAND.defaultState());
  put(world, base,
                 Blocks::BUBBLE_COLUMN.defaultState().with("drag", "true"));
  put(world, base.relative(Direction::Up), Blocks::WATER.defaultState());
  Blocks::BUBBLE_COLUMN.tick(world, base, world.getBlock(base), world.random);
  require(world.getBlock(base).is(Blocks::BUBBLE_COLUMN),
          "bubble column stays a bubble column");
  require(world.getBlock(base).getView("drag") == "false",
          "soul sand below flips the bubble column drag to false");

  const Pos down{74, 60, 74};
  put(world, down.relative(Direction::Down), Blocks::MAGMA_BLOCK.defaultState());
  put(world, down,
                 Blocks::BUBBLE_COLUMN.defaultState().with("drag", "false"));
  Blocks::BUBBLE_COLUMN.tick(world, down, world.getBlock(down), world.random);
  require(world.getBlock(down).getView("drag") == "true",
          "magma below flips the bubble column drag to true");
}

// GrowingPlantBlock.tick (kelp head / kelp plant).
void testKelpTickBreaksWithoutAttachment() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{80, 60, 80};
  put(world, pos.relative(Direction::Up), Blocks::WATER.defaultState());
  put(world, pos, Blocks::KELP.defaultState());
  Blocks::KELP.tick(world, pos, world.getBlock(pos), world.random);
  // 海带自带水源（`KelpBlock.getFluidState` 返回 `Fluids.WATER.getSource`），
  // `Level.destroyBlock` 会写回该位置所属流体的遗留方块（Level.java:288,298），
  // 所以破坏后原地留下的是水而不是空气。
  require(!world.getBlock(pos).is(Blocks::KELP),
          "kelp without an attached block below is destroyed by its tick");
  require(world.getBlock(pos).is(Blocks::WATER),
          "destroyed kelp leaves its own water behind");

  const Pos chained{82, 60, 82};
  put(world, chained.relative(Direction::Down),
                 Blocks::KELP_PLANT.defaultState());
  put(world, chained, Blocks::KELP.defaultState());
  Blocks::KELP.tick(world, chained, world.getBlock(chained), world.random);
  require(world.getBlock(chained).is(Blocks::KELP),
          "kelp attached to kelp_plant survives its tick");
}

// FrogspawnBlock.tick: hatches (removes itself) and spawns 2..5 persistent tadpoles.
void testFrogspawnTickHatches() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{90, 62, 90};
  put(world, pos.relative(Direction::Down), Blocks::WATER.defaultState());
  put(world, pos, Blocks::FROGSPAWN.defaultState());
  const std::size_t before = world.entities.size();
  world.random.setSeed(20260101);
  Blocks::FROGSPAWN.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).isAir(),
          "frogspawn hatches (removes itself) on its tick");
  const std::size_t spawned = world.entities.size() - before;
  require(spawned >= 2 && spawned <= 5,
          "frogspawn hatch spawns 2..5 tadpoles");

  // 不可存活时只移除方块，不生成实体。
  const Pos dry{94, 62, 94};
  put(world, dry, Blocks::FROGSPAWN.defaultState());
  const std::size_t beforeDry = world.entities.size();
  Blocks::FROGSPAWN.tick(world, dry, world.getBlock(dry), world.random);
  require(world.getBlock(dry).isAir(), "unsupported frogspawn is removed");
  require(world.entities.size() == beforeDry,
          "unsupported frogspawn spawns no entity");
}
// BigDripleafStemBlock.tick.
void testBigDripleafStemTickBreaks() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{100, 70, 100};
  put(world, pos, Blocks::BIG_DRIPLEAF_STEM.defaultState());
  Blocks::BIG_DRIPLEAF_STEM.tick(world, pos, world.getBlock(pos),
                                 world.random);
  require(world.getBlock(pos).isAir(),
          "unsupported big dripleaf stem is destroyed by its tick");
}

// BigDripleafBlock.tick: UNSTABLE -> PARTIAL and re-schedules.
void testBigDripleafTickProgressesTilt() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{110, 70, 110};
  put(world, pos,
                 Blocks::BIG_DRIPLEAF.defaultState().with("tilt", "unstable"));
  Blocks::BIG_DRIPLEAF.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).getView("tilt") == "partial",
          "big dripleaf UNSTABLE advances to PARTIAL on its tick");
  require(world.hasScheduledTick(pos, Blocks::BIG_DRIPLEAF),
          "big dripleaf schedules the next tilt tick");
}

// TripWireHookBlock.tick: calculateState recomputes ATTACHED/POWERED.
void testTripWireHookTickRecalculates() {
  World world;
  world.loadChunk(0, 0);
  // `TRIPWIRE_HOOK.FACING` 是钩子朝向的水平方向；绊线沿该方向延伸
  // （`TripWireHookBlock.calculateState` 里 `pos.relative(direction, i)`）。
  // 两个钩子必须相向放置且相距 > 1，`attached &= receiverPos > 1`。
  const Pos hookA{200, 70, 200};
  const Pos hookB{203, 70, 200};
  put(world, hookA,
      Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "east"));
  put(world, hookB,
      Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "west"));
  put(world, {201, 70, 200}, Blocks::TRIPWIRE.defaultState());
  put(world, {202, 70, 200}, Blocks::TRIPWIRE.defaultState());
  Blocks::TRIPWIRE_HOOK.tick(world, hookA, world.getBlock(hookA), world.random);
  require(world.getBlock(hookA).getView("attached") == "true",
          "tripwire hook attaches when the opposite hook is in range");
  require(world.getBlock(hookA).getView("powered") == "false",
          "tripwire hook stays unpowered while the wire is unpressed");

  const Pos lonely{300, 70, 300};
  put(world, lonely,
                 Blocks::TRIPWIRE_HOOK.defaultState().with("facing", "east"));
  Blocks::TRIPWIRE_HOOK.tick(world, lonely, world.getBlock(lonely),
                             world.random);
  require(world.getBlock(lonely).getView("attached") == "false",
          "lone tripwire hook is not attached");
}


// ---------------------------------------------------------------------------
// B: LeavesBlock 衰减传播链 updateShape -> scheduleTick(1) -> tick -> updateDistance
// ---------------------------------------------------------------------------
// 夹具：把“原木 + 一条水平延伸的树叶走廊”放进真实 World，由 World::tick 驱动
// 真实的计划刻队列，而不是手工调用回调。
void testLeavesDecayPropagatesFromRemovedLog() {
  World world;
  world.loadChunk(0, 0);
  const Pos logPos{4, 70, 4};
  world.setBlock(logPos, Blocks::OAK_LOG.defaultState(), 0);
  for (int i = 1; i <= 6; ++i)
    world.setBlock({4 + i, 70, 4},
                   Blocks::OAK_LEAVES.defaultState().with("persistent", "false"),
                   0);
  // updateDistance 只看六邻，走廊必须从左到右逐遍收敛；这里多跑几遍直到稳定。
  for (int pass = 0; pass < 10; ++pass)
    for (int i = 1; i <= 6; ++i) {
      const Pos pos{4 + i, 70, 4};
      Blocks::OAK_LEAVES.tick(world, pos, world.getBlock(pos), world.random);
    }
  for (int i = 1; i <= 6; ++i)
    require(world.getBlock({4 + i, 70, 4}).getView("distance") ==
                std::to_string(i),
            "leaf distance equals its hop count from the log");
  require(world.getBlock({5, 70, 4}).getView("distance") == "1",
          "leaf next to the log has distance 1 (0 is not a leaf value)");

  // 移除原木：邻居 updateShape 会为每片需要更新的树叶排 1 刻，但不同步改写 distance。
  world.setBlock(logPos, Blocks::AIR.defaultState(), 3);
  require(world.getBlock({5, 70, 4}).getView("distance") == "1",
          "shape update alone must not rewrite distance synchronously");

  // 走廊最终靠随机刻移除，把随机刻频率调到每刻命中全区段（与原版
  // `randomTickSpeed` 相同的开关，测试夹具合法使用）。
  world.rules.randomTickSpeed = 512;
  // 逐刻记录每片树叶的 distance 序列：原版 `updateDistance` 每刻只按当前邻居重算一次，
  // 因此距离沿走廊逐层 +1，最后一刻才全部变 7 并被移除。
  std::array<std::vector<int>, 7> history;
  for (int t = 0; t < 200; ++t) {
    world.tick();
    for (int i = 1; i <= 6; ++i) {
      const BlockState s = world.getBlock({4 + i, 70, 4});
      if (!s.isAir())
        history[static_cast<std::size_t>(i)].push_back(
            std::stoi(std::string(s.getView("distance"))));
    }
  }
  for (int i = 1; i <= 6; ++i)
    require(world.getBlock({4 + i, 70, 4}).isAir(),
            "every leaf in the corridor decays after the log is gone");
  // 至少一片树叶被观测到“先 < 7、后 = 7”，证明是逐层衰减而不是一步清空。
  bool sawRise = false;
  for (int i = 1; i <= 6; ++i) {
    const auto &seq = history[static_cast<std::size_t>(i)];
    for (std::size_t k = 0; k < seq.size(); ++k)
      if (seq[k] < 7 && k + 1 < seq.size() && seq[k + 1] == 7)
        sawRise = true;
  }
  require(sawRise,
          "corridor passes through intermediate distances before 7");
  // 每片树叶的观测距离单调不减（`updateDistance` 只在失去原木后单调上升）。
  for (int i = 1; i <= 6; ++i) {
    const auto &seq = history[static_cast<std::size_t>(i)];
    for (std::size_t k = 1; k < seq.size(); ++k)
      require(seq[k] >= seq[k - 1],
              "leaf distance never decreases after the log is gone");
  }
}

void testLeavesPersistentNeverDecays() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 70, 8};
  const BlockState persistent = Blocks::OAK_LEAVES.defaultState()
                                   .with("persistent", "true")
                                   .with("distance", "7");
  world.setBlock(pos, persistent, 0);
  require(persistent.isRandomlyTicking() == false,
          "persistent leaves are not randomly ticking");
  for (int t = 0; t < 20; ++t) world.tick();
  require(!world.getBlock(pos).isAir(), "persistent leaves never decay");
  require(world.getBlock(pos).getView("persistent") == "true",
          "persistent property survives the distance write");
  require(Blocks::OAK_LEAVES.defaultState()
              .with("persistent", "false")
              .with("distance", "7")
              .isRandomlyTicking() == true,
          "non-persistent distance=7 leaves are randomly ticking");
}

void testLeavesAdjacentToLogStayAtDistanceOne() {
  World world;
  world.loadChunk(0, 0);
  const Pos logPos{8, 70, 8};
  world.setBlock(logPos, Blocks::OAK_LOG.defaultState(), 0);
  const Pos leaf{9, 70, 8};
  world.setBlock(leaf,
                 Blocks::OAK_LEAVES.defaultState().with("persistent", "false"),
                 0);
  Blocks::OAK_LEAVES.tick(world, leaf, world.getBlock(leaf), world.random);
  require(world.getBlock(leaf).getView("distance") == "1",
          "leaves touching a log settle at distance 1");
  // 先清空此前由 `World::setBlock`/tick 产生的排刻，再单独验证 updateShape 的判据。
  world.tick();
  while (world.hasScheduledTick(leaf, Blocks::OAK_LEAVES))
    world.tick();
  const BlockState before = world.getBlock(leaf);
  require(before.getView("distance") == "1",
          "leaf is still at distance 1 before the shape update");
  // 邻居是原木：distanceFromNeighbor == 1 且自身已是 1 -> 原版不排刻。
  const BlockState after =
      before.block().updateShape(world, leaf, before, Direction::West, logPos,
                                 world.getBlock(logPos));
  require(after == before, "updateShape keeps the state unchanged");
  require(!world.hasScheduledTick(leaf, Blocks::OAK_LEAVES),
          "a leaf already at distance 1 next to a log schedules no tick");
}

void testLeavesPlacementIsPersistent() {
  World world;
  world.loadChunk(0, 0);
  world.setBlock({8, 70, 8}, Blocks::OAK_LOG.defaultState(), 0);
  BlockPlaceContext ctx;
  ctx.targetPos = {9, 70, 8};
  ctx.clickedPos = {8, 70, 8};
  const std::optional<BlockState> placed =
      Blocks::OAK_LEAVES.getStateForPlacement(world, ctx);
  require(placed.has_value(), "leaves produce a placement state");
  require(placed->getView("persistent") == "true",
          "player-placed leaves default to persistent=true");
  require(placed->getView("distance") == "1",
          "player-placed leaves immediately compute their distance");
}

// ---------------------------------------------------------------------------
// C: EyeblossomBlock 昼夜切换
// ---------------------------------------------------------------------------
void testEyeblossomDayNightSwitch() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 70, 8};
  world.setBlock({8, 69, 8}, Blocks::GRASS_BLOCK.defaultState(), 0);

  // 26.1 Timelines.OVERWORLD_DAY：12600 -> TRUE，23401 -> FALSE（period 24000）。
  // 也就是说眼花在夜晚打开、白天闭合（与用户口径一致：白天关闭态、夜晚打开态）。
  world.setDayTime(6000); // 正午：EOYBLOSSOM_OPEN = FALSE
  world.setBlock(pos, Blocks::OPEN_EYEBLOSSOM.defaultState(), 0);
  Blocks::OPEN_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::CLOSED_EYEBLOSSOM),
          "daytime switches open eyeblossom to closed");

  world.setDayTime(18000); // 午夜：EYEBLOSSOM_OPEN = TRUE
  Blocks::CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::OPEN_EYEBLOSSOM),
          "nighttime switches closed eyeblossom to open");

  // 已经是目标状态时不得改写方块。
  Blocks::OPEN_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::OPEN_EYEBLOSSOM),
          "matching state is left untouched");

  // TriState 的 step 采样：左闭右开。12599 仍属白天（关闭），12600 起属夜晚（打开）。
  world.setDayTime(12599);
  world.setBlock(pos, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  Blocks::CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::CLOSED_EYEBLOSSOM),
          "12599 is still daytime (before the 12600 keyframe)");
  world.setDayTime(12600);
  world.setBlock(pos, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  Blocks::CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::OPEN_EYEBLOSSOM),
          "12600 opens exactly like the TriState step keyframe");
  world.setDayTime(23400);
  world.setBlock(pos, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  Blocks::CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::OPEN_EYEBLOSSOM),
          "23400 is the last open tick (right-open interval)");
  world.setDayTime(23401);
  world.setBlock(pos, Blocks::OPEN_EYEBLOSSOM.defaultState(), 0);
  Blocks::OPEN_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::CLOSED_EYEBLOSSOM),
          "23401 closes exactly like the TriState step keyframe");
}

void testEyeblossomSwitchSchedulesNeighbourTicks() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 70, 8};
  world.setBlock(pos, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  const Pos nearby{10, 71, 9};
  world.setBlock(nearby, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  const Pos outside{8, 70, 12}; // z 方向超出 3 格
  world.setBlock(outside, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  world.setDayTime(18000); // 夜晚：Closed -> Open
  Blocks::CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos), world.random);
  require(world.getBlock(pos).is(Blocks::OPEN_EYEBLOSSOM),
          "the source bloom switches");
  require(world.hasScheduledTick(nearby, Blocks::CLOSED_EYEBLOSSOM),
          "same-state neighbour inside the 7x5x7 box is rescheduled");
  require(!world.hasScheduledTick(outside, Blocks::CLOSED_EYEBLOSSOM),
          "blooms outside the box are not rescheduled");
  const auto ticks = world.scheduledTicks();
  const auto found = std::find_if(
      ticks.begin(), ticks.end(),
      [&](const ScheduledTick &t) { return t.pos == nearby; });
  require(found != ticks.end(), "rescheduled tick is observable");
  const int delay = static_cast<int>(found->trigger - world.gameTime());
  // nextIntBetweenInclusive((int)(dist*5), (int)(dist*10))：距离 sqrt(5)≈2.236 -> [11, 22]。
  require(delay >= 11 && delay <= 22,
          "neighbour delay comes from the distance-based inclusive range");
}

void testPottedEyeblossomSwitchesVariant() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{8, 70, 8};
  world.setBlock(pos, Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState(), 0);
  world.setDayTime(18000);
  Blocks::POTTED_CLOSED_EYEBLOSSOM.tick(world, pos, world.getBlock(pos),
                                        world.random);
  require(world.getBlock(pos).is(Blocks::POTTED_CLOSED_EYEBLOSSOM),
          "potted eyeblossom has no scheduled-tick switching");
  require(Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState()
              .isRandomlyTicking() == true,
          "potted eyeblossom states are randomly ticking");
}

void testEyeblossomNoSwitchInFixedTimeDimensions() {
  // 26.1 的 #minecraft:in_nether / #minecraft:in_end 只含 #minecraft:universal，
  // 不含 minecraft:day timeline，因此这两个维度保持 TriState.DEFAULT。
  World nether(netherDimensionType(), 1 << 20, "minecraft:the_nether");
  nether.loadChunk(0, 0);
  const Pos pos{0, 70, 0};
  nether.setBlock(pos, Blocks::CLOSED_EYEBLOSSOM.defaultState(), 0);
  nether.setDayTime(18000);
  Blocks::CLOSED_EYEBLOSSOM.tick(nether, pos, nether.getBlock(pos),
                                 nether.random);
  require(nether.getBlock(pos).is(Blocks::CLOSED_EYEBLOSSOM),
          "the nether has no eyeblossom timeline; the state never changes");
}
// 最小 RandomTickAccess 替身：`eyeblossomRandomTick` 是真实随机刻入口（`World` 的
// `WorldRandomTickAccess` 在匿名命名空间里），这里用同样的语义复刻“属性 + 写方块 + 排刻”。
struct EyeblossomRandomTickFixture : RandomTickAccess {
  std::map<Pos, BlockState> blocks;
  std::vector<std::pair<Pos, int>> scheduled;
  std::optional<bool> attribute;
  BlockState getBlock(Pos pos) const override {
    auto it = blocks.find(pos);
    return it == blocks.end() ? airState() : it->second;
  }
  std::optional<bool> isFullFluid(Pos) const override { return false; }
  std::optional<bool> isWaterFluid(Pos) const override { return false; }
  std::optional<int> lightBlockIntoUp(BlockState, Pos) const override {
    return 0;
  }
  std::optional<int> maxLocalRawBrightness(Pos) const override { return 15; }
  std::optional<bool> isSnowySetting(Pos) const override { return false; }
  void setBlockAndUpdate(Pos pos, BlockState state) override {
    blocks[pos] = state;
  }
  void setBlock(Pos pos, BlockState state, int) override {
    blocks[pos] = state;
  }
  void scheduleTick(Pos pos, const BlockRef &, int delay) override {
    scheduled.emplace_back(pos, delay);
  }
  std::optional<bool> eyeblossomOpen() const override { return attribute; }
  std::optional<bool> growSaplingTree(Pos, BlockState, Random &) override {
    return std::nullopt;
  }
};

void testEyeblossomRandomTickEntryPoint() {
  const Pos pos{8, 70, 8};
  Random random(4242);

  // 夜晚（EYEBLOSSOM_OPEN = TRUE）：closed -> open，并重排邻近同状态花。
  {
    EyeblossomRandomTickFixture fixture;
    fixture.blocks[pos] = Blocks::CLOSED_EYEBLOSSOM.defaultState();
    fixture.blocks[{8, 70, 9}] = Blocks::CLOSED_EYEBLOSSOM.defaultState();
    fixture.attribute = true;
    require(Blocks::CLOSED_EYEBLOSSOM.defaultState().randomTick(
                fixture, pos, random) == RandomTickResult::Applied,
            "randomTick reports Applied");
    require(fixture.blocks[pos].is(Blocks::OPEN_EYEBLOSSOM),
            "randomTick switches closed to open at night");
    require(fixture.scheduled.size() == 1 &&
                fixture.scheduled[0].first == Pos{8, 70, 9},
            "randomTick reschedules the same-state neighbour");
    const int delay = fixture.scheduled[0].second;
    require(delay >= 5 && delay <= 10,
            "adjacent bloom delay is in [5, 10] for distance 1");
  }

  // 白天（FALSE）：open -> closed。
  {
    EyeblossomRandomTickFixture fixture;
    fixture.blocks[pos] = Blocks::OPEN_EYEBLOSSOM.defaultState();
    fixture.attribute = false;
    require(Blocks::OPEN_EYEBLOSSOM.defaultState().randomTick(
                fixture, pos, random) == RandomTickResult::Applied,
            "randomTick reports Applied");
    require(fixture.blocks[pos].is(Blocks::CLOSED_EYEBLOSSOM),
            "randomTick switches open to closed in daytime");
  }

  // TriState.DEFAULT：折叠为当前类型，不切换、不排刻。
  {
    EyeblossomRandomTickFixture fixture;
    fixture.blocks[pos] = Blocks::CLOSED_EYEBLOSSOM.defaultState();
    fixture.attribute = std::nullopt;
    require(Blocks::CLOSED_EYEBLOSSOM.defaultState().randomTick(
                fixture, pos, random) == RandomTickResult::Applied,
            "randomTick reports Applied");
    require(fixture.blocks[pos].is(Blocks::CLOSED_EYEBLOSSOM) &&
                fixture.scheduled.empty(),
            "TriState.DEFAULT never switches and schedules nothing");
  }

  // 花盆：只换方块，不排邻近刻。
  {
    EyeblossomRandomTickFixture fixture;
    fixture.blocks[pos] = Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState();
    fixture.blocks[{8, 70, 9}] = Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState();
    fixture.attribute = true;
    require(Blocks::POTTED_CLOSED_EYEBLOSSOM.defaultState().randomTick(
                fixture, pos, random) == RandomTickResult::Applied,
            "potted randomTick reports Applied");
    require(fixture.blocks[pos].is(Blocks::POTTED_OPEN_EYEBLOSSOM),
            "potted randomTick swaps the potted variant");
    require(fixture.scheduled.empty(),
            "FlowerPotBlock never schedules neighbour ticks");
  }
}
} // namespace

int main() {
  testFrostedIceTickUsesWorldRandom();
  testTickSlotSignatures();
  testNewTickBindingsPresent();
  testScaffoldingTickCollapses();
  testFarmlandTickTurnsToDirt();
  testDirtPathTickTurnsToDirt();
  testCactusAndSugarCaneTicks();
  testCoralTicksBecomeDead();
  testLightningRodTickResetsPowered();
  testHangingMossTickDrops();
  testBubbleColumnTickUpdatesColumn();
  testKelpTickBreaksWithoutAttachment();
  testFrogspawnTickHatches();
  testBigDripleafStemTickBreaks();
  testBigDripleafTickProgressesTilt();
  testTripWireHookTickRecalculates();
  testLeavesDecayPropagatesFromRemovedLog();
  testLeavesPersistentNeverDecays();
  testLeavesAdjacentToLogStayAtDistanceOne();
  testLeavesPlacementIsPersistent();
  testEyeblossomDayNightSwitch();
  testEyeblossomSwitchSchedulesNeighbourTicks();
  testPottedEyeblossomSwitchesVariant();
  testEyeblossomRandomTickEntryPoint();
  testEyeblossomNoSwitchInFixedTimeDimensions();
  std::cout << "block_tick_tests passed!\n";
  return 0;
}
