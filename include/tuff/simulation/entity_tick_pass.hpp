#pragma once
// 原版 26.1 `ServerLevel.tickEntities` / `tickPassenger` 实体刻调度器（零 World/Entity/Block 依赖）：
// 通过 `EntityTickPassHooks<Hooks, E>` 概念回调宿主世界，精确复刻实体刻门控、
// `checkDespawn`、骑乘关系、乘客递归与刻后同步顺序。

#include "tuff/simulation/entity_tick_list.hpp"

#include <concepts>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace tuff {

inline constexpr std::size_t kDefaultMaxPassengerDepth = 256;

std::size_t defaultMaxPassengerDepth() noexcept;

namespace detail {

template <class E> struct PassengerVisitorProbe {
  void operator()(E &) const {}
};

template <class Hooks, class E, class Token>
concept EntityTickPassPostHooks = requires(Hooks &hooks, E &entity,
                                           const Token &constToken) {
  hooks.afterRootTick(entity, constToken);
  hooks.afterPassengerTick(entity, constToken);
};

} // namespace detail

template <class Hooks, class E>
concept EntityTickPassHooks =
    requires(Hooks &hooks, E &entity, const E &constEntity,
             const E &constVehicle,
             detail::PassengerVisitorProbe<E> visitor) {
      hooks.onPassBegin();
      { hooks.onPassEnd() } noexcept;
      hooks.onPassSweep();
      { hooks.isRemoved(constEntity) } -> std::convertible_to<bool>;
      { hooks.isFrozen(constEntity) } -> std::convertible_to<bool>;
      { hooks.canCheckDespawn(constEntity) } -> std::convertible_to<bool>;
      hooks.checkDespawn(entity);
      { hooks.canTickEntity(constEntity) } -> std::convertible_to<bool>;
      { hooks.shouldSkipBecauseRiding(entity) } -> std::convertible_to<bool>;
      { hooks.capturePreTickState(constEntity) };
      hooks.prepareTick(entity);
      hooks.tickEntity(entity);
      hooks.syncEntityData(entity);
      { hooks.entityId(constEntity) } -> std::convertible_to<int>;
      { hooks.isExemptFromTickListGate(constEntity) }
          -> std::convertible_to<bool>;
      { hooks.isRidingVehicle(constEntity, constVehicle) }
          -> std::convertible_to<bool>;
      hooks.stopRiding(entity);
      hooks.rideTickEntity(entity);
      hooks.forEachPassenger(entity, visitor);
    } &&
    !std::is_void_v<std::remove_cvref_t<
        decltype(std::declval<Hooks &>().capturePreTickState(
            std::declval<const E &>()))>> &&
    std::constructible_from<
        std::remove_cvref_t<
            decltype(std::declval<Hooks &>().capturePreTickState(
                std::declval<const E &>()))>,
        decltype(std::declval<Hooks &>().capturePreTickState(
            std::declval<const E &>()))> &&
    detail::EntityTickPassPostHooks<
        Hooks, E,
        std::remove_cvref_t<
            decltype(std::declval<Hooks &>().capturePreTickState(
                std::declval<const E &>()))>>;

namespace detail {

template <class E, class Hooks>
void tickPassengerChain(EntityTickListOf<E> &tickList, Hooks &hooks,
                        E &vehicle, E &passenger, std::size_t depth,
                        std::size_t maxPassengerDepth) {
  if (depth >= maxPassengerDepth)
    return;
  const E &constPassenger = passenger;
  const E &constVehicle = vehicle;
  if (hooks.isRemoved(constPassenger) ||
      !hooks.isRidingVehicle(constPassenger, constVehicle)) {
    hooks.stopRiding(passenger);
    return;
  }
  if (!hooks.isExemptFromTickListGate(constPassenger) &&
      !tickList.contains(hooks.entityId(constPassenger))) {
    return;
  }
  const auto prePassenger = hooks.capturePreTickState(constPassenger);
  hooks.prepareTick(passenger);
  hooks.rideTickEntity(passenger);
  hooks.syncEntityData(passenger);
  if (!hooks.isRemoved(constPassenger)) {
    hooks.afterPassengerTick(passenger, prePassenger);
  }
  auto visitChild = [&](E &child) {
    tickPassengerChain(tickList, hooks, passenger, child, depth + 1,
                       maxPassengerDepth);
  };
  hooks.forEachPassenger(passenger, visitChild);
}

} // namespace detail

template <class E, class Hooks>
  requires EntityTickPassHooks<std::remove_reference_t<Hooks>, E>
void runEntityTickPass(
    EntityTickListOf<E> &tickList, Hooks &&hooks,
    std::size_t maxPassengerDepth = kDefaultMaxPassengerDepth) {
  hooks.onPassBegin();
  struct PassGuard {
    std::remove_reference_t<Hooks> &h;
    ~PassGuard() noexcept { h.onPassEnd(); }
  } guard{hooks};

  tickList.forEach([&](E &entity) {
    const E &constEntity = entity;
    if (hooks.isRemoved(constEntity))
      return;
    if (hooks.isFrozen(constEntity))
      return;
    if (!hooks.canCheckDespawn(constEntity))
      return;
    hooks.checkDespawn(entity);
    if (hooks.isRemoved(constEntity))
      return;
    if (!hooks.canTickEntity(constEntity))
      return;
    if (hooks.shouldSkipBecauseRiding(entity))
      return;

    const auto preRoot = hooks.capturePreTickState(constEntity);
    hooks.prepareTick(entity);
    hooks.tickEntity(entity);
    hooks.syncEntityData(entity);
    auto visitPassenger = [&](E &passenger) {
      detail::tickPassengerChain(tickList, hooks, entity, passenger, 0,
                                 maxPassengerDepth);
    };
    hooks.forEachPassenger(entity, visitPassenger);
    if (!hooks.isRemoved(constEntity)) {
      hooks.afterRootTick(entity, preRoot);
    }
  });

  hooks.onPassSweep();
}

} // namespace tuff
