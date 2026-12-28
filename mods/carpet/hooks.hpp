#pragma once

#include <tuff/mixin.hpp>
#include <tuff/commands/command.hpp>
#include <tuff/world/block/entity/containers.hpp>
#include <tuff/world/entity/decorative_entities.hpp>
#include <tuff/world/entity/item/primed_tnt.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/level/world.hpp>
#include <chrono>
#include <map>

namespace tuff {
void awardOrbValue(World &, ServerPlayer &, int);
}

#include "state.hpp"
namespace tuff::carpet {
struct TUFF_FILE("src/world/block/blocks/mechanism_and_misc_blocks.cpp") TntPlacement {
  TUFF_INJECT(id("placement"), method("tuff::(anonymous namespace)::tntOnPlace(tuff::World&,tuff::Pos,const tuff::BlockState&,const tuff::BlockState&,bool)"),
              at(head()), cancellable())
  static void onPlace(World &, const Pos &, const BlockState &, const BlockState &,
                      const bool &, mx::Callback &result) {
    if (tntDoNotUpdate)
      result.cancel();
  }
};

struct TUFF_FILE("src/world/entity/explosion.cpp") Explosion {
  TUFF_MODIFY_RETURN_VALUE(id("no_damage"), method("tuff::skipExplosionBlockRays(float)"),
                           at(return_value()))
  static bool skip(const float &, bool original) {
    return original || explosionNoBlockDamage;
  }
};

struct TUFF_MIXIN("tuff::sim::ContainerWorldTraits<tuff::World>") Hopper {
  TUFF_INJECT(id("counter"), method("ejectItems(tuff::World&,tuff::Pos,tuff::HopperBlockEntity&)"),
              at(head()), cancellable())
  static void countItems(World &world, const Pos &pos, HopperBlockEntity &hopper,
                         mx::CallbackReturn<bool> &result) {
    if (!hopperCounters)
      return;
    auto name = world.getBlock(pos.relative(hopper.facing)).nameView();
    if (!name.starts_with("minecraft:") || !name.ends_with("_wool"))
      return;
    name.remove_prefix(10);
    name.remove_suffix(5);
    for (std::size_t i = 0; i < counters.size(); ++i) {
      if (name != colors[i])
        continue;
      auto &counter = counters[i];
      if (!counter.start)
        counter.reset(world);
      for (int slot = 0; slot < hopper.containerSize(); ++slot) {
        const auto &stack = hopper.getItem(slot);
        if (!stack.empty()) {
          counter.items[std::string(stack.id())] += stack.count;
          hopper.setItem(slot, {});
        }
      }
      result.cancel_with(true);
      return;
    }
  }
};

struct TUFF_FILE("src/world/entity/item/primed_tnt.cpp") Primer {
  TUFF_INJECT(id("primer"), method("tuff::applyPrimerMotion(tuff::PrimedTnt&,tuff::Vec3)"),
              at(head()), cancellable())
  static void prime(PrimedTnt &tnt, const Vec3 &, mx::Callback &result) {
    if (hardcodeTNTangle >= 0) {
      tnt.setDeltaMovement({-std::sin(hardcodeTNTangle) * 0.02, 0.2,
                            -std::cos(hardcodeTNTangle) * 0.02});
      result.cancel();
    } else if (tntPrimerMomentumRemoved) {
      tnt.setDeltaMovement({0, 0.2F, 0});
      result.cancel();
    }
  }
};

struct TUFF_MIXIN("tuff::ExperienceOrb") Orb {
  TUFF_INJECT(id("xp"), method("playerTouch(tuff::World&,tuff::ServerPlayer&)"), at(head()))
  static void collect(ExperienceOrb &orb, World &world, ServerPlayer &player) {
    if (!xpNoCooldown || orb.xpValue <= 0)
      return;
    player.takeXpDelay = 0;
    while (orb.count > 1) {
      awardOrbValue(world, player, orb.xpValue);
      --orb.count;
    }
  }
};
} // namespace tuff::carpet
