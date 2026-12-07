// Batch 2 / M8：`BonemealableBlock` 两段式契约回归。
//
// 这里独立断言 `isValidBonemealTarget` / `isBonemealSuccess` / `performBonemeal`
// 三段的分工，尤其是从 `performBonemeal` 迁出的 0.45 随机门。
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/bonemeal.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/world.hpp"

#include <cassert>
#include <cstdio>
#include <vector>

using namespace tuff;

namespace {

int parseIntProp(const BlockState &state, std::string_view key) {
  const std::string_view v = state.getView(key);
  int out = 0;
  for (char c : v) {
    if (c < '0' || c > '9')
      return -1;
    out = out * 10 + (c - '0');
  }
  return v.empty() ? -1 : out;
}

void testCropTwoPhaseContract() {
  World world;
  world.loadChunk(0, 0);
  const Pos pos{2, 64, 2};

  // 未绑定骨粉槽位的方块：三段全部拒绝（等价于不实现 `BonemealableBlock`）。
  world.rawSetBlock(pos, Blocks::STONE.defaultState());
  assert(!Blocks::STONE.isValidBonemealTarget(world, pos,
                                              world.getBlock(pos)));
  assert(!Blocks::STONE.isBonemealSuccess(world, world.random, pos,
                                          world.getBlock(pos)));
  assert(!Blocks::STONE.performBonemeal(world, pos, world.getBlock(pos)));

  // 作物：age 0 可催熟、恒成功、performBonemeal 推进 age。
  world.rawSetBlock(pos, Blocks::WHEAT.defaultState().with("age", "0"));
  assert(Blocks::WHEAT.isValidBonemealTarget(world, pos, world.getBlock(pos)));
  assert(Blocks::WHEAT.isBonemealSuccess(world, world.random, pos,
                                         world.getBlock(pos)));
  assert(Blocks::WHEAT.performBonemeal(world, pos, world.getBlock(pos)));
  const int age = parseIntProp(world.getBlock(pos), "age");
  // `CropBlock.getBonemealAgeIncrease` = `Mth.nextInt(random, 2, 5)` -> age 2..5。
  assert(age >= 2 && age <= 5);

  // 满龄作物：`isValidBonemealTarget` 必须为 false，但 `performBonemeal` 自身
  // 也保持保守（返回 false，不写块）。
  world.rawSetBlock(pos, Blocks::WHEAT.defaultState().with("age", "7"));
  assert(!Blocks::WHEAT.isValidBonemealTarget(world, pos,
                                              world.getBlock(pos)));
  assert(!Blocks::WHEAT.performBonemeal(world, pos, world.getBlock(pos)));
  assert(parseIntProp(world.getBlock(pos), "age") == 7);
}

void testSaplingSuccessRollMoved() {
  // 0.45 判定已从 `performBonemeal` 迁到 `isBonemealSuccess`。
  // 逐字节等价校验：
  //   1) `isValidBonemealTarget` 只做高度判定，与随机无关（多次调用结果稳定）；
  //   2) `isBonemealSuccess` 是唯一消费 `random.nextFloat()` 的环节，
  //      在固定种子下与 `nextFloat() < 0.45f` 完全一致；
  //   3) `performBonemeal` 幂等推进 stage（不再有随机门）。
  World world;
  world.loadChunk(0, 0);
  for (int x = -2; x <= 2; ++x)
    for (int z = -2; z <= 2; ++z)
      world.rawSetBlock({x, 63, z}, Blocks::DIRT.defaultState());
  const Pos pos{0, 64, 0};
  world.rawSetBlock(pos, Blocks::OAK_SAPLING.defaultState());

  // 1) 高度判定稳定。
  for (int i = 0; i < 8; ++i)
    assert(Blocks::OAK_SAPLING.isValidBonemealTarget(world, pos,
                                                     world.getBlock(pos)));

  // 2) `isBonemealSuccess` 与 `nextFloat() < 0.45f` 逐次一致。
  //    用同一颗种子起两个序列：一个走方块回调，一个直接取 `nextFloat`。
  world.random.setSeed(424242);
  std::vector<bool> fromBlock;
  for (int i = 0; i < 64; ++i)
    fromBlock.push_back(Blocks::OAK_SAPLING.isBonemealSuccess(
        world, world.random, pos, world.getBlock(pos)));

  world.random.setSeed(424242);
  std::vector<bool> fromFormula;
  for (int i = 0; i < 64; ++i)
    fromFormula.push_back(world.random.nextFloat() < 0.45f);

  assert(fromBlock == fromFormula);
  // 同时确认这个序列既不是恒 true 也不是恒 false（否则上面的等价断言会退化）。
  bool sawTrue = false, sawFalse = false;
  for (bool b : fromBlock) {
    sawTrue = sawTrue || b;
    sawFalse = sawFalse || !b;
  }
  assert(sawTrue && sawFalse);

  // 3) `performBonemeal` 对 stage=0 的树苗只做 stage 0 -> 1，与随机无关。
  world.rawSetBlock(pos, Blocks::OAK_SAPLING.defaultState().with("stage", "0"));
  for (int i = 0; i < 3; ++i) {
    world.rawSetBlock(pos,
                      Blocks::OAK_SAPLING.defaultState().with("stage", "0"));
    assert(Blocks::OAK_SAPLING.performBonemeal(world, pos,
                                               world.getBlock(pos)));
    assert(world.getBlock(pos).getView("stage") == "1");
  }
}

void testNetherFungusSuccessRoll() {
  // `NetherFungusBlock.isBonemealSuccess` 是 `nextFloat() < 0.4`。
  World world;
  world.loadChunk(0, 0);
  const Pos pos{4, 64, 4};
  world.rawSetBlock(pos, Blocks::CRIMSON_FUNGUS.defaultState());
  world.random.setSeed(987654);
  std::vector<bool> fromBlock;
  for (int i = 0; i < 64; ++i)
    fromBlock.push_back(Blocks::CRIMSON_FUNGUS.isBonemealSuccess(
        world, world.random, pos, world.getBlock(pos)));
  world.random.setSeed(987654);
  std::vector<bool> fromFormula;
  for (int i = 0; i < 64; ++i)
    fromFormula.push_back(world.random.nextFloat() < 0.4f);
  assert(fromBlock == fromFormula);
}

void testNewBonemealBranches() {
  World world;
  world.loadChunk(0, 0);

  // SeaPickle：`isValidBonemealTarget` 要求含水且下方属 `coral_blocks`。
  const Pos picklePos{6, 64, 6};
  world.rawSetBlock({6, 63, 6}, Blocks::TUBE_CORAL_BLOCK.defaultState());
  world.rawSetBlock(picklePos,
                    Blocks::SEA_PICKLE.defaultState()
                        .with("waterlogged", "true")
                        .with("pickles", "1"));
  assert(Blocks::SEA_PICKLE.isValidBonemealTarget(world, picklePos,
                                                  world.getBlock(picklePos)));
  // 失活（非含水）时必须拒绝。
  world.rawSetBlock(picklePos, Blocks::SEA_PICKLE.defaultState()
                                  .with("waterlogged", "false")
                                  .with("pickles", "1"));
  assert(!Blocks::SEA_PICKLE.isValidBonemealTarget(world, picklePos,
                                                   world.getBlock(picklePos)));
  // 下方不是珊瑚块时也必须拒绝。
  world.rawSetBlock(picklePos, Blocks::SEA_PICKLE.defaultState()
                                  .with("waterlogged", "true")
                                  .with("pickles", "1"));
  world.rawSetBlock({6, 63, 6}, Blocks::STONE.defaultState());
  assert(!Blocks::SEA_PICKLE.isValidBonemealTarget(world, picklePos,
                                                   world.getBlock(picklePos)));
  // `performBonemeal` 把 pickles 置为 4。
  world.rawSetBlock({6, 63, 6}, Blocks::TUBE_CORAL_BLOCK.defaultState());
  assert(Blocks::SEA_PICKLE.performBonemeal(world, picklePos,
                                            world.getBlock(picklePos)));
  assert(world.getBlock(picklePos).getView("pickles") == "4");

  // RootedDirt：下方为空气时可催熟，`performBonemeal` 生成垂根。
  const Pos dirtPos{8, 64, 8};
  world.rawSetBlock(dirtPos, Blocks::ROOTED_DIRT.defaultState());
  assert(Blocks::ROOTED_DIRT.isValidBonemealTarget(world, dirtPos,
                                                   world.getBlock(dirtPos)));
  assert(Blocks::ROOTED_DIRT.performBonemeal(world, dirtPos,
                                             world.getBlock(dirtPos)));
  assert(world.getBlock({8, 63, 8}).is(Blocks::HANGING_ROOTS));
  // 下方被占用时必须拒绝。
  world.rawSetBlock(dirtPos, Blocks::ROOTED_DIRT.defaultState());
  world.rawSetBlock({8, 63, 8}, Blocks::STONE.defaultState());
  assert(!Blocks::ROOTED_DIRT.isValidBonemealTarget(world, dirtPos,
                                                    world.getBlock(dirtPos)));

  // ShortDryGrass -> TallDryGrass。
  const Pos dryPos{10, 64, 10};
  world.rawSetBlock({10, 63, 10}, Blocks::SAND.defaultState());
  world.rawSetBlock(dryPos, Blocks::SHORT_DRY_GRASS.defaultState());
  assert(Blocks::SHORT_DRY_GRASS.isValidBonemealTarget(world, dryPos,
                                                       world.getBlock(dryPos)));
  assert(Blocks::SHORT_DRY_GRASS.performBonemeal(world, dryPos,
                                                 world.getBlock(dryPos)));
  assert(world.getBlock(dryPos).is(Blocks::TALL_DRY_GRASS));

  // ShortGrass / Fern -> 高植物（lower + upper）。
  const Pos grassPos{12, 64, 10};
  world.rawSetBlock({12, 63, 10}, Blocks::DIRT.defaultState());
  world.rawSetBlock(grassPos, Blocks::SHORT_GRASS.defaultState());
  assert(Blocks::SHORT_GRASS.performBonemeal(world, grassPos,
                                             world.getBlock(grassPos)));
  assert(world.getBlock(grassPos).is(Blocks::TALL_GRASS));
  assert(world.getBlock(grassPos).getView("half") == "lower");
  assert(world.getBlock({12, 65, 10}).getView("half") == "upper");

  // Seagrass -> TallSeagrass（上下两半）。
  // 注意 `setBlock` 会触发 updateShape 链，高海草的 `half=upper` 只能在
  // `lower` 已经就位、且下方是实心支撑时稳定存在，因此这里给出完整的
  // 水下 + 实心底座环境，并按原版顺序先写 lower 再写 upper。
  const Pos seaPos{14, 62, 10};
  world.rawSetBlock({14, 61, 10}, Blocks::SAND.defaultState());
  world.rawSetBlock(seaPos, Blocks::SEAGRASS.defaultState());
  world.rawSetBlock({14, 63, 10}, Blocks::WATER.defaultState());
  assert(Blocks::SEAGRASS.isValidBonemealTarget(world, seaPos,
                                                world.getBlock(seaPos)));
  assert(Blocks::SEAGRASS.performBonemeal(world, seaPos,
                                          world.getBlock(seaPos)));
  assert(world.getBlock(seaPos).is(Blocks::TALL_SEAGRASS));
  assert(world.getBlock(seaPos).getView("half") == "lower");
  assert(world.getBlock({14, 63, 10}).is(Blocks::TALL_SEAGRASS));
  assert(world.getBlock({14, 63, 10}).getView("half") == "upper");

  // Netherrack：邻域内有菌岩时转为对应菌岩。
  const Pos netherrackPos{2, 64, 14};
  world.rawSetBlock(netherrackPos, Blocks::NETHERRACK.defaultState());
  world.rawSetBlock({3, 64, 14}, Blocks::CRIMSON_NYLIUM.defaultState());
  assert(Blocks::NETHERRACK.isValidBonemealTarget(
      world, netherrackPos, world.getBlock(netherrackPos)));
  assert(Blocks::NETHERRACK.performBonemeal(world, netherrackPos,
                                            world.getBlock(netherrackPos)));
  assert(world.getBlock(netherrackPos).is(Blocks::CRIMSON_NYLIUM));
}

void testSpreadableNeighbourPos() {
  World world;
  // `findSpreadableNeighbourPos` 的候选包含 x=-1 / z=-1，落在区块 (-1,0) / (0,-1)
  // 内；`World::setBlock` 对未加载区块返回 false，因此这里必须把 3x3 区块全部载入。
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);
  for (int x = -2; x <= 4; ++x)
    for (int z = -2; z <= 4; ++z)
      world.rawSetBlock({x, 63, z}, Blocks::DIRT.defaultState());

