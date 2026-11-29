# Batch 1 — 零依赖低风险基建（block-functionality 分支）

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/*.java`（26.1）。
本文件只记录**本批次新增/修改**的边界与剩余 `TODO`；`docs/block-functionality-plan.md`
仍是总体计划，`docs/update-order-audit.md` 仍是活塞更新顺序的审计基准（本批次未改动该顺序）。

## A1 `Block::getDrops` 覆写槽 + `spawnAfterBreak`

新增内容：

- `BlockBehaviours::GetDropsFn` / `SpawnAfterBreakFn` 槽位（`include/redstone/world/block/block.hpp`）。
  - `GetDropsFn == nullptr`（默认）表示走战利品表 `World::evaluateBlockLoot`；非空则完全取代它。
  - `Block::getDrops(...)` 返回 `std::optional<std::vector<ItemStack>>`，`nullopt` 表示交给战利品表。
- `Block::spawnAfterBreak(state, pos, tool, dropExperience)` 分派入口。
- `World::getBlockDrops(pos, state, opts)`：对应 `Block.getDrops(...)`，优先 `GetDropsFn` 覆写，
  否则回退 `evaluateBlockLoot`。
- `World::spawnAfterBreak(pos, state, tool, dropExperience)`：对应
  `BlockBehaviour.spawnAfterBreak(...)`，受 `gameRule blockDrops` 门控。
- `World::dropBlockLoot(...)` 现在走 `getBlockDrops` 并在末尾调用 `spawnAfterBreak`，
  对应 `Block.dropResources` 里先掉落物品再 `state.spawnAfterBreak(..., true)` 的顺序。
- `include/redstone/world/block/block_drops.hpp`：`popBlockExperience`（对应 `Block.popExperience` +
  `ExperienceOrb.award` / `getExperienceValue` 分档）。
- `src/world/block/block_drops.cpp`：`DropExperienceBlock` 的 `xpRange` 表、`SpawnerBlock`、
  `RedStoneOreBlock`、`Sculk{ Sensor }` 族与 `InfestedBlock` 的 `spawnAfterBreak` 绑定。

逐条核对的 `DropExperienceBlock` 经验区间（`Blocks.java` 中 `new DropExperienceBlock(...)`）：

| 方块 | IntProvider | 实际取值 |
|---|---|---|
| `gold_ore` / `deepslate_gold_ore` / `iron_ore` / `deepslate_iron_ore` / `copper_ore` / `deepslate_copper_ore` | `ConstantInt.of(0)` | 恒 0（不生成经验球） |
| `coal_ore` / `deepslate_coal_ore` | `UniformInt.of(0, 2)` | 0..2 |
| `nether_gold_ore` | `UniformInt.of(0, 1)` | 0..1 |
| `lapis_ore` / `deepslate_lapis_ore` / `nether_quartz_ore` | `UniformInt.of(2, 5)` | 2..5 |
| `diamond_ore` / `deepslate_diamond_ore` / `emerald_ore` / `deepslate_emerald_ore` | `UniformInt.of(3, 7)` | 3..7 |
| `redstone_ore` / `deepslate_redstone_ore`（`RedStoneOreBlock`） | `UniformInt.of(1, 5)` | 1..5 |
| `spawner`（`SpawnerBlock`） | — | `15 + nextInt(15) + nextInt(15)`，即 15..44 |
| `sculk_sensor` / `calibrated_sculk_sensor` / `sculk_shrieker` / `sculk_catalyst` | `ConstantInt.of(5)` | 恒 5 |

未实现（保留 `// TODO`，没有伪造返回值）：

- `InfestedBlock.spawnAfterBreak` 的 `spawnInfestation`（需要蠹虫实体与
  `EnchantmentTags.PREVENTS_INFESTED_SPAWNS`）。掉落物品仍走战利品表。
- `ExperienceOrb.tryMergeToExisting`（同位置 1×1×1 盒内的经验球合并）：当前总是生成新实体。
  经验**总量**与原版一致，只是实体条数可能更多。
- `EnchantmentHelper.processBlockExperience` 的通用数据驱动效果分量（`BLOCK_EXPERIENCE` +
  `SetValue`）尚未建模；26.1 里唯一携带该效果的附魔是 `silk_touch`（`Enchantments.java:675`，
  `SetValue(0.0F)`），因此当前实现精确等价于「含精准采集则归零」。

## A2 `rotate` / `mirror` 公共接口（M1）

新增内容：

- `include/redstone/world/block/block_transform.hpp` + `src/world/block/block_transform.cpp`：
  通用属性变换 `blockTransformRotate` / `blockTransformMirror` / `blockTransformApply`，
  以及 `rotateDirection` / `mirrorDirection` / `mirrorRotationOf` /
  `mirrorIndexedRotation` / `rotateIndexedRotation` 基元。
- `BlockBehaviours::RotateFn` / `MirrorFn` 槽位；`Block::rotate` / `Block::mirror` 分派。
  默认槽位 = 通用属性变换（facing / axis / orientation / rotation / 四向布尔连接 / rail shape）。
  注意这与原版 `BlockBehaviour` 的默认实现（返回原状态）不同：本引擎把原版分散在 60+ 个子类里
  的通用覆写合并进了默认实现。
- `src/world/block/block_transform_overrides.{hpp,cpp}`：族级覆写，在默认槽位之后登记。
- `Mirror` 枚举从 `worldgen/structure.hpp` 提升到 `world/block/property.hpp`（`redstone::Mirror`），
  使方块行为层与结构模板层共用同一类型；`worldgen` 侧代码无需改动。
- `src/world/levelgen/jigsaw.cpp` 只保留薄适配层（`rotateSingleState` / `mirrorSingleState` /
  `transformBlockState` / `parseFrontAndTop`），实现委托给公共层。

逐条对照的族级覆写：

| 族 | Java 依据 | 语义 |
|---|---|---|
| 楼梯 | `StairBlock.rotate/mirror` | `rotate` 只映射 FACING；`mirror` 在 LEFT_RIGHT+Z 轴 与 FRONT_BACK+X 轴 两种情况下转 180 并交换 SHAPE，其中 **FRONT_BACK 只交换 OUTER_\*，INNER_\* 与 STRAIGHT 保持不变**（原版的非对称点） |
| 门 | `DoorBlock.rotate/mirror` | `rotate` 只映射 FACING；`mirror` 对任何非 NONE 镜像都 `rotate(getRotation(FACING))` 后 `cycle(HINGE)` |
| 活板门 / 栅栏门 | `HorizontalDirectionalBlock` | 只映射 FACING（与通用层一致，显式登记以固定顺序） |
| 栅栏 / 墙 / 铁栏杆 | `CrossCollisionBlock.rotate/mirror` | 四向布尔连接属性旋转/镜像（与通用层一致） |
| 铁轨（普通/动力/探测/激活） | `BaseRailBlock.rotate/mirror(RailShape, ...)` | 逐条复刻 10 种 RailShape 的两张映射表 |
| 藤蔓 | `VineBlock.rotate/mirror` | 四向布尔（与通用层一致） |
| 珊瑚墙扇 / 紫水晶簇 | `BaseCoralWallFanBlock` / `AmethystClusterBlock` | 只映射 FACING（含垂直朝向；绕 Y 旋转不影响垂直方向） |
| 告示牌 / 头颅 / 旗帜 | `StandingSignBlock` / `SkullBlock` / `BannerBlock` | `ROTATION_16` 索引：`(i + steps/4) % 16`、`(i + steps/2) % 16`、`(i + steps*3/4) % 16`；镜像 `Mirror.mirror(int, steps)` |
| 床 / 熔炉族 | `HorizontalDirectionalBlock` | 只映射 FACING |
| 拼图 / 合成器 | `FrontAndTop.fromFrontAndTop` | `orientation` 的 12 项固定枚举表（**不是** `front_top` 字面拼接） |
| 轴方块 | `RotatedPillarBlock.rotatePillar` | 90° 交换 x/z |

**协议不变式**：`blockTransformApply(state, mirror, rotation)` 的求值顺序是
「先 `mirror` 后 `rotate`」，与 `StructureTemplate` 以及 `jigsaw.cpp` 的历史行为一致，
`tests/block_transform_tests.cpp` 对此有断言。

`orientation` 的非法组合（如 `down_up`）不会写入状态：`withOrientation` 在目标属性不接受该值
时保持原状态。原版 `FrontAndTop.fromFrontAndTop` 因为输入只可能来自枚举常量而不会产生非法组合。

## A3 `getAnalogOutputSignal` 补齐

| 方块 | Java 依据 | 实现 |
|---|---|---|
| `furnace` / `smoker` / `blast_furnace` | `AbstractFurnaceBlock.getAnalogOutputSignal` → `AbstractContainerMenu.getRedstoneSignalFromBlockEntity` | 接线到 `containerComparatorSignal`（`containers.cpp`），`AbstractFurnaceBlockEntity` 已存在于 `containers.hpp:126-141` |
| `copper_golem_statue` 及 3 个氧化变体 | `CopperGolemStatueBlock.getAnalogOutputSignal` | `POSE` 枚举序号 + 1（standing=1 … star=4） |
| 全部 `*_candle_cake` | `CandleCakeBlock.getAnalogOutputSignal` | `CakeBlock.FULL_CAKE_SIGNAL = (7 - 0) * 2 = 14` |

仍缺方块实体支撑、**保持无槽位**（`hasAnalogOutputSignal() == false`，比较器读 0）：

- `lectern`：`LecternBlockEntity.getRedstoneSignal`（Batch 5）
- `jukebox`：`JukeboxBlockEntity.getComparatorOutput`（Batch 5）
- `chiseled_bookshelf`：`ChiseledBookShelfBlockEntity.getLastInteractedSlot`（Batch 9）
- `decorated_pot`：容器信号，需 `DecoratedPotBlockEntity`（Batch 5/9）
- `crafter`：`CrafterBlockEntity.getRedstoneSignal`（Batch 9）

关于熔炉：`signal.cpp:231` 原有的 `// TODO` 说「furnace/smoker/blast_furnace 缺 BlockEntity 存储」
已过期（`AbstractFurnaceBlockEntity` 早在 `containers.hpp` 里），本批次已删除该注释并完成接线。

另外记录了 `AbstractFurnaceBlockEntity.getTotalCookTime` / `getCookProgress` **不参与**模拟输出：
26.1 的 `AbstractFurnaceBlock` 直接委托容器信号，不存在按烧炼进度的公式；因此在
`furnaceAnalogOutput` 处用 `// TODO` 注明了这一点，避免后人误加一个原版不存在的 `floor(13 * progress / total)`。

## A4 `tickPrecipitation` 的 Y 坐标 bug

改动前（`src/world/level/world_tick.cpp`）：

```cpp
const int blockIdx = nextRandomBlockIndex();
tickPrecipitation(Pos{entry.x * 16 + (blockIdx & 15),
                      (blockIdx >> 8) & 15,                    // bug: 0..15 绝对 Y
                      entry.z * 16 + ((blockIdx >> 4) & 15)});
```

改动后：

```cpp
const int blockIdx = nextRandomBlockIndex();
const int sectionIndex = std::min(blockIdx >> 16, sectionCount() - 1);
const int sectionBaseY = minY_ + sectionIndex * 16;
tickPrecipitation(Pos{entry.x * 16 + (blockIdx & 15),
                      sectionBaseY + ((blockIdx >> 8) & 15),     // 相对偏移 + 区段基址
                      entry.z * 16 + ((blockIdx >> 4) & 15)});
```

对照 `ServerLevel.tickChunk`（26.1）的 `iceandsnow` 段与 `Level.getBlockRandomPos`：

```java
this.tickPrecipitation(this.getBlockRandomPos(minX, 0, minZ, 15));
// getBlockRandomPos: (xo + (val & 15), yo + (val >> 16 & yMask), zo + (val >> 8 & 15))
```

`yo == 0`，`val >> 16 & 15` 只是**区段内相对偏移**；真实取样高度由 `tickPrecipitation`
内部的 `getHeightmapPos(MOTION_BLOCKING, pos)` 决定。历史实现把打包单元格索引的 Y 位当成
绝对 Y，导致降水刻只作用于 `minY_ .. minY_+15`，世界其余高度的积雪/结冰永不发生。

**测试断言的更新**：

- `tests/weather_tests.cpp` 里既有的 `testTickPrecipitationIceSnowAndCauldron`
  （y≈62/63）与 `testTickChunksPrecipitationLoadUnloadRefresh`（只断言 chunk 访问顺序、
  不断言 Y）在修复后**无需修改即通过**：前者直接调用 `World::tickPrecipitation(Pos)`，
  高度由传入坐标决定；后者只检查 `blockTickPositionReady` 的调用顺序。
- 新增 `testTickChunksPrecipitationSamplesHighSections`：在 y=200 铺石头，先断言直接调用
  `tickPrecipitation` 会在 y=201 生成雪，再循环 `World::tick()` 直到 `tickChunks` 的随机刻
  在 y=201 生成雪，从而覆盖「高 section 也会被采样」。
- **没有**为了迁就旧行为而保留 bug；也没有删除任何既有断言。

仍存在的偏差（`// TODO`）：`nextRandomBlockIndex()` 只产生 12 位打包索引（`>> 16 == 0`），
所以目前 `sectionIndex` 恒为 0、Y 仍集中在最低区段。真正的修复需要让降水刻像原版一样
**每个 section 取一次样**（原版 `tickChunk` 的 `tickBlocks` 段按 section 循环），但那需要
拆分当前 `nextRandomBlockIndex()` 与随机刻共用的 `randValue_` 序列，会改变
`docs/update-order-audit.md` 记录的随机抽取值与既有测试断言，超出本批次「不改变既有更新顺序」
的约束。此处已在代码里写明该限制；高度图取样路径本身（`tickPrecipitation`）已完全正确。

## A5 活塞 `Ignore` 语义 + 成对方块

### `PushReaction.IGNORE` 的核对结论

在 26.1 的 `net/minecraft` 全树里搜索 `PushReaction.IGNORE`：

```
net/minecraft/world/entity/AreaEffectCloud.java:355
net/minecraft/world/entity/decoration/ArmorStand.java:450   (isMarker() ? IGNORE : super)
net/minecraft/world/entity/Display.java:270
net/minecraft/world/entity/Interaction.java:94
net/minecraft/world/entity/Marker.java:58
net/minecraft/world/entity/OminousItemSpawner.java:147
```

**方块侧一个都没有**。`Blocks.java` 里全部 `pushReaction(...)` 实参只有 `NORMAL` /
`DESTROY` / `BLOCK` / `PUSH_ONLY` 四种；`assets/block26_1/block_basics.tsv` 第 7 列
（由 26.1 服务端导出的 `push_reaction`）统计同样是 784 normal / 355 destroy / 13 block /
16 push_only，**0 个 ignore**。`PistonBaseBlock.isPushable` 的 `switch` 里也确实没有
`IGNORE` 分支，因此 IGNORE 方块会落到末尾的 `return !state.hasBlockEntity()`。

任务描述里举的 `moving_piston` 与 `piston_head` 实测都不是 IGNORE：

- `moving_piston`：`pushReaction(PushReaction.BLOCK)`（`Blocks.java:815-829`）
- `piston_head`：`pushReaction(PushReaction.BLOCK)`（`Blocks.java:733`）

`pistonIsPushable` 里新增了显式的 `PushReaction::Ignore` 分支，**语义与原版一致**
（落到 `!hasBlockEntity()`），并加注释说明当前没有被任何方块使用、以及实体侧的 IGNORE
（`PistonMovingBlockEntity` 跳过 `getPistonPushReaction() == IGNORE` 的实体）尚未建模。
没有为了「让枚举被用到」而给任何方块伪造 IGNORE。

### 成对方块（床 / 门 / 高植物）

`PistonStructureResolver` 与 `PistonBaseBlock.isPushable` 原文里**没有任何**成对方块分支；
这三族在 `Blocks.java` 中都是 `PushReaction.DESTROY`，原版只把**当前这一格**加入
`toDestroy`，另一半由各自的 `updateShape` 自行坍塌掉落。

本引擎 `BedBlock` / `DoorBlock` / `DoublePlantBlock` 的 `updateShape` 尚未建模
（见 `docs/block-functionality-plan.md` 的 Batch 7/8），如果只销毁一格，另一半会永远悬空。
因此新增 `addPairedHalfToDestroy`：在**两条** `toDestroy` 路径（`resolve()` 的起点分支与
`addBlockLine` 的前向扫掠）上，把配对的另一半一并加入 `toDestroy`。得到与原版可观测结果
一致的效果：两半一起消失，并各自产出战利品表掉落。

配对位置推导（与 `BedBlock` / `DoorBlock` / `DoublePlantBlock` 的属性定义一致）：

- 床：`part == head ? pos - facing : pos + facing`（`facing` 是床尾指向床头的方向）
- 门：`half == upper ? pos.down : pos.up`
- 高植物：同样的 `half` 规则（要求没有 `hinge` / `facing` / `part`，以排除活板门等）

只销毁一格、伪造另一半、或把配对写进 `isPushable`（会让本该被推的方块被误判为不可推）
都被测试明确排除。

### 更新顺序

`docs/update-order-audit.md` 记录的活塞阶段顺序（276 / 18 / 324 / 82 四个 flag、
destroy → push → head 的通知次序、移动方块实体阶段）**一个字节都没有改**；
本批次只在 `resolve()` 的 `toDestroy` 集合内容上增加了配对的一半。

## 验证

- `ninja -C build`：0 error；本次改动未引入新 warning。
- `ctest --test-dir build --output-on-failure -j8`：**95/95 通过**（原 93 个 + 新增 2 个：
  `block_transform`、`block_drops`）。
- 新增测试文件：`tests/block_transform_tests.cpp`、`tests/block_drops_tests.cpp`；
  扩充：`tests/block_behaviours_tests.cpp`（A3）、`tests/weather_tests.cpp`（A4）、
  `tests/piston_tests.cpp`（A5）。
