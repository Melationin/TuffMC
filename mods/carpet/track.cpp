#include "track.hpp"
#ifdef TUFF_CARPET
#include "common.hpp"
#include "rules.hpp"
#include <tuff/world/entity/mob/villager.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/item/item.hpp>
#include <tuff/world/level/world.hpp>
#include <unordered_map>

namespace tuff::carpet {
namespace {
// Carpet MobAI accumulates aspects; Villager_aiMixin gives golems priority.
bool breeding = false, golems = false;
struct Display {
  std::weak_ptr<Entity> owner;
  int food = 0, age = 0;
  bool home = false;
};
std::unordered_map<Villager *, Display> displays;

void barrier(World &world, Vec3 pos) {
  world.sendParticles("minecraft:block_marker", pos, 1, {.1,.1,.1}, 0,
                      BlockParticlePayload{Blocks::BARRIER.defaultState()});
}

void showHome(World &world, Villager &v, ServerPlayer &player) {
  auto bed = villagerPoiInWorld(v.brain(), MemoryModuleType::Home, world);
  if (!bed) {
    v.setUnhappyCounter(40);
    barrier(world, v.eyePosition() + Vec3{0,1,0});
    return;
  }
  const Vec3 end{bed->x+.5, bed->y+.5, bed->z+.5};
  world.sendParticles("minecraft:happy_villager", end, 100, {.2,.2,.2}, 0,
                      SimpleParticlePayload{}, true, true, player.id);
  const auto line = end - v.position;
  const auto direction = line.normalize();
  // Bound packets even for an arbitrarily distant HOME supplied via NBT.
  if (direction.lengthSqr() == 0)
    return;
  Vec3 delta{};
  for (int i = 0; i < 1024 && delta.lengthSqr() < line.lengthSqr(); ++i) {
    world.sendParticles("minecraft:dust", v.position + delta, 1, {}, 0,
                        DustParticlePayload{0,1}, true, true, player.id);
    delta += direction * world.random.nextFloat();
  }
}

void showBeds(World &world, Villager &v) {
  const auto p = v.blockPosition();
  std::vector<PoiMatch> beds;
  world.pois().collectInRange({p.x,p.y,p.z}, 48, poiTypeMask(PoiTypeId::Home),
                              PoiOccupancy::Any, beds);
  for (auto &bed : beds) {
    const Pos pos{bed.pos.x, bed.pos.y, bed.pos.z};
    const Vec3 marker{pos.x+.5, pos.y+1.5, pos.z+.5};
    if (!bed.freeTickets) {
      world.sendParticles("minecraft:happy_villager", marker + Vec3{0,.5,0},
                          50, {.1,.3,.1}, 0);
      continue;
    }
    auto path = v.navigation().createPath(world, std::vector<Pos>{pos},
                                          poiTypeSpec(bed.type).validRange);
    if (path && path->canReach())
      world.sendParticles("minecraft:end_rod", marker, 50, {.1,.3,.1}, 0);
    else
      barrier(world, marker);
  }
}
} // namespace

void trackVillagerTick(World &world, Villager &v) {
  if (!breeding && !golems)
    return;
  auto &brain = v.brain();
  // OptionalComponent is sent as TAG_String. Include the style in synced
  // data so a change of PANIC/HOME alone also makes the name dirty.
  std::string name;
  if (golems) {
    constexpr auto seen = MemoryModuleType::GolemDetectedRecently;
    auto ttl = brain.hasMemoryValue(seen) ? brain.getTimeUntilExpiry(seen) : 0;
    name = v.golemSpawnConditionsMet(world.gameTime()) ? "§2" : "§8";
    name += "§l☽ ";
    name += brain.isActive(Activity::Panic) ? "§a" : "§8";
    name += "§l☣ ";
    name += ttl > 0 ? "§c§l" : "§a§l";
    name += std::to_string(ttl);
  } else {
    auto [it, inserted] = displays.try_emplace(&v);
    auto &d = it->second;
    if (inserted || d.owner.expired()) {
      d = {};
      d.owner = v.weak_from_this();
      static unsigned additions = 0;
      if (++additions % 256 == 0)
        std::erase_if(displays, [&v](auto &e) {
          return e.first != &v && e.second.owner.expired();
        });
    }
    if (v.tickCount < 20 || v.tickCount % 50 == 0) {
      d.food = v.countFoodPointsInInventory() / Villager::kBreedingFoodThreshold;
      d.home = brain.hasMemoryValue(MemoryModuleType::Home);
      d.age = v.getAge();
    }
    if (d.age && d.age > -100 && d.age < 100)
      d.age = v.getAge();
    name = d.home ? "§2" : "§8";
    name += "§l☖ ";
    name += d.food > 0 ? "§2§l♨§2" : "§8§l♨§8";
    name += std::to_string(d.food);
    name += d.age == 0 ? " §2§l♡" : " §8§l♡§8" + std::to_string(d.age);
  }
  if (v.customName() != name)
    v.setCustomName(std::move(name));
  v.setCustomNameVisible(true);
}

void trackGolemAttempt(World &world, Villager &v) {
  if (golems)
    barrier(world, v.position + Vec3{0,3,0});
}

bool trackVillagerInteraction(World &world, Villager &v, ServerPlayer &player) {
  if (!breeding)
    return false;
  const auto &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty()) {
    if (held.is(Items::EMERALD))
      showHome(world, v, player);
    else if (held.is(Items::ROTTEN_FLESH)) {
      while (v.countFoodPointsInInventory() >= Villager::kBreedingFoodThreshold)
        v.eatAndDigestFood();
    } else if (held.id().ends_with("_bed"))
      showBeds(world, v);
  }
  return true;
}

void installTrack(Dispatcher &d) {
  auto type = [](const char *id) {
    return literal(id)
        .then(literal("breeding").executes([](const Context &, Source &, const Args &) {
          breeding = true;
          return 1;
        }))
        .then(literal("iron_golem_spawning").executes([](const Context &, Source &, const Args &) {
          golems = true;
          return 1;
        }))
        .then(literal("clear").executes([](const Context &ctx, Source &src, const Args &) {
          breeding = golems = false;
          displays.clear();
          forLevels(ctx, src, [](World &world) {
            for (const auto &e : world.entities)
              if (auto *v = dynamic_cast<Villager *>(e.get());
                  v && !v->isRemoved() && v->customName()) {
                v->setCustomNameVisible(false);
                v->setCustomName(std::nullopt);
              }
          });
          return 1;
        }));
  };
  d.registerCommand(literal("track")
      .require([](const Source &src) { return enabled(commandTrackAI, src); })
      .then(type("villager")).then(type("minecraft:villager")));
}
} // namespace tuff::carpet
#endif
