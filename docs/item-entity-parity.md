# 玩家丢弃与掉落物行为对照 · Java 26.1

本轮以 TUFF `dea4549` 为起点，修改手动丢弃入口。服务端实测限于下面的 Q 键场景，其余结论按测试或源码分别列出。

## 拾取延时实测

在独立测试服铺石头地面，给空背包玩家 4 个苹果，切生存模式，冻结游戏。使用协议 775 客户端发送一次 Q（player_action 4），读取这个苹果的实体 NBT。执行 `tick step 39`，确认同一 UUID 的 Age，再把玩家传送到苹果旁，推进 1 GT。原版通过玩家 Inventory NBT 核对数量，TUFF 通过客户端背包更新包核对。

| 观测点 | 旧 TUFF | 修复后 TUFF | Java 26.1 原版 |
|---|---|---|---|
| 生成位置 Y（脚底 Y=64） | 65.3 | 65.31999999284744 | 65.31999999284744 |
| 初始 PickupDelay | 10 | 40 | 40 |
| Thrower | 缺失 | 玩家 UUID | 玩家 UUID |
| Age=39 时的 PickupDelay | 已捡回 | 1 | 1 |
| 再推进 1 GT | 未重复测 | 实体消失，背包 4 个 | 实体消失，背包 4 个 |

测试中旧版苹果自行落回拾取范围。初速度带随机扰动，未固定投掷角的随机抽样，不能用三次投掷比较物理轨迹。40 GT 是物品自身的倒计时，归零后仍须有玩家触碰，实际拾取还受实体更新顺序和背包空间影响。20 TPS 时 40 GT 约为 2 秒。

原版依据为 `ServerGamePacketListenerImpl.java:1280–1291,1996–1999`、`ServerPlayer.java:2061`、`AbstractContainerMenu.java:414–417,529–538`、`LivingEntity.java:3368–3398` 和 `ItemEntity.java:119–121,330–345`。

TUFF 通过 [Session::dropFromHand](../src/network/session_world_interaction.cpp) 调用 [LivingEntity::drop](../src/world/entity/living_entity.cpp)，以视线方向投掷，设置 Thrower，不设置专属拾取者 Owner。倒计时对所有玩家生效。无玩家实体的协议测试会话保留通用散射初速，只设 40 GT，无 Thrower。普通方块掉落仍用 10 GT。旁观者的 Q 和 Ctrl+Q 在扣减背包前返回。

C++ 回归见 [testPlayerDropDelay](../tests/batch1_gameplay_fixes_test.cpp) 和 [切石机 Ctrl+Q](../tests/station_menus_stage1_tests.cpp)。测试覆盖单件、整组、创造栏外丢弃、旁观者、正向抛出、延时边界和普通生成。其他菜单已切换到同一函数，未逐个做双端对照。

## 仅源码核对的规则

- [掉落物每刻逻辑](../include/tuff/simulation/simple_entity_kernels.hpp) 与 `ItemEntity.java:114–183,192–203` 的重力 0.04、水平流体阻力系数、水中上浮阈值、地面低速跳步及 6000 GT 消失条件一致。32767 表示无限拾取延时，-32768 表示年龄不增长。未验证完整碰撞轨迹或客户端同步。
- [常规合堆](../src/world/entity/item/item_entity.cpp) 对应 `ItemEntity.java:163–167,205–260`。本刻跨格用 2 GT 周期，否则用 40 GT 周期。检查拾取目标、组件和容量，数量相同保留对方，取较大延时、较小年龄。合堆可能延长一堆旧物品的拾取等待时间。
- [漏斗吸取](../include/tuff/simulation/containers/hopper_core.hpp) 与 `HopperBlockEntity.java:265` 的吸取入口均不检查玩家拾取延时。漏斗仍可以收走刚扔出的物品。

## 尚未修改的差异

| 影响 | 原版源码 | TUFF 源码与待复核点 |
|---|---|---|
| 跨维度收集堆数 | ItemEntity.java:361–367，传送成功后立即尝试合堆 | [portal.cpp](../src/world/level/portal.cpp) 的移动和重新加入路径未见相同调用，现有合堆入口在物品 tick。可在出口放同种散落物，检查传送当刻的堆数。 |
| 普通箭的命中候选 | Entity.java:1933–1939、Projectile.java:317，掉落物默认不可选中。FishingHook.java:269 专门允许钩取物品 | [ItemEntity::isPickable](../include/tuff/world/entity/item/item_entity.hpp) 返回 true，[Projectile::canHitEntity](../src/world/entity/projectile/projectile.cpp) 接受这种候选。需分开实测箭穿过掉落物与钓竿钩取。 |
| 骑乘拾取距离 | Player.java:458–461，玩家与载具包围盒并集向 X/Z 各扩 1 格 | [ServerPlayer::touchNearbyEntities](../src/world/entity/player.cpp) 只取并集。步行时两端均扩 (1, 0.5, 1)。 |
| 堆叠入槽与创造满包 | Inventory.java:224–238,253–289，优先选中槽、副手同类堆，再扫主背包。无限材料玩家可清除装不下的余量 | [Session 的 onItemPickup](../src/network/session.cpp) 从槽 0 到 35 先合堆再找空位，未查副手或处理创造满包。另需复测部分装入时的通知。 |
| 统计与进度 | ServerPlayer.java:1989–1999,2085–2090，ItemEntity.java:342–343 | [玩家接触](../src/world/entity/item/item_entity.cpp) 与丢弃路径未见对应物品统计和投掷物拾取进度触发。 |
| 通用散射随机源 | ItemEntity.java:56–67，物品实体自身随机源 | [ItemEntity 构造](../src/world/entity/item/item_entity.cpp) 用 world.random 生成通用初速，视觉旋转取样顺序也不同。手动抛出使用生物自身随机源。未据此推断运动算法有误。 |
