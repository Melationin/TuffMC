#ifdef TUFF_CARPET
#include "mods/carpet/extra_rules.hpp"
#endif
#include "tuff/world/level/gameevent/game_event.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace tuff {
namespace {

constexpr std::uint8_t kVibrations =
    static_cast<std::uint8_t>(GameEventTag::Vibrations);
constexpr std::uint8_t kWarden =
    static_cast<std::uint8_t>(GameEventTag::WardenCanListen);
constexpr std::uint8_t kShrieker =
    static_cast<std::uint8_t>(GameEventTag::ShriekerCanListen);
constexpr std::uint8_t kIgnoreSneak =
    static_cast<std::uint8_t>(GameEventTag::IgnoreVibrationsSneaking);
constexpr std::uint8_t kAllay =
    static_cast<std::uint8_t>(GameEventTag::AllayCanListen);

constexpr std::uint8_t kVibWarden = kVibrations | kWarden;

constexpr std::array<GameEventSpec, kGameEventCount> kGameEventSpecs = {{
    {GameEventId::BlockActivate, "minecraft:block_activate", 16, 10, kVibWarden},
    {GameEventId::BlockAttach, "minecraft:block_attach", 16, 10, kVibWarden},
    {GameEventId::BlockChange, "minecraft:block_change", 16, 11, kVibWarden},
    {GameEventId::BlockClose, "minecraft:block_close", 16, 9, kVibWarden},
    {GameEventId::BlockDeactivate, "minecraft:block_deactivate", 16, 9, kVibWarden},
    {GameEventId::BlockDestroy, "minecraft:block_destroy", 16, 12, kVibWarden},
    {GameEventId::BlockDetach, "minecraft:block_detach", 16, 9, kVibWarden},
    {GameEventId::BlockOpen, "minecraft:block_open", 16, 10, kVibWarden},
    {GameEventId::BlockPlace, "minecraft:block_place", 16, 13, kVibWarden},
    {GameEventId::ContainerClose, "minecraft:container_close", 16, 9, kVibWarden},
    {GameEventId::ContainerOpen, "minecraft:container_open", 16, 10, kVibWarden},
    {GameEventId::Drink, "minecraft:drink", 16, 8, kVibWarden},
    {GameEventId::Eat, "minecraft:eat", 16, 8, kVibWarden},
    {GameEventId::ElytraGlide, "minecraft:elytra_glide", 16, 4, kVibWarden},
    {GameEventId::EntityDamage, "minecraft:entity_damage", 16, 7, kVibWarden},
    {GameEventId::EntityDie, "minecraft:entity_die", 16, 15, kVibWarden},
    {GameEventId::EntityDismount, "minecraft:entity_dismount", 16, 5, kVibWarden},
    {GameEventId::EntityInteract, "minecraft:entity_interact", 16, 6, kVibWarden},
    {GameEventId::EntityMount, "minecraft:entity_mount", 16, 6, kVibWarden},
    {GameEventId::EntityPlace, "minecraft:entity_place", 16, 14, kVibWarden},
    {GameEventId::EntityAction, "minecraft:entity_action", 16, 4, kVibWarden},
    {GameEventId::Equip, "minecraft:equip", 16, 5, kVibWarden},
    {GameEventId::Explode, "minecraft:explode", 16, 15, kVibWarden},
    {GameEventId::Flap, "minecraft:flap", 16, 1, kVibrations},
    {GameEventId::FluidPickup, "minecraft:fluid_pickup", 16, 12, kVibWarden},
    {GameEventId::FluidPlace, "minecraft:fluid_place", 16, 13, kVibWarden},
    {GameEventId::HitGround, "minecraft:hit_ground", 16, 2, kVibWarden | kIgnoreSneak},
    {GameEventId::InstrumentPlay, "minecraft:instrument_play", 16, 3, kVibWarden},
    {GameEventId::ItemInteractFinish, "minecraft:item_interact_finish", 16, 3, kVibWarden | kIgnoreSneak},
    {GameEventId::ItemInteractStart, "minecraft:item_interact_start", 16, 0, kIgnoreSneak},
    {GameEventId::JukeboxPlay, "minecraft:jukebox_play", 10, 0, 0},
    {GameEventId::JukeboxStopPlay, "minecraft:jukebox_stop_play", 10, 0, 0},
    {GameEventId::LightningStrike, "minecraft:lightning_strike", 16, 14, kVibWarden},
    {GameEventId::NoteBlockPlay, "minecraft:note_block_play", 16, 10, kVibWarden | kAllay},
    {GameEventId::PrimeFuse, "minecraft:prime_fuse", 16, 10, kVibWarden},
    {GameEventId::ProjectileLand, "minecraft:projectile_land", 16, 2, kVibWarden},
    {GameEventId::ProjectileShoot, "minecraft:projectile_shoot", 16, 3, kVibWarden | kIgnoreSneak},
    {GameEventId::SculkSensorTendrilsClicking, "minecraft:sculk_sensor_tendrils_clicking", 16, 0, kShrieker | kWarden},
    {GameEventId::Shear, "minecraft:shear", 16, 6, kVibWarden},
    {GameEventId::Shriek, "minecraft:shriek", 32, 0, kWarden},
    {GameEventId::Splash, "minecraft:splash", 16, 2, kVibWarden},
    {GameEventId::Step, "minecraft:step", 16, 1, kVibWarden | kIgnoreSneak},
    {GameEventId::Swim, "minecraft:swim", 16, 1, kVibWarden | kIgnoreSneak},
    {GameEventId::Teleport, "minecraft:teleport", 16, 14, kVibWarden},
    {GameEventId::Unequip, "minecraft:unequip", 16, 4, kVibWarden},
    {GameEventId::Resonate1, "minecraft:resonate_1", 16, 1, kVibWarden},
    {GameEventId::Resonate2, "minecraft:resonate_2", 16, 2, kVibWarden},
    {GameEventId::Resonate3, "minecraft:resonate_3", 16, 3, kVibWarden},
    {GameEventId::Resonate4, "minecraft:resonate_4", 16, 4, kVibWarden},
    {GameEventId::Resonate5, "minecraft:resonate_5", 16, 5, kVibWarden},
    {GameEventId::Resonate6, "minecraft:resonate_6", 16, 6, kVibWarden},
    {GameEventId::Resonate7, "minecraft:resonate_7", 16, 7, kVibWarden},
    {GameEventId::Resonate8, "minecraft:resonate_8", 16, 8, kVibWarden},
    {GameEventId::Resonate9, "minecraft:resonate_9", 16, 9, kVibWarden},
    {GameEventId::Resonate10, "minecraft:resonate_10", 16, 10, kVibWarden},
    {GameEventId::Resonate11, "minecraft:resonate_11", 16, 11, kVibWarden},
    {GameEventId::Resonate12, "minecraft:resonate_12", 16, 12, kVibWarden},
    {GameEventId::Resonate13, "minecraft:resonate_13", 16, 13, kVibWarden},
    {GameEventId::Resonate14, "minecraft:resonate_14", 16, 14, kVibWarden},
    {GameEventId::Resonate15, "minecraft:resonate_15", 16, 15, kVibWarden},
}};

static_assert(static_cast<std::size_t>(GameEventId::Resonate15) + 1 ==
              kGameEventCount);

const FlatHashMap<std::string_view, GameEventId> &gameEventNameMap() {
  static const FlatHashMap<std::string_view, GameEventId> map = [] {
    FlatHashMap<std::string_view, GameEventId> m;
    m.reserve(kGameEventCount * 2);
    for (const GameEventSpec &spec : kGameEventSpecs) {
      m.emplace(spec.name, spec.id);
      if (spec.name.starts_with("minecraft:")) {
        m.emplace(spec.name.substr(10), spec.id);
      }
    }
    return m;
  }();
  return map;
}

Pos blockPosContaining(Vec3 v) noexcept {
  return Pos{static_cast<int>(std::floor(v.x)),
             static_cast<int>(std::floor(v.y)),
             static_cast<int>(std::floor(v.z))};
}

double blockDistSqr(Pos a, Pos b) noexcept {
  const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
  const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
  const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
  return dx * dx + dy * dy + dz * dz;
}

bool isPendingRemoval(const std::vector<std::uint64_t> &toRemove,
                      std::uint64_t id) noexcept {
  return std::find(toRemove.begin(), toRemove.end(), id) != toRemove.end();
}

struct DistanceQueuedListener {
  GameEventListenerHandle handle;
  GameEventListener listener;
  double distanceSqr = 0.0;
};

} // namespace

