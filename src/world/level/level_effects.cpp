#include "tuff/world/level/world.hpp"

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff {

void World::levelEvent(int type, Pos pos, int data,
                       std::optional<int> excludeEntityId) {
  if (!observers_ || !observers_->levelEventObserver)
    return;
  LevelEventBroadcast event;
  event.type = type;
  event.pos = pos;
  event.data = data;
  event.globalEvent = false;
  event.excludeEntityId = excludeEntityId;
  observers_->levelEventObserver(event);
}

void World::levelEventBlockState(int type, Pos pos, const BlockState &state,
                                 std::optional<int> excludeEntityId) {
  if (!observers_ || !observers_->levelEventObserver)
    return;
  LevelEventBroadcast event;
  event.type = type;
  event.pos = pos;
  event.data = 0;
  event.globalEvent = false;
  event.excludeEntityId = excludeEntityId;
  event.blockStateData = state;
  observers_->levelEventObserver(event);
}

void World::globalLevelEvent(int type, Pos pos, int data) {
  if (!rules.globalSoundEvents) {
    levelEvent(type, pos, data);
    return;
  }
  if (!observers_ || !observers_->levelEventObserver)
    return;
  LevelEventBroadcast event;
  event.type = type;
  event.pos = pos;
  event.data = data;
  event.globalEvent = true;
  observers_->levelEventObserver(event);
}

void World::playSound(std::string_view soundId, SoundSource source, Vec3 pos,
                      float volume, float pitch,
                      std::optional<int> excludeEntityId,
                      std::optional<float> fixedRange) {
  if (!observers_ || !observers_->soundObserver || soundId.empty())
    return;
  SoundBroadcast event;
  event.soundId = canonicalName(std::string(soundId));
  event.fixedRange = fixedRange;
  event.source = source;
  event.pos = pos;
  event.volume = volume;
  event.pitch = pitch;
  event.seed = soundSeedGenerator_.nextLong();
  event.excludeEntityId = excludeEntityId;
  observers_->soundObserver(event);
}

void World::playSound(std::string_view soundId, SoundSource source, Pos pos,
                      float volume, float pitch,
                      std::optional<int> excludeEntityId) {
  playSound(soundId, source,
            Vec3{static_cast<double>(pos.x) + 0.5,
                 static_cast<double>(pos.y) + 0.5,
                 static_cast<double>(pos.z) + 0.5},
            volume, pitch, excludeEntityId, std::nullopt);
}

void World::playEntitySound(std::string_view soundId, SoundSource source,
                            const Entity &entity, float volume, float pitch,
                            std::optional<int> excludeEntityId,
                            std::optional<float> fixedRange) {
  if (!observers_ || !observers_->soundEntityObserver || soundId.empty())
    return;
  EntitySoundBroadcast event;
  event.soundId = canonicalName(std::string(soundId));
  event.fixedRange = fixedRange;
  event.source = source;
  event.entityId = entity.id;
  event.entityPos = entity.position;
  event.volume = volume;
  event.pitch = pitch;
  event.seed = soundSeedGenerator_.nextLong();
  event.excludeEntityId = excludeEntityId;
  observers_->soundEntityObserver(event);
}

void World::sendParticles(std::string_view particleId, Vec3 pos, int count,
                          Vec3 dist, float maxSpeed, ParticlePayload payload,
                          bool overrideLimiter, bool alwaysShow,
                          std::optional<int> targetEntityId) {
  if (!observers_ || !observers_->particleObserver || particleId.empty())
    return;
  ParticleBroadcast event;
  event.particleId = canonicalName(std::string(particleId));
  event.payload = std::move(payload);
  event.pos = pos;
  event.dist = dist;
  event.maxSpeed = maxSpeed;
  event.count = count;
  event.overrideLimiter = overrideLimiter;
  event.alwaysShow = alwaysShow;
  event.targetEntityId = targetEntityId;
  observers_->particleObserver(event);
}

} // namespace tuff
