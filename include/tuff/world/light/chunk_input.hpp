#pragma once
// 统一光照输入构建：ProtoChunk 与 World::Chunk 都继承 BaseChunk，共用同一套
// 区段/群系/代次数据。光照路径不再按 chunk 类型分支，只依赖 BaseChunk。

#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/light/optical.hpp"
#include "tuff/world/light/snapshot.hpp"

#include <optional>

namespace tuff {

// 从统一区块基类构建 LightService 提交载荷：只登记元数据（绝不复制几何），
// 工作线程通过 `chunkHandle` 或 `World` 直读回调按区段取实时数据。
// 调用方负责设置 lifecycleEpoch。
LightChunkInput buildLightChunkInput(
    const BaseChunk &chunk, std::optional<PersistedChunkLight> persistedLight = std::nullopt,
    std::shared_ptr<const BaseChunk> chunkHandle = {});

} // namespace tuff