  // `TallDryGrassBlock.isValidBonemealTarget` 同时要求
  //「有可蔓延的邻居」与「上方是空气」（`TallDryGrassBlock.java:39-44`）。
  const Pos centre{0, 64, 0};
  world.rawSetBlock(centre, Blocks::TALL_DRY_GRASS.defaultState());
  assert(Blocks::TALL_DRY_GRASS.isValidBonemealTarget(
      world, centre, world.getBlock(centre)));

  // 上方被挡住时必须拒绝（上方这一条是独立于蔓延判定的门槛）。
  world.rawSetBlock({0, 65, 0}, Blocks::STONE.defaultState());
  assert(!Blocks::TALL_DRY_GRASS.isValidBonemealTarget(
      world, centre, world.getBlock(centre)));
  world.rawSetBlock({0, 65, 0}, Blocks::AIR.defaultState());

  // `performBonemeal` 把短干燥草丛放到某个可蔓延的邻居上（水平方向之一）。
  const BlockState before = world.getBlock(centre);
  assert(Blocks::TALL_DRY_GRASS.performBonemeal(world, centre, before));
  int placed = 0;
  for (const Pos n :
       {Pos{1, 64, 0}, Pos{-1, 64, 0}, Pos{0, 64, 1}, Pos{0, 64, -1}}) {
    if (world.getBlock(n).is(Blocks::SHORT_DRY_GRASS))
      ++placed;
  }
  assert(placed == 1);
  // 自身不被 `performBonemeal` 改写（原版只放邻居）。
  assert(world.getBlock(centre).is(Blocks::TALL_DRY_GRASS));

