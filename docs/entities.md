# TuffMC 实体、物理、AI 与刷怪

本文档概述 **TuffMC** 的实体系统设计、物理/活塞交互契约、生物 AI 与自然刷怪实现边界。源码均对照只读 26.1 Java 源码，验证边界见 [兼容性边界](compatibility.md)。

---

## 1. 刻顺序与实体生命周期

实体在 `World::tick()` 中位于 **方块事件之后、方块实体之前**，遵循 `EntityTickList` 语义：
- 按注册顺序建立本刻快照；刻内新增实体延后至下一刻推进；本刻被移除的实体跳过后续遍历。
- 仅在达到 `EntityTicking`（等级 ≤ 31）的区块内推进；未加载或非实体刻区块的实体保留但不刻。
- 位置语义统一为脚底中心（`Pos` / `Vec3`），AABB 水平对称、高度向上；落入 `minY - 64` 以下自动移除。

开启 [`TUFF_OPT_ITEM_MERGE_INDEX`](optimization-controls.md) 时，完整世界的区段在掉落物超过 10 个后的首次合并查询中建立索引。每种物品有两张按区段槽位排列的位图，分别记录全部堆和至多半满的堆。普通堆至少半满时只查询后者。上限超过 64 的堆仍查该物品的全部候选，防止部分转移后漏掉下一堆。区段压缩后按需重建，掉落物减至 10 个时释放。索引不持有实体引用，关闭后直接按区段的掉落物位图遍历。轻量宿主无需实现该索引。

已注册的掉落物在修改 `ItemEntity::item` 的种类、数量或组件后须调用 `syncDataFields()`，以同步区段索引和实体数据。整堆移除直接走 `discard()`。跨区段时由原有槽位解绑和绑定回调迁移。

掉落物按宿主原有顺序逐个尝试合并。每次只检查一次候选资格，并复用该候选的堆叠上限。所有者相同且两堆总数不超过候选上限时，才比较物品和组件。数量相等时保留候选，否则保留较大的一堆。接收方最多装到其上限与 64 中较小的值，取较长的拾取延迟和较小的年龄。部分转移后按剩余数量继续，发起方被移除时停止。见 26.1 `ItemEntity.java` 第 205–259 行和 `itemMergeCandidateOrder` 回归。

---

## 2. 物理碰撞与移动活塞交互

- **逐轴扫掠**：按 `Direction.axisStepOrder`（先 Y，再按水平位移绝对值选 X/Z），`collideAxis` 容差 `1e-7`，碰撞标记容差 `1e-5`；处理方块速度因子、史莱姆块落地反弹与 `stepOn`（含幽匿感测体与尖啸体踩踏触发）。
- **移动活塞扫掠**（`PistonMovingBlockEntity`）：先计算移动前后 AABB 并集扫掠受影响实体，经 `MoverType::Piston`（每轴 0.51/刻上限与 `NOCLIP` 豁免）推动；处理粘液块 `causeBounce`（速度设 ±1）、蜂蜜块水平粘性携带与回缩活塞基座挤出。
- **爆炸**（`World::explode`）：16³ 射线、0.3 步长抗性衰减、实体遮挡采样、伤害与击退、TNT 链式引信，并触发 `GameEventId::Explode`。
- **传送门与伤害**：接入火/灵魂火/岩浆点燃与伤害、掉落伤害与 `GameEventId::HitGround`、下界传送门 `entityInside` / 冷却 `300` 刻与已加载目的地的跨维传送。

---

## 3. 已建模实体族

- **非生物简单实体**：`ItemEntity`（合并、6000t 消失、防火、羊毛类减震 `dampensVibrations()`）、`ExperienceOrb`（玩家吸附与合并）、`PrimedTnt`、`FallingBlockEntity`、`AreaEffectCloud`。
- **载具与装饰**：`Minecart`（含箱子/漏斗/TNT/熔炉矿车与 4 种铁轨 `OldMinecartBehavior`）、`Boat` / 运输船 / 竹筏、`ArmorStand`、`ItemFrame` / 荧光物品展示框、`Painting`、`EndCrystal`。
- **投射物**：`Arrow` / 光灵箭、`Trident`、`Snowball`、`Egg`、`EnderPearl`（落地传送 + `GameEventId::Teleport`）、`ExperienceBottle`、`WindCharge`、`ThrownPotion`、火球与潜影弹，均已接入 `ProjectileShoot` / `ProjectileLand`。
- **生物与玩家**：
  - `LivingEntity`（属性系统、护甲/魔抗减伤、状态效果、不死图腾死亡保护、死亡战利品表与 `EntityDamage` / `EntityDie` 事件及 `wasExperienceConsumed` 幽匿催发体钩子）。
  - `ServerPlayer`（饥饿/饱和度、物品栏与装备槽、冷却、`WardenSpawnTracker` 与玩家空间网格 `PlayerSpatialGrid`）。
  - **寻路与 AI**：`PathFinder` / 地面/水上/爬墙导航、`GoalSelector` 与 `Brain` 行为树，覆盖**全量 88/88 种原版生物**（牲畜、主世界怪物/中立/水生生物、下界与末地生物、猪灵交易、村民作息/交易/八卦、试炼/苍白花园与 26.1 新生物、灾厄村民家族与 26.1 `Raid`/`Raids` 劫掠、`Warden`/`WitherBoss`/`ElderGuardian` 与 `EnderDragon` + `EndDragonFight` 龙战/4 水晶复活）。
