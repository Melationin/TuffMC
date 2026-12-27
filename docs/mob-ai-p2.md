# 26.1 生物 AI 的 6 项 P2 与实体浮点审查

基线 `81a24cf`，修复提交 `4487ec32c90de1cadf795407ebf6c88ada7ff59c`。P2 编号沿用 `8b59107` 的 A–D 清单。原始审查后的 F01–F11 修复见下文。范围为 TUFF 完整世界，未构建 Viewer、Windows 或测吞吐量。

## 已落实的 P2

Java 路径默认从 `net/minecraft/world/entity/` 起算。下文 TUFF 的 `ai/`、`mob/` 从 `src/world/entity/` 起算，`sim/` 从 `include/tuff/simulation/` 起算。行号以本轮版本为准。

| 编号 | Java 26.1 依据 | TUFF 变更和实际检查 |
|---|---|---|
| A06 | `ai/goal/target/NearestAttackableTargetGoal.java:63–75`、`server/level/ServerEntityGetter.java:72–94` | `ai/goal/target_goals.cpp:251–309` 用观察者眼部到候选脚部的距离排序，保留范围和可见性筛选。C++ 覆盖玩家及村民，双端僵尸选高处村民。 |
| C12 | `monster/Creeper.java:64–69`、`ai/goal/GoalSelector.java:67–96` | `mob/monster.cpp:793–802` 分开注册同优先级的豹猫、猫避让。首个成功的目标占用 MOVE。C++ 验证 5 格豹猫和 3 格猫并存，以及仅有猫。 |
| C14 | `monster/EnderMan.java:492–527` | `mob/overworld_monsters.cpp:132–189` 初选保留完整检查。待激怒期间仅重用注视或愤怒且非间接乘客的谓词，保留注视自身的视线判定。C++ 验证愤怒目标移出范围后继续、解除愤怒后中止。没有套用 A06 的眼高排序，原版此处使用脚部重载。 |
| C15 | `monster/Endermite.java:40–48`、`ai/goal/ClimbOnTopOfPowderSnowGoal.java:12–42` | `mob/end_mobs.cpp:25–46,769–774` 注册同优先级 JUMP 目标。检查本刻或上刻细雪、实体标签、上方细雪或空碰撞形状。C++ 检查跳跃请求和顶盖，双端核对爬出。 |
| D09 | `monster/Ghast.java:393–399,423–487` | `mob/nether_mobs.cpp:311–337` 使用实体随机源，XYZ 各取 [-16,16)，普通恶魂允许非空气目标。保留活动范围、64 次失败后额外抽样和高度图回折，真实飞行路径仍由 244–284 行检查。C++ 对 256 组三轴抽样逐一在目标格放石头，并检查有家园限制时向上回退被反射。批量写入后显式初始化高度图且确认高度 64。 |
| D14 | `raid/Raid.java:306,371–395` | `src/world/level/raid.cpp:702,752–756` 胜利计时读清理、刷波前的存活数。C++ 简单难度加额外波，最后一波生成当刻仍有袭击者，计数已为 1。下一刻前清场，此后第 40 GT 胜利。 |

WSL2 Ubuntu GCC 13.3、Release -O3、jemalloc，Ninja 增量构建。测试程序 -O0 且启用断言，链接优化后的核心。新增 `tests/mob_ai_p2_tests.cpp` 并在 CMake 登记，扩展 `tests/illagers_and_raid_tests.cpp`。定向 9/9，全套 CTest 199/199，30.70 秒。

双端实测使用新建独立世界、午夜、随机刻 0，石头平台 Y=63。原版 Zulu JDK 26.0.2、26.1 官方服务端，TUFF 用 `tuff_server --no-worldgen`。通过控制台冻结、召唤、单步和选择器检查。Java 强加载，TUFF 本地无世界生成，未同步实体 ID、随机流或自然世界。

- 僵尸位于 (8.5,64,8.5)，移动速度 0。无 AI 村民位于 (13.5,64,8.5) 和 (3.5,65,8.5)。GT 7 和 45 均选高处村民。
- 末影螨在 Y=64.1 的细雪内。原版无遮挡时 GT 7、45 的 Y 为 65.27679999291898、65，石顶时均为 64。TUFF 两次只有无遮挡者与 Y=65 起的检测箱相交。控制台没有输出精确坐标，不能断言逐刻轨迹相同。
- C12、C14、D09、D14 本轮为源码和 C++ 回归，未做真实双端复演。A06 的玩家分支也只跑了 C++。

## F01–F11 修复复核

