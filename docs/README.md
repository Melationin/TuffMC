# TUFF 文档索引

项目总览见 [../README.md](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/../README.md)，工程约束见 [../AGENTS.md](../AGENTS.md)，分期路线见 [../PLAN.md](../PLAN.md)，追加式工作日志见 [../task/TASKS.md](../task/TASKS.md)。

## 快速开始

- [使用与设计指南](guide.md) · 项目目标、设计思路、使用方法和限制
- [TickLab 性能基准](benchmark.md) · 场景构成、测量方法与 Fabric + Lithium 对比
- [服务端使用手册](server_guide.md) · [开发与自动化参数](server_dev_cli.md)

## 架构与边界
- [Mod 开发指南](mod-development.md) · [内嵌清单与查询](mod-metadata.md)
- [Mixin 规划与源码生成](mixin-plan.md) · [语法草案](mixin-syntax.md) · [构建与 AST 变换计划](mixin-implementation.md) · [生产编译链初验](mixin-pilot.md) — 编译期注入、兼容性和验证路线
- [动态插件设计草案](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/dynamic-plugins.md) — 加载器 Mod、生命周期与 Paper 兼容评估
- [插件与 Mod 开发计划](https://github.com/Tuff-MC/Tuff-Plugin-Loader/blob/main/docs/plugins-and-mods-plan.md) — 设计草案，含运行时插件与编译期 Mod 的边界、示例和验收条件
- [架构总览](architecture.md) — TuffMC C++20 分层防火墙、零虚表对象模型、统一 Codec、`World::tick` 流水线、事件与后台服务
- [轻量世界与共享 Tick 逻辑](simulation.md) — 独立构建、随机刻示例与可替换范围
- [兼容性边界与验收基线](compatibility.md) — 26.1 刻顺序、更新语义、验证分级与当前能力边界

## 核心子系统手册
- **存档与投影**：[Anvil 存档与持久化](storage.md) · [Litematic 投影导入](litematic.md)
- **光照与世界生成**：[光照引擎](light-engine.md) · [世界生成模型](worldgen-model.md) · [世界生成区块调度](worldgen-chunk-scheduling-design.md)
- **流体**：[流体测试规格](fluid-testing.md) · [流体验收证据](fluid-acceptance.md)
- **实体与 AI**：[实体、物理与刷怪](entities.md)
- **网络与工具**：[协议 775 服务端](protocol775.md) · [轻量调试客户端](client.md)
- **性能与底层结构**：[性能分析与基准](performance.md) · [哈希表选型](hash-tables.md)
