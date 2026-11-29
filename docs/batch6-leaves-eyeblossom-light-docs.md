# Batch 6 — 树叶自然衰减传播、眼花昼夜切换与 Anvil 光照文档校正

对照源码：`/home/zhddsj/cpp/net/minecraft/world/level/block/{LeavesBlock,EyeblossomBlock,FlowerPotBlock,Blocks}.java`（26.1）、
`net/minecraft/world/timeline/Timelines.java`、`net/minecraft/world/attribute/EnvironmentAttributes.java`、
`net/minecraft/util/KeyframeTrackSampler.java`。
总体计划见 [block-functionality-plan.md](block-functionality-plan.md)，
更新顺序基准仍是 [update-order-audit.md](update-order-audit.md)（本轮未改动任何顺序）。

## A. Anvil 光照文档校正（无代码改动）

三条文档（`compatibility.md`、`handover.md`、`protocol775.md`）与 `PLAN.md` 的 L-4c 条目此前宣称
「Anvil 光照导入/写回未实现」。该陈述与代码不符，本轮按实测校正为：

- **读取**：`src/world/chunk/storage.cpp:255-291` 解码 `isLightOn` 与每区段半字节数组，
  `src/world/chunk/terrain_codec.cpp:259` `parseLightLayer` 是独立解码器；
  `src/world/level/chunk_map.cpp:314` 存入 `WorldChunk::persistedLight`；
  `src/world/level/chunk_storage.cpp:858` → `src/world/light/chunk_input.cpp:21`
  → `src/world/light/service.cpp:1554` `applyPersistedChunkLight`。
- **写回**：`src/world/level/chunk_manager/residency_persistence.cpp:1043-1084` 取快照 →
  `src/world/chunk/terrain_codec.cpp:1409` `patchChunkLight`（全零层省略；`isLightOn=false` 时
  清除过时的 `BlockLight`/`SkyLight`）。
- **两条载入路径都生效**：`--ticketed-world` 走 `WorldChunkManager`；旧
  `--world`/`--schematic` 导入经 `World::setChunkPersistedLight`，随后
  `refreshLightSnapshots()` 把区块重新投递给光照引擎时 `makeLightChunkInput` 会带上
  `persistedLight`，所以初始光照同样来自存档而不是重算。
  本轮用独立探针验证了 `light -> import` 与 `import -> light` 两种顺序
  （持久化 `BlockLight=9` 的格子读回 9，而不是重算得到的其它值），
  既有 CTest `world_chunk_manager` 的
  “importWorld preserves persisted isLightOn=1 light on enableLighting” 也覆盖该行为。
- **仍未覆盖**：只读路径不写盘（没有写回问题）；真实 26.1 全图夹具只有单个区域夹具的往返；
  官方 `interop-world` 因含未支持方块（`minecraft:dirt`）仍被 `terrain_codec` 以
  `DecodeStatus::Unsupported` 拒绝。

校正写入位置：`docs/compatibility.md`（时间条目、验收汇总、未实现清单）、
`docs/handover.md` 第 7/10 行（**只改“当前状态”**，第 13 行之后带日期的历史快照段落原样保留）、
`docs/protocol775.md`、`PLAN.md` L-4c、`docs/light-engine.md` 第 7 行。

### 历史快照与当前状态的区分口径

`docs/handover.md` 第 13 行明确写「本文件从“历史交接追加”起的未提交状态、测试数字和 TODO
都是带日期的历史快照，不再代表当前工作区」。因此：

- **可改**：第 3–13 行的「当前状态（2026-11-09）」小节（第 7、10 行在这里）。
- **不可改**：第 15 行「历史交接追加（2026-11-06，归档）」及其后所有小节
  （`## 1. 历史快照`、`## 11. 历史未提交快照` 等）。

本轮只改了第 7、10 行，没有触碰任何带日期的历史段落。

## B. 树叶自然衰减传播

### 属性系统

`distance` **不是新增属性**：`PropertyKind::Distance` 早已存在
（`include/redstone/world/block/property.hpp`，值域 0..7，`src/world/block/state.cpp:189-191`
把 `parseSmallNumber(...) && out <= 7` 作为解析判据），11 种树叶的
`StateDefinition` 也已声明 `distance`（值 `1..7`，默认 `7`，
见 `src/generated/blocks_registry.inc`）。本轮**没有改动 `PropertyKind`、位打包布局或任何生成表**，
`BlockState::packed()` 的移位/掩码与状态总数（29,873）逐字节不变。

注意原版语义：`BlockStateProperties.DISTANCE = IntegerProperty.create("distance", 1, 7)`
的值域是 **1..7**，`0` 从不写进树叶状态——它只出现在
`LeavesBlock.getOptionalDistanceAt` 对 `#prevents_nearby_leaf_decay`（即 `#minecraft:logs`）
返回的 `OptionalInt.of(0)` 里。因此「贴着原木的树叶」= `distance 1`，不是 0。

### 实现（`src/world/block/random_tick.cpp`）