代码 `8064c7a` 和 `710f8a4`，基线 `a9d54ff`。按下方原始审查编号修复。测试为 WSL2 GCC 13.3 Release -O3、jemalloc，Java 为官方 26.1 与 Zulu 26.0.2。未推送、未测 Windows 或 Viewer，未测运行速度。

### 双端单步结果

在两个新建的测试世界中冻结时间、关闭随机刻、清空测试区 Y=64–72，再按同一组指令放平台、墙和水。TUFF 使用 `tuff_server --no-worldgen`，Java 使用平坦世界。TUFF 结果为位置选择器命中值，容差沿用下表后的原始记录。

| 项目 | 原版 26.1 | 修复版 TUFF |
|---|---:|---:|
| F01 微移，vx=0.0004，GT 1 X | 9.8748 | 9.8748 |
| F01 对照，vx=0.0003，GT 1 X | 9.875 | 9.875 |
| F02 贴墙后拆墙，GT 2 X | 9.875 | 9.875 |
| F03 慢速着地物品，GT 1 到达 X=18.50316227764 | 4/4 | 4/4 |
| F04 水中 GT 1 Y | 65.059999999 | 65.059999999 |
| F05 空中 GT 2 X | 14.480000019073486 | 14.480000019073486 |

**更正 F03 的旧测量。** `src/network/server_main.cpp:2525–2533` 在无世界生成模式下默认铺设 Y=64 的平滑石。上轮只在 Y=63 铺地，导致 TUFF 的物品初始嵌在方块内，挤出逻辑先将横向速度乘以 0.75。上轮服务端 F03 不能作为阈值差异的独立证据。独立 C++ 无遮挡样本按四个相位各跑一次，旧版 1/4 移动，新版 4/4 移动。低于阈值的对照仍只在余数为 0 时移动。清空平台后亦复核 A06、C15，GT 7 和 45 双端均选高处村民，只有敞开上方的末影螨命中上方检测箱。

### 代码与回归覆盖

- F01、F02 和 F10 在共享移动内核恢复平方长度差、`!Mth.equal` 的严格比较和 float 常量提升。碰撞轴裁剪的双精度 1e-7 保持原值。C++ 验证阈值两侧及等号、活塞累积余量。台阶扫描下扩只核对源码和现有回归，未构造原版触发点。
- F03–F05 在共享物品内核及完整、轻量宿主修复慢速判断、浮力、入水与熔岩阈值、水平摩擦。竖直阻力和 TNT、下落方块保留双精度。投掷器两次抛物预测按同一原版公式计算，保留 1e-12 断言。
- F06 生物水中和浅熔岩竖直衰减改用 0.8F，飞行阻力用 0.91F。恶魂和悦灵初速 0.00329670325 在空中单步后均为 0.0030000000439594837，不再被 0.003 阈值截断。悦灵空中使用当前控制速度。飞行控制器允许飞行速度为零。未重跑完整自然回拾。
- F07、F08 普通、平滑游泳和飞行控制器复用现有 Mth 角度函数和查表，恶魂按原版先转 float 再乘。横移边界现在探测 Z=6，前进输入保持 0.8。16,640 组方向调用 TUFF 的实际 MoveControl 和 FlyingMoveControl，与 Java Mth 加原版转向公式对照，地面偏航、飞行偏航、飞行俯仰均 0 项数值不同。输入为水平整数网格 [-64,64]² 去掉原点，高度差 1，初始偏航和俯仰均 0。游泳和恶魂按单个已知值回归。
- F09 冲刺跳跃和投物主方向用 Mth 查表，定向投物的随机扰动保留 double 三角函数。随机数来自实体并按 Java 顺序求值。种子 91、偏航 30°、俯仰 17° 的连续散落和定向投物速度与 Java 公式吻合，定向 XZ 容差 1e-14。更换随机源会改变后续随机序列。
- F11 初始搜索预算使用基础值 double，属性变化和路径要求刷新使用有效值 float。预算转整数遵循 Java 截断和饱和语义。C++ 导航实例的跟随范围设为 15.9999999 时初始为 255，刷新为 256，调整为 20.5 后为 328。未证明自然路线会改变。
- F06–F11 以源码、Java 数值参照和 C++ 回归为主，不代表完整双端长期轨迹。新增 `entity_precision`，定向 9/9，全套 CTest 200/200。

## 浮点与相邻逻辑差异清单（修复前记录）

