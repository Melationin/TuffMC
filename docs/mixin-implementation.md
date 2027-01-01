# TUFF Mixin 构建与 AST 变换计划

[只读规划器](mixin-plan.md)已经支持清单和 C++ 声明解析、目标选择、注入排序及结构冲突检查。[单点变换与生产编译链初验](mixin-pilot.md)仍是独立实验。对应[语法草案](mixin-syntax.md)和[动态插件设计](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/dynamic-plugins.md)。[可选源码生成器](mixin-plan.md#编译两个示例-mod)已接入 CMake，支持入口、语句观察、同步包装、标量返回修饰及提前退出。动态插件接口仍为设计。下列目标按依赖先后推进。

## 1. 参考实现与取舍

已按发布标签读取源码。比较对象是 Java 字节码注入器的选择、组合与校验逻辑。C++ 首版不模拟 JVM 操作数栈、字节码偏移或局部变量槽号。

| 核对位置 | 可借鉴的机制 | TUFF 的约束 |
| --- | --- | --- |
| Mixin 0.8.7 [MixinApplicatorStandard](https://github.com/SpongePowered/Mixin/blob/4053421aa10aaac6127d969028a29c94fe3054f6/src/main/java/org/spongepowered/asm/mixin/transformer/MixinApplicatorStandard.java#L99-L121) | 分开准备和应用注入 | 在同一原始 AST 上先收集全部位置，统一检查冲突后才生成源码 |
| [InjectionInfo](https://github.com/SpongePowered/Mixin/blob/4053421aa10aaac6127d969028a29c94fe3054f6/src/main/java/org/spongepowered/asm/mixin/injection/struct/InjectionInfo.java#L516-L539) | 检查实际注入次数，区分调试期望值和上下限 | 首版精确命中数对所有构建模式生效。分别记录原始匹配、去重、选中、实际写入数 |
| [CallbackInjector](https://github.com/SpongePowered/Mixin/blob/4053421aa10aaac6127d969028a29c94fe3054f6/src/main/java/org/spongepowered/asm/mixin/injection/callback/CallbackInjector.java#L523-L536) | 调用处理器后再判断是否取消 | 取消只能生成外围函数内的真正 return，不能误从生成的 lambda 返回 |
| [RedirectInjector](https://github.com/SpongePowered/Mixin/blob/4053421aa10aaac6127d969028a29c94fe3054f6/src/main/java/org/spongepowered/asm/mixin/injection/invoke/RedirectInjector.java#L266-L291) | 同点重定向可能按优先级跳过其中一方 | TUFF 默认构建失败并给出两方定位。**不建议**使用独占重定向 |
| MixinExtras 0.5.5 [WrapOperationInjector](https://github.com/LlamaLad7/MixinExtras/blob/b78912113b5b037dfd27d4b651231fd6895243bb/src/main/java/com/llamalad7/mixinextras/injector/wrapoperation/WrapOperationInjector.java#L64-L107) | 保留包装链，区分原始和当前操作 | 单一生成器包装原始表达式，保留实参求值与访问上下文。首版只支持无参数 continuation |
| [WrapMethodApplicatorExtension](https://github.com/LlamaLad7/MixinExtras/blob/b78912113b5b037dfd27d4b651231fd6895243bb/src/main/java/com/llamalad7/mixinextras/injector/wrapmethod/WrapMethodApplicatorExtension.java#L14-L41) | 收集包装，最后统一应用 | 整方法变换晚于单点包装，先验证递归、自身地址、异常和返回对象 |
| [ModifyExpressionValueInjector](https://github.com/LlamaLad7/MixinExtras/blob/b78912113b5b037dfd27d4b651231fd6895243bb/src/main/java/com/llamalad7/mixinextras/injector/ModifyExpressionValueInjector.java#L25-L91) 与 [WrapWithConditionInjector](https://github.com/LlamaLad7/MixinExtras/blob/b78912113b5b037dfd27d4b651231fd6895243bb/src/main/java/com/llamalad7/mixinextras/injector/WrapWithConditionInjector.java#L22-L47) | 区分修改值和跳过操作 | 修改值保留类型与求值点，条件跳过仅支持完整 void 调用。不可为被跳过的非 void 调用凭空制造返回值 |

## 2. 技术选择

优先试验独立的 [Clang LibTooling](https://clang.llvm.org/docs/LibTooling.html) 程序。用 [AST Matchers](https://clang.llvm.org/docs/LibASTMatchers.html) 粗筛，用声明身份和词法遍历精确绑定，再按 [Clang Transformer](https://clang.llvm.org/docs/ClangTransformerTutorial.html) 的方式在源码区间生成编辑。重新解析生成文件并交给原目标编译器。首版只选一套已验证的 Clang 与标准库组合，固定工具链版本。

| 方案 | 能解决的问题 | 首版结论 |
| --- | --- | --- |
| Clang AST 定位，生成 C++ 源文件 | 保留可读改写结果和源码行映射，可在不同后端验证 | 主路线。必须处理编译参数、头文件、宏和语义复验 |
| 直接改 Clang 内存 AST | 可以接触声明、类型及表达式节点 | 暂缓。修改后还要维护声明上下文、语义分析和模板实例状态，强绑定 Clang 版本 |
| LLVM IR Pass | 适合后端分析或性能插桩 | 不承担作者语法匹配。内联、优化和降级会丢失源码边界 |
| 文本搜索替换 | 简单插入文件头 | 不用于目标定位。无法可靠区分重载、局部类、字符串或宏 |
| 运行时二进制 Hook | 修改少量已生成符号 | 不纳入本方案。无法提供稳定的模板和内联调用点 |

### 2.1 只读验证记录

基线 `f66071381bd232690cecae7f6cb3c18b213f2846`，分支前两项提交仅改文档。Windows Clang 19.1.7、C++20，按 CMake 的 `tuff_core` 预编译头清单在临时目录重建文本前置头，带上 include、src、vendor、vendor/lz4、生成头目录和默认高度、索引宏。执行 `-fsyntax-only` 配合 `-Xclang -ast-dump`、`-ast-dump-filter` 以及 `clang-query`。未修改被分析的源文件。

| 实际位置 | 观察结果 | 设计影响 |
| --- | --- | --- |
| [item_entity.cpp](../src/world/entity/item/item_entity.cpp#L299) | 有头文件声明和源码定义，限定方法体和被调声明的查询恰好命中 1 次，范围 303–307；实参内有一个 lambda | 只处理定义。原地保留 lambda 的函数指针转换和私有访问。其内部 `tryToMerge` 不属于外层方法的直接调用 |
| [primed_tnt.cpp](../src/world/entity/item/primed_tnt.cpp#L61) | `WorldPrimedTntHooks` 是局部类，其 `explode()` 定义在 77–98 行，内部第 92 行有 `world.explode` | `PrimedTnt::explode` 应报未匹配。搜索 `PrimedTnt::tick` 的直接调用也不应跨局部类命中 |
| [player_game_mode.cpp](../src/world/entity/player_game_mode.cpp#L420) | 定义为 `tuff::ServerPlayerGameMode::tryDestroyBlock`，本次观察到 6 个显式返回。`isBeehive` 在权限和工具检查之后 | 函数返回修饰必须覆盖早退。插件保护需要定位副作用之前的语句，而非最后一个返回点 |
| [server_main.cpp](../src/network/server_main.cpp#L5947) | 源码检查显示有暂停分支、`worldSet->tick` 和 `world.tick` 两个互斥入口 | 插件管理队列不能只绑定某个维度或仅绑定非暂停分支。需另找覆盖全部状态且每轮只执行一次的安全边界 |

用于第一个目标的实际查询如下。该查询只证明可找到候选。生产工具还必须校验最近的词法函数、签名、文件范围和类型。

```text
match cxxMemberCallExpr(callee(cxxMethodDecl(hasName("::tuff::EntitySectionManager::visitItemMergeCandidates"))),hasAncestor(cxxMethodDecl(hasName("::tuff::ItemEntity::mergeWithNeighbours"),isDefinition()))).bind("site")
```

可在未来的受支持 Clang 分析构建中用下面的命令复核定位。假设在仓库根目录执行，`build-analysis` 中的编译数据库已经按下一节的规则处理 PCH 和生成头。以下是建议的复核入口，本次临时实验使用了显式的编译参数。

```bash
clang-query -p build-analysis src/world/entity/item/item_entity.cpp \
  -c='match cxxMemberCallExpr(callee(cxxMethodDecl(hasName("::tuff::EntitySectionManager::visitItemMergeCandidates"))),hasAncestor(cxxMethodDecl(hasName("::tuff::ItemEntity::mergeWithNeighbours"),isDefinition()))).bind("site")'
```

**环境限制**：本机 Windows STL 14.51 要求 Clang 20 以上。Clang 19 首次解析报 STL1000。为观察节点形态，诊断运行临时定义了 `_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH`，还看到 `no_unique_address` 被忽略的警告。这不是可发布的编译配置。正式原型必须选用受支持的工具链，禁止自动屏蔽错误、使用恢复 AST 或据此承诺 ABI 一致。该轮只做了定位。后续的[单点变换实验](mixin-pilot.md)使用 GCC 配套的标准库，独立验证了 Linux 服务端和 Windows 目标文件。

## 3. 从清单到构建

### 3.1 配置和编译数据库

1. 构建前端先读取清单，确定依赖、宿主、优化宏和原始源码版本。无 Mod 直接执行当前 CMake 流程。选择 Mod 时，首版支持单配置 Ninja。
2. 独立的分析构建目录配置原始源树，生成 `tuff/optimization_controls.hpp` 和 [compile_commands.json](https://clang.llvm.org/docs/JSONCompilationDatabase.html)。禁止让生成文件反过来成为原始分析输入。按目标、配置、源路径选择命令，不能默认拿同文件的第一条记录。
3. 记录编译器、工作目录、标准、目标三元组、系统头、包含顺序、强制包含、定义、异常和 ABI 参数。展开响应文件，移除输出、依赖生成、编译缓存启动器和链接参数。无法转换的语义参数必须中止。不能拿 GCC 的二进制 PCH 给 Clang 读取。
4. 当前 TUFF 某些专用头依赖前置声明环境。分析时按相同次序展开文本 PCH 头，不得简单移除 `-include`。验证生成文件时使用最终构建的实际 PCH。首版禁止 Unity 并给出原因，后续单独验证批量编译。
5. 将 Mod 辅助源码与注入处理器放入目标私有构建范围，保留用户 CMake 原有目标关系。生成的源映射须替代原 TU，不能与之同时链接。首版只改 .cpp。保持原文件相对 include 搜索、逻辑路径和诊断映射，检查 `__FILE__`、`__LINE__`、`source_location` 的差异，无法保真的目标拒绝。
6. 构建缓存键包含工具版本、依赖闭包、清单和顺序、原始文件及传递头、预处理配置和影响结果的编译参数。使用 depfile 跟踪间接依赖。构建输出放在独立目录，成功后原子发布，失败保留上一次产物和诊断。只有报告与当前输入匹配时才能使用缓存。

### 3.2 读取作者语法

- 分析模式下将标记宏展开为 Clang 注解，用预处理器回调记录原始 token 与来源，用 AST 确认注解实际挂载的类型、静态函数或函数模板。普通编译模式中这些标记展开为空。处理器本身参与正常的 C++ 类型检查。
- 元数据只接受固定的名字、字符串、整数和嵌套选择器。按 token 和括号层级解析，拒绝任意 C++ 执行或外部脚本求值。签名内含模板逗号时写入单个字符串。重复 ID、未知键、悬空注解直接报错。
- 处理器使用具名命名空间，生成头只引入当前翻译单元需要的定义。模板包装器必须在调用点可见，普通辅助函数可放入单独 .cpp。生成名按 Mod ID、注入 ID 和站点派生，检查与已有声明冲突。
- 包装器的 `auto&& next` 是 C++20 简写函数模板。第一版限制参数形式和函数体控制流，引擎类型由词法环境中的适配代码传入。模板诊断必须同时指向作者声明和目标调用点。

### 3.3 定位与中间表示

以 Clang 的规范声明判等。每个 AST 内用 canonical declaration，跨翻译单元报告可以使用 USR、规范化签名与源码身份，不能持久化 AST 节点地址。保留原始类型拼写供用户定位。

```text
Site
  target, configuration, source_digest
  enclosing_declaration, lexical_owner, callee_declaration
  original_file, begin_byte, end_byte_exclusive
  node_kind, original_type, value_category, context
  enclosing_statement, control_flow_constraints
  ordered_handlers, required_invariants
```

- 候选定位先从函数定义出发，遇到 lambda、局部类和嵌套函数体停下。要区分调用表达式本身和作为实参传入的 lambda。排除编译器合成节点、默认参数和未实例化依赖表达式。
- 将 token 范围通过 `SourceManager` 与 `Lexer::makeFileCharRange` 转为单文件字节区间。校验文件归属、UTF-8 字节、CRLF、末尾分号、注释与源文件摘要。宏定义和宏实参展开、系统头、跨文件范围以及无效范围首版全部拒绝。
- 以词法声明、节点角色和源码范围去重。相同范围解析到不同语义时冲突。选择器命中数量、模板实例数和实际写入次数分别统计。
- 所有 Mod 都对原始代码求解。用区间树检查交叠，以调用点为单位合并处理器，再用 `clang::tooling::Replacements` 生成互不重叠的最终编辑。生成前后都校验摘要。未选中的代码不做全文件格式化。

## 4. 改写规则与可行性

### 4.1 M1 的最小闭环

只接受普通 .cpp 函数定义和明确边界的语句。第一个切片包装 [`visitItemMergeCandidates`](../src/world/entity/item/item_entity.cpp#L303)，生成效果示意如下。原调用连同实参内的 lambda 整体保留，不能重新拼装每个参数。

```cpp
::example::merge_stats::MergeStats::countQueries(*this, world, [&]() -> void {
    world.entitySectionManager().visitItemMergeCandidates(
        *this, box, [](ItemEntity& source, ItemEntity& other, World& level) {
            source.tryToMerge(level, other);
            return !source.isRemoved();
        });
});
```

两个包装时，外层 continuation 包含内层处理器调用，最里层才放原语句。生成器不添加 `std::function`、堆分配或运行时查表。能否内联由最终编译器与实际机器码验证。首版仅接受调用本身是复合语句直接子语句的情况，拒绝标签、未加花括号的分支、跨边界跳转、协程、依赖原函数上下文的内建表达式及复杂临时对象。

| 变换 | 生成策略 | 重点风险 |
| --- | --- | --- |
| HEAD 观察 | 在普通函数体首条语句前调用，保留原作用域 | 函数 try block、构造析构、constexpr、协程、特殊调用约定首版拒绝 |
| BEFORE / AFTER | 在同一复合语句内插入相邻语句，原调用抛异常不触发 AFTER | 不能把短路右值、循环条件或条件运算符中的子表达式提到外部 |
| MODIFY_RETURN_VALUE | 只处理本函数拥有的显式标量返回。先按函数返回类型做原有转换，再把结果喂给有序处理器。限制到转换可证明一致的情形 | 不破坏 NRVO、悬空引用、隐式移动、列表初始化或 volatile 读取。复杂类型先禁止 |
| WRAP_OPERATION | 原地生成捕获引用的同步 lambda，保持被调表达式文本和动态派发 | 拒绝延长 next 生命周期、跨线程、隐式重复求值和未验证的临时量析构顺序 |

### 4.2 M2 的条件与表达式

- **可取消注入**。仅在控制流明确的完整语句边界生成回调和分支。非 void 函数必须提供类型正确的取消值。检查 RAII 析构、锁、手动清理、状态提交和调用者补偿。无法自动判定游戏副作用的点需要契约与场景测试。
- **读取局部**。按声明和词法可见性绑定，利用 CFG 核对所有入边都已初始化，检查同名遮蔽、生命周期结束和移动后读取。不确定就报错，不能按“第几个 int”猜测。
- **修改表达式或参数**。只在原表达式位置生成一个类型明确的适配调用。先支持无副作用的同类型标量 prvalue。保留短路、原有参数间的求值约束、重载和浮点舍入，不把多个实参拆成顺序临时变量。对引用、位域、折叠表达式、运算符重载、窄化转换等保守拒绝。
- **条件包装**。只接受无须结果的独立操作。条件为 false 时接收者和参数也不求值，必须在契约中写明。若参数包含必须保留的副作用则拒绝。**不建议**用条件跳过其他 Mod 的必经逻辑。

### 4.3 M3 和研究项

整函数包装需要处理递归、函数身份、虚调用、返回值优化和异常规格。私有成员访问优先使用作用域内生成的窄适配函数，不能通过宏全局改写访问控制。针对函数模板或公共头的变换，必须先建立跨翻译单元一致的源映射、实例去重、PCH 重建和 ODR 校验。仅在一种宿主生效的变换不得污染另一种宿主。改类布局或继承需要独立设计评审。

**不建议**优先实现整函数覆盖、调用重定向、变量覆写和宽泛常量替换。这些能力最容易使其他注入点丢失或改变其行为。完整的替代写法和冲突处理见[注入器表](mixin-syntax.md#4-注入器与兼容性)。

### 4.4 复验与诊断

每次变换后再次解析生成 TU，核对原被调声明、重载、值类别、返回类型、实参数量与调用次数。对包装要按源映射识别新的 lambda 作用域，不可把生成的辅助调用误计为重复命中。最终编译器仍须真实编译、链接和执行测试。静态检查只能证明部分性质。

| 拟议诊断 | 触发条件 | 必须给作者的信息 |
| --- | --- | --- |
| `MX101` | 目标签名不存在或有多个候选 | 目标产物、规范签名、近似声明、词法所有者 |
| `MX102` | 数量不符 | Mod ID、原始与去重命中数、源码位置、预期范围 |
| `MX201` | 不能安全改写 | 宏展开、模板、临时量、未支持控制流等具体原因 |
| `MX301` | 独占或区间冲突 | 双方处理器 ID、区间、排序关系与可组合的替代方案 |
| `MX302` | 优化前提或宿主能力冲突 | 受影响的宏、能力、声明来源和建议配置 |
| `MX401` | 生成后语义复验失败 | 原始声明与新绑定、差异片段、构建参数及原文件位置 |

预期保留三类可审阅结果：定位清单、按调用点排序的变换报告、生成源码与最小差异。建议提供 `plan`、`explain`、`build` 三个子命令。定位失败也要输出报告。首版不自动忽略失败注入，不改用户的优化宏缓存。

## 5. 实施顺序

每个阶段独立提交。阶段通过后再扩展能力，不能以本次只读定位实验代替下表验收。

| 阶段 | 最小交付 | 必须通过的验收 |
| --- | --- | --- |
| M0.1 工具链 | 可独立安装的分析工具、真实编译数据库、固定版本的 Clang 开发库 | 无 Mod 构建不新增依赖。带 Mod 分析环境能无错误解析三个样本，记录 PCH、目标 ABI 和差异，Windows 与 Linux 分别验证 |
| M0.2 只读加载 | 清单、依赖图、处理器宏、定义与调用定位、只读报告 | 合并查询唯一命中，错误签名和重复目标失败，TNT 局部类不能误命中，乱序输入报告一致 |
| M1.1 第一个变换 | 只支持完整 void 调用的 WRAP_OPERATION，原生编译一个计数 Mod | 每次查询只发生一次，调用前后计数一致，测试原源码不变。移除后重新构建回到纯版 |
| M1.2 组合 | 第二个包装、HEAD、语句观察、标量返回修饰 | 验证 A/B 嵌套顺序、异常路径、正常和提前返回、冲突报错、生成后绑定检查 |
| M1.3 工程化 | 增量依赖、源码映射、配置隔离、变换报告与缓存 | 更改处理器或引擎头文件只重编必要目标，清缓存与增量结果行为一致。覆盖索引 ON/OFF、构建失败与上次产物保留 |
| M2.1 插件加载器所需最小语法 | 只读局部捕获、可取消回调、辅助源文件与平台链接依赖 | 在权限检查之后、创造掉落之前安全取消一次玩家挖掘，回包正确。先用测试处理器验证，无需先实现整个插件平台 |
| P1 首个官方 Mod | 将 C++ PluginLoader 的辅助实现和注入打包 | 在开服后加载插件，运行命令与领地事件。禁用后无残留，暂停和多维度不丢管理请求。无加载器的离线模拟器不含插件依赖 |
| M2.2 及以后 | 参数、表达式和条件修改，后续再讨论整方法、共享局部、模板和访问器 | 每项都有组合矩阵、负例与性能测试。无明确用例的高风险能力暂缓 |

## 6. 验收样本

- **语法微测**：同名重载、命名空间、const/ref 限定、声明与定义、别名、局部类、嵌套 lambda、宏、模板、CRLF、非 ASCII 注释、条件编译、重叠编辑和两个 Mod 的不同发现顺序。
- **C++ 语义**：接收者和实参带计数副作用、左值引用、临时对象析构轨迹、异常、短路、递归、未加花括号的分支、虚派发及不可复制返回值。不支持的项目必须有可复核的拒绝诊断。
- **游戏行为**：运行实际 `tuff_server`。E6 需要 2048 × 63 件、位置、年龄、速度相同。计数 Mod 记录查询入口和候选访问两个不同口径。另测 30+20+20、等量方向、跨段、上限 98、漏斗部分吸取。原版行为断言与改变规则后的断言分开。
- **插件兼容**：测试权限拒绝、已取消、真实破坏、创造蜂箱与潜影盒、陶罐、客户端预测、暂停、跨维度和停服。模拟其他 Mod 覆盖必要站点，加载器必须在构建或启用前给出明确失败。
- **性能**：比较无 Mod、空包装、带计数包装和仅加载器。分别测构建时间、内存、二进制大小、启动时间、MSPT、三刻合并窗口，以及未订阅时的事件开销。不要把三刻合计当作单刻峰值。沿用同机交替、每进程五轮取末两轮；构建和计时分时执行。
- **交付**：全量 CTest，真实入口复测，保留版本、命令、产物哈希和清单。没有 Java 差分的场景只声称 TUFF 内部回归通过。开发构建和生产构建应遵守相同的必需注入命中条件。
