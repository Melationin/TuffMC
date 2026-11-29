# 项目约束（TuffMC）

## 1. 技术形态

**目标：以 `TuffMC`（C++20，`namespace tuff`、`include/tuff/`）实现一个对齐 Minecraft Java Edition 26.1 的高性能服务端（“C++ 版我的世界”），不是只做红石模拟器。**

目标系统范围（分期见 [PLAN.md](PLAN.md)）：

| 系统 | 目标 |
|---|---|
| 多维度 | Overworld / Nether / End 与自定义维度，由 `level.dat` 和 `dimensions/<ns>/<path>` 决定；每维度独立的刻、随机源与实体列表 |
| 加载票 | `TicketType` / `Ticket` / `ChunkMap` 的加载等级、强制加载、玩家视距，以及“是否 ticking”的判定 |
| 世界生成 | 26.1 的密度函数、噪声路由、生物群系源、地表规则与结构；同一 seed 下逐区块可与原版对照 |
| 世界保存 | 写回 Anvil `.mca`、`level.dat`、方块刻/流体刻、方块实体与实体；含 DataVersion 迁移 |
| 时间 | 26.1 的 `gameTime` 与 World Clocks：`world_clocks` 状态、`advance_time` 规则、睡眠跳转、`/time` 语义，以及 `Time` 与时钟状态的持久化 |
| 光照 | 天空光与方块光、`LightEngine` 的传播与队列、区块保存的光照数据 |

**上表是目标形态，当前代码只覆盖其中一部分**，已实现与缺口如下：

- **存档**：`--world` / `--schematic` 仍是只读导入；`--ticketed-world` 经 `WorldChunkManager` 异步加载/卸载并写回 Anvil（FULL 区块、光照层、方块/流体计划刻、方块实体与受支持实体），生成区块由专用 I/O 线程写回。通用 DataFixer 与跨 region 崩溃事务原子性仍未实现。
- **加载票**：`TicketSourceManager` + 26.1 等级传播（Full=33 / BlockTicking=32 / EntityTicking=31）驱动数据驻留与可刻判定，玩家视距、强制加载、传送门/末影珍珠票与持久票恢复均已接入。
- **世界生成**：`WorldGenScheduler` 并行在线生成，FULL 安装进 `World`，34..44 只推进生成缓存；`InitializeLight` / `Light` 阶段由生成 worker 投递光照输入、主线程泵提交给该维度唯一的 `LightService`。部分结构/地物、生成期方块实体与 `SPAWN` 初始生物全量差分仍是 `TODO`；生成器邻居视图只读磁盘；未挂载 `--worldgen` 时缺失区块不生成。
- **光照**：`LightService` 负责方块光/天空光传播、异步发布与协议增量；工作线程通过 `shared_ptr<const BaseChunk>` 句柄或 `World` 直读回调读实时区段，不再保留几何镜像；协议区块包携带真实光照数据。
- **方块、事件与实体**：零虚表 `Block`/`BlockEntity`/`Item` 与统一 `tuff::codec::NbtCodec<T>` 已落地；`BlockEvent` 与 `GameEvent`（60 事件 + `VibrationSystem` + 幽匿系列方块/实体/`SculkSpreader`/`WardenSpawnTracker`）已接入；生物 AI、自然刷怪、战利品表、配方、附魔、药水均已具备核心实现。`LevelEvent`/音效/粒子、`Warden` 实体本体与剩余骨架方块实体逻辑仍为 `TODO`。
- **时间**：`gameTime` 从 `level.dat` 的 `Time` 恢复（`src/world/chunk/storage.cpp`）并随刻推进，`world_clocks.dat` 读写、内置时钟与核心 `/time` 已接入；睡眠跳转、在线 gamerule 修改与自定义 datapack 时钟仍为 `TODO`。

约束：

- 未实现的路径必须在对应代码处写 `// TODO`，并在 `docs/` 里说明影响；**不得用简化实现或静默成功冒充已完成**。
- 文档必须区分「目标形态」与「当前已实现边界」，不能把目标写成已完成。
- 从当前子集迁移到目标形态时，不得为了新系统改变已经对照过的更新顺序与回调语义。

## 2. 通用约束

- 所有新增或修改都限定在本目录内；上一级 Java 源码是**只读**的 26.1 行为依据。
- C++20。用户已授权添加极轻量调试客户端（`tuff_client`），以及原生协议 775 服务端（`tuff_server`，需要放置/破坏方块）；两者保持独立可选构建，`tuff_core` 严禁包含 `tuff/network/*` 头文件，不改变模拟核心语义。
- 协议数据固定来自 26.1 原版导出，不能猜数值 ID；普通方块变化在区块广播阶段合并读取当前位置，成功方块事件立即发送。网络断连/积压不得中断核心更新链。不启动客户端或接管操作，除非用户明确要求。
- 优先复刻源码行为，包括更新顺序和原版漏洞，不能以“合理化”为理由改变行为。
- 分别处理 shape update、neighborChanged、放置/移除回调、方块计划刻、流体计划刻、方块事件、游戏事件和方块实体刻。不要将它们合成泛化的邻居刷新。
- 简单实体（物品、TNT、下落方块、矿车等）与已建模生物必须实际推进；未支持实体保留注册/日志入口。方块实体不属于占位范围，移动活塞必须实际推进。
- 内存归属使用值类型、`unique_ptr`/`shared_ptr`；分配器统一经 `include/tuff/core/allocator.hpp` 切换，默认 `jemalloc`。
- 修改关键更新逻辑时，添加有实际行为断言的测试；最终必须构建并运行 CTest。
- 兼容性结论必须区分源码对照、C++ 回归测试和真实 26.1 服务端差分测试；后者未运行时不能声称原版等价。

## 3. 任务记录

不区分 coder 与 reviewer：每个任务由同一个执行者完成实现、测试、文档与提交，不再有角色交接、审查状态或状态行。

- [PLAN.md](PLAN.md) 是任务清单，按顺序实现「第一个尚未完成的任务」；调整拆分、顺序或验收口径直接在 PLAN.md 里改。
- [task/TASKS.md](task/TASKS.md) 是追加式工作日志：每个任务记录范围、源码依据、改动文件、测试与构建结果、明确没做的部分、commit hash。历史条目与历史状态行保持原样，不因流程变更回改。
- 提交前必须完成构建并运行完整 CTest；兼容性结论仍按第 2 节最后一条区分源码对照、C++ 回归测试与真实 26.1 服务端差分。
