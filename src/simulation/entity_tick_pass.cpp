#include "tuff/simulation/entity_tick_list.hpp"
#include "tuff/simulation/entity_tick_pass.hpp"

#include <type_traits>

namespace tuff {

namespace {
struct TickListCompileProbe {
  int id = 0;
};
} // namespace

static_assert(kDefaultMaxPassengerDepth == 256);
static_assert(!std::is_copy_constructible_v<EntityTickListOf<TickListCompileProbe>>);
static_assert(!std::is_copy_assignable_v<EntityTickListOf<TickListCompileProbe>>);
static_assert(!std::is_move_constructible_v<EntityTickListOf<TickListCompileProbe>>);
static_assert(!std::is_move_assignable_v<EntityTickListOf<TickListCompileProbe>>);

std::size_t defaultMaxPassengerDepth() noexcept {
  return kDefaultMaxPassengerDepth;
}

} // namespace tuff
