# TuffMC — Minecraft Java Edition 26.1 C++20 服务端

**TuffMC**（代码核心名 `Tuff`，`namespace tuff`、`include/tuff/`）是以 **C++20** 实现的高性能服务端，目标行为对齐 **Minecraft Java Edition 26.1**（协议 **775** / DataVersion **4786**）。  
核心机制均以仓库上一级只读 26.1 Java 源码与原版导出数据为行为依据，坚持零虚表热路径数据布局、严格分阶段刻顺序与可验证的回归测试体系。完整项目约束见 [AGENTS.md](AGENTS.md)，分期路线见 [PLAN.md](PLAN.md)，文档索引见 [docs/README.md](docs/README.md)。

> **状态边界提示**：TuffMC 仍在持续演进中，**当前并非“全部原版等价”**。文档严格区分「目标形态」与「当前已实现边界」，并明确区分 **26.1 源码对照**、**C++ CTest 回归（102 项）** 与 **真实 26.1 JVM 服务端差分**；未运行真服逐刻差分的系统不声称原版等价。详见 [兼容性边界](docs/compatibility.md)、[BLOCK_TODO.md](BLOCK_TODO.md) 与 [ITEM_TODO.md](ITEM_TODO.md)。

---

## 核心系统与当前边界

| 模块 | 当前已实现边界 | 尚未完成（目标阶段 / `TODO`） |
|---|---|---|
| **世界与多维度** | `DimensionTypeSpec`（Overworld / Nether / End 与自定义维度）、`world_gen_settings.dat` 与 `dimensions/<ns>/<path>` 解析、`ServerWorldSet` 同服多维度共享时钟、维度 `waterEvaporates` / `fastLava`；POI 兴趣点索引（21 种原版类型与 `poi/*.mca` 编解码）；下界传送门框架识别、坍塌、POI 寻址与跨维传送 | 传送门目标区未加载时的自动加载/建门、`WorldChunkManager` 异步 `poi/*.mca` 写回、末地传送门/折跃门完整跨维流程与真服传送门差分 |
| **加载票与存档** | `TicketSourceManager` 与 26.1 等级传播（Full=33 / BlockTicking=32 / EntityTicking=31），接入玩家视距、强加载、传送门/末影珍珠票与持久票恢复；`tuff_server --ticketed-world` 经 `WorldChunkManager` 异步加载/卸载与 Anvil `.mca` 写回；`tuff_cli` 与 `--world` / `--schematic` 只读导入；Anvil 光照层读写 | 通用 `DataFixer`、跨 region 崩溃事务原子性、完整原版 `interop-world` 全方块无损往返 |
| **世界生成** | `WorldGenScheduler` 并行在线生成（噪声路由、密度函数、多噪声生物群系源、地表规则、雕刻器、结构与地物）；FULL 区块安装进 `World`，34..44 仅推进生成缓存，专用 I/O 线程落盘；`InitializeLight` / `Light` 阶段对接该维度唯一 `LightService` | 部分结构/地物与生成期方块实体仍在补齐；`SPAWN` 初始生物生成与真服同种逐区块全量差分；生成器邻居视图仅读磁盘 |
| **方块、红石与事件** | 严格遵循 `ServerLevel.tick` 阶段分离：`CollectingNeighborUpdater`、`updateShape`、`neighborChanged`、方块/流体独立计划刻队列、随机刻、全量静态碰撞/轮廓形状（29,873 状态）与动态 `CollisionContext`；完整 **26.1 `BlockEvent`**（活塞、音符盒、箱子/陷阱箱、潜影盒、饰纹陶罐、钟、末影箱、刷怪笼、末地折跃门）；完整 **`GameEvent`（60 事件 / 5 标签）+ `VibrationSystem` + 幽匿系列**（感测体/校频感测体/尖啸体/催发体/幽匿脉络、紫水晶共振、`SculkSpreader`、`WardenSpawnTracker`） | 方块音效/粒子与 `LevelEvent` 广播（`Batch 11`）；`Warden` 实体本体与 `SPAWN_WARDENS` 规则；实验性红石规则；部分复杂方块交互与其余未实现方块（见 [BLOCK_TODO.md](BLOCK_TODO.md)） |
| **方块实体与 Codec** | 零虚表 `BlockEntity` + `BlockEntityTypeDesc` O(1) 派发，覆盖 49 种协议类型注册；容器/工作站/移动活塞/比较器/钟/末影箱/饰纹陶罐/讲台/唱片机/雕纹书架/置物架/告示牌/营火/蜂箱/四个幽匿方块实体均已实装；统一 `tuff::codec::NbtCodec<T>` 与 `StreamCodec<T>` 接口体系 | 其余骨架方块实体（信标、潮涌核心、试炼刷怪笼、宝库等）的专项业务逻辑 |
| **流体** | 水与岩浆状态模型、`FluidTags`、独立 `fluid_ticks` 队列、`FlowingFluid` 传播与坡度算法、反应规则（黑曜石/圆石/玄武岩）、含水宿主与 Anvil / Litematic 导入，核心用例已过真服差分 | 实体推流与全量真服性能/边界补证（`F-9a / F-9b`） |
| **光照** | `LightService` 后台线程计算方块光与天空光传播、4-bit 压缩快照、无锁 SPSC 交接、零几何镜像直读 `World` 区段、Anvil 光照读写与协议 775 初始/增量光照包 | 多维度独立光学实例与 L-4 终期全量真服差分 |
| **实体、AI 与生成** | 简单实体（物品、经验球、TNT、下落方块、4 种矿车、船、投射物、盔甲架、装饰实体）、`LivingEntity` 属性与状态效果、`ServerPlayer`；寻路与 AI 框架（`GoalSelector` / `Brain`）、牲畜、主世界/下界/末地生物、猪灵交易与村民 AI；自然刷怪与自定义刷怪器 | `Warden` / 末影龙 / 凋灵等部分 Boss 与复杂实体；玩家完整服务端生存物理与载具乘客全量对齐 |
| **物品、战利品与合成** | 全量 26.1 物品注册与标签、`ItemStack` 零虚表紧凑布局（≤32 B）、物品使用与交互、1,085 张方块战利品表与实体验证表、合成/熔炼/切石/锻造配方、附魔与药水酿造 | 剩余未建模特殊物品行为（见 [ITEM_TODO.md](ITEM_TODO.md)） |
| **时间与命令** | `level.dat` `Time` 与 `world_clocks.dat` 读写、内置 `minecraft:overworld` / `minecraft:the_end` 世界时钟与 775 同步；`/tick` 与核心 `/time` 命令 | 睡眠跳过夜晚、在线 `/gamerule` 写入、完整 Brigadier 命令树与选择器 |
| **协议 775 与客户端** | 可选原生 TCP 服务端 `tuff_server`（离线登录、区块与光照分发、放置/破坏方块、容器菜单、实体追踪与同步、维度切换）；可选 Windows OpenGL 调试客户端 `tuff_client` | 完整原版多人认证/加密、实体动画与音效包全覆盖、真服客户端实机全链路验收 |
| **内存与分配器** | 默认通过 `tuff/core/allocator.hpp` 使用 `jemalloc`；区段按最小位宽压位存储；紧凑 `QueuedTick` / `TickKey` 计划刻布局与周期压缩；`tuff_core` 与 `tuff_protocol` 严格分层零反向依赖 | 更大规模负载下的持续性能分析与快照去重 |

