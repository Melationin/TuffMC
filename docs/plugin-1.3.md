# TUFF C++ 插件 SDK 1.3 预览

本次扩展 [M4 玩法接口](plugin-m4.md)。加载器仍是可选的编译期 Mod。独立插件使用同进程动态库。平台验收限于 WSL2、Linux x86-64、GCC 13 和协议 775。构建与安装请看[加载器说明](../mods/plugin_loader/README.md)。

## 从 1.2 升级

- 旧版函数表和事件前缀保持原布局。新插件用 `find_package(TuffPlugin 1.3 CONFIG REQUIRED)`，清单使用 `abi_major = 1` 和 `min_abi_minor = 3`。1.3 新增 17 个事件编号和 8 个领域函数，另有宿主方法 `modify`。旧插件继续使用已有入口。
- `TP_BEFORE` 的 `editable` 标记可改字段。监听器可对本次 `action` 多次调用 `modify`。宿主立即复制字符串和数值，同字段最后一次有效写入生效。单次补丁校验失败时整份补丁被拒绝，之前有效的草稿仍在。字段权限、长度、有限性和数值范围先校验，物品注册、整型限制、实际槽容量、落点等由对应操作在执行前再次检查。
- 回调返回 `TP_OK` 才将本监听器的草稿交给下一位。可取消事件返回 `TP_DENIED` 将丢弃本次草稿并否决操作，后续监听器无法反转。只读、已取消、`TP_MONITOR` 及后置通知都没有可写字段。不要在决策回调里执行额外的世界写入。需要另行修改时排到下一次调度并重新验证句柄。
- 显式否决可直接结束流程，不能假定有对应的后置通知。收到 `TP_AFTER` 时检查 `result`。事件只覆盖声明的操作，无法撤销上层此前已提交的副作用。不要长期保存借用的字符串、事件指针或玩家身体句柄。

下面的监听器把大于 4 点的可编辑原始伤害限制到 4 点。原生护甲和吸收仍会参与计算。完整动态插件见 [editing.cpp](../mods/plugin_loader/tests/editing.cpp)。

```cpp
return listen(TP_DAMAGE, [this](const TpEvent &e) -> TpStatus {
  if (!(e.editable & TP_EDIT_VALUE) || e.value <= 4) return TP_OK;
  TpEdit patch{};
  patch.fields = TP_EDIT_VALUE;
  patch.value = 4;
  return api().modify(api().context, e.action, &patch);
});
```

## 五组接口与边界

| 领域 | 可用入口 | 约束 |
|---|---|---|
| [虚拟菜单](../mods/plugin_loader/sdk/include/tuff_plugin/gui.h) | `gui->open/set/read/close`，`TP_GUI_CLICK` 和 `TP_GUI_CLOSE` | 每次为一名玩家打开 1–6 行箱子。图标与真实背包隔离。仅所属插件收到点击，允许否决或用 `TP_GUI_DISMISS` 关闭。旧状态包、拖动、换手、创造栏写入不会转移物品。停用时释放窗口。暂不支持共享仓库、可取放库存和任意布局。 |
| [方块与红石](../mods/plugin_loader/PHYSICS.md) | `TP_REDSTONE`、`TP_PISTON`、`TP_FLOW`、`TP_BLOCK_SET` | 支持取消，模拟量可改为 0–15，二值信号仅接受 0 或 15。活塞按动作、流体按方向决定。多格放置、挖掘、桶等使用其专用事件，复合提交中的内部写入受保护。未覆盖每种用电器、绊线和幽匿阶段。 |
| [战斗与实体](../mods/plugin_loader/bridge/combat.hpp) | `TP_DAMAGE`、`TP_EXPLODE`、`TP_SPAWN_BEFORE`、`TP_DEATH_DROP` | 原始伤害、爆炸强度及方块效果、生成坐标、死亡掉落类型与数量可编辑。新生成入口与加载、迁移分开。爆炸不提供逐方块列表编辑。 |
| [物品生产](../mods/plugin_loader/tests/craft.md) | `TP_CRAFT`、`TP_FUEL`、`TP_SMELT`、`TP_TRADE`、`TP_ENCHANT` | 玩家合成、工作台、自动合成器、商人结算、三种熔炉、附魔台可取消。可改产量、燃烧时长、附魔收费。合成和交易最多给原产量，熔炼最多给输出槽余量。附魔结果沿用原随机选择。未覆盖营火、铁砧和非菜单交易。 |
| [传送和载具](../mods/plugin_loader/sdk/include/tuff_plugin/entity.h) | `entity->teleport/vehicle/passengers/mount/dismount`，`TP_TELEPORT`、`TP_MOUNT`、`TP_DISMOUNT`、`TP_VEHICLE_MOVE` | 插件可传送在线玩家及受支持的非玩家实体，改写目标维度内已加载的坐标。跨维后使用返回的新句柄。主动骑乘和 SDK 主动下车可取消。强制下车与载具移动仅通知。网络驾驶按批次报告净位移。未支持整棵乘客树迁移，也未把传送指令和所有传送门落点做成可编辑。 |

