# 原生 Carpet 生存规则

仅在 TUFF_CARPET 构建中启用。使用统一的 /carpet 命令，规则初始关闭。布尔值填 true 或 false。对应 fabric-carpet v26.1 的 CarpetSettings 与 mixins。

| 命令示例 | 行为与限制 |
| --- | --- |
| `/carpet renewableSponges true` | 普通守卫者被真实闪电击中后转为远古守卫者，保留位置、朝向、NoAI 和名称。不会直接生成海绵。 |
| `/carpet renewableBlackstone true` | 岩浆放置或邻居变化时，上方或水平相邻蓝冰可形成黑石。先执行原版遇水和玄武岩判定。 |
| `/carpet renewableDeepslate true` | 主世界 Y < 0，流动熔岩侧向遇水形成深板岩圆石，熔岩落入水中形成深板岩。熔岩源侧向遇水仍生成黑曜石。缺少维度接口的宿主不启用。 |
| `/carpet silverFishDropGravel true` | 破坏虫蚀方块触发蠹虫生成时额外掉落一个沙砾。关闭方块掉落或使用精准采集时无效。 |
| `/carpet desertShrubs true` | 沙漠神殿群系标签内，树苗第二阶段生长前检查水平 ±4、高度 −4 至 +1 的水流体。没有水则变为枯萎灌木。覆盖完整 World 的随机刻和骨粉，缺少群系接口的轻量宿主跳过。 |
| `/carpet moreBlueSkulls true` | 凋灵主头对生物射击时按原模组将随机 float 除以 100 再比较，蓝头概率约 10%。 |
| `/carpet lightningKillsDropsFix true` | 保护年龄不超过 8 刻的物品免受闪电伤害。TUFF 在伤害回调前已点燃，回调清除 160 刻火焰，无法恢复覆盖前的短燃烧或冻结计数。 |
| `/carpet missingTools true` | 镐对玻璃音效方块使用挖石速度，掉落判定不变。按 26.1 Blocks.java 枚举原版集合，不识别自定义音效。 |
| `/carpet maxEntityCollisions 4` | 0 为原逻辑。正数按区段顺序限制每个生物的推挤目标，挤压伤害检查保留两种上限中的较大值。达到上限后仍扫描区段位图。 |
| `/carpet stackableShulkerBoxes 16` | false 恢复原版，true 为 64，数字可选 2–64。只影响空潜影盒的 ItemStack 上限。未修改客户端，关闭前建议手动拆分。 |
| `/carpet thickFungusGrowth all` | 骨粉催生绯红菌或诡异菌时，all 使用 3×3 菌柄，random 有 6% 概率加粗，false 恢复普通菌柄。菌盖和自然生成不变。 |

## 验证

[生存回归](tests/gameplay_tests.cpp)通过命令分发器切换规则，检查实际方块、实体和物品。深板岩用 Y=-1 和 Y=0 的接触与下落用例，沙砾包含关闭方块掉落的负例。雷击用真实 LightningBolt 作为伤害来源直接调用受击入口，未覆盖天气刻。未对 Fabric Carpet 实服做差分。

本模块未提供 liquidDamageDisabled 和 sculkSensorRange。
