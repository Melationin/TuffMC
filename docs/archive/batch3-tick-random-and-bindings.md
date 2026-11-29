# Batch 3 — tick 随机源与 25 个缺失 tick 绑定

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/*.java`（26.1）、
`net/minecraft/server/level/ServerLevel.java`、`net/minecraft/world/level/Level.java`。
本文件只记录**本批次新增/修改**的边界与剩余 `TODO`；
`docs/block-functionality-plan.md` 仍是总体计划，
`docs/update-order-audit.md` 仍是活塞更新顺序的审计基准（本批次未改动该顺序）。

## C1 `ScheduledTickFn` 携带 `Random&`

### 签名变更

```cpp
// before
using ScheduledTickFn = void (*)(World &world, Pos pos, const BlockState &state);
void Block::tick(World &world, Pos pos, const BlockState &state) const;
// after
using ScheduledTickFn = void (*)(World &world, Pos pos, const BlockState &state,
                                 Random &random);
void Block::tick(World &world, Pos pos, const BlockState &state,
                 Random &random) const;
```

对照 `BlockBehaviour.tick(BlockState, ServerLevel, BlockPos, RandomSource)`。
26.1 的 49 个 `tick` 覆写里只有 3 个真正消费 `RandomSource`：
`FrostedIceBlock`、`EyeblossomBlock`、`FrogspawnBlock`。签名仍对所有方块统一携带随机源，
与原版一致。（`EyeblossomBlock` 的槽位在 Batch 6 补齐，见
[batch6-leaves-eyeblossom-light-docs.md](batch6-leaves-eyeblossom-light-docs.md)。）

### 传入的随机源与随机序列消耗顺序

派发点 `World::tickBlockAt`（`src/world/level/level_ticks.cpp`）传入 **`World::random`**，
即本引擎唯一的、与 `ServerLevel.random` 对应的世界级 `Random` 对象。

**没有改变既有随机序列消耗顺序。** 依据：

1. 改签名之前，21 条既有 tick 绑定内部全部**直接读取 `world.random`**
   （观察者、红石火把、中继器、比较器、按钮、压力板、绊线、红石矿、发射器/投掷器、
   堆肥桶、火、紫颂、铁轨、浮冰、下落方块）。改动只是把同一个对象作为参数显式传进去，
   没有新增、删除或重排任何 `nextInt` / `nextFloat` 调用点。
2. 唯一做过实质调用点改写的是 `frostedIceTick`：函数体内 2 处 `world.random.nextInt(...)`
   换成 `random.nextInt(...)`。因为 `random` 就是 `world.random` 的引用，
   求值对象与求值顺序逐字节相同。
3. 验证方式不只是推理——`tests/block_tick_tests.cpp` 的
   `testFrostedIceTickUsesWorldRandom` 对 8 个种子做**双世界对照**：
   A 世界调用 `tick`，B 世界手工按原版顺序消费 `world.random`
   （`nextInt(3)` 融化判定 + `nextInt(21)` 重新调度延迟），
   断言两边排出的计划刻 `trigger` 完全相同；另用 16 个种子断言
   `tick` 确实推进了 `World::random`（若走了别的随机源则状态不会变）。
4. 全量回归 97/97 保持通过（改动前 97/97），没有任何测试需要迁就性修改。

### 影响面

| 类别 | 数量 | 处理 |
|---|---|---|
| 既有 tick 绑定 | **21** 处 | `block_behaviours.cpp` 内 6 个 `WorldBehaviours::*` 静态函数 + 15 个跨 TU 的自由函数 |
| 跨 TU 自由函数声明 | 13 个 × 2 处（声明 + 定义） | `redstone.hpp` / `containers.hpp` / `rail.hpp` 与对应 `.cpp` |
| 测试夹具 | **0** | 全仓库的测试从不给 `behaviours().tick` 赋值，只读判空与经 `Block::tick`/`World::tick` 间接调用 |
| 派发点 | 1 处 | `World::tickBlockAt` |

测试夹具数量为 0 是实测结论，不是省略：`grep -rn 'b\.tick\|\.tick =' tests/` 只有
断言判空的用法（如 `tests/engine_tests.cpp:1412` 的 `Blocks::STONE.behaviours().tick == nullptr`），
不涉及函数指针签名的协变。

## C2 补齐的 tick 绑定

### 真正实现的 14 组（21 个方块单例）

| 方块 | Java 依据 | 实现要点 |
|---|---|---|
| `bubble_column` | `BubbleColumnBlock.java:68 tick` | `updateColumn`：`canOccupy`（bubble_column 或 waterlogged 满格水源 LiquidBlock）→ 按下方 `#enables_bubble_column_push_up` / `#enables_bubble_column_drag_down` 决定 `DRAG`，沿整列向上写同一状态 |
| `kelp` / `kelp_plant` | `GrowingPlantBlock.java:59 tick` | `canSurvive`：下方不能属于 `#cannot_support_kelp`；下方是海带或 `isFaceSturdy(UP)`；否则 `destroyBlock(drop=true)` |
| `scaffolding` | `ScaffoldingBlock.java:121 tick` | `getDistance`（下方脚手架 DISTANCE / `isFaceSturdy(UP)` 返回 0 / 四水平邻取 `min+1`）；`DISTANCE==7` 时若旧值也是 7 则 `FallingBlockEntity::fall`，否则 `destroyBlock`；否则 `state != newState` 时 `setBlock(...,3)` |
| `big_dripleaf` | `BigDripleafBlock.java:204 tick` | 有红石信号 → `Tilt.NONE`；`UNSTABLE`→`PARTIAL`、`PARTIAL`→`FULL` 并 `scheduleTick`（延迟 10/10/100）；`FULL`→`NONE` |
| `big_dripleaf_stem` | `BigDripleafStemBlock.java:95 tick` | `canSurvive`：下方是 stem 或 `#supports_big_dripleaf`，**且**上方是 stem 或 big_dripleaf |
| `frogspawn` | `FrogspawnBlock.java:85 tick` | `mayPlaceOn`：下方流体 `SUPPORTS_FROGSPAWN` 或方块属于 `#supports_frogspawn`，且本格流体为空；成立则孵化（移除方块），否则 `destroyBlock(drop=false)`。**蝌蚪生成见 TODO**（`minecraft:tadpole` 已登记但未 `Supported`） |
| `cactus` | `CactusBlock.java:48 tick` | `canSurvive`：四水平邻不能 `isSolid` 或有岩浆；下方是本方块或 `#supports_cactus`；上方不能是液体 |
| `sugar_cane` | `SugarCaneBlock.java:44 tick` | `canSurvive`：下方同方块即真；否则下方属 `#supports_sugar_cane` 且下方四邻有 `SUPPORTS_SUGAR_CANE_ADJACENTLY` 流体或方块 |
| `farmland` | `FarmlandBlock.java:88 tick` | 上方 `blocksMotion` 且不属 `#maintains_farmland` → 转 `DIRT`。**与 randomTick 的干涸路径不同**，两者都保留 |
| `coral_block`（10 个活变体） | `CoralBlock.java:38 tick` | 四邻 + 上下无水 → 转对应 `dead_*` |
| `coral`（5 个活变体） | `CoralPlantBlock.tick` | `scanForWater`（waterlogged 直接为真）→ 转 `dead_*` 且 `waterlogged=false` |
| `coral_fan`（5 个活变体） | `CoralFanBlock.tick` | 同上（`deadBlock` 族为 `dead_*_coral_fan`） |
| `coral_wall_fan`（5 个活变体） | `CoralWallFanBlock.tick` | 同上，额外保留 `FACING` |
| `dirt_path` | `DirtPathBlock.java:62 tick` | 无条件 `turnToDirt` → `DIRT` |
| `hanging_moss`（`pale_hanging_moss`） | `HangingMossBlock.java:89 tick` | `canStayAtPosition`：上方 `isFaceSturdy(DOWN)` 或仍是本方块；否则 `destroyBlock(drop=true)` |
| `lightning_rod`（4 个氧化等级） | `LightningRodBlock.java:97 tick` | `POWERED=false` 后只通知 `pos.relative(facing.getOpposite())` |
| `tripwire_hook` | `TripWireHookBlock.java:198 tick` | `calculateState(level, pos, state, false, true, -1, null)` 完整复刻：1..41 前向扫描、`attached &= receiverPos > 1`、`powered &= attached`、对端钩子写入 + 双向邻居通知、`wasAttached != attached` 时回写沿途绊线 `ATTACHED` |

`dead_*` 珊瑚在 26.1 里是纯 `Block`（**没有** `tick` 覆写），因此
`DEAD_TUBE_CORAL` / `DEAD_TUBE_CORAL_BLOCK` 等的 tick 槽位保持为空，
`tests/block_tick_tests.cpp` 对此有反向断言。

### 珊瑚活/死变体映射的实现方式

原版通过 `new CoralBlock(deadBlock, ...)` 构造器把死方块存进 `deadBlock` 字段。
本引擎没有构造器注入通道，因此 `deadCoralVariant()` 按 `Blocks` 的命名约定
（`<x>` ↔ `minecraft:dead_<x>`）用 `findBlockByName` 解析。26.1 的 40 个珊瑚方块
命名完全规则，映射一一对应，不会误命中（`tests` 对 block/plant/fan 三族的存活与
死亡两个方向都做了断言）。

### 明确留 `TODO` 的项与阻塞机制

这些方块的 `behaviours().tick` **保持 `nullptr`**，没有用空实现冒充。
`tests/block_tick_tests.cpp` 的 `testNewTickBindingsPresent` 对每一项做反向断言，
防止后人误加。

| 方块 | Java 依据 | 阻塞在哪个未建机制上 |
|---|---|---|
| `lectern` | `LecternBlock.java` | **`LecternBlockEntity`**（Batch 5/9 的 M2 存储型 BE）。`tick` 的全部工作是 `getBlockEntity` 后推进书的展示状态 |
| `chest` / `ender_chest` | `ChestBlock.java:309/366`、`EnderChestBlock.java:170` | **`ChestBlockEntity.recheckOpen`**（BE 开合动画计数）。服务端唯一可观测的副作用是 `open` 属性与容器信号，而这两者当前由 `chestOnPlace` / `containerComparatorSignal` 覆盖；纯动画不可观测。**说明后跳过**，不绑定空槽位 |
| `crafter` | `CrafterBlock.java:96` | **`CrafterBlockEntity`**（Batch 9）：合成槽位、`CRAFTING_TICKS`、禁用槽位 |
| `creaking_heart` | `CreakingHeartBlock.java` | **`Creaking` 实体**（嘎枝）。`tick` 负责唤醒/休眠成对实体 |
| `command_block` | `CommandBlock.java` | **`CommandBlockEntity`**（Batch 10）：`AUTO` 模式 + `UpdateLastExecution` |
| `test_block` | `TestBlock.java` | **`TestBlockEntity`**（Batch 10）：`TestInstanceBlockEntity` 的测试状态机 |
| `turtle_egg` | `TurtleEggBlock.java`（**26.1 里没有 `tick` 覆写**，只有 `randomTick`） | 任务书把它列在 C2 表里，但逐条核对 Java 后确认：`TurtleEggBlock` 仅实现 `randomTick`（已存在的 `tests` 未覆盖），**没有 `tick`**。孵化依赖 `EntityType.TURTLE`（本仓库无海龟实体）。**结论：不需要 tick 绑定；孵化本身阻塞于海龟实体 + `EnvironmentAttributes`**（`shouldUpdateHatchLevel`） |
| `open_eyeblossom` / `closed_eyeblossom` | `EyeblossomBlock.java:71 tick` | **`EnvironmentAttributes.EYEBLOSSOM_OPEN`**（M9 未建）。`tryChangingState` 的第一步就是 `level.environmentAttributes().getValue(...)`；本引擎只有 `dayTime()`，无法对齐「白天闭/夜晚开」的时间线语义。**留 TODO**，不凭空用 `dayTime % 24000` 猜测（原版该属性还受 `Timelines` 与维度影响） |
| `sculk_sensor` / `calibrated_sculk_sensor` | `SculkSensorBlock.java` | **`GameEvent` 注册表 + `VibrationSystem`**（Batch 6 的 M5） |
| `sculk_shrieker` | `SculkShriekerBlock.java` | 同上 + `WardenSpawnTracker` |
| `sculk_catalyst` | `SculkCatalystBlock.java` | 同上 + `SculkSpreader` |
| `sculk_vein` | `MultifaceBlock`（无 tick 覆写） | 26.1 的 `sculk_vein` 是 `MultifaceBlock`，**没有 `tick`**。任务书列出的 `tick` 需求不成立；真正的缺口是 `updateShape`（Batch 7） |

### 其它在实现里保留的 `TODO`

* `batch3DestroyBlock`：`Level.destroyBlock` 的 `GameEvent.BLOCK_DESTROY` 与破坏粒子/音效
  （Batch 6 / Batch 11）。物品掉落本身已按 `Block.dropResources` 走战利品表。
* `frogspawnTick`：`SoundEvents.FROGSPAWN_HATCH`（Batch 11）与
  `FrogspawnBlock.spawnTadpoles`。
  **阻塞点（已实测，不是推测）**：`minecraft:tadpole` 在
  `src/world/entity/mob.cpp:126` 的 `kMobTypeSpecs` 里只有 `kBaby16 | kWater`，
  **没有** `MobSpecFlag::Supported`，因此 `createMob("minecraft:tadpole")` 必然走到
  `redstone: createMob rejected non-mob or unsupported type` 并返回 `nullptr`。
  也就是说蝌蚪在本仓库里是「已登记但未实现行为」的生物。
  强行生成只会打印错误并返回空（属于用空实现冒充），所以这里保留 TODO，
  并且**不消耗** `nextInt(2, 6)` / `nextDouble()` 等随机数——否则会改变随机流而
  影响与随机刻共用的序列。`tests/block_tick_tests.cpp` 的 `testFrogspawnTickHatches`
  断言孵化**不**生成实体、也不推进 `world.random` 之外的消耗。
  （若要真正实现：给 tadpole 加 `Supported` 并接入 `Tadpole` 行为，属实体侧的独立任务。）
* `bigDripleafSetTilt`：`GameEvent.BLOCK_CHANGE`（Batch 6）与
  `SoundEvents.BIG_DRIPLEAF_TILT_UP/DOWN`（Batch 11）。
* `farmlandTick` / `dirtPathTick`：`GameEvent.BLOCK_CHANGE`（Batch 6）。
* `tripWireHookCalculateState`：`emitState` 的 `playSound` 与
  `GameEvent.BLOCK_ACTIVATE/DEACTIVATE/ATTACH/DETACH`（Batch 6 / Batch 11）。
  `TRIPWIRE_DETACH` 的音高 `level.getRandom().nextFloat()` 也因此不消耗随机数——
  这与原版有随机流差异，但该分支只在**拆钩子**时进入，不影响常规 tick 路径。

## C3 降水刻残留问题

### 结论：**不改取数，改写注释；代码形状按原版收紧但不改变随机流**

Batch 1 报告里的残留风险是：`nextRandomBlockIndex()` 只产生 12 位打包索引
（`>> 16 == 0`），所以 `sectionIndex` 恒为 0，降水刻 Y 仍集中在最低区段。

**本次用测试证明这个「风险」没有可观测后果**（不是推理，是断言）：

`World::tickPrecipitation(Pos pos)` 的实现只读 `pos.x` / `pos.z`：

```cpp
const int topY = getHeight(HeightmapType::MotionBlocking, pos.x, pos.z);
```

真实取样高度由高度图决定，入参 Y 完全被丢弃——这与原版
`ServerLevel.tickPrecipitation` 的 `getHeightmapPos(Types.MOTION_BLOCKING, pos)` 一致。

`tests/weather_tests.cpp` 新增 `testTickPrecipitationIgnoresPassedY`：在 y=200 铺石头后，
分别用 `y = -60`（世界底之下）与 `y = 300`（世界顶之上）调用 `tickPrecipitation`，
断言**两次都在 y=201 生成雪**。

### 因此

* **没有**拆分 `randValue_` 序列（那会同时改变 `nextRandomBlockIndex()` 与随机刻共用的随机流，
  破坏 `docs/update-order-audit.md` 的审计基准，却换不到任何行为差异）。
* 把 `tickChunks` 里那段死代码（`sectionIndex` / `sectionBaseY`，`blockIdx >> 16` 恒为 0）
  收紧成与 `Level.getBlockRandomPos(minX, 0, minZ, 15)` **逐位等价**的表达式：
  `x = minX + (val & 15)`、`y = 0 + ((val >> 16) & 15)`、`z = minZ + (val >> 8 & 15)`。
  取数次数、顺序与消耗的随机数值一个都没变（`nextInt(48)` 判定 + 一次 `nextRandomBlockIndex()`），
  只是把 `blockIdx >> 16` 这个恒 0 的死分支删掉。
* 注释改为记录上述已验证结论，并明确说明「为了让 Y 逐 section 取样而拆分序列」的代价。

`docs/update-order-audit.md` 记录的更新顺序未受任何影响：随机刻仍未逐 section 取样，
`randValue_` 序列未拆分，`tickChunks` 的调用点与次数不变。

## 与计划的偏差

1. **`turtle_egg` 不需要 tick 绑定**。任务书把它列在 25 个缺失 `tick` 里，但逐条核对
   `TurtleEggBlock.java` 后确认该类只有 `randomTick`，没有 `tick`。没有为了凑数而
   绑定一个原版不存在的槽位。
2. **`sculk_vein` 同样没有 `tick`**（`MultifaceBlock` 基类无 `tick` 覆写）。
3. **`chest` / `ender_chest` 选择「说明后跳过」而非留 `TODO` 槽位**：原版 `tick` 的全部
   工作是 `ChestBlockEntity.recheckOpen()`（开合动画计数），服务端唯一可观测的
   `open` 属性与容器信号已由既有 `chestOnPlace` / `containerComparatorSignal` 覆盖。
   绑定一个什么都不做的槽位才是「用空实现冒充」。
4. **`coral` 三族按「植物 / 扇 / 墙扇」拆成三条实现**，而不是一条。原因：
   `CoralWallFanBlock.tick` 需要额外保留 `FACING`，`CoralPlantBlock` / `CoralFanBlock`
   共用同一条写入。分族后每条都与对应 Java 类逐行对应。
5. **珊瑚分类用名称判定而非 `BlockClassFlag`**：本引擎没有 `CoralBlock` /
   `CoralPlantBlock` 的 `instanceof` 位，且 `isCoralFan` / `isCoralWallFan` 把活/死变体
   混在一起。用 `dead_` 前缀排除 + 后缀匹配可以精确对应 `Blocks.java` 的 40 个注册项，
   且不需要扩大位域。

## 验证

- `ninja -C build`：0 error，0 新增 warning（把 `frostedIceTick` 的 `Random &random`
  真正用起来，消除了未使用参数警告）。
- `ctest --test-dir build --output-on-failure -j8`：**98/98 通过**
  （原 97 + 新增 `block_tick`）。
- 既有 97 个测试**一个断言都没有修改**。
- 新增测试文件：`tests/block_tick_tests.cpp`（16 个测试函数）。
- 扩充：`tests/weather_tests.cpp`（`testTickPrecipitationIgnoresPassedY`）。

## 明确没做的事

1. 未实现 `lectern` / `crafter` / `creaking_heart` / `command_block` / `test_block` 的
   `tick`（阻塞于对应 BlockEntity / 实体）。
2. 未实现 `sculk_*` 四条 `tick`（阻塞于 Batch 6 的 `GameEvent` 基础设施）。
3. 未实现 `open_eyeblossom` / `closed_eyeblossom` 的昼夜切换（阻塞于 M9
   `EnvironmentAttributes`）。
4. 未生成蝌蚪实体（`minecraft:tadpole` 已登记但缺 `MobSpecFlag::Supported`，
   `createMob` 会拒绝）。
5. 未实现 `GameEvent.BLOCK_CHANGE` / `BLOCK_DESTROY` / `BLOCK_ACTIVATE` 系列
   （Batch 6）。
6. 未实现方块音效（`playTiltSound` / `FROGSPAWN_HATCH` / `TRIPWIRE_CLICK_*`，Batch 11）。
7. 未运行真实 26.1 服务端差分测试；本批次结论属于「源码对照 + C++ CTest 回归」。