| Java | C++ | 说明 |
|---|---|---|
| `LeavesBlock.getOptionalDistanceAt` | `leavesOptionalDistanceAt` | `#prevents_nearby_leaf_decay` 走世界级标签表（`World::hasBlockTag`，数据包重载后仍生效）→ 0；否则取自身 `distance` |
| `LeavesBlock.updateDistance` | `leavesUpdateDistance` | 六方向 `min(distance)+1`，初值 7，取到 1 立即 break；方向顺序用 `kAllDirections`（`Direction.values()`），**不是** `UPDATE_SHAPE_ORDER` |
| `LeavesBlock.decaying` | `leavesDecaying` | `!persistent && distance == 7` |
| `LeavesBlock.randomTick` | `leavesDecayRandomTick` | `decaying` → `dropResources` + `removeBlock` |
| `LeavesBlock.updateShape` | `leavesUpdateShapeHook` | 条件 `distanceFromNeighbor != 1 \|\| own != distanceFromNeighbor` 时 `scheduleTick(pos, this, 1)` |
| `LeavesBlock.tick` | `leavesTickHook` | `setBlock(pos, updateDistance(...), 3)`，**不 drop、不 remove** |
| `LeavesBlock.getStateForPlacement` | `leavesPlacementState` | `persistent=true` + `waterlogged` 按目标格流体，然后 `updateDistance` |

移除路径只有一条：`leavesDecayRandomTick`。`tick` 只写回距离，之后由随机刻负责移除，
与原版一致（原版 `tick` 同样不 drop/remove）。因此不存在「两套扣减」。

含水状态的水刻由既有的 `World::updateShapeState` 统一调度（`isWaterloggedHost() && waterloggedOf(state)`
→ `scheduleFluidTick`），本轮没有重复排刻，也没有改动该路径。

### 测试（`block_tick`）

- `testLeavesDecayPropagatesFromRemovedLog`：原木 + 6 格走廊，先收敛到 `1..6`；
  移除原木后**逐刻**记录每片树叶的 `distance`，断言 (a) 最终全部消失，
  (b) 至少一片出现「先 <7、后 =7」，(c) 每片的观测序列单调不减。中间态是真的逐层上升。
- `testLeavesPersistentNeverDecays`：`persistent=true` 的 `distance=7` 状态
  `isRandomlyTicking() == false`，20 刻后仍在；对照组 `persistent=false, distance=7` 为 true。
- `testLeavesAdjacentToLogStayAtDistanceOne`：贴着原木的树叶稳定在 `distance=1`，
  且邻居仍是原木时 `updateShape` 不再排刻。
- `testLeavesPlacementIsPersistent`：`getStateForPlacement` 产出 `persistent=true`、
  `distance=1`。
- 既有 `fire_and_growth` 与 `loot` 的 `oak_leaves` 战利品表断言（含 shears/fortune）
  未改动且继续通过。

## C. 眼花（Eyeblossom）昼夜切换

### 复验结论：**不阻塞于 `EnvironmentAttributes` 通用系统**

`EyeblossomBlock.tryChangingState`（`EyeblossomBlock.java:80`）只读**一个**属性：

```java
boolean shouldBeOpen = level.environmentAttributes()
    .getValue(EnvironmentAttributes.EYEBLOSSOM_OPEN, pos).toBoolean(this.type.open);
```

而该属性在 26.1 里：

1. 类型是 `AttributeTypes.TRI_STATE`（`EnvironmentAttributes.java:128-130`），默认 `TriState.DEFAULT`；
2. 唯一数据源是 `Timelines.OVERWORLD_DAY` 的 time-based track
   （`Timelines.java:142`，`12600 -> TRUE`、`23401 -> FALSE`，`period_ticks = 24000`）；
3. `#minecraft:in_overworld` 是唯一引用 `minecraft:day` 的维度标签，
   `in_nether` / `in_end` 只含 `#minecraft:universal`。

所以它**退化为纯昼夜查询**，不需要完整的 `EnvironmentAttributeSystem` 分层采样器。
本轮实现为 `eyeblossomOpenIn(const World &)`：用 Overworld 时钟的维度按 `dayTime % 24000`
判定 `[12600, 23401)`，其它维度返回 `std::nullopt`（即 `TriState.DEFAULT`）。
采样语义按 `AttributeType.TRI_STATE` 的 `LerpFunction.ofStep(1.0F)` 处理：不插值、取起始值、左闭右开。

### 实现

| Java | C++ | 说明 |
|---|---|---|
| `EyeblossomBlock.randomTick` | `eyeblossomRandomTick` | 无 `nextInt(n)==0` 门控（`randomTicks()` 属性即概率门） |
| `EyeblossomBlock.tick` | `eyeblossomTick` | 与 `randomTick` 共用 `tryChangingState` |
| `tryChangingState` | `eyeblossomTryChangeState<Host>` | 切换 + 对 `offset(-3,-2,-3)..(3,2,3)` 内同状态邻近花按 `nextIntBetweenInclusive(sqrt(dist)*5, sqrt(dist)*10)` 重排刻 |
| `FlowerPotBlock.randomTick` | `pottedEyeblossomRandomTick` | 同一判据，只换方块、不排邻近刻 |

