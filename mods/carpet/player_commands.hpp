#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#pragma once
#include "fake_player.hpp"
#include "common.hpp"
#include "rules.hpp"
#include <numbers>
#include <type_traits>
namespace tuff::carpet {

inline std::string folded(std::string name) {
  for (char &ch : name)
    if (ch >= 'A' && ch <= 'Z')
      ch += 'a' - 'A';
  return name;
}

inline ServerPlayer *findPlayer(const Context &ctx, const Source &src,
                                const std::string &name) {
  auto key = folded(name);
  ServerPlayer *found = nullptr;
  forLevels(ctx, src, [&](World &world) {
    for (auto *entity : world.players()) {
      auto *player = dynamic_cast<ServerPlayer *>(entity);
      if (player && !player->isRemoved() && folded(player->username) == key)
        found = player;
    }
  });
  return found;
}

inline int spawn(const Context &ctx, Source &src, const Args &args) {
  const auto &name = args.getString("name");
  if (name.empty() || name.size() > 16 ||
      name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
    return fail(src, "Invalid player name");
  if (findPlayer(ctx, src, name))
    return fail(src, "Player already online");
  World *level = src.world ? src.world : ctx.world;
  if (args.has("dimension")) {
    auto *dim = ctx.worlds ? ctx.worlds->find(args.getString("dimension")) : nullptr;
    level = dim ? dim->world.get() : nullptr;
  }
  if (!level)
    return fail(src, "World unavailable");
  auto pos = args.has("position") ? args.getCoords("position").resolve(src) : src.position;
  if (!pos.isFinite() || !level->worldBorder().isWithinBounds(pos) || std::abs(pos.x) >= 30000000 || std::abs(pos.z) >= 30000000 ||
      pos.y < level->minY() || pos.y >= level->maxY())
    return fail(src, "Spawn outside world bounds");
  auto *manager = ctx.chunkManagerForWorld ? ctx.chunkManagerForWorld(level) : nullptr;
  if (!manager && !level->isLoaded({int(std::floor(pos.x)), int(std::floor(pos.y)), int(std::floor(pos.z))}))
    return fail(src, "Spawn chunk not loaded");
  auto player = std::make_shared<FakePlayer>(*level, pos, name, manager);
  player->spawnProtected = ctx.spawnProtected;
  player->clocks = ctx.worldClocks;
  auto *sender = dynamic_cast<ServerPlayer *>(src.entity);
  auto mode = sender ? static_cast<GameMode>(sender->effectiveGameMode())
                     : src.permissionLevel >= 2 ? GameMode::Creative : GameMode::Survival;
  if (args.has("mode"))
    mode = args.getGameMode("mode");
  player->creative = mode == GameMode::Creative;
  player->adventure = mode == GameMode::Adventure;
  player->setSpectator(mode == GameMode::Spectator);
  player->noPhysics = player->isSpectator();
  player->mayBuild = player->creative || mode == GameMode::Survival;
  // The base constructor starts in creative. Actions run before the first
  // ServerPlayer::tick, so survival must lose both reach bonuses immediately.
  if (!player->creative) {
    player->attributes().ensure(AttributeId::BlockInteractionRange)
        .removeModifier("minecraft:creative_mode_block_range");
    player->attributes().ensure(AttributeId::EntityInteractionRange)
        .removeModifier("minecraft:creative_mode_entity_range");
  }
  player->flying = player->isSpectator() || (player->creative && sender && sender->flying);
  syncPhysics(*player);
  auto [yaw, pitch] = args.has("direction") ? args.getRotation("direction").resolve(src)
                                            : std::pair{src.yaw, src.pitch};
  if (!player->face(yaw, pitch))
    return fail(src, "Invalid rotation");
  player->createMenu = ctx.createLocalMenu;
  std::vector<ItemStack> menuItems;
  if (!loadFakePlayer(*player, menuItems))
    return fail(src, "Cannot load fake player inventory. Check the server log.");
  if (!level->addEntity(player))
    return fail(src, "Could not add player");
  player->restoreMenuItems(std::move(menuItems));
  src.success("Spawned " + name);
  return 1;
}

template <class Fn> auto control(Fn fn) {
  return [fn](const Context &ctx, Source &src, const Args &args) {
    auto *player = dynamic_cast<FakePlayer *>(findPlayer(ctx, src, args.getString("name")));
    if (!player || !player->isAlive())
      return fail(src, "Target must be an active Carpet fake player");
    if constexpr (std::is_same_v<decltype(fn(*player, args, src)), bool>) {
      if (!fn(*player, args, src))
        return fail(src, "Action unavailable for this player or target");
    } else {
      fn(*player, args, src);
    }
    return 1;
  };
}

inline void installPlayer(Dispatcher &dispatcher) {
  auto target = argument("name", Kind::StringWord);
  target.suggests([](const Context *ctx, const Source &src, const Args &) {
    std::vector<std::string> names{"Steve", "Alex"};
    auto collect = [&](World &world) {
      for (auto *e : world.players())
        if (auto *p = dynamic_cast<ServerPlayer *>(e); p && !p->isRemoved() &&
            std::find(names.begin(), names.end(), p->username) == names.end())
          names.push_back(p->username);
    };
    if (ctx)
      forLevels(*ctx, src, collect);
    else if (src.world)
      collect(*src.world);
    return names;
  });
  auto create = literal("spawn");
  create.executes(spawn);
  auto mode = [] { return argument("mode", Kind::GameMode).executes(spawn); };
  create.then(literal("in").requiresPermission(2).then(mode()));
  create.then(literal("at").then(argument("position", Kind::Vec3).executes(spawn)
      .then(literal("facing").then(argument("direction", Kind::Rotation).executes(spawn)
          .then(literal("in").then(argument("dimension", Kind::Dimension).executes(spawn)
              .then(literal("in").requiresPermission(2).then(mode()))))))));
  target.then(std::move(create));
  target.then(literal("kill").executes(control([](FakePlayer &p, const Args &, const Source &) { p.discard(); })));
  target.then(literal("stop").executes(control([](FakePlayer &p, const Args &, const Source &) { p.stop(); })));
  auto mount = [](bool any) {
    return control([any](FakePlayer &p, const Args &, const Source &) {
      return p.mountNearby(any);
    });
  };
  target.then(literal("mount").executes(mount(false))
                  .then(literal("anything").executes(mount(true))));
  target.then(literal("dismount").executes(control(
      [](FakePlayer &p, const Args &, const Source &) { p.stopRiding(); })));
  auto turn = literal("turn");
  for (std::string dir : {"left", "right", "back"})
    turn.then(literal(dir).executes(control([dir](FakePlayer &p, const Args &, const Source &) {
      p.face(p.yaw + (dir == "left" ? -90 : dir == "right" ? 90 : 180), p.pitch);
    })));
  turn.then(argument("rotation", Kind::Rotation).executes(control(
      [](FakePlayer &p, const Args &a, const Source &src) {
        const auto [yaw, pitch] = a.getRotation("rotation").resolve(src);
        // Carpet 26.1 passes Vec2.x (pitch) as yaw and Vec2.y as pitch.
        return p.face(p.yaw + pitch, p.pitch + yaw);
      })));
  target.then(std::move(turn));
  auto look = literal("look");
  look.then(literal("at").then(argument("position", Kind::Vec3).executes(control(
      [](FakePlayer &p, const Args &a, const Source &src) {
        const auto d = a.getCoords("position").resolve(src) - p.eyePosition();
        if (!d.isFinite() || d.lengthSqr() == 0)
          return false;
        constexpr double degrees = 180.0 / std::numbers::pi;
        p.face(std::atan2(-d.x, d.z) * degrees,
               -std::atan2(d.y, std::hypot(d.x, d.z)) * degrees);
        return true;
      }))));
  look.then(argument("rotation", Kind::Rotation).executes(control([](FakePlayer &p, const Args &a, const Source &src) {
    auto [yaw, pitch] = a.getRotation("rotation").resolve(src);
    return p.face(pitch, yaw);
  })));
  for (std::string dir : {"north", "south", "east", "west", "up", "down"})
    look.then(literal(dir).executes(control([dir](FakePlayer &p, const Args &, const Source &) {
      if (dir == "up" || dir == "down")
        p.face(p.yaw, dir == "up" ? -90 : 90);
      else
        p.face(dir == "north" ? 180 : dir == "east" ? -90 : dir == "west" ? 90 : 0, 0);
    })));
  target.then(std::move(look));
  auto move = literal("move");
  move.executes(control([](FakePlayer &p, const Args &, const Source &) { p.stopMovement(); }));
  for (std::string dir : {"forward", "backward", "left", "right"})
    move.then(literal(dir).executes(control([dir](FakePlayer &p, const Args &, const Source &) {
      if (dir == "left" || dir == "right")
        p.strafe = dir == "left" ? 1 : -1;
      else
        p.forward = dir == "forward" ? 1 : -1;
    })));
  target.then(std::move(move));
  for (std::string action : {"sneak", "unsneak", "sprint", "unsprint"})
    target.then(literal(action).executes(control([action](FakePlayer &p, const Args &, const Source &) {
      if (action == "sprint")
        p.setShiftKeyDown(false);
      if (action == "sneak")
        p.setSprinting(false);
      if (action.ends_with("sneak"))
        p.setShiftKeyDown(action == "sneak");
      else
        p.setSprinting(action == "sprint");
    })));
  target.then(literal("menu").executes(control(
      [](FakePlayer &p, const Args &, Source &src) {
        if (auto *m = p.screens()) {
          src.success(m->describe());
          return true;
        }
        return false;
      })));
  target.then(literal("close").executes(control(
      [](FakePlayer &p, const Args &, const Source &) { p.closeCurrentMenu(); })));
  auto screen = [](auto fn) {
    return control([fn](FakePlayer &p, const Args &a, const Source &) {
      auto *m = p.screens();
      return m && !p.isSpectator() && fn(*m, a);
    });
  };
  auto click = argument("slot", Kind::Integer).bounds(-999, 89);
  auto pickup = [&](int button, int type) {
    return screen([=](LocalPlayerMenu &m, const Args &a) {
      return m.click(a.getInt("slot"), button, type);
    });
  };
  click.executes(pickup(0, 0))
      .then(literal("left").executes(pickup(0, 0)))
      .then(literal("right").executes(pickup(1, 0)))
      .then(literal("throw").executes(pickup(0, 4)))
      .then(literal("throwStack").executes(pickup(1, 4)))
      .then(literal("clone").executes(pickup(2, 3)))
      .then(literal("collect").executes(pickup(0, 6)))
      .then(literal("swap").then(argument("hotbar", Kind::Integer).bounds(1, 9)
          .executes(screen([](LocalPlayerMenu &m, const Args &a) {
            return m.click(a.getInt("slot"), a.getInt("hotbar") - 1, 2);
          }))))
      .then(literal("offhand").executes(pickup(40, 2)))
      .then(literal("drag").then(argument("mask", Kind::Integer).bounds(0, 10)
          .executes(screen([](LocalPlayerMenu &m, const Args &a) {
            const int mask = a.getInt("mask");
            return (mask & 3) != 3 && m.click(a.getInt("slot"), mask, 5);
          }))));
  target.then(literal("click").then(std::move(click)));
  target.then(literal("button").then(argument("id", Kind::Integer).bounds(0, 65535)
      .executes(screen([](LocalPlayerMenu &m, const Args &a) { return m.button(a.getInt("id")); }))));
  target.then(literal("selectTrade").then(argument("offer", Kind::Integer).bounds(0, 65535)
      .executes(screen([](LocalPlayerMenu &m, const Args &a) { return m.select(a.getInt("offer")); }))));
  target.then(literal("rename").executes(screen([](LocalPlayerMenu &m, const Args &) {
      return m.rename("");
    })).then(argument("text", Kind::StringGreedy)
      .executes(screen([](LocalPlayerMenu &m, const Args &a) { return m.rename(a.getString("text")); }))));
  auto crafter = argument("slot", Kind::Integer).bounds(0, 8);
  for (bool enabled : {false, true})
    crafter.then(literal(enabled ? "enable" : "disable").executes(
        screen([enabled](LocalPlayerMenu &m, const Args &a) { return m.crafter(a.getInt("slot"), enabled); })));
  target.then(literal("crafter").then(std::move(crafter)));
  auto beacon = screen([](LocalPlayerMenu &m, const Args &a) {
    return m.beacon(a.getInt("primary"), a.has("secondary") ? a.getInt("secondary") : -1);
  });
  target.then(literal("beacon").then(argument("primary", Kind::Integer).bounds(0, 255)
      .executes(beacon).then(argument("secondary", Kind::Integer).bounds(0, 255).executes(beacon))));
  target.then(literal("quickMove").then(argument("slot", Kind::Integer).bounds(0, 89)
      .executes(control([](FakePlayer &p, const Args &a, const Source &) {
        return p.quickMove(a.getInt("slot"));
      }))));
  target.then(literal("hotbar").then(argument("slot", Kind::Integer).bounds(1, 9)
      .executes(control([](FakePlayer &p, const Args &a, const Source &) { p.selectHotbar(a.getInt("slot") - 1); }))));
  auto schedule = [&](std::string name, Action FakePlayer::*field) {
    auto start = [field](bool once) {
      return control([field, once](FakePlayer &p, const Args &a, const Source &) {
        int period = a.has("ticks") ? a.getInt("ticks") : 1;
        p.startAction(field, {period, period, once, !once && !a.has("ticks")});
      });
    };
    auto node = literal(name);
    node.executes(start(true))
        .then(literal("once").executes(start(true)))
        .then(literal("continuous").executes(start(false)))
        .then(literal("interval").then(argument("ticks", Kind::Integer)
            .bounds(1, 2147483647).executes(start(false))));
    if (name == "drop" || name == "dropStack") {
      auto drop = [stack = name == "dropStack"](int slot) {
        return control([stack, slot](FakePlayer &p, const Args &a, const Source &) {
          return p.dropSlot(a.has("slot") ? a.getInt("slot") : slot, stack);
        });
      };
      node.then(literal("mainhand").executes(drop(-1)))
          .then(literal("offhand").executes(drop(40)))
          .then(literal("all").executes(drop(-2)))
          .then(argument("slot", Kind::Integer).bounds(0, 40).executes(drop(0)));
    }
    target.then(std::move(node));
  };
  schedule("jump", &FakePlayer::jumpAction);
  schedule("attack", &FakePlayer::attackAction);
  schedule("use", &FakePlayer::useAction);
  schedule("drop", &FakePlayer::dropAction);
  schedule("dropStack", &FakePlayer::dropStackAction);
  schedule("swapHands", &FakePlayer::swapAction);
  dispatcher.registerCommand(literal("player")
      .require([](const Source &src) { return tuff::carpet::enabled(commandPlayer, src); })
      .then(std::move(target)));
}

} // namespace tuff::carpet
