# 方块功能补全执行计划（block-functionality 分支）

> 基于两次只读代码分析（方块差距分析 + 基建依赖分析），对照
> `/home/zhddsj/cpp/net/minecraft/world/level/block/*.java`（322 个类，26.1 原版）。
> 所有结论以**代码实际行为**为准，不采信 `BLOCK_TODO.md` 的叙述与 `supported` 标志。

## 0. 现状校正（先纠正过期认知）

| 旧说法 | 实测 | 证据 |
|---|---|---|
| 547 supported / 621 未支持 | **633 / 535** | `src/generated/blocks_registry.inc` 逐行统计 |
| 树苗成树缺 `TreeGrower` | **已完整实现并接线** | `tree_feature.cpp:1883-2146`、`random_tick.cpp:191-210` |
| 树叶衰减缺战利品表 | **战利品表完备**（1085 张方块表） | `loot_table.cpp:2066-2129`、`tests/loot_tests.cpp:520` |
| 耕地干涸缺降水/生物群系 | **均已实现** | `weather.cpp:254-264`、`random_tick.cpp:935-961` |
| 羊毛火焰传播未做 | **207 条可燃表与 Java 逐条一致** | `random_tick.cpp:1339-1555` vs `FireBlock.java:437` |

**真正缺的是**（分析时）：树叶 `updateShape -> updateDistance`、以及下文 10 类新机制。
树叶整条传播链已在 `block-functionality` 分支补齐（见 [batch6-leaves-eyeblossom-light-docs.md](batch6-leaves-eyeblossom-light-docs.md)）；
`grep -rn '"distance"' src/` 现在有输出。

**另发现真 bug**：`world_tick.cpp:463-469` 的 `tickPrecipitation` Y 坐标用了 `(idx>>8)&15`，
应为 `minY + (val>>16 & 15)`（对照 `Level.java:1071-1075`）——降水刻全部落在世界底部。

## 1. 待建新机制（先行标注，按阻塞方块数排序）

| # | 机制 | 现状 | 阻塞方块 | 风险 |
|---|---|---|---|---|
| M1 | `rotate`/`mirror` 公共接口 | 仅 `jigsaw.cpp:219/292` 匿名命名空间内，`Block` 无成员 | ~150 | 低（纯函数） |
| M2 | `BlockEntityType` 扩容 13→49 | 枚举 13 种，201 个方块带标记、188 个绑到 `Unknown` | ~163 | **极高**（碰 `terrain_codec.cpp`） |
| M3 | 方块音效 / `levelEvent` | 零实现（`grep playSound` = 0） | ~78 | 中（需 `sound_event` 注册表导出） |
| M4 | 动态形状 `getShape(state,level,pos,ctx)` + `getOffset` | 只有静态表 | ~70 | 中（碰 `shapes.cpp`） |
| M5 | `gameEvent` / 振动 | 零实现（现有 `sendGameEvent` 是天气包） | ~39 | 中（需 `game_event` 注册表） |
| M6 | `spawnAfterBreak` / 方块经验 | 无方块侧回调 | ≥17 | 低 |
| M7 | 粒子 / `animateTick` | 零实现 | ~14 | 低（服务端不可观测） |
| M8 | `Bonemealable` 两段式契约 | 只有 `performBonemeal`，缺两个判定 + 水下骨粉 | ~11 | 中 |
| M9 | `EnvironmentAttributes` 通用查询 | 只有 `dayTime()` | ~8 | 中 |
| M10 | `CollisionContext` | 完全不存在 | 4 族 | 中（碰 `shapes.cpp`） |

## 2. 批次计划（按依赖树排序，每批一个子智能体，做完即提交）

### Batch 1 — 基建 A：零依赖低风险
- M6 `getDrops` 覆写槽 + `spawnAfterBreak`（矿石 16 + 刷怪笼）
- M1 `rotate`/`mirror` 公共接口（提到 `BlockBehaviours`，jigsaw 复用）
- `getAnalogOutputSignal` 补齐 8 类（furnace/smoker/blast_furnace 的 BE 已存在，只需接线）
- 修 `tickPrecipitation` Y 坐标 bug
- 活塞 `Ignore` 语义 + 成对方块（bed/door）

### Batch 2 — 基建 B：骨粉与碰撞上下文
- M8 `isValidBonemealTarget` / `isBonemealSuccess` 两段式 + `growWaterPlant`
- M10 `CollisionContext`（scaffolding/light/powder_snow/liquid）