下列优先级独立于旧 AI 清单。P0 为已能在双端改变移动分支的通用问题，P1 为局部移动分支、速度或控制器差异，P2 为较窄边界或尚无实际路径分歧。构造输入用于证明可达性，不能据此估计自然发生率。所有案例在本次修复后测量。

### 双端服务端可复现

| 建议 | Java → TUFF | 最小输入与结果 |
|---|---|---|
| P0 · F01 微移公式 | `Entity.java:752–770` → `sim/entity_motion.hpp:47–49,81–88` | 原版比较请求长度平方减实际长度平方，TUFF 比较差向量长度平方。无重力石头掉落物中心 X=9.8748，墙从 X=10 开始，vx=0.0004，余量约 0.0002。GT 1 两式为 1.2e-7 与 4e-8，分处 1e-7 两侧。原版停在 9.8748，TUFF 到 9.875。vx=0.0003 的对照两端都到墙边。属代数式差异，单改精度无效。 |
| P0 · F02 水平碰撞标记 | `Entity.java:774–783`、`util/Mth.java:157–163` → `sim/entity_motion.hpp:53,89–105` | 原版对有限数相当于绝对差 ≥ double(1e-5F)，TUFF 为 > 1e-5。X=9.875 贴墙，vx=1e-5，GT 1 原版清零，TUFF C++ 留下 9.8e-6。移走墙后 GT 2 双端 X 分别为 9.875、9.8750098。需同时核对等号与常量提升。 |
| P1 · F03 掉落物慢速跳刻 | `item/ItemEntity.java:144–147` → `sim/simple_entity_kernels.hpp:189–199` | 已着地，vx=0.00316227764，平方落在 double(1e-5F) 和 1e-5 之间。旧双端测量受默认平台干扰，已撤回该项对照，详见上面的 F03 更正。独立 C++ 按 (tickCount+id)%4 枚举，只有余数 0 移动。跳刻还会跳过本次位移通知，未测漏斗后果。 |
| P1 · F04 物品浮力 | `item/ItemEntity.java:127–130,192–202` → `src/world/entity/item/item_entity.cpp:346–350`、`sim/simple_entity_kernels.hpp:35–39,179–182` | 静水中心 Y=65、vy=0.059999999。原版 0.06F 已小于该值，TUFF 的 0.06 仍大于它。GT 1 原版 Y=65.059999999，TUFF 命中 65.060499999 附近，多约 0.0005 格。0.1F、0.99F、0.95F、5e-4F 也被写成 double，仅确认源码。 |
| P1 · F05 物品水平阻力 | `item/ItemEntity.java:149–154` → `sim/simple_entity_kernels.hpp:20,202–206` | 原版 XZ 使用 float 乘积，Y 使用 double。TUFF 三轴用 double。空中 X=12.5、vx=1、无重力，GT 2 原版 14.480000019073486，TUFF 14.48。已证数值差，未证改变收集。地面摩擦只查源码。不要全局更改 0.98，`item/PrimedTnt.java:103` 和 `item/FallingBlockEntity.java:241` 原本就用 double。 |

TUFF 坐标由 `execute positioned ... if entity ... distance` 检查，微移容差 5e-5、拆墙 1e-7、慢速与浮力 1e-5、阻力 4e-9。微移与贴墙另有 C++ 精确值。双端都使用 `tick step`。未用列表 NBT 匹配判定速度清零，因为列表匹配不能证明三个分量分别为零。

### 独立探针和源码审查

