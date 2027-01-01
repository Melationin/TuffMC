#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "network/session_internal.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/network/protocol_sync.hpp"

namespace tuff::net {
namespace {

/// 对应原版 `ChunkTrackingView.isWithinDistance(..., includeNeighbors=false)`（`ChunkTrackingView.java:70-82`）。
bool isChunkWithinTrackingView(int centerX, int centerZ, int viewDistance,
                               int chunkX, int chunkZ) noexcept {
  const long long dx = std::max<long long>(
      0, std::abs(static_cast<long long>(chunkX) - centerX) - 1);
  const long long dz = std::max<long long>(
      0, std::abs(static_cast<long long>(chunkZ) - centerZ) - 1);
  const long long distSq = dx * dx + dz * dz;
  const long long radiusSq =
      static_cast<long long>(viewDistance) * static_cast<long long>(viewDistance);
  return distSq < radiusSq;
}

/// 对应原版 `ChunkMap.TrackedEntity.getEffectiveRange()`：返回实体的有效追踪半径（区块数），0 表示不向客户端同步（如 `minecraft:marker`）。
int effectiveEntityTrackingRangeChunks(const Entity &e) {
  int range = e.type().clientTrackingRange;
  if (range <= 0 || !e.isVehicle())
    return range;
  auto passengers = e.getPassengers();
  std::size_t idx = 0;
  while (idx < passengers.size()) {
    const auto &p = passengers[idx++];
    if (!p || p->isRemoved())
      continue;
    range = std::max(range, p->type().clientTrackingRange);
    const auto sub = p->getPassengers();
    passengers.insert(passengers.end(), sub.begin(), sub.end());
  }
  return range;
}

} // namespace
void Session::blockUpdate(Pos p, const BlockState &) {
  if (phase_ == Phase::Play && hasChunk(p))
    changedBlocks_.push_back({static_cast<std::uint64_t>(packSectionPos(p)),
                              static_cast<std::uint32_t>(changedBlocks_.size()),
                              packSectionLocal(p)});
}
void Session::flushBlockUpdates() {
  if (changedBlocks_.empty())
    return;
  // ChunkHolder.broadcastChanges accumulates one SectionPos -> ShortSet map and
  // emits a single block_update when a section only has one change, otherwise
  // one section_blocks_update. The states are read from the current section at
  // broadcast time, like ClientboundSectionBlocksUpdatePacket's constructor.
  auto changes = std::exchange(changedBlocks_, {});
  // TODO: vanilla's cross-chunk order depends on ChunkHolder identity hashes.
  // Use coordinate order across chunks and vanilla's bottom-up order within each.
  std::sort(changes.begin(), changes.end(), [](const auto &a, const auto &b) {
    constexpr auto signs = (1ull << 63) | (1ull << 41) | (1ull << 19);
    if (a.section != b.section)
      return (a.section ^ signs) < (b.section ^ signs);
    return a.order < b.order;
  });
  SectionChanges locals;
  for (std::size_t i = 0; i < changes.size();) {
    const auto section = static_cast<std::int64_t>(changes[i].section);
    std::size_t j = i + 1;
    while (j < changes.size() && changes[j].section == changes[i].section)
      ++j;
    const auto first = changes[i].local;
    const Pos firstPos = unpackSectionBlock(section, first);
    if (j - i == 1) {
      sendBlockUpdate(firstPos);
      i = j;
      continue;
    }
    // Every position in a section belongs to the same chunk.
    if (hasChunk(firstPos)) {
      locals.reset();
      for (auto k = i; k < j; ++k)
        locals.add(changes[k].local);
      if (locals.size() == 1) {
        sendBlockUpdate(firstPos);
        i = j;
        continue;
      }
      Writer out;
      out.i64(section);
      out.varInt(locals.size());
      try {
        locals.forEach([&](std::uint16_t local) {
          const auto stateId = data_.registry.stateId(
              world_->getBlock(unpackSectionBlock(section, local)));
          out.varLong((static_cast<std::int64_t>(stateId) << 12) | local);
        });
      } catch (const ProtocolError &) {
        disconnect("Unsupported block state for protocol 775");
        return;
      }
      packet(data_.playClientbound.sectionBlocksUpdate, std::move(out));
    }
    i = j;
  }
  // Reuse capacity unless a callback recorded another change during broadcast.
  if (changedBlocks_.empty()) {
    changes.clear();
    changedBlocks_.swap(changes);
  }
}
void Session::sendBlockUpdate(Pos p) {
  if (phase_ != Phase::Play || !hasChunk(p))
    return;
  try {
    Writer out;
    out.position(p);
    out.varInt(data_.registry.stateId(world_->getBlock(p)));
    packet(data_.playClientbound.blockUpdate, std::move(out));
  } catch (const ProtocolError &) {
    disconnect("Unsupported block state for protocol 775");
  }
}
void Session::blockEvent(const BlockEvent &event) {
  const Vec3 origin{double(event.pos.x), double(event.pos.y), double(event.pos.z)};
  if (phase_ != Phase::Play || (playerPos() - origin).lengthSqr() >= 64.0 * 64.0)
    return;
  const auto block = data_.blockIds.find(event.block.str());
  if (block == data_.blockIds.end()) {
    disconnect("Unsupported block event for protocol 775");
    return;
  }
  Writer out;
  out.position(event.pos);
  out.u8(static_cast<std::uint8_t>(event.type));
  out.u8(static_cast<std::uint8_t>(event.data));
  out.varInt(block->second);
  packet(data_.playClientbound.blockEvent, std::move(out));
}
void Session::levelEvent(const LevelEventBroadcast &event, bool sameDimension) {
  if (phase_ != Phase::Play)
    return;
  Pos effectivePos = event.pos;
  if (event.globalEvent) {
    // 对应 ServerLevel.globalLevelEvent：同维 >= 32 格按方向截断至 32 格，跨维落于玩家当前位置。
    Vec3 soundPos;
    if (sameDimension) {
      const Vec3 centerOfBlock{static_cast<double>(event.pos.x) + 0.5,
                               static_cast<double>(event.pos.y) + 0.5,
                               static_cast<double>(event.pos.z) + 0.5};
      const Vec3 diff = centerOfBlock - playerPos();
      const double distSqr = diff.lengthSqr();
      if (distSqr < 32.0 * 32.0) {
        soundPos = centerOfBlock;
      } else {
        const double dist = std::sqrt(distSqr);
        const Vec3 dir = dist < 1.0e-5
                             ? Vec3{}
                             : Vec3{diff.x / dist, diff.y / dist, diff.z / dist};
        soundPos = playerPos() + Vec3{dir.x * 32.0, dir.y * 32.0, dir.z * 32.0};
      }
    } else {
      soundPos = playerPos();
    }
    effectivePos = Pos{static_cast<int>(std::floor(soundPos.x)),
                       static_cast<int>(std::floor(soundPos.y)),
                       static_cast<int>(std::floor(soundPos.z))};
  } else {
    if (!sameDimension)
      return;
    if (event.excludeEntityId && *event.excludeEntityId == options_.playerId)
      return;
    const Vec3 origin{static_cast<double>(event.pos.x),
                      static_cast<double>(event.pos.y),
                      static_cast<double>(event.pos.z)};
    if ((playerPos() - origin).lengthSqr() >= 64.0 * 64.0)
      return;
  }
  try {
    Writer out;
    out.data = encodeLevelEventPayload(event, effectivePos, data_.registry);
    packet(data_.playClientbound.levelEvent, std::move(out));
  } catch (const ProtocolError &e) {
    if (diagnostic)
      diagnostic(e.what());
  }
}
void Session::playSound(const SoundBroadcast &event) {
  if (phase_ != Phase::Play)
    return;
  if (event.excludeEntityId && *event.excludeEntityId == options_.playerId)
    return;
  float range = event.volume > 1.0f ? 16.0f * event.volume : 16.0f;
  if (event.fixedRange) {
    range = *event.fixedRange;
  } else if (const auto regRange =
                 data_.registry.soundFixedRange(event.soundId)) {
    range = *regRange;
  }
  const double rangeD = static_cast<double>(range);
  if ((playerPos() - event.pos).lengthSqr() >= rangeD * rangeD)
    return;
  try {
    Writer out;
    out.data = encodeSoundPayload(event, data_.registry);
    packet(data_.playClientbound.sound, std::move(out));
  } catch (const ProtocolError &e) {
    if (diagnostic)
      diagnostic(e.what());
  }
}
void Session::playEntitySound(const EntitySoundBroadcast &event) {
  if (phase_ != Phase::Play)
    return;
  if (event.excludeEntityId && *event.excludeEntityId == options_.playerId)
    return;
  float range = event.volume > 1.0f ? 16.0f * event.volume : 16.0f;
  if (event.fixedRange) {
    range = *event.fixedRange;
  } else if (const auto regRange =
                 data_.registry.soundFixedRange(event.soundId)) {
    range = *regRange;
  }
  const double rangeD = static_cast<double>(range);
  if ((playerPos() - event.entityPos).lengthSqr() >= rangeD * rangeD)
    return;
  try {
    Writer out;
    out.data = encodeSoundEntityPayload(event, data_.registry);
    packet(data_.playClientbound.soundEntity, std::move(out));
  } catch (const ProtocolError &e) {
    if (diagnostic)
      diagnostic(e.what());
  }
}
void Session::sendParticles(const ParticleBroadcast &event) {
  if (phase_ != Phase::Play)
    return;
  if (event.targetEntityId && *event.targetEntityId != options_.playerId)
    return;
  // 对应 ServerLevel.sendParticles -> BlockPos.closerToCenterThan(pos, overrideLimiter ? 512 : 32)。
  const Pos playerBlockPos{static_cast<int>(std::floor(playerPos().x)),
                           static_cast<int>(std::floor(playerPos().y)),
                           static_cast<int>(std::floor(playerPos().z))};
  const double dx = static_cast<double>(playerBlockPos.x) + 0.5 - event.pos.x;
  const double dy = static_cast<double>(playerBlockPos.y) + 0.5 - event.pos.y;
  const double dz = static_cast<double>(playerBlockPos.z) + 0.5 - event.pos.z;
  const double maxDist = event.overrideLimiter ? 512.0 : 32.0;
  if (dx * dx + dy * dy + dz * dz >= maxDist * maxDist)
    return;
  try {
    Writer out;
    out.data = encodeLevelParticlesPayload(event, data_.registry);
    packet(data_.playClientbound.levelParticles, std::move(out));
  } catch (const ProtocolError &e) {
    if (diagnostic)
      diagnostic(e.what());
  }
}
void Session::sendBlockEntityData(Pos pos, int typeId,
                                  const Bytes &networkNbt) {
  if (phase_ != Phase::Play || typeId < 0 || !hasChunk(pos))
    return;
  Writer out;
  out.data = encodeBlockEntityData(pos, typeId, networkNbt);
  packet(data_.playClientbound.blockEntityData, std::move(out));
}
void Session::blockEntityUpdated(const BlockEntity &be) {
  if (phase_ != Phase::Play || be.removed || !hasChunk(be.pos))
    return;
  std::optional<Bytes> payload =
      encodeBlockEntityUpdatePacket(be, data_.registry);
  if (!payload)
    return;
  Writer out;
  out.data = std::move(*payload);
  packet(data_.playClientbound.blockEntityData, std::move(out));
}
void Session::explosion(Vec3 center, float radius, int blockCount) {
  std::optional<Vec3> knockback;
  if (world_ && playerEntity_) {
    for (const auto &hp : world_->lastExplosionResult().hitPlayers) {
      if (hp.entityId == playerEntity_->id) {
        knockback = hp.knockback;
        break;
      }
    }
  }
  explosion(center, radius, blockCount, knockback);
}
void Session::explosion(Vec3 center, float radius, int blockCount,
                        std::optional<Vec3> playerKnockback) {
  if (phase_ != Phase::Play || (playerPos() - center).lengthSqr() >= 64.0 * 64.0)
    return;
  const auto &ids = data_.explosionEffectIds;
  const auto effectId = [&](std::string_view name) {
    return ids.find(name)->second;
  };
  Writer out;
  out.f64(center.x);
  out.f64(center.y);
  out.f64(center.z);
  out.f32(radius);
  out.i32(blockCount);
  out.bool_(playerKnockback.has_value());
  if (playerKnockback) {
    out.f64(playerKnockback->x);
    out.f64(playerKnockback->y);
    out.f64(playerKnockback->z);
  }
  out.varInt(effectId(radius < 2.0f ? "explosion" : "explosion_emitter"));
  out.varInt(effectId("sound") + 1); // Registry holder, 0 reserved for inline.
  out.varInt(2);
  // Level.DEFAULT_EXPLOSION_BLOCK_PARTICLES, each with weight 1.
  out.varInt(effectId("poof"));
  out.f32(0.5f);
  out.f32(1.0f);
  out.varInt(1);
  out.varInt(effectId("smoke"));
  out.f32(1.0f);
  out.f32(1.0f);
  out.varInt(1);
  packet(data_.playClientbound.explode, std::move(out));
}
void Session::sendBlockDestruction(int breakerEntityId, Pos pos, int progress) {
  if (phase_ != Phase::Play || closed())
    return;
  if (breakerEntityId == (playerEntity_ ? playerEntity_->id : options_.playerId))
    return;
  const double xd = static_cast<double>(pos.x) - playerPos().x;
  const double yd = static_cast<double>(pos.y) - playerPos().y;
  const double zd = static_cast<double>(pos.z) - playerPos().z;
  if (xd * xd + yd * yd + zd * zd >= 32.0 * 32.0)
    return;
  Writer out;
  out.data = encodeBlockDestruction(breakerEntityId, pos,
                                    static_cast<std::uint8_t>(progress));
  packet(data_.playClientbound.blockDestruction, std::move(out));
}
void Session::fallingBlockLanded(int entityId, Pos pos, const BlockState &) {
  // FallingBlockEntity.sendToTrackingPlayers precedes discard. Ordinary chunk
  // dirty broadcasts remain in their existing earlier tick phase.
  if (trackedEntities_.contains(entityId))
    sendBlockUpdate(pos);
}

bool Session::hasManagedChunk(int chunkX, int chunkZ) const {
  return availableChunks_.contains(packChunkPosKey(chunkX, chunkZ));
}

bool Session::hasChunk(Pos p) const {
  return sentChunks_.contains(
      packChunkPosKey(chunkCoord(p.x), chunkCoord(p.z)));
}
bool Session::chunkVisible(std::pair<int, int> chunk) const {
  if (!chunkCenter_)
    return false;
  return isChunkWithinTrackingView(chunkCenter_->first, chunkCenter_->second,
                                   effectiveViewDistance_, chunk.first,
                                   chunk.second);
}
bool Session::isChunkOnTrackedBorder(int chunkX, int chunkZ) const {
  // Matches 26.1 ChunkMap.isChunkOnTrackedBorder (ChunkMap.java:234-248):
  // true iff this chunk is tracked by the player and at least one of its 8
  // neighbors is not tracked. Vanilla ChunkHolder.broadcastChanges sends
  // ClientboundLightUpdatePacket only to borderPlayers (ChunkHolder.java:178-189)
  // because interior chunks recompute light locally from block update packets.
  if (!sentChunks_.contains(packChunkPosKey(chunkX, chunkZ)))
    return false;
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      if ((dx != 0 || dz != 0) &&
          !sentChunks_.contains(packChunkPosKey(chunkX + dx, chunkZ + dz))) {
        return true;
      }
    }
  }
  return false;
}
void Session::queuePendingChunk(std::pair<int, int> chunk) {
  const std::uint64_t key = packChunkPosKey(chunk.first, chunk.second);
  if (sentChunks_.contains(key) || !availableChunks_.contains(key) ||
      !chunkVisible(chunk) ||
      !world_->isChunkLoaded(chunk.first, chunk.second) ||
      std::find(pendingChunks_.begin(), pendingChunks_.end(), chunk) !=
          pendingChunks_.end())
    return;
  pendingChunks_.push_back(chunk);
}
void Session::expireChunk(std::pair<int, int> chunk) {
  const std::uint64_t key = packChunkPosKey(chunk.first, chunk.second);
  const auto token = chunkGenerations_.find(key);
  if (token != chunkGenerations_.end())
    token->second->store(false, std::memory_order_release);
  chunkGenerations_.erase(key);
  sentChunkBlockLight_.erase(key);
  sentChunkSkyLight_.erase(key);
  awaitingLightChunks_.erase(key);
}
void Session::refreshChunkView(bool force) {
  const std::pair center{chunkCoord(playerPos().x), chunkCoord(playerPos().z)};
  if (!force && chunkCenter_ == center)
    return;
  chunkCenter_ = center;
  Writer out;
  out.varInt(center.first);
  out.varInt(center.second);
  packet(data_.playClientbound.setChunkCacheCenter, std::move(out));
  const auto visible = [&](std::pair<int, int> p) {
    return isChunkWithinTrackingView(center.first, center.second,
                                     effectiveViewDistance_, p.first, p.second);
  };
  for (auto it = sentChunks_.begin(); it != sentChunks_.end();) {
    const auto [cx, cz] = unpackChunkPosKey(*it);
    if (visible({cx, cz})) {
      ++it;
      continue;
    }
    out = {};
    // FriendlyByteBuf.writeChunkPos = ChunkPos.toLong, x in the low bits.
    out.i32(cz);
    out.i32(cx);
    packet(data_.playClientbound.forgetLevelChunk, std::move(out));
    expireChunk({cx, cz});
    it = sentChunks_.erase(it);
  }
  pendingChunks_.clear();
  awaitingLightChunks_.clear();
  for (const std::uint64_t packed : availableChunks_) {
    const auto p = unpackChunkPosKey(packed);
    if (visible(p) && !sentChunks_.contains(packed) &&
        world_->isChunkLoaded(p.first, p.second))
      pendingChunks_.push_back(p);
  }
  std::sort(pendingChunks_.begin(), pendingChunks_.end(), [&](auto a, auto b) {
    const auto distance = [&](auto p) {
      const auto dx = p.first - center.first, dz = p.second - center.second;
      return dx * dx + dz * dz;
    };
    if (distance(a) != distance(b))
      return distance(a) < distance(b);
    return a < b;
  });
}
void Session::sendChunkBatch() {
  if (inSendChunkBatch_ || closed())
    return;
  inSendChunkBatch_ = true;
  struct Guard {
    bool &flag;
    ~Guard() { flag = false; }
  } guard{inSendChunkBatch_};
  // A chunk can join after the worker completed but before the next world tick
  // drains publications. This is a nonblocking ownership handoff, never a wait
  // for propagation, and keeps the join packet order chunk-before-position.
  if (world_->lightingEnabled() && world_->lightService())
    world_->lightService()->drainPublished();
  if (closed())
    return;
  if (!options_.unlimitedNetwork) {
    // Matches 26.1 PlayerChunkSender.sendNextChunks (PlayerChunkSender.java:50-74).
    if (unacknowledgedBatches_ >= maxUnacknowledgedBatches_)
      return;
    if (lastChunkQuotaTick_ != connectionTicks_) {
      const float maxBatchSize = std::max(1.0f, desiredChunksPerTick_);
      batchQuota_ =
          std::min(batchQuota_ + desiredChunksPerTick_, maxBatchSize);
      lastChunkQuotaTick_ = connectionTicks_;
    }
    if (batchQuota_ < 1.0f)
      return;
  }
  if (pendingChunks_.empty())
    return;
  if (world_->lightingEnabled() && !options_.sendChunksBeforeLightReady) {
    const auto *service = world_->lightService();
    bool ready = false;
    for (const auto &chunk : pendingChunks_) {
      const auto block =
          service->latestLayerChunk(LightLayer::Block, chunk.first, chunk.second);
      const auto sky =
          service->latestLayerChunk(LightLayer::Sky, chunk.first, chunk.second);
      if (block && block->protocolReady &&
          (!block->skyLightEnabled || (sky && sky->protocolReady))) {
        ready = true;
        break;
      }
    }
    if (!ready) {
      for (const auto &chunk : pendingChunks_)
        if (world_->isChunkLoaded(chunk.first, chunk.second))
          awaitingLightChunks_.insert(
              packChunkPosKey(chunk.first, chunk.second));
      pendingChunks_.clear();
      return;
    }
  }
  const int maxBatchCount =
      options_.unlimitedNetwork
          ? std::numeric_limits<int>::max()
          : std::max(1, static_cast<int>(std::floor(batchQuota_)));
  const int chunkPacket = data_.playClientbound.levelChunkWithLight;
  bool batchStarted = false;
  int count = 0;
  std::size_t bytes = 0;
  while (!pendingChunks_.empty() &&
         (options_.unlimitedNetwork ||
          (count < maxBatchCount && bytes < 2 * 1024 * 1024))) {
    const auto [x, z] = pendingChunks_.front();
    pendingChunks_.pop_front();
    if (!world_->isChunkLoaded(x, z))
      continue;
    const std::uint64_t key = packChunkPosKey(x, z);
    std::shared_ptr<const LightChunkSnapshot> blockLight;
    std::shared_ptr<const LightChunkSnapshot> skyLight;
    if (world_->lightingEnabled()) {
      const auto *service = world_->lightService();
      auto candidateBlock =
          service->latestLayerChunk(LightLayer::Block, x, z);
      auto candidateSky = service->latestLayerChunk(LightLayer::Sky, x, z);
      if (options_.sendChunksBeforeLightReady) {
        if (candidateBlock && candidateBlock->protocolReady)
          blockLight = std::move(candidateBlock);
        if (candidateSky && candidateSky->protocolReady)
          skyLight = std::move(candidateSky);
      } else {
        if (!candidateBlock || !candidateBlock->protocolReady ||
            (candidateBlock->skyLightEnabled &&
             (!candidateSky || !candidateSky->protocolReady))) {
          awaitingLightChunks_.insert(key);
          continue;
        }
        blockLight = std::move(candidateBlock);
        skyLight = std::move(candidateSky);
      }
    }
    if (!batchStarted) {
      packet(data_.playClientbound.chunkBatchStart);
      batchStarted = true;
    }
    // Snapshot on the tick thread (the world is not thread safe), then let the
    // writer thread run the palette/bit packing. The batch-start ordering is
    // preserved because queue items are drained in order.
    auto snapshot = prepareChunkSnapshot(world_->snapshotChunk(x, z),
                                         data_.registry, blockLight, skyLight);
    for (const auto &section : snapshot.sections)
      bytes += section.blocks.heapBytes() + section.biomes.heapBytes() +
               sizeof(SectionSnapshot);
    const auto &registry = data_.registry;
    const auto retainedBytes = snapshot.retainedBytes();
    const auto generation = std::make_shared<std::atomic<bool>>(true);
    // A submitted chunk belongs to the FIFO batch counted by chunk_batch_start
    // and chunk_batch_finished. It must not be cancelled independently. A later
    // forget_level_chunk removes it in order; only dynamic light updates use the
    // lifecycle token for cancellation.
    const int compressionThreshold = activeCompressionThreshold();
    queueDeferred([snapshot = std::move(snapshot), chunkPacket, x, z,
                   &registry, compressionThreshold]() {
      return framePacket(chunkPacket, encodeChunk(snapshot, x, z, registry),
                         compressionThreshold);
    }, retainedBytes);
    if (closed())
      return;
    sentChunks_.emplace(key);
    chunkGenerations_[key] = generation;
    if (blockLight)
      sentChunkBlockLight_[key] = lightLayerVersion(*blockLight);
    if (skyLight)
      sentChunkSkyLight_[key] = lightLayerVersion(*skyLight);
    awaitingLightChunks_.erase(key);
    ++count;
  }
  if (batchStarted) {
    Writer out;
    out.varInt(count);
    packet(data_.playClientbound.chunkBatchFinished, std::move(out));
    if (!options_.unlimitedNetwork) {
      ++unacknowledgedBatches_;
      batchQuota_ -= static_cast<float>(count);
    }
  }
}
void Session::lightPublished(
    std::shared_ptr<const LightChunkSnapshot> snapshot) {
  try {
    if (closed() || phase_ != Phase::Play || !snapshot ||
        !snapshot->protocolReady || !snapshot->layer)
      return;
    const std::pair chunk{snapshot->chunkX, snapshot->chunkZ};
    const std::uint64_t key = packChunkPosKey(chunk.first, chunk.second);
    if (awaitingLightChunks_.contains(key)) {
      const auto *service = world_->lightService();
      const auto block = service
                             ? service->latestLayerChunk(LightLayer::Block,
                                                         chunk.first, chunk.second)
                             : nullptr;
      const auto sky = service
                           ? service->latestLayerChunk(LightLayer::Sky,
                                                       chunk.first, chunk.second)
                           : nullptr;
      if (block && block->protocolReady &&
          (!block->skyLightEnabled || (sky && sky->protocolReady))) {
        awaitingLightChunks_.erase(key);
        queuePendingChunk(chunk);
      }
      return;
    }
    if (!sentChunks_.contains(key))
      return;
    auto &byLayer = *snapshot->layer == LightLayer::Block
                        ? sentChunkBlockLight_
                        : sentChunkSkyLight_;
    auto previous = byLayer.find(key);
    ProtocolLightUpdate update;
    if (previous == byLayer.end()) {
      if (!options_.sendChunksBeforeLightReady)
        return;
      update = prepareLayerLightUpdate(snapshot, *snapshot->layer, nullptr);
      byLayer.emplace(key, lightLayerVersion(*snapshot));
    } else {
      if (snapshot->revision <= previous->second.revision)
        return;
      if (snapshot->lifecycleEpoch != previous->second.lifecycleEpoch ||
          snapshot->chunkX != previous->second.chunkX ||
          snapshot->chunkZ != previous->second.chunkZ)
        throw ProtocolError("stale light layer lifecycle reached the session");
      // Matches 26.1 ChunkHolder.broadcastChanges (ChunkHolder.java:178-189) &
      // ChunkMap.getPlayers(pos, /*borderOnly=*/true) (ChunkMap.java:1116-1127):
      // dynamic light updates are only broadcast for chunks on the player's
      // tracked border; interior chunks rely on client-side light recalculation
      // triggered by block update packets. Still advance the tracked revision so
      // a chunk that later becomes a border chunk sends a minimal delta.
      if (!isChunkOnTrackedBorder(chunk.first, chunk.second)) {
        previous->second = lightLayerVersion(*snapshot);
        return;
      }
      update = snapshot->deltaBaseRevision == previous->second.revision
                   ? prepareLayerLightUpdate(snapshot, *snapshot->layer,
                                             &previous->second)
                   : prepareLayerLightUpdate(snapshot, *snapshot->layer);
      previous->second = lightLayerVersion(*snapshot);
    }
    if (update.sky.dataSections.empty() &&
        update.sky.emptySections.empty() &&
        update.block.dataSections.empty() &&
        update.block.emptySections.empty())
      return;
    const auto generation = chunkGenerations_.find(key);
    if (generation == chunkGenerations_.end())
      return;
    const auto token = generation->second;
    const int packetId = data_.playClientbound.lightUpdate;
    const auto retained = update.retainedBytes();
    const int compressionThreshold = activeCompressionThreshold();
    queueDeferred([update = std::move(update), packetId, token,
                   compressionThreshold]() {
      if (!token->load(std::memory_order_acquire))
        return Bytes{};
      return framePacket(packetId, encodeLightUpdate(update),
                         compressionThreshold);
    }, retained, [token] {
      return token->load(std::memory_order_acquire);
    });
  } catch (const ProtocolError &) {
    disconnect("Light update failed for this connection");
  }
}
void Session::lightChunkLifecycle(int chunkX, int chunkZ, bool loaded) {
  if (closed() || phase_ != Phase::Play)
    return;
  const std::pair chunk{chunkX, chunkZ};
  const std::uint64_t key = packChunkPosKey(chunkX, chunkZ);
  if (!loaded) {
    const bool hadSentChunk = sentChunks_.contains(key);
    expireChunk(chunk);
    std::erase(pendingChunks_, chunk);
    awaitingLightChunks_.erase(key);
    if (hadSentChunk) {
      sentChunks_.erase(key);
      try {
        Writer out;
        // FriendlyByteBuf.writeChunkPos = ChunkPos.toLong, x low bits.
        out.i32(chunkZ);
        out.i32(chunkX);
        packet(data_.playClientbound.forgetLevelChunk, std::move(out));
      } catch (const ProtocolError &) {
        disconnect("Explicit chunk unload failed for this connection");
      }
    }
    return;
  }
  if (!availableChunks_.contains(key) || !chunkVisible(chunk) ||
      !world_->isChunkLoaded(chunkX, chunkZ))
    return;
  const auto *service = world_->lightService();
  const auto block = service
                         ? service->latestLayerChunk(LightLayer::Block,
                                                     chunkX, chunkZ)
                         : nullptr;
  const auto sky = service
                       ? service->latestLayerChunk(LightLayer::Sky,
                                                   chunkX, chunkZ)
                       : nullptr;
  if (options_.sendChunksBeforeLightReady ||
      (block && block->protocolReady &&
       (!block->skyLightEnabled || (sky && sky->protocolReady)))) {
    queuePendingChunk(chunk);
    if (options_.unlimitedNetwork)
      sendChunkBatch();
  } else
    awaitingLightChunks_.insert(key);
}

