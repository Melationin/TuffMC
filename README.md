<div align="center">
  <img src=".github/assets/tuff-logo.svg" width="120" alt="TuffMC Logo">
  <h1>TuffMC</h1>
  <p><strong>原版的规则，原生的速度。</strong><br><sub>Vanilla rules. Native speed.</sub></p>
  <p>以 <strong>C++20</strong> 从零实现的 <strong>Minecraft Java Edition 26.1</strong> 服务端（协议 775 / DataVersion 4786）</p>

  <p>
    <img src="https://img.shields.io/badge/Minecraft-26.1%20·%20Protocol%20775-0f172a?style=flat-square" alt="Minecraft 26.1">
    <img src="https://img.shields.io/badge/C%2B%2B-20-0891b2?style=flat-square&logo=cplusplus&logoColor=white" alt="C++20">
    <img src="https://img.shields.io/badge/CTest-153%20%2F%20153-10b981?style=flat-square" alt="CTest 153 / 153">
    <img src="https://img.shields.io/badge/stage-Alpha-f59e0b?style=flat-square" alt="Alpha">
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-LGPL--3.0-475569?style=flat-square" alt="LGPL-3.0"></a>
  </p>

  <p>
    <a href="https://melationin.github.io/TuffMC-Website/">Website</a> ·
    <a href="https://melationin.github.io/TuffMC-Website/#progress">Progress Tree</a> ·
    <a href="https://melationin.github.io/TuffMC-Website/#benchmarks">Benchmarks</a> ·
    <a href="docs/README.md">Docs</a> ·
    <a href="docs/architecture.md">Architecture</a> ·
    <a href="docs/compatibility.md">Compatibility</a>
  </p>
</div>

> [!IMPORTANT]
> **Alpha 阶段。** TuffMC 的兼容性结论严格分三层：**26.1 Java 源码对照**、**C++ CTest 回归（153 / 153）**、**真实 26.1 JVM 服务端差分**。第三层尚未全量完成，因此 TuffMC **不声称与原版等价，也尚不能直接替代生产环境的原版服务端**。边界详见 [docs/compatibility.md](docs/compatibility.md)。

---

## 一览 · At a glance

| | |
|---|---|
| **目标** | Minecraft Java Edition **26.1** · 协议 **775** · DataVersion **4786** |
| **实现** | 独立 C++20（`namespace tuff`、`include/tuff/`）· 默认 `jemalloc` |
| **方块** | **1,168 / 1,168** 原版方块（29,873 个状态）· **49 / 49** 方块实体，**0** 骨架 |
| **实体与事件** | **89** 种已建模生物 · **60** 项 `GameEvent` + `VibrationSystem` |
| **世界** | 加载票驱动的区块生命周期 · 并行世界生成 · 每维度唯一的 `LightService` · 异步 Anvil 写回 |
| **验证** | **153 / 153** CTest 回归套件通过 · 进度树 **110 / 110** 节点完成 |

---

## 为什么对标 Fabric + Lithium · Why Fabric + Lithium

Paper / Spigot 的部分提速来自放宽原版红石与更新顺序的怪癖；**Fabric + Lithium** 则坚持与原版行为一致，是 JVM 上「忠实优化」的标杆——也是 TuffMC 真正的同类。两者遵守同一部法律，区别在于运行时：

| 维度 | Fabric + Lithium（JVM） | TuffMC（C++20） |
|---|---|---|
| **内存回收** | Java 堆 + G1 / ZGC；Lithium 减少了热路径分配，但停顿、写屏障与堆调优由 JVM 决定 | 无 GC：值类型 + `unique_ptr` / `shared_ptr` 显式归属，分配器经 `allocator.hpp` 统一切换（默认 `jemalloc`），没有 stop-the-world 停顿 |
| **数据布局** | 12–16 B 对象头、引用跳转、虚方法分派（依赖 JIT 内联） | 零虚表 `Block` / `BlockEntity` / `Item`；最小位宽压位 `ChunkSection`；稠密位集 `WorldTagBundle`（O(1)，约 37–40 KB）；编译期 `NbtCodec<T>`，无运行时反射 |
| **并行管线** | 以服务器主线程为中心；并行生成 / 光照通常依赖 C2ME、ScalableLux 等额外模组 | `WorldGenScheduler` 多 worker + SIMD 噪声内核；`LightService` 经无锁 SPSC 直读实时 `shared_ptr<const BaseChunk>`（无几何镜像）；`WorldChunkManager` 专用 I/O 线程 |
| **启动** | JVM 启动、类加载、JIT 预热；堆上限需预先配置 | 单一原生二进制，AOT 编译，没有预热阶段 |
| **原版行为** | 以「不改变原版行为」为目标 | 以只读 26.1 源码为依据，八条更新通道分别建模，保留活塞与更新顺序怪癖 |

