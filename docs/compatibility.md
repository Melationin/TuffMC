# 26.1 行为基线与验收边界

本文件记录**当前已实现的边界**，不是项目目标。项目目标是「对齐 26.1 的 C++ 服务端」（多维度、加载票、世界生成、保存、时间、光照），见 [AGENTS.md](../AGENTS.md) 第 1 节与 [PLAN.md](../PLAN.md)。本文中写「未实现」的系统只表示**当前阶段**尚未实现，不代表被排除在项目之外。

## 必须保留的阶段与顺序

`ServerLevel.tick` 中本项目关注的顺序为：推进 gameTime → block scheduled ticks（每刻上限 65536）→ fluid scheduled ticks → chunkSource.tick → block events → entities → block entities → entity management。天气、睡眠、袭击等省略的系统需要在实现处标记 TODO。实体阶段现已实际执行简单实体；仍不能将移动活塞方块实体提前到实体阶段或方块事件之前。实体列表按注册顺序刻，刻内新增实体延后一刻，未加载区块的实体暂停，详见 [简单实体、铁轨与物品](entities.md)。

计划刻不是简单的全局按时间排序队列：区块内使用 triggerTick、priority、subTickOrder；到期区块之间用 priority、subTickOrder 决定 drain 次序。先收集本刻待执行项，再执行回调；执行期间新加入的到期刻不能自动混入这次收集。唯一性依据为位置与类型。区块不 tick 时保留待执行刻。

C++ 侧按 `LevelTicks`/`LevelChunkTicks` 实现：每个已加载区块一个容器（`priority_queue` 用 `ScheduledTick.DRAIN_ORDER`，另有 `(pos, type)` 哈希集合做 `UNIQUE_TICK_HASH` 去重），`nextTickForContainer` 只为"头部到期"的区块登记，收集时按 `INTRA_TICK_DRAIN_ORDER` 逐容器 drain（`drainFromCurrentContainer` 比较当前容器头与下一容器头），再统一执行 `toRunThisTick`，上限 65536。`subTickOrder` 来自 `Level.nextSubTickCount` 的单调计数器；存档恢复的刻按 `LevelChunkTicks.unpack` 以每区块 `-N..-1` 的负数基准写入，因此恢复刻总是先于新刻，计数器无需回看已有队列。`unloadChunk` 视为"停止 tick"（与原版区块卸载丢弃容器的差异见下文），drain 时用区块已加载判定代替 `LevelTicks` 的 `tickCheck`。

方块事件按首次插入顺序去重，处理过程中产生的新事件允许继续执行；不能处理的区块事件保留到后续。事件必须再次检查当前位置方块类型；活塞事件再次检查电源，不能仅相信入队时状态。

## 更新不是一种通知

- `Level.setBlock` / `LevelChunk.setBlockState`：flags、回调、方块实体移除/创建、递归深度。
- `CollectingNeighborUpdater`：嵌套更新由 addedThisLayer 与栈驱动；多邻居通知可以暂停以处理新层。
- `NeighborUpdater.UPDATE_ORDER` 与 `Block.UPDATE_SHAPE_ORDER`：分别对照，不能混用。
- `neighborChanged`：用于准连接、电源变化等，不等于 shape update。
- `updateShape` 与间接 shape update：侦测器触发、墙体连接、珊瑚支撑依赖这些路径。
- 放置/移除及移动标志：尤其避免活塞移动中错误提前通知或漏通知。

不要求哈希表跨区块迭代顺序一致；局部方向顺序、事件顺序、subTickOrder 仍属于兼容目标。默认以非实验性红石规则为基线，实验 redstone_experiments 另行移植。

## 源码索引（相对上一级）

| 内容 | Java 源码 |
|---|---|
| 世界阶段 | `net/minecraft/server/level/ServerLevel.java` |
| 更新标志与回调 | `net/minecraft/world/level/Level.java`、`chunk/LevelChunk.java`、`block/Block.java` |
| 连锁更新 | `net/minecraft/world/level/redstone/{NeighborUpdater,CollectingNeighborUpdater}.java` |
| 计划刻 | `net/minecraft/world/ticks/{LevelTicks,LevelChunkTicks,ScheduledTick,SavedTick}.java` |
| 活塞 | `net/minecraft/world/level/block/piston/{PistonBaseBlock,PistonHeadBlock,MovingPistonBlock,PistonStructureResolver}.java` |
| 移动方块实体 | `net/minecraft/world/level/block/piston/PistonMovingBlockEntity.java` |
| 侦测器/音符盒/TNT | `net/minecraft/world/level/block/{ObserverBlock,NoteBlock,TntBlock}.java` |
| 实体阶段与实体列表 | `net/minecraft/server/level/ServerLevel.java`、`world/level/entity/EntityTickList.java` |
| 实体基础/物品/TNT/下落方块 | `net/minecraft/world/entity/{Entity,EntityDimensions}.java`、`entity/item/{ItemEntity,PrimedTnt,FallingBlockEntity}.java` |
| 矿车 | `net/minecraft/world/entity/vehicle/minecart/{AbstractMinecart,Minecart,OldMinecartBehavior}.java`、`vehicle/VehicleEntity.java` |
| 铁轨 | `net/minecraft/world/level/block/{BaseRailBlock,RailBlock,PoweredRailBlock,DetectorRailBlock,RailState}.java` |
| 爆炸 | `net/minecraft/world/level/{ServerExplosion,Explosion,ExplosionDamageCalculator}.java` |
| 区块读取 | `net/minecraft/world/level/chunk/storage/{RegionFile,SerializableChunkData}.java` |
| 压缩索引 | `net/minecraft/world/level/chunk/storage/RegionFileVersion.java` |

## 分阶段验收

1. 编译与 CTest：存储边界、脉冲延迟、更新模式、事件时序、活塞推动/拉回/限制。
2. 固定实际存档回放：导入状态、计划刻和移动中的活塞，逐刻导出比较结果（本版不写回 Minecraft 存档）。
3. 26.1 服务端差分：先用原版服务端命令控制冻结/单步并检查状态与物品；更细的逐回调轨迹使用 Java agent 探针。完整覆盖目标包括准连接、短脉冲丢块、粘液蜂蜜分离、12 方块上限、跨区块与负坐标、侦测器移除/放置、更新抑制。