void Session::setManagedResidencyProvider(
    std::function<bool(int, int)> resident,
    std::function<std::vector<std::pair<int, int>>()> chunks,
    bool syncImmediately) {
  managedResidency_ = std::move(resident);
  managedChunks_ = std::move(chunks);
  if (closed() || !syncImmediately)
    return;
  if (phase_ != Phase::Play) {
    // Provider installation commonly happens during Handshake. Do not encode
    // Play packets before the configuration transition. The first join() syncs
    // the current resident snapshot.
    return;
  }
  syncManagedResidency();
}

void Session::syncManagedResidency() {
  if (!managedChunks_)
    return;
  phmap::flat_hash_set<std::uint64_t> snapshot;
  for (const auto &chunk : managedChunks_())
    if (!managedResidency_ ||
        managedResidency_(chunk.first, chunk.second))
      snapshot.insert(packChunkPosKey(chunk.first, chunk.second));
  for (const std::uint64_t key : managedPendingResidency_)
    snapshot.insert(key);
  managedPendingResidency_.clear();
  availableChunks_ = std::move(snapshot);
}

void Session::managedChunkResidency(int chunkX, int chunkZ, bool resident) {
  if (closed())
    return;
  const std::pair chunk{chunkX, chunkZ};
  const std::uint64_t key = packChunkPosKey(chunkX, chunkZ);
  if (phase_ != Phase::Play) {
    if (resident)
      managedPendingResidency_.insert(key);
    else
      managedPendingResidency_.erase(key);
    return;
  }
  if (resident) {
    availableChunks_.insert(key);
    if (chunkCenter_ && chunkVisible(chunk) &&
        world_->isChunkLoaded(chunkX, chunkZ)) {
      queuePendingChunk(chunk);
      if (options_.unlimitedNetwork)
        sendChunkBatch();
    }
    return;
  }
  availableChunks_.erase(key);
  expireChunk(chunk);
  std::erase(pendingChunks_, chunk);
  awaitingLightChunks_.erase(key);
  if (sentChunks_.erase(key) != 0) {
    try {
      Writer out;
      out.i32(chunkZ);
      out.i32(chunkX);
      packet(data_.playClientbound.forgetLevelChunk, std::move(out));
    } catch (const ProtocolError &) {
      disconnect("Explicit chunk unload failed for this connection");
    }
  }
}


