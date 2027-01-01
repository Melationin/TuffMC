# TUFF 动态插件预览

`tuff.plugin_loader` 是可选的编译期 Mod，包含服务器适配、加载器和 C++ SDK。服主构建一次带该 Mod 的服务端，之后可在线安装独立编译的 C++ 插件。当前验证平台为 Linux x86-64、glibc、GCC 13 和 WSL2。ABI 1.4 为预览版，保留 1.0–1.3 函数表前缀。详见 [1.4 存档修复与玩法扩展](../../docs/plugin-1.4.md)、 [1.3 五组玩法接口和验证范围](../../docs/plugin-1.3.md) 和 [M4 接口、实服复测和 Bukkit 缺口](../../docs/plugin-m4.md)。尚不支持 Windows DLL 或 Java 插件。在线安装、挖掘保护与在线换版见[操作手册](OPERATIONS.md)。

**只运行来源可信的插件。** 动态库与服务器在同一进程，构造函数也能执行本机代码。清单、能力表、句柄校验与 C++ 异常转换都不能隔离恶意代码、崩溃或死循环。

## 构建服务端

从仓库根目录运行。先准备 [TUFF 与 LLVM 18 构建依赖](../../docs/mod-development.md)。使用独立的 Ninja 构建目录。未选择本 Mod 的服务端不会扫描插件目录。

```bash
cmake -S . -B build-plugin -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=ON -DTUFF_BUILD_CLIENT=OFF -DTUFF_UNITY_BUILD=OFF \
  -DTUFF_MIXIN_TARGET=tuff_core -DTUFF_MIXIN_MODS=mods/plugin_loader \
  -DTUFF_MIXIN_SOURCES=src/commands/command.cpp
TUFF_MIXIN_JOBS=2 cmake --build build-plugin --target tuff_server -j8
build-plugin/tuff_server --list-mods --json
```

与 Carpet 和 Servux 共用时将上面两项换成以下列表，保留 `TUFF_MIXIN_TARGET=tuff_core`。

```bash
'-DTUFF_MIXIN_MODS=mods/carpet;mods/servux;mods/plugin_loader' \
'-DTUFF_MIXIN_SOURCES=src/commands/command.cpp;src/world/block/entity/containers.cpp;src/world/entity/item/primed_tnt.cpp;src/world/entity/item/experience_orb.cpp;src/world/entity/explosion.cpp;src/world/block/blocks/mechanism_and_misc_blocks.cpp'
```

## 独立编译插件

以下命令从仓库根目录运行。插件仅依赖安装后的 `TuffPlugin::SDK`，可将 [Hello](examples/hello) 或 [空模板](examples/empty) 复制到仓外。

```bash
mod="$PWD/mods/plugin_loader"
out=$(mktemp -d)
server="$PWD/build-plugin/tuff_server"
cmake -S "$mod/sdk" -B "$out/sdk-build" -G Ninja -DCMAKE_INSTALL_PREFIX="$out/sdk"
cmake --install "$out/sdk-build"
for p in hello empty protection apple_reward home; do
  cmake -S "$mod/examples/$p" -B "$out/$p-build" -G Ninja \
    -DCMAKE_PREFIX_PATH="$out/sdk" -DCMAKE_INSTALL_PREFIX="$out/$p"
  cmake --build "$out/$p-build" --target install
done
```

## 让在线玩家使用 Hello

1. 按 [TUFF 手册](../../README.md) 从独立服目录启动 `tuff_server --nogui`，等待玩家上线。`--list-mods` 只列编入的 Mod。
2. 将 `$out/hello` 整个目录复制到该服的 `plugins/.staging`，确认目标尚不存在后在同一文件系统重命名为 `plugins/demo.hello`。目录内应直接包含 `plugin.toml` 和 `hello.so`，不要用符号链接。不要覆盖已安装包。
3. 在**服务端本地控制台**逐条运行。每次更改都先返回 `PLUGIN QUEUED <编号>`，等待 `PLUGIN OK` 或 `PLUGIN ERROR`。用实际编号替换示例的 1。

```text
plugin load demo.hello
plugin status 1
plugin list
plugin info demo.hello
```

4. OP 默认可用 `/hello Alex`、`/demo.hello:hello Alex` 和 `/helloadd 41`。两人在线时第一条回复 `Hello Alex online=2`。所有在线玩家每 20 个模拟步收到一次 `Hello tick`。可在控制台用 `plugin permission <小写UUID> demo.hello.greet allow` 授权，`deny` 明确拒绝，`clear` 恢复默认。权限覆盖只存在于本进程，不影响原版 OP 权限。
5. `plugin disable demo.hello` 撤销命令与任务并销毁实例。`plugin enable demo.hello` 使用同一库创建新实例。普通玩家、OP、命令方块和转发命令都无权管理插件。

默认不自动加载。希望启动时装入可在服目录创建 `plugins.enabled`，每行一个 ID，允许空行和以 `#` 开头的注释。硬依赖自动先启用，仍被依赖时不能停用。在线操作不会改写该文件。启动清单无效或启用失败会中止启动，可移出错误项再重启。在线安装失败会回滚本批新增的实例及注册。停用保留已映射的库，插件全局变量也会跨启停保留。用 `plugin replace <id>` 从独立路径切换版本，退出进程才会释放旧映像。

