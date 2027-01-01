#include <tuff_plugin/abi.h>

#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#ifdef NDEBUG
#error SDK host requires assertions
#endif

static int equal(TpString value, const char *text) {
  return value.size == strlen(text) && (!value.size || !memcmp(value.data, text, value.size));
}

typedef struct {
  TpCommandFn run;
  void *user;
} Binding;

typedef struct {
  Binding commands[2];
  unsigned registered, online, logs, messages, visitor_faults;
  uint64_t delay, period;
  TpTaskFn task;
  void *user;
  int reject_second;
} State;

static TpStatus record_command(void *context, const TpCommand *cmd) {
  State *s = context;
  unsigned index = s->registered;
  assert(index < 2 && cmd->run && cmd->user);
  if (!equal(cmd->name, "fail")) {
    const char *name = index ? "helloadd" : "hello";
    assert(equal(cmd->name, name) && equal(cmd->alias, name));
    assert(equal(cmd->permission, "demo.hello.greet") && cmd->permission_default == TP_DEFAULT_OP);
    assert(cmd->arg_kind == (index ? TP_ARG_INTEGER : TP_ARG_GREEDY));
  }
  if (index && s->reject_second) return TP_CONFLICT;
  s->commands[s->registered++] = (Binding){cmd->run, cmd->user};
  return TP_OK;
}

static TpStatus schedule(void *context, uint64_t delay, uint64_t period, TpTaskFn fn,
                         void *user, uint64_t *token) {
  State *s = context;
  assert(!s->task && fn && user && token);
  s->delay = delay;
  s->period = period;
  s->task = fn;
  s->user = user;
  *token = 17;
  return TP_OK;
}

static TpStatus players(void *context, TpPlayerFn fn, void *user) {
  State *s = context;
  for (unsigned i = 0; i < s->online; ++i) {
    TpPlayer player = {.player = {99, 8, 1, i}};
    TpStatus status = fn(user, &player);
    if (status == TP_FAULT) ++s->visitor_faults;
    if (status != TP_OK) return status;
  }
  return TP_OK;
}

static TpStatus message(void *context, TpHandle player, TpString text) {
  State *s = context;
  assert(equal(text, "Hello tick"));
  assert(player.host == 99 && player.generation == 8 && player.kind == 1);
  assert(s->online && player.slot == s->messages % s->online);
  ++s->messages;
  return TP_OK;
}

static TpStatus record_log(void *context, TpString text) {
  assert(equal(text, "Hello tick"));
  ++((State *)context)->logs;
  return TP_OK;
}

static TpStatus reply(void *context, TpString text) {
  const char **expected = context;
  assert(*expected && equal(text, *expected));
  *expected = NULL;
  return TP_OK;
}

static void invoke(Binding binding, const char *args, const char *expected, TpStatus status) {
  const char *pending = expected;
  TpInvocation call = {.args = {args, args ? (uint32_t)strlen(args) : 0},
                       .context = &pending, .reply = reply};
  assert(binding.run(binding.user, &call) == status && !pending);
}

static void hello(State *s) {
  assert(s->registered == 2 && s->task && s->delay == 20 && s->period == 20);
  invoke(s->commands[0], NULL, "Hello world online=0", TP_OK);
  s->online = 2;
  invoke(s->commands[0], "two words", "Hello two words online=2", TP_OK);
  invoke(s->commands[0], "", "Hello world online=2", TP_OK);
  invoke(s->commands[1], "-2147483648", "Sum -2147483647", TP_OK);
  invoke(s->commands[1], "2147483647", "Sum 2147483648", TP_OK);
  invoke(s->commands[1], "2147483648", NULL, TP_INVALID);
  invoke(s->commands[1], "4x", NULL, TP_INVALID);
  invoke(s->commands[1], NULL, NULL, TP_INVALID);
  for (unsigned step = 1; step <= 60; ++step) {
    if (step == 41) s->online = 0;
    if (step >= s->delay && (step - s->delay) % s->period == 0)
      assert(s->task(s->user) == TP_OK);
    assert(s->logs == step / 20 && s->messages == (step < 40 ? step / 20 * 2 : 4));
  }
}

