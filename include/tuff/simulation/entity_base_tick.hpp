#pragma once

namespace tuff::sim {

// Per-body housekeeping only. The host decides which bodies tick, when to
// call this step and how to query the environment or apply damage.
template <class Body, class Hooks>
void tickEntityBase(Body &body, Hooks &&hooks) {
  if constexpr (requires { body.tickRiding(); })
    body.tickRiding();
  hooks.beforeEnvironment();
  body.wasInPowderSnow = body.isInPowderSnow;
  body.isInPowderSnow = false;
  body.wasEyeInWater = body.isEyeInWater();
  hooks.updateFluids();
  hooks.updateSwimming();
  if (body.remainingFireTicks > 0) {
    if (body.fireImmune()) {
      body.clearFire();
    } else {
      if (body.remainingFireTicks % 20 == 0 && !body.isInLava())
        hooks.onFireDamage(1.0f);
      --body.remainingFireTicks;
    }
  }
  if (body.isInLava())
    body.fallDistance *= 0.5;
  hooks.checkBelowWorld();
  body.setSharedFlagOnFire(body.remainingFireTicks > 0);
}

} // namespace tuff::sim
