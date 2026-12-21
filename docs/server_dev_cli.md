# TuffMC `tuff_server` 开发者与 CI 测试方言参考（Dev/CI CLI）

本文档说明 `tuff_server` 在自动化测试、CTest 冒烟脚本、基准测试与协议调试场景下的 **Dev/CI CLI 方言**。面向普通开服与原版 26.1 存档迁移的用户请阅读 [专用服务端用户手册](server_guide.md)。

---

## 1. 方言触发规则与隔离契约

`tuff_server` 在启动时扫描整个 `argv`（与参数出现顺序无关）决定进入哪一种方言：

1. **触发条件**：只要命令行出现以下 **6 个参数中的任意一个**，即进入 **Dev/CI 方言**：
   - `--ticks <N>`
   - `--world <dir>`
   - `--schematic <file>`
   - `--ticketed-world <dir>`
   - `--fluid-basin`
   - `--debug-redstone-kit`
2. **禁止混用**：将 Dedicated 专属参数（如 `--init-settings` / `--initSettings`、`--accept-eula`、`--check-world`、`--forceUpgrade`、`--safeMode`、`--read-only`、`--server-dir` / `--universe`、`--level-name`、`--config`、`--nogui` / `-nogui`）与上述 Dev 参数组合时，会直接报错并以退出码 `2` 退出。
3. **默认行为差异（冻结 CTest 契约）**：
   - 默认绑定 `127.0.0.1:25565`（Dedicated 模式默认 `0.0.0.0:25565`）。
   - 默认创造模式（`gamemode = 1`）、启用命令方块（`enableCommandBlock = true`）。
   - 不指定数据源时运行内存平滑石测试平台（9 区块，或 `--single-platform` 单区块）。
   - **不检查 `eula.txt`**，也不自动生成 `eula.txt`、`server.properties` 或 `tuff.toml`（以免污染 CTest 临时目录）。
   - 不自动发现当前目录的 `server.properties`；仅在显式传入 `--server-properties <file>` 时读取。

> **重要语义提醒：`--world <dir>` ≠ 原版 `level-name`**  
> 在 Dev/CI 方言中，`--world <dir>` 是**只读 Anvil 存档导入**，不会创建 `session.lock`，也不会把任何方块、实体或元数据写回磁盘。若要启用加载票驱动读写与 Anvil 写回，请使用 `--ticketed-world <dir>`；若要在 Dedicated 模式下按原版习惯打开世界，请使用 `--server-dir` + `--level-name`（见 [server_guide.md](server_guide.md)）。

---

## 2. Dev/CI 命令行参数总览

### 2.1 数据源与测试夹具（互斥选择）

| 参数 | 语义与约束 |
|---|---|
| *（无数据源）* | 运行默认 9 区块内存平滑石测试平台（加 `--single-platform` 为单区块） |
| `--world <dir>` | **只读导入** Anvil 存档；不写回磁盘。可配 `--dimension <ns:path>`、`--chunk x,z`（可重复）、`--skip-non-full-chunks` |
| `--schematic <file>` | **只读导入** `.litematic` 投影；不可与 `--chunk` 混用。可配 `--offset x,y,z`、`--allow-unsupported`（将未实现方块替换为 `minecraft:smooth_stone` 并打印 `SUBSTITUTED`） |
| `--ticketed-world <dir>` | 以加载票驱动模式打开存档，启用 `WorldChunkManager` 异步加载/卸载与 Anvil 写回（持有 `session.lock`）；不可与 `--chunk`、`--offset`、`--fluid-basin` 混用 |
| `--fluid-basin` | 流体垂直测试夹具（用于 `validation/protocol775/backpressure_test.py` 等压测脚本） |
| `--entity-fixture` / `--entity-cram-count <N>` | 实体拥挤/同步测试夹具（`N ∈ [1, 5000]`） |

### 2.2 网络、视野、世界生成与运行控制

| 参数 | 默认 / 说明 |
|---|---|
| `--bind <ipv4>` | 监听 IPv4 地址（Dev 默认 `127.0.0.1`） |
| `--port <0..65535>` | 监听端口（`0` 由操作系统分配空闲端口，用于自动化并发测试） |
| `--ticks <1..10000000>` | 运行指定刻数后优雅退出并输出 `STOPPED` |
| `--assets <dir>` | 指定 26.1 资产目录 |
| `--server-properties <file>` | 显式加载指定 `server.properties` 文件 |
| `--admin-dir <dir>` | 指定 `ops.json` / `whitelist.json` / `banned-*.json` 目录 |
| `--max-players <N>` / `--motd <text>` | 覆盖最大人数与 MOTD |
| `--online-mode` / `--no-online-mode` | 开启或关闭正版加密握手（默认离线） |
| `--compression-threshold <N>` | 网络帧压缩阈值（`-1` 关闭） |
| `--view-distance <2..max>` | 协议网络视野半径（默认 `3`） |
| `--ticket-view-distance <2..32>` | `--ticketed-world` 玩家加载票视野半径（默认 `3`） |
| `--simulation-distance <2..32>` | 模拟距离（默认 `10`） |
| `--force-margin <0..16>` | 强加载边距（默认 `2`） |
| `--seed <int64>` | 仅用于 `--ticketed-world`：新建世界或校验已有世界种子 |
| `--dimension <ns:path>` | 目标维度（默认 `minecraft:overworld`） |
| `--spawn <x,y,z>` | 设置出生点坐标 |
| `--worldgen <dir>` / `--no-worldgen` | 指定 `worldgen26_1` 在线世界生成资产目录，或禁用世界生成 |
| `--worldgen-threads <N>` | `WorldGenScheduler` worker 线程数 |
| `--no-light` | 禁用光照计算 |
| `--sync-worldgen-light` / `--async-worldgen-light` | 切换世界生成与光照对接模式（默认异步） |
| `--light-workers <1>` | 光照后台线程数（目前每维度固定 `1`） |
| `--wait-light-before-send` | 等光照就绪后再向客户端发送区块 |
| `--preserve-block-state-nbt` | 在 `--ticketed-world` 增量保存时保留 `block_states` 及仍在使用的调色板条目上的扩展标签，默认关闭 |
| `--eager-autosave` | 关闭 `saveOnlyOnUnload`，启用周期自动保存 |
| `--region-compression deflate\|lz4\|none` | 设置 region 压缩格式 |
| `--data-pack <path>` | 加载额外数据包目录（可多次传入） |
| `--debug-redstone-kit` | 为加入玩家发放红石调试九格物品栏 |
| `--command-permission-level <0..4>` | 覆盖默认命令权限等级 |
| `--no-console` | 禁用控制台输入线程（非交互脚本推荐） |
| `--no-tick-report` | 关闭每秒向玩家聊天栏发送 tick 耗时报告 |

