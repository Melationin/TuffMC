#pragma once
#include "game.hpp"
#include "../bridge/action.hpp"
#include "../bridge/mining.hpp"
#include "../runtime/events.hpp"
#include "../runtime/worker.hpp"
#include "../runtime/services.hpp"
#include <chrono>
#include <array>
#include <set>

namespace tuff::plugin {
class Instance;

class Hub final : public MiningSink, public ActionSink {
public:
  Hub(Game &, std::filesystem::path, std::vector<World *>);
  ~Hub();
  void sync();
  void player(Online, bool joining);
  void pump();
  TpStatus reward(uint64_t owner, const TpEvent &, uint32_t count);
  bool before(World &, ServerPlayer &, Pos, const BlockState &, uint64_t) override;
  void after(World &, ServerPlayer &, Pos, const BlockState &, uint64_t) override;

  Game &game;
  const std::filesystem::path dir;
  Events events;
  Worker worker;
  Services services;
  struct Measurements {
    uint64_t calls{}, faults{}, slow{}, maxUs{};
    std::array<uint64_t, TP_EVENT_LAST + 1> eventCalls{}, eventUs{};
  };
  using Clock = std::chrono::steady_clock;
  std::map<std::string, Measurements> stats;
  std::set<uint64_t> failed;
  void record(Instance &, Clock::time_point, TpStatus, const char *phase,
              uint32_t event = 0, uint64_t action = 0);
  std::vector<std::pair<uint64_t, uint64_t>> lost;
  uint64_t maxBoundaryUs{}, expired{};
  std::map<uint64_t, Instance *> active;
  std::set<std::string> required, blocked;
private:
  struct Grant {
    uint64_t owner, action, revision;
    TpHandle actor;
    std::weak_ptr<ServerPlayer> body;
    World *world;
    Pos pos;
    uint32_t count;
  };
  std::vector<Grant> grants_;
  std::vector<World *> worlds_;
  void identify(Action &, Entity *) override;
  Action *proposal_ = nullptr;
  bool decide(Action &) override;
  bool action(const Action &, bool, bool) override;
  struct Rate { Clock::time_point start{}; unsigned count{}; };
  std::map<uint32_t, Rate> channels_;
  ActionMask boundMask_{};
  bool bound_ = false;
  std::set<std::weak_ptr<void>, std::owner_less<>> joined_;
  TpStatus dispatch(uint64_t, TpEventFn, void *, const TpEvent &);
  bool mining(uint32_t, World &, ServerPlayer &, Pos, const BlockState &, uint64_t);
};
} // namespace tuff::plugin
