<div align="center">
  <img src=".github/assets/tuff-logo.svg" width="148" alt="TuffMC Logo">
  <h1>TuffMC</h1>
  <p>面向 <strong>Minecraft Java Edition 26.1</strong>（协议 775 / DataVersion 4786）的高性能 C++20 服务端</p>

  <p>
    <img src="https://img.shields.io/badge/Minecraft-26.1%20(Protocol%20775)-5a6360?style=flat-square" alt="Minecraft 26.1">
    <img src="https://img.shields.io/badge/C%2B%2B-20-d97742?style=flat-square&logo=cplusplus&logoColor=white" alt="C++20">
    <img src="https://img.shields.io/badge/CTest-102%20passing-2ea043?style=flat-square" alt="CTest 102 passing">
    <a href="https://melationin.github.io/TuffMC-Website/"><img src="https://img.shields.io/badge/Website-TuffMC-9d6bff?style=flat-square" alt="TuffMC Website"></a>
  </p>

  <p>
    <a href="https://melationin.github.io/TuffMC-Website/">Website</a> ·
    <a href="docs/README.md">Documentation</a> ·
    <a href="docs/architecture.md">Architecture</a> ·
    <a href="https://melationin.github.io/TuffMC-Website/#tracker">Implementation Tracker</a> ·
    <a href="https://melationin.github.io/TuffMC-Website/#benchmarks">Benchmarks</a>
  </p>
</div>

> [!IMPORTANT]
> **当前处于积极开发中的 Alpha 阶段**：TuffMC 严格区分 **26.1 Java 源码对照**、**C++ CTest 回归（102 项）** 与 **真实 26.1 JVM 服务端差分**。核心模拟与多数子系统尚未经过全量线上多人验收，**尚不可直接作为生产原版服务端替代品**；详细边界见 [兼容性说明](docs/compatibility.md)。

---

## 什么是 TuffMC？

**TuffMC**（代码核心名 `Tuff`，`namespace tuff`、`include/tuff/`）是一个以 **C++20** 独立编写的 Minecraft 服务端实现，以只读 26.1 Java 源码与原版导出数据为行为基准，复刻原版 `ServerLevel.tick` 更新阶段、红石/活塞顺序、世界生成、光照传播、生物 AI 与事件语义。

在数据布局上，TuffMC 采用零虚表热路径对象模型（`Block` / `BlockEntity` / `Item`）、最小位宽压位区块存储、默认 `jemalloc` 分配（`tuff/core/allocator.hpp`），并将光照（`LightService`）、世界生成（`WorldGenScheduler`）与区块 I/O（`WorldChunkManager`）卸载到独立后台线程。

---

## 核心亮点与基准（Highlights & Benchmarks）

以下均为独立子系统离线基准实测数据（测试环境：Intel Core i9-13980HX、Release + `jemalloc`），用于反映热路径单核/子系统吞吐，**不代表完整在线多人负载的端到端等价**：

- **主世界并发生成 + 异步光照（`worldgen_throughput_benchmark`，32×32 = 1,024 FULL 区块）**：纯生成 **190.6 chunks/s**（5.37 s），含完整异步双光层发布 **179.2 lit chunks/s**（5.71 s，1,024/1,024 光照校验通过，安装进 `World` 仅 24.9 ms）
- **世吞红石负载（`tuff_tick_benchmark`，3,000 tick / 70,111 方块 / 2,916 区块 / 峰值 5,187 移动活塞）**：每 tick 中位数 **7.41 ms**，64 项直接映射区块查找缓存命中率 **99.72%**
- **随机刻（`tuff_random_tick_benchmark`，9,000 区块 / 2.87 亿非空气方块 / `randomTickSpeed=3`）**：随机刻阶段中位数 **3.47 ms/tick**，整刻中位数 **3.89 ms/tick**
- **自然刷怪（`natural_spawn_benchmark`，1 玩家 / 289 区块 / 70 怪物上限稳态）**：中位数 **28.8 µs/tick**（目标 < 300 µs；0 玩家时 0.016 µs）
- **方块光传播（`tuff_block_light_benchmark`，500 轮 / 1,000 次变更）**：均值 **0.081 ms / 对**
- **流体传播（`tuff_fluid_perf_benchmark`，1,000 tick）**：中位数 **0.019 ms/tick**（0 次 > 50 ms）

