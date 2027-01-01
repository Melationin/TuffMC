#pragma once

namespace tuff::sim {
// Keep the kernels identical in every TU. Only hosts with a production
// policy carry decision state between validation and commit.
template<class Traits> auto productionDecision() {
  if constexpr (requires { typename Traits::Production; })
    return typename Traits::Production{};
  else {
    struct Unobserved { void finish(bool) const noexcept {} };
    return Unobserved{};
  }
}
} // namespace tuff::sim