  // `ShortDryGrassBlock` 没有任何蔓延判定，只判上方空气。
  const Pos shortPos{0, 68, 0};
  world.rawSetBlock({0, 67, 0}, Blocks::SAND.defaultState());
  world.rawSetBlock(shortPos, Blocks::SHORT_DRY_GRASS.defaultState());
  for (const Pos n :
       {Pos{1, 68, 0}, Pos{-1, 68, 0}, Pos{0, 68, 1}, Pos{0, 68, -1}})
    world.rawSetBlock(n, Blocks::STONE.defaultState());
  assert(Blocks::SHORT_DRY_GRASS.isValidBonemealTarget(
      world, shortPos, world.getBlock(shortPos)));
  // `BushBlock` 走同一 `findSpreadableNeighbourPos`。
  world.rawSetBlock(centre, Blocks::BUSH.defaultState());
  assert(Blocks::BUSH.isValidBonemealTarget(world, centre,
                                            world.getBlock(centre)));
  assert(Blocks::BUSH.performBonemeal(world, centre, world.getBlock(centre)));
  assert(world.getBlock({1, 64, 0}).is(Blocks::BUSH));
}

void testHugeMushroomValidityIgnoresFeature() {
  // `MushroomBlock.isValidBonemealTarget` 只做高度判定：
  // `isInsideBuildHeight(pos.above(4 + foliageRadius))`。
  // 红蘑菇 foliage_radius=2 -> +6；棕色 foliage_radius=3 -> +7。
  World world;
  world.loadChunk(0, 0);
  const Pos red{0, 64, 0};
  const Pos brown{2, 64, 0};
  world.rawSetBlock(red, Blocks::RED_MUSHROOM.defaultState());
  world.rawSetBlock(brown, Blocks::BROWN_MUSHROOM.defaultState());
  assert(Blocks::RED_MUSHROOM.isValidBonemealTarget(world, red,
                                                    world.getBlock(red)));
  assert(Blocks::BROWN_MUSHROOM.isValidBonemealTarget(world, brown,
                                                      world.getBlock(brown)));
  // 世界顶附近必须拒绝：`isInsideBuildHeight(pos.above(4 + foliageRadius))`。
  // 红蘑菇需要 y + 6 < maxY（默认 maxY = 320），因此 y = maxY-2 越界、
  // y = maxY-7 仍在界内。
  const Pos justOutside{0, world.maxY() - 2, 0};
  world.rawSetBlock(justOutside, Blocks::RED_MUSHROOM.defaultState());
  assert(!Blocks::RED_MUSHROOM.isValidBonemealTarget(
      world, justOutside, world.getBlock(justOutside)));
  const Pos justInside{0, world.maxY() - 7, 0};
  world.rawSetBlock(justInside, Blocks::RED_MUSHROOM.defaultState());
  assert(Blocks::RED_MUSHROOM.isValidBonemealTarget(
      world, justInside, world.getBlock(justInside)));
  // 红/棕两种蘑菇的半径差 1：同一高度 y = maxY-7 上红菌合法
  // （需 y+6 < maxY）、棕菌越界（需 y+7 < maxY）。
  const Pos sharedEdge{2, world.maxY() - 7, 0};
  world.rawSetBlock(sharedEdge, Blocks::RED_MUSHROOM.defaultState());
  assert(Blocks::RED_MUSHROOM.isValidBonemealTarget(
      world, sharedEdge, world.getBlock(sharedEdge)));
  world.rawSetBlock(sharedEdge, Blocks::BROWN_MUSHROOM.defaultState());
  assert(!Blocks::BROWN_MUSHROOM.isValidBonemealTarget(
      world, sharedEdge, world.getBlock(sharedEdge)));
  // `isBonemealSuccess` 是 `nextFloat() < 0.4`。
  world.random.setSeed(13579);
  std::vector<bool> fromBlock;
  for (int i = 0; i < 64; ++i)
    fromBlock.push_back(Blocks::RED_MUSHROOM.isBonemealSuccess(
        world, world.random, red, world.getBlock(red)));
  world.random.setSeed(13579);
  std::vector<bool> fromFormula;
  for (int i = 0; i < 64; ++i)
    fromFormula.push_back(world.random.nextFloat() < 0.4f);
  assert(fromBlock == fromFormula);
}