**Fabric + Lithium 目前仍然领先的地方**（如实说明）：

- **生态**：Fabric API 与大量现成模组；TuffMC 尚无原生插件 / 模组 API。
- **成熟度**：多年线上生存与多人运营验证；TuffMC 尚未完成全量在线差分与长期多人压测。
- **行为基线**：Lithium 修改的就是原版代码；TuffMC 的一致性来自源码对照 + 153 项回归测试，需要持续证明。
- **对比数据**：我们**尚未**在同一硬件上与 Fabric + Lithium 做端到端基准，因此这里只做架构对照，不给出对比数字。

---

## 基准 · Benchmarks

独立子系统的离线基准（Intel Core i9-13980HX · Release · `jemalloc`）。它们衡量各模块自身的开销，**不代表完整在线多人负载下的端到端性能**。

| 基准 | 负载 | 结果 | 环境 |
|---|---|---|---|
| `worldgen_throughput_benchmark` | 32 × 32 = 1,024 FULL 区块 | 纯生成 **787.6 chunks/s**（1.30 s · 1.27 ms/chunk）<br>含异步双光层 **407.3 lit chunks/s**（2.51 s · 光照校验 1,024 / 1,024 · 安装偏差 0 / 6,144 · 安装 26.4 ms） | Release + jemalloc |
| `tuff_tick_benchmark` | 世吞红石 · 3,000 刻 · 70,111 方块 · 2,916 区块 · 峰值 5,187 活塞 | 每刻中位 **7.41 ms** · p95 37.44 ms · 区块缓存命中 99.72% | Windows MSVC |
| `tuff_random_tick_benchmark` | 9,000 区块 · 2.877 亿非空气方块 · `randomTickSpeed=3` | randomTick 中位 **3.47 ms** · 整刻中位 3.89 ms | WSL2 |
| `natural_spawn_benchmark` | 1 玩家 · 289 区块 · 怪物上限 70 | 每刻中位 **28.8 µs**（目标 < 300 µs） | WSL2 |
| `tuff_block_light_benchmark` | 500 轮 · 1,000 次光源变化 | 每对增删均值 **0.081 ms** | WSL2 |
| `tuff_fluid_perf_benchmark` | 1,000 刻 · 1,192 次流体调度 | 每刻中位 **0.019 ms** · 0 次 > 50 ms | WSL2 |

