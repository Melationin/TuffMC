# Batch 2 — 骨粉两段式契约与 CollisionContext

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/*.java`（26.1）、
`net/minecraft/world/item/BoneMealItem.java`、
`net/minecraft/world/phys/shapes/{CollisionContext,EntityCollisionContext}.java`。
本文件只记录**本批次新增/修改**的边界与剩余 `TODO`；
`docs/block-functionality-plan.md` 仍是总体计划。

## B1 `BonemealableBlock` 两段式契约（M8）

### 新增槽位

`include/redstone/world/block/block.hpp` 的 `BlockInteractionBehaviours` 新增：

| 槽位 | 签名 | 对应原版 |
|---|---|---|
| `IsValidBonemealTargetFn` | `bool(const World&, Pos, const BlockState&)` | `isValidBonemealTarget(LevelReader, BlockPos, BlockState)` |
| `IsBonemealSuccessFn` | `bool(World&, Random&, Pos, const BlockState&)` | `isBonemealSuccess(Level, RandomSource, BlockPos, BlockState)` |

`Block::isValidBonemealTarget` / `Block::isBonemealSuccess` 在 `nullptr` 时返回 false
（等价于「该方块不实现 `BonemealableBlock`」）。`Block::performBonemeal` 保留原签名。

### 0.45 判定的迁移与等价性

迁移前：`saplingBonemeal` / `azaleaBonemeal` 在 `performBonemeal` 内部做
`if (world.random.nextFloat() < 0.45f)`，然后返回 `true`。

迁移后：

- `saplingIsValidBonemealTarget` —— 只做「`pos.y + minHeight` 在建造高度内」判定，
  与随机**完全无关**（对应 `SaplingBlock.java:59-67`）。
- `saplingIsBonemealSuccess` —— `return world.random.nextFloat() < 0.45f`
  （对应 `SaplingBlock.java:69-73`；原版读的是 `level.getRandom()`，服务端与
  `world.random` 同一实体）。
- `saplingBonemeal` —— **不含任何随机门**，只执行 `advanceTree`
  （`SaplingBlock.java:125-134`）：`stage == 0` 时 `stage -> 1`，否则真的长树。

`AzaleaBlock` 同构（`AzaleaBlock.java:42-60`），且它的 `performBonemeal` 本来就是
**无条件** `growTree`（旧实现在 `performBonemeal` 内部多套了一层 0.45 门，属于偏差，
本批次已修正）。

等价性验证（`tests/bonemeal_tests.cpp` 的 `testSaplingSuccessRollMoved`）：

1. 对同一颗种子起两个序列——一个走 `Blocks::OAK_SAPLING.isBonemealSuccess`，
   一个直接 `world.random.nextFloat() < 0.45f`——逐次比较 64 个结果，断言完全相等；
2. 再断言该序列既出现 true 也出现 false（防止退化断言）；
3. 对 `performBonemeal` 断言它**不再**消费随机数：连续 3 次把 `stage=0` 的树苗催熟，
   每次都只做 `stage 0 -> 1`。

`NetherFungusBlock.isBonemealSuccess`（0.4）、`MushroomBlock.isBonemealSuccess`（0.4）
用同样的「双序列 + 逐次比对」方法验证。

### `growWaterPlant`（`BoneMealItem.java:83-144`）

新增 `include/redstone/world/block/bonemeal.hpp` + `src/world/block/bonemeal.cpp`：

- `growWaterPlant(World&, Pos, std::optional<Direction>)` —— 逐条照抄 128 次尝试、
  `j / 16` 次位移、`isCollisionShapeFullBlock` 门、`j == 0 && clickedFace 是水平` 时
  取 `#minecraft:wall_corals`、否则 `random.nextInt(4) == 0` 时取
  `#minecraft:underwater_bonemeals`、墙扇朝向最多 4 次修正、
  `SEAGRASS` 在 `random.nextInt(10) == 0` 时转高海草。
- `hasSpreadableNeighbourPos` / `findSpreadableNeighbourPos` ——
  对应 `BonemealableBlock.java:20-40`；后者用 `Util.shuffledCopy` 的 Fisher-Yates
  （`random.nextInt(i + 1)`）打乱 `Direction.Plane.HORIZONTAL` 的四个方向。

两个标签在这里以**静态表**落地（`kWallCorals` 5 项、`kUnderwaterBonemeals` 11 项），
内容与 `src/generated/block_tag_sources.inc:227,231` 的 26.1 导出逐条一致，
而不是在热路径上枚举标签表。

### 补齐的骨粉分支

逐条对照下表（三个槽位总是同时绑定，因为原版 `BonemealableBlock` 是一个接口）：

| 方块 | 对照 Java | 绑定内容 |
|---|---|---|
| `wheat` / `carrots` / `potatoes` | `CropBlock.java:173-186` | valid: `age < 7`；perform: `min(7, age + Mth.nextInt(2,5))` |
| `beetroots` | `CropBlock.java` + `Blocks.java` | valid: `age < 3`；perform: `+1` |
| `pumpkin_stem` / `melon_stem` | `StemBlock.java:114-132` | valid: `age != 7`；perform: `min(7, age + Mth.nextInt(2,5))` |
| `sweet_berry_bush` | `SweetBerryBushBlock.java:147-161` | valid: `age < 3 && above.isAir()`；perform: `min(3, age+1)` |
| `cocoa` | `CocoaBlock.java:107-120` | valid: `age < 2`；perform: `age+1` |
| `bamboo_sapling` | `BambooSaplingBlock.java:76-93` | perform: 上方放 `bamboo[leaves=small]` |
| `bamboo` | `BambooStalkBlock.java:157-192, 217-236` | valid: `heightAbove+heightBelow+1 < 16 && top.stage != 1 && insideBuildHeight && empty` |
| `mangrove_propagule` | `MangrovePropaguleBlock`（继承 sapling 判定） | 沿用 sapling 的 valid/success |
| 全部树苗 | `SaplingBlock.java:59-73, 125-134` | 见上文 0.45 迁移 |
| `azalea` / `flowering_azalea` | `AzaleaBlock.java:42-60` | 见上文 0.45 迁移 |
| `cave_vines` / `cave_vines_plant` | `CaveVinesBlock` / `CaveVinesPlantBlock` | valid: `berries != true` |
| `kelp` / `kelp_plant` | `GrowingPlantHeadBlock.java:113-135` + `GrowingPlantBodyBlock.java:68-90` | 向上、长进 `WATER` |
| `weeping_vines` / `_plant` | 同上 | 向下、长进 `AIR` |
| `twisting_vines` / `_plant` | 同上 | 向上、长进 `AIR` |
| `short_grass` / `fern` | `TallGrassBlock.java:33-46` | valid: `canSurvive && above.isAir()`；perform: `DoublePlantBlock.placeAt` |
| `seagrass` | `SeagrassBlock.java:76-99` | valid: `above.is(WATER)`；perform: 转 `tall_seagrass` |
| `sea_pickle` | `SeaPickleBlock.java:124-170` | valid: `!isDead && below in #coral_blocks`；perform: 5×zSpan 扫描 + `pickles=4` |
| `sunflower`/`lilac`/`rose_bush`/`peony`/`pitcher_plant` | `TallFlowerBlock.java:25-38` | valid/success 恒 true；perform: `popResource` |
| `pink_petals` / `wildflowers` | `FlowerBedBlock.java:84-102` | perform: `amount < 4 ? +1 : popResource` |
| `bush` / `firefly_bush` | `BushBlock.java:33-46`、`FireflyBushBlock.java:50-63` | valid: `hasSpreadableNeighbourPos`；perform: `findSpreadableNeighbourPos` |
| `short_dry_grass` | `ShortDryGrassBlock.java:39-52` | valid: `above.isAir()`；perform: 转 `tall_dry_grass` |
| `tall_dry_grass` | `TallDryGrassBlock.java:39-55` | valid: 蔓延判定 + 上方空气；perform: 邻居放 `short_dry_grass` |
| `rooted_dirt` | `RootedDirtBlock.java:24-37` | valid: `below.isAir()`；perform: 放 `hanging_roots` |
| `pale_hanging_moss` | `HangingMossBlock.java:100-133` | valid: tip 下方是空气；perform: tip 下方放 `tip=true` |
| `big_dripleaf` | `BigDripleafBlock.java:92-129, 172-191` | valid: `canGrowInto(above)`；perform: `placeStem + place` |
| `big_dripleaf_stem` | `BigDripleafStemBlock.java:101-122` | valid: 找到 head 后 `canPlaceAt(head.above)` |
| `small_dripleaf` | `SmallDripleafBlock.java:114-136` | valid 恒 true；perform: 清 above 流体 + `placeWithRandomHeight` |
| `netherrack` | `NetherrackBlock.java:26-73` | valid: 上方 `propagatesSkylightDown` + 3×3×3 内有 `nylium`；perform: 转对应菌岩 |

`Biome#getBoneMealFeatures`、`moss` 蔓延等仍缺的路径见下文 TODO。

### `item_use.cpp` 的使用流程

`boneMealUseOn` 现在严格按 `BoneMealItem.useOn`（`BoneMealItem.java:36-64`）：

1. `growCrop(world, pos)`：先 `isValidBonemealTarget`，再 `isBonemealSuccess`，
   最后（且仅在 success 为 true 时）`performBonemeal`。
   **注意**：只要 `isValidBonemealTarget` 为 true，原版就 `itemStack.shrink(1)` 并返回
   `SUCCESS`——即使 `isBonemealSuccess` 为 false。本实现保持同一语义。
2. `growCrop` 返回 false 时，检查 `clickedState.isFaceSturdy(level, pos, clickedFace)`，
   成立则对**被点击面的相邻格**调用 `growWaterPlant`。

两处 `levelEvent(1505, ...)` 与 `GameEvent.ITEM_INTERACT_FINISH` 以 `// TODO` 保留在
对应位置（`BoneMealItem.java:44-45, 55-56`），分别阻塞于 Batch 6（GameEvent）与
Batch 11（levelEvent）。

## B2 `CollisionContext`（M10）

### 接口设计

新增 `include/redstone/world/level/collision_context.hpp` +
`src/world/level/collision_context.cpp`，逐条对齐 `CollisionContext.java` 与
`EntityCollisionContext.java`：

| 成员 | 对应原版 |
|---|---|
| `static const CollisionContext& empty()` | `CollisionContext.empty()`（`Empty.WITHOUT_FLUID_COLLISIONS`） |
| `static const CollisionContext& emptyWithFluidCollisions()` | `CollisionContext.emptyWithFluidCollisions()` |
| `static CollisionContext of(const Entity*)` | `CollisionContext.of(Entity)` |
| `static CollisionContext of(const Entity*, bool)` | `CollisionContext.of(Entity, boolean)` |
| `static CollisionContext withPosition(const Entity*, double)` | `CollisionContext.withPosition(Entity, double)`（**placement = true**） |
| `static CollisionContext placementContext(const Entity*)` | `CollisionContext.placementContext(Player)` |
| `isDescending()` | `entity.isDescending()` = `isShiftKeyDown()` |
| `isPlacement()` | `EntityCollisionContext.isPlacement` |
| `alwaysCollideWithFluid()` | `EntityCollisionContext.alwaysCollideWithFluid` |
| `isHoldingItem(const Item&)` | `heldItem.is(item)` |
| `canStandOnFluid(above, fluid)` | `livingEntity.canStandOnFluid(fluid) && !above.getType().isSame(fluid.getType())` |
| `isAbove(shape, pos, default)` | `entityBottom > pos.getY() + shape.max(Axis.Y) - 1.0E-5F` |
| `entity()` / `entityBottom()` | `EntityCollisionContext.getEntity()` / 私有 `entityBottom` |

`empty()` / `emptyWithFluidCollisions()` 返回**单例引用**：原版对应两个 `static final`
常量，`isAbove` 对空上下文返回 `defaultValue`（`EntityCollisionContext.Empty` 的覆写）。

### 方块覆写槽位

原任务要求把 `GetCollisionShapeFn` / `GetShapeFn` 放进 `BlockBehaviours`。
**实际放在新的 `BlockShapeBehaviours`（`include/redstone/core/shapes.hpp`）**，原因：

`block.hpp` 里 `VoxelShape` 不可见——`engine_types.hpp`（定义 `VoxelShape`）反过来
`#include` 了 `block.hpp`，两者是硬循环。`BlockBehaviours` 在 `block.hpp` 里，因此
放不进去。

`BlockShapeBehaviours` 在 `src/core/shapes.cpp` 里按 `Block::index()` 寻址，
由 `detail::bindBlockShapeBehaviours` 在每个方块注册时（`state.cpp` 的 `registerBlock`
末尾，所有其它 `bind*` 之后）写入。`blockShapeBehaviours(const Block&)` 是只读查询入口。

### `shapes.cpp` 的新重载

- `VoxelShape collisionShape(World&, Pos, const BlockState&)` —— 保留，语义等于
  `collisionShape(..., CollisionContext::empty())`（`tests/collision_context_tests.cpp`
  的 `testLegacyOverloadEqualsEmptyContext` 对 `stone` 与 `scaffolding` 都断言了相等）。
- `VoxelShape collisionShape(World&, Pos, const BlockState&, const CollisionContext&)` ——
  `MOVING_PISTON` 优先走活塞动态形状，然后依次 `getCollisionShape` -> `getShape` ->
  静态形状。
- `VoxelShape outlineShape(World&, Pos, const BlockState&, const CollisionContext&)` ——
  依次 `getShape` -> 静态轮廓。
- `bool faceSturdy(World&, Pos, const BlockState&, Direction, const CollisionContext&, SupportType)`。

### 绑定了 context 依赖行为的方块

| 方块 | 对照 Java | 绑定 |
|---|---|---|
| `scaffolding` | `ScaffoldingBlock.java:140-149` | `getCollisionShape`：`isPlacement -> empty`；`isAbove(block) && !isDescending -> SHAPE_STABLE`；`distance != 0 && bottom && isAbove(SHAPE_BELOW_BLOCK) -> SHAPE_UNSTABLE_BOTTOM`；否则 empty。`getShape`：`isHoldingItem(asItem) ? block : (bottom ? SHAPE_UNSTABLE : SHAPE_STABLE)` |
| `powder_snow` | `PowderSnowBlock.java:115-131` | `!isPlacement && entity`：`fallDistance > 2.5 -> FALLING_COLLISION_SHAPE`；`canEntityWalkOnPowderSnow && isAbove(block, false) && !isDescending -> super`；否则 empty |
| `light` | `LightBlock.java:66-69` | `getShape`：`isHoldingItem(Items.LIGHT) ? Shapes.block() : Shapes.empty()` |
| 全部流体方块 | `LiquidBlock.java:79-93` | `alwaysCollideWithFluid -> Shapes.block()`；`level != 0 -> empty`；否则 `LivingEntity && isAbove(liquidShape) && canStandOnFluid(above, own) -> liquidShape`；否则 empty |

`SHAPE_STABLE` / `SHAPE_UNSTABLE` / `SHAPE_UNSTABLE_BOTTOM` / `SHAPE_BELOW_BLOCK`
四张形状表在 `shapes.cpp` 里按 `ScaffoldingBlock.java:31-39` 的像素值逐条重建；
`FALLING_COLLISION_SHAPE` 按 `PowderSnowBlock.java:50` 为 `0..14.4` 像素。

### 对既有测试的影响

`src/core/shapes.cpp` 影响 `shapes` / `engine` / `fluid` / `entity` / `worldgen` 等多个
CTest。全量回归结论：

- 改动后 `ctest -j8` **97/97 通过**（原 95 + `bonemeal` + `collision_context`）。
- 既有 95 个测试**一个都没有修改断言**；唯一改动的既有测试是
  `tests/block_behaviours_tests.cpp` 的骨粉段落（见下）。
- `testLegacyOverloadEqualsEmptyContext` 显式覆盖「旧三参重载 == empty()」这一不变式，
  防止后续把两条入口写出偏差。

## `tests/block_behaviours_tests.cpp` 的断言更新（必须说明）

改动前：

```cpp
assert(Blocks::WHEAT.performBonemeal(world, wheatPos, world.getBlock(wheatPos)));
```

`WHEAT` 的 `performBonemeal` 语义**没有**变化（`CropBlock.java:183-186` 本来就不做
`!isMaxAge` 守卫）。但既然 Batch 2 把契约拆成了三段，这行断言就不再能证明「骨粉可用」。
因此改为先断言 `isValidBonemealTarget` 与 `isBonemealSuccess`，再断言
`performBonemeal` 的年龄推进；并新增两条反向断言（满龄作物 valid 为 false、
`stone` 三段全为 false）。`CAVE_VINES` 的断言同样加了两段判定。

## 明确没做的事（`// TODO` 已在代码中标注）

1. **`performBonemeal` 需要放置 `ConfiguredFeature` 的 6 个方块未接线**：
   `grass_block`、`crimson_nylium` / `warped_nylium`、`moss_block` / `pale_moss_block`、
   `red_mushroom` / `brown_mushroom`、`crimson_fungus` / `warped_fungus`。
   阻塞点：`ConfiguredFeature::place` 的签名是
   `place(WorldGenRegion&, const NoiseBasedChunkGenerator&, seed, rng, pos)`，而
   `WorldGenRegion` 必须持有中心 `ProtoChunk`，实时 `World` 无法构造。
   `FeatureBlockAccess` 抽象层已经存在（`tree_feature.cpp` 的树木/巨型蘑菇就走它），
   但 `feature.cpp` / `feature_extra.cpp` 的地物实现仍直接吃 `WorldGenRegion&`。
   改造它属于 Batch 3 / Batch 7 的前置工作。
   这些方块**只绑定了 `isValidBonemealTarget` / `isBonemealSuccess`**，没有伪造
   `performBonemeal`——骨粉会消耗但植物不长，与原版有可观测差异，属于已知缺口。
2. **`GlowLichenBlock`**（`GlowLichenBlock.java:31-54`）未绑定：需要完整
   `MultifaceSpreader.canSpreadInAnyDirection` 的 `SpreadDirection` 状态机。
3. **`MossyCarpetBlock`**（`MossyCarpetBlock.java:270-286`）未绑定：需要
   `getUpdatedState` / `createTopperWithSideChance` 的整套侧壁状态机（Batch 7）。
4. **`StemBlock.performBonemeal` 到 7 时的即时 `randomTick`**（`StemBlock.java:129-131`）
   未接线：需要 `RandomTickAccess`（当前 `RandomTickFn` 不带 `Random&`，属 Batch 3）。
5. `levelEvent(1505, ...)` 与 `GameEvent.ITEM_INTERACT_FINISH` 只有 `// TODO` 占位
   （Batch 11 / Batch 6）。
6. **`MinecartCollisionContext`**（`CollisionContext.java:26-27` 的矿车分支）未建模，
   `CollisionContext::of(entity)` 对所有实体统一走 `EntityCollisionContext` 语义。
7. **`Strider.getLiquidCollisionShape`**（`Strider.java:332`）未覆写，沿用
   `LivingEntity` 的整方块默认值。
8. `LivingEntity.canStandOnFluid` 在本引擎里挂在 `Mob` 上（`mob.hpp:411`）而不是
   `LivingEntity`；`CollisionContext::canStandOnFluid` 因此按 `Mob` 查询。
   对 26.1 的全部可站立生物语义等价（它们都是 `Mob`），但宿主类不同，记录在此。
9. `EntityCollisionContext.isAbove` 在原版中直接以**方块单位**（`0.0..1.0`，空形状为 `-Infinity`）
   计算 `pos.getY() + shape.max(Axis.Y) - 1.0E-5F`。由于本仓库 `ShapeBox` 内部以像素（`0..16`）存储，
   `shapeMaxY` 在汇总最大值后除以 `16.0`（空形状返回 `-Infinity`）以对齐原版方块单位判定。

## 验证

- `ninja -C build`：0 error，0 新增 warning（同时把 `shapes.cpp` 里从 Batch 1 之前就
  存在的 `orient` 未使用警告标记为 `[[maybe_unused]]`）。
- `ctest --test-dir build --output-on-failure -j8`：**97/97 通过**
  （原 95 + `bonemeal` + `collision_context`）。
- 新增测试文件：`tests/bonemeal_tests.cpp`、`tests/collision_context_tests.cpp`。