void testGrowWaterPlantConsumesOnlyInWater() {
  World world;
  for (int cx = -1; cx <= 0; ++cx)
    for (int cz = -1; cz <= 0; ++cz)
      world.loadChunk(cx, cz);
  // 干地：返回 false（骨粉不消耗）。
  const Pos dry{0, 64, 0};
  world.rawSetBlock(dry, Blocks::AIR.defaultState());
  assert(!growWaterPlant(world, dry, std::nullopt));

  // 满格水：返回 true（骨粉消耗），并至少在沙质海床上生成一株水下植物。
  const Pos waterPos{0, 64, 0};
  for (int x = -3; x <= 3; ++x)
    for (int z = -3; z <= 3; ++z)
      world.rawSetBlock({x, 61, z}, Blocks::SAND.defaultState());
  for (int x = -2; x <= 2; ++x)
    for (int y = 62; y <= 66; ++y)
      for (int z = -2; z <= 2; ++z)
        world.rawSetBlock({x, y, z}, Blocks::WATER.defaultState());
  assert(growWaterPlant(world, waterPos, Direction::Up));
  bool foundPlant = false;
  for (int x = -3; x <= 3 && !foundPlant; ++x)
    for (int y = 61; y <= 68 && !foundPlant; ++y)
      for (int z = -3; z <= 3 && !foundPlant; ++z) {
        const BlockState s = world.getBlock({x, y, z});
        if (s.is(Blocks::SEAGRASS) || blockHasTag(s, "minecraft:corals")
                                         .value_or(false) ||
            blockHasTag(s, "minecraft:wall_corals").value_or(false))
          foundPlant = true;
      }
  assert(foundPlant);
}

