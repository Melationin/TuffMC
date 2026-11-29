#pragma once
// 方块体素形状与几何连接更新：提供按状态缓存的碰撞/轮廓 `VoxelShape`、
// 面支撑强度（`SupportType`）判定，以及墙、栅栏、铁栏杆/玻璃板、楼梯的形状更新逻辑。
#include "redstone/world/level/collision_context.hpp"
#include "redstone/world/level/world.hpp"
#include <vector>
namespace redstone {
// 对应原版 `SupportType`：分别检查方块面是否覆盖整面（`Full`）、
// 中心 2x2 像素（`Center`，如火把）或外圈 2 像素框（`Rigid`，如铁轨支撑）。
enum class SupportType { Full, Center, Rigid };
// 静态方块状态的碰撞形状不可变，因此按 `BlockState::Id` 懒构造并长期缓存：
// 返回的引用在进程生命周期内始终有效（对齐原版 `BlockStateBase`），避免热路径反复分配 `VoxelShape`。
const VoxelShape &collisionShape(const BlockState &);
// 获取方块轮廓形状（部分方块如红石线、按钮无碰撞体但仍有可交互轮廓）。
VoxelShape outlineShape(const BlockState &);
// 位置敏感的碰撞形状查询：专门处理 `MOVING_PISTON` 等需要读取 `World::pistonEntities`
// 实时推进进度与 `pistonNoClip` 标志的动态形状。
//
// 该重载等价于 `collisionShape(world, pos, state, CollisionContext::empty())`
//（即原版 `CollisionContext.empty()` 语义）：无实体、不持物、`isAbove` 取默认值。
VoxelShape collisionShape(World &, Pos, const BlockState &);
// 对应 `BlockBehaviour.BlockStateBase.getCollisionShape(BlockGetter, BlockPos,
// CollisionContext)`（26.1）。
//
// 先派发到方块的 `BlockBehaviours::GetCollisionShapeFn` 槽位（`nullptr` 时回退到
// `getShape` 再回退到静态 `collisionShape(state)`，对应原版
// `hasCollision ? state.getShape(level, pos) : Shapes.empty()`），
// `MOVING_PISTON` 的活塞动态形状优先于槽位。
VoxelShape collisionShape(World &, Pos, const BlockState &,
                          const CollisionContext &);
// 对应 `BlockBehaviour.BlockStateBase.getShape(BlockGetter, BlockPos, CollisionContext)`：
// 轮廓形状（`getShape`）的上下文敏感版本，派发到
// `BlockBehaviours::GetShapeFn` 槽位。
VoxelShape outlineShape(World &, Pos, const BlockState &,
                        const CollisionContext &);
// 对应 `BlockBehaviour.BlockStateBase.getCollisionShape(BlockGetter, BlockPos,
// CollisionContext)` 与 `getShape(...)` 的方块覆写分发表。
//
// 这两个槽位放在这里而不是 `BlockBehaviours`：`block.hpp` 不能依赖
// `engine_types.hpp` 的 `VoxelShape`（`engine_types.hpp` 反过来包含 `block.hpp`）。
// 槽位在进程启动期由 `detail::bindBlockShapeBehaviours` 一次性绑定。
struct BlockShapeBehaviours {
  // `nullptr` 表示该方块没有覆写 `getCollisionShape`：调用方回退到 `getShape`，
  // 再回退到静态 `collisionShape(state)`（等价于原版
  // `hasCollision ? state.getShape(level, pos) : Shapes.empty()`）。
  using GetCollisionShapeFn = VoxelShape (*)(World &world, Pos pos,
                                             const BlockState &state,
                                             const CollisionContext &context);
  using GetShapeFn = VoxelShape (*)(World &world, Pos pos,
                                    const BlockState &state,
                                    const CollisionContext &context);

