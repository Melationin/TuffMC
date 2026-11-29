# TuffMC — 26.1 行为基线与兼容边界

本文档记录 **TuffMC** 当前已实现的 26.1 行为契约与验证边界。长期目标形态见 [AGENTS.md](../AGENTS.md) 第 1 节，分期路线见 [PLAN.md](../PLAN.md)，逐方块/逐物品缺口见 [BLOCK_TODO.md](../BLOCK_TODO.md) 与 [ITEM_TODO.md](../ITEM_TODO.md)。

> **证据分级原则**：所有兼容性结论严格区分三类证据——**26.1 Java 源码对照**、**C++ CTest 回归（当前 102 项）**、**真实 26.1 JVM 服务端差分**。未运行真服逐刻差分的系统不声称原版等价。

---

## 1. 必须保留的刻阶段与更新语义

`World::tick()` 严格对齐 `ServerLevel.tick` 顺序：

1. 推进 `gameTime` 与共享世界时钟（多维度由 `ServerWorldSet` 单次推进）
2. **方块计划刻**（`LevelTicks` / `LevelChunkTicks`，每刻上限 65,536，按 `triggerTick` / `priority` / `subTickOrder` 先收集后执行）
3. **流体计划刻**（独立 `LevelTicks`，与方块刻共享 `nextSubTickCount`，按精确 `Fluid` 身份派发）
4. **区块源刻**（随机刻、加载票状态泵、`WorldGenScheduler` 安装、`LightService` 快照发布）
5. **方块事件（`BlockEvent`）**（按首次插入去重、执行期允许新入队、再次校验目标位置方块与电源，成功事件立即通知网络观察者）
6. **实体刻**（`EntityTickList` 快照语义：刻内新增延后一刻，未达 `EntityTicking` 区块暂停）
7. **方块实体刻**（移动活塞扫掠/推进、容器休眠/活跃刻、幽匿振动/蔓延与其余通用方块实体刻）
8. **实体管理与周期清理**

**更新通知绝不合并为单一泛化刷新**：
- `Level.setBlock` flags、回调、`BlockEntity` 生命周期（`onLoaded` / `onAttach` / `preRemoveSideEffects` / `onDetach`）与递归深度严格分离。
- `CollectingNeighborUpdater`（`UPDATE_ORDER`）与 `Block.UPDATE_SHAPE_ORDER` 分别对照；`neighborChanged`、`updateShape`、`updateIndirectNeighbourShapes`、`onPlace`、`affectNeighborsAfterRemoval` 各自独立。
- 默认采用非实验性红石规则；哈希表跨区块迭代顺序不要求与 JVM 一致，但局部方向顺序、事件顺序与 `subTickOrder` 保持对齐。

---

## 2. 子系统当前实现与已知边界

