# TUFF 使用与设计指南

TUFF 是面向 Minecraft Java 版 26.1 的 C++20 游戏逻辑模拟器。你可以在没有玩家和网络连接的情况下推进世界、观察中间状态，或把部分模拟逻辑嵌入自己的程序。需要玩家交互时，可以运行附带的服务端。

[离线示例](#运行第一个模拟) · [自定义世界](#把模拟嵌入自己的程序) · [使用限制](#使用限制) · [服务端](#可选的服务端) · [性能基准与对比](benchmark.md)

## 项目目标

1. **缩短每刻的计算时间。** 用同一份机器输入和固定的刻数比较版本，同时检查完成的工作。例如，一台因更新顺序变化而停机的世吞，即使每刻耗时更低，也不能算作优化成功。
2. **保留影响机器运行的原版行为。** 重点检查方块更新的先后顺序、计划刻、活塞事件和实体交互。对于短脉冲，比较中间状态和最终状态同样重要。
3. **让模拟逻辑能脱离完整世界运行。** 一段测试只用到几十个方块时，调用方可以提供一小块数组或稀疏存储。需要跨区块运行、加载票和存档时，可以换用完整世界。

## 设计思路

### 由世界安排每一刻

世界负责推进时间、决定哪些区块和实体可以执行、提供随机源，并在适当的阶段调用模拟算法。完整世界和固定网格可以复用[阶段顺序](../include/tuff/simulation/simulation_tick.hpp)。正常推进时，先执行到期的方块刻和流体刻，再进行区块处理、广播和方块事件，最后推进实体和方块实体。自定义世界也可以按需调用独立算法。

以侦测器为例。世界负责保存方块状态和待执行的计划刻。计划刻到期时，[调度逻辑](../include/tuff/simulation/scheduled_dispatch.hpp)重新检查该位置的方块。如果侦测器已被替换，旧回调就不能再给新方块通电。

### 把查询和行为分开

模拟算法声明需要的能力，世界选择如何实现这些能力。下表列出几处实际分工。

| 机制 | 共享逻辑 | 世界负责 |
| --- | --- | --- |
| 活塞 | 判断哪些方块可以推动、计算移动方向 | 读取邻近方块、提交移动、更新周围实体 |
| 实体推挤 | 判断相交、施加推力、处理拥挤伤害 | 保存实体、查询附近的碰撞箱、维护空间索引 |
| 骑乘 | 双向挂接、环检测、换乘与下车冷却 | 实体生命周期、座位位置、下车安全检查与存档 |
| 漏斗 | 物品插入、传输和冷却规则 | 找到容器、写回槽位、发送变更通知 |

例如，密集场景可以把碰撞箱的坐标按字段分开存储（SoA），批量筛选可能相交的实体。小型世界可以直接遍历实体。索引属于世界，接入推挤算法无需复制完整世界的存储结构。

### 完整世界如何唤醒漏斗

启用的漏斗在没有物品可转运时，订阅自身、上方和输出格的变化。休眠期间，世界仍按原顺序遍历方块实体，但不会让每个漏斗逐刻搜索矿车和箱船。容器实体的碰撞箱进入或离开目标格、实体加入或移除、区段可见性改变，以及停靠时的库存变化，都会通知相关漏斗。远处有没有实体不影响这条路径。

实际转运时先查方块容器。若需要从重叠的容器实体中随机选一个，选中空来源或已满目标后，漏斗下一刻会重新尝试。只有一个候选且无法转运时，漏斗可休眠，因而可能比原版少调用 `nextInt(1)`。模拟器不保证世界随机数序列逐刻一致。

## 运行第一个模拟

内置示例只有四个方块。放下最后一块平滑石，侦测器感知到变化，隔着一块平滑石给朝上的活塞供电。

![第 0 刻待机，第 2 刻侦测器通电、活塞伸出，第 4 刻断电回缩，第 6 刻复位](../.github/assets/tick-trace.svg)

在 Linux 或 WSL 中，准备支持 C++20 的编译器、CMake 3.24+、Ninja、zlib 和 jemalloc 开发包。下面只构建离线工具。首次配置时可能看到缺少官方资源的警告，内置示例可直接运行。

```bash
git clone https://github.com/Melationin/TuffMC.git
cd TuffMC
cmake -S . -B build-sim -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=OFF -DTUFF_BUILD_TOOLS=ON \
  -DTUFF_BUILD_BENCHMARKS=ON
cmake --build build-sim --target tuff_cli --parallel 6
./build-sim/tuff_cli --demo --ticks 8 --dump > trace.jsonl
```

`trace.jsonl` 包含初始状态和之后每刻的快照，共 9 行。每行是一个 JSON 对象，包含 `time`、`blocks` 和 `entities`。上图选取其中四帧，红线表示侦测器的输出。想确认活塞何时开始回缩，可以检查坐标 `(2, 0, 4)` 的方块类型。

```bash
python3 - <<'PY'
import json
with open("trace.jsonl") as snapshots:
    for frame in map(json.loads, snapshots):
        blocks = {(b["x"], b["y"], b["z"]): b for b in frame["blocks"]}
        base = blocks[2, 0, 4]
        print(frame["time"], base["name"], base["properties"].get("extended", "-"))
PY
```

第 2 刻，活塞的 `extended` 变为 `true`。第 4、5 刻，底座位置变成 `minecraft:moving_piston`。第 6 刻，它重新成为收回的活塞。只比较开始和结束两帧，就会漏掉中间的整个脉冲。

<details>
<summary>用自己的 Anvil 存档做离线实验</summary>

```bash
./build-sim/tuff_cli --world /path/to/world-copy \
  --dimension minecraft:overworld --force 0 0 --ticks 20 --dump > world.jsonl
```

`--force` 接受区块坐标，可重复传入。跨区块机器要把相关区块一起选上。**离线工具先读取存档，再按坐标筛选。** 如果所选维度含有未生成完整的区块，即使它们位于指定范围外，导入也可能报 `chunk is not fully generated`。这类存档可改用下方的完整世界入口。

`tuff_cli` 的离线导入只覆盖部分存档行为。先查看标准错误中的 `unsupported_blocks` 和 `*_not_simulated` 计数，再判断结果是否可用。需要加载票、实体持久化和存档写回时，使用完整世界的[存档工作流](storage.md)。

</details>

## 把模拟嵌入自己的程序

| 你想做什么 | CMake 目标 | 构建选项 |
| --- | --- | --- |
| 使用自己的方块存储、实体索引和时间调度 | `tuff_simulation_kernels` | `TUFF_KERNELS_ONLY=ON` |
| 在一块有限空间里搭建和测试机器 | `tuff_simulation` | `TUFF_SIMULATION_ONLY=ON` |
| 使用完整区块、加载票、光照、世界生成和存档 | `tuff_core` | 常规构建，可关闭服务端 |

三个入口共享模拟逻辑。自定义世界可以按需接入红石、活塞、流体、漏斗、实体碰撞、推挤与骑乘。**刻循环由世界安排**。例如，实体推挤需要查询附近的碰撞箱，世界可以用区段索引加速查询，也可以在很小的场景里直接遍历实体。

从[自定义稀疏世界示例](../tests/standalone_custom_host_test.cpp)或[轻量实体示例](../tests/standalone_simple_entities_test.cpp)开始。两种独立构建都无需官方游戏资源。下面的命令只编译共享算法及其测试。

```bash
cmake -S . -B build-kernels -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_KERNELS_ONLY=ON -DTUFF_ALLOCATOR=system -DBUILD_TESTING=ON
cmake --build build-kernels --parallel 6
ctest --test-dir build-kernels --output-on-failure
```

各世界可以采用不同的随机数序列，接入的机制也可以不同。具体接口和限制见[共享模拟逻辑](simulation.md)、[架构](architecture.md)和[实体系统](entities.md)。

## 测量每刻耗时

沿用上面的 `build-sim` 目录，运行一个无需外部存档的密集推挤测试。

```bash
cmake --build build-sim --target tuff_creeper_cramming_benchmark --parallel 6
./build-sim/tuff_creeper_cramming_benchmark \
  --start 512 --max 512 --first-warmup 100 --ticks 256
```

程序在 4 × 4 × 3 的房间里放入 512 只苦力怕，关闭拥挤伤害，预热 100 刻，再逐刻计时 256 刻。先确认 `CRAMMING_ROW` 中的 `alive=512`，再看平均每刻耗时（`mean_ms`）、中位数、P95 和最大值。计时包含 `World::tick()` 和清空事件日志的开销。

比较版本时，固定输入、编译选项、预热和采样窗口，并核对机器完成的工作。比如测试世吞，应同时记录推进距离、TNT 数量和最终方块状态。更多场景见[基准程序](../benchmarks/)、[投影导入说明](litematic.md)和[历史性能分析](performance.md)。

详细的场景规模、计时窗口和结果见 [TickLab 基准与 Fabric + Lithium 对比](benchmark.md)。这里的单进程推挤测试使用不同的规模和计时方式，不能直接与 TickLab 的 E3 数字相除。

## 使用限制

| 范围 | 当前边界 |
| --- | --- |
| 共享算法 | 自定义世界需要提供所用机制的读写、事件及调度接口。完整 AI、传送门、维度切换和玩家交互仍依赖完整世界。 |
| 随机性 | 不要求各世界消耗相同的随机数序列。对随机掉落和刷怪应验证数量范围或多轮分布。 |
| 离线导入 | `tuff_cli` 侧重读取和输出快照。它只导入部分实体和方块实体，不能用来验证完整存档往返。 |
| 存档 | 默认预检每个维度分别抽查至多 64 个地形区块和 64 个实体区块。遇到无法安全还原的乘客树，受管区块会拒绝部分加载。 |
| 数据包与维度 | 世界数据包请使用目录形式。当前 ZIP 包发现尚未实现。默认世界高度上限为 384 格，可通过 `TUFF_MAX_WORLD_HEIGHT` 在编译时调整，最高 1024 格。 |
| 服务端 | 部分运维选项尚未生效，包括 RCON 和 Query。联机行为和长时间多人负载仍需进一步验证。 |

### 已验证的范围

TUFF 处于 **Alpha** 阶段，行为参照 Minecraft Java 版 **26.1**（DataVersion 4786）。项目分别记录原版源码对照、C++ 回归测试和真实原版服务端差分。三者的覆盖范围不同。

已经通过原版 → TUFF → 原版的存档副本验证矿车乘客、牛、经验球、容器物品和红石灯延迟熄灭，也对照过高压苦力怕的头颅掉落和牛繁殖经验。其他实体、数据包和多人场景仍需逐项验证。详见[兼容性边界](compatibility.md)与[验证记录](../task/TASKS.md)。

> [!IMPORTANT]
> 使用已有世界时请先备份，在副本上测试。默认预检按维度抽样。下方的 `--check-world --full` 会扫描全部区块槽位，仍不能保证所有原版行为等价。

## 可选的服务端

`tuff_server` 在完整模拟世界上提供 Java 版协议 775 的玩家连接、控制台和存档管理。默认 CMake 配置启用此目标。运行服务端、世界生成或完整回归测试前，请按[资源提取说明](../assets/README.md)准备自己持有的官方 26.1 `server.jar`、Python 3.10+ 和 JDK 25+。

```bash
python3 scripts/extract_assets.py --server-jar /path/to/server-26.1.jar
cmake -S . -B build-server -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-server --target tuff_server --parallel 6
./build-server/tuff_server --check-world /path/to/world-copy --full
```

如果已经按[首页](../README.md)编译，将下文的 `build-server` 换成 `build` 即可。新建世界可跳过预检。运行 `./build-server/tuff_server --init-settings` 生成配置，阅读并同意 EULA 后，在同一目录将 `eula.txt` 中的 `eula` 设为 `true`，然后运行 `./build-server/tuff_server --nogui`。更多选项见[开服手册](server_guide.md)和[开发与自动化参数](server_dev_cli.md)。

## 参与开发

行为修改请附上 26.1 源码依据和可复现的测试。完整回归需要先提取资源，然后配置 `-DTUFF_BUILD_TESTS=ON`，构建全部目标并运行 CTest。参阅[开发约定](../AGENTS.md)、[路线图](../PLAN.md)和[工作记录](../task/TASKS.md)。

感谢 [Lithium](https://github.com/CaffeineMC/lithium)、[SteelMC](https://github.com/Steel-Foundation/SteelMC)、[C2ME](https://github.com/RelativityMC/C2ME-fabric) 和 [ScalableLux](https://github.com/RelativityMC/ScalableLux) 提供的优化思路。

[LGPL-3.0](../LICENSE) · Minecraft 是 Mojang AB / Microsoft 的商标。TUFF 是独立开源项目，与 Mojang AB 或 Microsoft 无隶属或授权关系。