## 开发约定

- [清单示例](examples/hello/plugin.toml) 使用严格的 TOML 子集。目录名、清单 ID 和入口声明须相同。ID 按点分段，每段以小写字母开头，可含小写字母、数字、下划线和连字符。版本为三段非负整数。平台键为 `linux_x86_64`，只允许本目录库文件名。在 `[dependencies]` 或 `[optional_dependencies]` 中用 `"demo.empty" = ">=1.0.0 <2.0.0"` 声明版本条件。私有键值和配置由宿主保存在 `plugin-data/<id>/`。
- [C ABI](sdk/include/tuff_plugin/abi.h) 只导出 `tuff_plugin_query_v1`。用 [C++ 包装](sdk/include/tuff_plugin/plugin.hpp) 的 `TUFF_PLUGIN_ENTRY` 声明插件。所有权留在分配方。字符串按 UTF-8 字节计长，借用视图仅在回调内有效。不得跨边界抛异常。
- `requires` 和 `optional` 可声明 `log@1`、`command@1`、`scheduler@1`、`player.read@1`、`message.send@1`、`world.read_loaded@1`、`player.lifecycle@1`、`break.before@1`、`break.after@1`、`reward.apple@1`、`permission@1`、`storage@1`、`async@1` 和 `service@1`。1.2 新增 `actions@1`、`inventory@1`、`world@1`、`entity@1`、`entity.data@1`、`entity.effect@1`、`server@1`、`scoreboard@1` 和 `command.dispatch@1`。1.3 新增 `gui@1`、`actions.modify@1`、`actions.combat@1`、`actions.physics@1`、`actions.craft@1`、`entity.vehicle@1` 和 `entity.transfer@1`。1.4 新增 `inventory.container@1`、`server.boss@1`、`server.xp@1`、`actions.vital@1`、`actions.projectile@1`、`actions.text@1` 和 `actions.weather@1`。通过 `hasCapability` 查询。仅在主线程宿主回调中调用 API。玩家句柄绑定连接，实体句柄区分换体和换维度，世界句柄绑定当前宿主。基础接口 `block` 仅读已加载位置的方块名，缺区块返回 `TP_NOT_LOADED`。
- `onLoad` 做本地初始化，`onEnable` 注册命令和任务。命令根为 `id:name`，可加独占别名。支持无参数、单词、整数和剩余文本。命令回复只在此次调用内有效。冲突会使整个启用失败。只有激活后才能给玩家发消息。正常停用先撤销资源，再调用 `onDisable` 和析构。启用失败直接析构，请用 RAII 管理资源。
- 同步任务按到期步和登记顺序运行，延迟 0 最早下个模拟步，周期 0 只执行一次。允许回调内再调度、自行取消。每个实例限 1024 个未完成任务，全服每步最多派发 1024 个，余下顺延。冻结时仍处理管理队列，模拟步不推进。异步准备文件，主线程复核并加载，库初始化仍会占用主线程。
- 管理队列上限 32，最近 128 个结果可查。单个清单限 64 KiB，单个库限 128 MiB，进程最多保留 256 个映像、合计 512 MiB。已经映射但被入口校验拒绝的库也可能占用额度。

## 复测

沿用上面的变量。将 `eula` 指向已接受协议的文件。脚本复制该文件并创建临时世界，无需改动现有服。专项测试独立于引擎 CTest。

```bash
cmake --build build-plugin --target plugin_loader_tests -j8
python3 -B "$mod/tests/lifecycle.py" --server "$server" --eula "$eula"
python3 -B "$mod/tests/transactions.py" --server "$server" --eula "$eula" --empty "$out/empty"
python3 -B "$mod/tests/live.py" --server "$server" --eula "$eula" --hello "$out/hello" --cycles 100
python3 -B "$mod/tests/mining.py" --server "$server" --eula "$eula" --protection "$out/protection" --apple "$out/apple_reward"
python3 -B "$mod/tests/required.py" --server "$server" --eula "$eula"
python3 -B "$mod/tests/ops.py" --server "$server" --eula "$eula"
```

`ops.py` 特意让一个独立临时服触发 SIGABRT，测试进程会核对退出信号。额外差分可给 `mining.py` 传入 `--plain` 和 `--combo`。要测现有两个示例 Mod，将其目录 `tools/mixin/examples/apple;tools/mixin/examples/protect_diamond` 追加到三 Mod 构建的 Mod 列表，并在源列表追加 `src/world/entity/player_game_mode.cpp`。以该五 Mod 二进制设定 `combined` 变量。

```bash
python3 -B "$mod/tests/event_trace.py" --server "$server" --combined "$combined" --eula "$eula" --apple "$out/apple_reward"
```

[分期设计](../../docs/plugin-api.md) · [验收清单](../../docs/plugin-roadmap.md) · [实测记录](../../task/TASKS.md)