// A world broadcast advances one baseline per entity and compatible set of
// viewers. Pairings hold it alive between ticks. A new spawn, skipped broadcast
// or a different protocol registry must never advance another client's clocks.
struct Session::TrackingState {
  Vec3 base{}, lastMovement{};
  std::uint64_t lastMotionRevision = 0, lastDataRevision = 0;
  std::uint32_t tickCount = 0;
  int teleportDelay = 0;
  std::uint8_t yRot = 0, xRot = 0, yHeadRot = 0;
  bool wasOnGround = false;
  using Equipment = std::array<ItemStack, static_cast<std::size_t>(EquipmentSlot::Count)>;
  std::shared_ptr<const Equipment> equipment;
  std::shared_ptr<const std::vector<int>> passengers;

  bool matches(const TrackingState &other) const {
    const auto same = [](const auto &a, const auto &b) {
      return a == b || (a && b && *a == *b);
    };
    return tickCount == other.tickCount && teleportDelay == other.teleportDelay &&
           lastMotionRevision == other.lastMotionRevision &&
           lastDataRevision == other.lastDataRevision &&
           base.x == other.base.x && base.y == other.base.y && base.z == other.base.z &&
           lastMovement.x == other.lastMovement.x && lastMovement.y == other.lastMovement.y &&
           lastMovement.z == other.lastMovement.z && yRot == other.yRot &&
           xRot == other.xRot && yHeadRot == other.yHeadRot &&
           wasOnGround == other.wasOnGround && same(equipment, other.equipment) &&
           same(passengers, other.passengers);
  }
};