| 建议 | Java → TUFF | 证据与限制 |
|---|---|---|
| P1 · F06 飞行与水中阻力 | `animal/allay/Allay.java:150–152`、`monster/Ghast.java` 的 travel、`LivingEntity.java:2402–2419,2483,2492,2984–3003` → `mob/allay.cpp:738–752`、`mob/nether_mobs.cpp:657–669`、`src/world/entity/living_entity.cpp:2463–2469,2884,2894` | 字节码的 0.91F、0.8F 提升为 0.9100000262260437、0.800000011920929。TUFF 直接使用 0.91、0.8。Java Vec3 与 TUFF 两种生物真实 travel 零输入，初速 Y=0.010000000298023226，结果为 0.009100000533461581 与 0.009100000271201137。若 X 初速为 0.00329670325，衰减后分别为 0.0030000000439594837、0.0029999999575，下一次 0.003 过滤会分叉。未双端跑完整 AI。悦灵还存在 getSpeed 与 FlyingSpeed 属性输入源区别，不能将自主飞行偏差全部归给浮点。 |
| P1 · F07 横移判定和俯仰 | `ai/control/MoveControl.java:59–76,116–126`、`SmoothSwimmingMoveControl.java:55–56` → `ai/control/move_control.cpp:34–57,122–130`、`smooth_swimming_move_control.cpp:61–66` | 原版 Mth 查表，TUFF 用 std 三角函数。偏航 30°、前移 0.8、速度属性 0.25、Z=6.975001，Java 算得 sin=0.4999723，探测 Z=6；TUFF 为 0.5，探测 Z=7。第 6 格有地板、第 7 格悬空，TUFF 实跑前移改为 1.0，探测第 6 格的对照保持 0.8。Java 仅算探测格，未实跑导航。游泳只核对表达式。 |
| P1 · F08 转角 | `ai/control/MoveControl.java:95`、`FlyingMoveControl.java:32,44`、`SmoothSwimmingMoveControl.java:41,50` → `ai/control/move_control.cpp:72–75`、`smooth_swimming_move_control.cpp:40–54,111–128` | 字节码使用 Mth.atan2 乘 57.2957763671875d 再转 float。TUFF 使用 std::atan2 乘 180.0 再除双精度 π。16,640 个方向中 14,137 个原始偏航不同，最大绝对差 0.00038147°。只替换角度换算仍有 7,300 个不同。实测为转向限幅和环绕前的结果，最终朝向可能重新重合。恶魂 `Ghast.java:190,198` 与 `mob/nether_mobs.cpp:360,367` 还需保留先转 float 再乘的不同顺序。 |
| P1 · F09 冲刺跳跃和投物 | `LivingEntity.java:2344–2351,3379–3395` → `src/world/entity/living_entity.cpp:2070–2088,2733–2734` | 30° 冲刺跳跃 X 冲量按原版查表约 −0.09999446，TUFF 实调为 −0.1。原版随机散落用 Mth，定向投出本体用 Mth、附加扰动用 Math 的 double 结果。TUFF 使用 std 的 float 重载。投出部分仅查源码，随机源也不同，不能直接解释悦灵回拾时刻。 |
| P2 · F10 活塞和上台阶 | `Entity.java:1055–1085,1105–1112` → `sim/entity_motion.hpp:16–44`、`sim/collision_kernel.hpp:365–374` | 1e-5F 提升后为 9.999999747378752e-6。单轴当刻已累积 0.5099900000001，再推 0.1，Java 公式保留 9.999999900034418e-6，TUFF 内核返回 0。未证普通活塞自然到达该输入。台阶下扩同类差异仅查源码，候选高度两端都转 float。 |
| P2 · F11 初始寻路预算 | `ai/navigation/PathNavigation.java:64,72–82` → `ai/navigation/path_navigation.cpp:15–34` | 原版构造时用基础值 double 乘 16 再 floor，TUFF 延迟初始化用当前属性先窄化到 float。无修饰且值为 15.9999999，公式分别为 255 和 256。后续刷新两端都用 float，时机和最小限制也不同，尚未证明多搜索一个节点或改变路线。 |

### 对照与构建

- 从官方 26.1 JAR 调用 Mth、Node、Vec3。枚举 X、Z 从 −64 到 64，排除原点，节点高度差 1。三角对照固定相同的原版偏航输入，避免把上游 yaw 偏差算两次。标准库 sin/cos 分别有 16,394、16,386 项数值不同。已有 `ai/control/rotation_math.hpp:12–47`、`LivingEntity::moveRelative` 引用的 minecraftSin/Cos 及 `ai/pathfinder/node.cpp:36–54` 对照分别为 0 项不同。只比较数值，未穷举有符号零、非有限输入和平台差异。
- `PathNavigation.java:252–258,296–298` 与 `ai/navigation/path_navigation.cpp:233–248,296–302` 的路径点距离和卡住阈值保留了相同 float 中间量。移动启停的 2.5000003e-7F 也一致。`world/phys/shapes/VoxelShape.java:237–274` 与 `sim/collision_kernel.hpp:19,42–70` 的轴裁剪都使用 1e-7 双精度容差。未证明全部形状或复杂求交顺序等价。
- 编译命令无 -ffast-math，GCC 默认 -ffp-contract=fast，但本次目标 x86-64、-mfma 禁用，反汇编 tuff_server 未找到融合乘加减指令。未测其他架构、-march=native、Clang 或 Windows。本次分歧可由源码中的算式、查表和精度解释。
- 建议先分开验证 F01 与 F02，再处理物品和生物各自的常量及控制器。保留明确使用 Math 的调用和各自的舍入顺序。本节保留初次审查时的判断，修复状态以上面的复核为准。