### Batch 3 — 基建 C：tick 随机源（破坏性签名变更，需同步改全部绑定）
- `ScheduledTickFn` 加 `Random&`
- 补 25 个缺失的 `tick` 绑定

### Batch 4 — M2 BlockEntity 框架扩容（最高风险，单独一批）
- `BlockEntityType` 枚举 + `kTypeDescs` + `bindBlockEntityType` 扩到 49 种

### Batch 5 — M2 纯存储型 BlockEntity ✅ 已完成
告示牌(48)、旗帜(32)、头颅(14)、床(16)、营火、蜂巢、讲台、唱片机、饰纹陶罐、
雕纹书架、书架、可疑方块、铜傀儡雕像 — 共 13 种，
见 `docs/batch5-storage-block-entities.md`。

### Batch 6 — M5 GameEvent 核心 + 接线
- `GameEvent` 注册表 + Dispatcher（需新增 probe 导出）
- 门/栅栏门/活板门/按钮/拉杆/压力板的 `BLOCK_OPEN/CLOSE/ACTIVATE`

### Batch 7 — 纯方块逻辑：植物族（零新机制）
甘蔗/仙人掌/可可果/竹子 `updateShape`、紫水晶簇、蘑菇 `canSurvive`、
海带/海带茎/气泡柱/海草、睡莲、珊瑚、海泡菜、苔藓蔓延
（树叶 `updateDistance` 与眼花昼夜切换已提前在 Batch 6 补齐）

### Batch 8 — 纯方块逻辑：建筑与交互族（零新机制）
门/活板门/床 `getStateForPlacement`、绊线与绊线钩 `updateShape`、阳光探测器 `tick`、
避雷针、炼药锅、蜡烛、脚手架、梯子、铁砧、蛋糕、唱片机、末影箱

### Batch 9 — M2 容器型 BlockEntity
雕纹书架、合成器、讲台、唱片机、饰纹陶罐 + 对应菜单

### Batch 10 — M2 复杂 BlockEntity
指令方块、结构方块、拼图方块、信标、潮涌核心、末地传送门、附魔台、宝库、试炼刷怪笼

### Batch 11 — M3 + M7 表现层（服务端可选）
`World::levelEvent` / `playSound` / `sendParticles` + `sound_event` 注册表导出

## 3. 每批验收门槛
1. `ninja -C build` 0 error、0 新增 warning
2. `ctest --test-dir build --output-on-failure -j8` 全绿（当前 93 个）
3. 新增行为必须有断言测试
4. 未实现路径保留 `// TODO` 并更新 `docs/`
5. 提交一次

## 4. 红线
- 不得用简化实现冒充完成；`supported` 从 false→true 必须伴随真实行为实现
- 26.1 键名 / Tag 类型 / DataVersion 4786 不变
- 不得破坏 `compoundOrder` 保序
- 新增 BE 类型必须同步 `terrain_codec.cpp`，否则含未知 BE 的区块会被整块拒绝加载

## 批次文档索引

每批一个子智能体，完成后独立提交并跑全量 CTest。

| 批次 | commit | 交付文档 | 测试数 |
|---|---|---|---|
| Batch 1 | `ed87e9a` | [batch1-infrastructure.md](batch1-infrastructure.md) | 95 |
| Batch 2 | `1caaa16` | [batch2-bonemeal-collision.md](batch2-bonemeal-collision.md) | 97 |
| Batch 3 | `3851698` | [batch3-tick-random-and-bindings.md](batch3-tick-random-and-bindings.md) | 98 |
| Batch 4 | `73e077d` | [batch4-block-entity-registry.md](batch4-block-entity-registry.md) | 99 |
| Batch 5 | `5e2c406` | [batch5-storage-block-entities.md](batch5-storage-block-entities.md) | 100 |

### 与本文开头「现状校正」相关的事实

- `Block::supported()` 为 **633 true / 535 false**（统计 `src/generated/blocks_registry.inc`），不是 547/621。
- 树苗成树、耕地降水分支、战利品表**均已实现**；此前的「未实现」记录有误，已在 `BLOCK_TODO.md` 与 `docs/compatibility.md` 修正。
- 树叶**自然衰减**在分析时尚缺 `updateShape -> scheduleTick(1) -> tick -> updateDistance` 整条链，现已实现。
