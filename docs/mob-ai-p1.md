# 26.1 生物 AI 复测 · 守卫者和 A–D 的 P1

基线为引擎 `60056b4`、记录 `5670d22`。本轮代码 `35837bc35e1a42e4f11936affe62730be22b114e`。按 `8b59107` 审查清单处理 A 组 3 项、B 组 4 项、C 组 10 项、D 组 9 项。未展开 P2。仅涉及 TUFF，无 Viewer 构建或实测。

WSL，GCC 13.3，Release，-O3，jemalloc。沿用 Ninja 增量构建，运行 `ninja -j7 all` 和 `ctest --output-on-failure -j5`，198/198 通过，31.05 秒。新增 `mob_ai_p1_tests`，联动修订 `overworld_mobs_o1/o2`、`villager_ai`、`todo_copper_golem`。Windows 工作树与 WSL 的 42 个代码和测试文件按内容一致。独立诊断链接同一构建的静态库。未测性能或 Windows 二进制。

## 守卫者 P0 收尾

旧探针未启用光照，随机刻速度为 3，且未对齐午夜。将这些条件对齐到 Java 26.1 的午夜、随机刻速度 0、启用光照，复用旧官方服务端插桩回放数据。受控实验中只给定 GT27 的启动决策和 30 个候选抽值，双方各自评分、生成路径、运动。禁用光照的对照行不参与结论。

- `Monster.java`、`LevelReader.java` 的非水评分在 `mob/monster.cpp` 由线性原始亮度改成含天空减光、环境光的非线性值。原有水中偏好保留。9 个有效候选均对齐。第 1 个候选为 0.41666666，第 4 个为 0.5，选择 (10,60,25)。
- `RandomStrollGoal`、`RandomPos` 以及离水扑腾使用生物随机源。没有硬编码启动刻、目标、ID 或种子。自然运行的随机消耗序列仍可能不同。完整目标检查的奇偶调度未发现错位，保持原逻辑。
- `Guardian.java`、`LookControl.java`、`Mth.java`、`Entity.getInputVector`、`LivingEntity.travelInAir` 对应 `mob/aquatic_mobs.cpp`、`ai/control/rotation_math.hpp`、`ai/control/look_control.cpp`、`living_entity.cpp`。按官方字节码的 float 角度常量、近似 atan2、查表旋转和 0.98F 竖直阻力计算。查表旋转与空气阻力属于共用移动路径。

|受控样本|窗口|最大逐轴位置差，格|最大逐轴速度差，格/GT|
|---|---:|---:|---:|
|ID 1，GT27 启动，相同抽值和光照|1–44|0|0|
|只漂流|1–52|0|0|
|GT11 向东，速度属性 0|1–44|0|≤ 5.56 × 10⁻¹⁷|
|GT11 向东，速度属性 0.5|1–33|0|≤ 2.78 × 10⁻¹⁷|

窗口内节点进度相同。速度属性为零仍可产生主动横摆。旧 GT32 的约 0.03345 格含不同启动决策，不能用作相同输入下的物理误差。离水随机扑腾、任意地形、远古守卫者的主动轨迹均未做全分支回放。

## P1 逐项记录

下表的 Java 类均来自 26.1。C++ 路径一般相对 `src/world/entity`。双端包含官方服务端实测或该版本已有原始记录的受控回放。仅 TUFF 表示运行了 C++ 回归，不能据此宣称所有行为等价。