void Session::trackingPacket(Audience recipients, int id, Writer &&payload) {
  if (recipients.size() <= 1) {
    // Also used by the player's own metadata updates (no audience).
    packet(id, std::move(payload));
    return;
  }
  auto body = std::make_shared<const Bytes>(std::move(payload.data));
  for (Session *viewer : recipients) {
    if (viewer->closed())
      continue;
    OutPacket item;
    item.packetId = id;
    item.sharedPayload = body;
    item.compressionThreshold = viewer->activeCompressionThreshold();
    item.encrypted = viewer->encryptionEnabled_;
    viewer->enqueue(std::move(item));
  }
}

void Session::sendEntityDataValues(
    int entityId, std::span<const EntityDataEntry> entries, Audience recipients) {
  if (entries.empty())
    return;
  Writer values;
  values.varInt(entityId);
  Writer entryOut;
  std::size_t encodedCount = 0;
  for (const auto &entry : entries) {
    entryOut.data.clear();
    entryOut.u8(entry.id);
    entryOut.varInt(static_cast<int>(entry.serializer));
    bool skipEntry = false;
    switch (entry.serializer) {
    case EntityDataSerializer::Byte:
      entryOut.u8(static_cast<std::uint8_t>(std::get<std::int8_t>(entry.value)));
      break;
    case EntityDataSerializer::Int:
      entryOut.varInt(std::get<int>(entry.value));
      break;
    case EntityDataSerializer::Long:
      entryOut.varLong(std::get<std::int64_t>(entry.value));
      break;
    case EntityDataSerializer::Float:
      entryOut.f32(std::get<float>(entry.value));
      break;
    case EntityDataSerializer::String:
      entryOut.string(std::get<std::string>(entry.value));
      break;
    case EntityDataSerializer::Component:
      // `ComponentSerialization.STREAM_CODEC` 在网络上是 NBT 文本组件；本实现的
      // `EntityDataValue` 用 JSON 文本承载，与 OptionalComponent 共用一个编码器。
      nbtText(entryOut, std::get<std::string>(entry.value));
      break;
    case EntityDataSerializer::OptionalComponent: {
      const auto &opt = std::get<std::optional<std::string>>(entry.value);
      entryOut.bool_(opt.has_value());
      if (opt.has_value())
        nbtText(entryOut, *opt);
      break;
    }
    case EntityDataSerializer::ItemStack:
      stack(entryOut, std::get<ItemStack>(entry.value));
      break;
    case EntityDataSerializer::Boolean:
      entryOut.bool_(std::get<bool>(entry.value));
      break;
    case EntityDataSerializer::Rotations: {
      const auto &r = std::get<Rotations3f>(entry.value);
      entryOut.f32(r.x);
      entryOut.f32(r.y);
      entryOut.f32(r.z);
      break;
    }
    case EntityDataSerializer::BlockPos:
      entryOut.position(std::get<Pos>(entry.value));
      break;
    case EntityDataSerializer::OptionalBlockPos: {
      const auto &opt = std::get<std::optional<Pos>>(entry.value);
      entryOut.bool_(opt.has_value());
      if (opt.has_value())
        entryOut.position(*opt);
      break;
    }
    case EntityDataSerializer::Direction:
      entryOut.varInt(static_cast<int>(std::get<Direction>(entry.value)));
      break;
    case EntityDataSerializer::OptionalLivingEntityReference: {
      const auto &opt = std::get<std::optional<EntityUuid>>(entry.value);
      entryOut.bool_(opt.has_value());
      if (opt.has_value()) {
        for (std::int32_t word : *opt)
          entryOut.i32(word);
      }
      break;
    }
    case EntityDataSerializer::BlockState:
      entryOut.varInt(
          data_.registry.stateId(std::get<BlockState>(entry.value)));
      break;
    case EntityDataSerializer::OptionalBlockState: {
      const auto &opt = std::get<std::optional<BlockState>>(entry.value);
      entryOut.varInt(opt.has_value() ? data_.registry.stateId(*opt) : 0);
      break;
    }
    case EntityDataSerializer::OptionalUnsignedInt: {
      const auto &opt = std::get<std::optional<std::uint32_t>>(entry.value);
      entryOut.varInt(opt.has_value() ? static_cast<int>(*opt + 1u) : 0);
      break;
    }
    case EntityDataSerializer::Pose:
      entryOut.varInt(static_cast<int>(std::get<Pose>(entry.value)));
      break;
    case EntityDataSerializer::VillagerData: {
      // `VillagerData.STREAM_CODEC` = holderRegistry(VILLAGER_TYPE) +
      // holderRegistry(VILLAGER_PROFESSION) + VAR_INT(level)。
      const auto &villager = std::get<VillagerDataValue>(entry.value);
      entryOut.varInt(villager.type);
      entryOut.varInt(villager.profession);
      entryOut.varInt(villager.level);
      break;
    }
    // 26.1 的变体/皮肤/状态类序列化器全部是 `ByteBufCodecs.holderRegistry` 或
    // idMapper，线上格式统一为 varInt 注册表/枚举 id；本实现的 `EntityDataValue` 用
    // int 承载该 id，因此在协议层逐个显式列出，避免任何分支落入 default 静默跳过。
    case EntityDataSerializer::CatVariant:
    case EntityDataSerializer::CatSoundVariant:
    case EntityDataSerializer::CowVariant:
    case EntityDataSerializer::CowSoundVariant:
    case EntityDataSerializer::WolfVariant:
    case EntityDataSerializer::WolfSoundVariant:
    case EntityDataSerializer::FrogVariant:
    case EntityDataSerializer::PigVariant:
    case EntityDataSerializer::PigSoundVariant:
    case EntityDataSerializer::ChickenVariant:
    case EntityDataSerializer::ChickenSoundVariant:
    case EntityDataSerializer::ZombieNautilusVariant:
    case EntityDataSerializer::PaintingVariant:
    case EntityDataSerializer::SnifferState:
    case EntityDataSerializer::ArmadilloState:
    case EntityDataSerializer::CopperGolemState:
    case EntityDataSerializer::WeatheringCopperState:
      entryOut.varInt(std::get<int>(entry.value));
      break;
    case EntityDataSerializer::OptionalGlobalPos: {
      // `GlobalPos.STREAM_CODEC` = ResourceKey<DIMENSION>(varInt) + BlockPos。
      const auto &global = std::get<std::optional<GlobalPosValue>>(entry.value);
      entryOut.bool_(global.has_value());
      if (global.has_value()) {
        entryOut.varInt(global->dimension);
        entryOut.position(global->pos);
      }
      break;
    }
    case EntityDataSerializer::Quaternion: {
      // `ByteBufCodecs.QUATERNIONF`：x/y/z/w 四个 float。
      const auto &q = std::get<Quaternionf>(entry.value);
      entryOut.f32(q.x);
      entryOut.f32(q.y);
      entryOut.f32(q.z);
      entryOut.f32(q.w);
      break;
    }
    case EntityDataSerializer::ResolvableProfile: {
      // `ResolvableProfile.STREAM_CODEC` = either(GAME_PROFILE, Partial) + PlayerSkin.Patch。
      // 本实现只产生 Partial 形式（可选名字/可选 UUID + 空 properties + 无皮肤补丁）。
      const auto &profile = std::get<ProfileValue>(entry.value);
      entryOut.bool_(false); // Partial 分支。
      entryOut.bool_(profile.name.has_value());
      if (profile.name.has_value())
        entryOut.string(*profile.name);
      entryOut.bool_(profile.id.has_value());
      if (profile.id.has_value())
        for (std::int32_t word : *profile.id)
          entryOut.i32(word);
      entryOut.varInt(0); // GAME_PROFILE_PROPERTIES: 空表。
      entryOut.bool_(false); // skin patch: body。
      entryOut.bool_(false); // skin patch: cape。
      entryOut.bool_(false); // skin patch: elytra。
      entryOut.bool_(false); // skin patch: model。
      break;
    }
    case EntityDataSerializer::Particle:
    case EntityDataSerializer::Particles: {
      const auto writeParticle = [&](const ParticleOptionValue &p) -> bool {
        const std::string_view typeName =
            data_.registry.particleTypeName(p.typeId);
        if (typeName.empty()) {
          if (diagnostic)
            diagnostic("Skipped unknown Particle typeId in tracking: " +
                       std::to_string(p.typeId));
          return false;
        }
        entryOut.varInt(p.typeId);
        if (typeName == "minecraft:entity_effect" ||
            typeName == "minecraft:tinted_leaves" ||
            typeName == "minecraft:flash") {
          entryOut.i32(p.color);
        } else if (typeName == "minecraft:dragon_breath") {
          entryOut.f32(p.power);
        } else if (typeName == "minecraft:effect" ||
                   typeName == "minecraft:instant_effect") {
          entryOut.i32(p.color);
          entryOut.f32(p.power);
        } else if (typeName == "minecraft:dust") {
          entryOut.i32(p.color);
          entryOut.f32(p.power > 0.0f ? p.power : 1.0f);
        } else if (typeName == "minecraft:dust_color_transition") {
          entryOut.i32(p.color);
          entryOut.i32(p.toColor);
          entryOut.f32(p.power > 0.0f ? p.power : 1.0f);
        } else if (typeName == "minecraft:block" ||
                   typeName == "minecraft:block_marker" ||
                   typeName == "minecraft:falling_dust" ||
                   typeName == "minecraft:dust_pillar" ||
                   typeName == "minecraft:block_crumble") {
          entryOut.varInt(data_.registry.stateId(p.blockState));
        } else if (typeName == "minecraft:item") {
          if (p.item.empty() || !p.item.item()) {
            if (diagnostic)
              diagnostic("Skipped item particle without valid item in tracking");
            return false;
          }
          entryOut.varInt(data_.registry.itemId(p.item.item()));
          entryOut.varInt(p.item.count > 0 ? p.item.count : 1);
          if (p.item.components) {
            writeComponentPatch(entryOut, p.item);
          } else {
            entryOut.varInt(0);
            entryOut.varInt(0);
          }
        } else if (typeName == "minecraft:sculk_charge") {
          entryOut.f32(p.power);
        } else if (typeName == "minecraft:shriek") {
          entryOut.varInt(p.delay);
        } else if (typeName == "minecraft:vibration") {
          const int blockSrcId =
              data_.registry.positionSourceTypeId("minecraft:block");
          entryOut.varInt(blockSrcId >= 0 ? blockSrcId : 0);
          entryOut.position(Pos{});
          entryOut.varInt(std::max(1, p.delay));
        } else if (typeName == "minecraft:trail") {
          entryOut.f64(0.0);
          entryOut.f64(0.0);
          entryOut.f64(0.0);
          entryOut.i32(p.color);
          entryOut.varInt(std::max(1, p.delay));
        }
        return true;
      };

      if (entry.serializer == EntityDataSerializer::Particle) {
        if (!writeParticle(std::get<ParticleOptionValue>(entry.value)))
          skipEntry = true;
      } else {
        const auto &list = std::get<std::vector<ParticleOptionValue>>(entry.value);
        entryOut.varInt(static_cast<int>(list.size()));
        for (const ParticleOptionValue &p : list) {
          if (!writeParticle(p)) {
            skipEntry = true;
            break;
          }
        }
      }
      break;
    }
    case EntityDataSerializer::HumanoidArm:
      entryOut.varInt(std::get<int>(entry.value));
      break;
    case EntityDataSerializer::Vector3: {
      const auto &v = std::get<Vector3f>(entry.value);
      entryOut.f32(v.x);
      entryOut.f32(v.y);
      entryOut.f32(v.z);
      break;
    }
    default:
      if (diagnostic) {
        diagnostic("Skipped unsupported EntityDataSerializer in tracking: " +
                   std::to_string(static_cast<int>(entry.serializer)));
      }
      skipEntry = true;
      break;
    }
    if (!skipEntry) {
      values.raw(entryOut.data);
      ++encodedCount;
    }
  }
  if (encodedCount == 0)
    return;
  values.u8(255);
  trackingPacket(recipients, data_.playClientbound.setEntityData, std::move(values));
}

