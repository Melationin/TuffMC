#pragma once
namespace tuff {
class Entity;
class ServerPlayer;
namespace carpet {
inline bool creativeNoClip = false;
inline bool antiCheatDisabled = false;
inline bool placementRotationFix = false;
inline bool cleanLogs = false;
inline int viewDistance = 0, simulationDistance = 0;

bool phases(const Entity &entity) noexcept;
void syncPhysics(ServerPlayer &player) noexcept;
} // namespace carpet
} // namespace tuff