const GameEventSpec &gameEventSpec(GameEventId id) noexcept {
  const std::size_t idx = static_cast<std::size_t>(id);
  if (idx < kGameEventCount)
    return kGameEventSpecs[idx];
  return kGameEventSpecs[0];
}

std::optional<GameEventId> gameEventByName(std::string_view name) noexcept {
  const auto &map = gameEventNameMap();
  auto it = map.find(name);
  if (it == map.end())
    return std::nullopt;
  return it->second;
}

int gameEventFrequency(GameEventId id) noexcept {
  return static_cast<int>(gameEventSpec(id).vibrationFrequency);
}

bool gameEventHasTag(GameEventId id, GameEventTag tag) noexcept {
  // TODO(S3A-R-P1-10): `WorldTagBundle` does not yet load datapack
  // `tags/game_event` registries (`TagLoader.java:147-162`); once datapack
  // game_event tags are added, callers should query the world's loaded tag
  // registry rather than this static vanilla bitmask.
  return (gameEventSpec(id).tagMask & static_cast<std::uint8_t>(tag)) != 0;
}

std::optional<GameEventId> resonanceEventForFrequency(int frequency) noexcept {
  if (frequency < 1 || frequency > 15)
    return std::nullopt;
  return static_cast<GameEventId>(
      static_cast<std::size_t>(GameEventId::Resonate1) +
      static_cast<std::size_t>(frequency - 1));
}