void Session::sendEntityEquipment(const LivingEntity &living,
                                  TrackingState &state, Audience recipients) {
  constexpr std::size_t count = static_cast<std::size_t>(EquipmentSlot::Count);
  std::array<std::size_t, count> changed{};
  std::size_t size = 0;
  bool equipped = false;
  for (std::size_t i = 0; i < count; ++i) {
    const auto &current = living.getItemBySlot(static_cast<EquipmentSlot>(i));
    equipped |= !current.empty();
    if (state.equipment ? current != (*state.equipment)[i] : !current.empty())
      changed[size++] = i;
  }
  if (!size)
    return;
  Writer out;
  out.varInt(living.id);
  for (std::size_t k = 0; k < size; ++k) {
    const auto i = changed[k];
    out.u8(static_cast<std::uint8_t>(i | (k + 1 < size ? 0x80u : 0u)));
    stack(out, living.getItemBySlot(static_cast<EquipmentSlot>(i)));
  }
  if (equipped) {
    auto snapshot = std::make_shared<TrackingState::Equipment>();
    for (std::size_t i = 0; i < count; ++i)
      (*snapshot)[i] = living.getItemBySlot(static_cast<EquipmentSlot>(i));
    state.equipment = std::move(snapshot);
  } else {
    state.equipment.reset();
  }
  trackingPacket(recipients, data_.playClientbound.setEquipment, std::move(out));
}

void Session::sendPassengers(const Entity &e, TrackingState &state, Audience recipients) {
  if (!e.isVehicle() && !state.passengers)
    return;
  std::vector<int> ids;
  const auto passengers = e.getPassengers();
  ids.reserve(passengers.size());
  for (const auto &p : passengers)
    if (p && !p->isRemoved() && p->id > 0)
      ids.push_back(p->id);
  if (state.passengers ? ids == *state.passengers : ids.empty())
    return;
  Writer out;
  out.varInt(e.id);
  out.varInt(static_cast<int>(ids.size()));
  for (int id : ids)
    out.varInt(id);
  if (ids.empty())
    state.passengers.reset();
  else
    state.passengers = std::make_shared<const std::vector<int>>(std::move(ids));
  trackingPacket(recipients, data_.playClientbound.setPassengers, std::move(out));
}

void Session::sendTakeItemEntity(int collectorId, int targetId, int amount) {
  if (phase_ != Phase::Play)
    return;
  try {
    Writer out;
    out.varInt(targetId);
    out.varInt(collectorId);
    out.varInt(amount);
    packet(data_.playClientbound.takeItemEntity, std::move(out));
  } catch (const ProtocolError &) {
    disconnect("Take item entity packet failed");
  }
}

void Session::sendEntityEvent(int entityId, std::uint8_t eventId,
                              EntityEventScope scope) {
  if (phase_ != Phase::Play || closed())
    return;
  const bool isSelf =
      (playerEntity_ && playerEntity_->id == entityId) ||
      (!playerEntity_ && options_.playerId == entityId);
  switch (scope) {
  case EntityEventScope::TrackingAndSelf:
    if (!trackedEntities_.contains(entityId) && !isSelf)
      return;
    break;
  case EntityEventScope::TrackingOnly:
    if (!trackedEntities_.contains(entityId) || isSelf)
      return;
    break;
  case EntityEventScope::SelfOnly:
    if (!isSelf)
      return;
    break;
  }
  Writer out;
  out.i32(entityId);
  out.u8(eventId);
  packet(data_.playClientbound.entityEvent, std::move(out));
}

void Session::sendReducedDebugInfo(bool reduced) {
  const int targetId = playerEntity_ ? playerEntity_->id : options_.playerId;
  sendEntityEvent(targetId,
                  reduced ? EntityEvent::ReducedDebugInfo
                          : EntityEvent::FullDebugInfo,
                  EntityEventScope::SelfOnly);
}