---

## 快速构建与测试

### 0. 提取官方 Minecraft 26.1 资产（首次必需）

> **版权与合规说明**：TuffMC 仓库**不分发** Mojang 官方原版资源文件（战利品表、配方、世界生成配置、方块纹理、协议/光照导出表等）。运行服务端或完整 CTest 前，请使用你自己的官方 Minecraft Java Edition **26.1** `server.jar` 执行提取脚本（需 Python 3.10+ 与 JDK 25+）：

```bash
python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar
```

若同时构建 Windows 调试客户端 `tuff_client`，可附加官方 26.1 客户端 JAR 提取方块纹理：

```bash
python3 scripts/extract_assets.py \
  --server-jar /path/to/minecraft_server_26.1.jar \
  --client-jar /path/to/26.1.jar
```

提取输出写入本地已 gitignore 的 `assets/` 目录（详见 [assets/README.md](assets/README.md)）。

### 1. WSL / Linux（Ubuntu 24.04 推荐配置）

依赖工具与库：`build-essential`、`cmake`（≥ 3.24）、`ninja-build`、`zlib1g-dev`、`libjemalloc-dev`。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_BUILD_BENCHMARKS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure -j8
```

- 默认要求 `jemalloc`；若要对比系统分配器，请使用独立构建目录并传入 `-DTUFF_ALLOCATOR=system`。
- 若 `jemalloc` 安装在自定义前缀（如 `$HOME/.local`），附加 `-DCMAKE_PREFIX_PATH="$HOME/.local"`。

### 2. Windows（MSVC + 静态 jemalloc）

仓库 `third_party/vcpkg-installed/x64-windows-static` 已包含静态 `jemalloc`：

```powershell
cmake -S . -B build-jemalloc -G "Visual Studio 18 2026" -A x64 `
  -DCMAKE_PREFIX_PATH="$PWD/third_party/vcpkg-installed/x64-windows-static" `
  -DTUFF_BUILD_VANILLA_SERVER=ON