void testMossAndPaleMossBonemeal() {
  // S3B-P0-6: Moss and pale moss blocks spread their bonemeal vegetation patch
  // when air is above, reject when obstructed, and blocks without a
  // performBonemeal callback never consume bone meal.
  World world;
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);

  const Pos mossCenter{4, 63, 4};
  for (int x = 0; x <= 8; ++x)
    for (int z = 0; z <= 8; ++z)
      world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  world.rawSetBlock({5, 63, 4}, Blocks::COBBLESTONE.defaultState());
  world.rawSetBlock(mossCenter, Blocks::MOSS_BLOCK.defaultState());

  // Obstructed above: invalid target, bone meal not consumed.
  world.rawSetBlock({4, 64, 4}, Blocks::STONE.defaultState());
  assert(!Blocks::MOSS_BLOCK.isValidBonemealTarget(
      world, mossCenter, world.getBlock(mossCenter)));
  ItemStack blockedMeal = itemStack(Items::BONE_MEAL, 4);
  ItemUseOnParams blockedParams;
  blockedParams.clickedPos = mossCenter;
  blockedParams.clickedFace = Direction::Up;
  assert(!useItemOnBlock(world, blockedMeal, blockedParams).consumesAction());
  assert(blockedMeal.count == 4);

  // Clear air above: valid target, consumes 1 bone meal, spreads moss_block &
  // moss vegetation, leaves non-moss_replaceable cobblestone untouched.
  world.rawSetBlock({4, 64, 4}, Blocks::AIR.defaultState());
  assert(Blocks::MOSS_BLOCK.isValidBonemealTarget(
      world, mossCenter, world.getBlock(mossCenter)));
  world.random.setSeed(12345);
  ItemStack mossMeal = itemStack(Items::BONE_MEAL, 4);
  assert(useItemOnBlock(world, mossMeal, blockedParams).consumesAction());
  assert(mossMeal.count == 3);
  int spreadMoss = 0;
  int placedVeg = 0;
  for (int x = 1; x <= 7; ++x) {
    for (int z = 1; z <= 7; ++z) {
      if ((x != mossCenter.x || z != mossCenter.z) &&
          world.getBlock({x, 63, z}).is(Blocks::MOSS_BLOCK)) {
        ++spreadMoss;
      }
      const BlockState above = world.getBlock({x, 64, z});
      if (above.is(Blocks::MOSS_CARPET) || above.is(Blocks::SHORT_GRASS) ||
          above.is(Blocks::TALL_GRASS) || above.is(Blocks::AZALEA) ||
          above.is(Blocks::FLOWERING_AZALEA)) {
        ++placedVeg;
      }
    }
  }
  assert(spreadMoss > 0);
  assert(placedVeg > 0);
  assert(world.getBlock({5, 63, 4}).is(Blocks::COBBLESTONE));

  // Pale moss block spreads pale_moss_block and pale_moss_vegetation.
  const Pos paleCenter{-6, 63, -6};
  for (int x = -10; x <= -2; ++x)
    for (int z = -10; z <= -2; ++z)
      world.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
  world.rawSetBlock(paleCenter, Blocks::PALE_MOSS_BLOCK.defaultState());
  assert(Blocks::PALE_MOSS_BLOCK.isValidBonemealTarget(
      world, paleCenter, world.getBlock(paleCenter)));
  world.random.setSeed(54321);
  ItemStack paleMeal = itemStack(Items::BONE_MEAL, 2);
  ItemUseOnParams paleParams;
  paleParams.clickedPos = paleCenter;
  paleParams.clickedFace = Direction::Up;
  assert(useItemOnBlock(world, paleMeal, paleParams).consumesAction());
  assert(paleMeal.count == 1);
  int spreadPale = 0;
  int placedPaleVeg = 0;
  for (int x = -9; x <= -3; ++x) {
    for (int z = -9; z <= -3; ++z) {
      if ((x != paleCenter.x || z != paleCenter.z) &&
          world.getBlock({x, 63, z}).is(Blocks::PALE_MOSS_BLOCK)) {
        ++spreadPale;
      }
      const BlockState above = world.getBlock({x, 64, z});
      if (above.is(Blocks::PALE_MOSS_CARPET) ||
          above.is(Blocks::SHORT_GRASS) || above.is(Blocks::TALL_GRASS)) {
        ++placedPaleVeg;
      }
    }
  }
  assert(spreadPale > 0);
  assert(placedPaleVeg > 0);

  // Blocks without a performBonemeal callback must not accept or consume bone meal.
  const Pos grassPos{12, 63, 12};
  world.rawSetBlock(grassPos, Blocks::GRASS_BLOCK.defaultState());
  world.rawSetBlock({12, 64, 12}, Blocks::AIR.defaultState());
  if (!Blocks::GRASS_BLOCK.isValidBonemealTarget(world, grassPos,
                                                 world.getBlock(grassPos))) {
    ItemStack grassMeal = itemStack(Items::BONE_MEAL, 3);
    ItemUseOnParams grassParams;
    grassParams.clickedPos = grassPos;
    grassParams.clickedFace = Direction::Up;
    assert(!useItemOnBlock(world, grassMeal, grassParams).consumesAction());
    assert(grassMeal.count == 3);
  }
}

