#include <tuff_plugin/plugin.hpp>

class Fault final : public tp::Plugin {
public:
  Fault() {
    static bool first = true;
    if (std::exchange(first, false)) throw 1;
  }

  TpStatus onLoad() { throw 2; }
  TpStatus onEnable() { throw 3; }
  TpStatus onDisable() { throw 4; }
};

TUFF_PLUGIN_ENTRY(Fault, "test.fault", "1.0.0")
