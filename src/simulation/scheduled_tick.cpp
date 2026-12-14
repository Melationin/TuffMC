#include "tuff/simulation/scheduled_tick.hpp"
#include "tuff/simulation/tick_queue.hpp"

namespace tuff {

bool ScheduledTickDrainOrder::operator()(const ScheduledTick &a,
                                         const ScheduledTick &b) const {
  if (a.trigger != b.trigger)
    return a.trigger > b.trigger;
  if (a.priority != b.priority)
    return a.priority > b.priority;
  return a.order > b.order;
}

bool ScheduledTickIntraOrder::operator()(const ScheduledTick &a,
                                         const ScheduledTick &b) const {
  if (a.priority != b.priority)
    return a.priority > b.priority;
  return a.order > b.order;
}

} // namespace tuff