void testS3BP1BonemealParity() {
  World world;
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      world.loadChunk(cx, cz);

  // S3B-P1-7: Bone-mealed bamboo follows BambooStalkBlock.growBamboo rules.
  {
    const Pos base{4, 64, 4};
    world.rawSetBlock({4, 63, 4}, Blocks::DIRT.defaultState());
    world.rawSetBlock(base, Blocks::BAMBOO.defaultState()
                                .with("age", "0")
                                .with("leaves", "none")
                                .with("stage", "0"));
    world.random.setSeed(42);
    assert(Blocks::BAMBOO.performBonemeal(world, base, world.getBlock(base)));
    const BlockState seg1 = world.getBlock({4, 65, 4});
    assert(seg1.is(Blocks::BAMBOO));
    assert(seg1.getView("age") == "0" || seg1.getView("age") == "1");
    assert(seg1.getView("leaves") == "small");
    assert(world.getBlock(base).getView("leaves") == "none");

    // 15th -> 16th segment must force stage=1 and block further bonemeal.
    const Pos tallBase{8, 64, 4};
    world.rawSetBlock({8, 63, 4}, Blocks::DIRT.defaultState());
    for (int dy = 0; dy < 15; ++dy) {
      const char *leaves = dy == 14 ? "large" : (dy == 13 ? "small" : "none");
      world.rawSetBlock({8, 64 + dy, 4}, Blocks::BAMBOO.defaultState()
                                             .with("age", "1")
                                             .with("leaves", leaves)
                                             .with("stage", "0"));
    }
    world.random.setSeed(7);
    assert(Blocks::BAMBOO.isValidBonemealTarget(world, tallBase,
                                                world.getBlock(tallBase)));
    assert(Blocks::BAMBOO.performBonemeal(world, tallBase,
                                          world.getBlock(tallBase)));
    const BlockState topSeg = world.getBlock({8, 79, 4});
    assert(topSeg.is(Blocks::BAMBOO));
    assert(topSeg.getView("stage") == "1");
    assert(world.getBlock({8, 80, 4}).isAir());
    assert(!Blocks::BAMBOO.isValidBonemealTarget(world, tallBase,
                                                 world.getBlock(tallBase)));
  }

  // S3B-P1-8: Hanging mangrove propagule bonemeal target & success rules.
  {
    const Pos hangPos{12, 70, 4};
    world.rawSetBlock({12, 71, 4}, Blocks::MANGROVE_LEAVES.defaultState());
    world.rawSetBlock(hangPos, Blocks::MANGROVE_PROPAGULE.defaultState()
                                   .with("hanging", "true")
                                   .with("age", "0"));
    assert(Blocks::MANGROVE_PROPAGULE.isValidBonemealTarget(
        world, hangPos, world.getBlock(hangPos)));
    world.random.setSeed(12345);
    for (int i = 0; i < 32; ++i) {
      assert(Blocks::MANGROVE_PROPAGULE.isBonemealSuccess(
          world, world.random, hangPos, world.getBlock(hangPos)));
    }
    assert(Blocks::MANGROVE_PROPAGULE.performBonemeal(
        world, hangPos, world.getBlock(hangPos)));
    assert(world.getBlock(hangPos).getView("age") == "1");

    // Mature hanging propagule (age=4) is neither a valid target nor successful.
    world.rawSetBlock(hangPos, Blocks::MANGROVE_PROPAGULE.defaultState()
                                   .with("hanging", "true")
                                   .with("age", "4"));
    assert(!Blocks::MANGROVE_PROPAGULE.isValidBonemealTarget(
        world, hangPos, world.getBlock(hangPos)));
    assert(!Blocks::MANGROVE_PROPAGULE.isBonemealSuccess(
        world, world.random, hangPos, world.getBlock(hangPos)));

    // Planted propagule ignores sapling height check and uses 0.45 roll.
    const Pos plantedTop{12, world.maxY() - 1, 4};
    world.rawSetBlock(plantedTop, Blocks::MANGROVE_PROPAGULE.defaultState()
                                      .with("hanging", "false")
                                      .with("age", "0"));
    assert(Blocks::MANGROVE_PROPAGULE.isValidBonemealTarget(
        world, plantedTop, world.getBlock(plantedTop)));
    int plantedSuccesses = 0;
    world.random.setSeed(999);
    for (int i = 0; i < 64; ++i) {
      if (Blocks::MANGROVE_PROPAGULE.isBonemealSuccess(
              world, world.random, plantedTop, world.getBlock(plantedTop))) {
        ++plantedSuccesses;
      }
    }
    assert(plantedSuccesses > 0 && plantedSuccesses < 64);
  }

  // S3B-P1-11: Vegetation bonemeal spread must never replace liquid blocks.
  {
    const Pos bushPos{2, 64, 12};
    for (int dx = -1; dx <= 1; ++dx)
      for (int dz = -1; dz <= 1; ++dz)
        world.rawSetBlock({bushPos.x + dx, 63, bushPos.z + dz},
                          Blocks::DIRT.defaultState());
    world.rawSetBlock(bushPos, Blocks::BUSH.defaultState());
    world.rawSetBlock(bushPos.relative(Direction::North),
                      Blocks::WATER.defaultState());
    world.rawSetBlock(bushPos.relative(Direction::South),
                      Blocks::WATER.defaultState().with("level", "1"));
    world.rawSetBlock(bushPos.relative(Direction::East),
                      Blocks::LAVA.defaultState());
    world.rawSetBlock(bushPos.relative(Direction::West),
                      Blocks::LAVA.defaultState().with("level", "2"));
    assert(!hasSpreadableNeighbourPos(world, bushPos, Blocks::BUSH.defaultState()));
    assert(!findSpreadableNeighbourPos(world, bushPos, Blocks::BUSH.defaultState())
                .has_value());
    assert(!Blocks::BUSH.isValidBonemealTarget(world, bushPos,
                                               world.getBlock(bushPos)));
  }

  // S3B-P1-12: Huge red mushroom checks only trunk clearance (radius 0) and
  // grows around off-center obstacles without replacing non-replaceable blocks.
  {
    const Pos mushPos{-8, 64, -8};
    world.rawSetBlock({mushPos.x, mushPos.y - 1, mushPos.z},
                      Blocks::MYCELIUM.defaultState());
    for (int dx = -3; dx <= 3; ++dx)
      for (int dy = 0; dy <= 14; ++dy)
        for (int dz = -3; dz <= 3; ++dz)
          world.rawSetBlock({mushPos.x + dx, mushPos.y + dy, mushPos.z + dz},
                            Blocks::AIR.defaultState());
    world.rawSetBlock(mushPos, Blocks::RED_MUSHROOM.defaultState());
    const Pos obstacle{mushPos.x + 1, mushPos.y + 3, mushPos.z};
    world.rawSetBlock(obstacle, Blocks::STONE.defaultState());

    world.random.setSeed(123);
    assert(Blocks::RED_MUSHROOM.performBonemeal(world, mushPos,
                                                world.getBlock(mushPos)));
    assert(world.getBlock(mushPos).is(Blocks::MUSHROOM_STEM));
    assert(world.getBlock(obstacle).is(Blocks::STONE));
  }
}

} // namespace

int main() {
  testCropTwoPhaseContract();
  testSaplingSuccessRollMoved();
  testNetherFungusSuccessRoll();
  testNewBonemealBranches();
  testSpreadableNeighbourPos();
  testHugeMushroomValidityIgnoresFeature();
  testGrowWaterPlantConsumesOnlyInWater();
  testMossAndPaleMossBonemeal();
  testS3BP1BonemealParity();
  std::puts("bonemeal tests passed");
  return 0;
}
