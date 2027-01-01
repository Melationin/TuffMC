#pragma once
#include <tuff_plugin/gui.h>
#include <tuff_plugin/inventory.h>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/world.h>
#include <tuff_plugin/server.h>
#include "commands.hpp"
#include "game.hpp"
#include "../runtime/storage.hpp"
#include "../runtime/library.hpp"
#include "../runtime/scheduler.hpp"

namespace tuff::plugin {
// A generation owns every resource that can dispatch into its library.
class Edits;
class Hub;
class Instance {
  friend class Hub;
  template<class Fn> friend TpStatus access(void *, bool, Fn &&) noexcept;
public:
  Instance(const Package &, const Library &, command::Dispatcher &, Game &,
           Scheduler &, Hub &, bool candidate = false);
  ~Instance();
  Instance(const Instance &) = delete;
  Instance &operator=(const Instance &) = delete;
  void activate(Instance *previous = nullptr);
  void reload() { storage_.reload(); }
  bool protects() const { return protector_; }
  const auto &id() const { return package_.id; }
  void disable() noexcept;
  void retire() noexcept;
  uint64_t generation() const noexcept { return generation_; }
  uint32_t commandCount() const noexcept { return commands_; }
  uint32_t taskCount() const noexcept { return scheduled_; }
private:
  enum class Phase { Creating, Loading, Enabling, Active, Closing, Closed };
  struct Scope;
  void extend();
  TpStatus service(TpServiceFn, void *, TpString, char *, uint32_t *);
  void complete(TpDoneFn, void *, uint64_t, TpStatus, TpString);
  bool wasActive_ = false;
  // Jobs originating from player callbacks must not cross reconnect, respawn
  // or a dimension transfer. Jobs from the console have no subject.
  std::map<uint64_t, std::pair<TpHandle,uint64_t>> subjects_;
  TpStatus event(TpEventFn, void *, const TpEvent &);
  Edits *edits_ = nullptr;
  const TpEvent *event_ = nullptr;
  bool protector_ = false, candidate_ = false;
  Hub &hub_;
  Storage storage_;
  static thread_local Instance *current_;
  template<class Fn> static TpStatus checked(void *, Fn &&) noexcept;
  static TpStatus log(void *, TpString);
  static TpStatus capability(void *, TpString);
  static TpStatus commandEntry(void *, const TpCommand *);
  static TpStatus schedule(void *, uint64_t, uint64_t, TpTaskFn, void *, uint64_t *);
  static TpStatus cancel(void *, uint64_t);
  static TpStatus players(void *, TpPlayerFn, void *);
  static TpStatus message(void *, TpHandle, TpString);
  static TpStatus block(void *, TpHandle, int32_t, int32_t, int32_t, char *, uint32_t *);
  static TpStatus reply(void *, TpString);
  int invoke(command::Source &, std::string_view, TpCommandFn, void *);
  bool readable() const;
  bool observing() const { return event_ && event_->priority == TP_MONITOR; }
  const Package &package_;
  const TpPlugin &plugin_;
  Game &game_;
  Scheduler &tasks_;
  CommandRoots roots_;
  Phase phase_ = Phase::Creating;
  uint64_t generation_;
  TpGuiApi gui_{};
  TpInventoryApi inventory_{};
  TpEntityApi entity_{};
  TpWorldApi world_{};
  TpServerApi server_{};
  TpHost api_;
  void *object_ = nullptr;
  bool failedRegistration_ = false;
  uint32_t commands_ = 0, scheduled_ = 0;
  void *invocation_ = nullptr;
  TpHandle sender_{};
};
} // namespace tuff::plugin
