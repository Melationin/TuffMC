// Batch 3 C1/C2 regression tests:
//   C1  ScheduledTickFn carries a Random&, and the dispatch passes the
//       ServerLevel.random equivalent (World::random) verbatim;
//   C2  the 14 new tick bindings, each asserted against 26.1 Java behaviour.
//
// Source of truth: net/minecraft/world/level/block/{BlockBehaviour,FrostedIceBlock,
// BubbleColumnBlock,GrowingPlantBlock,ScaffoldingBlock,BigDripleafBlock,
// BigDripleafStemBlock,FrogspawnBlock,CactusBlock,SugarCaneBlock,FarmlandBlock,
// CoralBlock,DirtPathBlock,HangingMossBlock,LightningRodBlock,TripWireHookBlock}.java
#include "redstone/core/shapes.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/block/redstone.hpp"
#include "redstone/world/level/world.hpp"

#include <cassert>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace redstone;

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
        &Blocks::TRIPWIRE, &Blocks::REDSTONE_ORE,
        &Blocks::DEEPSLATE_REDSTONE_ORE, &Blocks::REDSTONE_LAMP,
        &Blocks::BARREL, &Blocks::DISPENSER, &Blocks::DROPPER,
        &Blocks::COMPOSTER, &Blocks::FIRE, &Blocks::CHORUS_PLANT,
        &Blocks::FROSTED_ICE, &Blocks::RAIL, &Blocks::POWERED_RAIL,
        &Blocks::DETECTOR_RAIL, &Blocks::ACTIVATOR_RAIL}) {
    require(block->behaviours().tick != nullptr,
            "pre-existing tick binding must survive the Random& change");
  }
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
  for (const Block *block :
       {&Blocks::LECTERN, &Blocks::CRAFTER, &Blocks::CREAKING_HEART,
        &Blocks::COMMAND_BLOCK, &Blocks::TEST_BLOCK, &Blocks::CHEST,
        &Blocks::ENDER_CHEST, &Blocks::SCULK_SENSOR, &Blocks::SCULK_SHRIEKER,
        &Blocks::SCULK_CATALYST, &Blocks::SCULK_VEIN, &Blocks::TURTLE_EGG,
        &Blocks::OPEN_EYEBLOSSOM, &Blocks::CLOSED_EYEBLOSSOM}) {
    require(block->behaviours().tick == nullptr,
            "blocked block keeps an empty tick slot");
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

// FrogspawnBlock.tick: hatches (removes itself). The tadpole spawn is a TODO
// because `minecraft:tadpole` is registered but not MobSpecFlag::Supported.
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
  // `spawnTadpoles` 仍阻塞（`minecraft:tadpole` 未 Supported）：孵化不得凭空
  // 生成实体，也不得消耗 `nextInt(2, 6)` 等随机数而污染随机流。
  require(world.entities.size() == before,
          "frogspawn hatch spawns no entity while tadpoles are unsupported");

  // 不可存活时同样只移除方块。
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
  std::cout << "block_tick_tests passed!\n";
  return 0;
}