void Session::sendHurtAnimation(int entityId, float hurtDir) {
  if (phase_ != Phase::Play || closed())
    return;
  if (entityId != (playerEntity_ ? playerEntity_->id : options_.playerId))
    return;
  Writer out;
  out.varInt(entityId);
  out.f32(hurtDir);
  packet(data_.playClientbound.hurtAnimation, std::move(out));
}

void Session::sendAnimate(int entityId, std::uint8_t action) {
  if (phase_ != Phase::Play || closed())
    return;
  if ((action == 0 || action == 3) && playerEntity_ &&
      playerEntity_->id == entityId) {
    return;
  }
  if (!trackedEntities_.contains(entityId) &&
      (!playerEntity_ || playerEntity_->id != entityId))
    return;
  Writer out;
  out.varInt(entityId);
  out.u8(action);
  packet(data_.playClientbound.animate, std::move(out));
}

void Session::sendCooldown(std::string_view itemId, int durationTicks) {
  if (phase_ != Phase::Play || closed() || itemId.empty())
    return;
  std::string normalized(itemId);
  if (normalized.find(':') == std::string::npos)
    normalized.insert(0, "minecraft:");
  Writer out;
  out.string(normalized);
  out.varInt(std::max(0, durationTicks));
  packet(data_.playClientbound.cooldown, std::move(out));
}

void Session::sendSetHealth() {
  if (phase_ != Phase::Play || closed() || !playerEntity_)
    return;
  Writer out;
  out.f32(playerEntity_->health());
  out.varInt(playerEntity_->foodData.foodLevel);
  out.f32(playerEntity_->foodData.saturationLevel);
  packet(data_.playClientbound.setHealth, std::move(out));
  lastSentHealth_ = playerEntity_->health();
  lastSentFoodLevel_ = playerEntity_->foodData.foodLevel;
  lastSentSaturation_ = playerEntity_->foodData.saturationLevel;
  hasSentHealth_ = true;
}

void Session::syncSelfEntityData() {
  if (phase_ != Phase::Play || closed() || !playerEntity_ ||
      playerEntity_->isRemoved()) {
    return;
  }
  playerEntity_->syncDataFields();
  if (playerEntity_->entityData().revision() == lastSelfDataRevision_)
    return;
  const auto dirty =
      playerEntity_->entityData().dirtySince(lastSelfDataRevision_);
  if (!dirty.empty()) {
    sendEntityDataValues(playerEntity_->id, dirty);
    lastSelfDataRevision_ = playerEntity_->entityData().revision();
  }
}

void Session::sendEntitySpawn(const Entity &e, TrackingState &tracked,
                              Audience recipients) {
  const auto *player = dynamic_cast<const ServerPlayer *>(&e);
  const Session *peer = player ? findPeerByEntityId(e.id) : nullptr;
  // 非玩家实体使用真实的持久化 UUID（存档里就是它）；玩家优先使用会话 UUID（离线默认亦为 offlineUuid）。
  const Uuid entityUuid = player
                              ? (peer ? peer->uuid() : offlineUuid(player->username))
                              : uuidFromWords(e.uuid);
  if (player && !knownTabUuids_.contains(entityUuid) &&
      !knownPlayerInfo_.contains(e.id)) {
    if (peer) {
      sendPlayerInfoUpdateFor(*peer, 0x1D);
    } else {
      Writer info;
      info.u8(0x1D); // ADD_PLAYER | UPDATE_GAME_MODE | UPDATE_LISTED | UPDATE_LATENCY
      info.varInt(1);
      session_internal::uuid(info, entityUuid);
      info.string(player->username);
      info.varInt(0);
      info.varInt(player->spectator ? 3 : (player->creative ? 1 : 0));
      info.bool_(true);
      info.varInt(0);
      packet(data_.playClientbound.playerInfoUpdate, std::move(info));
      knownTabUuids_.insert(entityUuid);
      knownPlayerInfo_[e.id] = entityUuid;
    }
  } else if (player && !knownPlayerInfo_.contains(e.id)) {
    knownPlayerInfo_[e.id] = entityUuid;
  }
  Writer out;
  out.varInt(e.id);
  session_internal::uuid(out, entityUuid);
  out.varInt(data_.registry.entityTypeId(e.typeName()));
  out.f64(e.position.x);
  out.f64(e.position.y);
  out.f64(e.position.z);
  lpVector(out, e.deltaMovement);
  out.u8(packDegrees(e.pitch));
  out.u8(packDegrees(e.yaw));
  out.u8(packDegrees(e.getYHeadRot()));
  out.varInt(e.addEntityPacketData(
      [&](const BlockState &state) { return data_.registry.stateId(state); }));
  trackingPacket(recipients, data_.playClientbound.bundleDelimiter, Writer{});
  trackingPacket(recipients, data_.playClientbound.addEntity, std::move(out));

  // ServerEntity pairs the spawn with the non-default synced data.
  auto initialValues = e.entityData().getNonDefaultValues();
  sendEntityDataValues(e.id, initialValues, recipients);
  tracked.lastDataRevision = e.entityData().revision();
  trackingPacket(recipients, data_.playClientbound.bundleDelimiter, Writer{});
  if (const auto *living = dynamic_cast<const LivingEntity *>(&e)) {
    trackingFrame(recipients, encodeLivingAttributes(*living, data_));
    sendEntityEquipment(*living, tracked, recipients);
  }
  sendPassengers(e, tracked, recipients);
  if (e.hasLeash()) {
    if (const auto &ld = e.getLeashData()) {
      if (const auto holder = ld->leashHolder.lock();
          holder && !holder->isRemoved() && holder->id > 0) {
        trackingFrame(recipients, encodeSetEntityLink(e.id, holder->id, data_));
      }
    }
  }

  tracked.base = e.position;
  tracked.lastMovement = e.deltaMovement;
  tracked.lastMotionRevision = e.motionRevision;
  tracked.yRot = packDegrees(e.yaw);
  tracked.xRot = packDegrees(e.pitch);
  tracked.yHeadRot = packDegrees(e.getYHeadRot());
  tracked.tickCount = 0;
  tracked.teleportDelay = 0;
  tracked.wasOnGround = e.onGround;
}

void Session::sendEntityChanges(const Entity &e, TrackingState &tracked,
                                Audience recipients) {
  // ServerEntity.sendChanges: movement is encoded as a 1/4096 delta against the
  // last sent position (VecDeltaCodec), rotation as 1/256 turns, and a
  // full entity_position_sync only when the delta overflows a short or the
  // ground state changes.
  sendPassengers(e, tracked, recipients);
  const int interval = e.type().updateInterval > 0 ? e.type().updateInterval : 3;
  const auto revision = e.entityData().revision();
  std::vector<EntityDataEntry> changes;
  if (revision != tracked.lastDataRevision)
    changes = e.entityData().dirtySince(tracked.lastDataRevision);
  const bool dirty = !changes.empty();
  if (tracked.tickCount % interval == 0 || dirty || e.hurtMarked ||
      e.motionRevision != tracked.lastMotionRevision) {
    tracked.lastMotionRevision = e.motionRevision;
    const auto motionDiff = (e.deltaMovement - tracked.lastMovement).lengthSqr();
    // All currently supported entity types track deltas. Send motion before
    // the position packet, even when that packet is a full position sync.
    if (e.hurtMarked || motionDiff > 1e-7 ||
        (motionDiff > 0 && e.deltaMovement.lengthSqr() == 0)) {
      tracked.lastMovement = e.deltaMovement;
      Writer out;
      out.varInt(e.id);
      lpVector(out, e.deltaMovement);
      trackingPacket(recipients, data_.playClientbound.setEntityMotion, std::move(out));
    }
    const std::uint8_t yRot = packDegrees(e.yaw);
    const std::uint8_t xRot = packDegrees(e.pitch);
    const bool rotationChanged =
        std::abs(int(yRot) - int(tracked.yRot)) >= 1 ||
        std::abs(int(xRot) - int(tracked.xRot)) >= 1;
    const Vec3 offset = e.position - tracked.base;
    const bool positionChanged = offset.lengthSqr() >= 7.6293945e-6;
    const bool position = positionChanged || tracked.tickCount % 60 == 0;
    const auto encode = [](double value) {
      const double scaled = value * 4096.0;
      const double integral = std::floor(scaled);
      return static_cast<std::int64_t>(integral) + (scaled - integral >= 0.5);
    };
    const std::int64_t xa = encode(e.position.x) - encode(tracked.base.x);
    const std::int64_t ya = encode(e.position.y) - encode(tracked.base.y);
    const std::int64_t za = encode(e.position.z) - encode(tracked.base.z);
    const bool deltaTooBig = xa < -32768 || xa > 32767 || ya < -32768 ||
                             ya > 32767 || za < -32768 || za > 32767;
    ++tracked.teleportDelay;
    bool sentPosition = false, sentRotation = false;
    if (deltaTooBig || tracked.teleportDelay > 400 ||
        tracked.wasOnGround != e.onGround) {
      tracked.wasOnGround = e.onGround;
      tracked.teleportDelay = 0;
      Writer out;
      out.varInt(e.id);
      out.f64(e.position.x);
      out.f64(e.position.y);
      out.f64(e.position.z);
      out.f64(e.deltaMovement.x);
      out.f64(e.deltaMovement.y);
      out.f64(e.deltaMovement.z);
      out.f32(e.yaw);
      out.f32(e.pitch);
      out.bool_(e.onGround);
      trackingPacket(recipients, data_.playClientbound.entityPositionSync, std::move(out));
      sentPosition = sentRotation = true;
    } else if (position && rotationChanged) {
      Writer out;
      out.varInt(e.id);
      out.i16(static_cast<std::int16_t>(xa));
      out.i16(static_cast<std::int16_t>(ya));
      out.i16(static_cast<std::int16_t>(za));
      out.u8(yRot);
      out.u8(xRot);
      out.bool_(e.onGround);
      trackingPacket(recipients, data_.playClientbound.moveEntityPosRot, std::move(out));
      sentPosition = sentRotation = true;
    } else if (position) {
      Writer out;
      out.varInt(e.id);
      out.i16(static_cast<std::int16_t>(xa));
      out.i16(static_cast<std::int16_t>(ya));
      out.i16(static_cast<std::int16_t>(za));
      out.bool_(e.onGround);
      trackingPacket(recipients, data_.playClientbound.moveEntityPos, std::move(out));
      sentPosition = true;
    } else if (rotationChanged) {
      Writer out;
      out.varInt(e.id);
      out.u8(yRot);
      out.u8(xRot);
      out.bool_(e.onGround);
      trackingPacket(recipients, data_.playClientbound.moveEntityRot, std::move(out));
      sentRotation = true;
    }
    if (sentPosition)
      tracked.base = e.position;
    if (sentRotation) {
      tracked.yRot = yRot;
      tracked.xRot = xRot;
    }
    // 源码对照 `ServerEntity.sendChanges`（`ServerEntity.java:210-214`）：
    // 头部朝向的独立跟踪与位置/朝向更新处于同一个 updateInterval 门控块内，
    // 量化角变化 >= 1 才发送 `rotate_head`（非生物基类 `getYHeadRot()` 恒为 0）。
    const std::uint8_t headRot = packDegrees(e.getYHeadRot());
    if (std::abs(int(headRot) - int(tracked.yHeadRot)) >= 1) {
      Writer out;
      out.varInt(e.id);
      out.u8(headRot);
      trackingPacket(recipients, data_.playClientbound.rotateHead, std::move(out));
      tracked.yHeadRot = headRot;
    }
    if (dirty) {
      sendEntityDataValues(e.id, changes, recipients);
      tracked.lastDataRevision = e.entityData().revision();
    }
    if (const auto *living = dynamic_cast<const LivingEntity *>(&e))
      sendEntityEquipment(*living, tracked, recipients);
  }
  ++tracked.tickCount;
}