  GetCollisionShapeFn getCollisionShape = nullptr;
  GetShapeFn getShape = nullptr;
};

// 查询某个方块注册期绑定的形状覆写表（未注册时返回全 `nullptr` 的静态实例）。
const BlockShapeBehaviours &blockShapeBehaviours(const Block &block);

namespace detail {
// 按当前已注册方块数重建形状覆写表（在 `Blocks` 静态注册完成后调用一次）。
void resizeBlockShapeBehaviours(std::size_t blockCount);
// 为单个方块绑定 `GetCollisionShapeFn` / `GetShapeFn` 槽位
//（在 `bindBlockBehaviours` 之后逐方块调用）。
void bindBlockShapeBehaviours(Block &block);
} // namespace detail

// 判定静态方块状态指定朝向的面是否满足 `SupportType` 支撑要求。
bool faceSturdy(const BlockState &, Direction,
                SupportType = SupportType::Full);
// 位置敏感的面支撑判定：当目标为 `MOVING_PISTON` 时会先构造其当前帧的动态碰撞形状。
bool faceSturdy(World &, Pos, const BlockState &, Direction,
                SupportType = SupportType::Full);
// 上下文敏感的面支撑判定（`getCollisionShape(level, pos, context)` -> `faceSturdy`）。
bool faceSturdy(World &, Pos, const BlockState &, Direction,
                const CollisionContext &, SupportType = SupportType::Full);
// 判定失活珊瑚扇/墙扇能否附着在相邻支撑面上。
bool coralCanSurvive(World &, Pos, const BlockState &);
// 判定是否为铁栏杆、铜栏杆或玻璃板类薄片连接方块。
bool isIronBarsBlock(const BlockState &);
// 对应原版 `Block.isExceptionForConnection`：树叶、屏障、南瓜、西瓜、潜影盒等
// 即使具有完整实体面，也不应与墙、栅栏或铁栏杆相连。
bool isExceptionForConnection(const BlockState &);
// 判定是否为铜格栅（含氧化与涂蜡变体）或 16 色染色玻璃方块。
bool isCopperGrate(const Block &);
bool isStainedGlass(const Block &);
// 对应原版 26.1 `BlockStateBase.isSuffocating(BlockGetter, BlockPos)`：
// 默认 `blocksMotion(state) && isCollisionShapeFullBlock`，并按 `Blocks.java` 逐方块覆盖
//（玻璃/染色玻璃/遮光玻璃/树叶/铜格栅/红树根/移动活塞为 false；耕地/灵魂沙/土径/泥巴为 true；
// 未伸出活塞为 true；潜影盒关闭时为 true）。
bool isSuffocating(const World &, Pos, const BlockState &);
// 判定栅栏门在给定水平方向上是否允许与墙/栅栏形成连接（朝向需垂直于连接轴）。
bool fenceGateConnectsToDirection(const BlockState &, Direction);
// 墙、栅栏、铁栏杆/玻璃板与楼梯的形状更新辅助函数。
// 分别提供直接读取世界与传入 `capturedNeighbor` 两种重载，后者用于在 `updateShape`
// 回调中严格复用更新链捕获到的邻居快照，保持与原版一致的更新时序。
BlockState wallUpdateShape(World &, Pos, const BlockState &, Direction);
BlockState wallUpdateShape(World &, Pos, const BlockState &, Direction,
                           const BlockState &capturedNeighbor);
BlockState fenceUpdateShape(World &, Pos, const BlockState &, Direction);
BlockState fenceUpdateShape(World &, Pos, const BlockState &, Direction,
                            const BlockState &capturedNeighbor);
BlockState ironBarsUpdateShape(World &, Pos, const BlockState &, Direction);
BlockState ironBarsUpdateShape(World &, Pos, const BlockState &, Direction,
                               const BlockState &capturedNeighbor);
BlockState stairUpdateShape(World &, Pos, const BlockState &);
BlockState stairUpdateShape(World &, Pos, const BlockState &, Direction,
                            const BlockState &capturedNeighbor);
} // namespace redstone