cmake --build build-jemalloc --config Release -j 6
ctest --test-dir build-jemalloc -C Release --output-on-failure
```

### 主要 CMake 选项

| 选项 | 默认值 | 说明 |
|---|---|---|
| `TUFF_ALLOCATOR` | `jemalloc` | 分配后端：`jemalloc` 或 `system` |
| `TUFF_BUILD_VANILLA_SERVER` | `OFF` | 构建可选协议 775 服务端 `tuff_server`、`tuff_protocol` 与网络测试 |
| `TUFF_BUILD_CLIENT` | `OFF` | 构建 Windows 极轻量 3D OpenGL 调试客户端 `tuff_client` |
| `TUFF_BUILD_BENCHMARKS` | `OFF` | 构建离线刻/流体/光照/随机刻/世界生成/刷怪基准程序 |
| `TUFF_BENCHMARK_COUNT_ALLOCATIONS` | `OFF` | 为 `tuff_tick_benchmark` 开启全局 `new` 分配计数插桩 |
| `TUFF_FETCH_ZLIB` | `ON` | 系统未安装 zlib 时自动拉取固定版本 zlib |

---

## 常用命令示例

```bash
# 运行内置示例并输出逐刻 JSON 快照
./build/tuff_cli --demo --ticks 10 --dump

# 只读导入原版 26.1 存档并推演 100 刻
./build/tuff_cli --world /path/to/save --dimension minecraft:overworld --ticks 100

# 启动原生协议 775 服务端（票驱动加载 + 在线世界生成 + Anvil 写回）
./build/tuff_server --bind 127.0.0.1 --port 25565 \
  --ticketed-world /path/to/save \
  --worldgen ./assets/worldgen26_1
```

更多服务端参数、交互边界与控制台命令见 [协议 775 服务端说明](docs/protocol775.md)。

---

## 目录结构与文档导航

```text
├── include/tuff/          # 公共头文件（namespace tuff）
│   ├── core/              # 分配器、NBT、统一 Codec、形状、哈希表、周期清理
│   ├── world/             # 方块、方块实体、流体、区块、光照、世界生成、实体/AI、物品/战利品、GameEvent
│   ├── commands/          # 服务端命令解析与执行
│   └── network/           # 协议 775 编解码、会话、输出队列（仅 tuff_protocol）
├── src/                   # 与 include/tuff/ 对应的实现、代码生成表与调试客户端
├── tests/                 # CTest 单元测试与差分探针（当前 102 项注册测试）
├── benchmarks/            # 性能基准程序
├── assets/                # 从官方 26.1 导出的协议、方块/标签、光照、世界生成、战利品与配方数据
├── scripts/               # 数据导出与代码生成脚本
├── validation/            # 原版 26.1 差分验证脚本与基线数据
└── docs/                  # 架构、子系统参考手册与归档计划（见 docs/README.md）
```

### 推荐阅读
- **架构总览**：[docs/architecture.md](docs/architecture.md)
- **全部文档目录**：[docs/README.md](docs/README.md)
- **项目约束与协作规范**：[AGENTS.md](AGENTS.md)
- **兼容性与验证边界**：[docs/compatibility.md](docs/compatibility.md)
- **开发路线图与工作日志**：[PLAN.md](PLAN.md) · [task/TASKS.md](task/TASKS.md)
