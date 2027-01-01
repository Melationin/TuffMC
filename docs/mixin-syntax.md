# TUFF Mixin 语法草案

本文是完整设计提案。清单、声明宏、目标选择和冲突检查已实现一个子集，实际可用范围见[规划与源码生成](mixin-plan.md)。真实源码定位结果和工程路线见[构建与 AST 变换计划](mixin-implementation.md)。

## 1. 使用模型

**Mod 就是一组在构建期加载的 Mixin，外加它们调用的 C++ 辅助实现。** 修改集合后重新编译受影响的目标。加载器只负责选择、校验、组合和生成代码。游戏内事件、插件发现和动态库管理属于可选的 [PluginLoader Mod](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/dynamic-plugins.md)。

插件作者写 C++，运行中的加载器装入插件。Mod 作者也写 C++，但可以直接定位 TUFF 内部源码。两个入口的版本约束和失败方式不同。这里不引入第二套插件 API，不解析 Fabric 字节码或 Java 注解。

### 一个最小包

```text
mods/merge_stats/
  mod.toml
  mixins/merge_stats.hpp
  src/counters.cpp
```

```toml
[mod]
id = "example.merge_stats"
version = "0.1.0"
mixin_api = 1
engine_revision = "f66071381bd232690cecae7f6cb3c18b213f2846"
targets = ["tuff_core"]
mixins = ["mixins/merge_stats.hpp"]
sources = ["src/counters.cpp"]

[order]
requires = []
before = []
after = []
```

清单中列出的是编译目标。改动共享的 `tuff_core` 会影响所有链接到这份库的程序。要提供纯模拟器和带插件的服务端，首版分别构建两份受影响的库，不能把不同布局的对象混进同一个进程。版本字段先用精确提交，未来可用带回归证据的兼容范围。Mod 目录内路径归一化后不得逃出包根目录。

## 2. 推荐写法

建议用 **C++ 声明 + 元数据宏**。作者直接写普通的命名空间、结构体和静态成员函数。选择器中的字符串只用来定位源码，处理器的类型由 C++ 编译器校验。除标记宏外不引入新语法。

### 2.1 包装一次合并查询

