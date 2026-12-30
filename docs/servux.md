# TUFF Servux

这是 TUFF 的可选 C++ 服务端 Mod，面向 Minecraft Java 26.1（协议 775）。使用 MiniHUD、Litematica 或 Tweakeroo 的玩家无需另装 Servux。服务端无需 Fabric 或 JVM。

## 构建与启动

在仓库根目录使用 Bash。先按 [Mod 开发指南](mod-development.md) 安装 GCC、LLVM/Clang 18、Ninja 和 Python，按[服务端指南](guide.md#可选的服务端)准备 26.1 数据和 EULA。

```bash
bash mods/servux/configure.sh build-servux -DTUFF_BUILD_TESTS=ON
cmake --build build-servux --target tuff_server -j8
./build-servux/tuff_server --list-mods
./build-servux/tuff_server --nogui
```

列表应包含 `tuff.servux`。普通 TUFF 构建不会启用这些通道。与 Carpet 一同配置时，使用 Carpet 的完整源码选择列表。

```bash
bash mods/carpet/configure.sh build-both '-DTUFF_MIXIN_MODS=mods/carpet;mods/servux'
```

## 游戏内切换

| 指令 | 效果 |
| --- | --- |
| `/servux status` | 查看当前协议策略和 NBT 权限。也可用 `/servux` |
| `/servux protocol auto` | 默认。每个连接的每个通道独立协商，允许同时使用不同代的客户端 Mod |
| `/servux protocol legacy` | 仅响应旧协议 |
| `/servux protocol modern` | 仅响应新协议 |
| `/servux access ops` | 默认。完整实体、方块实体及批量 NBT 查询限权限等级 2 及以上 |
| `/servux access public` | 允许所有玩家查询。可能公开已发送区块中的容器物品、命令方块内容等，仅适合可信环境 |

修改设置需要权限等级 2，影响当前服务端所有连接，重启恢复默认值。强制模式暂停不匹配的订阅，切回兼容模式时向仍保留订阅的连接重发元数据。客户端若已停止监听，需要重新打开对应功能或重连。指令不能改变客户端自身支持的包格式。

## 对应的协议

两个版本均来自 [Servux](https://github.com/sakura-ryoko/servux) 的 26.1 系列。旧版以 [0.10.3](https://github.com/sakura-ryoko/servux/tree/26.1.2-0.10.3) 为准，新版对照 [0.10.6](https://github.com/sakura-ryoko/servux/tree/26.1.2-0.10.6) 和 [LTS 26.1](https://github.com/sakura-ryoko/servux/tree/996139a)。这不会让其他 Minecraft 协议版本直接登录 775 服务端。

| 通道 | legacy | modern | 已接入 |
| --- | ---: | ---: | --- |
| `servux:entity_data` | 1 | 2 | MiniHUD 单项方块实体、非玩家实体查询 |
| `servux:hud_metadata` | 2 | 3 | 出生点、天气及其变化、服务端配方展示目录 |
| `servux:structures` | 2 | 3 | 结构起始区块、部件包围盒、ExpandBox |
| `servux:litematics` | 1 | 2 | 单项查询、按区块与高度范围批量读取、Easy Place V3 |
| `servux:tweaks` | 1 | 2 | 单项查询、潜影盒堆叠标志、精准放置入口 |

握手都用原版网络 NBT。旧客户端常用字符串 `version` 表示客户端构建，新客户端用整数声明通道版本。未知整数版本不会自动降级。回复中的 `servux-fabric-` 是三个 Fabric 客户端检查的协议前缀，后缀标识 TUFF。

旧版单项请求先读事务号，回复按上游只带位置或实体 ID 和网络 NBT。旧版投影批量响应保留 -1 事务号。新版单项请求去掉事务号，数据回复使用大端长度、GZIP 和带空根名 NBT。大包只在第一片写总长，结构数据使用包号 2，配方和投影批量使用 11。

## 使用边界

- 完整 NBT 默认仅管理员可读。仅查询当前维度已经发给该连接的区块和正在跟踪的非玩家实体，依赖 TUFF 现有的实体序列化能力。不会触发区块生成，也不发送世界种子。
- 结构同步只收集已发送区块中的有效结构起点。仅有跨边界引用、起点在视距外的结构可能缺失。已加载区块每 200 刻刷新，跨区块移动后提前刷新。结构总包超过客户端接收限额时跳过本轮。
- 配方来自当前连接的 RecipeDisplayCatalog，按已载入的配方 JSON 转换为 NBT，包含目录中的数据包覆盖。没有源 JSON 的自定义展示条目不发送。尚未逐条验证特殊配方与 Java Recipe.CODEC 输出的一致性。
- 每连接每刻最多处理 64 个 Servux 请求，其中最多 2 个批量区块请求。配方请求冷却 100 刻，切换协议后重置。超过限额的请求不排队。
- 精准放置要求已协商 Litematica 或 Tweakeroo 通道。V3 的方向、轴向和白名单属性从普通右键包读取，仍执行正常触及范围、支撑、实体碰撞和放置检查。禁止通过属性直接生成双台阶。两代通道共用 V3，旧版通道不代表 Carpet 放置协议 V2。
- 尚未实现 HUD 数据记录器、服务端粘贴投影、填充、删除或任务调度。不会执行上传的世界修改任务，也不会回复任务成功。服务端没有额外实现潜影盒堆叠规则。

## 复测

```bash
cmake --build build-servux -j8
ctest --test-dir build-servux --output-on-failure -j8
python3 mods/servux/tests/play.py --server build-servux/tuff_server \
  --assets assets --eula /path/to/accepted/eula.txt
```

[编解码测试](../mods/servux/tests/codec.cpp)覆盖两种 NBT、错误输入和大于 1 MiB 的分片重组。[协议测试](../mods/servux/tests/play.py)在临时目录启动本机服务端，使用协议 775 登录，从普通玩家提升为管理员，在同一连接中切换协议、混合不同版本通道，查询箱子、矿车、投影、出生点、天气、结构与配方，并实际发包放置方块。它不会使用已有服务器的存档。该测试只验证收到的网络数据和放置结果，不验证 Fabric 客户端的 UI 或渲染。

客户端源码核对覆盖 MiniHUD（a6da334、dfcc985）、Litematica（b676754、738e5ae）与 Tweakeroo（4dbe27d、4b6f53d）。协议代码见 [codec.hpp](../mods/servux/codec.hpp)、[protocol.cpp](../mods/servux/protocol.cpp) 和 [placement.cpp](../mods/servux/placement.cpp)。
