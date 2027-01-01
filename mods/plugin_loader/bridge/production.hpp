#pragma once
#include "mods/plugin_loader/bridge/action.hpp"
#include <cmath>
#include <optional>
#include <string_view>

namespace tuff::plugin {

// Keep result identity and components. Menus cap the yield at the preflighted
// quantity. A furnace can use the actual free space of its single output slot.
class Production {
  std::optional<Action> action;
  bool pending = false;

public:
  Production() = default;
  Production(const Production &) = delete;
  // A crafter may disappear during dispensing before all inputs are consumed.
  ~Production() { finish(false); }

  bool allow(World &world, Entity *actor, uint32_t kind, Pos pos,
             std::string_view item, std::string_view detail, uint32_t flags,
             int &value, int maximum) {
    auto &a = action.emplace(world, actor, kind);
    if (!a)
      return true;
    a.pos = pos;
    a.text = item;
    a.data = detail;
    a.flags = flags;
    a.value = value;
    a.minValue = 1;
    a.maxValue = maximum;
    a.mutableFields = TP_EDIT_VALUE;
    if (!a.allow())
      return false;
    pending = true;
    if (!std::isfinite(a.value) || a.value < 1 || a.value > maximum ||
        std::trunc(a.value) != a.value) {
      finish(false);
      return false;
    }
    value = static_cast<int>(a.value);
    return true;
  }

  void finish(bool success) {
    if (pending) {
      pending = false;
      action->finish(success);
    }
  }
};
} // namespace tuff::plugin
