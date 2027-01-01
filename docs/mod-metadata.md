# 编译期 Mod 元信息与查询接口

## 查询一个服务端

对准备部署的 `tuff_server` 文件执行以下任一命令。查询成功返回 0，参数错误返回 2。支持 `--json --list-mods` 的顺序，不接受混用开服、世界检查或其他操作参数。`--version` 仍保持原格式。

```bash
./tuff_server --list-mods
./tuff_server --list-mods --json
```

查询在读取配置、EULA、资源和世界之前完成。运行程序只读编入的常量，不访问当前目录的 Mod 或构建报告。复制可执行文件到其他目录后仍能查询，系统动态库依赖仍须满足。命令会检查你指定的文件，无法查询一个已经运行的旧进程。服务端正常启动时，带 Mod 的构建会记录总数及摘要前 12 位，例如 `Compiled Mods: 2 (manifest 32ba748535a5)`。

### JSON v1

下例同时编入主仓库的苹果示例和 [mods 仓库的钻石块保护](https://github.com/Tuff-MC/Tuff-Mods/tree/main/examples/protect_diamond)。

```json
{
  "schema_version": 1,
  "digest": "32ba748535a59b0efa2642f44d935cbaa262841c166a4dbdfebfe56396fc9490",
  "mods": [
    {"id":"example.apple","version":"0.1.0","target":"tuff_core","mixin_api":1,"injections":1,"sites":6},
    {"id":"example.protect_diamond","version":"0.1.0","target":"tuff_core","mixin_api":1,"injections":1,"sites":1}
  ]
}
```

- `schema_version` 是查询结果格式版本，独立于开发者的 `mod.toml` 格式和 `mixin_api`。未编入 Mod 时返回 `{"schema_version":1,"digest":null,"mods":[]}`。
- `mods` 按规划器确定的顺序排列。每项给出 ID、作者发布版本、编译目标、Mixin API、注入声明数 `injections` 和每项声明最终匹配数量的总和 `sites`。多个处理器命中同一位置时分别计入，统计值不代表运行次数。苹果示例的 6 个返回点每次只执行其中一个，钻石块保护取消时会跳过全部原返回修饰。
- `digest` 是公开清单摘要。去掉 `digest` 字段，以 Python `json.dumps(data, sort_keys=True, ensure_ascii=True, separators=(",", ":"))` 编码为 ASCII，对结果计算 SHA-256。摘要不包含本机路径和时间戳。逻辑修改若不改变公开字段，摘要也不会变化。核对部署文件请另用 `sha256sum tuff_server`。

### C++ 入口和构建边界

[compiledMods()](../include/tuff/server/compiled_mods.hpp) 返回静态只读视图，可在服务端入口读取 `entries`、`digest` 和 `json`。该符号直接链接到服务端可执行文件。模拟核心和其他独立工具未引入对它的依赖。

[生成器](../tools/mixin/metadata.py) 在计划和变换复验成功后生成 `compiled_mods.cpp`。构建目录的 `tuff-mixin/<target>/report.json` 包含同一份 `manifest` 以及源码定位和诊断信息。开发报告写在链接之前，最终以部署文件的查询结果为准。无 Mod 构建使用[空清单](../src/server/compiled_mods.cpp)，不依赖 Clang 开发库。详细使用见 [Mod 开发指南](mod-development.md)。

## 后续设计，尚未启用

当前 [plan.py](../tools/mixin/plan.py) 对未知字段报错，以下新增字段需要升级解析器后才能使用。可直接构建的示例见 [apple/mod.toml](../tools/mixin/examples/apple/mod.toml)。

### 作者清单 v2

保留已有 `[mod]` 和 `[order]`。旧包不写 `schema_version` 时按 v1 处理。新版解析器先支持 v1 和 v2，旧工具遇到 v2 应明确拒绝。格式版本、作者发布版本、注入 API、TUFF 修订、Minecraft 版本分别处理。

```toml
schema_version = 2

[mod]
id = "example.apple"
version = "0.1.0"
name = "挖矿送苹果"
description = "成功挖掉方块时奖励挖掘者一个苹果。"
mixin_api = 1
targets = ["tuff_core"]
mixins = ["apple.hpp"]

[compat]
minecraft = "26.1"

[files]
tuff_core = ["src/world/entity/player_game_mode.cpp"]
```

- ID 是包的稳定身份，展示名称可变且默认回退到 ID。名称、简介、作者列表、许可证标识和项目链接是可选展示数据。禁止控制字符，限制长度，展示时不执行格式代码、不联网。作者、许可证不从仓库所有者自动推断。
- `[files]` 是各目标的原始翻译单元范围，不能写生成路径。构建端对选定包取并集后核对 CMake 的真实源列表，再用 AST 验证匹配。先保留单目标构建与 v1 显式参数。显式参数与声明矛盾时失败。包内头文件相对包根，目标源文件相对 TUFF 根。
- `[compat].minecraft` 表示目标游戏版本，可保留 v1 的 `mod.engine_revision` 限定精确 TUFF 提交。同一游戏版本不保证内部函数签名一致，仍须检查 USR、命中数和生成结果。未设置提交约束时在构建记录里写实际提交和工作树状态。无 Git 信息标为未知，有精确约束但无法核实则拒绝。
- v2 用独立 `[depends]` 表保存硬依赖，首版建议只支持精确版本和 `*`。保留 `[order].before/after` 作为可选排序边，缺包不报错。明确不兼容的 ID 单列 `[conflicts]`，实际 AST 冲突仍由规划器检查。禁止把保护与苹果互设硬依赖，两者应能单独安装。不要在元信息里声明已经可从 AST 推导的注入数量和执行顺序。
- 改变世界优化前提的 Mod 可后续增加优化开关约束。根据目标构建的有效宏核对，矛盾时诊断并停止，不改用户配置。动态插件使用自己的 ABI 和生命周期信息，只有 PluginLoader 本身属于这里的编译期 Mod。

### 后续构建记录

建议增加工具链版本、传递依赖、优化宏和精确源码摘要，待最终链接成功后再发布包含二进制哈希的分发清单。后续再加入带版本的依赖、冲突和多目标汇总，并保持单一解析入口。