- **实体持久化**：统一经 `tuff::codec` / `entity_codec` 编解码 26.1 NBT，未建模实体保留原始 NBT 无损注册入口。

---

## 4. 自然刷怪与自定义刷怪器

- 完整导入 26.1 `MobCategory` 8 分类全局上限（`max * spawnableChunkCount / 289`）、157 种实体类型刷怪元数据、生物群系 `spawners`/`spawn_costs` 与结构 `spawn_overrides`。
- 实现 `NaturalSpawner` 与常见自定义刷怪器（幻翼、巡逻队、流浪商人、猫等）及 `spawn_mobs` / `spawn_monsters` 游戏规则读取，由 `mob_spawning_*` / `natural_spawner` / `custom_spawner` CTest 覆盖。

---

## 5. 已知未实现（`// TODO`）

- 完整 `ServerLevel.tickPassenger` 载具骑乘物理、实体流体推流独立单测、爆炸对玩家击退与玩家完整服务端生存移动物理仍待补齐；`CreakingHeartBlockEntity` 仍为骨架（保留 `// TODO`）。
- 完整 26.1 `EntityEvent` 命名常量表（[entity_event.hpp](../include/tuff/world/entity/entity_event.hpp)，含全量 61 项 `EntityEvent.java` 常量 + 箭矢粒子 `0` 与 3 类发包路由范围）、全量 43 种 `EntityDataSerializer`（含 `Particles` ID 17 与 `LivingEntity` `DATA_EFFECT_PARTICLES`）及全部 7 项实体 `GameEvent`（`Step` / `Swim` / `Splash` / `Flap` / `ElytraGlide` / `InstrumentPlay` / `LightningStrike`）均已接线落地。

## 26.1 生物掉落与繁殖

- 高压苦力怕击杀时，以受害者为战利品上下文，查询当前世界的 `minecraft:charged_creeper/root`。同一只苦力怕第一次成功产出后停止再次判定。普通苦力怕、关闭 `mob_drops` 或没有匹配的战利品时不会产生额外头颅。
- 开启 `mob_drops` 时，动物完成繁殖会在亲本处生成一个价值 1–7 的经验球。嗅探兽先产生经验，再加入嗅探兽蛋掉落物。玩家繁殖统计与进度触发仍待补齐。
- C++ 回归覆盖多目标、无匹配目标、普通与高压苦力怕、游戏规则开关，以及牛、嗅探兽、青蛙和海龟的繁殖。原版 26.1 真服差分仅验证了骷髅头和牛繁殖经验样本。存档读写边界见 [storage.md](storage.md)。

## 26.1 载具交互与生物行为实测

对照依据为原版容器载具交互、村民和铁傀儡的生成判断、ZombieAttackTurtleEggGoal、RemoveBlockGoal、ServerLevel.sendBlockUpdated 与 PathNavigation。以下范围已用 26.1 独立服务端新世界和 TUFF 的 Session、World 入口验证。

- 载具交互使用生存模式。直接右键和潜行右键均可打开漏斗矿车 5 格、运输矿车 27 格。潜行打开箱船或箱筏 27 格、驯服的成年带箱骡子 17 格。冻结游戏刻后给空动力矿车加煤，煤从 2 变为 1，燃料从 0 变为 3600。原版通过 TCP 协议 775 收包，TUFF 经 Session 处理交互包，未覆盖图形客户端。
- 三位近期睡过的村民受到僵尸威胁。干地和单层水都成功召唤铁傀儡。原版在经过 111 刻时各观察到 1 只，TUFF 两类各 10 个种子均在前 100 刻成功。C++ 测试另检查深水和阻挡。未比较生成概率。
- 成年僵尸猪灵距蛋 8 格。经过 111 刻时原版 4 个玻璃隔间剩 4 颗，TUFF 的 4 个独立种子剩 3 颗。经过 312 刻均清空。随机序列和 AI 调度未逐刻对齐。
- 让猪从 (2.5,64,8.5) 单次导航至 (12.5,64,8.5)，移除随机目标干扰。GT 34 在 x=7、z=8 依次放两块石头，下方触发立即重算，上方触发延迟。两端 GT 55 重算并从 z=9 一侧绕行，GT 84 越过墙，GT 109 导航完成。原版使用 Java Agent 在内存中设置试验和采集路径，未改写服务端文件。完成以导航状态为准，未要求抵达目标中心。