---

## 3. 机读 stdout 契约（冻结）

现有 Python 冒烟脚本（如 `validation/protocol775/socket_test.py`、`backpressure_test.py`、`managed_world_smoke.py`、`block_tags_server_smoke.py`）依赖以下直接输出到 `stdout` 的逐字标记行（**不加日志时间戳前缀**）：

### 3.1 通用生命周期标记

```text
LISTENING <bindHost>:<port>
TICK tick=<gameTime> ms=<ms> entities=<n> scheduled=<n> moving_pistons=<n> tick_rate=<rate>[ frozen]
SPRINT ticks_per_second=<tps> ms_per_tick=<ms>
STOPPED ticks=<n> mean_ms=<ms> max_ms=<ms> backpressure_disconnects=<n>
```

- `LISTENING`：socket 绑定并进入监听后立即输出；`--port 0` 时脚本由此解析实际分配的端口号。
- `TICK`：在第 `1` 刻及每 `100` 刻输出一次快照指标。
- `STOPPED`：所有连接分离、世界关闭与 `NetworkWriter` 停止后输出，作为退出前最终汇总行。

### 3.2 `--ticketed-world` 专属标记

```text
TICKETED_WORLD_CREATED seed=<seed> path=<dir>
TICKETED_WORLDGEN <dir|disabled> worldgen_threads=<n|auto>
TICKETED_GAME_RULES advanceTime=<0|1> tntExplodes=<0|1> waterSourceConversion=<0|1> lavaSourceConversion=<0|1> randomTickSpeed=<n>
TICKETED_WORLD_CLOCK <minecraft:overworld|minecraft:the_end> total_ticks=<n> partial_tick=<f> rate=<f> paused=<0|1>
TICKETED_TICKETS_LOADED <count>
TICKETED_DIMENSIONS count=<n> initial=<dim>
TICKETED_SPAWN x=<x> y=<y> z=<z>
TICKETED_WORLD_CLOSED complete=<0|1> saved=<n> unsaved=<n> worker_stopped=<0|1> resident_installs=<n>
TICKETED_WORLDGEN_STATS requested=<n> generated=<n> failed=<n> buffer_requests=<n> buffer_generated=<n> evicted=<n>
TICKETED_METADATA_SAVED metadata=<0|1> tickets=<0|1> clocks=<0|1> gamerules=<0|1>
```

关闭阶段若出现异常或未落盘区块，会向 `stderr` 输出：
- `TICKETED_WORLD_FATAL [<dim>] <msg>`
- `UNSAVED_CHUNK [<dim>] <cx> <cz> dirty=<v> saved=<v> error=<err>`

### 3.3 `--world` / `--schematic` / 标签 / 夹具标记

```text
WORLD loaded_chunks=<n> skipped_non_full_chunks=<n> block_ticks=<n> fluid_ticks=<n> block_entities=<n> entities=<n>
BLOCK_TAGS loaded packs=<n>
SCHEMATIC regions=<n> blocks=<n> anvils_replaced=<n> signs_skipped=<n> sign_block_entities_skipped=<n> entities=<n> independent_entity_uuids=<n> source_data_version=<dv> forced_chunks=<n> offset=<x,y,z> spawn=<x,y,z>
SUBSTITUTED <block_name> x<count> -> minecraft:smooth_stone
SKIPPED unsupported_block_tick=<name> count=<n>
SKIPPED unsupported_fluid_tick=<name> count=<n>
SKIPPED unsupported_block_entities=<n> unsupported_entities=<n>
FLUID_FIXTURE columns=<n>
ENTITY_FIXTURE creepers=<n>
LIGHTING disabled
```

---

## 4. 典型脚本调用示例

```bash
# 1. 协议 socket 冒烟：随机端口 + 有限刻数 + 内存平台 + 红石套件
./build/tuff_server --port 0 --ticks 160 --debug-redstone-kit

# 2. 只读导入原版 Anvil 世界中的指定区块（不写回）
./build/tuff_server --port 0 --ticks 40 --no-console \
  --world /path/to/world --chunk 0,0 --chunk -1,0 --spawn 8.5,66,8.5

# 3. 托管加载票世界 + 在线世界生成（异步双光层 + Anvil 写回）
./build/tuff_server --port 0 --ticks 80 --no-console \
  --ticketed-world /tmp/tuff_save --seed 12345 \
  --worldgen ./assets/worldgen26_1 --spawn -12.5,0.1,-12.5

# 4. 网络背压测试夹具
./build/tuff_server --port 0 --ticks 200 --assets ./assets --fluid-basin --debug-redstone-kit
```
