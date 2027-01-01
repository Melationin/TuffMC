#pragma once
#include "../sdk/include/tuff_plugin/abi.h"
#include "tuff/core/pos.hpp"
#include <string>
#include <array>
#include <bitset>
#include <limits>

namespace tuff {
class World;
class Entity;
namespace plugin {
struct ActionSink;
struct Action {
  Action(World &, Entity *, uint32_t kind);
  explicit operator bool() const { return sink != nullptr; }
  bool allow();
  void finish(bool success);
  World &world;
  uint32_t kind;
  Pos pos{};
  std::string text, data;
  double value{};
  uint32_t mutableFields{};
  double minValue = std::numeric_limits<double>::lowest();
  double maxValue = std::numeric_limits<double>::max();
  std::array<double,3> destination{};
  uint32_t flags{};
  TpHandle actor{};
  std::array<int32_t, 4> uuid{};
  uint32_t source = TP_UNKNOWN;
  uint64_t id{};
private:
  ActionSink *sink = nullptr;
};
struct ActionSink {
  virtual void identify(Action &, Entity *) = 0;
  virtual bool decide(Action &a) { return action(a, false, true); }
  virtual bool action(const Action &, bool after, bool success) = 0;
protected:
  ~ActionSink() = default;
};
using ActionMask = std::bitset<TP_EVENT_LAST + 1>;
void bindActions(World &, ActionSink *, ActionMask mask);
} // namespace plugin
} // namespace tuff
