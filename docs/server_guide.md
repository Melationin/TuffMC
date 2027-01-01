# TuffMC 专用服务端用户手册（Dedicated Server Guide）

> **兼容性验证边界声明（遵守 [AGENTS.md](../AGENTS.md)）**：本手册描述的 Dedicated 启动流程、配置优先级、`WorldLayout` 布局、兼容门禁与原版 26.1 存档双向迁移能力，基于 **Minecraft Java Edition 26.1 只读源码对照**与 **C++ CTest 回归测试**。**真实官方 26.1 `server.jar` 双向（V→T→V / T→V→T）差分测试尚未运行**，因此在完成真服差分前，TuffMC 不声称与官方 `server.jar` 完全等价。部分可选维护参数（如 `--eraseCache`、`--recreateRegionFiles`）及部分 `server.properties` 原版属性（如 RCON / Query / JMX）目前仍为 `TODO`，遇到时服务端会显式报错或输出 `WARN`，不会静默假装已生效。

---

## 目录

1. [CLI 双方言与快速开服](#1-cli-双方言与快速开服)
2. [直接打开原版 26.1 世界与双向迁移指南](#2-直接打开原版-261-世界与双向迁移指南)
3. [配置体系与环境变量详解](#3-配置体系与环境变量详解)
4. [资产发现链与发行包结构](#4-资产发现链与发行包结构)
5. [生产部署示例（Docker 与 systemd）](#5-生产部署示例docker-与-systemd)
6. [控制台交互、内建命令与优雅关服](#6-控制台交互内建命令与优雅关服)
7. [常见启动错误、排查速查表与退出码](#7-常见启动错误排查速查表与退出码)

---

## 1. CLI 双方言与快速开服

`tuff_server` 将**Dedicated 专用服务端**与**Dev/CI 测试模式**集成在同一个原生二进制中，通过扫描完整 `argv` 自动识别方言（与参数顺序无关）：

- **Dedicated 方言**：**零参数启动**，或仅使用 `--server-dir`、`--nogui`、`--init-settings`、`--accept-eula`、`--check-world`、`--forceUpgrade`、`--safeMode`、`--read-only`、`--level-name`、`--port`、`--config`、`--assets`、`--help`、`--version` 等专用服参数。行为对齐原版 `java -jar server.jar --nogui`。
- **Dev/CI 方言**：只要命令行出现 `--ticks`、`--schematic`、`--world`、`--ticketed-world`、`--fluid-basin`、`--debug-redstone-kit` 中的**任意一个**，即切换到测试/脚本方言。详见 [Dev/CI CLI 参考](server_dev_cli.md)。
- **禁止混用**：同时传入两种方言的专属参数（例如 `--ticks 100 --init-settings`）会直接报错并以退出码 `2` 退出。

### 1.1 首次开服（四步启动）

1. **准备发行包与官方 26.1 资产**  
   解压 TuffMC 发行包，确保同目录或发现链中存在由官方 Minecraft Java Edition **26.1** `server.jar` 导出的 `assets/` 目录（见 [第 4 节](#4-资产发现链与发行包结构)）。
2. **初始化配置文件（推荐）**
   ```bash
   ./tuff_server --init-settings
   ```
   该命令会在服务端目录生成（或补齐）以下三个文件后立即退出（退出码 `0`），不检查 EULA 也不打开世界：
   - `eula.txt`：默认 `eula=false`
   - `server.properties`：按 26.1 原版默认值生成
   - `tuff.toml`：TuffMC 引擎与运维参数模板（`config_version = 1`）
3. **阅读并同意 Minecraft EULA**  
   编辑 `eula.txt`，将 `eula=false` 改为 `eula=true`（阅读条款：<https://aka.ms/MinecraftEULA>）。
   > 若未执行 `--init-settings` 而直接零参数启动 `./tuff_server`，当目录中缺少 `eula.txt` 或 `eula=false` 时，服务端会自动补齐上述三个模板文件，打印中英文两行 EULA 指引并以退出码 `1` 退出：
   > ```text
   > [Server thread/INFO]: 你需要同意 EULA 才能运行服务端。请编辑 eula.txt 将 eula=false 改为 eula=true（https://aka.ms/MinecraftEULA）。
   > [Server thread/INFO]: You need to agree to the EULA in order to run the server. Go to eula.txt for more info.
   > ```
   > 在容器或 CI 等无交互场景，可使用 `--accept-eula` 或环境变量 `TUFF_EULA=TRUE`（不区分大小写）自动写入 `eula=true`（附带接受方式与时间戳注释）并继续启动。
4. **启动服务端**
   ```bash
   ./tuff_server
   # 或显式指定服务端根目录：
   ./tuff_server --server-dir /srv/mc_26_1 --nogui
   ```
   正常启动后将输出对齐原版格式的阶段日志（默认监听 `0.0.0.0:25565`，生存模式，命令方块关闭）：
   ```text
   [15:30:01] [ServerMain/INFO]: Starting TuffMC (Minecraft 26.1, protocol 775, DataVersion 4786)
   [15:30:01] [ServerMain/INFO]: Config: server.properties, tuff.toml
   [15:30:01] [ServerMain/INFO]: Assets: /opt/tuff/assets (source=exe-dir, 26.1/4786)
   [15:30:01] [Server thread/INFO]: Starting minecraft server version 26.1
   [15:30:01] [Server thread/INFO]: Loading properties
   [15:30:01] [Server thread/INFO]: Default game type: SURVIVAL
   [15:30:01] [Server thread/INFO]: Starting Minecraft server on *:25565
   [15:30:01] [Server thread/INFO]: Preparing level "world"
   [15:30:01] [Server thread/INFO]: World compat: A (read-write) | DV 4786 | layout 26.1 | lock OK
   [15:30:02] [Server thread/INFO]: Done (0.420s)! For help, type "help"
   ```

### 1.2 Dedicated 方言命令行参数速查（`--help`）

| 分组 | 参数 | 说明 |
|---|---|---|
| **常用启动** | `--server-dir <dir>` | 指定服务端根目录（默认 `.`；兼容别名 `--universe`） |
| | `--level-name <name>` | 覆盖 `server.properties` 中的 `level-name`（不写回文件） |
| | `--port <n>` | 覆盖 `server-port`（不写回 `server.properties`） |
| | `--nogui` / `-nogui` | 兼容原版参数（TuffMC 始终无 GUI） |
| **配置与安全** | `--init-settings` / `--initSettings` | 生成/补齐 `eula.txt`、`server.properties`、`tuff.toml` 后退出 |
| | `--accept-eula` | 写入并同意 Minecraft EULA（等价 `TUFF_EULA=TRUE`） |
| | `--config <file>` | 指定 `tuff.toml` 路径（默认 `<server-dir>/tuff.toml`） |
| | `--assets <dir>` | 指定 26.1 资产目录（等价 `TUFF_ASSETS_DIR`） |
| | `--safeMode` | 仅加载 `vanilla` 数据包，用于排查损坏的数据包 |
| | `--read-only` | 以只读模式打开世界，不向磁盘写回区块、玩家或 SavedData |
| **世界维护** | `--check-world <dir>` | 无损预检世界兼容性：输出 A/B/C/D 档位与原因（可配 `--full` 全量扫描、`--json` 机读输出） |
| | `--forceUpgrade` | 升级旧版存档（C 档）：先完整备份到 `../backups`，再原子迁移到 26.1 布局并升级区块 |
| | `--eraseCache` | **`TODO`（未实现）**：传入时显式报错退出，不会静默忽略 |
| | `--recreateRegionFiles` | **`TODO`（未实现）**：传入时显式报错退出，不会静默忽略 |
| **信息** | `--help` / `-h` | 显示帮助并退出 |
| | `--version` | 显示版本、协议号、DataVersion 与构建信息 |

> **参数语义差异提示**：在原版 `server.jar` 中 `--world <name>` 表示 `level-name`；在 TuffMC 中 `--world <dir>` **保留给 Dev/CI 方言作只读 Anvil 导入**。在 Dedicated 模式下切换世界目录名，请始终使用 `--level-name <name>` 或修改 `server.properties`。

---

## 2. 直接打开原版 26.1 世界与双向迁移指南

### 2.1 `session.lock` 互斥锁与多进程保护

- 读写打开世界时，服务端会立即获取 `<world_dir>/session.lock` 排他锁（写入 UTF-8 `"☃"`）：
  - **Linux**：使用 POSIX `fcntl(F_SETLK)` 记录锁，与 Java `FileChannel.tryLock()` 在内核层互斥。
  - **Windows**：目标设计使用 `LockFileEx(LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY)`（与 Java 的 Windows 跨进程互斥尚待真实 `server.jar` 差分确认）。
- **严禁两个服务端进程同时以读写模式打开同一世界目录**。若原版 `server.jar` 或另一个 `tuff_server` 正在运行，启动将被拒绝（退出码 `30`）。
- `--check-world` 与 `--read-only` 不获取排他写锁，但会探测锁状态；若发现锁被其他进程持有，会发出警告提示"世界正被其他进程使用"，只读浏览仍可继续。

### 2.2 开服前无损预检（`--check-world`）

在将 `tuff_server` 放入现有原版服务端目录前，建议先运行只读预检（不创建任何文件、不修改任何字节、不加写锁）：

```bash
# 默认每个维度抽样扫描最多 64 个区块
./tuff_server --check-world /path/to/mc_server/world

# 全量扫描所有 region 区块，并以 JSON 输出供脚本判定
./tuff_server --check-world /path/to/mc_server/world --full --json
```

预检依据 `WorldLayout` 与 `WorldCompatReport` 给出 **A / B / C / D 四档结论**，并映射固定退出码：

| 档位 | 退出码 | 触发条件 | 启动行为 |
|---|---|---|---|
| **A · 读写直开** | `0` | `level.dat` `DataVersion == 4786`，`version ∈ {19132, 19133}`，目录为 26.1 `Modern26_1` 布局，抽样区块 DV 全为 `4786`，无锁冲突，数据包与 feature 均已建模 | 正常读写启动 |
| **B · 只读安全打开** | `10` | 存在未知数据包、未建模的自定义维度、未知 `enabled_features`，或用户显式传入 `--read-only`（或 `tuff.toml` 设置 `unknown_datapack_policy = "read-only"`） | 允许进服浏览，**区块、SavedData 与玩家数据全部不写回**；日志与 MOTD 后缀标 `[READ-ONLY]` |
| **C · 需 `--forceUpgrade`** | `20` | `DataVersion < 4786`（在 C++ `DataFixer` 支持下限内），或为 26.1 之前的旧目录布局（`LegacyPre4772`，如 `playerdata/`、`DIM-1/`、根目录 `region/`），或区块 DV 混杂 | **默认拒绝启动且绝不改写磁盘**；必须显式加 `--forceUpgrade` 才执行备份与迁移 |
| **D · 拒绝启动** | `30` | `DataVersion > 4786`（未来版本）；`version` 非法；`Mixed` 危险混合布局；读写意图下 `session.lock` 冲突；DV 低于 `DataFixer` 下限；缺必需资产；磁盘剩余空间不足以备份 | 拒绝打开，打印具体原因、证据路径与修复指引 |

> **为什么拒绝自动打开 `Mixed` 混合布局？**  
> 若 `level.dat` 已经是 `DataVersion >= 4772`（26.1），但目录下仍残留非空的 `playerdata/`、`DIM-1/region`、`DIM1/region` 或 `<world>/region/`，说明曾经发生过"只升级 `level.dat` 未搬迁目录"的半升级异常。若直接启动，原版 26.1 会跳过 `FileFixer` 并看到空的 `dimensions/`。TuffMC 将此类目录归为 **D 档拒绝**，需人工核对或从备份恢复。

### 2.3 使用 `--forceUpgrade` 安全迁移旧版存档（C 档）

对于 1.21 等旧版存档（`LegacyPre4772` 或低版本区块），执行：

```bash
./tuff_server --server-dir /path/to/mc_server --forceUpgrade
```

`WorldUpgrader` 按严格的四步原子顺序执行（保证中途失败或断电也不会留下半升级的 `Mixed` 目录）：

1. **强制前置备份**：先将整个世界打包/快照到 `<backups>/<level>_<yyyyMMdd-HHmmss>`（默认 `../backups`，对齐原版 `makeWorldBackup`），校验完整后再继续；若磁盘空间不足直接中止。
2. **写时复制原子目录迁移**：在临时目录构造 26.1 目录树后通过 `rename` 原子切换，对齐原版 `FileFixerUpper` 语义：
   - `playerdata/` → `players/data/`
   - `stats/` → `players/stats/`
   - `advancements/` → `players/advancements/`
   - `<world>/{region,entities,poi}/` → `dimensions/minecraft/overworld/{region,entities,poi}/`
   - `DIM-1/` → `dimensions/minecraft/the_nether/`
   - `DIM1/` → `dimensions/minecraft/the_end/`
   - `level.dat` 中的旧版天气/世界边界等字段拆解写入对应 `data/minecraft/*.dat` / 维度 `data/minecraft/*.dat`
3. **全量区块升级**：通过 C++ `DataFixer` 将所有非 4786 区块迁移至 DataVersion `4786`，并在控制台打印进度。
4. **最后落盘新版本号**：全部目录与区块升级完成后，**最后**才将 `level.dat` 更新为 `DataVersion = 4786` 与 `version = 19133`。

### 2.4 双向迁移操作步骤

#### 原版 26.1 → TuffMC（V → T）

1. **停止原版 `server.jar`**，确认进程已完全退出并释放 `session.lock`。
2. **备份**原版服务端目录（建议保留完整副本）。
3. **运行预检**：`./tuff_server --check-world /srv/mc/world`。
4. **复制或直开**：将 `tuff_server` 与 `assets/`（或配置 `TUFF_ASSETS_DIR`）放入原版目录运行 `./tuff_server`（或通过 `--server-dir /srv/mc` 指向原版目录）。原有的 `server.properties`、`ops.json`、`whitelist.json`、`banned-*.json`、世界区块与 `players/{data,stats,advancements}` 会直接沿用。
   - 若预检为 **C 档**，加上 `--forceUpgrade` 完成备份与迁移。
   - 若预检为 **B 档**，请确认未支持的数据包/自定义维度是否可接受只读浏览。

#### TuffMC → 原版 26.1（T → V）

1. 在 TuffMC 控制台输入 `stop` 或发送 `SIGTERM` **优雅关服**，等待全部玩家、区块、`level.dat` 与 SavedData 落盘完成并释放 `session.lock`。
2. 在同一目录直接启动原版 `java -jar server.jar --nogui`。
3. TuffMC 在设计上已补齐以下原版 26.1 必需字段与算法（基于源码对照与 C++ 回归测试）：
   - `level.dat` 写入 `version = 19133` 与 `DataVersion = 4786`，保留未知扩展字段并写 `level.dat_old`。
   - `data/minecraft/world_gen_settings.dat` 写入完整的 `biome_source`（主世界 `multi_noise/overworld`、下界 `nether`、末地 `the_end`）、`settings` 与 `generate_structures`（而非旧字段名 `generate_features`）。
   - `level-seed` 留空创建新世界时生成随机 64 位种子；非数字字符串按 Java `String.hashCode()`（UTF-16 码元循环乘 31 并符号扩展为 int64）计算种子，避免非 ASCII 种子与原版分歧。
   - 玩家数据、统计、进度均写入 26.1 `players/{data,stats,advancements}`，全局与维度 SavedData 写入 `data/minecraft/*.dat` 与 `dimensions/<ns>/<path>/data/minecraft/*.dat`。
   - **注意**：由于尚未运行真实 `server.jar` 双向差分套件，生产世界回切原版前**请务必先做好备份**并自行验证关键业务方块与玩家数据。

---

## 3. 配置体系与环境变量详解

### 3.1 五层配置优先级与来源追踪

生效配置按以下优先级从高到低覆盖：

```text
CLI 命令行参数  >  TUFF_* 环境变量  >  tuff.toml（引擎与运维）  >  server.properties（原版 26.1）  >  26.1 内置默认值
```

- 每个生效配置项都记录 `ConfigSource`（`Cli`、`Env`、`TuffToml`、`ServerProperties`、`BuiltinDefault`）与具体 `origin`（例如 `tuff.toml:14`、`env TUFF_SERVER_PORT`）。
- 运行时可在控制台执行 `/tuff config [key]` 查看任一配置项当前生效值与来源。
- **不回写原则**：通过 CLI 或 `TUFF_*` 环境变量临时覆盖的值（如 `--port 25570`、`TUFF_SERVER_PORT=25570`）**不会**写回 `server.properties` 或 `tuff.toml`。

### 3.2 键空间分工原则（零双真值）

为了消除"同一配置改了 `server.properties` 还是 `tuff.toml` 才算数"的歧义，两个文件严格分工：

- **`server.properties`**：专门存放 **Minecraft 26.1 原版服务端配置**（`server-port`、`server-ip`、`level-name`、`level-seed`、`gamemode`、`difficulty`、`online-mode`、`view-distance`、`simulation-distance`、`max-players`、`motd`、`white-list`、`enforce-whitelist`、`pvp`、`allow-flight`、`spawn-protection`、`enable-command-block`、`network-compression-threshold`、`function-permission-level`、`op-permission-level`、`enforce-secure-profile`、`region-file-compression`、`max-tick-time` 等）。
  - 编码读取：先按 UTF-8 解析，失败后按 Java `Properties` 规范回退 ISO-8859-1。
  - 默认写回策略为 `preserve`：保留用户注释、键排列顺序与未知键；如在 `tuff.toml` 设置 `properties_write_mode = "vanilla"`，则按原版 `Properties.store` 格式排序重写。
  - **已识别但尚未实现（`TODO`）的原版属性**（如 `enable-rcon`、`enable-query`、`enable-jmx-monitoring`、`enable-status=false`、`enforce-secure-profile=true` 等）：TuffMC 会无损读取、保留并写回，但启动时会在控制台输出明确警告：
    `WARN: property 'enable-rcon=true' is recognized but not implemented yet (TODO)`
    绝不静默假装已开启。
- **`tuff.toml`**：专门存放 **TuffMC 引擎调优与运维参数**（线程数、内存分配器、自动保存、备份、兼容门禁策略、日志滚动、控制台、看门狗与关服超时）。
  - **强校验规则**：如果把任何原版 `server.properties` 键（如 `server-port`、`online-mode`）写进 `tuff.toml`，**服务端会报错拒绝启动**；未知的 `[section]` 直接报错；合法 section 内的未知键会输出 `WARN` 并给出拼写建议。

### 3.3 完整 `tuff.toml` 参考（含中文注释）

```toml
# tuff.toml —— TuffMC 引擎与运维配置（原版 26.1 配置请写在 server.properties）
# 优先级：CLI > TUFF_* 环境变量 > 本文件 > server.properties > 26.1 默认值
config_version = 1

[paths]
# 资产根目录；留空则按 7 级发现链自动查找
assets = ""
# 升级或手动备份的输出目录（对齐原版 universe/../backups）
backups = "../backups"

[threads]
# 0 = 自动（硬件线程数 - 2，最少 1）
worldgen = 0            # WorldGenScheduler 并行生成 worker 线程数
light = 1               # 每维度 LightService 后台线程数
chunk_io = 1            # 每维度区块异步写回 I/O 线程数
network = 0             # 0 自动选择，1 到 64 固定网络 I/O 线程数

[memory]
# 分配器选项说明：编译期经 include/tuff/core/allocator.hpp 选定后端（默认 jemalloc）；
# 可选标识：jemalloc | mimalloc | system（若与当前二进制编译期后端不一致请重新以对应 CMake 选项构建）
allocator = "jemalloc"

[storage]
# inherit = 跟随 server.properties 的 region-file-compression；可选 deflate | lz4 | none
region_compression = "inherit"
# 开启后，增量保存会保留 block_states 容器和仍在使用的调色板条目上的扩展标签。
# 按方块状态匹配旧条目会增加保存开销。已经移除的方块状态不会保留。
preserve_block_state_nbt = false
# 自动保存周期（单位 tick，6000 = 5 分钟，对齐原版）
autosave_interval_ticks = 6000
# 落盘刷写策略：always | on-shutdown | never
fsync = "on-shutdown"

[backup]
# 执行 --forceUpgrade 前是否强制写完整备份（推荐始终保持 true）
before_force_upgrade = true
# 保留最近 N 份备份
keep = 5

[simulation]
# 普通生物死亡时是否跳过 20 游戏刻的死亡动画
immediate_mob_removal = false

[compat]
# preserve = 保留 server.properties 注释、顺序与未知键；vanilla = 按原版 Properties.store 排序重写
properties_write_mode = "preserve"
# 遇到未知数据包/未建模维度时的默认策略：read-only（B 档只读） | refuse（D 档拒绝）
unknown_datapack_policy = "read-only"
# 等价于 --safeMode：仅加载 vanilla 数据包
safe_mode = false

[logging]
level = "info"          # trace | debug | info | warn | error
dir = "logs"            # 日志目录，生成 logs/latest.log
rotate = "daily"        # 按天滚动归档（对齐原版 logs/YYYY-MM-DD-N.log.gz）
compress = true         # 滚动归档是否 gzip 压缩
max_files = 30          # 最多保留历史归档数
async = true            # 异步写日志

[console]
color = "auto"          # auto | always | never（非 TTY 环境自动关闭 ANSI 颜色）
line_editing = "auto"   # auto | on | off（Docker/管道自动降级为逐行读取）
history_file = ".tuff_console_history"

[watchdog]
# 0 = 跟随 server.properties 的 max-tick-time；-1 = 关闭
max_tick_time_ms = 0

[shutdown]
# 优雅关服每个等待阶段的超时上限（秒）
timeout_s = 60
```

网络线程数在启动时确定。新配置默认取逻辑处理器数除以 4 后向下取整，限制在 1 到 8 个线程。已有 `network = 1` 的配置会继续使用一个 I/O 线程，改为 `0` 后重启即可启用自动选择。也可通过环境变量 `TUFF_THREADS_NETWORK` 覆盖。启动日志的 `io_threads` 显示实际值。每条连接的收发协程固定在同一线程，多线程主要分担不同连接的压缩、加密和编解码工作。小包居多的服务器可尝试 1 到 2 个线程，减少唤醒开销。

也可通过 `TUFF_STORAGE_PRESERVE_BLOCK_STATE_NBT=true` 启用上述扩展标签保留功能。该选项只影响从磁盘载入后重新打包的区段，无法恢复之前已丢失的数据。

启用 `simulation.immediate_mob_removal` 后，服务端在所有维度中照常处理死亡事件、战利品和经验，随后立即执行普通生物的移除逻辑。死亡时触发的状态效果和消失粒子也会提前，命令可观察到的实体存续时间会改变。玩家、末影龙和嘎枝保留各自的死亡流程。默认关闭，修改后重启服务端生效。此选项不写入存档。直接使用 C++ 模拟时可为每个世界设置 `world.immediateMobRemoval`。

### 3.4 `TUFF_*` 环境变量映射表

环境变量的优先级仅次于 CLI 命令行参数，高于 `tuff.toml` 与 `server.properties`：

| 类别 | 命名规则 | 示例 | 说明 |
|---|---|---|---|
| **专用控制** | `TUFF_EULA` | `TUFF_EULA=TRUE` | 自动同意 EULA 并写入 `eula.txt`（不区分大小写） |
| | `TUFF_ASSETS_DIR` | `TUFF_ASSETS_DIR=/opt/tuff/assets` | 指定 26.1 资产目录（发现链第 2 级） |
| **原版键覆盖** | `TUFF_` + 键名大写（`-` 改 `_`） | `TUFF_SERVER_PORT=25570` | 覆盖 `server-port`（不写回 `server.properties`） |
| | | `TUFF_SERVER_IP=0.0.0.0` | 覆盖 `server-ip` |
| | | `TUFF_LEVEL_NAME=survival_s2` | 覆盖 `level-name` |
| | | `TUFF_ONLINE_MODE=false` | 覆盖 `online-mode` |
| | | `TUFF_GAMEMODE=survival` | 覆盖 `gamemode` |
| | | `TUFF_DIFFICULTY=hard` | 覆盖 `difficulty` |
| | | `TUFF_MAX_PLAYERS=50` | 覆盖 `max-players` |
| | | `TUFF_VIEW_DISTANCE=12` | 覆盖 `view-distance` |
| | | `TUFF_SIMULATION_DISTANCE=10` | 覆盖 `simulation-distance` |
| | | `TUFF_MOTD="My TuffMC Server"` | 覆盖 `motd` |
| **引擎键覆盖** | `TUFF_<SECTION>_<KEY>` | `TUFF_THREADS_WORLDGEN=8` | 覆盖 `tuff.toml` `[threads] worldgen` |
| | | `TUFF_THREADS_LIGHT=1` | 覆盖 `tuff.toml` `[threads] light` |
| | | `TUFF_LOGGING_LEVEL=debug` | 覆盖 `tuff.toml` `[logging] level` |
| | | `TUFF_SIMULATION_IMMEDIATE_MOB_REMOVAL=true` | 覆盖 `[simulation] immediate_mob_removal` |
| | | `TUFF_COMPAT_SAFE_MODE=true` | 覆盖 `tuff.toml` `[compat] safe_mode` |
| | | `TUFF_SHUTDOWN_TIMEOUT_S=90` | 覆盖 `tuff.toml` `[shutdown] timeout_s` |

---

## 4. 资产发现链与发行包结构

TuffMC 编译与运行时**不内嵌** Mojang 游戏资产。若将 `tuff_server` 放在独立的原版服务端目录启动，`AssetLocator` 会按以下 **7 级优先级**依次查找，命中第一个有效资产目录即停止：

1. CLI 参数 `--assets <dir>`
2. 环境变量 `TUFF_ASSETS_DIR`
3. `tuff.toml` 中的 `[paths] assets`
4. `<exe_dir>/assets`（可执行文件同级目录，适合解压即用发行包）
5. `<exe_dir>/../share/tuffmc/assets`（标准 Linux/Unix 安装布局，配合 `cmake --install`）
6. `<cwd>/assets`（当前工作目录下的 `assets/`）
7. 编译期默认值 `TUFF_ASSETS_DIR_DEFAULT`（兜底路径，日志标注 `source=compiled-in`）

### 必需资产校验与失败行为

- 有效资产目录需包含核心子目录（`protocol775`、`worldgen26_1`、`loot26_1` 等，以及 `.tuff-assets-manifest.json`（若存在）中声明的必需类别：`blocks`、`registries`、`loot_tables`、`recipes`、`tags`、`worldgen`、`lang/en_us.json`）。
- **不再静默降级**：任何必需资产缺失属于 D 档阻断，服务端会列出所有已搜索路径及失败原因后立即退出（退出码 `30`），不会以空战利品表或空配方表静默开服。

### 从官方 26.1 `server.jar` 提取资产

```bash
python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar
```

推荐的发行包 / 服务端运行布局：

```text
/opt/tuffmc/                      # 或直接合并到原版服务端根目录
├── bin/
│   └── tuff_server
├── share/tuffmc/assets/          # 或直接放在 bin/assets/ 或通过 TUFF_ASSETS_DIR 指定
│   ├── protocol775/
│   ├── worldgen26_1/
│   ├── loot26_1/
│   └── ...
└── srv/                          # 服务端工作目录 (--server-dir)
    ├── server.properties
    ├── tuff.toml
    ├── eula.txt
    ├── ops.json / whitelist.json / banned-players.json / banned-ips.json / usercache.json
    ├── logs/latest.log
    └── world/                    # 26.1 世界目录（dimensions/minecraft/* + players/* + data/minecraft/*）
```

---

## 5. 生产部署示例（Docker 与 systemd）

在容器或守护进程环境中没有交互式 TTY 时，TuffMC 会自动关闭行编辑与 ANSI 颜色，通过 `TUFF_EULA=TRUE` 完成无交互 EULA 确认，并在收到 `SIGTERM` 时触发优雅关服流程。

### 5.1 Docker Compose 示例

```yaml
services:
  tuffmc:
    image: ubuntu:24.04
    container_name: tuffmc-26-1
    working_dir: /srv/mc
    volumes:
      - /opt/tuffmc/tuff_server:/usr/local/bin/tuff_server:ro
      - /opt/tuffmc/assets:/opt/tuffmc/assets:ro
      - ./mc_data:/srv/mc
    ports:
      - "25565:25565/tcp"
    environment:
      TUFF_EULA: "TRUE"
      TUFF_ASSETS_DIR: "/opt/tuffmc/assets"
      TUFF_SERVER_PORT: "25565"
      TUFF_ONLINE_MODE: "true"
      TUFF_THREADS_WORLDGEN: "0"
    command: ["/usr/local/bin/tuff_server", "--server-dir", "/srv/mc", "--nogui"]
    stop_signal: SIGTERM
    stop_grace_period: 90s
    stdin_open: true
    tty: false
    restart: unless-stopped
```

> 提示：如需通过 `docker attach` 或 `docker exec` 交互，可设 `tty: true`；即便保持 `tty: false`，只要保留标准输入通道即可通过管道发送 `stop` 等控制台命令，且输入流到达 EOF 时服务端**不会**误关服。

### 5.2 systemd 服务示例

创建 `/etc/systemd/system/tuffmc.service`：

```ini
[Unit]
Description=TuffMC Dedicated Server (Minecraft 26.1)
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=minecraft
Group=minecraft
WorkingDirectory=/srv/mc
Environment=TUFF_EULA=TRUE
Environment=TUFF_ASSETS_DIR=/opt/tuffmc/assets
ExecStart=/opt/tuffmc/bin/tuff_server --server-dir /srv/mc --nogui
KillSignal=SIGTERM
TimeoutStopSec=90
Restart=on-failure
RestartSec=10

[Install]
WantedBy=multi-user.target
```

启用与管理命令：

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now tuffmc
sudo journalctl -u tuffmc -f
```

---

## 6. 控制台交互、内建命令与优雅关服

### 6.1 TTY 行编辑与非 TTY 自动降级

- **交互式 TTY 模式**：启用轻量行编辑器（POSIX `termios` / Windows 控制台输入），支持命令历史记录（默认持久化至 `.tuff_console_history`）与基于 Brigadier 命令树的 **Tab 自动补全**。后台日志输出时，控制台会先擦除当前提示行、打印日志，再无损重绘你已输入的半行命令，避免日志刷屏打断输入。
- **非 TTY 模式**（管道、无 `-t` 的 Docker、systemd）：自动切换为逐行读取，禁止 ANSI 转义颜色码。stdin 遇到 EOF 时仅停止读取控制台，保持服务端继续运行。
- **命令语义与输出**：
  - 控制台命令统一在主线程排队消费，不与 `World::tick()` 交错竞态。
  - 命令反馈优先使用资产中 `lang/en_us.json` 渲染完整英文文本，而非打印原始翻译键。
  - 管理员命令广播遵循 `log_admin_commands` 规则：仅发给在线 OP（权限等级 ≥ 2）并记入服务端日志，不会向普通玩家刷屏。

### 6.2 运维内建命令

| 命令 | 所需权限 | 说明 |
|---|---|---|
| `help [command]` | 0 | 列出可用命令与用法（对齐原版 Brigadier 语义） |
| `/tuff status` | 4（控制台默认拥有） | 显示 1m/5m/15m 的 TPS 与 MSPT、各维度已加载/可刻区块数、加载票统计、worldgen 与 light 后台队列深度、实体数、内存占用及当前兼容档位 |
| `/tuff config [key]` | 4 | 列出所有生效配置（或指定键）及其 `ConfigSource` 与 `origin`（例如 `server-port = 25570 (env TUFF_SERVER_PORT)`） |
| `/tuff compat` | 4 | 重新输出当前世界的 `WorldCompatReport` 摘要与各维度检查结论 |
| `stop` | 4 | 触发有序优雅关服 |

### 6.3 优雅关服状态机

发送 `stop` 命令、按 `Ctrl+C`（`SIGINT`）或发送 `SIGTERM` 时，主线程按以下状态机有序落盘并退出：

```mermaid
stateDiagram-v2
  [*] --> Running
  Running --> Stopping: "stop / SIGINT / SIGTERM"
  Stopping --> RejectConnections: "日志 Stopping server；关闭监听 socket，拒绝新握手"
  RejectConnections --> SavePlayers: "Saving players"
  SavePlayers --> DisconnectPlayers: "保存 players/data|stats|advancements"
  DisconnectPlayers --> SaveWorlds: "向在线玩家发送 multiplayer.disconnect.server_shutdown 并 flush"
  SaveWorlds --> DrainTickets: "Saving worlds"
  DrainTickets --> FlushChunks: "deactivateTicketsOnClosing 并推进到 chunkMap 无剩余任务"
  FlushChunks --> SaveSavedData: "saveAllChunks(flush)：区块/实体/POI/光照等待 I/O 完成"
  SaveSavedData --> ReleaseLock: "保存 level.dat(+_old)、data/minecraft/*.dat 与维度 SavedData"
  ReleaseLock --> Exited: "释放 session.lock；退出码 0"
  Exited --> [*]

  Stopping --> ForceAbort: "二次 Ctrl+C / 阶段超时"
  SavePlayers --> ForceAbort: "超过 [shutdown] timeout_s (默认 60s)"
  FlushChunks --> ForceAbort: "超时"
  ForceAbort --> ReleaseLock: "记录 ERROR 未保存项；正在执行的原子写(tmp+rename)保持完整"
```

- **B 档只读模式**：跳过所有玩家、区块与元数据写盘阶段，仅发送断连包并释放资源与锁。
- **二次 Ctrl+C 安全保护**：第二次 `Ctrl+C` 只跳过**尚未开始**的收尾阶段；已经发起的原子写（临时文件写完后 `rename`）不会被拦腰截断，确保磁盘不会产生半截损坏文件。

---

## 7. 常见启动错误、排查速查表与退出码

### 7.1 进程退出码一览

| 退出码 | 含义 |
|---|---|
| `0` | 正常关服退出；或 `--init-settings` 成功；或 `--check-world` 判定为 **A 档** |
| `1` | 通用启动/运行错误（端口被占用、EULA 未同意、数据包加载失败、`tuff.toml` 配置校验失败等） |
| `2` | CLI 参数语法错误，或 Dedicated 参数与 Dev/CI 参数混用 |
| `10` | `--check-world` 判定为 **B 档（只读安全打开）** |
| `20` | `--check-world` 判定为 **C 档（需 `--forceUpgrade`）**；或正常启动遇到旧档未带 `--forceUpgrade` 被拦截 |
| `30` | `--check-world` 判定为 **D 档（拒绝启动）**；或启动因缺必需资产、`session.lock` 冲突、未来版本存档、`Mixed` 布局被拒绝 |

### 7.2 常见启动错误排查表（9 类典型场景）

| # | 错误场景 | 退出码 | 典型报错文案（中文 / English） | 排查与解决 |
|---|---|---|---|---|
| 1 | **端口被占用** | `1` | `**** FAILED TO BIND TO PORT!` / `端口 25565 已被占用（Address already in use）` | 关闭占用端口的进程，或在 `server.properties` 修改 `server-port` / 启动时加 `--port <n>` |
| 2 | **EULA 未同意** | `1` | `你需要同意 EULA 才能运行服务端。请编辑 eula.txt 将 eula=false 改为 eula=true` | 编辑 `eula.txt` 改为 `eula=true`；容器/CI 传 `--accept-eula` 或 `TUFF_EULA=TRUE` |
| 3 | **缺少必需资产** | `30` | `缺少必需资产 'loot_tables'（已搜索：--assets(未设置), TUFF_ASSETS_DIR(未设置), ...）` | 用 `scripts/extract_assets.py` 从官方 26.1 `server.jar` 提取资产，并通过 `--assets` 或 `TUFF_ASSETS_DIR` 指定 |
| 4 | **`session.lock` 锁冲突** | `30` | `世界 './world' 正被另一个进程使用（session.lock 已锁定）` | 先停止原版 `server.jar` 或另一个 `tuff_server`；若在网络文件系统运行，确认其支持 POSIX/Windows 文件锁；仅浏览可改用 `--read-only` |
| 5 | **旧存档未确认升级** | `20` | `世界 DataVersion=3953 低于 26.1（4786），且仍为旧目录布局。升级不可逆：请先备份，然后使用 --forceUpgrade` | 确认已备份后执行 `./tuff_server --forceUpgrade`；若只想查看不修改请使用 `--read-only` |
| 6 | **未来版本存档** | `30` | `世界 DataVersion=4900 高于本服务端支持的 4786，拒绝打开以免损坏存档` | 不可降级打开更高版本 Minecraft 存档，请使用对应新版本服务端 |
| 7 | **混合布局（半升级）** | `30` | `检测到半升级的世界（DataVersion>=4772 但仍存在 playerdata/ 或 DIM-1/region）` | 运行 `--check-world` 查看具体残留路径，并从历史备份恢复后重新规范迁移 |
| 8 | **数据包加载失败** | `1` | `Failed to load datapacks, can't proceed with server load.` / `数据包加载失败：<pack>: <原因>` | 修复世界 `datapacks/` 内的报错数据包，或使用 `--safeMode` 仅加载原版 `vanilla` 数据包启动 |
| 9 | **识别但未实现属性** | `0`（WARN） | `WARN: property 'enable-rcon=true' is recognized but not implemented yet (TODO)` | 警告不影响启动；该功能尚未在当前版本实现，如需生产依赖请留意后续版本支持状态 |
| 10 | **方言混用 / `tuff.toml` 越界** | `2` / `1` | `cannot be combined with dev option '--ticks'` / `vanilla key '...' is not allowed in tuff.toml` | Dedicated 参数勿与 `--ticks`/`--world` 等 Dev 参数混用；原版键请移回 `server.properties` |