下面选中 [`ItemEntity::mergeWithNeighbours`](../src/world/entity/item/item_entity.cpp#L299) 里的区段查询。示例统计每次实际发起的查询，既不统计每个候选，也不改写原实参。

```cpp
#include <tuff/mixin.hpp>           // tools/mixin/include
#include <tuff/world/entity/entity.hpp>

namespace example::merge_stats {
void record_query() noexcept;

struct TUFF_MIXIN("tuff::ItemEntity") MergeStats {
    TUFF_WRAP_OPERATION(
        id("count_queries"),
        method("mergeWithNeighbours(tuff::World&)"),
        at(invoke("tuff::EntitySectionManager::visitItemMergeCandidates")),
        count(exactly(1)))
    static void countQueries(tuff::ItemEntity& self, tuff::World& world,
                             auto&& next) {
        record_query();
        next();
    }
};
}
```

- `TUFF_MIXIN` 绑定目标类型。命名空间内自由函数可用 `TUFF_FILE("src/…cpp")` 配合限定函数签名。文件选择器只能缩小搜索范围。
- 处理器参数默认是**外围方法的接收者和参数**，最后附加注入器专用参数。静态函数和自由函数没有 `self`。成员的 `const` 和引用限定必须保留。首版按引用借用外围参数的当前值，按值形参绑定为 `const T&`，可写捕获需要显式声明。
- `invoke` 只写限定名时，要求当前作用域内实际调用指向唯一声明。若同名重载同时出现，必须给参数与限定符。成员方法自身的选择器必须能唯一消歧。
- `next()` 表示下一个包装或原表达式，生命周期只到本次同步调用结束。M1 只包装独立、返回 `void` 的完整调用语句。原接收者和实参在最内层执行时求值一次，包装器看不到已经求值的调用实参。需要改实参时用后续的 `TUFF_MODIFY_ARG`。这与 MixinExtras 的可传参 Operation 有意区分。
- M1 处理器仅允许在顶层写一次独立的 `next();`，不得保存、传递、重复调用或通过提前返回跳过它。语法检查不证明任意 C++ 一定终止。异常按正常 C++ 栈展开，包装后的代码不保证执行。明确需要跳过时使用专用条件注入器。

### 2.2 函数入口与返回值

```cpp
struct TUFF_MIXIN("tuff::ItemEntity") ItemAudit {
    TUFF_INJECT(id("begin"), method("mergeWithNeighbours(tuff::World&)"),
                at(head()), count(exactly(1)))
    static void begin(tuff::ItemEntity& self, tuff::World& world) {
        record_attempt(self);
    }

    TUFF_MODIFY_RETURN_VALUE(id("filter"), method("isMergable() const"),
                             at(return_value()), count(exactly(1)))
    static bool filter(const tuff::ItemEntity& self, bool previous) {
        return previous && allowed(self);
    }
};
```

第二个例子只演示返回值变换。TUFF 还在 [`tryToMerge`](../src/world/entity/item/item_entity.cpp#L278) 直接检查候选资格。只改 `isMergable()` 不能保证双向禁止某种物品合并。变换报告应列出已选位置，行为契约仍需测试验证。

### 2.3 取消一次玩家操作

```cpp
struct TUFF_MIXIN("tuff::ServerPlayerGameMode") ProtectionBridge {
    TUFF_INJECT(
        id("before_break"),
        method("tryDestroyBlock(tuff::Pos)"),
        at(before(local_decl("isBeehive", "const bool"))),
        capture(read("old", "const tuff::BlockState&")),
        cancellable(), count(exactly(1)))
    static void beforeBreak(tuff::ServerPlayerGameMode& self, const tuff::Pos& pos,
                            const tuff::BlockState& old,
                            mx::CallbackReturn<bool>& result) {
        if (protected_by_plugin(self, pos, old))
            result.cancel_with(false);
    }
};
```

此例需要 M2 的局部声明定位与只读捕获。它演示取消的控制流，不是完整的客户端纠正逻辑。真实适配还须处理破坏进度、方块和方块实体同步。选择 [权限校验后、首个可见副作用前](../src/world/entity/player_game_mode.cpp#L451) 的位置。这里用局部声明定位较脆弱，升级时必须复核控制流。若该位置无法稳定识别，首选上游提取具名函数。

**不建议**把这个保护事件挂在整个函数的 `HEAD` 后直接返回。它会接收原本不合法的操作，也可能跳过其他注入、客户端纠正和现有检查。普通保护插件只取消加载器发布的一个事件，不需要自己注入该函数。

## 3. 选择器规则

| 写法 | 精确定义 |
| --- | --- |
| `id("name")` | 在 Mod 内唯一。诊断使用 `mod_id#name`。重复时报错 |
| `method("f(T&, int) const")` | 匹配有定义的声明。解析类型别名和命名空间，保留指针、引用、cv、成员限定符，返回类型可另作断言 |
| `at(head())` | 普通函数体开头，在首条用户语句之前。不包含构造初始化列表 |
| `at(return_value())` | 本函数直接拥有的显式返回表达式，排除内部 lambda 与局部类。正常走到末尾的 void 路径另用 `fallthrough()` |
| `at(invoke("…"))` | 绑定静态解析出的直接被调声明。虚调用匹配静态声明，不将动态派发改成限定调用 |
| `at(before(...))`、`at(after(...))` | 对应完整语句执行之前、正常完成之后。禁止把条件表达式内部定位自动提升到外层语句 |
| `at(local_decl("box","tuff::Aabb"))` | 唯一的局部声明，按推导后的类型和词法作用域验证。使用位置必须在声明与初始化之后 |
| `slice(from(...),to(...))` | 限制到同一函数内两个唯一锚点间的源码范围，含首不含尾。它不证明两个锚点都在同一运行路径上 |
| `ordinal(0)` | 最后才按源码顺序选第一个，从 0 开始。**不建议**单独使用，须同时断言筛选前的数量 |
| `count(exactly(n))` | 每个目标构建配置的静态命中数，默认 1。显式多点注入必须写出数量。计数与运行次数无关 |
| `optional()` | 仅用于可选依赖缺失，允许 0 个目标并在报告中列出原因。**不建议**用它掩盖版本漂移或跳过保护逻辑 |

顺序固定为目标产物 → 文件和定义 → 词法作用域 → 节点种类与类型 → 切片 → 去重 → 原始数量断言 → 序号 → 最终数量断言。匹配原始 AST，不重新搜索其他 Mod 生成的函数名。默认不进入嵌套函数体。局部类和 lambda 的显式作用域选择器列为后续能力。

## 4. 注入器与兼容性

**“不建议”表示可能破坏其他 Mod 的匹配、执行或假设。** 能编译并不等于能与其他改动共存。未排期的语法不能退化成普通字符串替换。

| 注入器提案 | 优先级 | 组合行为与建议 |
| --- | --- | --- |
| `TUFF_INJECT`，只读入口、语句前后观察 | M1 | 推荐。按确定顺序执行，保留原语句 |
| `TUFF_WRAP_OPERATION` | M1 | 推荐。多个包装组成一个调用链，首版严格调用下一层一次 |
| `TUFF_MODIFY_RETURN_VALUE` | M1 | 推荐。以原结果为初值逐级传递。首版限标量按值返回，保持短路与转换 |
| `TUFF_MODIFY_EXPRESSION_VALUE` | M2 | 推荐用于限定类型的标量表达式。改写结果仍留在原分支内，不能提前求值 |
| `TUFF_MODIFY_ARG` | M2 | 同一参数按链传递。只支持确定类型的位置，改写后必须仍解析到原重载 |
| `TUFF_INJECT` 加 `cancellable()` | M2 | **不建议**用于普通包装。提前返回会阻断后续逻辑。仅在有明确取消契约、清理和返回值的边界使用 |
| `TUFF_WRAP_WITH_CONDITION` | M2 | **不建议**用于其他 Mod 依赖的必经操作。条件按顺序短路，拒绝时原调用和整个包装链均不执行 |
| `TUFF_WRAP_METHOD` | M3 | 只在保留签名、递归、访问控制、返回和清理语义时组合。**不建议**用它省略或重复整个方法 |
| `TUFF_LOCAL` / `TUFF_SHARE` | M2 / M3 | 优先只读捕获。共享数据归属每次函数调用和当前 Mod，不能用静态变量模拟，必须支持递归和嵌套 |
| `TUFF_MODIFY_VARIABLE` | M3 | **不建议**。可能破坏局部值的其他使用者和依赖它的注入。优先修改具体调用参数或表达式 |
| `TUFF_MODIFY_CONSTANT` | M3 | **不建议**按裸常量全函数替换。其他 Mod 可能依赖原值，C++ 还存在后缀、类型提升和常量求值差异。优先修改具名规则 |
| `TUFF_REDIRECT` | M3 | **不建议**。接管整个操作会令原调用消失，与同点重定向、包装和参数变换冲突。优先用 `WRAP_OPERATION` |
| `TUFF_OVERWRITE` | 研究 | **不建议**。整函数覆盖会删除内部注入点，默认与该函数其他改写互斥。优先用返回值变换或包装 |
| `TUFF_ACCESSOR` / `TUFF_INVOKER` | 研究 | 优先只读、具名访问。**不建议**全局放开 private、改 const 或绕开同步 setter |
| 新增字段、换基类、换字段类型 | 研究 | **不建议**作为通用扩展手段。影响布局、构造、ODR、存档、其他 Mod 和外部二进制。优先选择组合与宿主侧存储 |

## 5. 多 Mod 组合示例

同一调用点有 A 和 B 两个包装。约定 A 排在 B 之前，则 A 是外层。

```text
before A → before B
    → condition A && condition B
        → wrap A 进入 → wrap B 进入 → 原操作 → wrap B 退出 → wrap A 退出
    → after B → after A
```

上图为正常执行顺序。条件拒绝时仅执行已到达的前置观察与条件，跳过包装和成功后的通知；异常不当作成功。取消外围函数时不触发原函数正常返回值修饰链，使用显式取消值。多条返回值修饰按 A → B 处理前一条的结果，不能各自重新执行原表达式。

- 拓扑排序先满足依赖和显式 `before/after`，同级用稳定的 Mod ID 与注入 ID 排序。循环依赖报最短可定位的冲突链。不能用优先级强行消掉独占冲突。
- 同一原始节点共用一个生成器。不同节点的嵌套改写，只有已实现父子组合规则时才能进入构建。首版拒绝一切未定义的重叠。
- 如 A 包装查询、B 重定向查询，默认构建失败。诊断列出两个 ID、源码跨度、处理器位置、冲突原因和推荐写法。不得以警告后跳过某个 Mod 作为默认解决方案。
- AST 能发现结构冲突，不能证明语义兼容。例如允许部分堆叠时即使两个注入位置互不重叠，也可能被区段索引过滤。参见[规则与优化](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/plugins-and-mods-plan.md#34-规则与优化的联动)。
