#include <tuff_plugin/plugin.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <string>
#include <vector>

namespace {
using View = std::string_view;

TpString borrow(View value) {
  return {value.data(), static_cast<uint32_t>(value.size())};
}

View word(View &input) {
  const auto start = input.find_first_not_of(" \t");
  if (start == View::npos) return {};
  input.remove_prefix(start);
  const auto token = input.substr(0, input.find_first_of(" \t"));
  input.remove_prefix(token.size());
  return token;
}

struct Region {
  std::string dimension;
  std::array<int32_t, 6> bounds{};
  bool operator==(const Region &) const = default;

  bool parse(View input) {
    auto id = word(input);
    if (id.empty() || id.size() > 256) return false;
    const auto split = id.find(':');
    if (split == 0 || split == id.size() - 1) return false;
    constexpr View alphabet = "abcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (split != View::npos && id.substr(0, split).find_first_not_of(alphabet) != View::npos)
      return false;
    const auto path = split == View::npos ? id : id.substr(split + 1);
    if (path.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-/") != View::npos)
      return false;
    dimension = split == View::npos ? "minecraft:" + std::string(id) : std::string(id);
    if (dimension.size() > 256) return false;
    for (auto &coordinate : bounds) {
      auto token = word(input);
      if (token.empty()) return false;
      const auto end = token.data() + token.size();
      auto [p, error] = std::from_chars(token.data(), end, coordinate);
      if (error != std::errc{} || p != end) return false;
    }
    if (!word(input).empty()) return false;
    for (size_t i = 0; i < 3; ++i)
      if (bounds[i] > bounds[i + 3]) std::swap(bounds[i], bounds[i + 3]);
    return true;
  }

  bool contains(const TpEvent &e) const {
    return dimension == View(e.dimension.data, e.dimension.size) &&
           bounds[0] <= e.x && e.x <= bounds[3] &&
           bounds[1] <= e.y && e.y <= bounds[4] &&
           bounds[2] <= e.z && e.z <= bounds[5];
  }
};

class Protection final : public tp::Plugin {
  static constexpr View key = "regions.v1";
  static constexpr size_t limit = 65536;
  std::vector<Region> regions_;
  std::string saved_;

  TpStatus bypassEnabled(bool &enabled) const {
    char buffer[5];
    uint32_t size = sizeof buffer;
    auto status = api().config(api().context, borrow("allow_bypass"), borrow("true"), buffer, &size);
    if (status != TP_OK) return status;
    if (size == 4 && View(buffer, size) == "true") enabled = true;
    else if (size == 5 && View(buffer, size) == "false") enabled = false;
    else return TP_INVALID;
    return TP_OK;
  }

  TpStatus before(const TpEvent &event) const {
    if (!event.dimension.data || !event.dimension.size) return TP_DENIED;
    for (const auto &region : regions_) {
      if (!region.contains(event)) continue;
      if (api().allowed(api().context, event.actor, borrow("demo.protection.bypass")) != TP_OK)
        return TP_DENIED;
      bool enabled = false;
      return bypassEnabled(enabled) == TP_OK && enabled ? TP_OK : TP_DENIED;
    }
    return TP_OK;
  }

  TpStatus protect(tp::Invocation call) {
    Region region;
    if (!region.parse(call.args()))
      return call.reply("Usage: /protect <dimension> <x1> <y1> <z1> <x2> <y2> <z2>");
    if (std::find(regions_.begin(), regions_.end(), region) != regions_.end())
      return call.reply("Already protected " + region.dimension);
    auto next = saved_ + region.dimension;
    for (auto n : region.bounds) next += " " + std::to_string(n);
    next += '\n';
    if (next.size() > limit) return call.reply("Protection storage full");
    // Finish all allocations before persisting. Publish only after the host succeeds.
    auto reply = "Protected " + region.dimension;
    regions_.reserve(regions_.size() + 1);
    if (api().put(api().context, borrow(key), borrow(next)) != TP_OK)
      return call.reply("Failed to save protection");
    saved_.swap(next);
    regions_.push_back(std::move(region));
    return call.reply(reply);
  }

  TpStatus restore() {
    uint32_t size = 0;
    auto status = api().get(api().context, borrow(key), nullptr, &size);
    if (status == TP_NOT_LOADED) return TP_OK;
    if (status != TP_SHORT) return status == TP_OK ? TP_INVALID : status;
    if (!size || size > limit) return TP_INVALID;
    saved_.resize(size);
    status = api().get(api().context, borrow(key), saved_.data(), &size);
    if (status != TP_OK) return status;
    if (size != saved_.size()) return TP_INVALID;
    View input = saved_;
    while (!input.empty()) {
      const auto end = input.find('\n');
      if (end == View::npos || !regions_.emplace_back().parse(input.substr(0, end))) return TP_INVALID;
      input.remove_prefix(end + 1);
    }
    return TP_OK;
  }

public:
  TpStatus onEnable() {
    if (!api().listen || !api().allowed || !api().config || !api().put || !api().get)
      return TP_UNSUPPORTED;
    bool enabled{};
    auto status = bypassEnabled(enabled);
    if (status != TP_OK) return status;
    status = restore();
    if (status != TP_OK) return status;
    status = command({"protect", "protect", "demo.protection.manage", TP_ARG_GREEDY, TP_DEFAULT_OP},
                     [this](tp::Invocation call) { return protect(call); });
    if (status != TP_OK) return status;
    for (auto kind : {TP_BREAK_BEFORE, TP_PLACE, TP_BUCKET}) {
      status = listen(kind, [this](const TpEvent &event) -> TpStatus {
        return event.readonly ? TP_OK : before(event);
      });
      if (status != TP_OK) return status;
    }
    return TP_OK;
  }
};
} // namespace

TUFF_PLUGIN_ENTRY(Protection, "demo.protection", "1.0.0")
