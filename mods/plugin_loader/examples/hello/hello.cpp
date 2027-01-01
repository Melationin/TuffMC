#include <tuff_plugin/plugin.hpp>

#include <charconv>
#include <string>

class Hello final : public tp::Plugin {
  static constexpr std::string_view permission = "demo.hello.greet";

  TpStatus greet(tp::Invocation call) {
    uint64_t online = 0;
    auto status = players([&](const TpPlayer &) {
      ++online;
      return TP_OK;
    });
    if (status != TP_OK) return status;
    const auto args = call.args();
    return call.reply("Hello " + std::string(args.empty() ? "world" : args) +
                      " online=" + std::to_string(online));
  }

  static TpStatus add(tp::Invocation call) {
    const auto args = call.args();
    if (args.empty()) return TP_INVALID;
    int32_t n{};
    const auto end = args.data() + args.size();
    const auto result = std::from_chars(args.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end) return TP_INVALID;
    return call.reply("Sum " + std::to_string(static_cast<int64_t>(n) + 1));
  }

  TpStatus broadcast() {
    constexpr auto text = "Hello tick";
    const auto logged = log(text);
    const auto sent = players([&](const TpPlayer &player) { return message(player.player, text); });
    return logged == TP_OK ? sent : logged;
  }

public:
  TpStatus onEnable() {
    auto status = command({"hello", "hello", permission, TP_ARG_GREEDY, TP_DEFAULT_OP},
                          [this](tp::Invocation call) { return greet(call); });
    if (status != TP_OK) return status;
    status = command({"helloadd", "helloadd", permission, TP_ARG_INTEGER, TP_DEFAULT_OP}, add);
    if (status != TP_OK) return status;
    uint64_t token{};
    return schedule(20, 20, [this] { return broadcast(); }, token);
  }
};

TUFF_PLUGIN_ENTRY(Hello, "demo.hello", "1.0.0")
