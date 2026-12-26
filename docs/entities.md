# TuffMC 实体、物理、AI 与刷怪

本文档概述 **TuffMC** 的实体系统设计、物理/活塞交互契约、生物 AI 与自然刷怪实现边界。源码均对照只读 26.1 Java 源码，验证边界见 [兼容性边界](compatibility.md)。

---

## 1. 刻顺序与实体生命周期

实体在 `World::tick()` 中位于 **方块事件之后、方块实体之前**，遵循 `EntityTickList` 语义：
- 按注册顺序建立本刻快照；刻内新增实体延后至下一刻推进；本刻被移除的实体跳过后续遍历。
- 仅在达到 `EntityTicking`（等级 ≤ 31）的区块内推进；未加载或非实体刻区块的实体保留但不刻。
- 位置语义统一为脚底中心（`Pos` / `Vec3`），AABB 水平对称、高度向上；落入 `minY - 64` 以下自动移除。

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
