#pragma once
// 阶段 B（玩法行为装配）集中入口：在 `tuff_core` 内按 26.1 原版精确顺序
// 幂等注册所有方块与物品行为绑定器及自定义 NBT 解析器。
namespace tuff {

// Complete registration before publishing gameplay caches to worker threads.
// Binders may query either registry and must tolerate replay after failure.
void registerGameplayBehaviours();

namespace detail {
struct GameplayBindingsAutoRegister {
  GameplayBindingsAutoRegister() { registerGameplayBehaviours(); }
};
} // namespace detail

} // namespace tuff