第 3 项按夹具逐项推进：W-01、M-01、W-02、M-03、H-01 和双观察者已有真实 26.1 差分；其余未跑项及依赖见[流体验收证据](fluid-acceptance.md#5-已知依赖与未跑项逐项)。未列出的分支不能宣称已验证“几乎全部原版特性”。

2026-11-06 已完成用户截图中的地毯复制结构的实际原版 26.1 服务端比较；原版与 C++ 均保留移动后的地毯并产生一个额外地毯物品。现在 C++ 产生的是真实 `ItemEntity`，并由 `piston` CTest 断言。证据见 `validation/vanilla26_1`。其他结构仍主要依赖源码审查与回归测试；更新顺序审查记录见[更新顺序审查](archive/update-order-audit.md)。

## 当前实现与剩余差异

后续新增独立可选原生协议 775 服务端，支持创造编辑和简单实体同步，详见 [原版连接说明](protocol775.md)。网络只观察核心，在原版区块广播阶段合并脏位置，成功方块事件立即发送；没有真实客户端验收。下述未实现的玩家指服务端物理、玩家实体和完整交互系统。

流体阶段 F-1…F-8 已通过当前核心验收：状态、独立计划刻、传播、参数/反应、方块宿主接线、存档读入、差分验证和单例所有权均已实现；测试规格见[水与岩浆对照测试设计](fluid-testing.md)，证据边界与后续 F-9a/F-9b 见[流体验收证据](fluid-acceptance.md)和[路线图](../PLAN.md#阶段-25--流体补充验收)。桶、玩家物品路径、实体推流和 `fluid_ticks` 写回仍未实现。

流体**状态模型与计划刻队列已经实现**（F-1、F-2）：`include/tuff/fluid.hpp` / `src/fluid.cpp` 提供 `Fluid` / `FluidState` / `Fluids` 五个单例，以及 `fluidStateOf(BlockState)` 的 `level=0..15` 解码（`level=0` 源、`1..7` 流动 amount `8-level`、`8..15` 归一到 falling 满态，索引按原版 `Math.min(level,8)` 截断而方块属性保留原值）。`World` 现在有第二条独立的 `LevelTicks`（`fluidTicks`），容器、去重集与 65536 预算都与方块刻分开，在 `World::tick` 中紧随方块刻、早于区块阶段；派发按 `fluidState.is(type)` 精确身份匹配，陈旧刻不触发。查询与排刻不写方块。水与岩浆的**参数差异与反应规则已实现**（F-4）：`FluidTags.WATER`/`LAVA` 作为独立于 `isSame` 的判定面，`canBeReplacedWith` 改用标签；源转换改由世界的 `waterSourceConversion`/`lavaSourceConversion` 开关控制（默认开/关）；`fluidSpreadDelay` 实现岩浆液面抬升时 `nextInt(4) != 0` 的 4 倍延迟；`liquidShouldSpreadLiquid` 实现岩浆遇水成黑曜石（源）/圆石（流动）、下方灵魂土邻接蓝冰成玄武岩。新增 `cobblestone`/`basalt`/`soul_soil`/`blue_ice` 四个方块支撑上述反应。方块侧接线已实现（F-5）：`LiquidBlock` 的放置、`neighborChanged`、`updateShape` 三条路径分别请求流体刻（不合并成统一邻居刷新），三条入口都按**回调传入的 state** 定刻身份而非重读世界；`LevelChunk.setBlockState` 的语义也已对齐——除 flags 512 外每次状态写入都调 `onPlace`（同种液体改 `level` 也算），去重交给 `LevelChunkTicks` 的 (位置, 精确流体) 键。含水宿主按 `LiquidBlockContainer` 接通：`canHoldAnyFluid` 对宿主恒真，`canHoldSpecificFluid` 走 `canPlaceLiquid`（只接受精确 `minecraft:water` 源，流动态与岩浆拒绝），`spreadTo` 对宿主调 `placeLiquid`（写 `waterlogged=true`、flags 3、排自己的水刻）而不是替换方块；`getSpread` 用**目标格算出的流体**判定接受，因此单源侧流（`flowing_water`）不会注入宿主，只有双源转源得到的精确水源会。宿主各自的 `updateShape`（铁轨、墙、地面/墙面枯珊瑚扇）在含水时排水刻；`Level.removeBlock`/`destroyBlock` 写回原流体的 legacy 方块，因此宿主失去支撑或玩家破坏时**保水**而不是变空气。玩家放置宿主按目标格原有流体初始化 `waterlogged`：铁轨与墙要求**精确水源**（`BaseRailBlock.java:139-147`、`WallBlock.java:112-131`），珊瑚扇用的是 **`FluidTags.WATER` + `isFull()`**（`BaseCoralPlantTypeBlock.java:57-62`，`BaseCoralWallFanBlock` 继承），因此 falling `water[level=8]`（流动身份但 amount 8）会浸湿珊瑚扇却不会浸湿铁轨和墙；非满态流水两者都不浸湿。墙与五种枯珊瑚扇补上 `forceSolidOn`。存档与投影的**流体刻已恢复**（F-6）：`fluid_ticks` 按精确流体身份进入独立的流体 `LevelTicks`，`block_ticks` 与 `fluid_ticks` 各自计算 `-N..-1` 的 subTick 基准（`LevelChunk.java:639-641`），显式 `minecraft:empty` 作为真实身份恢复、未知或空名字报错而不静默丢弃；Litematic `PendingFluidTicks` 同样导入并做坐标变换。仍未实现：桶交互与实体推流（测试规格 P1）。

流体**传播算法已实现**（F-3）：`include/tuff/fluid_flow.hpp` / `src/fluid_flow.cpp` 逐方法移植 `FlowingFluid` 的 `tick`、`spread`、`spreadToSides`、`getNewLiquid`、`getSpread`、`getSlopeDistance`、`canPassThroughWall`（含共享面遮挡）、`isWaterHole`、`getHeight`、`getFlow`，`World::tickFluidAt` 已接上 `fluidTick`。水平扩散、退流、瀑布、双源转源、坡度优先、水位重算与流向向量都有 C++ 回归断言。方块侧触发已由 F-5 接通：`LiquidBlock.onPlace` / `neighborChanged` / `updateShape` 会各自请求流体刻，因此正常放置的流体会自行开始流动。默认关闭实验性红石。玩家物理、生物、乘客和一般实体互撞仍不模拟；简单实体（物品、TNT、下落方块、矿车）已实际推进，TNT 爆炸和方块掉落生成真实实体。移动活塞作为方块实体实际执行，并非仅日志占位。实体刻位于方块事件与方块实体之间，详见 [简单实体、铁轨与物品](entities.md)。

后续已添加 Windows 调试客户端（见 client.md）、16 色羊毛地毯、简单实体与四种铁轨。地毯参考 `CarpetBlock.java`、`WoolCarpetBlock.java` 与 `Blocks.java`：下方非空气即可支撑，任意方向的形状更新均检查存活，厚度 1/16，推动反应 NORMAL，失去支撑时生成对应颜色的物品实体。铁轨的碰撞为空，支撑/自动连接/动力/探测/激活行为按源码移植；`waterlogged` 的属性在 F-5 后已接通语义（含水宿主可被源水注入、失去支撑时保水）。

已经区分 Simple（执行时读取状态）与 Full（使用捕获状态）的 neighbor update、可被嵌套层暂停的 Multi update、Shape update、间接形状更新入口、移除/放置回调。更新标志、递归限制、更新总数限制分别处理。已实现本批方块的 shape 路径，包括侦测器调度、音符盒乐器属性、草方块 snowy、墙与珊瑚支撑、活塞头存活。当前支持的方块没有间接形状更新的覆写；接口保留以便未来接入红石线等。

活塞包括 12 方块限制、粘液/蜂蜜分离与分支、准连接、伸出/回缩/丢块事件、每刻 0.5 的移动进度、强制 finalTick、移动实体移除副作用、源/目标通知顺序及结束时重新计算形状。移动方块实体按注册顺序推进，执行过程中新增的实体留到下一次方块实体阶段；区块卸载时暂停，重新加载后恢复。`handlingTick` 在方块事件后、方块实体前清除。移动方块现在会在每次推进进度前处理实体：按 `PistonMath` 计算扫掠区域，执行 `MoverType.PISTON` 的 0.51/轴/刻限制、NOCLIP 碰撞豁免、回缩源活塞的基座挤出，以及粘液块 `causeBounce`（沿移动轴把简单实体速度设为 ±1）和蜂蜜块水平粘性位移。完整实体-实体碰撞和载具乘客仍为 TODO。

以下仍须明确区分：

- 区块与子区块按原版 `LevelChunk`/`LevelChunkSection` 分层，子区块内部是 palette + 索引的压缩存储（单值 0 位、8 位、16 位三档切换，`hasOnlyAir` 快速路径），区块表是哈希表。四张 live heightmap 的下降回扫复用写入已定位区块，16 对齐时跳过空 section 并直接沿目标列读 `Section`，非对齐世界保留逐格路径。每个方块类型是进程级单例 `Block`（对应原版 `Blocks` 的静态字段），构造时按 `StateDefinition` 注册自身与全部状态；`BlockState` 持有 `Block*` 与 32 位注册 ID，拷贝是两个机器字，`state.is(Blocks.SAND)` 就是原版 `getBlock() == Blocks.SAND` 的指针比较，`with` 是 `StateHolder.setValue` 的变体索引转移，属性读取按属性名二分查找。详见下文“方块状态与区块存储”。
- 尚未实现完整随机刻蔓延（如草方块/火焰烧毁蔓延）、天气、睡眠、动态世界边界动画、袭击与完整原版命令系统。多维度基础（`D-1 / D-2`：`DimensionTypeSpec` 26.1 内置/自定义维度类型校验、`world_gen_settings.dat` `dimensions` 解析与 `dimensions/<ns>/<path>` 目录解析、`ServerWorldSet` 多维度容器、共享时钟单次推进、维度 `waterEvaporates` / `fastLava` 语义与协议 775 `ClientboundRespawnPacket` 会话切维方法）、**POI 兴趣点系统（`D-3a`）**（`include/tuff/poi.hpp` / `src/poi.cpp`：21 种原版 `PoiTypes`、扁平状态查表、4 字节压缩条目与小密度线性扫/高密度开放寻址升级、每列 per-type section 位图、`findClosestPortal`、Anvil `poi/r.x.z.mca` NBT 编解码与 `World` 增量维护），以及 **下界传送门语义与跨维度传送（`D-3b`）**（`include/tuff/portal.hpp` / `src/portal.cpp`：`PortalShape` `2×3` 至 `21×21` 框架识别与 `Fire`/`SoulFire` 自动点门、`NetherPortalBlock` 轴向 `updateShape` 级联坍塌与 `entityInside`、`PortalForcer` 基于 POI 的 `16`/`128` 半径搜索及已加载区块中的寻址/平台建门、实体 `portalCooldown=300` / `PortalProcessor`、`1:8`/`8:1` 坐标缩放与 `TicketType::Portal` 半径 3 加载票）均已落地（仅完成 C++ 单元测试/回归，尚未运行真实 26.1 服务端传送门差分）。**当前仍保留 `TODO` 的边界**：目标落点区域未加载时，`PortalForcer` 与跨维传送信道不会自动建门也不会传送实体（按未加载边界安全跳过；世界生成已可用，但传送门仍只搜索已加载区块）；`WorldChunkManager` 异步 `poi/*.mca` 读写挂载、村庄 `DistanceTracker`、`NetherPortalBlock::randomTick` 僵尸猪灵生成、末地传送门/折跃门、火焰蔓延销毁刻与协议玩家物理进门等待延迟（`Session` 仍为无物理创造编辑端）仍为 `TODO`。`--ticketed-world` 可加载带 `region` 目录的多维度；启用 `--worldgen <assets/worldgen26_1>` 时，缺失区块会按加载票等级在线生成（FULL 安装进 `World`，34..44 仅推进生成缓存），生成区块由专用 I/O 线程写回 Anvil。L-1/L-2a/L-2b/L-3 的 16³ 双层数据、官方光学与方向面元数据、后台交接、四张 final-chunk 高度图、方块/天空光传播及 775 初包/增量光照包已落地，见[光照](light-engine.md)。native 服务端启用该路径；未知光学或未完成传播保持 `protocolReady=false` 并延后区块发送。已有 `/tick`（`src/command.cpp`）和核心 `/time` 命令（`--ticketed-world` 启用），不含完整原版命令树、选择器与其余命令。草方块随机蔓延/退化不在当前循环中。
- 时间：除了从 `level.dat` 的 `Time` 恢复并持久化 `gameTime`，内置 `minecraft:overworld` 与 `minecraft:the_end` 两个 World Clocks（独立于 `gameTime`）现已支持 `world_clocks.dat` 读写、775 同步、核心 `/time`、四个内置 timeline 与六个内置时间标记；`advance_time`、`tnt_explodes`、`water_source_conversion`、`lava_source_conversion` 已接入文件读取。多维度下 `ServerWorldSet` 共享同一份时钟，每刻只推进一次。仍未实现玩家睡眠跳转、在线 gamerule 写入及自定义 datapack 时钟/非空标记。光照的 Anvil 读写见下文 L-4c 条目与「方块覆盖范围补充」末段。
- 注册表覆盖本批方块、物品与实体类型，不包含全游戏内容。**碰撞与轮廓形状已全量静态导出**（`src/generated/block_shapes.inc` 覆盖 29,873 个状态，见 `BLOCK_TODO.md` 第 9 条），不再「保守按整方块处理」；但位置相关的动态形状（`getShape(state, level, pos, ctx)` / `getOffset`）只有 `moving_piston`、脚手架、细雪、光源与流体五处接了 `CollisionContext`，其余依赖位置的形状仍取静态值。未实现方的回调与硬度/推动反应不保证原版一致，因此不能用含其他机制方块的存档推断本批逻辑错误或正确。
- 墙及活塞的盒形状实现覆盖本批方块；与未实现方块标签、特殊面的互动仍待扩充。简单实体的 AABB/方块碰撞、粘液块落地反弹、移动活塞/粘液块的实体推挤与蜂蜜粘性位移已实现；实体间碰撞与载具乘客仍为 TODO。
- **仍未实现**：方块音效、粒子、`LevelEvent` 广播（`Batch 11`），以及 `Warden` 实体本体与尚未建模的少数实体 `GameEvent`（`Step` / `Swim` / `Splash` / `Flap` / `ElytraGlide` / `InstrumentPlay` / `LightningStrike`）。音符盒只保证本批范围内的更新路径；不模拟头颅自定义声音。
- **已实现（事件与幽匿）**：完整 26.1 **`BlockEvent`**（活塞、音符盒、箱子/陷阱箱、潜影盒、饰纹陶罐、钟、末影箱、刷怪笼、末地折跃门）与 **`GameEvent` / `VibrationSystem`**（60 项事件、5 个标签、分区派发器、6 方向 DDA 羊毛遮挡、四个幽匿方块与方块实体、紫水晶共振、`SculkSpreader`、`WardenSpawnTracker` 与全量方块/物品/实体触发点，仅经源码对照与 C++ 回归验证，尚未做真服在线差分）。
- **已实现（掉落与战利品）**：完整掉落表（`assets/loot26_1/blocks/` 1085 张方块表 + `src/world/loot/loot_table.cpp`，覆盖精准采集/时运/工具条件）；方块经验 `spawnAfterBreak`（`src/world/block/block_drops.cpp`）；破坏工具限制（`src/world/loot/requires_correct_tool.inc` 395 项）；`getDrops` 覆写槽（`include/tuff/world/block/block_drops.hpp`）。其他方块实体见下方与归档 Batch 记录。
- 实体已扩展至简单实体、投射物、载具、生物 AI、猪灵、村民与自然/自定义刷怪；`Warden` / 末影龙 / 凋灵等部分复杂实体及完整服务端玩家生存物理仍待补齐。
- 爆炸的射线/抗性/伤害/链式 TNT 已移植，但 `HashSet` 迭代顺序和随机序列不追求逐位一致；火焰生成未实现（TNT 本身 `fire=false`）。没有真实玩家和死亡/击杀归属。
- 区块控制区分两条入口：
  - 旧 `--world` / `--schematic` 与 `tuff_cli` 仍使用显式内存 `loadChunk`/`unloadChunk` 与只读导入（无加载票、无按需磁盘驱逐，仅适合离线/只读回放）。
  - `tuff_server --ticketed-world`（当前仅 Linux 写模式）启用 `TicketSourceManager` / `WorldChunkManager` 异步加载票与生命周期（T-1…T-4、W-3c3）：按加载/模拟等级分别判定数据驻留与方块/流体/实体可刻，支持后台读写、脏版本确认与撤票后真实从 `World` 移除并按新 epoch 重装。安全边界：仅支持 26.1（DataVersion 4786）已有且可安全处理的 FULL 区块、方块/流体计划刻、移动活塞方块实体、受支持简单实体（掉落物、默认已点燃 TNT、默认下落沙、普通空矿车）、内置时钟与支持的持久票；**启用 `--worldgen` 时缺失区块会在线生成**（`WorldGenScheduler` 并行、专用生成线程、FULL 安装与专用 I/O 写回）；已注册但尚未实现模拟的方块随生成地形保存为惰性状态，未注册名称或损坏/不完整数据仍明确拒绝；生成期方块实体尚未接入；生成期光照已在 `InitializeLight`/`Light` 阶段由生成 worker 投递几何与首次计算请求、主线程泵提交给 `LightService`，安装时接管同一份登记。跨区块实体迁移不具备跨 region 文件的崩溃事务原子性，也不含通用 DataFixer。
- 计划刻按 `LevelTicks`/`LevelChunkTicks` 的区块容器结构实现，收集与执行阶段分开；`scheduledTicks()` 只是按区块和 `DRAIN_ORDER` 排序的只读快照，不再参与模拟。直接调用 `World::unloadChunk` 时仍仅停止 tick 并保留内存容器；在 `--ticketed-world` 真实驱逐路径中，`WorldChunkManager` 会先完成脏写盘确认再移除 `World` 节点。
- 传统 `--world` 与 `tuff_cli` 支持通过 `--dimension <ns:path>`（或显式 `--region`）选择存档中的目标维度只读导入；`--ticketed-world` 会通过 `ServerWorldSet` 发现所有带现有 `region` 目录的已配置维度并同服推进，由 `--dimension` 指定默认进入的主维度（默认 `minecraft:overworld`），详见 [读取说明](storage.md)。不会自动生成缺失的维度；启用 `--worldgen` 时缺失区块会生成。

后续验收继续补真实服务端逐刻差分。状态驻留、`Block` 单例身份、palette 存储、碰撞形状缓存、计划刻区块容器、方块事件插入序哈希集合、流体刻、L-1 光照数据/线程交接、L-2a 方块光、L-2b 天空光和 L-3 协议光照已落地；随机刻已实现（见上文「方块覆盖范围补充」）。Anvil 光照导入/写回**已实现**，且**两条载入路径都走同一条持久化光照复用链路**：读取见
`src/world/chunk/storage.cpp:255-291`（`isLightOn` + 每区段 `BlockLight`/`SkyLight` 半字节数组）、
`src/world/chunk/terrain_codec.cpp:259` `parseLightLayer` → `src/world/level/chunk_map.cpp:314`
→ `src/world/level/chunk_storage.cpp:858` → `src/world/light/service.cpp:1554`
`applyPersistedChunkLight`；写回见 `src/world/level/chunk_manager/residency_persistence.cpp:1043-1084`
→ `src/world/chunk/terrain_codec.cpp:1409` `patchChunkLight`（全零层省略，`isLightOn=false` 时清除
过时的 `BlockLight`/`SkyLight`）。旧 `--world`/`--schematic` 只读导入同样经
`World::setChunkPersistedLight` 生效：`refreshLightSnapshots()` 只是把区块重新投递给光照引擎，
`makeLightChunkInput` 会带上该区块的 `persistedLight`，因此导入世界的初始光照来自存档而非重算
（`world_chunk_manager` CTest 的 “importWorld preserves persisted isLightOn=1 light on enableLighting”
覆盖该路径）。唯一仍缺的是写回：这些路径本来就不落盘。
详见 [light-engine.md](light-engine.md#anvil-光照持久化与当前边界)。 不得用性能优化改变更新语义。

## 方块基建补记（2026-11-29，branch `block-functionality`）

以下能力此前不存在或只在内部匿名命名空间里，现已提升为方块层公共契约。与上文冲突时以本节为准。

| 能力 | 位置 | 说明 |
|---|---|---|
| `rotate` / `mirror` | `include/tuff/world/block/block_transform.hpp`、`src/world/block/block_transform.cpp`、`block_transform_overrides.{hpp,cpp}` | 此前只有 `src/world/levelgen/jigsaw.cpp` 匿名命名空间内的版本，`Block` 无成员。现为 `BlockBehaviours` 的 `RotateFn`/`MirrorFn` 槽，`jigsaw.cpp` 改为复用。 |
| `getDrops` 覆写槽 + `spawnAfterBreak` | `include/tuff/world/block/block_drops.hpp`、`src/world/block/block_drops.cpp` | 对齐 `Block.getDrops` 与 `DropExperienceBlock`/`SpawnerBlock.spawnAfterBreak`；矿石与刷怪笼经验公式逐条对照 Java。 |
| `getAnalogOutputSignal` 补齐 | `src/world/block/redstone/signal.cpp` | 熔炉族（BE 已存在，此前 TODO 过期）、铜傀儡雕像、蜡烛蛋糕；讲台/唱片机/雕纹书架/饰纹陶罐。仍缺 crafter/vault/sculk 传感器等（对应 BE 无业务逻辑）。 |
| `BonemealableBlock` 两段式 | `include/tuff/world/block/bonemeal.hpp`、`src/world/block/bonemeal.cpp` | `isValidBonemealTarget` / `isBonemealSuccess` / `performBonemeal` 三槽位；0.45 判定从 `performBonemeal` 内部移入 `isBonemealSuccess`；补 `growWaterPlant`（`BoneMealItem.java:83-144`）；共 29 类分支。 |
| `CollisionContext` | `include/tuff/world/level/collision_context.hpp`、`src/world/level/collision_context.cpp` | 对齐 `CollisionContext`/`EntityCollisionContext`；scaffolding、powder_snow、light、流体四族接上。原三参 `collisionShape` 保留为 `empty()` 语义。 |
| `ScheduledTickFn` 携带 `Random&` | `include/tuff/world/block/block.hpp` | 对齐 `BlockBehaviour.tick(..., RandomSource)`；21 条既有绑定全部迁移，随机序列消耗顺序未变。 |
| 21 个新 `tick` 绑定 | `src/world/block/block_behaviours.cpp` | bubble_column、kelp/kelp_plant、scaffolding、big_dripleaf(+stem)、frogspawn、cactus、sugar_cane、farmland、coral 族、dirt_path、pale_hanging_moss、lightning_rod、tripwire_hook。 |
| `BlockEntityType` 13 → 49 | `include/tuff/world/block/entity/block_entity.hpp`、`src/world/block/entity/block_entity.cpp` | `kTypeDescs` 50 项按协议顺序并加编译期下标断言；`bindBlockEntityType` 覆盖全部 201 个 `has_block_entity` 方块。本轮新增的 36 种是 `SkeletonBlockEntity`（无损 NBT 往返，无业务逻辑）。 |
| 存储型 BE 业务逻辑 | `include/tuff/world/block/entity/storage_entities.hpp`、`src/world/block/entity/storage_entities.cpp` | 13 种；其中 campfire 烹饪、beehive 取蜜、shelf 通电交换、brushable 刷扫仍为 TODO（阻塞点见 `docs/batch5-storage-block-entities.md`）。 |
| BE 创建时机修正 | `src/world/level/block_updates.cpp` | 对齐 `LevelChunk.setBlockState`：`hasBlockEntity()` 时创建 BE **与 flags 512 无关**（512 只门控 `onPlace`）。 |

**仍确实未实现**（本节不得被理解为已完成）：方块音效／粒子／`levelEvent`；`GameEvent`／振动；BE 协议同步 `buildUpdateTag`（仅 Piston）；crafter/trial_spawner/vault/sculk/command_block/structure_block/jigsaw/beacon/conduit 等的业务逻辑；6 个地物依赖方块的骨粉。**本轮已补**：树叶自然衰减传播、眼花昼夜切换。Anvil 光照导入/写回的两条载入路径与写回均已实现（见上文）；仍未实现的是只读路径的**写回**（这些路径不落盘）与真实 26.1 全图夹具覆盖。

## 计划刻与方块事件队列（2026-11-06，按原版结构）

| 原版 | C++ |
|---|---|
| `LevelChunkTicks`：`PriorityQueue`（`ScheduledTick.DRAIN_ORDER`）+ `ticksPerPosition`（`UNIQUE_TICK_HASH` = pos+type） | 每区块 `ChunkTicks`：`vector` + `push_heap`/`pop_heap` + 开放寻址的 `TickKeySet`（键 = 位置 + `Block` 单例指针） |
| `LevelTicks`：`allContainers`、`nextTickForContainer`、`containersToTick`（`INTRA_TICK_DRAIN_ORDER`）、`toRunThisTick` | 同名四件套；容器/索引是打包 long 的开放寻址表（等价 fastutil `Long2Object`/`Long2LongOpenHashMap`），`containersToTick` 是 `vector` + `make_heap`，按容器头比较 |
| `sortContainersToTick` 只访问 `nextTickForContainer` 中 `nextTick <= gameTime` 的区块 | 同（不再每刻扫全部刻） |
| `drainContainers` + `drainFromCurrentContainer` + `rescheduleLeftoverContainers` | 同 |
| `runCollectedTicks` 先收后跑 | 同；执行期新增刻进入容器，下一刻才参与收集 |
| `ServerLevel.blockEvents` = `ObjectLinkedOpenHashSet` + `blockEventsToReschedule` | `deque` + `unordered_set`（插入序 + O(1) 去重/弹出）+ 复用延后列表；`BlockEventData.block` 对应 `Block` 单例指针 |

常数项（2026-11-06 第二、三轮）：`ScheduledTick.block`、`BlockEvent.block` 与更新来源 `Update::source` 是 `BlockRef`（`Block` 单例指针），去重键是“三个 int + 一个指针”，因此 `scheduleTick`、去重、`poll`、`hasScheduledTick` 既**不查名字也不分配字符串**，与原版 `ScheduledTick<Block>` 的对象身份一致；`subTickOrder` 只由 `Level.nextSubTickCount` 计数器给出，`rescheduleLeftoverContainers` 原地遍历，`cleanupAfterTick` 保留容量。`BlockEventQueue` 的去重索引仍是节点式 `unordered_set`（事件量远低于计划刻，尚未扁平化）。

验证：`safesave_order_parity` 的 7 个原版录制用例（`fixture_ticks`/`dedup_ticks`/`overdue_ticks`/`negative_orders`/`fixture_events`/`moving_entities`/`moving_completion_order`）逐字段一致；`engine`/`storage`/`piston`/`entity` 等 CTest 通过。`observer_reschedule` 仍是 native-only（无原版录制）。

## 爆炸射线（按 lithium 26.1 的 `ServerExplosionMixin`）

`ServerExplosion.calculateExplodedPositions` 的逐步射线按 lithium 的做法重写，采样顺序、每步阻力扣减和 0.225 常量衰减保持原版：

| 优化 | lithium 依据 | C++ 实现 |
|---|---|---|
| 直接映射方块缓存 | `DirectMappedExplosionBlockCache`（512 项） | 栈上 512 项缓存：打包位置 → 状态 ID、空气/流体标志、每步阻力 `(阻力+0.3)*0.3`、是否已加载 |
| 同方块步复用 | `performRayCast` 的 `prevX/prevY/prevZ` | 0.3 步长通常还在同一方块内，直接用上一格的阻力与空气标志，跳过缓存探测 |
| 步进向量外提 | `normX/Y/Z = dir/len*0.3` 预先算出 | 每条射线先算好 `stepX/Y/Z`，循环内只做加法 |
| 同一方块只记录一次 | `tryMarkBlockForDestruction` 的 `LongOpenHashSet` 去重 | 强度只降不升，首次进入方块时记录即可；之后再 `sort`+`unique` 仍然是同一集合 |
| 跳过空气 | `skip_air/ServerExplosionMixin` | 空气位置不进入破坏列表（没有火焰/计数需求） |
| 取整 | `Mth.floor` | 内联 `floorToInt`（截断后修正负数），避免射线循环里调用 libm `floor` |

没有改变的部分：16³ 外壳射线、`radius * (0.7 + rand * 0.6)` 的初始强度、每步先扣阻力再判断破坏、以及 `interactWithBlocks` 的破坏/掉落/连锁 TNT 顺序。

## 方块状态与区块存储（2026-11-06 性能重构）

性能采样把当轮 CPU 的约 64% 定位在“每次读方块都重建字符串与堆对象”，10.7% 在树查找，模拟逻辑本身不足 1%（见 `validation/litematic/performance-profile.md`）。据此按原版模型重塑了方块状态与区块存储，不改变更新语义：

| 内容 | 原版依据 | C++ 实现 |
|---|---|---|
| 方块身份 | `Blocks` 的静态 `Block` 字段；`state.is(Blocks.X)` 比较 `getBlock()` 引用 | 59 个进程级 `Block` 单例（`Blocks::AIR` …，按声明顺序注册，`air` 为 ID 0）；`BlockState` 持有 `Block*`，`state.is(Blocks::X)` 是一次指针比较 |
| 状态驻留 | `StateDefinition` 枚举属性笛卡尔积；`Block.BLOCK_STATE_REGISTRY` 给每个状态编号 | `Block` 构造时注册；53 种注册方块 + 6 种仅保留身份的原版方块共 1,780 个状态（26.1 属性值集合取自 `assets/protocol775/block_states.tsv`），无属性方块也各有一个默认状态 |
| 状态转移 | `StateHolder.setValue` 查 `neighbors[property][value]` | 混合进制变体索引：`variant + (newValue - oldValue) * stride`，返回已注册邻居状态 |
| 状态读取 | `BlockStateBase.getValue` 为属性数组下标 | 已注册状态按属性名在有序属性表上二分查找，`getView` 返回 `string_view` 不分配；扩展状态查附带属性表 |
| 方块读取 | `Level.getBlockState` → `LevelChunk.getBlockState` → 子区块 `hasOnlyAir` → `PalettedContainer.get` | 一次哈希查区块 → 一次数组取子区块 → `palette[index]` |
| 方块写入 | `Level.setBlock` → `LevelChunk.setBlockState` → `PalettedContainer.getAndSet` + 非空计数 | 同顺序；空子区块写空气直接返回，第二个非空气值触发 8 位、超过 256 种触发 16 位 |
| 碰撞查询 | `BlockCollisions` 迭代器 | 展平的世界坐标盒缓冲；`noCollision` 复用缓冲；每状态碰撞形状按状态 ID 缓存 |

方块的类型判定（活塞/活塞头/侦测器/铁轨/液体/地毯/墙/珊瑚扇等）是 `Block` 上的标志位或 `is(Blocks::X)` 指针比较，热路径上不再有方块名比较；`BlockMetadata` 现在按方块保存一份，读取返回 `const BlockMetadata&`，仅扩展活塞基座的导体判定由 `isRedstoneConductor` 按状态补充。导入的存档/投影若含未注册方块，会按名字惰性创建一个未支持 `Block` 单例，并按（名字，属性集合）注册扩展状态且可序列化；这类方块保持“状态原样保留、回调和硬度不保证原版一致”的既有边界。属性值不在已注册 StateDefinition 内的组合同样注册为扩展状态，不会静默合并到默认值对应的状态。

验证状态：该 2026-11-06 性能批的 `ctest -C Release` 为 12/12；当前代码基线由 F-8 记录为 MSVC Release + jemalloc **23/23**（21.93 s）。那些整体 CTest 不等于完整原版差分；本批结论仍只能声称“C++ 回归测试保持通过”，不能声称与原版等价。

2026-11-07 后续减少纯服务端临时分配：活塞 12 格推动列表与移动状态快照改为栈内存，销毁列表仍动态存储；属性读取/转换使用字符串视图；普通支撑面借用缓存形状，形状缓存用 `deque` 保证引用稳定；实体移动复用碰撞盒缓冲，死亡实体按原注册顺序稳定压缩。保留实体刻与移动活塞刻的快照、更新阶段和通知顺序。源码对照与新增 C++ 行为断言见 [性能记录第 10 节](performance.md#10-纯服务端减少分配与临时构造2026-11-07)。本轮未新增真实 26.1 服务端差分验证。

随后快速优化复用上次子区块指针、缩小爆炸缓存并预计算固定射线方向。缓存随加载/卸载、section 创建及 World 移动失效，读取仍使用当前状态；射线顺序、随机消耗与更新阶段保持。Release CTest 12/12 和投影前后 12 个检查点指纹通过，未运行真实服务端差分；详见 [性能记录第 13 节](performance.md#13-快速实现与最小验证2026-11-07)。

同日发包优化：每连接有界 SPSC 队列和冻结区块快照后台编码，tick 内提交不等待写线程锁/socket；积压只关闭该连接。普通块变化继续在区块广播时读取当前状态，成功方块事件立即提交。实体跟踪广播对照 `ServerChunkCache → ChunkMap/ServerEntity` 移至方块事件/实体运动之前，注册 spawn 及落地修正/移除有顺序断言。TODO：移除通知目前在实体清理或方块实体刻末观察，同阶段内尚未完整复刻原版 `Entity.setRemoved → levelCallback.onRemove` 的即时交错。聊天耗时改为每秒报告前 1 秒完成 tick 的平均值。Release 构建、CTest **14/14**、官方 codec **294 包**及有限时长背压/投影 TCP 冒烟通过；这些分别属于源码对照、C++ 回归和协议编码验证，未进行本轮真实 26.1 服务端逐刻差分。详见 [发包优化记录](performance.md#14-发包隔离广播阶段与每秒耗时显示2026-11-07)。
# 方块覆盖范围补充

花岗岩、闪长岩、安山岩及其磨制变种、泥土和砂土（coarse dirt，亦称粗泥）已注册基础
单状态和模拟器现有属性；这些状态的光照数据已从官方 26.1 重新导出。
挖掘工具要求、战利品和音效仍未实现；其它未完成的
方块和随机刻见 [BLOCK_TODO.md](../BLOCK_TODO.md)。协议导出不代表模拟行为完成。

世界级随机刻已接入 `World::tick()`（`tickChunks()` 紧随 `fluidTickQueue_->tick()`
之后、在块更新广播之前运行）：维护每子区块 `tickingBlockCount` 与 17 段×248 格
微段计数、每区块随机刻子区块掩码及 `randomTickingChunks_` 集合，按 Lithium 26.1.x
`<= 384` 稀疏微段定位 / `> 384` 直接探针分流，并经 `WorldRandomTickAccess` 与
`WorldGameRules.randomTickSpeed`（`minecraft:random_tick_speed`）调度草方块等
已实现的方块/流体随机刻、天气降水（`iceandsnow`，`src/world/level/weather.cpp:266-354`）、
树生成（`src/world/levelgen/tree_feature.cpp:1883-2146`，随机刻入口 `src/world/block/random_tick.cpp:191-210`）
与蘑菇 `isSolidRender()` 判定。`src/world/block/random_tick.cpp`（1758 行、26 个处理器）已覆盖
草/菌丝/菌岩、铜氧化、紫水晶母岩、蘑菇、藤蔓、滴水石柱、海带类、竹子、可可果、甘蔗、
仙人掌、甜浆果、下界疣、作物/瓜茎、红石矿、雪层、冰/霜冰、干涸恶魂、耕地湿润等。
**本轮已补**：树叶自然衰减传播链（`updateShape → scheduleTick(1) → tick → updateDistance`，
含 `LeavesBlock.getStateForPlacement` 的 `persistent=true`）与眼花昼夜切换
（`open_eyeblossom`/`closed_eyeblossom` 及其花盆变体）。
**仍待实现**：海龟蛋孵化（阻塞于 Turtle 实体与 `TURTLE_EGG_HATCH_CHANCE` 环境属性）。
以上结论当前基于源码对照与 C++ 回归测试，尚未运行真实 26.1 服务端差分。

方块标签默认使用官方 26.1 原版快照；世界接口可显式重载有序目录或普通 ZIP
数据包并合并、替换和解析嵌套标签。原生服务端可用重复的 `--data-pack` 参数指定
低到高优先级，控制台 `reload` 重载方块标签并同步客户端；该命令尚不重载其他资源。
世界启动时会按 `level.dat` 启用列表选择本地 `file/` 数据包，显式参数的优先级更高；
其他数据包来源及玩家 `/reload` 尚未支持，循环依赖顺序及 ZIP64 边界见
[BLOCK_TODO.md](../BLOCK_TODO.md)。

## 非实验性红石元件边界（2026-11-15）

已按 Java 26.1 默认非实验性红石规则（`DefaultRedstoneWireEvaluator`）接入：`minecraft:redstone_wire`（`redstone` 物品映射、衰减、梯步爬升/下落与方块遮断、cross/dot 右键切换及间接形状更新）、`minecraft:redstone_torch` / `minecraft:redstone_wall_torch`（2 刻反转、8/60 烧毁与 160 刻重启冷却）、`minecraft:repeater`（1–4 档 2–8 刻延迟、锁存、`EXTREMELY_HIGH`/`VERY_HIGH`/`HIGH` 优先级、脉冲延长）、`minecraft:comparator`（比较/减法、`ComparatorBlockEntity` 输出缓存、2 刻计划刻、穿过红石导体的模拟信号读取，支持堆肥桶/炼药锅/蛋糕/重生锚/蜂巢/铜灯泡/末地传送门框架）、`minecraft:lever`、石/黑石/木质按钮（20/30 刻）、`minecraft:target`、测重/常规压力板（当前按 `World::entitiesIn` 现有实体统计），以及门/活板门/铜灯泡的红石接线。`protocol`（775 放置与右键交互）、`redstone_components`、`engine` 等 C++ 回归断言已建立。

未实现部分已在对应代码处标注 `// TODO`：依赖 `LivingEntity`/玩家的石质与生物专用压力板、射弹命中标靶靶心判定，以及音效/粒子/`LevelEvent`/游戏事件通知；尚未运行真实 26.1 服务端红石元件逐刻差分。

## 容器方块实体、堆肥桶与 Lithium 休眠刻优化（2026-11-15）

已按 Java 26.1 与 Lithium 26.1.x 模型实现容器类方块及其红石/活塞/传输接线：

- **支持方块与方块实体身份**：`chest`、`trapped_chest`、8 种铜箱子（`copper_chest`..`waxed_oxidized_copper_chest`，方块实体 ID 同原版均为 `minecraft:chest`）、`barrel`、`dispenser`、`dropper`、`hopper`（均已标记 `HasBlockEntity`）以及 `composter`。活塞推动判定（`src/piston.cpp`）按 `PistonBaseBlock.isPushable` 顺序检查 `BLOCK`/`DESTROY`/`PUSH_ONLY` 后再阻挡 `hasBlockEntity()`。
- **双箱连接与比较器信号**：支持普通箱子、陷阱箱及铜箱子同族左右连接（`RIGHT` 占 0..26 槽、`LEFT` 占 27..53 槽，潜行放置保持 `single`）；破坏容器会按 `Containers.dropContents` 撒落全部物品并触发邻接与比较器信号更新；比较器按 `AbstractContainerMenu.getRedstoneSignalFromContainer` 计算 `0..15` 模拟输出（箱子遇上方红石导体遮挡时返回 0，而漏斗按 `ignoreBeingBlocked=true` 仍可存取）；陷阱箱按 `openCount` 输出 `0..15` 弱信号并对下方输出等强度强信号。
- **发射器、投掷器与漏斗 / 堆肥桶**：发射器/投掷器实现 4 刻延迟调度、`triggered` 上升/下降沿与准连接触发、随机非空槽抽取；投掷器优先向朝向目标容器推入，否则以实体抛出；发射器实现默认抛出、`tnt`、`water_bucket`、`lava_bucket`、空 `bucket`、`flint_and_steel` 与 `minecart` 行为。漏斗支持朝向放置、红石锁存（`enabled`）、8 刻冷却及链式传递时的 7 刻（`tickedGameTime`）惩罚对齐、`SUCK_AABB`（`[0, 11/16, 0, 1, 2, 1]`）拾取掉落物（被上方非 `#does_not_block_hoppers` 整方块阻挡）、`entityInside` 入漏以及与堆肥桶 `0..7` 级输入（7 级 20 刻转 8 级）与 8 级输出 `minecraft:bone_meal`。
- **Lithium 休眠 Ticker（`SleepingBlockEntity` / `modCount`）**：`ContainerBlockEntity` 维护单调 `modCount` 缓存空/满/比较器信号摘要；`HopperBlockEntity` 在空闲、被红石锁存、输入源持续空且无物品实体或目标持续满且冷却归零时切入 `SleepIndefinite` 或 `SleepUntil`，通过方块变动监听器、容器修改回调及掉落物实体入区/移动唤醒。
- **存档导入、Litematic 与协议 775**：Anvil 存档读入（`src/storage.cpp`）与 Litematic 投影（`src/litematic.cpp`）支持导入容器 `Items` 与漏斗 `TransferCooldown`。协议 775 支持容器放置、堆肥桶右键交互、`open_screen` / `container_set_content` / `container_click` / `container_close` 实时容器菜单及 `openCount` 同步。

当前未实现与边界（对应位置均已标 `// TODO`）：
- `--ticketed-world` 写模式（`terrain_codec`）与 Anvil 回写尚不序列化非活塞 `block_entities`；
- 容器物品 `DataComponents`、`LootTable`、`CustomName`/`Lock`、箱子/漏斗矿车容器实体与发射器其余物品专用行为；
- 以上行为仅经源码对照与 C++ 回归断言检验，**尚未运行真实 26.1 服务端差分测试**。

### Anvil 大世界直写导入与非 `minecraft:full` 边界区块配置

- 新增 [AnvilLoadOptions](../include/tuff/world/chunk/storage.hpp)（`skipNonFullChunks`，默认 `false`）与流式直写接口 `loadAnvilWorldInto`：[tuff_server](../src/network/server_main.cpp) 的 `--world` 路径直接把解码后的区块段写入 `World::Section`（`World::importSectionBlocks`），避免大型存档构造全量 `std::map<Pos, BlockState>`。
- 默认保持严格行为：遇到 `Status != "minecraft:full"` 的原坯边界区块仍抛出 `nbt::Error`；传入 `--skip-non-full-chunks`（或设置 `skipNonFullChunks = true`）时暂时跳过非 `full` 边界区块，对应 `// TODO` 已留在 `AnvilLoadOptions` 中，待后续实现非 `full` 边界原坯区块加载后替换。
