#include <tuff_plugin/plugin.hpp>

class Empty final : public tp::Plugin {};

TUFF_PLUGIN_ENTRY(Empty, "demo.empty", "1.0.0")