| 子系统 | 当前已实现 | 明确未实现 / `TODO` | 验证证据 |
|---|---|---|---|
| **方块、红石与活塞** | 1,168 方块 / 29,873 状态注册、全量静态碰撞/轮廓形状与光学元数据；活塞 12 格上限、准连接、粘液/蜂蜜分离与实体扫掠推动、短脉冲丢块、地毯复制、侦测器/比较器/中继器/音符盒/红石线/开关/门类/铁轨；全量随机刻与树叶衰减/眼球花 | `LevelEvent` 广播、方块音效与粒子（`Batch 11`）；实验性红石规则；535 个尚未审计 `supported=true` 的复杂方块细节（见 [BLOCK_TODO.md](../BLOCK_TODO.md)） | 源码对照 + CTest + 地毯复制等真服 26.1 差分 |
| **方块事件与游戏事件** | 全量 26.1 `BlockEvent`（活塞、音符盒、箱子/陷阱箱、潜影盒、饰纹陶罐、钟、末影箱、刷怪笼、末地折跃门）；全量 60 项 `GameEvent` / 5 标签、区段 `GameEventDispatcher`、`VibrationSystem`（6 射线 DDA 羊毛遮挡、潜行/减震、3×3 区块门控）、四个幽匿方块与方块实体、紫水晶共振、`SculkSpreader`、`WardenSpawnTracker` | `Warden` 实体本体、`SPAWN_WARDENS` 规则、振动粒子包、进度触发器，以及尚未建模的 7 项实体事件（`Step` / `Swim` / `Splash` / `Flap` / `ElytraGlide` / `InstrumentPlay` / `LightningStrike`） | 源码对照 + `game_event` / `sculk_blocks` / `block_entity` CTest（未跑真服差分） |
| **流体** | 水/岩浆状态、独立流体计划刻、`FlowingFluid` 传播与坡度、黑曜石/圆石/玄武岩反应、含水宿主与 Anvil / Litematic 导入（见 [fluid-testing.md](fluid-testing.md)） | 流体对实体推流；F-9a / F-9b 全量真服补证与同阶段性能对跑（见 [fluid-acceptance.md](fluid-acceptance.md)） | 源码对照 + CTest + 核心用例（W-01/02, M-01/03, H-01, 双观察者）真服差分 |
| **光照** | 双光层（方块光/天空光）后台线程 `LightService`、4-bit 压缩快照、零几何镜像直读、Anvil 光照层读写与协议 775 初包/增量包（见 [light-engine.md](light-engine.md)） | 多维度独立光学实例；L-4 终期全量真服差分与整图 `interop-world` 验收 | 源码对照 + `light` / `light_protocol` / `sky_light_differential` CTest |
| **世界生成** | 噪声路由、密度函数、生物群系源、地表规则、雕刻器、结构/地物、`WorldGenScheduler` 并行推进与 `InitializeLight`/`Light` 对接（见 [worldgen-model.md](worldgen-model.md)） | 部分结构/地物、生成期方块实体与 `SPAWN` 初始生物全量差分；生成器邻居视图仅读磁盘 | 源码对照 + `worldgen_*` CTest（未跑整图真服差分） |
| **多维度、加载票与存档** | 26.1 维度类型与 `ServerWorldSet`、POI 索引与 `poi/*.mca`、下界传送门识别/寻址/跨维传送；`TicketSourceManager`（33/32/31 等级）与 `WorldChunkManager` 异步 Anvil 读写（`--ticketed-world`）；`world_clocks.dat` 与 `/tick` / `/time` | 传送门目标未加载时自动加载建门、末地传送门跨维、通用 `DataFixer`、跨 region 事务原子性、睡眠跳转与在线 `/gamerule` 修改 | 源码对照 + `dimension` / `poi` / `portal` / `tickets` / `storage` / `world_clock` CTest |
| **实体、AI 与物品** | 简单实体、投射物、载具、装饰实体、`LivingEntity`、`ServerPlayer`、寻路与 AI 框架（牲畜/主世界/下界/末地/猪灵/村民）、自然/自定义刷怪；全量 1,506 物品与 207 标签、战利品表、配方、附魔、药水与统一 `NbtCodec<T>`（见 [entities.md](entities.md)、[ITEM_TODO.md](../ITEM_TODO.md)） | `Warden` / 末影龙 / 凋灵等部分实体、完整服务端玩家生存物理、载具乘客与部分持续使用物品（盾/钓竿/刷子/鞘翅等） | 源码对照 + 对应实体/AI/物品/战利品 CTest（未跑真服差分） |
| **协议 775 服务端** | 原生 TCP `tuff_server`：离线登录、区块与光照分批同步、方块放置/破坏与物品消耗、容器/工作站/交易菜单、实体追踪、`/tick` / `/time` 与切维（见 [protocol775.md](protocol775.md)） | 在线正版认证/加密、完整 `HashedStack` 组件流、音效/粒子全量发包与真服客户端全链路验收 | 源码对照 + `wire` / `protocol` / `protocol_socket` / `protocol_backpressure` CTest + 官方 26.1 codec 回读 |

---

## 3. 核心源码对照索引（上一级只读 26.1 Java 源码）

| 领域 | Java 源码路径（`net/minecraft/...`） |
|---|---|
| 刻顺序与计划刻 | `server/level/ServerLevel.java`、`world/ticks/{LevelTicks,LevelChunkTicks,ScheduledTick,SavedTick}.java` |
| 更新链与方块 | `world/level/{Level,chunk/LevelChunk}.java`、`world/level/redstone/{NeighborUpdater,CollectingNeighborUpdater}.java` |
| 活塞与方块事件 | `world/level/block/piston/{PistonBaseBlock,PistonMovingBlockEntity,PistonStructureResolver}.java`、`world/level/BlockEventData.java` |
| 游戏事件与幽匿 | `world/level/gameevent/{GameEvent,GameEventDispatcher,EuclideanGameEventListenerRegistry}.java`、`vibrations/VibrationSystem.java`、`world/level/block/Sculk*.java` |
| 流体与光照 | `world/level/material/{Fluid,FlowingFluid,WaterFluid,LavaFluid}.java`、`world/level/lighting/{LightEngine,BlockLightEngine,SkyLightEngine}.java` |
| 实体与刷怪 | `world/entity/{Entity,LivingEntity,Mob,EntityEvent}.java`、`world/level/NaturalSpawner.java` |
| 区块与持久化 | `world/level/chunk/storage/{RegionFile,SerializableChunkData}.java`、`server/level/{ChunkMap,DistanceManager,TicketType}.java` |