std::optional<Vec3> GameEventListener::resolvePosition(const World &world) const {
  if (positionFn)
    return positionFn(world, userData);
  return Vec3{blockPos.x + 0.5, blockPos.y + 0.5, blockPos.z + 0.5};
}

GameEventDispatcher::SectionRegistry *
GameEventDispatcher::ChunkListeners::findSection(int sectionY) noexcept {
  for (auto &sec : sections) {
    if (sec.sectionY == sectionY)
      return &sec;
  }
  return nullptr;
}

const GameEventDispatcher::SectionRegistry *
GameEventDispatcher::ChunkListeners::findSection(int sectionY) const noexcept {
  for (const auto &sec : sections) {
    if (sec.sectionY == sectionY)
      return &sec;
  }
  return nullptr;
}

GameEventDispatcher::SectionRegistry &
GameEventDispatcher::ChunkListeners::getOrCreateSection(int sectionY) {
  if (auto *existing = findSection(sectionY))
    return *existing;
  sections.push_back(SectionRegistry{sectionY, {}, {}, {}, 0});
  return sections.back();
}

void GameEventDispatcher::ChunkListeners::pruneEmptySection(int sectionY) {
  std::erase_if(sections, [sectionY](const SectionRegistry &sec) {
    return sec.sectionY == sectionY && !sec.isProcessing() && sec.empty();
  });
}

