#include <tuff_plugin/plugin.hpp>

class Callbacks final : public tp::Plugin {
public:
  TpStatus onEnable() {
    auto status = command({"fail", "", ""}, [](tp::Invocation) -> TpStatus { throw 5; });
    if (status != TP_OK) return status;
    uint64_t token{};
    return schedule(1, 1, [this]() -> TpStatus {
      // A visitor exception must stop at the inner boundary before returning
      // through the C enumerator.
      auto result = players([](const TpPlayer &) -> TpStatus { throw 6; });
      if (result != TP_FAULT) return TP_INVALID;
      throw 7;
    }, token);
  }
};

TUFF_PLUGIN_ENTRY(Callbacks, "test.callbacks", "1.0.0")