两条入口（`RandomTickAccess` 与 `World`）通过 `RandomTickEyeblossomHost` / `WorldEyeblossomHost`
两个轻量宿主复用**同一份** `eyeblossomTryChangeState`，不存在两套判定逻辑。
`RandomTickAccess` 新增一个带默认实现的 `eyeblossomOpen()` 虚函数（默认 `std::nullopt`），
既有测试替身不需要改动。

### 明确留下的 TODO

- `GameEvent.BLOCK_CHANGE`（Batch 6 的 GameEvent 系统）—— 在切换处标注。
- 粒子（`spawnTransformParticle`）与音效（`playSound(longSwitchSound)`，Batch 11 表现层）。
  **注意**：原版在排邻近刻之前会先消费 4 个 `nextDouble()` 生成粒子，本仓库没有粒子系统，
  因此带粒子时邻近重排刻的随机序列与 26.1 不完全一致。该差异已在代码与原版位置对应的
  `// TODO(Batch 11)` 中写明，粒子落地时必须把这一步补回同一位置。
- `entityInside`（蜜蜂中毒效果）未建模，属于实体系统。

### 测试（`block_tick`）

- `testEyeblossomDayNightSwitch`：正午 open→closed、午夜 closed→open、同状态不改写；
  并覆盖关键帧边界 `12599`(白)/`12600`(夜)/`23400`(夜)/`23401`(白)。
- `testEyeblossomSwitchSchedulesNeighbourTicks`：盒内同状态花被重排刻、盒外不被重排，
  且延迟落在 `[11, 22]`（距离 `sqrt(5)` 对应的 `(int)(d*5)..(int)(d*10)`）。
- `testPottedEyeblossomSwitchesVariant`：花盆没有 `tick` 覆写（scheduled tick 不切换），
  但状态声明为随机刻。
- `testEyeblossomNoSwitchInFixedTimeDimensions`：下界维度保持 `TriState.DEFAULT`，永不切换。

## 验证

```bash
ninja -C build
ctest --test-dir build --output-on-failure -j8
```

## 已知的测试不稳定（与本轮改动无关）

`worldgen_spawn_stage`（CTest #74）在机器负载高时间歇失败，断言是
「mob chunk finished saving and left managed residency」。根因是：

```cpp
// tests/worldgen_spawn_stage_tests.cpp:809-815（本轮未修改该文件）
for (int i = 0; i < 40 && !manager.managedChunks().empty(); ++i) {
  manager.serverTick(true, true);
  manager.pump();
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
}
require(manager.managedChunks().empty(), "...");
```

即用「40 × 2 ms ≈ 80 ms 的轮询窗口」等待**异步**区块写盘完成。机器繁忙时该窗口不够，
断言失败。CMake 已为该测试声明 `PROCESSORS 4` 以缓解，但 `ctest -j8` 下仍可能撞上。

本轮做了对照测量（同一台机器、Release、交替运行）：

| 组 | 基线 `85195ab`（无本轮改动） | 本轮改动 |
|---|---|---|
| 交替顺序 A（基线先跑，8 组） | 8 / 8 | 6 / 8 |
| 交替顺序 B（我的改动先跑，12 组） | 10 / 12 | **12 / 12** |
| 单独重复跑（10 组） | 10 / 10 | 9 / 10 |
| 合计 | **43 / 45** | 41 / 45 |

顺序 A 中基线先跑、顺序 B 中我的改动先跑，而「先跑的一方」在 A 里全过、在 B 里全过——
失败跟着**运行顺序/机器负载**走，不跟着代码走。合并后两组差异在统计噪声内。
基线与本轮都单独复现过该失败，因此它是既有的计时不稳定，不是本轮引入的回归。
本轮**没有**为了让测试变绿而放宽断言或修改该测试。

## 明确没做的事

- 没有实现 `EyeblossomBlock.entityInside`（蜜蜂中毒）、粒子、音效、`GameEvent`。
- 没有实现海龟蛋孵化（仍阻塞于 Turtle 实体与 `TURTLE_EGG_HATCH_CHANCE` 环境属性）。
- 没有实现通用 `EnvironmentAttributes` 分层采样器；本轮只落地 `EYEBLOSSOM_OPEN` 这一条
  退化属性，其它属性（`TURTLE_EGG_HATCH_CHANCE`、`CREAKING_ACTIVE` 等）仍为 TODO。
- 没有运行真实 26.1 服务端逐刻差分；结论属于源码逐行对照 + C++ CTest 回归。
- 没有改动 `terrain_codec.cpp` 的 NBT 语义、26.1 键名、Tag 类型、DataVersion 4786 或
  `compoundOrder` 保序；唯一涉及 `terrain_codec.cpp` 的内容是**在文档里引用既有行号**。