完整图表与同构复现脚本见 **[Website Benchmarks](https://melationin.github.io/TuffMC-Website/#benchmarks)** 与 [性能分析与基准](docs/performance.md)。

---

## 当前状态（Current Status）

- **已实现**
  - 原生协议 775 服务端 `tuff_server`、离线调试工具 `tuff_cli` 与 `--ticketed-world` 异步 Anvil `.mca` 读写及加载票传播（Full / BlockTicking / EntityTicking）
  - 并行 `WorldGenScheduler`（噪声路由、密度函数、生物群系源、地表规则、雕刻器、结构与地物）与无锁 SPSC `LightService` 天空/方块光照引擎
  - 严格分阶段的 `ServerLevel.tick` 更新流水线、全量静态形状（29,873 状态）、红石/移动活塞与通过真服核心差分的 `FlowingFluid` 流体系统
  - 完整 26.1 `BlockEvent`、60 事件 `GameEvent` + `VibrationSystem` + 幽匿系列方块实体（感测体、校频感测体、尖啸体、催发体、`SculkSpreader`、`WardenSpawnTracker`）
  - 零虚表 `BlockEntity`（49 种协议类型注册）与统一 `tuff::codec::NbtCodec<T>` / `StreamCodec<T>` 编解码体系
  - 实体物理、寻路与 AI（`GoalSelector` / `Brain`、主世界/下界/末地生物、猪灵交易、村民日程）、自然/自定义刷怪器，以及 1,506 种物品、1,085 张战利品表、配方、附魔与药水
- **尚未完成 / 请勿直接用于生产**
  - 玩家完整生存物理、载具乘客全量对齐与 Boss/复杂实体（如 `Warden` 本体、末影龙、凋灵）尚未全部实装
  - 无 Mojang 在线正版验证/加密，无插件 API，无通用 `DataFixer` 与跨 region 崩溃事务原子性
  - `LevelEvent` / 方块音效与粒子广播仍为 `TODO`；睡眠跳过夜晚、在线 `/gamerule` 修改与完整 Brigadier 选择器尚未完成
  - 部分骨架方块实体（信标、潮涌核心、试炼刷怪笼、宝库等）与长尾方块/物品交互待补齐（见 [BLOCK_TODO.md](BLOCK_TODO.md)、[ITEM_TODO.md](ITEM_TODO.md)）
  - 真实 26.1 JVM 服务端逐刻差分仅覆盖部分核心系统，其余系统目前依赖源码对照与 102 项 C++ CTest 回归

更多进度与矩阵见 **[Implementation Tracker](https://melationin.github.io/TuffMC-Website/#tracker)** 与 [兼容性边界](docs/compatibility.md)。

---

## 快速开始（Quick Start）

### 1. 提取官方 Minecraft 26.1 资产（首次必需）

> [!NOTE]
> TuffMC 仓库**不分发** Mojang 官方原版资源文件。运行服务端或完整 CTest 前，请使用自备官方 Minecraft Java Edition **26.1** `server.jar` 执行提取（需要 Python 3.10+ 与 JDK 25+，输出至已 gitignore 的 `assets/`，详见 [assets/README.md](assets/README.md)）：

```bash
python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar
# 若同时构建 Windows 调试客户端 tuff_client，可追加：
# python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar --client-jar /path/to/26.1.jar
```

### 2. 构建与运行测试（WSL / Ubuntu 24.04）

依赖：`build-essential`、`cmake`（≥ 3.24）、`ninja-build`、`zlib1g-dev`、`libjemalloc-dev`。

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_BUILD_BENCHMARKS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure -j8
```

<details>
<summary>Windows（MSVC + 静态 jemalloc）与 CMake 构建选项</summary>

```powershell
cmake -S . -B build-jemalloc -G "Visual Studio 18 2026" -A x64 `
  -DCMAKE_PREFIX_PATH="$PWD/third_party/vcpkg-installed/x64-windows-static" `
  -DTUFF_BUILD_VANILLA_SERVER=ON
cmake --build build-jemalloc --config Release -j 6
ctest --test-dir build-jemalloc -C Release --output-on-failure
```

| 选项 | 默认值 | 说明 |
|---|---|---|
| `TUFF_ALLOCATOR` | `jemalloc` | 分配后端：`jemalloc` 或 `system`（Linux 自定义安装可加 `-DCMAKE_PREFIX_PATH`） |
| `TUFF_BUILD_VANILLA_SERVER` | `OFF` | 构建可选协议 775 服务端 `tuff_server`、`tuff_protocol` 与网络测试 |
| `TUFF_BUILD_CLIENT` | `OFF` | 构建 Windows 轻量 3D OpenGL 调试客户端 `tuff_client` |
| `TUFF_BUILD_BENCHMARKS` | `OFF` | 构建离线刻/流体/光照/随机刻/世界生成/刷怪基准程序 |
| `TUFF_BENCHMARK_COUNT_ALLOCATIONS` | `OFF` | 为 `tuff_tick_benchmark` 开启全局 `new` 分配计数插桩 |
| `TUFF_FETCH_ZLIB` | `ON` | 系统缺少 zlib 时自动拉取固定版本 zlib |

</details>

### 3. 启动服务端或离线模拟器

```bash
# 运行内置示例并输出逐刻 JSON 快照
./build/tuff_cli --demo --ticks 10 --dump

# 启动原生协议 775 服务端（加载票驱动 + 在线世界生成 + Anvil 写回）
./build/tuff_server --bind 127.0.0.1 --port 25565 \
  --ticketed-world /path/to/save \
  --worldgen ./assets/worldgen26_1
```

---

## 文档与贡献（Documentation & Contributing）

- **文档导航**：[docs/README.md](docs/README.md) · [docs/architecture.md](docs/architecture.md) · [docs/protocol775.md](docs/protocol775.md)
- **项目规范与进度**：[AGENTS.md](AGENTS.md) · [PLAN.md](PLAN.md) · [task/TASKS.md](task/TASKS.md)
- **贡献要求**：所有行为修改以只读 26.1 Java 源码为依据，严禁向 `tuff_core` 引入 `tuff/network/*` 头文件，保留未实现路径的 `// TODO` 与真实校验口径，提交前确保 `ctest --test-dir build --output-on-failure` 100% 通过。

---

## 致谢（Acknowledgements）

TuffMC 在高性能区块/爆炸/状态表布局与并行架构设计上参考了以下优秀开源项目的思路：

- [Lithium](https://github.com/CaffeineMC/lithium) · [SteelMC](https://github.com/Steel-Foundation/SteelMC) · [C2ME](https://github.com/RelativityMC/C2ME-fabric) · [ScalableLux](https://github.com/RelativityMC/ScalableLux)

> Minecraft 是 Mojang AB / Microsoft 的注册商标；TuffMC 为独立开源项目，与 Mojang AB 或 Microsoft 无隶属或授权关系。