GameEventListenerHandle
GameEventDispatcher::registerListener(Pos pos, GameEventListener listener) {
  if (!listener.positionFn && listener.blockPos == Pos{})
    listener.blockPos = pos;

  const int sx = sectionCoord(pos.x);
  const int sy = sectionCoord(pos.y);
  const int sz = sectionCoord(pos.z);
  const std::uint64_t id = nextListenerId_++;
  const std::uint64_t key = chunkKey(sx, sz);

  auto &chunk = chunks_[key];
  auto &sec = chunk.getOrCreateSection(sy);
  Entry entry{id, listener};
  if (sec.isProcessing()) {
    sec.toAdd.push_back(entry);
  } else {
    sec.listeners.push_back(entry);
  }
  return GameEventListenerHandle{id, sx, sy, sz};
}

void GameEventDispatcher::unregisterListener(GameEventListenerHandle handle) {
  if (!handle)
    return;
  const std::uint64_t key = chunkKey(handle.sectionX, handle.sectionZ);
  auto chunkIt = chunks_.find(key);
  if (chunkIt == chunks_.end())
    return;
  auto *sec = chunkIt->second.findSection(handle.sectionY);
  if (!sec)
    return;

  if (sec->isProcessing()) {
    // Also remove if it was added during this same dispatch before flushing.
    std::erase_if(sec->toAdd, [&handle](const Entry &e) {
      return e.id == handle.id;
    });
    if (!isPendingRemoval(sec->toRemove, handle.id))
      sec->toRemove.push_back(handle.id);
    return;
  }

  std::erase_if(sec->listeners, [&handle](const Entry &e) {
    return e.id == handle.id;
  });
  chunkIt->second.pruneEmptySection(handle.sectionY);
  if (chunkIt->second.sections.empty())
    chunks_.erase(chunkIt);
}

void GameEventDispatcher::clearChunkListeners(int chunkX, int chunkZ) {
  chunks_.erase(chunkKey(chunkX, chunkZ));
}

std::size_t GameEventDispatcher::listenerCount() const noexcept {
  std::size_t count = 0;
  for (const auto &[key, chunk] : chunks_) {
    (void)key;
    for (const auto &sec : chunk.sections) {
      count += sec.listeners.size();
    }
  }
  return count;
}

