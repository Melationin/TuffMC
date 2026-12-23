<div align="center">
  <img src=".github/assets/tuff-logo.svg" width="128" height="128" alt="TuffMC">
  <h1>TuffMC</h1>
  <p><strong>面向 Minecraft Java 版 26.1 的高性能模拟器</strong></p>
  <p>C++20 · 逐刻模拟 · 可嵌入 · Alpha</p>
  <p>
    <a href="#运行第一个模拟">离线运行</a> ·
    <a href="#把模拟嵌入自己的程序">嵌入开发</a> ·
    <a href="#测量每刻耗时">性能测试</a> ·
    <a href="docs/README.md">文档</a> ·
    <a href="https://melationin.github.io/TuffMC-Website/">项目主页</a>
  </p>
</div>

TuffMC 用 C++20 实现 Minecraft 的游戏刻循环（tick loop）。你可以在本地推进一台红石机器，逐刻检查活塞和方块状态，也可以让几百个实体在同一间密室里推挤，测量每刻的计算开销。整个过程无需启动客户端或监听网络端口。

模拟的目标是**在保留原版更新顺序和行为的前提下，缩短每刻的计算时间**。如果只需要其中一部分机制，可以把共享算法接到自己的世界实现上，由世界决定怎样存储方块、查找实体和安排每一刻。需要玩家连接时，可以启用服务端。

## 运行第一个模拟

内置示例只有四个方块。放下最后一块平滑石，侦测器感知到变化，隔着一块平滑石给朝上的活塞供电。

![第 0 刻待机，第 2 刻侦测器通电、活塞伸出，第 4 刻断电回缩，第 6 刻复位](.github/assets/tick-trace.svg)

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

`tuff_cli` 的离线导入只覆盖部分存档行为。先查看标准错误中的 `unsupported_blocks` 和 `*_not_simulated` 计数，再判断结果是否可用。需要加载票、实体持久化和存档写回时，使用完整世界的[存档工作流](docs/storage.md)。

</details>

## 把模拟嵌入自己的程序

| 你想做什么 | CMake 目标 | 构建选项 |
| --- | --- | --- |
| 使用自己的方块存储、实体索引和时间调度 | `tuff_simulation_kernels` | `TUFF_KERNELS_ONLY=ON` |
| 在一块有限空间里搭建和测试机器 | `tuff_simulation` | `TUFF_SIMULATION_ONLY=ON` |
| 使用完整区块、加载票、光照、世界生成和存档 | `tuff_core` | 常规构建，可关闭服务端 |

三个入口共享模拟逻辑。自定义世界可以按需接入红石、活塞、流体、漏斗、实体碰撞、推挤与骑乘。**刻循环由世界安排**。例如，实体推挤需要查询附近的碰撞箱，世界可以用区段索引加速查询，也可以在很小的场景里直接遍历实体。

从[自定义稀疏世界示例](tests/standalone_custom_host_test.cpp)或[轻量实体示例](tests/standalone_simple_entities_test.cpp)开始。两种独立构建都无需官方游戏资源。下面的命令只编译共享算法及其测试。

```bash
cmake -S . -B build-kernels -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_KERNELS_ONLY=ON -DTUFF_ALLOCATOR=system -DBUILD_TESTING=ON
cmake --build build-kernels --parallel 6
ctest --test-dir build-kernels --output-on-failure
```

各世界可以采用不同的随机数序列，接入的机制也可以不同。具体接口和限制见[共享模拟逻辑](docs/simulation.md)、[架构](docs/architecture.md)和[实体系统](docs/entities.md)。

## 测量每刻耗时

沿用上面的 `build-sim` 目录，运行一个无需外部存档的密集推挤测试。

```bash
cmake --build build-sim --target tuff_creeper_cramming_benchmark --parallel 6
./build-sim/tuff_creeper_cramming_benchmark \
  --start 512 --max 512 --first-warmup 100 --ticks 256
```

程序在 4 × 4 × 3 的房间里放入 512 只苦力怕，关闭拥挤伤害，预热 100 刻，再逐刻计时 256 刻。先确认 `CRAMMING_ROW` 中的 `alive=512`，再看平均每刻耗时（`mean_ms`）、中位数、P95 和最大值。计时包含 `World::tick()` 和清空事件日志的开销。

比较版本时，固定输入、编译选项、预热和采样窗口，并核对机器完成的工作。比如测试世吞，应同时记录推进距离、TNT 数量和最终方块状态。更多场景见[基准程序](benchmarks/)、[投影导入说明](docs/litematic.md)和[历史性能分析](docs/performance.md)。

## 兼容性与验证

TuffMC 处于 **Alpha** 阶段，行为参照 Minecraft Java 版 **26.1**（DataVersion 4786）。项目分别记录原版源码对照、C++ 回归测试和真实原版服务端差分。三者的覆盖范围不同。

已经通过原版 → TuffMC → 原版的存档副本验证矿车乘客、牛、经验球、容器物品和红石灯延迟熄灭，也对照过高压苦力怕的头颅掉落和牛繁殖经验。其他实体、数据包和多人场景仍需逐项验证。详见[兼容性边界](docs/compatibility.md)与[验证记录](task/TASKS.md)。

> [!IMPORTANT]
> 使用已有世界时请先备份，在副本上测试。默认预检按维度抽样。下方的 `--check-world --full` 会扫描全部区块槽位，仍不能保证所有原版行为等价。

## 可选的服务端

`tuff_server` 在完整模拟世界上提供 Java 版协议 775 的玩家连接、控制台和存档管理。默认 CMake 配置启用此目标。运行服务端、世界生成或完整回归测试前，请按[资源提取说明](assets/README.md)准备自己持有的官方 26.1 `server.jar`、Python 3.10+ 和 JDK 25+。

```bash
python3 scripts/extract_assets.py --server-jar /path/to/server-26.1.jar
cmake -S . -B build-server -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-server --target tuff_server --parallel 6
./build-server/tuff_server --check-world /path/to/world-copy --full
```

新建世界可跳过预检。运行 `./build-server/tuff_server --init-settings` 生成配置，阅读并同意 EULA 后，在同一目录将 `eula.txt` 中的 `eula` 设为 `true`，然后运行 `./build-server/tuff_server --nogui`。更多选项见[开服手册](docs/server_guide.md)和[开发与自动化参数](docs/server_dev_cli.md)。

## 参与开发

行为修改请附上 26.1 源码依据和可复现的测试。完整回归需要先提取资源，然后配置 `-DTUFF_BUILD_TESTS=ON`，构建全部目标并运行 CTest。参阅[开发约定](AGENTS.md)、[路线图](PLAN.md)和[工作记录](task/TASKS.md)。

感谢 [Lithium](https://github.com/CaffeineMC/lithium)、[SteelMC](https://github.com/Steel-Foundation/SteelMC)、[C2ME](https://github.com/RelativityMC/C2ME-fabric) 和 [ScalableLux](https://github.com/RelativityMC/ScalableLux) 提供的优化思路。

[LGPL-3.0](LICENSE) · Minecraft 是 Mojang AB / Microsoft 的商标。TuffMC 是独立开源项目，与 Mojang AB 或 Microsoft 无隶属或授权关系。