## 26.1 生物 AI 的 14 项 P0 回归

从 `8b59107` 的 A–D 清单到 `60056b4`。以下路径以 `src/world/entity/` 为起点，头文件位于对应的 `include/tuff/world/entity/`。这些改动面向完整 World。表内每项都做了 26.1 源码对照并有 C++ 回归。标为“原版”的项目另有真实 Java 服务端观测。

| 编号 | 实现和边界 | 测试组及证据 |
| --- | --- | --- |
| A01 | `ai/brain/brain.cpp` 按非战斗条件检查三维距离、隐身修正、两格下限与视线。猪灵和僵尸疣猪兽读取攻击记忆豁免隐身修正。 | `villager_ai`，另有原版刷铁记录 |
| A02 | `mob/neutral_mob.cpp` 在读档后首个有世界的 AI 更新尝试恢复目标。目标被放弃后，单凭持久 UUID 不再重新锁敌和续期。 | `nether_mobs` 检查读档、丢目标与到期，另有原版玩家远离记录 |
| B01 | `mob/villager_ai.cpp` 收割走方块掉落表、blockDrops 与游戏事件。用收割前快照判断播种。工作台注视目标在行为超时后清除。 | `villager_ai` 检查成熟小麦、禁止掉落与下一刻补种 |
| B02 | 同文件逆序扫描物品栏，每类留 10 粒，共尝试至多 20 粒，逐次消耗，到 7 即停。8 级产出骨粉实体。农民能使用库存骨粉。 | `villager_ai`，另有原版堆肥记录 |
| B03 | `mob/allay.cpp` 以眼睛距目标小于 3 格判定，逐件投出，行为时长 20，拾取记忆写入 60。 | `wave1c_mobs`，另有原版音符盒投递与重新供货测试 |
| C01 | `mob/aquatic_mobs.hpp` 改为 Monster → Guardian → ElderGuardian。保留水下导航与生成检查，接受水流。注视同类、随机漫步、激光视线与伤害改用原版对应路径，玩家难度只折算一次。 | `overworld_mobs_o2`、`boss_and_warden`，另有原版两种守卫者水流记录 |
| C02 | 两种守卫者通过 `mob.cpp` 的水下呼吸标记和水中补气处理空气，脱离 WaterAnimal 的离水耗气。 | `overworld_mobs_o2` 与原版离水 400 GT |
| C03 | `mob/monster.cpp` 普通僵尸不装 FloatGoal。`mob.cpp` 补转换链中僵尸、尸壳的水下呼吸标记。 | `overworld_mobs_o1` 无水肺沉底并转换，另有原版水井记录。旧溺水测试以牛作对照 |
| C04 | `mob/golems.cpp` 主动索敌和推挤复用 Enemy 判定，保留苦力怕排除，推挤逐次抽取 1/20。 | `overworld_mobs_o3` 覆盖史莱姆、岩浆怪与苦力怕。原版另观察到静止小史莱姆消失 |
| C05 | `mob/monster.cpp` 溺尸空副手 3% 鹦鹉螺壳且保证掉落。自然或结构生成、成年、三叉戟、符合群系时抽取 50% 僵尸鹦鹉螺骑乘。 | `overworld_mobs_o1` 以完整 World 生成入口检查骑乘、装备和排除条件 |
| C06 | 同文件按困难难度、受伤目标、增援属性和生成规则尝试至多 50 个位置。成功后双方各扣 0.05。 | `overworld_mobs_o1` 覆盖无支撑、禁刷、难度、7 格边界、仇恨和永久修饰符 |
| D01 | `mob/piglin_ai.cpp` 成年猪灵非致死受击中断交易，已交付金锭不进背包，不抽交易品。 | `piglin_ai` 修正死亡返还金锭的旧断言 |
| D02 | 同文件仅被玩家攻击时设置 400 GT 禁止欣赏记忆。 | `piglin_ai` 验证非玩家攻击、剩余时间和到期清理 |
| D11 | `mob/illagers.cpp` 按跟踪范围找旗，要求可达路径，失败按旗帜实体 ID 缓存 600 GT，结束时释放目标。 | `illagers_and_raid` 覆盖改选、到期和正常拾旗 |