### 生成和掉落的约定

- 伤害编辑范围为 0 到 1,000,000，零值仍走伤害路径。完全阻止操作应直接否决。普通爆炸及风弹允许修改 0–64 的强度。标志位 0 控制方块效果，位 1 控制点火，不能额外打开原操作未授权的效果。
- 生成事件的 `text` 为实体类型，`data` 为来源，例如 `natural`、`plugin`、`world_item`。自然刷怪在 `finalizeSpawn` 前决定，以免取消后留下骑手。改位后检查边界和区块并以实际位置计数。插件召唤、部分物品、TNT、下落方块和矿车已接入。并未拦截所有直接调用 `addEntity` 的路径。通用 `TP_SPAWN` 仍是注册观察。
- 死亡掉落按栈触发。`text` 为物品 ID，`data` 为死者类型，`value` 为数量。仅改数量保留组件，换类型使用新物品默认组件。非法类型和超堆叠上限会失败。玩家死亡按保留物品栏规则和消失诅咒清算，否决掉落不会把物品退回死亡背包。外部容器打开时的每一种临时槽位尚未逐项实测。

## 验证和能力盘点

基线为 `feat/plugins-and-mods` 的 `4d9588d3d0b26889c2440a0b19d3e19c4753b7a4` 加上已有本地改动。本次在临时世界中测试。未做 Java 服务端或 Paper 差分，未评估 tick 性能。

```bash
cmake --build build-plugin --target tuff_server plugin_loader_tests -j8
cmake --build build-plugin -j8
ctest --test-dir build-plugin --output-on-failure -j6
for test in gui editing production travel interaction; do
  python3 -B "mods/plugin_loader/tests/$test.py" \
    --server build-plugin/tuff_server --eula "$ACCEPTED_EULA" || exit 1
done
```

`ACCEPTED_EULA` 指向测试人已接受条款的 eula.txt。测试仅复制该文件。动态插件从本地 SDK 编译，经真实服务端加载。协议客户端使用本地 TCP 连接。

- 独立目标 `plugin_loader_tests` 通过，包含菜单、生产、方块、战斗、自然刷怪和玩家死亡路径、载具等回归。全项目 CTest 通过 204/204。关闭加载器宏的 30 个编译单元通过语法检查，未重新链接完整无 Mod 服务端。
- 单加载器 16 组集成脚本全部通过，含 1.2 Hello 旧二进制。实服确认伤害 2→3→4、否决时生命不变、熔炉燃烧 1600→300 GT、产量 1→3、跨维往返重生包与旧句柄失效。未把手工游戏客户端操作计入验证。
- 五 Mod 组合为加载器、Carpet、Servux、苹果与钻石保护。最终串行复测的七组脚本均通过，保留所有失败记录。并行负载下部分停服出现 `UNSAVED_CHUNK`，错误在区块卸载阶段报告，部分区块 dirty 版本高于 saved。此次没有修改存档管理器。独立复跑事件追踪和交互各 3 次均通过。
- 另做新旧并发对照。旧版和新版各出现一次岩浆放置后取液射线偏到相邻格，测试已在取液前重定位玩家，事件及库存断言保留。修正测试后，三种配置同时运行 9 轮交互，1.2 单加载器 7/9、1.3 单加载器 9/9、1.3 五 Mod 8/9，三次失败均为停服未能卸载已管理区块。旧版能复现同一报错，具体触发条件仍待定位。这些次数不足以推算发生率。

沿用 [M4 同一份 Spigot 索引](plugin-m4.md)，[1.3 事件对照清单](bukkit-events-1.3.csv) 中有 61/283 个类型可以找到部分对应入口，之前为 47 个。剩余 222 个类型尚未映射。该统计包括抽象类和弃用事件，未计量字段、行为等价性和可移植插件比例。没有达到或验证 Bukkit 95% 能力目标。
