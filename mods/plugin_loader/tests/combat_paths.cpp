// Pass assets/worldgen26_1 and assets/protocol775. Link tuff_protocol.
#include "../bridge/action.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/levelgen/worldgen.hpp"
#include <stdexcept>

namespace {
using namespace tuff;
using namespace tuff::net;
using namespace tuff::plugin;
using namespace tuff::worldgen;

void check(bool condition, const char *reason) {
  if (!condition) throw std::runtime_error(reason);
}

struct Sink final : ActionSink {
  World &w;
  std::function<bool(Action &)> onBefore;
  int natural = 0, drops = 0;
  explicit Sink(World &world) : w(world) { bindActions(w, this, ActionMask{}.set()); }
  ~Sink() { bindActions(w, nullptr, 0); }
  void identify(Action &a, Entity *e) override {
    a.uuid = e->uuid;
    a.pos = e->blockPosition();
  }
  bool decide(Action &a) override { return onBefore(a); }
  bool action(const Action &a, bool after, bool success) override {
    if (after && success && a.kind == TP_SPAWN_BEFORE && a.data == "natural") {
      check(a.pos.x == -216 && a.uuid != EntityUuid{}, "natural identity");
      ++natural;
    }
    if (after && success && a.kind == TP_DEATH_DROP)
      ++drops;
    return true;
  }
};

void natural(const WorldgenRegistries &registries) {
  World w;
  w.spawnRegistries = &registries;
  w.setDifficulty(Difficulty::Normal);
  for (int cx : {0, 3, -14, -17}) {
    w.loadChunk(cx, 0);
    for (int x = cx * 16; x < cx * 16 + 16; ++x)
      for (int z = 0; z < 16; ++z)
        w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
    w.primeHeightmaps(cx, 0);
    w.setSectionBiomes(cx, 4, 0, makeUniformSectionBiomes("minecraft:plains"));
  }
  w.addEntity(std::make_shared<ServerPlayer>(w, Vec3{8.5,64,8.5}, "Origin"));
  w.addEntity(std::make_shared<ServerPlayer>(w, Vec3{-263.5,64,8.5}, "Target"));
  LocalMobCapCalculator cap;
  auto state = createState(w, 289, registries, cap);
  Sink sink(w);
  int attempts = 0;
  constexpr auto category = MobCategory::Monster;
  sink.onBefore = [&](Action &a) {
    if (a.kind != TP_SPAWN_BEFORE || a.data != "natural") return true;
    ++attempts;
    if (attempts == 1 || sink.natural) return false;
    a.destination = {attempts == 2 ? 500.5 : -215.5, 64, 8.5};
    return true;
  };
  for (int i = 0; i < 128 && !sink.natural; ++i)
    spawnCategoryForPosition(w, category, 3, 0, {56,64,8}, state, registries);
  check(attempts >= 3 && sink.natural == 1 && state.mobCategoryCount(category) == 1,
        "veto and unloaded edit must not count");
  check(cap.trackedPlayerCount() == 2 && cap.mobCount(0, category) == 0 &&
        cap.mobCount(1, category) == 1, "local cap follows destination");
  for (const auto &body : w.entities)
    check(body->isPlayer() || body->blockPosition().x == -216,
          "no orphaned rider at original location");
}

void join(Session &s, const ProtocolData &data) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  s.receive(frame(0, out.data));
  out = {};
  out.string("DropTest");
  out.raw(Uuid{});
  s.receive(frame(0, out.data));
  (void)s.takeOutput();
  s.receive(frame(3, {}));
  (void)s.takeOutput();
  out = {};
  out.varInt(0);
  s.receive(frame(7, out.data));
  (void)s.takeOutput();
  s.receive(frame(3, {}));
  (void)s.takeOutput();
  check(s.phase() == Phase::Play, "play login");
  out = {};
  out.varInt(1);
  s.receive(frame(data.packet("play", "serverbound", "accept_teleportation"), out.data));
}

void playerDeath(const ProtocolData &data, bool keep) {
  World w;
  w.loadChunk(0, 0);
  w.rules.keepInventory = keep;
  ServerOptions opts;
  opts.spawn = {2.5,64,2.5};
  opts.chunks = {{0,0}};
  opts.playerId = 2002;
  opts.spawnPlayerEntity = true;
  Session session(w, data, opts);
  join(session, data);
  auto player = session.playerEntity();
  check(bool(player), "player registered");
  session.setGameMode(1);
  for (int i = 0; i < 3; ++i) {
    Writer slot;
    slot.i16(36 + i);
    slot.varInt(i + 1);
    slot.varInt(data.registry.itemId("minecraft:stone"));
    slot.varInt(0);
    slot.varInt(0);
    session.receive(frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
                          slot.data));
    check(session.inventory()[i].count == i + 1, "seed network slot");
  }
  session.setGameMode(0);
  player->setItemSlot(EquipmentSlot::Head,
      withItemEnchantment(itemStack("minecraft:iron_helmet"),
                          "minecraft:vanishing_curse", 1));
  Sink sink(w);
  int proposed = 0, spawns = 0;
  sink.onBefore = [&](Action &a) {
    if (a.kind == TP_DEATH_DROP) {
      ++proposed;
      check(a.uuid == player->uuid && a.text == "minecraft:stone" &&
            a.value == proposed && session.inventory()[proposed - 1].empty(),
            "debit before callback, skip vanishing");
      if (proposed == 1) return false;
      a.text = "minecraft:diamond";
      a.value = 7;
    } else if (a.kind == TP_SPAWN_BEFORE && a.data == "death_drop") {
      return ++spawns != 1;
    }
    return true;
  };
  auto lethal = DamageSource::fromKind(DamageKind::Generic);
  lethal.bypassesArmor = lethal.bypassesInvulnerability = true;
  check(player->hurtServer(w, lethal, 100) && !player->isAlive(), "lethal hit");
  check(proposed == (keep ? 0 : 3) && spawns == (keep ? 0 : 2) &&
        sink.drops == (keep ? 0 : 1), "keep or veto counts");
  int items = 0;
  for (const auto &entity : w.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get())) {
      ++items;
      check(item->item.id() == "minecraft:diamond" && item->item.count == 7 &&
            item->pickupDelay == 40, "edited toss");
    }
  check(items == (keep ? 0 : 1), "no duplicate item");
  Writer respawn;
  respawn.varInt(0);
  session.receive(frame(data.packet("play", "serverbound", "client_command"),
                        respawn.data));
  check(player->isAlive(), "respawn");
  for (int i = 0; i < 3; ++i)
    check(session.inventory()[i].count == (keep ? i + 1 : 0),
          "no refund after respawn");
}
} // namespace

int main(int argc, char **argv) {
  check(argc == 3, "combat_paths <worldgen26_1> <protocol775>");
  natural(WorldgenRegistries::loadFromDirectory(argv[1]));
  const ProtocolData data(argv[2]);
  playerDeath(data, false);
  playerDeath(data, true);
}
