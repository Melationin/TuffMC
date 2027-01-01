# TUFF Mixin 规划与源码生成

用 [plan.py](../tools/mixin/plan.py) 检查一组 Mod 能否在指定 TUFF 源文件中找到预期的注入点，以及这些注入能否组合。输出是 JSON 计划。成功退出码为 0，失败为 1。默认只读。[编译两个示例 Mod](#编译两个示例-mod)介绍如何启用生成器。 普通 TUFF 构建不需要 Clang 开发库。上次的[固定点变换](mixin-pilot.md)仍是独立实验。

编写和部署新包见 [Mod 开发指南](mod-development.md)，核对服务端中的实际清单见[查询接口](mod-metadata.md)。

## 快速开始

已验证 WSL2 Ubuntu 24.04 x86-64、Python 3.12、Clang/LLVM 18.1.3、GCC 13.3、单配置 Ninja。需要 Python 3.11+ 和 Ubuntu 的 `llvm-18-dev`、`libclang-18-dev`、`libclang-cpp18`、`libclang-common-18-dev`、`libllvm18`。在 TUFF 仓库根目录运行下面的 Bash 命令。已有相同配置的 TUFF 构建时可直接复用编译数据库。私有解包的 LLVM 将 `lib` 改为解包目录的 `usr/lib`。

```bash
lib=/usr/lib
m=tools/mixin
tool=build-mixin-tools
game=build-mixin-game
cmake -S "$m" -B "$tool" -G Ninja -DLLVM18_LIB_ROOT="$lib"
cmake --build "$tool"
ctest --test-dir "$tool" -V

cmake -S . -B "$game" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DTUFF_UNITY_BUILD=OFF \
  -DTUFF_BUILD_VANILLA_SERVER=ON -DTUFF_OPT_ITEM_MERGE_INDEX=ON

plan() {
  python3 -B "$m/plan.py" --build "$game" --scanner "$tool/tuff-mixin-scan" \
    --resource-dir "$lib/llvm-18/lib/clang/18" "$@"
}
# 以下额外示例来自独立的 mods 仓库。已安装时跳过克隆。
git clone https://github.com/Tuff-MC/Tuff-Mods.git mods
item=src/world/entity/item/item_entity.cpp
plan --source "$item" --mod "mods/examples/merge" --mod "mods/examples/timing"
plan --target tuff_core --source src/world/entity/player_game_mode.cpp \
  --mod "mods/examples/break"
```

下面两条命令**预期失败**。第一条检查同点独占冲突，第二条检查不能跨入局部类。

```bash
plan --source "$item" --mod "mods/examples/merge" --mod "mods/examples/conflict"
plan --source src/world/entity/item/primed_tnt.cpp --mod "mods/examples/nested"
```

- `--root` 默认当前目录，`--target` 默认 `tuff_core`。重复传 `--source` 和 `--mod` 指定待审查的翻译单元和包目录。**唯一性和冲突判断只覆盖提供的集合。** 每次仅允许一个目标和同一套编译参数，当前只接收已验证的 Linux GCC/Ninja 参数形态。Clang 读取文本前置头，不使用 GCC 的二进制 PCH。
- 标准输出可重定向成 JSON。先检查退出码和 `ok`。成功时 `order` 表示 Mod 顺序，`matches` 包含筛选后原始、去重、最终选中数量，`sites` 按文件和字节区间排序，带函数签名、Clang USR、节点类型、行号、处理器来源与组合链。`sources` 记录原 .cpp SHA-256，不包含传递依赖，不可作为构建缓存键。失败时 `error` 给出首个阻塞原因，可能带部分定位数据。Clang 警告输出到标准错误。
- 只分析可信的本地源码包。工具检查清单路径，但 C++ 头文件预处理仍能读取编译环境中的其他文件。

## 编译两个示例 Mod

先按上文检出 [mods 仓库](https://github.com/Tuff-MC/Tuff-Mods)，仅构建内置示例可直接按 [苹果示例](mod-development.md#1-编译苹果示例) 操作。服务端运行还需要已提取的 26.1 资源和本机的 EULA 配置。

```bash
cmake -S . -B build-apple -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTUFF_BUILD_VANILLA_SERVER=ON -DTUFF_UNITY_BUILD=OFF \
  -DTUFF_MIXIN_TARGET=tuff_core \
  -DTUFF_MIXIN_SOURCES=src/world/entity/player_game_mode.cpp \
  '-DTUFF_MIXIN_MODS=tools/mixin/examples/apple;mods/examples/protect_diamond'
cmake --build build-apple --target tuff_server -j6
```

- [苹果奖励](../tools/mixin/examples/apple/apple.hpp)修饰 `tryDestroyBlock` 的 6 个显式返回。只有实际移除成功时才给玩家一个苹果，生存模式背包满时生成带目标玩家的掉落物。创造模式沿用库存的溢出消耗规则。
- [钻石块保护](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/protect_diamond/protect_diamond.hpp)在权限和工具检查后、声明 `isBeehive` 前调用 `cancel_with(false)`，并请求同步方块状态。仅拦截该玩家挖掘路径，不拦截命令或爆炸。
- `TUFF_INJECT` 可在入口或完整语句前后声明 `cancellable()`。末参为 `mx::Callback&` 时用 `cancel()` 退出 void 方法，标量返回方法用 `mx::CallbackReturn<T>&` 和 `cancel_with(value)`。回调只在本次同步调用期间有效。取消在处理器返回后生效，直接退出外围函数，跳过后续处理器和原返回值修饰链。它不会回滚已经执行的操作。
- 生成器支持上述注入、同步 void 包装及标量返回修饰。Mixin 声明写在头文件内，要求外围函数参数具名且无右值引用。独占操作只能分析。每次构建都会重新规划，按预处理指纹复用扫描与复验记录，同内容保留时间戳。详见[增量扫描](mod-development.md#5-增量扫描与复核构建)。生成文件替代原编译单元，输出位于 `build-apple/tuff-mixin/tuff_core/`，其中 `report.json` 记录生成时的匹配与诊断。原源码保持不变。
- 在独立工具模式给 `plan.py` 传 `--emit` 仅生成和复验，编译使用上面的 CMake 入口。使用独立构建目录保留无 Mod 版本。[苹果真服测试](../tools/mixin/test_apple.py)用两名协议 775 测试玩家和临时世界，参数见 `--help`。

## 写一个 Mod

可从 [merge/mod.toml](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/merge/mod.toml) 和 [merge.hpp](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/merge/merge.hpp) 开始。标记来自 [SDK 头文件](../tools/mixin/include/tuff/mixin.hpp)。分析模式把标记挂在具名命名空间的类和公开静态成员函数上，每个列出的头独立分析，普通编译模式下标记展开为空。注入声明必须直接写在清单列出的头中。别把只用于辅助定义的头列为注入头。

- `[mod]` 必填 `id`、`version`、`mixin_api = 1`、`targets`、`mixins`。可选 `engine_revision` 必须匹配源码目录 Git HEAD，未检查未提交内容。可选 `sources` 仅校验文件路径。包内文件不得经相对路径或符号链接逃出包根目录。
- `[order]` 的 `requires` 要求依赖存在并排在当前 Mod 前。可选 `before`、`after` 只约束存在的对象。每步从已满足依赖的 Mod 中按 ID 排序，同 Mod 内按注入 ID 排序。循环、重复 ID、处理器类重名都会失败。
- 绑定类用 `TUFF_MIXIN("tuff::ItemEntity")` 和 `method("mergeWithNeighbours(tuff::World&)")`。定位自由函数用 `TUFF_FILE("src/example.cpp")` 和 `method("demo::run(int)")`。要求完整方法参数和限定符。匹配 Clang 输出的规范签名或声明拼写，忽略标点附近空白。没有独立的任意类型别名解析器。
- 每个处理器必填 `id` 和 `method`。按外围方法的接收者和参数核对类型，按值参数借用为 `const T&`。处理器参数类型以 Clang 规范类型比较。支持以下只读定位形式。

| 声明 | 位置与检查 |
| --- | --- |
| `TUFF_INJECT` | `at(head())` 或 `at(before(...))`、`at(after(...))`。前后观察仅接受复合语句内完整的 `invoke("限定名")` 或 `local_decl("变量名","规范类型")` |
| `TUFF_WRAP_OPERATION` | `at(invoke("限定名"))`。仅接受直接、独立、返回 void 的调用。附加一个 `auto&& next`，顶层调用一次，拒绝保存或传递等其他直接引用、提前返回、跳转和嵌套 lambda |
| `TUFF_MODIFY_RETURN_VALUE` | `at(return_value())`。显式标量返回，最后一参以及处理器返回类型与目标返回值一致 |
| `TUFF_REDIRECT`、`TUFF_OVERWRITE` | **不建议**。只建模独占范围供冲突诊断。前者选完整调用，后者选整个方法体且不写 `at`。单独使用也会给出警告，未定义专属处理器签名或执行语义 |

调用名有多个实际重载时要写签名，例如 `invoke("demo::hit(int)")`。排除嵌套 lambda、局部类和默认实参。默认要求恰好命中 1 处，多处写 `count(exactly(n))`。下面的字段在半开切片内先断言去重结果有两个，再选择第二个。**不建议**仅依赖序号，重排后语义可能变化。

```cpp
slice(from(local_decl("start", "int")), to(local_decl("stop", "int"))),
raw_count(exactly(2)), ordinal(1), count(exactly(1))
```

## 冲突与限制

在同一份原始 AST 上选择所有注入点。相同节点归并为一条链，按 `before` 正序、`wrap` 外至内、原调用、包装返回、`after` 逆序解读。返回修饰按正序。相交且没有组合规则的区间直接拒绝。排序不能消除独占冲突。

| 诊断 | 含义 |
| --- | --- |
| MX001 | 清单或元数据不合法，未知项不会降级成文本替换 |
| MX101 | 无唯一定义、签名或调用重载不明确、切片锚点不唯一 |
| MX102 | 数量或序号断言失败 |
| MX201 | Clang 解析、方法形状、处理器类型、宏来源或语句边界不满足要求 |
| MX301 | 排序依赖、身份、同点独占或区间冲突 |

计划只反映结构兼容性，无法证明控制流、临时量、异常、隐式求值或多个 Mod 的游戏语义兼容。未做完整 ODR 检查。暂不支持静态分析任意模板、头文件改写、捕获、可选注入、条件包装、优化前提校验、Unity、响应文件或 Windows 编译数据库。

## 首版只读规划器复核

以 `39b8631` 的原始 TUFF 输入、开启掉落物索引的 Release 配置复核。测试用例见 [test_plan.py](../tools/mixin/test_plan.py)。

- [掉落物](../src/world/entity/item/item_entity.cpp#L299)的两个 Mod 共 5 项声明，合为 4 个位置。第 303 行区段查询的包装顺序为 `example.timing#measure` 在外，`example.merge#query` 在内。颠倒两个包的命令行顺序后 JSON 逐字节相同。
- 将 timing 换成 [conflict](https://github.com/Tuff-MC/Tuff-Mods/blob/main/examples/conflict/conflict.hpp) 后，MX301 同时指出 `example.conflict#replace`、`example.merge#query` 和 LF 源区间 `[11713,11930)`。
- [TNT](../src/world/entity/item/primed_tnt.cpp#L61) 的局部类内有爆炸调用，外层 `tick` 命中 0，按预期报 MX102。[玩家破坏](../src/world/entity/player_game_mode.cpp#L420) 命中`isBeehive` 和 6 个显式返回。
- 工具独立测试 11 组通过，覆盖重载、依赖、输入乱序、嵌套作用域、跨文件、冲突、宏、错误签名和 UTF-8/CRLF 字节偏移。5 个示例头也通过非分析模式 GCC 编译。未注入 TUFF 全量 CTest 200/200，服务端与初验基线逐字节一致。协议翻译单元有既有的重载隐藏和 class/struct 声明不一致警告。未运行新注入代码或验证原版 Java 行为。
