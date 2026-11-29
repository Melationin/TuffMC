#pragma once
/// @file game_event.hpp
/// @brief 26.1 GameEvent registry, tags, listener contracts, and section-indexed GameEventDispatcher.
/// Belongs to `redstone_core`; must not include any network/protocol headers.

#include "redstone/core/flat_hash_map.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace redstone {

class Entity;
class World;

/// All 60 official 26.1 GameEvent identifiers in exact `GameEvent.java:16-75` registration order.
enum class GameEventId : std::uint8_t {
  BlockActivate = 0,
  BlockAttach,
  BlockChange,
  BlockClose,
  BlockDeactivate,
  BlockDestroy,
  BlockDetach,
  BlockOpen,
  BlockPlace,
  ContainerClose,
  ContainerOpen,
  Drink,
  Eat,
  ElytraGlide,
  EntityDamage,
  EntityDie,
  EntityDismount,
  EntityInteract,
  EntityMount,
  EntityPlace,
  EntityAction,
  Equip,
  Explode,
  Flap,
  FluidPickup,
  FluidPlace,
  HitGround,
  InstrumentPlay,
  ItemInteractFinish,
  ItemInteractStart,
  JukeboxPlay,
  JukeboxStopPlay,
  LightningStrike,
  NoteBlockPlay,
  PrimeFuse,
  ProjectileLand,
  ProjectileShoot,
  SculkSensorTendrilsClicking,
  Shear,
  Shriek,
  Splash,
  Step,
  Swim,
  Teleport,
  Unequip,
  Resonate1,
  Resonate2,
  Resonate3,
  Resonate4,
  Resonate5,
  Resonate6,
  Resonate7,
  Resonate8,
  Resonate9,
  Resonate10,
  Resonate11,
  Resonate12,
  Resonate13,
  Resonate14,
  Resonate15,
  Count
};

inline constexpr std::size_t kGameEventCount =
    static_cast<std::size_t>(GameEventId::Count);

/// Exact 26.1 `#minecraft:*` GameEventTags from `GameEventTagsProvider.java`.
enum class GameEventTag : std::uint8_t {
  None = 0,
  Vibrations = 1u << 0,
  WardenCanListen = 1u << 1,
  ShriekerCanListen = 1u << 2,
  IgnoreVibrationsSneaking = 1u << 3,
  AllayCanListen = 1u << 4,
};

constexpr std::uint8_t operator|(GameEventTag a, GameEventTag b) noexcept {
  return static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b);
}
constexpr std::uint8_t operator|(std::uint8_t a, GameEventTag b) noexcept {
  return a | static_cast<std::uint8_t>(b);
}

struct GameEventSpec {
  GameEventId id;
  std::string_view name;
  std::uint8_t notificationRadius;
  std::uint8_t vibrationFrequency;
  std::uint8_t tagMask;
};

const GameEventSpec &gameEventSpec(GameEventId id) noexcept;
std::optional<GameEventId> gameEventByName(std::string_view name) noexcept;
int gameEventFrequency(GameEventId id) noexcept;
bool gameEventHasTag(GameEventId id, GameEventTag tag) noexcept;
std::optional<GameEventId> resonanceEventForFrequency(int frequency) noexcept;

/// Context attached to a posted `GameEvent` (mirrors `GameEvent.Context`).
struct GameEventContext {
  Entity *sourceEntity = nullptr;
  std::optional<BlockState> affectedState;

  static GameEventContext of(Entity *sourceEntity) noexcept {
    return GameEventContext{sourceEntity, std::nullopt};
  }
  static GameEventContext of(BlockState state) noexcept {
    return GameEventContext{nullptr, state};
  }
  static GameEventContext of(Entity *sourceEntity, BlockState state) noexcept {
    return GameEventContext{sourceEntity, state};
  }
};

enum class GameEventDeliveryMode : std::uint8_t {
  Unspecified = 0,
  ByDistance = 1,
};

/// Zero-vtable listener descriptor registered into a section of `GameEventDispatcher`.
struct GameEventListener {
  Pos blockPos{};
  std::optional<Vec3> (*positionFn)(const World &world, void *userData) = nullptr;
  int radius = 0;
  GameEventDeliveryMode deliveryMode = GameEventDeliveryMode::Unspecified;
  bool (*handleEvent)(World &world, GameEventId event,
                      const GameEventContext &ctx, Vec3 sourcePos,
                      void *userData) = nullptr;
  void *userData = nullptr;

  std::optional<Vec3> resolvePosition(const World &world) const;
};

/// Handle returned when registering a listener; required to unregister safely.
struct GameEventListenerHandle {
  std::uint64_t id = 0;
  int sectionX = 0;
  int sectionY = 0;
  int sectionZ = 0;

  explicit operator bool() const noexcept { return id != 0; }
  friend bool operator==(const GameEventListenerHandle &,
                         const GameEventListenerHandle &) = default;
};

/// Per-world section-indexed game event dispatcher (mirrors 26.1 `GameEventDispatcher` +
/// `EuclideanGameEventListenerRegistry` with re-entrancy-safe deferred add/remove).
class GameEventDispatcher {
public:
  GameEventDispatcher() = default;

  GameEventListenerHandle registerListener(Pos pos, GameEventListener listener);
  void unregisterListener(GameEventListenerHandle handle);
  void clearChunkListeners(int chunkX, int chunkZ);
  std::size_t listenerCount() const noexcept;

  void post(World &world, GameEventId event, Vec3 pos,
            const GameEventContext &ctx = {});

private:
  struct Entry {
    std::uint64_t id = 0;
    GameEventListener listener;
  };

  struct SectionRegistry {
    int sectionY = 0;
    std::vector<Entry> listeners;
    std::vector<Entry> toAdd;
    std::vector<std::uint64_t> toRemove;
    int processingDepth = 0;

    bool isProcessing() const noexcept { return processingDepth > 0; }
    bool empty() const noexcept { return listeners.empty() && toAdd.empty(); }
  };

  struct ChunkListeners {
    std::vector<SectionRegistry> sections;

    SectionRegistry *findSection(int sectionY) noexcept;
    const SectionRegistry *findSection(int sectionY) const noexcept;
    SectionRegistry &getOrCreateSection(int sectionY);
    void pruneEmptySection(int sectionY);
  };

  static int sectionCoord(int blockCoord) noexcept { return blockCoord >> 4; }
  static std::uint64_t chunkKey(int chunkX, int chunkZ) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX))
            << 32) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkZ));
  }

  FlatHashMap<std::uint64_t, ChunkListeners, ChunkKeyHash> chunks_;
  std::uint64_t nextListenerId_ = 1;
};

} // namespace redstone
