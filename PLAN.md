# 路线图

目标形态见 [AGENTS.md](AGENTS.md) 第 1 节。本文件只定义任务顺序与验收口径；**进度不写在这里**，进度只写在 [task/TASKS.md](task/TASKS.md)。

规则：按本文件的顺序实现「第一个尚未完成的任务」，每个任务一次**主提交**；把 commit hash 与结果写回 `task/TASKS.md` 的记录提交不计入「一次提交」限制。

## 专项设计讨论

- **MOD-Carpet 创造飞行与八项规则**　对照 26.1 客户端和服务端的穿墙条件，检查飞行、放置、推挤和传送门。接入距离、放置朝向、日志、反作弊、链条、更新抑制及珊瑚，对照开关两侧并保留无 Mod 路径。

- **MOD-Carpet 非脚本行为**　按 Fabric Carpet 26.1 分批对照专用服命令、规则、客户端握手、日志与 HUD、假人和模拟行为。用 Mod 独立测试、真实协议连接和引擎回归验证，单独记录仅客户端生效的选项和未覆盖的分支。

- **MOD-Carpet 交互菜单**　按 Fabric Carpet 26.1 的首页、分类、规则详情及改值交互组织现有规则。验证原版聊天组件、点击与悬停、权限、启动配置和控制台回退，测试归 Mod 独立运行。

- **MOD-Carpet 独立测试**　由 Mod 目录维护测试及执行入口，关闭引擎测试时仍能单独运行，默认构建和 CTest 不收集 Carpet 专项测试。

- **MOD-PlayerMenus 共享菜单与假人背包**　从网络会话提取菜单行为，假人直接操作工作站和交易界面。用命令、回归测试及临时服重启验证结果槽、支付、关窗和库存恢复，隔离真人存档。

- **MOD-PlayerActions 共享玩家操作**　把挖掘、使用、实体交互及普通容器操作从网络会话提取到核心。用协议客户端和 Carpet 假人验证同一入口、注入取消和奖励，保留无 Mod 构建。

