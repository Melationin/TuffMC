#include <tuff_plugin/plugin.hpp>
#include <cassert>
#include <memory>

namespace {
TpTaskFn run;
void *job;
std::weak_ptr<int> capture;

struct Tasks final : tp::Plugin {
  uint64_t token{};
  TpStatus onEnable() {
    auto first = std::make_shared<int>(7);
    capture = first;
    return schedule(0, 1, [this, first]() -> TpStatus {
      assert(cancel(token) == TP_OK);
      assert(!capture.expired() && *first == 7);
      auto second = std::make_shared<int>(42);
      return schedule(0, 0, [second]() -> TpStatus {
        assert(capture.expired());
        capture = second;
        throw 1;
      }, token);
    }, token);
  }
};
} // namespace
TUFF_PLUGIN_ENTRY(Tasks, "test.jobs", "1.0.0")

int main() {
  TpHost host{};
  host.header = {1, TP_ABI_MINOR, sizeof(host)};
  host.schedule = [](void *, uint64_t, uint64_t, TpTaskFn fn, void *data,
                     uint64_t *out) -> TpStatus {
    static uint64_t next = 0;
    run = fn;
    job = data;
    *out = ++next;
    return TP_OK;
  };
  host.cancel = [](void *, uint64_t token) -> TpStatus {
    return token == 1 ? TP_OK : TP_STALE;
  };
  TpPlugin descriptor{};
  void *instance = nullptr;
  assert(tuff_plugin_query_v1(&host.header, &descriptor, sizeof(descriptor)) == TP_OK);
  assert(descriptor.create(&host, &instance) == TP_OK);
  assert(descriptor.load(instance) == TP_OK && descriptor.enable(instance) == TP_OK);
  assert(!capture.expired());
  assert(run(job) == TP_OK && capture.expired());
  assert(run(job) == TP_FAULT && capture.expired());
  assert(descriptor.disable(instance) == TP_OK);
  descriptor.destroy(instance);
}