bool Session::isEntityVisibleToViewer(const Entity &e) const {
  // ChunkMap.addEntity: the client constructs all eight parts from the parent.
  if (e.typeName() == "minecraft:ender_dragon" &&
      dynamic_cast<const EnderDragonPart *>(&e))
    return false;
  // Matches 26.1 ChunkMap.TrackedEntity.updatePlayer (ChunkMap.java:1379-1399)
  // and ServerPlayer.broadcastToPlayer (ServerPlayer.java:1161-1167).
  const bool viewerIsSpectator =
      playerEntity_ ? playerEntity_->isSpectator() : (playerMode() == 3);
  if (e.isPlayer()) {
    if (viewerIsSpectator) {
      const Session *peer = findPeerByEntityId(e.id);
      return !peer || peer->isCameraSelf();
    }
    return !e.isSpectator();
  }
  return !e.isSpectator();
}

// Temporary grouping for one world. Reuse the vectors across its candidates;
// only the per-entity TrackingState survives. No Session or Entity pointer is
// retained across broadcasts, including on disconnect or dimension changes.
struct Session::WorldTrackingBatch {
  enum class Action { Tick, Add, Passengers };
  struct Group {
    std::shared_ptr<TrackingState> state;
    std::vector<Session *> viewers;
    std::vector<TrackedEntity *> entries;
    bool spawn = false;
  };
  std::vector<Group> groups;
  std::size_t used = 0;
  // Most broadcasts have one baseline. Bound the linear search when many
  // players re-entered at different ticks. Beyond the first few groups, reuse
  // identical state handles without an all-pairs comparison of snapshots.
  static constexpr std::size_t linearLimit = 4;
  phmap::flat_hash_map<const TrackingState *, std::size_t> overflow;

  void include(Session &viewer, TrackedEntity &entry, bool player) {
    // Player spawn also sends viewer-specific tab-list information.
    if (entry.state || !player) {
      for (std::size_t i = 0; i < std::min(used, linearLimit); ++i) {
        auto &group = groups[i];
        if (&group.viewers.front()->data_ != &viewer.data_)
          continue;
        if (group.state != entry.state) {
          if (!group.state || !entry.state || !group.state->matches(*entry.state))
            continue;
          // Independently spawned clients with equal baselines can converge.
          entry.state = group.state;
        }
        group.viewers.push_back(&viewer);
        group.entries.push_back(&entry);
        return;
      }
      if (used >= linearLimit) {
        // Non-null handles can only have been shared within one registry.
        // A null handle (a new spawn) must also match the protocol below.
        auto [it, inserted] = overflow.try_emplace(entry.state.get(), used);
        if (!inserted) {
          auto &group = groups[it->second];
          if (&group.viewers.front()->data_ == &viewer.data_) {
            group.viewers.push_back(&viewer);
            group.entries.push_back(&entry);
            return;
          }
        }
      }
    }
    if (used == groups.size())
      groups.emplace_back();
    auto &group = groups[used++];
    group.state = entry.state;
    group.spawn = !entry.state;
    group.viewers.push_back(&viewer);
    group.entries.push_back(&entry);
  }

  void send(const Entity &entity, Action action) {
    // Sending may detach a slow client and trigger nested removal broadcasts.
    // Finish every map access before emitting even the first packet.
    for (std::size_t i = 0; i < used; ++i) {
      auto &group = groups[i];
      // The group itself holds one reference. Split if another viewer still
      // needs the old state (e.g. an individual broadcast during respawn).
      if (group.spawn || group.state.use_count() > static_cast<long>(group.entries.size() + 1)) {
        group.state = group.spawn ? std::make_shared<TrackingState>()
                                  : std::make_shared<TrackingState>(*group.state);
        for (auto *entry : group.entries)
          entry->state = group.state;
      }
      group.entries.clear();
    }
    for (std::size_t i = 0; i < used; ++i) {
      auto &group = groups[i];
      auto &viewers = group.viewers;
      try {
        auto &codec = *viewers.front();
        if (group.spawn)
          codec.sendEntitySpawn(entity, *group.state, viewers);
        else if (action == Action::Passengers)
          codec.sendPassengers(entity, *group.state, viewers);
        else
          codec.sendEntityChanges(entity, *group.state, viewers);
      } catch (const ProtocolError &) {
        for (auto *viewer : viewers)
          if (!viewer->closed())
            viewer->disconnect("Unsupported entity state for protocol 775");
      }
      viewers.clear();
      group.state.reset();
    }
    if (!overflow.empty())
      overflow.clear();
    used = 0;
  }

  void track(const Entity &entity, std::uint64_t chunk, int range,
             Audience viewers, Action action) {
    for (auto *viewer : viewers) {
      if (viewer->phase_ != Phase::Play || !viewer->seesCandidate(entity, chunk, range))
        continue;
      auto [it, inserted] = viewer->trackedEntities_.try_emplace(entity.id);
      if (!inserted && action == Action::Add)
        continue;
      it->second.lastSeenGeneration = viewer->syncGeneration_;
      include(*viewer, it->second, inserted && entity.isPlayer());
    }
    send(entity, action);
  }
};

void Session::syncEntities() {
  // ChunkMap.TrackedEntity only updates entities inside the player's tracking
  // view; the entity section storage makes that a small per-column scan.
  ++syncGeneration_;
  entityScanScratch_.clear();
  if (chunkCenter_) {
    const int range = effectiveViewDistance_;
    world_->entitySectionStorage().forEachSectionInChunkRange(
        chunkCenter_->first - range, chunkCenter_->first + range,
        chunkCenter_->second - range, chunkCenter_->second + range,
        [&](const EntitySectionBucket &bucket) {
          for (Entity *entity : bucket.entities)
            if (entity && !entity->isRemoved())
              entityScanScratch_.push_back(entity);
        });
    std::sort(entityScanScratch_.begin(), entityScanScratch_.end(),
              [](const Entity *a, const Entity *b) { return a->id < b->id; });
  } else {
    entityScanScratch_.reserve(world_->entities.size());
    for (const auto &ptr : world_->entities)
      entityScanScratch_.push_back(ptr.get());
  }
  WorldTrackingBatch batch;
  Session *only[] = {this};
  for (Entity *candidate : entityScanScratch_) {
    if (!candidate)
      continue;
    candidate->syncDataFields();
    const auto &e = *candidate;
    const int ecx = chunkCoord(e.position.x);
    const int ecz = chunkCoord(e.position.z);
    if (e.isRemoved() || !world_->isChunkLoaded(ecx, ecz))
      continue;
    batch.track(e, packChunkPosKey(ecx, ecz), effectiveEntityTrackingRangeChunks(e),
                only, WorldTrackingBatch::Action::Tick);
    if (closed())
      return;
  }
  finishTracking();
}

bool Session::seesCandidate(const Entity &e, std::uint64_t chunk,
                            int trackingChunks) const {
  if (e.id == options_.playerId || trackingChunks <= 0 ||
      !sentChunks_.contains(chunk) || !isEntityVisibleToViewer(e))
    return false;
  const double visibleRange =
      static_cast<double>(std::min(trackingChunks, effectiveViewDistance_) * 16);
  const double dx = playerPos().x - e.position.x;
  const double dz = playerPos().z - e.position.z;
  return dx * dx + dz * dz <= visibleRange * visibleRange;
}

