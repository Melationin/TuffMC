#pragma once

#include "tuff/simulation/block_entity_tick_pass.hpp"

namespace tuff::sim {

// Descriptors are supplied by the host. They may be native registry entries
// or lightweight records containing only the callbacks used by a given path.
template <class Level, class Entity, class Describe, class Enqueue>
void registerBlockEntityTicker(Level &level, const std::shared_ptr<Entity> &entity,
                               Describe describe, Enqueue enqueue) {
  if (!entity || entity->removed)
    return;
  const auto &desc = describe(entity->type);
  if (desc.registerTicker)
    desc.registerTicker(level, entity);
  else if (desc.hasGenericTicker() && desc.tickServer)
    enqueue(BlockEntityTicker<Level, Entity>{entity, entity->pos, desc.tickServer});
}

// Retain a same-type ticker slot so the owner can rebind it in place.
template <class Level, class Entity, class Next, class Describe>
void detachReplaced(Level &level, const std::shared_ptr<Entity> &current,
                    const std::shared_ptr<Next> &next, Describe describe) {
  if (!current || current == next)
    return;
  const auto &desc = describe(current->type);
  current->removed = true;
  if (desc.onDetach)
    desc.onDetach(level, *current);
  if (current->type != next->type && desc.unregisterTicker)
    desc.unregisterTicker(level, next->pos);
}

enum class BlockEntityInstall { Loaded, Placed };

// The host owns the slot and chooses when block data can be read. Loaded
// entities deserialize before publication and do not dirty their chunk.
template <class Level, class Entity, class Describe, class Register>
void installBlockEntity(Level &level, std::shared_ptr<Entity> &slot,
                        std::shared_ptr<Entity> entity, Describe describe,
                        BlockEntityInstall mode, bool readState,
                        Register registerTicker) {
  if (!entity)
    return;
  detachReplaced(level, slot, entity, describe);
  const auto &desc = describe(entity->type);
  const Pos pos = entity->pos;
  entity->removed = false;
  if (mode == BlockEntityInstall::Loaded) {
    if (desc.onLoaded)
      desc.onLoaded(*entity);
  } else if (readState && entity->cachedState.isAir()) {
    entity->cachedState = level.getBlock(pos);
  }
  slot = entity;
  registerTicker(entity);
  if (desc.onAttach)
    desc.onAttach(level, *entity);
  if (mode == BlockEntityInstall::Placed && desc.notifyMutation)
    desc.notifyMutation(level, pos);
}

template <class Level, class Map, class Type, class Desc, class Install>
void ensureBlockEntity(Level &level, Map &entities, Pos pos,
                       const BlockState &state, Type type,
                       const Desc &desc, Install install) {
  auto it = entities.find(pos);
  if (it != entities.end() && it->second && !it->second->removed &&
      it->second->type == type) {
    auto &entity = it->second;
    entity->cachedState = state;
    if (desc.onBlockStateUpdated)
      desc.onBlockStateUpdated(level, pos, state, entity);
  } else if (desc.create) {
    if (auto created = desc.create(pos, state))
      install(std::move(created));
  }
}

// Explicit removal detaches before unregistering. Replacement by a block
// instead removes the ticker before running the old block's side effects.
template <class Level, class Map, class Describe>
bool removeBlockEntity(Level &level, Map &entities, Pos pos, Describe describe) {
  auto it = entities.find(pos);
  if (it == entities.end())
    return false;
  auto entity = std::move(it->second);
  entities.erase(it);
  if (!entity)
    return false;
  const auto &desc = describe(entity->type);
  entity->removed = true;
  if (desc.onDetach)
    desc.onDetach(level, *entity);
  if (desc.unregisterTicker)
    desc.unregisterTicker(level, pos);
  entity.reset();
  if (desc.notifyMutation)
    desc.notifyMutation(level, pos);
  return true;
}

template <class Level, class Entity, class Desc>
void removeForBlockChange(Level &level, Pos pos, const BlockState &old,
                          Entity &entity, const Desc &desc, bool dropItems) {
  if (desc.unregisterTicker)
    desc.unregisterTicker(level, pos);
  if (desc.preRemoveSideEffects)
    desc.preRemoveSideEffects(level, pos, old, entity, dropItems);
  entity.removed = true;
  if (desc.onDetach)
    desc.onDetach(level, entity);
  if (desc.notifyMutation)
    desc.notifyMutation(level, pos);
}

// All entities must stop ticking before any unload callback observes peers.
template <class Level, class Map, class Describe>
bool unloadBlockEntities(Level &level, Map &entities, Describe describe) {
  bool sweep = false;
  for (auto &[pos, entity] : entities) {
    if (!entity)
      continue;
    entity->removed = true;
    const auto &desc = describe(entity->type);
    if (desc.unregisterTicker && desc.unregisterTicker(level, pos))
      sweep = true;
  }
  for (auto &[pos, entity] : entities) {
    if (!entity)
      continue;
    const auto &desc = describe(entity->type);
    if (desc.onDetach)
      desc.onDetach(level, *entity);
  }
  entities.clear();
  return sweep;
}

} // namespace tuff::sim
