# TUFF Carpet

面向 Minecraft Java 26.1 的可选 C++ Mod。支持[交互规则菜单、日志与 HUD、假人、计数、建造和村民追踪](../../docs/carpet.md)。玩家可用原版客户端进入。服务端无需 Java 或 Fabric，不加载 Fabric 的 JAR，也不包含 Scarpet。

## 编译与启动

在 Linux 或 WSL2 中按 [Mod 开发指南](../../docs/mod-development.md) 准备 GCC、Ninja、Python 3.11+、LLVM/Clang 18 和 TUFF 构建依赖。在仓库根目录执行以下命令。自定义 LLVM 安装可在第一行追加 `-DLLVM18_LIB_ROOT=/path/to/usr/lib`。

```bash
bash mods/carpet/configure.sh build-carpet
cmake --build build-carpet --target tuff_server -j5
./build-carpet/tuff_server --list-mods
```

确认输出包含 `tuff.carpet  0.1.0  tuff_core  injections=6  sites=6`。按[服务端指南](../../docs/guide.md#可选的服务端)准备 26.1 资源和 EULA，再用 `./build-carpet/tuff_server --nogui` 启动。测试需要本地游戏资源。另设构建目录、不传 Mod 配置即可编译普通版。

## 单独测试 Carpet

在上面的构建目录中，按需执行 [Carpet 测试](tests/)。普通构建不会编译这些测试，TUFF 的 CTest 也不会收集它们。无需开启 `TUFF_BUILD_TESTS` 或 `BUILD_TESTING`。

```bash
cmake --build build-carpet --target carpet_check -j5
```

完整服务端构建运行 11 组 C++ 测试和 3 组临时服测试，覆盖规则、假人、设置、生存行为、持久化、日志、村民、扩展规则、旋转、菜单及控制台、网络和红石。只构建核心库时运行 10 组 C++ 测试。Linux 上可另外用已有的 EULA 文件验证假人背包跨重启恢复。

```bash
python3 -B mods/carpet/tests/test_menu_restart.py --server build-carpet/tuff_server --assets assets --eula /path/to/eula.txt
```

## 上手

以下命令在游戏聊天栏执行。控制台输入时省略开头的斜线。

```mcfunction
/carpet
/carpet language zh_cn
/log tps
/player Helper spawn at ~2 ~ ~ facing 0 0
/player Helper attack interval 12
/profile health 100
/player Helper stop
/player Helper kill
```

[假人命令手册](player.md)包含瞄准、移动、骑乘、采掘、定时动作、工作站和村民交易。假人参与世界刻和区块加载。可写世界按名字保存背包和末影箱，重启后需要重新生成。`/player Helper menu` 查看当前菜单。只能控制本 Mod 生成的假人，暂不支持真人替身或皮肤。

## 规则和权限

在游戏里输入 `/carpet` 打开交互菜单。首页列出与内置默认值不同的规则、TUFF Carpet 版本和已注册的分类。点击青色分类查看列表，悬停规则名查看说明，点击规则名查看详情。下划线表示当前值。点其他值会把命令填入聊天栏，按回车才会生效。在可写的受管世界里，点 `[Change permanently?]` 并确认命令可保存启动值。

`/carpet list` 列出全部规则。`/carpet list tnt` 按分类筛选，也可以输入规则名片段或英文说明中的单词。`/carpet list defaults` 查看已保存的启动值。控制台收到纯文本。菜单基于原版聊天组件，无需客户端 Mod，不包含 TIS Addition 等扩展。

`/carpet 规则名` 查询当前值，追加值可临时修改。下例把活塞推力上限临时调到 20，保存 16 为启动值，最后删除保存值并立即恢复内置默认值 12。

```mcfunction
/carpet pushLimit 20
/carpet setDefault pushLimit 16
/carpet list defaults
/carpet removeDefault pushLimit
```

规则在进程内跨维度共享。受管世界启动时读取世界目录下的 `carpet.conf`，每行写一条 `规则名 值`。单独一行 `locked` 禁止运行中修改。写回时保留未知行和注释。只读和无世界目录的实例不支持写回。日志订阅、性能报告和计数不会跨重启保存。

- `carpetCommandPermissionLevel` 默认为 `ops`，可设 `2` 或 `4`，修改此项需要等级 4。授予规则修改权限也允许调整下列命令权限。
- `commandPlayer`、`commandTick`、`commandSpawn`、`commandDraw`、`commandTrackAI` 默认为 `ops`（等级至少为 2）。`commandLog`、`commandProfile`、`commandInfo`、`commandDistance`、`commandPerimeterInfo` 默认为 `true`。可选 `true`、`false`、`ops` 和 `0` 到 `4`。规则变更后按新权限执行，在线客户端会收到更新后的命令树。
- `customMOTD` 用于新连接的状态查询，`_` 使用原配置。只读模式保留服务器原值。`allowListingFakePlayers` 默认为关闭，开启后状态查询的在线人数和名称样本包含假人。`pingPlayerListLimit` 控制样本数，默认 12，0 隐藏样本。
- `defaultLoggers` 对首次建立订阅的玩家生效，默认 `none`，可用逗号组合，如 `tps,mobcaps,counter red`。

## 漏斗计数

**开启后，朝向羊毛的漏斗会消耗库存。** 规则从关闭切到开启时唤醒休眠漏斗，电源锁仍然有效。用不同颜色的羊毛区分 16 路计数，多维度共享同色结果。

```mcfunction
/carpet hopperCounters true
/counter red reset
/counter red
/counter red realtime
/counter
/counter reset
/carpet hopperCounters false
```

按件数和物品 ID 汇总。默认按游戏时间折算每小时产量，`realtime` 使用实际经过时间。启用计数后所有玩家均可通过命令或点击 `[X]` 重置。开启 `carpets` 后，真人在羊毛上铺绿地毯查询该颜色，铺红地毯重置该颜色（需要等级 2）。

## 创造飞行穿墙

客户端安装对应版本的 Fabric Carpet，进入创造模式，执行 `/carpet creativeNoClip true` 并双击跳跃进入飞行。落地或关闭飞行后恢复碰撞。仅用原版客户端时，本地移动仍会受阻。无需开启 `antiCheatDisabled`。详见[穿墙与其他规则](../../docs/carpet.md#创造飞行穿墙)。

## 红石和建造

| 规则 | 默认值 | 生效范围 |
| --- | --- | --- |
| `pushLimit` | 12 | 活塞推力上限，1–1024 |
| `railPowerLimit` | 9 | 铁轨传能长度，1–1024 |
| `quasiConnectivity` | 1 | 活塞、发射器和投掷器向上检查的格数，0–383 |
| `movableAmethyst` | false | 活塞移动紫水晶母岩，精准采集镐可采集 |
| `tntDoNotUpdate` | false | 跳过 TNT 放置时的激活检查，保留后续邻居更新 |
| `tntPrimerMomentumRemoved` | false | 新点燃的 TNT 去除初始水平动量 |
| `hardcodeTNTangle` | -1 | 固定 TNT 初始角度，弧度范围为 [0, 2π)，优先于去动量。-1 取消固定 |
| `explosionNoBlockDamage` | false | 跳过爆炸方块射线，保留实体影响 |
| `xpNoCooldown` | false | 拾取经验球跳过冷却，合并球逐份修补和增加经验 |
| `forceloadLimit` | 256 | 单次强制加载操作的区块上限，1–20000000。大范围操作可能耗尽内存 |
| `fillUpdates` | true | 关闭时对 setblock、fill、clone 走 TUFF 的 strict 路径 |
| `interactionUpdates` | true | 关闭时抑制真人和假人普通放置、破坏的部分更新，特殊交互未全部接入 |
| `flippinCactus` | false | 真人主手仙人掌旋转支持的方块，包括铁轨、楼梯、台阶和未伸出的活塞 |
| `structureBlockLimit` | 48 | 结构方块 NBT 和交互包各轴上限，48–127。受协议有符号字节限制，原版客户端界面仍可能限 48 |
| `structureBlockIgnored` | minecraft:structure_void | 保存结构时额外忽略指定方块，例如 minecraft:air。结构空位仍按 TUFF 原逻辑处理 |

另见 [11 项生存规则和已知差异](gameplay.md)。

单独检查红石规则可执行 `python3 -B mods/carpet/tests/test_redstone.py build-carpet/tuff_server`。脚本启动五个临时世界，读取活塞伸出状态和 12 格动力铁轨的充能范围。它独立于 CTest。

## 诊断命令

| 示例 | 输出 |
| --- | --- |
| `/tick query` | 复用 TUFF 的 tick 命令和计时器 |
| `/log tps`、`/log mobcaps nether`、`/log clear` | 用 `/log` 点击订阅。每 20 个服务端刻更新 TAB 页脚，TPS 按目标速率和平均 MSPT 估算 |
| `/profile health 600` | 采集后续 600 个完整刻，输出平均 MSPT、P95、最大值、超过 50 ms 的刻数，以及跨维度求和的方块刻、流体刻、区块、实体、方块实体平均耗时 |
| `/profile entities 100`、`/profile report` | 追加每刻平均已加载数量前十的实体类型，或重看最近报告。没有按实体类型拆分 CPU 时间。窗口为 20–24000 刻，默认 100，同时仅允许一份采样 |
| `/spawn mobcaps`、`/spawn entities monster all` | 数量与上限、按类别列出实体。省略 all 时只统计参与上限计算的实体 |
| `/spawn tracking start`、`/spawn tracking`、`/spawn tracking stop` | 从各维度自然刷怪统计取差值，按类别累计，排除命令生成 |
| `/distance from 0 64 0 to 3 64 4` | 测量两点距离，也可分两次输入 from 和 to |
| `/info block ~ ~-1 ~ grep power` | 方块状态、光照、硬度和红石信号。grep 支持受限正则 |
| `/perimeterinfo ~ ~ ~` | 扫描 24–128 格内已加载列，估算水中和地面候选空间。缺失列会报告，未逐物种模拟刷新条件。大范围同步扫描可能卡顿 |

## 实现边界

参考 [Fabric Carpet v26.1](https://github.com/gnembon/fabric-carpet/tree/763c0b6273b0cb20018122b549305dfdabbef777/src/main/java/carpet)。[命令注册](install.hpp)和[五个行为注入](hooks.hpp)由 TUFF Mixin 工具生成，其他接入依赖选择此包时启用的 `TUFF_CARPET` 编译分支和 [CMake 源文件](build.cmake)。苹果与钻石保护示例也使用 tuff_core，可按[组合测试说明](../../docs/player-actions.md)一起构建。

[规则注册表](settings.cpp)包含 69 项，其中 5 项仅供客户端使用。详见[命令、规则和已知差异](../../docs/carpet.md)。没有实现 Scarpet，也不包含 TIS Addition。