|编号|Java 依据与 TUFF 修改|复测范围|
|---|---|---|
|A03|ResetUniversalAngerTargetGoal、NeutralMob → mob/universal_anger_goal.hpp。清除旧目标后用实体随机源重置。猪人、狼、蜜蜂通知同类，北极熊、铁傀儡、末影人仅自身。|双端猪人受击后 +2 GT 均无 UUID、双方计时均非零。Java 586/729，TUFF 510/780，+3 同类均已选中玩家。其余五种仅 TUFF 触发与传播开关。|
|A04|Zombie、HurtByTargetGoal → ai/goal/target_goals.cpp 和物种注册。按范围、同类、已有目标、同盟和排除类求援，保留狼及猪人专用路径。|双端控制台，骷髅攻击后 +6 GT 两只僵尸都指向骷髅。TUFF 另测猪人被排除。未逐种运行求援。|
|A05|Entity、TargetGoal → entity_base.cpp、team_check.hpp、ai/goal/target_goals.cpp。按玩家名或 UUID 查记分板并在追击时复查。|双端控制台，受击者与骷髅同队后 +4、10、40 GT 无目标。将被通知的同伴单独与骷髅组队时，三个时点仍有目标，两端一致。同伴直接接收目标，未运行受击者的 TargetGoal。|
|B04|NearestItemSensor、StayCloseToTarget → mob/allay.cpp。搜索盒扩 32/16/32，距离严格小于 32，要求可见。拾取延迟仍用于接触拾取。无想捡物品时 16 格触发跟随，按方块曼哈顿距离 4 停止。|仅 TUFF 验证有墙的近物、带延迟的可见远物、空库存跟随启动。未覆盖全部空闲行为。|
|B05|FlyingPathNavigation、FlyNodeEvaluator、MoveToTargetSink → ai/pathfinder/fly_node_evaluator.hpp 与 mob/allay.cpp。复用蜜蜂的三维相邻节点，保留飞行 Y，流体阻挡直行，目标精度 0。|TUFF 穿越错层天花板。回放原版终点，GT5 均为 1/9、控制点 (33.5,67,9.5)，速度 Y 由负改正。姿态 pitch 原版 40°、TUFF 0°，未完全对齐。|
|B06|TransportItemsBetweenContainers → mob/golems.cpp。拴绳停止搬运并关闭已打开的箱子。|仅 TUFF，开机前拴 120 GT、中途拴、解除后恢复搬运，检查箱内件数和手持物。|
|B07|WorkAtPoi → mob/villager_ai.cpp。初始上次检查为 0，间隔 300 GT，抽签失败不更新时间。|仅 TUFF，固定在工作站旁，GT299 仍缺货，接下来 30 GT 内完成首次补货，二次补货、睡眠回归通过。未统计门槛分布。|
|C07|PatrollingMonster、Raider、Witch → mob/illagers.cpp。去掉巡逻怪继承的通用怪物目标。|仅 TUFF，女巫、掠夺者、唤魔者、幻术师无额外优先级 2 近战。药水和弩现有用例通过，未测完整攻击节拍。|
|C08|Spider、WebBlock → src/world/block/entity_behaviours.cpp。两种蜘蛛不写入蛛网卡滞倍率。|仅 TUFF，蜘蛛、洞穴蜘蛛与僵尸对照，检查摔落距离和后续位移。|
|C09|Spider、Armadillo → mob/monster.cpp。避让加入未受惊条件。|仅 TUFF，同位置切换 Scared 和 Idle，验证避让启动。|
|C10|Zombie.finalizeSpawn、Chicken → mob/monster.cpp。已有鸡和新鸡都设置骑士标记。|仅 TUFF，扫描种子覆盖两条骑乘分支。未单独测长时间下蛋和消失概率。|
|C11|Zombie、BreakDoorGoal、MoveThroughVillageGoal → mob/monster.cpp。CanBreakDoors 读写、动态增删目标、木门碰撞、困难和生物破坏门槛、夜间已占用村庄 POI 选路。|仅 TUFF，控制台验证 NBT，测试控制碰撞与路径后逐刻执行目标，第 239 GT 门在，第 240 GT 两半移除。白天拒绝、夜间可生成进村路径。未验证完整自然攻村、客户端裂纹和挥手表现。|
|C13|EnderMan、BlockGetter.clip → world_entities.cpp、mob/overworld_monsters.cpp。按 OUTLINE 射线的结果格比较，未命中时原版结果格为终点。|仅 TUFF，火把挡住泥土的轮廓射线，碰撞射线通过。限制随机漫步后验证真实取块。|
|C16|Shulker.move → mob/end_mobs.cpp。SHULKER_BOX 触发即时传送，失败不做普通移动。|仅 TUFF，直接调用该移动类型，分别验证成功和无位移，未完整回放开箱动画。|
|C17|Shulker.teleportSomewhere → mob/end_mobs.cpp。使用当前世界边界。|仅 TUFF，同一组候选，小边界拒绝、大边界成功。|
|C18|ShulkerDefenseAttackGoal → mob/end_mobs.cpp。加入队伍后选择敌对目标，附着轴只扩 4 格。|仅 TUFF，检查无队、同队、垂直超范围及有效目标。未逐附着方向测弹道。|
|C19|Shulker、HurtByTargetGoal → ai/goal/target_goals.cpp。受伤反击过滤同类攻击者。|仅 TUFF，直接注入同类攻击者拒绝反击。未跑复制概率。|
|D03|NearestItemSensor、PiglinAi → mob/piglin_ai.cpp。扩大感知并调用实体 wantsToPickUp，保留小于 9 格的寻路门槛。|仅 TUFF，8.5 格金锭有记忆，关闭 mobGriefing 后 4 格无记忆。未统计到手时间。|
|D04|ZombifiedPiglin、Zombie → mob/nether_mobs.cpp。删除多余 FloatGoal。|仅 TUFF，静水 10 GT 下沉且导航没有启用浮水。未测试整塔流量。|
|D05|Hoglin、SetWalkTargetAwayFrom → mob/nether_mobs.cpp。记忆驱避物 8 格内评分 −1 优先，最多 10 次外层重试。|仅 TUFF，验证近端绯红菌岩和距离边界评分。重试次数按源码核对，未统计落点分布。|
|D06|Hoglin.canFallInLove → include/tuff/world/entity/mob/nether_mobs.hpp。安抚期间不能进入求爱。|仅 TUFF，扭曲菌触发安抚后检查 canFallInLove。未双端模拟玩家点击。|
|D07|HoglinAi、MeleeAttack、MemorySlot → mob/nether_mobs.cpp。允许幼体寻敌和攻击，冷却按 40/15 GT 配置并保留零值一刻。|双端固定近身、每刻恢复位置和玩家生命，160 GT。成年间隔 41，幼体 16。未对齐首次索敌和击退。|
|D08|Blaze、Monster.updateNoActionTime → mob/nether_mobs.cpp。烈焰人额外累加 2。|仅 TUFF，100 GT 后 noActionTime 为 300。未统计随机消失。|
|D10|Pillager、Evoker、Illusioner、Vindicator、Ravager → mob/illagers.cpp。分离村民和铁傀儡目标、优先级、可见性、记忆时长及幼体过滤。|仅 TUFF，验证独立目标、掠夺者遮挡后持续追击、劫掠兽过滤幼年村民。未逐类回放 300 GT。|
|D12|PathfindToRaidGoal、Raider → mob/illagers.cpp。检查控制乘客，朝中心选局部路径，随机选未访问 HOME，失败后分两档重试。|仅 TUFF，局部中继、两床均被选到、停止导航后生成替代路径。未跑载客和凹墙组合。|
|D13|Raid.findRandomSpawnPos → src/world/level/raid.cpp、raid_spawn.hpp。两轴独立带符号抖动，使用原版三角查表。|仅 TUFF，剩余 1 秒和 0 秒各检查 32 对随机数及候选坐标。未测窄平台最终生成率。|

## 实测边界

- 复用前轮 Java 轨迹给 TUFF 悦灵逐刻对齐位置和物品 ID，第 93 GT 仍为 32/0/0/0。自然漫游的 RunOne 等完整 Brain 行为不在 B04、B05 内，没有据此认定自然回拾等价。
- 疣猪兽以攻击动画计数重置为事件。Java 成年 GT20/61/102/143，幼体 GT5 起每 16 刻。TUFF 成年 GT7/48/89/130，幼体 GT7 起每 16 刻。Java 使用 Brain 感知，TUFF 使用目标选择器。未固定首次选敌，首击差异未隔离。
- 复测中女巫先喝治疗药水，GT75 完成抗火。原测试只允许第一瓶抗火。末影人曾在取块前离开候选区，现仅移除该测试中的漫步目标。村民认领床在一个样本为 GT99，测试等待 POI 认领并保留超时。工作站另测首次 300 GT 门槛。以上均保留最终状态断言。
- TUFF 服务端用回环端口、空白临时目录、Dev 控制台和 tick step。Java 双端实测用官方 26.1 独立临时存档。没有修改既有世界或测量吞吐量。