static TpPlugin negotiate(TpQuery query, const char *id) {
  struct {
    TpPlugin plugin;
    uint64_t sentinel;
  } out = {.sentinel = 0xfeed};
  TpHeader header = {1, TP_ABI_MINOR, sizeof(TpHeader)};
  assert(query(NULL, &out.plugin, sizeof(TpPlugin)) == TP_INVALID);
  assert(query(&header, NULL, sizeof(TpPlugin)) == TP_INVALID);
  assert(query(&header, &out.plugin, sizeof(TpPlugin) - 1) == TP_SHORT);
  header.size--;
  assert(query(&header, &out.plugin, sizeof(TpPlugin)) == TP_SHORT);
  header.size++;
  header.major = 2;
  assert(query(&header, &out.plugin, sizeof(TpPlugin)) == TP_UNSUPPORTED);
  assert(!out.plugin.create && !out.plugin.header.size && out.sentinel == 0xfeed);
  header.major = 1;
  header.minor = 0;
  assert(query(&header, &out.plugin, sizeof(TpPlugin)) == TP_UNSUPPORTED);
  header.minor = TP_ABI_MINOR;
  assert(query(&header, &out.plugin, sizeof(TpPlugin)) == TP_OK);
  out.plugin = (TpPlugin){0};
  header.minor = TP_ABI_MINOR;
  assert(query(&header, &out.plugin, sizeof(out)) == TP_OK);
  TpPlugin p = out.plugin;
  assert(out.sentinel == 0xfeed && p.header.size == sizeof(p));
  assert(p.header.major == 1 && p.header.minor == TP_ABI_MINOR);
  assert(equal(p.id, id) && equal(p.version, "1.0.0"));
  assert(p.create && p.load && p.enable && p.disable && p.destroy);
  return p;
}

int main(int argc, char **argv) {
  assert(argc == 3);
  void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    fprintf(stderr, "%s\n", dlerror());
    return 1;
  }
  TpQuery query = (TpQuery)dlsym(lib, "tuff_plugin_query_v1");
  assert(query);
  TpPlugin p = negotiate(query, argv[2]);
  State s = {0};
  TpHost host = {.header = {1, TP_ABI_MINOR, sizeof(TpHost)}, .context = &s,
                 .log = record_log, .command = record_command, .schedule = schedule,
                 .players = players, .message = message};
  void *instance = NULL;
  assert(p.load(NULL) == TP_INVALID && p.enable(NULL) == TP_INVALID);
  assert(p.create(NULL, &instance) == TP_INVALID && p.create(&host, NULL) == TP_INVALID);
  host.header.size--;
  assert(p.create(&host, &instance) == TP_SHORT && !instance);
  host.header.size++;
  host.header.major++;
  assert(p.create(&host, &instance) == TP_UNSUPPORTED && !instance);
  host.header.major--;
  if (equal(p.id, "test.fault")) {
    assert(p.create(&host, &instance) == TP_FAULT && !instance);
    assert(p.create(&host, &instance) == TP_OK && instance);
    assert(p.load(instance) == TP_FAULT);
    assert(p.enable(instance) == TP_FAULT);
    assert(p.disable(instance) == TP_FAULT);
    p.destroy(instance);
  } else {
    for (unsigned generation = 0; generation < 2; ++generation) {
      host.header.minor = TP_ABI_MINOR + generation;
      assert(p.create(&host, &instance) == TP_OK && instance);
      assert(p.load(instance) == TP_OK && !s.registered && !s.task);
      assert(p.enable(instance) == TP_OK);
      if (equal(p.id, "demo.hello")) {
        hello(&s);
      } else if (equal(p.id, "test.callbacks")) {
        assert(s.registered == 1 && s.task);
        invoke(s.commands[0], NULL, NULL, TP_FAULT);
        s.online = 1;
        assert(s.task(s.user) == TP_FAULT && s.visitor_faults == 1);
      } else {
        assert(equal(p.id, "demo.empty") && !s.registered && !s.task);
      }
      s = (State){0}; // Simulated host revocation before disable.
      assert(p.disable(instance) == TP_OK);
      p.destroy(instance);
    }
    if (equal(p.id, "demo.hello")) {
      s.reject_second = 1;
      assert(p.create(&host, &instance) == TP_OK && p.load(instance) == TP_OK);
      assert(p.enable(instance) == TP_CONFLICT && s.registered == 1 && !s.task);
      s = (State){0};
      p.destroy(instance);
      host.command = NULL;
      assert(p.create(&host, &instance) == TP_OK && p.load(instance) == TP_OK);
      assert(p.enable(instance) == TP_UNSUPPORTED);
      p.destroy(instance);
    }
  }
  printf("PASS %s negotiation and callbacks\n", argv[2]);
  return 0;
}