void GameEventDispatcher::post(World &world, GameEventId event, Vec3 pos,
                               const GameEventContext &ctx) {
  const int radius = static_cast<int>(gameEventSpec(event).notificationRadius);
  const Pos center = blockPosContaining(pos);
  const int minSX = sectionCoord(center.x - radius);
  const int minSY = sectionCoord(center.y - radius);
  const int minSZ = sectionCoord(center.z - radius);
  const int maxSX = sectionCoord(center.x + radius);
  const int maxSY = sectionCoord(center.y + radius);
  const int maxSZ = sectionCoord(center.z + radius);

  std::vector<DistanceQueuedListener> byDistance;

  const auto isHandleAlive = [this](GameEventListenerHandle handle) -> bool {
    auto cIt = chunks_.find(chunkKey(handle.sectionX, handle.sectionZ));
    if (cIt == chunks_.end())
      return false;
    const auto *sec = cIt->second.findSection(handle.sectionY);
    if (!sec || isPendingRemoval(sec->toRemove, handle.id))
      return false;
    return std::any_of(sec->listeners.begin(), sec->listeners.end(),
                       [&handle](const Entry &e) { return e.id == handle.id; });
  };

  for (int sx = minSX; sx <= maxSX; ++sx) {
    for (int sz = minSZ; sz <= maxSZ; ++sz) {
      const std::uint64_t key = chunkKey(sx, sz);

      for (int sy = minSY; sy <= maxSY; ++sy) {
        auto chunkIt = chunks_.find(key);
        if (chunkIt == chunks_.end())
          break;
        auto *sec = chunkIt->second.findSection(sy);
        if (!sec || sec->listeners.empty())
          continue;

        ++sec->processingDepth;
        const std::size_t initialCount = sec->listeners.size();
        for (std::size_t i = 0; i < initialCount; ++i) {
          // Re-acquire section in case callback mutated/rehashed chunks_ or sections.
          chunkIt = chunks_.find(key);
          if (chunkIt == chunks_.end())
            break;
          sec = chunkIt->second.findSection(sy);
          if (!sec || i >= sec->listeners.size())
            break;

          const Entry entry = sec->listeners[i];
          if (isPendingRemoval(sec->toRemove, entry.id))
            continue;

          const std::optional<Vec3> listenerPos =
              entry.listener.resolvePosition(world);
          if (!listenerPos) {
            if (entry.listener.positionFn &&
                !isPendingRemoval(sec->toRemove, entry.id)) {
              sec->toRemove.push_back(entry.id);
            }
            continue;
          }

          const double distSqr =
              blockDistSqr(blockPosContaining(*listenerPos), center);
          double maxR = static_cast<double>(entry.listener.radius);
#ifdef TUFF_CARPET
          if (entry.listener.radius == -1)
            maxR = carpet::sculkSensorRange;
#endif
          if (distSqr > maxR * maxR)
            continue;

          if (entry.listener.deliveryMode == GameEventDeliveryMode::ByDistance) {
            const Vec3 delta = pos - *listenerPos;
            byDistance.push_back(DistanceQueuedListener{
                GameEventListenerHandle{entry.id, sx, sy, sz}, entry.listener,
                delta.lengthSqr()});
          } else if (entry.listener.handleEvent) {
            entry.listener.handleEvent(world, event, ctx, pos,
                                       entry.listener.userData);
          }
        }

        chunkIt = chunks_.find(key);
        if (chunkIt != chunks_.end()) {
          sec = chunkIt->second.findSection(sy);
          if (sec && --sec->processingDepth == 0) {
            if (!sec->toRemove.empty()) {
              const auto &pendingRemove = sec->toRemove;
              std::erase_if(sec->listeners, [&pendingRemove](const Entry &e) {
                return isPendingRemoval(pendingRemove, e.id);
              });
              sec->toRemove.clear();
            }
            if (!sec->toAdd.empty()) {
              sec->listeners.insert(sec->listeners.end(), sec->toAdd.begin(),
                                    sec->toAdd.end());
              sec->toAdd.clear();
            }
            chunkIt->second.pruneEmptySection(sy);
          }
          if (chunkIt->second.sections.empty())
            chunks_.erase(chunkIt);
        }
      }
    }
  }

  if (!byDistance.empty()) {
    std::stable_sort(byDistance.begin(), byDistance.end(),
                     [](const DistanceQueuedListener &a,
                        const DistanceQueuedListener &b) {
                       return a.distanceSqr < b.distanceSqr;
                     });
    for (const auto &queued : byDistance) {
      if (queued.listener.handleEvent && isHandleAlive(queued.handle)) {
        queued.listener.handleEvent(world, event, ctx, pos,
                                    queued.listener.userData);
      }
    }
  }

  if (world.observers().gameEventObserver)
    world.observers().gameEventObserver(event, pos, ctx);
}

void World::GameEventDispatcherDeleter::operator()(
    GameEventDispatcher *p) const noexcept {
  delete p;
}

std::unique_ptr<GameEventDispatcher, World::GameEventDispatcherDeleter>
World::makeGameEventDispatcher() {
  return std::unique_ptr<GameEventDispatcher, GameEventDispatcherDeleter>(
      new GameEventDispatcher());
}

void World::gameEvent(GameEventId event, Vec3 pos) {
  gameEvent(event, pos, GameEventContext{});
}

void World::gameEvent(GameEventId event, Vec3 pos, const GameEventContext &ctx) {
  if (gameEventDispatcher_)
    gameEventDispatcher_->post(*this, event, pos, ctx);
}

void World::gameEvent(GameEventId event, Pos pos) {
  gameEvent(event, pos, GameEventContext{});
}

void World::gameEvent(GameEventId event, Pos pos, const GameEventContext &ctx) {
  gameEvent(event, Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, ctx);
}

} // namespace tuff
