# 玩家丢弃与掉落物行为对照 · Java 26.1

首轮以 TUFF `dea4549` 为起点，修改手动丢弃入口。首轮实测仅覆盖 Q 键。后续修复与双端验证见下文。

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

## 后续修复与双端验证

在 `c79d243` 的基础上继续修复。WSL2 下用协议 775 客户端连接两个独立临时世界，测试结束后正常停服。原版使用本地 Java 26.1 server.jar，TUFF 使用 GCC 13.3 Release、jemalloc、`TUFF_OPT_ITEM_MERGE_INDEX=ON`，同时编入苹果和钻石保护示例 Mod。场景中没有挖方块。

| 场景 | Java 26.1 | TUFF |
|---|---|---|
| 冻结时把 2 个苹果传送到 10 个苹果上 | 12 件，Age 20，延时 40 | 12 件，Age 20，延时 40 |
| 满包，仅首槽 63 个苹果，生存拾取 5 个 | 槽内 64，地上 4，拾取统计 0 | 槽内 64，地上 4，拾取统计 0 |
| 切创造接触余下 4 个 | 地上无苹果，拾取统计 4 | 地上无苹果，拾取统计 4 |
| 清包后再拾取 1 个有悦灵 Thrower 的苹果 | 悦灵送物完成，拾取累计 5 | 悦灵送物完成，拾取累计 5 |
| 撤销进度再授予单条判据 | 两次选择器检查通过 | 两次选择器检查通过 |
| 最后按 Q 丢出 1 个苹果 | 丢弃 1 件、1 次，延时 40 | 丢弃 1 件、1 次，延时 40 |

**复核方法**

1. 清空场地，在 Y=63 铺石头。玩家 Miner 站在 (5.5, 64, 3.5)，执行 `tick freeze`。在 (9.5, 64, 3.5) 和 (11.5, 64, 3.5) 各召唤一堆苹果，分别设为 (数量, Age, PickupDelay) = (10, 300, 2)、(2, 20, 40)。用 `tp` 把第二堆移到第一堆，未推进游戏刻就查实体 NBT。
2. 清理场地物品并清空背包。建 `minecraft.picked_up:minecraft.apple` 计分项，清零。执行 `give Miner stone 2304` 和 `item replace entity Miner hotbar.0 with apple 63`。切生存，在脚下召唤 5 个苹果，推进 3 GT。切创造再推进 2 GT。用 `execute if score` 验证两个读数。[TUFF 入槽逻辑](../src/network/session.cpp) 对应原版 Inventory.java:253–290，循环最后一次装不进去就返回失败。生存部分装入只更新余量，不发送整堆拾取通知。
3. 清包后切生存，召唤指定 UUID 的 NoAI 悦灵，在脚下生成 Thrower 为该 UUID 的 1 个苹果，推进 2 GT。用 `@a[advancements={minecraft:husbandry/allay_deliver_item_to_player=true}]` 验证。执行 `advancement revoke` 后检查 false，再用 `advancement grant` 授予同名判据并检查判据为 true。这里控制了投掷者，未验证悦灵自然寻路、投掷或接收距离。
4. 新建 `minecraft.dropped:minecraft.apple` 和 `minecraft.custom:minecraft.drop` 计分项，按 Q 后查分数及 NBT，停服后核对玩家统计文件。

| 产物 | SHA-256 |
|---|---|
| Java 26.1 server.jar | `98ab064389a8b34d48ac3d4c5ed858dd9433d0dfd1a12e1cbbda916448d92994` |
| TUFF 双 Mod tuff_server | `817c097565fb48ca446de8b07178a4187085fe56d12362e2c939770937d2212e` |

## 修复范围与 C++ 回归

| 范围 | Java 26.1 依据 | TUFF 实现和验证 |
|---|---|---|
| 传送合堆 | ItemEntity.java:361–367 | [传送门](../src/world/level/portal.cpp) 和命令在目标位置加入空间索引后合堆。[地狱门测试](../tests/portal_tests.cpp) 连传两堆，检查存活实体、延时、年龄和超容量拒绝。 |
| 投射物 | Entity.java:1933–1939、Projectile.java:317、FishingHook.java:269 | [物品实体](../include/tuff/world/entity/item/item_entity.hpp) 继承默认不可命中逻辑，保留鱼钩特例。[实体测试](../tests/entity_stage2_tests.cpp) 实际推进箭和鱼钩。 |
| 骑乘拾取 | Player.java:458–461 | [玩家](../src/world/entity/player.cpp) 与载具包围盒取并集后向 X/Z 各扩 1 格。船边内、外和下方均有断言。 |
| 入槽、部分装入、满包 | Inventory.java:95–99,224–290、ItemEntity.java:330–345 | [会话](../src/network/session.cpp) 合堆优先选中槽、副手、其他背包槽，最后寻找空位。创造消耗余量。[协议回归](../tests/batch1_gameplay_fixes_test.cpp) 同时检查各槽、余量和计分。 |
| 随机源 | ItemEntity.java:56–76 | [构造函数](../src/world/entity/item/item_entity.cpp) 依次从实体随机源取摆动、旋转和普通初速。断言世界 RNG 状态不变，未要求两端种子或单次轨迹完全一致。 |
| 统计与进度 | ServerPlayer.java:1489–1492,1989–1999,2085–2090、LivingEntity.java:3242–3247、PickedUpItemTrigger.java:23–54 | [触发器](../src/world/level/advancement_system.cpp) 支持投掷者和拾取者两端，接入玩家及现有生物拾取路径。[命令回归](../tests/entity_data_scoreboard_commands_tests.cpp) 检查在线进度记录与选择器、授予、撤销一致。 |

猪灵捡金依据 VanillaNetherAdvancements.java:496–559。C++ 测试直接调用猪灵拾取，验证成年猪灵、幼年猪灵、普通食物及玩家穿金甲四种情况。未在原版跑自然猪灵 AI，也未扩展右键直接交易的 `item_used_on_entity` 分支。自定义进度沿用项目现有的谓词支持范围。未验证 Windows、未开启合堆索引的构建，未重跑猪人塔性能测试。
