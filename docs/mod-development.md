# TUFF Mod 开发指南

TUFF 的 Mod 是编译期 C++20 Mixin。你在头文件里声明要修改的方法、注入位置和处理器。Clang 在原始源码上定位并复验，CMake 把生成文件交给 GCC 编译。增加、更新或移除 Mod 都需要重新构建并重启服务端。已经运行的进程会继续使用启动时的代码。

主仓库自带 [挖方块送苹果](../tools/mixin/examples/apple/apple.hpp) 示例。需要额外功能时，在 TUFF 根目录按需检出对应仓库。已有 `mods/` 目录时请先检查内容，避免覆盖本地 Mod。

| 仓库 | 用途 | 安装命令 |
| --- | --- | --- |
| [Tuff-MC/Tuff-Mods](https://github.com/Tuff-MC/Tuff-Mods) | Carpet、Servux、钻石块保护和规划器示例 | `git clone https://github.com/Tuff-MC/Tuff-Mods.git mods` |
| [Tuff-MC/Tuff-Plugin-Loader](https://github.com/Tuff-MC/Tuff-Plugin-Loader) | 动态 C++ 插件加载器和 SDK | `git clone https://github.com/Tuff-MC/Tuff-Plugin-Loader.git mods/plugin_loader` |

两个仓库同时使用时，按表格顺序克隆。若已单独安装加载器，可将 mods 仓库克隆到旁边，复制其中需要的子目录到 `mods/`。主仓库忽略 `mods/`，请在各自仓库内提交改动。

只有 `TUFF_MIXIN_MODS` 显式选中的目录才会参与构建。CMake 在创建目标前加载可选的 `configure.cmake`，生成规则就绪后加载可选的 `build.cmake`，两次均按参数顺序执行。这些脚本可以在配置时运行本机命令，请只选择可信来源。只写头文件的 Mod 仅需清单与 Mixin 声明。

## 1. 编译苹果示例

以下命令在仓库根目录的 Bash 中执行。验证环境为 WSL2、Ubuntu 24.04 x86-64、GCC 13.3、Ninja、Python 3.12 和 Clang/LLVM 18.1.3。Python 需要 3.11 或更高版本。准备 TUFF 的 [常规构建依赖](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/../README.md)和 [LLVM 开发库](mixin-plan.md#快速开始)。Mod 生成暂时只支持 Linux GCC、单配置 Ninja、关闭 Unity。请只编译可信的 Mod，处理器拥有与服务端相同的进程权限。

```bash
cmake -S . -B build-mods -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DTUFF_BUILD_VANILLA_SERVER=ON \
  -DTUFF_UNITY_BUILD=OFF -DTUFF_MIXIN_TARGET=tuff_core \
  -DTUFF_MIXIN_SOURCES=src/world/entity/player_game_mode.cpp \
  -DTUFF_MIXIN_MODS=tools/mixin/examples/apple
cmake --build build-mods --target tuff_server -j6
./build-mods/tuff_server --list-mods
./build-mods/tuff_server --list-mods --json
```

如果 LLVM 解包在私有目录，配置时增加 `-DLLVM18_LIB_ROOT=/实际路径/usr/lib`。多个路径用分号分隔，整个 CMake 参数用单引号包住。建议把无 Mod 版本放在另一个构建目录。

查询不需要 EULA、世界、游戏资源或旁边的 Mod 文件。上面的文本结果包含以下两行。

```text
Compiled Mods: 1
example.apple  0.1.0  tuff_core  injections=1  sites=6
```

按[服务端指南](guide.md#可选的服务端)准备 26.1 资源和 EULA，在独立测试世界运行 `./build-mods/tuff_server --nogui`。用空手在创造模式挖掉石头，应多一个苹果。该示例作用于 [ServerPlayerGameMode::tryDestroyBlock](../src/world/entity/player_game_mode.cpp#L475)，对真人和 Carpet 假人都生效，不会拦截爆炸或 `/setblock`。

旧版挖掘 Mod 需把目标从 `tuff::net::Session` 迁到 `tuff::ServerPlayerGameMode`，编译目标改为 `tuff_core`。通过 `world()` 读取世界，通过 `playerEntity()` 获取可空玩家指针。操作对象和回调仅在本次调用内有效。详见[玩家操作边界](player-actions.md)。

## 2. 写自己的第一个 Mod

下面实现一个成功挖掘日志。先创建 `mods/mining_log/`，把以下两个文件放进去。

### mod.toml

```toml
[mod]
id = "demo.mining_log"
version = "0.1.0"
mixin_api = 1
targets = ["tuff_core"]
mixins = ["mining_log.hpp"]

[order]
requires = []
before = []
after = []
```

`id` 在同一构建中唯一，建议用小写命名空间。版本是非空可打印字符串，最多 128 个字符。当前只接受 `mixin_api = 1`。可选的 `engine_revision` 必须等于 TUFF 仓库的完整 Git HEAD，未提交修改不会由它检查。清单路径相对包根目录，生成阶段只支持头文件实现。暂不接受 `name`、`authors`、`schema_version` 等提案字段。

### mining_log.hpp

```cpp
#pragma once
#include <cstdio>
#include <tuff/mixin.hpp>
#include <tuff/world/entity/player_game_mode.hpp>

namespace demo::mining_log {
struct TUFF_MIXIN("tuff::ServerPlayerGameMode") MiningLog {
  TUFF_MODIFY_RETURN_VALUE(id("log_success"),
                           method("tryDestroyBlock(tuff::Pos)"),
                           at(return_value()), count(exactly(6)))
  static bool log(tuff::ServerPlayerGameMode &, const tuff::Pos &, bool removed) {
    if (removed)
      std::fputs("MiningLog: block removed\n", stderr);
    return removed;
  }
};
} // namespace demo::mining_log
```

这里的 `6` 是当前源码里 5 个失败返回和 1 个最终返回。一次执行只会走到其中一处。处理器接收原返回值，记录成功后原样传回。日志用于调试，正式服避免在高频路径逐次输出。

沿用第 1 节的构建目录，改成只启用新包。

```bash
cmake -S . -B build-mods -DTUFF_MIXIN_MODS=mods/mining_log
cmake --build build-mods --target tuff_server -j6
./build-mods/tuff_server --list-mods
```

确认现在只列出 `demo.mining_log`。要恢复两个示例，重新执行第 1 节。要移除全部 Mod，配置 `-DTUFF_MIXIN_MODS=` 并重新构建。

## 3. 选注入点和处理器

先找到**实际执行逻辑的函数定义**及其所属 CMake 目标。网络包处理通常在 `tuff_protocol`，实体和世界行为通常在 `tuff_core`。一次生成只处理一个目标，可以在 `TUFF_MIXIN_SOURCES` 中列出同一编译配置下的多个原始 .cpp。工具只在列出的文件里搜索。

- 用具名命名空间中的 `struct TUFF_MIXIN("完整类名")` 绑定类，处理器写成 `public static`。成员签名带参数类型和必要的 `const`、引用限定。自由函数使用 `TUFF_FILE("src/...cpp")` 和完整限定签名。
- 非静态方法的首参借用接收者，原来的值参数用 `const T&`，引用参数保留原类型。静态方法和自由函数省略接收者。生成阶段要求外围参数具名，暂不转发右值引用。
- 注入 ID 在 Mod 内唯一。默认精确命中 1 个位置。升级后数量变化先检查源码，慎用 `ordinal`，使用时必须同时写 `raw_count(exactly(n))`。选择器不会进入局部类或 lambda 的函数体。

| 需要的行为 | 选择 | 例子 |
| --- | --- | --- |
| 查看入口或某条完整语句前后的状态 | `TUFF_INJECT` 配 `head()`、`before(...)`、`after(...)` | [破坏方块观察](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/break/hooks.hpp) |
| 在一次 void 操作前后执行代码 | `TUFF_WRAP_OPERATION` 配 `invoke(...)`，末参 `auto&& next`，顶层调用一次 `next();` | [合并查询](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/merge/merge.hpp) |
| 观察或改写标量返回值 | `TUFF_MODIFY_RETURN_VALUE` 配 `return_value()`，末参和返回类型均为原结果类型 | [挖矿送苹果](../tools/mixin/examples/apple/apple.hpp) |
| 拒绝某次操作 | `TUFF_INJECT` 加 `cancellable()` | [保护钻石块](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/protect_diamond/protect_diamond.hpp) |

## 4. 提前退出与多 Mod 组合

在安装 [mods 仓库](https://github.com/Tuff-MC/Tuff-Mods) 后，把第 1 节的选择参数改为 `'-DTUFF_MIXIN_MODS=tools/mixin/examples/apple;mods/examples/protect_diamond'`，重新配置并编译。此时挖钻石块应保留方块且不发苹果。

保护示例的 [注入位置](../src/world/entity/player_game_mode.cpp#L524) 在权限和工具检查之后、掉落和世界写入之前。它请求客户端同步方块，再调用 `callback.cancel_with(false)`。调用取消方法会设置标记，处理器本身仍继续执行，需要时显式 `return;`。处理器返回后，生成代码立即从外围方法退出。void 方法的末参为 `mx::Callback&`，用 `cancel()`。标量返回方法用 `mx::CallbackReturn<T>&` 和 `cancel_with(value)`。不要保存回调引用。

**不建议**把取消当成通用的流程跳转。它会跳过剩余处理器与原返回修饰链，已发生的副作用不会回滚。钻石块保护因此可以阻止苹果奖励，无需两个包互相依赖。**不建议**使用 `TUFF_REDIRECT` 或 `TUFF_OVERWRITE`，目前只检查它们的冲突，禁止生成。

`requires` 按 ID 要求依赖存在并先执行。`before`、`after` 只约束实际参与构建的包。同级按 Mod ID、注入 ID 确定顺序。在同一调用点，先执行前置观察，包装器按顺序从外向内调用，正常返回后的观察按逆序执行。不同位置仍按实际控制流执行。

## 5. 增量扫描与复核构建

默认最多并行运行 6 个 Clang 子进程。内存紧张时可降低并行度。以下两条命令分别限制并行度和绕过扫描缓存，构建目录请替换为实际路径。

```bash
TUFF_MIXIN_JOBS=2 cmake --build build-apple --target tuff_server
TUFF_MIXIN_CACHE=0 TUFF_MIXIN_JOBS=1 cmake --build build-apple --target tuff_server
```

直接运行 `plan.py` 时使用 `--jobs N` 和 `--no-cache`。缓存位于构建目录的 `tuff-mixin/<target>/scan-cache/`，可在停建后删除。每次仍解析清单、检查顺序及冲突。每份声明、目标和变换结果都经同一 Clang 前端预处理，依据预处理结果、源字节、参数和扫描器身份复用成功的 AST 扫描记录。缓存损坏会重新扫描。编译期间不要编辑输入文件。仅使用可信的本地构建目录，校验和无法认证外部缓存。

CMake 构建输出的 `Mixin scan cache` 统计三类扫描的合计命中。即使全部命中也有预处理开销。并行任务按声明和文件顺序归并，全部复验通过后才发布生成源码。

- 先用[只读规划命令](mixin-plan.md#快速开始)检查定位与组合。生成时，Clang 会复验直接调用绑定、处理器和参数引用。原始源码不会被覆盖。改写产物和 `report.json` 在 `build-mods/tuff-mixin/<目标库>/`。报告中的 `matches` 是匹配统计，`sites` 是按原始位置合并的计划，`warnings` 提示取消等风险。
- 对准备部署的实际文件执行 `--list-mods --json`。它查询链接进二进制的静态清单，输出契约见[元信息说明](mod-metadata.md)。旧进程不会因磁盘上的文件变化自动更新。清单摘要只标识公开元信息，发布时另记二进制 SHA-256。
- `MX101` 先查目标库、文件范围和重载，`MX102` 查命中数，`MX201` 查宏、参数和边界，`MX301` 查处理器 ID、依赖或重叠，`MX401` 查改写后的调用和参数绑定。不要直接修改生成文件。
- 准备完整测试资源后运行 `cmake --build build-mods -j6` 和 `ctest --test-dir build-mods -j5 --output-on-failure`。另测成功、失败、取消和多个 Mod 同时启用的路径。需要协议客户端自动测试时参考 [test_apple.py](../tools/mixin/test_apple.py)。