- **MOD-Carpet 原生生电工具**　对照 Fabric Carpet v26.1，编译期选择假人、命令与规则，保留不加载 Mod 的构建路径。验收覆盖假人真实玩家列表与实体生命周期、规则切换与持久化、计数和诊断命令、服务端控制台和完整 CTest。Scarpet 和客户端协议不在范围内。具体边界见 [Carpet 手册](https://github.com/Tuff-MC/Tuff-Mods/blob/main/carpet/README.md)。

- **PL-001～096 动态插件（分期）**　一个可选 TUFF Mod 提供插件 API 与加载器，具体 C++ 插件动态加载。先验证 PL-001～008，再交付在线加载与挖掘保护。见[设计与接入依据](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/plugin-api.md)和[分阶段任务及验收](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/plugin-roadmap.md)。

[插件与 Mod 开发计划](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/plugins-and-mods-plan.md)列出两类扩展的边界。编译期 Mod 参见 [Mixin 语法](docs/mixin-syntax.md)与 [AST 实施路线](docs/mixin-implementation.md)。[规划与源码生成](docs/mixin-plan.md)已接入可选 CMake 构建，内置苹果奖励示例，其他示例见 [mods](https://github.com/Tuff-MC/Tuff-Mods/tree/main/examples)。

## 阶段 0 — 文档与流程对齐

- **M0-1 技术形态对齐与协作流程落地**
  把项目定位从「单维度只读红石模拟器」改为「对齐 26.1 的 C++ 服务端」，同步所有文档中的定位表述；建立 PLAN.md 任务清单与 task/TASKS.md 工作日志。
  验收：`AGENTS.md` 的目标系统表与当前实现边界分离且与实际代码一致；`docs/` 中不再把「单维度/只读/无生成/无加载票/无光照」写成项目定义（只能写成当前实现状态）；流程五态与职责写入 `AGENTS.md`。

## 阶段 1 — 流体

理由：流体是现有方块/刻系统内可独立完成的一层；光照与存档都要以流体状态定型后的区块数据为准。

- **F-1 流体状态模型**
  `Fluid` / `FluidState` / `Fluids` 三个概念：`minecraft:empty`、`water`、`flowing_water`、`lava`、`flowing_lava`；`amount`、`isSource`、`isFull`、`isSame`、`getOwnHeight`、`createLegacyBlock`、`getLegacyLevel`。
  `falling` 属于 `FluidState`。水和岩浆的方块状态保留原版 `level=0..15`，默认 `0`。读取时 `8..15` 都解码成 amount 8 的 falling 流体，重新生成的 legacy 方块为 `level=8`。原先读取的方块状态保留自己的 `level`，协议和 Anvil schema 沿用 26.1 导出。
  依据 `world/level/material/{Fluid,FluidState,Fluids,FlowingFluid,WaterFluid,LavaFluid}.java` 和 `world/level/block/LiquidBlock.java`。执行 [流体测试规格](docs/fluid-testing.md#41-状态和调度) 的 F-01/F-02 中的状态映射部分，枚举两种方块的全部 16 档，比较源/流动的精确身份、同族关系、amount、`isSource`、`isFull`、`falling`、固有高度和 legacy 映射。跨格高度随 F-3，含水宿主随 F-5。

- **F-2 流体计划刻队列**
  独立的 `LevelTicks` 容器，与方块刻分开收集/执行，共享 `Level.nextSubTickCount`；`ServerLevel.tick` 中位于方块刻之后、区块阶段之前；各自 65536 上限。
  依据 `ServerLevel.java`、`LevelTicks.java`、`LevelChunkTicks.java`、`ScheduledTickAccess.java`。执行 Q-01…Q-06，覆盖源与流动类型共存、陈旧刻按精确身份跳过、跨队列同刻收集、积压区块队首和各自上限。
  派发使用 `FluidState::is(const Fluid&)` 的精确身份匹配，依据 `ServerLevel.java:797-803` 和 `TypedInstance.java:22-24`。分别验证流水刻对流水执行、源水刻对流水跳过，以及同格水/岩浆条目不会串扰。
  复审时按 [性能回归](docs/fluid-testing.md#72-性能基准) 跑既有干态世吞基准，检查空流体队列进入每刻循环后对旧负载的影响。

- **F-3 `FlowingFluid` 传播**
  实现 `FlowingFluid.java` 的 `spread`、`spreadToSides`、`getNewLiquid`、`getSpread`、`getSlopeDistance`、`canPassThroughWall`、`SpreadContext`、`isWaterHole`、`getHeight` 和 `getFlow`。以预置方块和显式流体刻隔离算法。F-5 接通自然更新后用同一夹具复验。
  执行 W-01…W-07，验证水平扩散、退流、瀑布、源转换、坡度同距写序、共享面和动态形状。若引入原版 200 项遮挡缓存，另证实冷/热缓存结果相同且动态形状不复用静态缓存。
  依赖补充：F-3 同时补 `FluidState::getHeight`（`FlowingFluid.getHeight`，`FlowingFluid.java:472-475`：正上方同族时 `1.0F`，否则 `getOwnHeight()`），F-1 只交付了固有高度 `getOwnHeight`；`getFlow` 的向量部分仍按本节原口径在 F-3 实现。

- **F-4 水与岩浆参数差异**
  依据 `WaterFluid.java`、`LavaFluid.java`、`LiquidBlock.java`。主世界水 delay/dropOff/slope 为 5/1/4，岩浆为 30/2/2。水源转换规则默认开、岩浆默认关，分别验证规则开关。岩浆液面抬升的随机延迟、水接触方向、下落成石及魂土/蓝冰成玄武岩都有独立用例。
  执行 L-01…L-03 和 M-01…M-03。L-04 的 `FAST_LAVA` 使用原版扩展对照，项目支持随维度环境属性接入。
  依赖补充：本节需要 `FluidTags.WATER` / `FluidTags.LAVA`（`FluidTags.java:8-9`）作为独立于 `Fluid.isSame` 的判定面，`WaterFluid.canBeReplacedWith` 用 `!other.is(FluidTags.WATER)`、`LavaFluid.canBeReplacedWith` 用 `other.is(FluidTags.WATER)`、`LiquidBlock.shouldSpreadLiquid` 用 `is(FluidTags.WATER)`，`isSame` 不能替代。

- **F-5 方块侧接线与排水**
  依据 `LiquidBlock.java`、`SimpleWaterloggedBlock.java`、`BaseRailBlock.java` 和各宿主源码。分别接通放置、`neighborChanged`、`updateShape` 的流体刻请求，以及铁轨、墙、珊瑚扇等原版支持宿主的含水与排水。栅栏门用于开闭时的流体阻挡对照。
  执行 H-01…H-03、P-01…P-04 和 W-01 的正常放置路径，断言含水属性、排水或保水、队列请求、活塞普通/提前完成和干态回归。桶交互与实体推流继续按测试规格的 P1 分项交付。
  补齐已注册墙与枯珊瑚扇的 `forceSolidOn`（26.1 `Blocks.java:2600,4835–4889,4915–4969,5110`）。分别验证 `LiquidBlockContainer` 容纳水的优先规则，以及该宿主作为双源转换支撑时的 `isSolid()` 判定，覆盖无碰撞或空碰撞状态。

- **F-6 存档与投影的流体刻**
  依据 `SavedTick.java`、`LevelChunkTicks.java`、`SerializableChunkData.java` 和对应版本的 Litematica 格式实现。导入 `fluid_ticks` 的精确流体标识、相对延迟与优先级，按每个区块的独立流体列表恢复 `-n..-1`。投影 `PendingFluidTicks` 单独按格式夹具验证位置变换、字段与错误路径。
  执行 A-01…A-04。Anvil 以同一存档副本的原版重启为基准。投影用经格式核对的夹具和原版运行快照作对照。验证 C++ 只读输入，并区别缺失/空名字、未知名字与显式 `minecraft:empty`。

- **F-7 验收与差分**
  汇总 F-1…F-6 的聚焦用例，按 [流体测试规格](docs/fluid-testing.md) 验收已实现子集，包含 A-05 的稳定窗口、湿态与干态红石对比，以及已实现协议路径的 N-01/N-02/N-04。C++ 验收要求慢端积累跨区段流体帧、健康端继续推进，另有生产队列越过积压阈值的证据；同一个湿态慢端越阈值的完整证据归 F-9a。
  补验 W-06 的互补共享面，使用原版半砖或台阶夹具，分别断言单侧不封面、两侧合并封面。C++ 侧尚未注册的形状按依赖缺口记录。补回已消费的显式空流体刻和读到空气的陈旧刻的派发 trace，分别检查 `fluid_tick`、`fluid_tick_skipped`，两者均不得写方块。
  区分源码对照、C++ CTest、原版 JAR 离线探针、真实 26.1 服务端差分四种证据。真实差分使用官方 JAR、隔离世界、同输入逐刻 trace 与原版生成的黄金文件；只在具备运行授权时执行。核心运行验收至少覆盖 W-01、W-02、M-01、M-03、H-01 流体自然进入含水宿主的正反例以及 A-05 双观察者。其余差分及依赖按用例登记并由 F-9a 接续。
  协议回归使用固定 26.1 导出中的水、岩浆 32 条完整 `(协议 ID, 方块, 属性)`，在 `wire_tests` 核对 `Registry::stateId` 和 `stateById`。变异测试将两段整体移动并重排成连续 ID，仍应被拒绝。
  复审时保留流体前 C++ 固定基线，按 [性能基准](docs/fluid-testing.md#72-性能基准) 记录历史干态世吞回归，并用同配置 C++ A/B 验收持续侧向搜索与干态负载。与官方服务端的同阶段、同工作量对跑归 F-9b；计时边界不相同时不得给原版倍率或通过结论。

- **F-8 流体单例的所有权**
  处理 `src/fluid.cpp` 中五处由静态裸指针持有的 `new`。按 `AGENTS.md` 的所有权约束选择值类型或智能指针，核对静态初始化和销毁次序。用回归验证同一流体的身份稳定，默认空状态在正常运行路径始终可查询。

- **M0-2 交接与定位文档校正**
  在流体验收之后单独校正文档。`AGENTS.md` 的角色切换和验收统一以唯一的末行状态为准，时间目标对齐 26.1 World Clocks 与 `advance_time`。修复 `docs/compatibility.md` 的路线图链接及命令边界，`docs/handover.md` 区分历史段落与当前流体路线。
  剩余待办（M0-1 审查遗留，已于 `3d5af1e` 修复大部分）：仅剩 `AGENTS.md` 返工内容的追加位置说明（已在同一轮补上）；如发现新问题在此追加。

## 阶段 2 — 光照

按 26.1 `ThreadedLevelLightEngine` 分工：模拟线程提交区段、方块及区块生命周期变更；每个光照实例由后台执行器串行执行批次的 PRE_UPDATE → 传播 → POST_UPDATE，再发布完整的只读光照快照。天空光和方块光各有传播与存储规则。线程之间不得借用活 `World`、区段容器或可变注册表；正常 tick 不等待传播完成，不在写方块时扫描区段或遍历光照邻居。当前只有显式区块加载和单一世界，加载票与多维度集成待其对应阶段。

- **L-1 光照数据与线程交接**：依据 `DataLayer`、`LayerLightSectionStorage`、`LevelChunk.setBlockState`、`LightEngine.hasDifferentLightProperties` 和 `ThreadedLevelLightEngine`。实现 0..15 压缩光层、缺席/均匀/已分配状态、区段与上下边界光层坐标、方块状态光照属性、合批提交及安全发布的基础。发光、衰减与遮蔽面依据 26.1 源码或实际导出，遮蔽面与碰撞形状分别处理；未支持的方块明确登记。区块版本区分卸载前后的任务，先验收光照属性无变化且两态均无需形状遮蔽时不提交、需要形状遮蔽时按原版判据提交、负坐标、上下边界、并发读取只见完整批次、关闭时所有权安全。传播未实现前不向协议提供伪造的已完成快照。
- **L-2a 方块光传播**：依据 `BlockLightEngine` 与 `LightEngine` 实现增减队列、光源加入/撤除、状态发光变化、衰减、共享面遮挡与区段/区块边界传播。验收至少覆盖不同强度重叠光源、遮挡/开孔、跨边界增减、加载顺序变化及批次完成后的快照。为真实 26.1 服务端建立可冻结并等待光照完成的逐格对照夹具。
- **L-2H 高度图按区段回扫**：复用 `World::setBlock` 已定位的区块；发生下降回扫时逐个取得该区块的 `Section`，空区段整段跳过，非空区段只沿目标列用 `Section::get` 向下读。四张实时高度图共用一次下降扫描、各自保持 26.1 `Heightmap.update` 的谓词和首个匹配结果；更新阶段不变。覆盖负坐标、区段边界、多段空隙、非空但目标列为空、不同谓词和到底无命中；保留现有非对齐世界契约。用优化前同配置、关闭光照的世吞 A/B 及长空隙扫描工作量核对收益与终态，单独提交。
- **L-2b 天空光传播**：依据 `ChunkSkyLightSources`、`SkyLightEngine`、`SkyLightSectionStorage` 实现天空入口高度、满光向下传播、侧向和透光方块衰减、开关屋顶、负高度及空区段补光，支持无天空光配置。对照真实 26.1 服务端的露天、遮蔽、侧向漏光和跨区块夹具；同时检查两层互不串扰。
- **L-3 协议光照**：依据 `ClientboundLightUpdatePacketData` 和 `ChunkHolder`，用已发布光照替换初始区块占位，发送后续真实光照更新。对照 775 的上下额外区段、两层数据掩码及空掩码，严格解帧覆盖初始、更新和光清除。异步编码只读不可变数据，已卸载区块的过时结果不发送；现有方块广播和成功事件顺序保持不变。
- **L-4a 世吞性能测量**：为原离线世吞基准加显式双光层开关、主/工作线程绑核、初次照明等待（只在计时前）、正式计时内的传播和发布观测、队列积压/排空及线程时间。用 `00c15ea` 封存基线、同候选关光、同候选双光做可复现交错 A/B，先记录真实瓶颈和差距。本任务验收测量有效性，达标与否照实记录。
- **L-4b 热路径和积压优化**：根据 L-4a 指标优化主线程提交、批次交接和后台工作量；消除光照热路径整图扫描，缩短共享临界区，维持世界指纹、两层光照、所有生命周期和发包行为。按下述世吞口径验证启用状态有实际传播、发布且队列可排空。
- **L-4c 生命周期、Anvil 和最终验收**：覆盖运行期放置/破坏、载入/卸载/重载、邻区补光、待处理积压、停服和真实 26.1 夹具。依据 `SerializableChunkData` 核对 Anvil `BlockLight`、`SkyLight` 和 `isLightOn`：读取与写回**已落地**：`src/world/chunk/storage.cpp:255-291` 解码、`src/world/light/service.cpp:1554` 复用持久化光层（`--ticketed-world` 与旧 `--world`/`--schematic` 导入都经 `makeLightChunkInput` 带上 `persistedLight`）、`src/world/level/chunk_manager/residency_persistence.cpp:1043-1084` 取快照、`src/world/chunk/terrain_codec.cpp:1409` 原地改写 NBT；`isLightOn=false` 时清除过时 `BlockLight`/`SkyLight`。仍未覆盖：真实 26.1 夹具覆盖度不足（只有单个区域夹具的读写往返），官方整图 `interop-world` 因含未支持方块（`minecraft:dirt`）仍被 `terrain_codec` 按 `DecodeStatus::Unsupported` 拒绝；只读导入路径不写盘。未加载邻区、待完成和旧结果拒收须可观察，不能静默丢更新或让主线程同步补算。对最终交付二进制复核下述双光层 <10% 门槛。

性能门槛：固定世吞投影及 SHA-256、输入和随机种子，在 WSL/Linux 用同一 C++ 编译器、Release 配置与 jemalloc 分配器重建基线和候选（历史 MSVC 数据单独保留），基线与启用真实光照的最终候选交错至少五组 × 1000 tick。主线程固定同一性能核，光照工作线程固定另一个物理核；基线与候选使用同一主线程计时边界，覆盖光照提交与结果接收，即使这些操作发生在 `World::tick` 外。记录主线程 CPU 时间及逐刻墙钟均值、中位数、P95、>50 ms 次数，报告后台 CPU、提交/处理量、队列高水位和排空耗时；逐个核对模拟指纹与终态。预热时完成初始照明，计时内必须执行实际动态传播与发布，另验持续运行的积压及初始载入成本。以所有有效配对的增幅中位数判定，相对前光照基线的主线程 CPU 和平均刻墙钟增幅均须 **<10%**；记录同构建关闭光照对照以定位开销。不能靠关闭传播、把整轮工作推迟到计时结束或改变模拟工作量达标。每阶段须构建并执行最终候选 CTest，并在记录中附上日志与差分口径。

## 阶段 3 — 基础加载票

- **T-1 票模型和等级**：对照 26.1 `TicketType`、`Ticket`、`TicketStorage`、`ChunkLevel`、`LoadingChunkTracker` 与 `SimulationChunkTracker`。保留票类型 flags、去重/续期、超时和未加载时过期规则；加载等级和模拟等级分别传播，按原版等级推导 `ChunkHolder` 状态，不能把票、已读盘和可刻合成一个布尔值。此时只做等级状态，不实际卸载或读写盘。
- **T-2 玩家和强制加载**：依据 `DistanceManager`、`ChunkMap` 与 `ServerChunkCache` 接入玩家视距、模拟距离、`forceload`、原版出生/出生搜索相关票。用同一官方 26.1 夹具比对票来源、中心/边缘和移除前后等级；未实现的维度/生成路径明确标注。
- **T-3 可刻判定替换**：把现有「区块已加载即 tick」换成原版 block/entity ticking 等级判定；分别覆盖方块刻、流体刻和实体，不改变各阶段顺序，并为离线夹具保留明确的票输入。

## 阶段 4 — 区块生命周期与原版存档

- **W-2 区块存储骨架**：以 `RegionFile`、`RegionFileStorage`、`SerializableChunkData` 为依据，读写 26.1 Anvil `.mca` 区块、原版 NBT/palette、压缩与 DataVersion；核对原版 `level.dat` 读写字段，保留未理解字段或显式拒绝，不覆盖源存档作测试。
- **W-3 持久化内容**：方块刻、流体刻、方块实体、实体、强加载票和 gamerules，按官方 26.1 的区域文件和 NBT 结构存取。
- **T-4 实际加载和卸载**：在 T-1～T-3、W-2/W-3 的基础上，依据 `ChunkMap` 与 `ServerChunkCache` 将票等级接入实际后台读盘、脏区块写盘和卸载；旧 I/O/光照代不得回填重载实例，读取失败和缺失区块显式处理，主线程不等磁盘。
- **W-4 保存-重启差分**：隔离副本上验证原版能读 C++ 写出的存档、C++ 能读原版存档，比较区块、计划刻、实体等已支持状态，并跑真实 26.1 同夹具重启；区分原版实际读写与 C++ 自读自写。
- **W-1 时间**：对齐 26.1 的 `gameTime` 与 World Clocks，包括默认时钟、`advance_time`、睡眠跳转、命令 `/time` 及实际持久化路径。依据 `ServerLevel.tickTime`、`ServerClockManager` 和 `TimeCommand`。独立排在区块存档验收之后；骨架不伪造时钟状态。

## 阶段 4.5 — 流体补充验收


- **F-9a 原版探针、存档与协议补证**：以 [流体证据矩阵](docs/fluid-acceptance.md#5-已知依赖与未跑项逐项) 的逐项缺口为清单。先在隔离官方 26.1 服务端扩展队列与移动活塞探针，补 Q-01…Q-06、H-02、P-01…P-04 及 A-01/A-02 同一 Anvil 副本重启；对缺少方块、玩家/桶、维度、加载票或写回的用例，明确所需系统及在对应阶段完成后补验。复现 N-04 同一湿态慢端越过队列阈值后的断连与健康端连续进展；在具备录包授权时补原版 775 N-01/N-02/N-04 帧序对照。证据不得以 C++ 回归代替原版。
- **F-9b 与原版同阶段性能对跑**：建立两端可加载的同输入世吞、静水和持续动态流体工作负载。先核对区块资格、状态、派发与写入等工作量，再对齐计时边界。保留固定 C++ 历史基线，分别记录匹配阶段与整服逐刻分布；未满足同工作量/同阶段的结果不用于原版性能结论。

## 阶段 5 — 多维度

- **D-1 维度注册**：`level.dat` 的维度列表、`dimensions/<ns>/<path>` 读写、维度类型与高度。
- **D-2 每维度独立刻**：`ServerLevel` 级的世界实例、独立实体列表与随机源。
- **D-3 跨维度**：传送门与传送语义。

## 阶段 6 — 世界生成

- **G-1 密度函数与噪声**：`DensityFunction` 树、噪声路由、`RandomState` 的种子派生。
- **G-2 生物群系源**：`BiomeSource` / 多层噪声 / 生物群系放置。
- **G-3 地表规则与结构**：`SurfaceRules`、`StructurePlacement`、特征放置。
- **G-4 种子差分**：同一 seed 下逐区块与原版对照。

## 阶段 7 — 生物生成

按 S-0 → S-4 交付核心链路（元数据 → `Mob` 基类/持久化/协议 → `SpawnPlacements`/`mobsAt` → 区块生成期 `SPAWN` → 运行期 `NaturalSpawner` + `checkDespawn`），S-5 独立后置，S-6 做综合验收（概述见 [实体、物理与刷怪](docs/entities.md)）。兼容性口径仍按 `AGENTS.md` 第 2 节区分源码对照、C++ CTest、原版离线探针与真实 26.1 服务端差分；未跑真实差分不得声称原版等价。

- **S-0 元数据、配置与世界查询前置**
  新增 `MobCategory` 8 分类与参数表；`EntityType` 补 `category`、`canSpawnFarFromPlayer`、`allowedInPeaceful`、`immuneTo`；`WorldgenRegistries` 解析群系 `spawners`/`spawn_costs`/`creature_spawn_probability` 与结构 `spawn_overrides`；`WorldGameRules` 增 `spawn_mobs`/`spawn_monsters`（`game_rules.dat` 读写，并兼容旧 `level.dat` 内联规则）；`DimensionTypeSpec` 增 `MonsterSettings`；`World` 补 `Difficulty`、`worldSpawn`、`skyDarken`、独立天空/方块亮度查询、`getBiome(Pos)` 与候选区块/非旁观者玩家视图。
  依据 `MobCategory.java:6-59`、`MobSpawnSettings.java`、`NaturalSpawner.java`、`ServerChunkCache.java:320-429`、`DistanceManager.java:113-190`、`GameRules.java`、`DimensionType.java`。执行 M-01…M-04。

- **S-1 `Mob` 基类、生物持久化与协议同步**
  新增 `Mob : LivingEntity`（`persistenceRequired`、`noActionTime`、`spawnReason`、`leftHanded`，`checkDespawn`/`checkSpawnRules`/`checkSpawnObstruction`/`getMaxSpawnClusterSize`/`removeWhenFarAway`/`finalizeSpawn`）；补齐 `entity_codec_general.cpp` 的通用 `Mob` NBT 编解码并解除 `World::managedChunkPersistenceState` / `WorldChunkManager::installLoaded` 对已支持 `Mob` 与 `loaded.entities` 的拒绝；补齐 `Session::sendEntityDataValues` 的生物 `EntityDataSerializer`、真实 UUID 与 `rotate_head`。
  依据 `Mob.java:658-808`、`EntityType.java`、`SynchedEntityData.java`、`ClientboundSetEntityDataPacket`、`ChunkStatusTasks.java` 的 `postLoadProtoChunk`。执行 E-01…E-05。AI（寻路/攻击/繁殖）与冷门变体显式 `// TODO`，不静默假装已实现。

- **S-2 `SpawnPlacements` 与 `mobsAt` 判定层**
  实现 `PlacementType`（`ON_GROUND`/`IN_WATER`/`IN_LAVA`/`NO_RESTRICTIONS`）、`isValidEmptySpawnBlock`（含 `PREVENT_MOB_SPAWNING_INSIDE`、`isBlockDangerous`）与 `BlockState::isValidSpawn`；接入 `StructureManager` 运行期包围盒查询与下界要塞 `NETHER_BRICKS` 特判；注册核心 `SpawnPlacements` 谓词表（`Monster`/`Animal`/`WaterAnimal`/`Axolotl`/`GlowSquid`/`Guardian`/`Drowned`/`Bat`/`Slime`/`Ghast`/`MagmaCube`/`Strider`/`ZombifiedPiglin`/`Piglin`/`Hoglin`/`Enderman`）。
  依据 `SpawnPlacements.java`、`NaturalSpawner.java:64-367`、`BlockState.java`、`BlockTags.java`、`StructureSpawnOverride`。执行 P-01…P-07；未移植谓词 `// TODO` 并登记，不越权刷怪。

- **S-3 区块生成期生物生成（`SPAWN` 阶段）**
  `WorldGenRegion` 增线程安全 `addFreshEntity(nbt::Tag)`（只写中心 `ProtoChunk::entities()`）与 `getTopNonCollidingPos`/`noCollision`；实现 `NoiseBasedChunkGenerator::spawnOriginalMobs` 与 `NaturalSpawner::spawnMobsForChunkGeneration`（群系取点、几何循环、4 次游走、坐标夹紧、`CHUNK_GENERATION`）；主线程经 `promoteProtoToWorld`/`installGeneratedProtoChunk`/`installLoaded` 物化实体。
  依据 `ChunkPyramid.java:38`、`ChunkStatusTasks.java:159-203`、`NoiseBasedChunkGenerator.java:490-498`、`NaturalSpawner.java:369-449`。执行 G-01…G-05；并行 worker 不得写 `World::entities`，保持 `writeRadius=0`。

- **S-3b 区块生成期 SPAWN 的光照前置（天空柱亮度回退 + 默认恢复异步光照）**
  恢复 `asyncWorldGenLight = true` 为服务端/调度器/管线默认（`Light` 阶段异步投递给 `LightService`，不阻塞生成 worker；`--sync-worldgen-light` / `--sync-light` 仍保留内联算光）。在 `WorldGenRegion::lightAt` 中：已有真实光照（`isLightCorrect()` 区段或 `PrecomputedChunkLight`）直接返回精确值；未计算时，`Block` 返回 `0`，`Sky` 在 `!skyLightEnabled`（Nether/End 关闭天空光时）返回 `0`，否则读取 `WorldSurface` 高度图并自顶向下按方块光学衰减（`LightOpticalTable` / `lightPropertiesOf`）做零开销垂直天空柱估算（露天草地/短草=15、薄树叶>8、石顶洞穴=0）。`SPAWN` 在默认异步模式下正常产出 `CREATURE` 生物，无需等待完整光照计算。

- **S-4 运行期自然刷怪与清除**
  实现 `PotentialCalculator`、`LocalMobCapCalculator`、`SpawnState` 与 `NaturalSpawner` 的 `createState`/`getFilteredSpawningCategories`/`spawnForChunk`/`spawnCategoryFor{Chunk,Position}`；在 `World::tick` 的既有顺序（方块刻/流体刻 → `tickChunks` → 区块广播 → 方块事件 → `tickEntities`）中接入，`Mob::tick` 前执行 `checkDespawn`。
  依据 `ServerChunkCache.java:320-429`、`ChunkMap.java:931-1025`、`NaturalSpawner.java`、`LocalMobCapCalculator.java`、`PotentialCalculator.java`。执行 N-01…N-07；无玩家场景零刷怪开销、候选列表与 `SpawnState` 跨刻复用；不改变既有红石/流体更新顺序。

- **S-5 `CustomSpawner` 与 `finalizeSpawn` 细化（独立后置）**
  `PhantomSpawner`、`PatrolSpawner`、`CatSpawner`、`VillageSiege`、`WanderingTraderSpawner` 与幼体概率、群系变体、装备、史莱姆尺寸。不阻塞 S-0～S-4；在对应 `GameRules` 与 AI 依赖到位前保持 `// TODO`。

- **S-6 综合验收与性能复核**
  跑全量 CTest 与 10× 并发压测；在 WSL2 记录世界生成吞吐（含 `SPAWN`）与运行期 `World::tick` 基线，核对无玩家场景 0 回归、1 玩家稳态单刻开销目标 < 0.3 ms；将实测值与缺口写回 `task/TASKS.md`。不锁随机序列、不强求逐格一致，验收以硬不变量 + 统计收敛为准。

## 阶段 8 — 战利品表（Loot Tables）

全量 26.1 战利品表共 1,326 张（`blocks` 1,085、`entities` 108、`chests` 56、`gameplay` 26、`shearing` 22、其余 29），实际使用 6 种 Entry、3 种 NumberProvider、12 种 Condition、18 种 Function。采用**纯数据驱动 + 加载期预解析紧凑 IR + 26.1 `RandomSequences` 确定性随机序列**实现，运行期零 JSON 解析，并原生支持 `--data-pack` 覆盖；未支持的数据包冷门节点显式告警或留 `// TODO`，不静默吞掉。

- **LT-1 核心引擎、资产导出与 `RandomSequences`**
  从官方 26.1 `server.jar` 导出全量 1,326 张 `data/minecraft/loot_table/**/*.json` 到 `assets/loot26_1/`（并支持 `--data-pack` 覆盖加载）。实现 `LootTableRegistry`、6 种 Entry（`item`、`alternatives`、`loot_table`、`empty`、`tag`、`dynamic`）、3 种 NumberProvider（`constant`、`uniform`、`binomial`）、零堆分配 `LootParams`/`LootContext` 与 26.1 `RandomSequences`（含世界 seed + 序列名派生的 `XoroshiroRandomSource` 与 `random_sequences.dat` 持久化）。用 `minecraft:gameplay/piglin_bartering` 替换 `piglin_bartering.cpp` 硬编码表作为首个端到端验收；所有 1,326 张 26.1 原版 JSON 均可完整解析（未接入的 LT-2/LT-5 节点显式登记）。
  依据 `net/minecraft/world/level/storage/loot/{LootTable,LootPool,LootContext,LootParams,IntRange}.java`、`entries/*.java`、`providers/number/*.java`、`RandomSequences.java`、`RandomSequence.java`。

- **LT-2 全 12 种 Condition 与高频 Function（13/18）**
  实现原版 1,326 张表用到的全部 12 种 Condition（`survives_explosion`、`block_state_property`、`match_tool`、`entity_properties`、`any_of`、`table_bonus`、`killed_by_player`、`inverted`、`random_chance`、`random_chance_with_enchanted_bonus`、`damage_source_properties`、`location_check`）与前 13 种高频 Function（`set_count`、`explosion_decay`、`enchanted_count_increase`、`copy_components`、`enchant_randomly`、`set_potion`、`enchant_with_levels`、`apply_bonus` 时运三公式、`set_damage`、`furnace_smelt`、`copy_state`、`limit_count`、`set_enchantments`）。每种 Condition/Function 均配独立单测，覆盖精准采集、时运、抢夺、火焰附加掉熟肉与爆炸衰减。

- **LT-3 方块掉落全接入（1,085 张 `blocks/*`）**
  统一实现 `World::dropBlockLoot`，替换 `entity_base.cpp`、`piston.cpp`、`explosion.cpp`、`fluid_flow.cpp`、`random_tick.cpp` 中的硬编码掉落逻辑；遵循 `do_tile_drops` 游戏规则，传入 `BLOCK_STATE`/`TOOL`/`EXPLOSION_RADIUS`/`THIS_ENTITY`/`BLOCK_ENTITY`，并打通潜影盒 `minecraft:dynamic` 内容物掉落。

- **LT-4 生物掉落与交互接入（108 `entities/*` + 22 `shearing/*`）**
  接入 `LivingEntity::dropFromLootTable`（遵循 `do_mob_loot`，传入 `THIS_ENTITY`/`ORIGIN`/`DAMAGE_SOURCE`/`ATTACKING_ENTITY`/`LAST_DAMAGE_PLAYER`），打通铁傀儡、僵尸、苦力怕、猪灵、家畜等全部生物原版掉落，以及剪羊毛（`shearing/*`）与高压苦力怕头颅（`charged_creeper/*`）。

- **LT-5 容器战利品表（56 `chests/*`）、长尾 Function 与 `/loot`**
  为 `RandomizableContainerBlockEntity`（箱子、木桶、发射器、投掷器、漏斗、箱子矿车）接入 `LootTable` + `LootTableSeed` 懒填充（首次打开/漏斗吸取/破坏时触发并清空 `LootTable` 字段，接入 `spawn_bonus_chest`）；补齐剩余 5 种长尾 Function（`set_stew_effect`、`exploration_map`、`set_name`、`set_ominous_bottle_amplifier`、`set_instrument`）与 `/loot` 命令；在隔离副本上完成与 26.1 原版的同种子随机序列差分验收。

## 说明

- 阶段 1–4 都可能在阶段 5–6 到位后需要返工；返工必须作为**新任务**单独跟踪，不能顺手夹带在别的任务里。
- 每个任务都要写清「源码依据」，未移植的依赖照 `AGENTS.md` 第 2 节写 `// TODO`。
