# Tuff 文档索引

本目录按**当前活跃设计/参考手册**与**历史归档记录**分层组织。项目总览见 [../README.md](../README.md)，工程约束见 [../AGENTS.md](../AGENTS.md)，分期路线见 [../PLAN.md](../PLAN.md)。

## 核心架构与边界
- [架构总览](architecture.md) — Tuff C++20 分层设计、零虚表对象模型、统一 Codec、`World::tick` 阶段流水线与事件系统
- [兼容性边界与验收基线](compatibility.md) — 26.1 刻顺序、更新语义、当前覆盖面与已知差异

## 核心子系统手册
- **存档与投影**
  - [Anvil 存档与持久化](storage.md) — 26.1 区域文件、区块编解码、计划刻与方块实体持久化
  - [Litematic 投影导入](litematic.md) — 投影读取、坐标变换与离线回放
- **光照与世界生成**
  - [光照引擎](light-engine.md) — 双光层（方块光/天空光）、`LightService` 后台线程交接、Anvil 持久化与协议包
  - [世界生成模型](worldgen-model.md) — 密度函数、噪声路由、生物群系源与区块状态机
  - [世界生成区块调度设计](worldgen-chunk-scheduling-design.md) — `WorldGenScheduler` 并行阶段推进与落盘
- **流体**
  - [流体测试规格](fluid-testing.md) — 水/岩浆状态、计划刻、传播、反应与宿主测试矩阵
  - [流体验收证据](fluid-acceptance.md) — 源码对照、C++ 回归与真服差分覆盖记录
- **实体与刷怪**
  - [实体、铁轨与物品](entities.md) — 简单实体物理、铁轨、TNT 爆炸、矿车与掉落体系
  - [生物生成设计](spawn/mob_spawning_implementation.md) · [计划](spawn/mob_spawning_plan.md) · [测试计划](spawn/mob_spawning_testing_plan.md)
- **网络与工具**
  - [协议 775 服务端](protocol775.md) — `tuff_server` 启动参数、数据包范围、区块广播与交互边界
  - [轻量调试客户端](client.md) — `tuff_client`（Windows OpenGL 调试入口）
- **性能与底层数据结构**
  - [性能分析与基准](performance.md) — 世吞负载、分配器、区段缓存与热点优化记录
  - [哈希表选型与评估](hash-tables.md) — `FlatHashMap` / `PosMap` 选型依据

## 历史归档（`docs/archive/`）
历史阶段性交接文档、已完成分批规划与早期单次审计记录已统一归档至 `docs/archive/`（保留原始日期与历史上下文，不再作为当前规范入口）：
- 方块功能分批报告：`archive/batch1-infrastructure.md` … `archive/batch6-leaves-eyeblossom-light-docs.md`、`archive/block-functionality-plan.md`
- 早期规划与交接：`archive/handover.md`、`archive/entity-implementation-plan.md`、`archive/worldgen-implementation-plan.md`
- 早期专项审计与性能报告：`archive/update-order-audit.md`、`archive/safesave-order-coverage.md`、`archive/light-propagation-wsl.md`、`archive/wsl-light-performance.md`、`archive/worldgen-perf-analysis.md`