世界生成相对 `worldgen-opt` 之前的基线提速 **4.13×**。图表与复现命令见 **[Website · Benchmarks](https://melationin.github.io/TuffMC-Website/#benchmarks)** 与 [docs/performance.md](docs/performance.md)。

---

## 架构 · Architecture

```mermaid
flowchart LR
  C["26.1 client"] --> S["tuff_server<br/>protocol 775"]
  S --> K["tuff_core<br/>tick loop · tickets"]
  K --> G["WorldGenScheduler<br/>parallel workers"]
  K --> L["LightService<br/>one per dimension"]
  K --> W["WorldChunkManager<br/>async Anvil I/O"]
  G -. light inputs .-> L
  W --> D[("region/*.mca<br/>level.dat")]
```

- **核心与网络分离**：`tuff_core` 不包含任何 `tuff/network/*` 头文件；`tuff_server` 与调试客户端 `tuff_client` 均为独立可选构建。网络断连或积压不会中断核心更新链。
- **八条更新通道**：shape update · `neighborChanged` · 放置 / 移除回调 · 方块计划刻 · 流体计划刻 · `BlockEvent` · `GameEvent` · 方块实体刻——分别建模，不合并为泛化的邻居刷新。
- **加载票**：`TicketSourceManager` 按 26.1 等级传播（Full = 33 / BlockTicking = 32 / EntityTicking = 31）决定驻留与可刻。
- **协议数据**：固定来自 26.1 原版导出，不猜数值 ID；普通方块变化在区块广播阶段合并，成功方块事件立即发送。

---

## 当前状态 · Status

逐模块状态（已完成 / 未测试 / 未完成）与依赖关系见 **[交互式进度树](https://melationin.github.io/TuffMC-Website/#progress)**（数据源 [docs/progress-tree.json](docs/progress-tree.json)）。

<details>
<summary><strong>已闭环（源码对照 + C++ CTest）</strong></summary>

- 严格分阶段的 `ServerLevel.tick` 流水线；1,168 方块 / 29,873 状态的形状与光学元数据；红石与移动活塞；全量随机刻
- `FlowingFluid` 传播与反应，实体 / 玩家流体推流
- 完整 `BlockEvent`、60 项 `GameEvent` + `VibrationSystem` 与幽匿系列（`SculkSpreader`、`WardenSpawnTracker`）；`LevelEvent`、音效与粒子载荷广播
- 每维度独立的无锁双光层 `LightService` 与协议 775 光照包
- 加载票传播、异步 Anvil 持久化（`region` / `entities` / `poi`、`level.dat`、`world_clocks.dat` 等）、`DataFixer` 升级管线与跨 region 的 `AtomicJournal` 崩溃恢复
- 89 种原版生物（含末影龙龙战、凋灵、监守者、26.1 新生物）、寻路与 AI、自然刷怪；1,506 种物品、1,085 张战利品表、1,515 份配方、附魔与药水
- 49 / 49 种方块实体具象化（0 骨架）
- 并行世界生成：噪声 / 群系 / 地表 / 雕刻器、16 / 16 种 `StructureType` 与生成期方块实体
- 多维度 `ServerWorldSet`、`WorldClocks`、传送门与多人睡眠跳夜
- Brigadier 风格命令系统（41 类参数、完整实体选择器）与协议 775 指令树同步
- 原生 `tuff_server`：在线 / 离线加密握手（纯 C++20 RSA / AES-CFB8 / SHA-1）、帧压缩、区块 / 实体同步与容器菜单

</details>

**尚未声称：** 与真实 26.1 JVM 服务端 / 客户端的全量在线差分、长期多人压测、原生插件 API，以及少量 `// TODO`（客户端粒子音效细节、部分数据包扩展 Provider、热路径优化）。见 [docs/compatibility.md](docs/compatibility.md)。

---

## 快速开始 · Quick start

**1 · 提取官方 26.1 资产**（首次必需）

> [!NOTE]
> 仓库**不分发**任何 Mojang 资产。请用自备的官方 Minecraft Java Edition **26.1** `server.jar` 提取（需要 Python 3.10+ 与 JDK 25+，输出至已 gitignore 的 `assets/`，见 [assets/README.md](assets/README.md)）。

```bash
python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar
# 同时构建 Windows 调试客户端 tuff_client 时追加：
#   --client-jar /path/to/26.1.jar
```

**2 · 构建并运行 CTest**（WSL / Ubuntu 24.04；依赖 `build-essential`、`cmake` ≥ 3.24、`ninja-build`、`zlib1g-dev`、`libjemalloc-dev`）

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_BUILD_BENCHMARKS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure -j8
```

**3 · 运行**

#### 快速开服（Dedicated 服务端模式）

1. 将构建产物 `tuff_server` 与上一步提取的 `assets/` 放入服务端目录（或通过 `--assets` / `TUFF_ASSETS_DIR` 指定资产路径）。
2. 初始化配置模板：`./tuff_server --init-settings`，按需编辑 `server.properties`（26.1 原版键）与 `tuff.toml`（线程、日志、备份等引擎选项）。
3. 同意 EULA：将 `eula.txt` 中的 `eula=false` 改为 `eula=true`（容器 / CI 可传 `--accept-eula` 或设置 `TUFF_EULA=TRUE`）。
4. 零参数启动：`./tuff_server`（或 `--server-dir /path/to/server`）。看到 `Done (x.xxxs)! For help, type "help"` 即可进服；控制台输入 `stop` 或按 Ctrl+C 优雅关服（二次 Ctrl+C 为紧急中止）。

#### 从原版 26.1 服务端迁移

1. **先停掉原版 `server.jar`**（`session.lock` 会阻止两个进程同时以读写模式打开同一世界）并做好备份。
2. 无损预检：`./tuff_server --check-world ./world`
   - **A 读写直开**：直接将 `tuff_server` 放入原版 26.1 服务端目录运行，沿用 `server.properties`、`ops.json`、`whitelist.json`、`players/*` 与维度目录。
   - **B 只读**：存在尚未支持的数据包或自定义维度，可进服浏览但不会写回磁盘。
   - **C 需升级**：1.21 等旧布局/旧版本存档，执行 `./tuff_server --forceUpgrade`（先自动备份到 `../backups`，再原子迁移至 26.1 布局并升级区块）。
   - **D 拒绝**：例如未来版本存档、`Mixed` 半升级目录、锁冲突或缺少必需资产，按提示排查。
3. 回到原版：在 TuffMC 执行 `stop` 优雅关服后，原版 `server.jar` 可直接打开同一目录。

> 完整配置体系（`CLI > TUFF_* > tuff.toml > server.properties > 26.1 默认值`）、7 级资产发现链、Docker / systemd 部署与错误速查见 **[专用服务端用户手册](docs/server_guide.md)**；离线测试/CI 参数与机读 stdout 契约见 **[Dev/CI CLI 参考](docs/server_dev_cli.md)**。
>
> 兼容性边界：当前对原版 26.1 存档与配置的互通结论依据 **Java 26.1 源码对照**与 **C++ 回归测试**，真实官方 26.1 `server.jar` 双向差分尚未运行（见 [docs/compatibility.md](docs/compatibility.md)）。

```bash
# 离线红石/世界模拟器：内置示例 + 逐刻 JSON 快照
./build/tuff_cli --demo --ticks 10 --dump

# Dev/CI 模式（显式指定 --ticketed-world / --world / --ticks 时切换）
./build/tuff_server --bind 127.0.0.1 --port 25565 \
  --ticketed-world /path/to/save \
  --worldgen ./assets/worldgen26_1
```

<details>
<summary>Windows（MSVC + 静态 jemalloc）与 CMake 选项</summary>

```powershell
cmake -S . -B build-jemalloc -G "Visual Studio 18 2026" -A x64 `
  -DCMAKE_PREFIX_PATH="$PWD/third_party/vcpkg-installed/x64-windows-static" `
  -DTUFF_BUILD_VANILLA_SERVER=ON
cmake --build build-jemalloc --config Release -j 6
ctest --test-dir build-jemalloc -C Release --output-on-failure
```

| 选项 | 默认 | 说明 |
|---|---|---|
| `TUFF_ALLOCATOR` | `jemalloc` | 分配后端：`jemalloc` 或 `system`（Linux 自定义安装可加 `-DCMAKE_PREFIX_PATH`） |
| `TUFF_BUILD_VANILLA_SERVER` | `OFF` | 构建协议 775 服务端 `tuff_server`、`tuff_protocol` 与网络测试 |
| `TUFF_BUILD_CLIENT` | `OFF` | 构建 Windows 轻量 OpenGL 调试客户端 `tuff_client` |
| `TUFF_BUILD_BENCHMARKS` | `OFF` | 构建刻 / 流体 / 光照 / 随机刻 / 世界生成 / 刷怪基准 |
| `TUFF_BENCHMARK_COUNT_ALLOCATIONS` | `OFF` | 为 `tuff_tick_benchmark` 开启全局 `new` 分配计数 |
| `TUFF_FETCH_ZLIB` | `ON` | 系统缺少 zlib 时自动拉取固定版本 |

</details>

---

## 文档与贡献 · Docs & contributing

- **文档**：[docs/README.md](docs/README.md) · [docs/server_guide.md](docs/server_guide.md) · [docs/server_dev_cli.md](docs/server_dev_cli.md) · [docs/architecture.md](docs/architecture.md) · [docs/protocol775.md](docs/protocol775.md) · [docs/compatibility.md](docs/compatibility.md)
- **规范与进度**：[AGENTS.md](AGENTS.md) · [PLAN.md](PLAN.md) · [task/TASKS.md](task/TASKS.md)
- **贡献要求**：行为修改以只读 26.1 Java 源码为依据（包括更新顺序与原版漏洞）；`tuff_core` 不得引入 `tuff/network/*`；未实现路径保留 `// TODO` 并在 `docs/` 说明；提交前 `ctest --test-dir build --output-on-failure` 必须 100% 通过。

## 致谢 · Acknowledgements

在区块 / 爆炸 / 状态表布局与并行架构上，TuffMC 参考了这些优秀项目的思路：
[Lithium](https://github.com/CaffeineMC/lithium) · [SteelMC](https://github.com/Steel-Foundation/SteelMC) · [C2ME](https://github.com/RelativityMC/C2ME-fabric) · [ScalableLux](https://github.com/RelativityMC/ScalableLux)

## 许可证 · License

[GNU Lesser General Public License v3.0](LICENSE)

<sub>Minecraft 是 Mojang AB / Microsoft 的商标。TuffMC 是独立开源项目，与 Mojang AB 或 Microsoft 无隶属或授权关系。</sub>
