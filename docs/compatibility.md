# TuffMC — 26.1 行为基线与兼容边界

本文档记录 **TuffMC** 当前已实现的 26.1 行为契约与验证边界。长期目标形态见 [AGENTS.md](../AGENTS.md) 第 1 节，分期路线见 [PLAN.md](../PLAN.md)，逐方块/逐物品缺口见 [BLOCK_TODO.md](../BLOCK_TODO.md) 与 [ITEM_TODO.md](../ITEM_TODO.md)。

> **证据分级原则**：所有兼容性结论严格区分三类证据——**26.1 Java 源码对照**、**C++ CTest 回归（当前 148 项）**、**真实 26.1 JVM 服务端差分**。未运行真服逐刻差分的系统不声称原版等价。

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

| 子系统 | 状态 | 当前已实现 | 明确未实现 / 待补 | 验证证据 |
|---|---|---|---|---|
| **方块、红石与活塞** | 完成 | 1,168 方块 / 29,873 状态注册（**1,168 / 1,168（100.0%）全量已审计支持**）、全量静态碰撞/轮廓形状与光学元数据；活塞 12 格上限、准连接、粘液/蜂蜜分离与实体扫掠推动、短脉冲丢块、地毯复制、侦测器/比较器/中继器/音符盒/红石线/开关/门类/铁轨；铁/雪傀儡南瓜摆阵、可可果/甜浆果丛（含采摘）/下界疣特色作物、全量随机刻、海绵 BFS 吸水与湿海绵蒸发、海龟蛋/青蛙卵/嗅探兽蛋/干涸恶魂孵化、苍白苔藓毯侧壁与发光地衣多面蔓延、树叶衰减/眼球花及方块音效/破坏与交互粒子 | 实验性红石规则；全量方块真服逐刻差分验收（见 [BLOCK_TODO.md](../BLOCK_TODO.md)） | 源码对照 + CTest（含 `untested_gaps` / `block_inventory`）+ 核心红石真服 26.1 差分 |
| **方块事件、游戏事件与视听广播** | 完成 | 全量 26.1 `BlockEvent`（活塞、音符盒、箱子/陷阱箱、潜影盒、饰纹陶罐、钟、末影箱、刷怪笼、末地折跃门）；全量 60 项 `GameEvent`（含 `Step` / `Swim` / `Splash` / `Flap` / `ElytraGlide` / `InstrumentPlay` / `LightningStrike` 实体事件） / 5 标签、区段 `GameEventDispatcher`、`VibrationSystem`（6 射线 DDA 羊毛遮挡、潜行/减震、3×3 区块门控、振动粒子）、四个幽匿方块与方块实体、紫水晶共振、`SculkSpreader`、`WardenSpawnTracker` 与 `Warden` 实体本体生成（含 `spawn_wardens` 规则）；全量 26.1 `EntityEvent` 命名表与 3 类发包路由范围、全量 43 种 `EntityDataSerializer`；通用 `LevelEvent`（82 常量 + `global_sound_events` 规则）、位置/实体音效与 12 类粒子载荷协议 775 广播 | 进度触发器 | 源码对照 + `level_effects` / `game_event` / `entity_game_events` / `entity_event_and_synched_data_stage1` / `sculk_blocks` / `boss_and_warden` / `wire` / `protocol` CTest + 官方 26.1 Codec 22/22 回读校验 |
| **光照** | 完成 | 按维度独立的双光层（方块光/天空光）后台线程 `LightService`、4-bit 压缩快照、零几何镜像直读、Anvil 光照层读写、未完成光照生成块安全落盘与协议 775 初包/增量包（见 [light-engine.md](light-engine.md)） | 整图规模真实 26.1 服务端逐格差分验收 | 源码对照 + `light` / `light_protocol` / `sky_light_differential` / `audit_fixes_world` CTest |
| **流体** | 完成 | 水/岩浆状态、独立流体计划刻、`FlowingFluid` 传播与坡度、黑曜石/圆石/玄武岩反应、含水宿主、Anvil / Litematic 导入，以及实体/物品/经验球/玩家流体推流计算与灭火/摔落清零（见 [fluid-testing.md](fluid-testing.md)） | 复杂水力学边界与同负载性能对跑尚未完成全量 26.1 真服验证 | 源码对照 + `fluid_*` / `untested_gaps` CTest + 核心流体真服差分 |
| **多维度、加载票与存档** | 完成 | 26.1 维度类型与 `ServerWorldSet`、21 种 POI 索引与 `poi/*.mca` 异步加载/对账/写回、下界/末地/折跃门/自定义维度跨维传送、`TicketSourceManager`（33/32/31 等级）、`WorldChunkManager` 异步读写 `region/*.mca` / `entities/*.mca` / `poi/*.mca` / `level.dat` / `world_clocks.dat` / `game_rules.dat` / `chunks.dat`、**多版本通用 `DataFixer` 升级管线**（legacy `Level` 拆包与区块/实体/计划刻迁移至 26.1 DataVersion 4786）及**基于 CRC32 校验的跨 region 两阶段 `AtomicJournal` WAL 崩溃恢复** | 真实长时多人高并发崩溃压测与 26.1 真服差分 | 源码对照 + `dimension` / `poi` / `portal` / `end_portal_and_gateway` / `tickets` / `storage` / `datafixer_and_atomic_save` / `world_clock` / `audit_fixes_world` CTest |
| **命令系统（Brigadier 模式）** | 完成 | 对齐 26.1 Brigadier 架构的 `StringReader` / `CommandContext` / 不可变 `Source` 执行栈、`redirect`/`fork` 链、41 类官方 26.1 参数解析器与完整实体选择器（`@p`/`@r`/`@a`/`@e`/`@s`/`@n` + 全量过滤谓词、`~`/`^` 坐标与 SNBT 匹配）；完整注册世界与实体/脚本内置命令（含 `/setblock`、`/fill`、`/clone`、`/forceload`、`/worldborder`、`/locate`、`/place`、`/reload`、`/datapack`、`/trigger`、`/seed`、`/setworldspawn`、`/defaultgamemode`、`/help`、`/tp`、`/kill`、`/damage`、`/give`、全 41 格 `/clear`、`/item`、`/xp`、`/tag`、`/ride`、`/scoreboard`、`/team`、`/data`、`/function`、`/schedule`、`/title`、`/tellraw`、`/spreadplayers`、`/advancement`、`/particle`、`/playsound`、`/say`、`/list` 与 `/execute` 含 `score`/`store`）及协议 775 全树编码同步 | 真实 26.1 客户端全命令交互差分 | 源码对照 + `command` / `world_and_datapack_commands` / `entity_data_scoreboard_commands` / `wire` / `world_clock_protocol` CTest |
| **实体、AI 与物品** | 完成 | 简单实体、投射物、载具与骑乘（含 4 种功能矿车与 `ItemEntity` 组件持久化）、实体软挤压与拥挤伤害、`LivingEntity`、`ServerPlayer`（**全 41 格背包同步、服务端权威移动/穿墙回滚、爆炸击退与 `playersSleepingPercentage` 多人睡眠跳夜**）、寻路与 AI 框架（**全量 89/89 种生物（含 26.1 `CopperGolem`）**，含末影龙 + `EndDragonFight`、凋灵、监守者、远古守卫者、灾厄村民家族与 26.1 `Raid`/`Raids` 劫掠、`Breeze`/`Creaking`/26.1 新生物、蜜蜂、潜影贝、猪灵、村民）、自然/自定义刷怪；全量 1,506 物品与 207 标签、战利品表、全量 21 类配方、附魔、药水、高级持续使用与特殊物品及统一 `NbtCodec<T>` / 22 项线协议组件（见 [entities.md](entities.md)、[ITEM_TODO.md](../ITEM_TODO.md)） | `DebugStick`/`KnowledgeBook`/`TippedArrow` 等长尾物品与真服差分 | 源码对照 + 对应实体/AI/Boss/劫掠/龙战/物品/战利品/`player_physics_and_sleep` CTest（未跑真服差分） |
| **世界生成** | 完成 | 噪声路由、密度函数、生物群系源、地表规则、雕刻器、`WorldGenScheduler` 并行推进、`SPAWN` 阶段初始生物生成与 `InitializeLight`/`Light` 对接；全部 **16/16** 种原版 `StructureType` 与生成期方块实体（战利品箱、可刷方块、刷怪笼、蜂巢）（见 [worldgen-model.md](worldgen-model.md)） | 生成器邻居视图仅读磁盘；整图同种子真服差分 | 源码对照 + `worldgen_*` CTest（未跑整图真服差分） |
| **长尾方块实体** | 完成 | 49/49 种协议方块实体全部升级为具体零虚表实现（**0 骨架剩余**），覆盖容器/加工/装饰/幽匿、`EndGateway`、`Crafter`、`DaylightDetector`、`EnchantingTable`、`EndPortal`、`MobSpawner`、`CreakingHeart`、`Beacon`（含 `BeaconMenu` 与 `set_beacon`）、`Conduit`、`TrialSpawner`、`Vault`、`CommandBlock`、`StructureBlock`、`Jigsaw`、`TestBlock` 与 `TestInstanceBlock` | 结构/测试方块 `.nbt`/`.snbt` 磁盘落盘、运行时数据驱动 `TRIAL_SPAWNER_CONFIG`/`JigsawPlacement` 模板池注册表与 `SpawnPlacements` 刷怪笼全规则（代码处均已标 `TODO`） | 源码对照 + 11 组新增专题 CTest + `block_entity_registry`（断言 0/49 骨架）+ `audit_fixes_be`（未跑真实 26.1 JVM 服务端差分） |
| **协议 775 服务端** | 完成 | 原生 TCP `tuff_server`：离线与在线加密握手套件（纯 C++20 RSA-1024 / AES-128-CFB8 / Mojang 有符号 SHA-1）、Zlib 帧压缩（`set_compression`）、CRC32C `HashedStack` 组件校验、`poll()` 写线程、区块与光照分批同步、方块放置/破坏与物品消耗、全量功能站与容器菜单、全部操作员方块包（含 `canUseGameMasterBlocks()` 权限与边界校验）、安全 NBT 配额与深度限流、实体追踪、`/tick` / `/time` / `/gamerule` 与切维（见 [protocol775.md](protocol775.md)） | 长期多玩家真实客户端压测与 Mojang 会话服务器线上联调 | 源码对照 + `wire` / `protocol` / `protocol_auth_compression_hash` / `protocol_socket` / `protocol_backpressure` / `station_menus_*` / `block_entities_*` / `audit_fixes_net` CTest + 官方 26.1 codec 回读 |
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