### 实测条件和剩余差异

WSL GCC 13.3、Release `-O3 -DNDEBUG`、jemalloc。全量 CTest 197/197，通过后对 9 个相关测试组各重复 5 次。Java 为未加模组的 26.1 服务端，SHA256 为 `98ab064389a8b34d48ac3d4c5ed858dd9433d0dfd1a12e1cbbda916448d92994`。TUFF 使用 World 和本地测试二进制。没有比较网络同步，也没有要求随机序列相同。

- 复用 A/B 审查的 Java 记录，重新运行 TUFF 探针。三个睡过的村民与偏移 (3, 0, 4) 的僵尸，GT 112、313 均仅正常组召唤。TUFF 两窗口各为正常 10/10、跟踪范围 4 时 0/10、隐身组 0/10。原版每种条件一个样本。普通愤怒下玩家远离到 64.2 格，20 GT 无目标，821 GT 已过期。全局愤怒开启时的原有差异仍在。
- 6 级堆肥桶装入 30 粒种子，到 7 时 TUFF 剩 26、原版样本剩 29。8 级取出时均为地上一份骨粉、背包零份。只核对停止条件和物品去向，未比较分布。
- 本轮新建 Java 世界，两个独立水道内的守卫者与远古守卫者均启用 AI，移动速度基值设为零，脚部水等级为 2。两端 GT 1、10 水平位移分别为 0.014、0.579334834526 格。TUFF 普通守卫者 GT 27 开始主动游泳，GT 32 位移 3.296716，原版为 3.263264，远古在此采样点一致。未锁定游动随机数与实体 ID，长期轨迹不保证相同。离水 NoAI 对照 400 GT 后空气均为 300，生命分别为 30、80。
- 四格深静水井中普通僵尸无药效，GT 100 已沉底、GT 610 仍满血、GT 930 已转溺尸。未比对首次转换的精确 GT。C05 不涵盖离线单实体结构 NBT 的坐骑写出。C06 未扩展其他领袖属性。
- 音符盒旁悦灵 32 个苹果，GT 21/22/23 为 11/11/10，GT 32/33 为 1/0。GT 91 清掉旧物并在身旁投放 5 个苹果后，GT 92/93/94 均为 0/5/4。若保留自然散落物，GT 93 TUFF 已拾回 32 个，原版该样本仍为 0。冷却记忆均已清除，散落物与悦灵的位置、合堆及后续寻路没有逐刻对齐。

### 守卫者后续与 26 项 P1

上面的 P0 记录保留原测量条件。后续已对齐守卫者候选光照评分、移动计算和全局愤怒重置。悦灵同目标下的三维导航已修正，自主飞行仍有差异。参见 [逐项修改、服务端实测与限制](mob-ai-p1.md)。

### A–D 的 6 项 P2 与实体浮点审查

[修复清单、双端单步结果与后续浮点建议](mob-ai-p2.md) 列出最近目标排序、避让、激怒、细雪、恶魂和袭击计时的验证范围。同一文档记录 F01–F11 的修复、实测和 F03 初始条件更正。

### 无 AI 宿主的实体物理

[生物移动内核](../include/tuff/simulation/living_motion.hpp)只接收速度、属性与环境数值，不持有世界、寻路器或 Brain。宿主在移动前读取着地状态、支撑方块摩擦力或流体深度，调用原有碰撞移动，再将碰撞后的速度交给对应的空气、水或岩浆分支。没有控制输入的生物也会受到重力和流体推动。完整世界仍负责控制输入、攀爬、效果、骑乘及特殊生物的覆写。

[掉落物内核](../include/tuff/simulation/simple_entity_kernels.hpp)从宿主的 `fluidDepths()` 获取水和岩浆深度。两种深度分别与提升到 double 的 `0.1f` 做严格大于比较，水优先。网格宿主复用本刻移动前施加水流推动的那次采样，移动后按原时序重新检查流体。

[实体精度回归](../tests/entity_precision_tests.cpp)覆盖猪在石头、冰、水和岩浆上的无输入移动，以及猪、铁傀儡与骡子的跨步和低顶阻挡。[简单实体回归](../tests/standalone_simple_entities_test.cpp)覆盖浮力阈值、两种流体优先级和 NoGravity。投影宿主及其导入测试由 TuffViewer 维护。