void Session::finishTracking() {
  removedEntityIdsScratch_.clear();
  for (const auto &[id, tracked] : trackedEntities_)
    if (tracked.lastSeenGeneration != syncGeneration_)
      removedEntityIdsScratch_.push_back(id);
  if (!removedEntityIdsScratch_.empty()) {
    Writer removed;
    removed.varInt(static_cast<int>(removedEntityIdsScratch_.size()));
    for (int id : removedEntityIdsScratch_) {
      removed.varInt(id);
      trackedEntities_.erase(id);
    }
    packet(data_.playClientbound.removeEntities, std::move(removed));
  }
}
void Session::broadcastEntities() {
  assertWorldThread("Session::broadcastEntities");
  if (phase_ != Phase::Play)
    return;
  try {
    syncEntities();
  } catch (const ProtocolError &) {
    disconnect("Unsupported entity state for protocol 775");
  }
}
// Partition the union of views at their chunk boundaries. Each resulting
// rectangle has a fixed audience, even for different centers and distances.
// This is local to a single broadcast: no cached world pointers survive a tick.
void Session::broadcastEntities(std::span<Session *const> viewers) {
  if (viewers.empty())
    return;
  auto *world = viewers.front()->world_;
  for (auto *viewer : viewers) {
    viewer->assertWorldThread("Session::broadcastEntities");
    if (viewer->world_ != world || !viewer->chunkCenter_ ||
        viewer->phase_ != Phase::Play || viewers.size() == 1) {
      for (auto *individual : viewers)
        individual->broadcastEntities();
      return;
    }
  }

  using ViewerList = std::vector<Session *>;
  struct Candidate {
    std::shared_ptr<Entity> entity;
    std::size_t audience;
  };
  std::vector<ViewerList> groups;
  std::vector<Candidate> candidates;
  // Half-open integer intervals. Split on X first and then only consider
  // the viewers in that strip when splitting on Z.
  const auto split = [](std::span<Session *const> sessions, bool x, auto visit) {
    struct Edge { int at; Session *viewer; bool enter; };
    std::vector<Edge> edges;
    edges.reserve(2 * sessions.size());
    for (auto *viewer : sessions) {
      const auto [cx, cz] = *viewer->chunkCenter_;
      const int center = x ? cx : cz;
      const int distance = viewer->effectiveViewDistance_;
      edges.push_back({center - distance, viewer, true});
      edges.push_back({center + distance + 1, viewer, false});
    }
    std::sort(edges.begin(), edges.end(), [](const Edge &a, const Edge &b) {
      return a.at < b.at;
    });
    ViewerList active;
    int start = edges.front().at;
    for (const auto &edge : edges) {
      if (start < edge.at && !active.empty())
        visit(start, edge.at - 1, active);
      if (edge.enter)
        active.push_back(edge.viewer);
      else
        std::erase(active, edge.viewer);
      start = edge.at;
    }
  };
  split(viewers, true, [&](int x0, int x1, const ViewerList &strip) {
    split(strip, false, [&](int z0, int z1, const ViewerList &audience) {
      const auto index = groups.size();
      world->entitySectionStorage().forEachSectionInChunkRange(
          x0, x1, z0, z1, [&](const EntitySectionBucket &bucket) {
            for (auto *entity : bucket.entities) {
              if (!entity || entity->isRemoved())
                continue;
              // Sending may detach a backpressured player mid-broadcast.
              candidates.push_back({entity->shared_from_this(), index});
            }
          });
      if (!candidates.empty() && candidates.back().audience == index)
        groups.push_back(audience);
    });
  });
  std::sort(candidates.begin(), candidates.end(), [](const auto &a, const auto &b) {
    return a.entity->id < b.entity->id;
  });
  for (auto *viewer : viewers)
    ++viewer->syncGeneration_;
  WorldTrackingBatch batch;
  for (const auto &candidate : candidates) {
    auto &entity = *candidate.entity;
    if (entity.isRemoved())
      continue;
    entity.syncDataFields();
    const int x = chunkCoord(entity.position.x);
    const int z = chunkCoord(entity.position.z);
    if (!world->isChunkLoaded(x, z))
      continue;
    const int range = effectiveEntityTrackingRangeChunks(entity);
    if (range <= 0)
      continue;
    const auto chunk = packChunkPosKey(x, z);
    batch.track(entity, chunk, range, groups[candidate.audience],
                WorldTrackingBatch::Action::Tick);
  }
  for (auto *viewer : viewers) {
    if (viewer->closed())
      continue;
    try {
      viewer->finishTracking();
    } catch (const ProtocolError &) {
      viewer->disconnect("Unsupported entity state for protocol 775");
    }
  }
}

void Session::entityAdded(const Entity &entity) {
  Session *only[] = {this};
  broadcastEntityAdded(entity, only);
}

void Session::broadcastEntityAdded(const Entity &entity, Audience viewers) {
  if (viewers.empty() || entity.isRemoved())
    return;
  auto *world = viewers.front()->world_;
  for (auto *viewer : viewers) {
    viewer->assertWorldThread("Session::broadcastEntityAdded");
    if (viewer->world_ != world)
      throw std::logic_error("entity spawn audience spans multiple worlds");
  }
  const int x = chunkCoord(entity.position.x);
  const int z = chunkCoord(entity.position.z);
  if (!world->isChunkLoaded(x, z))
    return;
  const auto chunk = packChunkPosKey(x, z);
  const int range = effectiveEntityTrackingRangeChunks(entity);
  WorldTrackingBatch batch;
  batch.track(entity, chunk, range, viewers, WorldTrackingBatch::Action::Add);
  if (const auto vehicle = entity.getVehicle(); vehicle && vehicle->id > 0) {
    for (auto *viewer : viewers) {
      if (viewer->phase_ != Phase::Play || !viewer->seesCandidate(entity, chunk, range))
        continue;
      if (auto it = viewer->trackedEntities_.find(vehicle->id);
          it != viewer->trackedEntities_.end())
        batch.include(*viewer, it->second, vehicle->isPlayer());
    }
    batch.send(*vehicle, WorldTrackingBatch::Action::Passengers);
  }
}

void Session::entityRemoved(int entityId) {
  assertWorldThread("Session::entityRemoved");
  if (phase_ != Phase::Play)
    return;
  const auto tracked = trackedEntities_.find(entityId);
  try {
    if (tracked != trackedEntities_.end()) {
      Writer out;
      out.varInt(1);
      out.varInt(entityId);
      packet(data_.playClientbound.removeEntities, std::move(out));
      trackedEntities_.erase(tracked);
    }
    if (auto it = knownPlayerInfo_.find(entityId);
        it != knownPlayerInfo_.end()) {
      const Session *peer = findPeerByEntityId(entityId);
      if (peer && peer->transferringDimension_) {
        knownPlayerInfo_.erase(it);
        return;
      }
      Writer infoRemove;
      infoRemove.varInt(1);
      session_internal::uuid(infoRemove, it->second);
      packet(data_.playClientbound.playerInfoRemove, std::move(infoRemove));
      knownTabUuids_.erase(it->second);
      knownPlayerInfo_.erase(it);
    }
  } catch (const ProtocolError &) {
    disconnect("Unsupported entity state for protocol 775");
  }
}

void Session::sendSyncedPacket(const Bytes &framedPacket) {
  trackingFrame({}, framedPacket);
}

void Session::trackingFrame(Audience recipients, const Bytes &framedPacket) {
  // A shared spawn can close its first recipient mid-bundle. The remaining
  // viewers still need the attribute and leash packets.
  if (framedPacket.empty() || (recipients.empty() && phase_ != Phase::Play))
    return;
  Reader r(framedPacket);
  const std::int32_t len = r.varInt();
  if (len <= 0 || static_cast<std::size_t>(len) > r.remaining())
    return;
  const std::size_t bodyStart = r.pos;
  const std::int32_t id = r.varInt();
  const std::size_t payloadLen =
      static_cast<std::size_t>(len) - (r.pos - bodyStart);
  Writer payload;
  payload.data.assign(
      framedPacket.begin() + static_cast<std::ptrdiff_t>(r.pos),
      framedPacket.begin() + static_cast<std::ptrdiff_t>(r.pos + payloadLen));
  trackingPacket(recipients, id, std::move(payload));
}

void Session::sendBossEventRaw(const Bytes &framedPacket) {
  sendSyncedPacket(framedPacket);
}

void Session::sendSetEntityLink(int leasheeId, int holderId) {
  if (phase_ != Phase::Play || closed())
    return;
  sendSyncedPacket(encodeSetEntityLink(leasheeId, holderId, data_));
}

void Session::sendDirtyAttributes(const LivingEntity &entity) {
  if (phase_ != Phase::Play || closed())
    return;
  if (const auto frame = encodeDirtyLivingAttributesSnapshot(entity, data_))
    sendSyncedPacket(*frame);
}

void Session::sendDamageEvent(int entityId, const DamageSource &source) {
  const auto type = damageTypeRegistryId(source.typePath());
  if (!type)
    return;
  // Explosion centres used for server knockback aren't raw source positions.
  // A present position makes the client ignore both entity IDs.
  const bool radial = source.kind == DamageKind::Explosion &&
                      source.explicitType.empty();
  sendDamageEvent(entityId, *type,
                  source.causingEntity ? source.causingEntity->id : -1,
                  source.directEntity ? source.directEntity->id : -1,
                  radial ? std::nullopt : source.sourcePosition);
}

void Session::sendDamageEvent(int entityId, int sourceTypeId, int sourceCauseId,
                              int sourceDirectId,
                              std::optional<Vec3> sourcePos) {
  if (phase_ != Phase::Play || closed() || sourceTypeId < 0)
    return;
  const int selfId = playerEntity_ ? playerEntity_->id : options_.playerId;
  if (entityId != selfId && !trackedEntities_.contains(entityId))
    return;
  sendSyncedPacket(encodeDamageEventById(entityId, sourceTypeId, sourceCauseId,
                                         sourceDirectId, sourcePos, data_));
}

void Session::sendStopSound(std::optional<std::string_view> soundId,
                            std::optional<std::uint8_t> source) {
  if (phase_ != Phase::Play || closed())
    return;
  std::optional<SoundSource> srcEnum;
  if (source.has_value())
    srcEnum = static_cast<SoundSource>(*source);
  sendSyncedPacket(encodeStopSound(srcEnum, soundId, data_));
}

void Session::sendSetCamera(int entityId) {
  cameraEntityId_ = entityId;
  if (phase_ != Phase::Play || closed())
    return;
  Writer out;
  out.varInt(entityId);
  packet(data_.playClientbound.setCamera, std::move(out));
}

} // namespace tuff::net
