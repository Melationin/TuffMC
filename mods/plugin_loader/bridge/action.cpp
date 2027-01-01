#include "action.hpp"
#include <unordered_map>
namespace tuff::plugin {
namespace {
struct Binding { ActionSink *sink; ActionMask mask; };
thread_local std::unordered_map<World *, Binding> bindings;
thread_local ActionMask enabled;
thread_local uint64_t nextId;
}
void bindActions(World &world, ActionSink *sink, ActionMask mask) {
  if (sink && mask.any()) bindings[&world] = {sink, mask};
  else bindings.erase(&world);
  enabled = 0;
  for (const auto &[_, b] : bindings) enabled |= b.mask;
}
Action::Action(World &w, Entity *entity, uint32_t k) : world(w), kind(k) {
  if (k > TP_EVENT_LAST || !enabled[k]) return;
  const auto it = bindings.find(&world);
  if (it == bindings.end() || !it->second.mask[k]) return;
  sink = it->second.sink;
  id = (++nextId) | (1ULL << 63);
  if (entity) sink->identify(*this, entity);
}
bool Action::allow() { return !sink || sink->decide(*this); }
void Action::finish(bool success) {
  if (sink) sink->action(*this, true, success);
}
} // namespace tuff::plugin
