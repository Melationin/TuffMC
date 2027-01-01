#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/world.h>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

// A player can save one point per profile. Store a versioned value, never an
// engine handle: handles expire when the server or the entity body changes.
class Home final : public tp::Plugin {
  TpStatus run(tp::Invocation command, bool save) {
    auto *ctx = api().context;
    auto player = command.actor();
    TpEntitySnapshot p{};
    if (!player.host || api().entity->get(ctx, player, &p) != TP_OK)
      return command.reply("Join the server to use this command.");
    char key[256], data[512];
    uint32_t size = sizeof key;
    if (api().world->dimension(ctx, p.world, key, &size) != TP_OK)
      return command.reply("Cannot read this dimension.");
    const std::string dimension(key, size);
    if (save) {
      std::ostringstream out;
      out.imbue(std::locale::classic());
      out << std::setprecision(std::numeric_limits<double>::max_digits10)
          << "1 " << dimension << ' ' << p.position.x << ' ' << p.position.y << ' '
          << p.position.z << ' ' << p.yaw << ' ' << p.pitch;
      const auto value = out.str();
      const auto rc = api().entity->put_data(ctx, player,
          {value.data(), static_cast<uint32_t>(value.size())});
      return command.reply(rc == TP_OK ? "Home saved." : "Cannot save home.");
    }
    size = sizeof data;
    if (api().entity->get_data(ctx, player, data, &size) != TP_OK)
      return command.reply("Set a home with /sethome first.");
    std::istringstream in(std::string(data, size));
    in.imbue(std::locale::classic());
    TpEntityVec dest;
    float yaw, pitch;
    std::string world;
    int version;
    if (!(in >> version >> world >> dest.x >> dest.y >> dest.z >> yaw >> pitch) || version != 1)
      return command.reply("Unknown home data.");
    if (dimension != world) return command.reply("Return to the saved dimension first.");
    TpHandle moved{};
    const auto rc = api().entity->teleport(ctx, player, p.world, dest, yaw, pitch, &moved);
    if (rc == TP_DENIED) return command.reply("Teleport cancelled.");
    if (rc == TP_NOT_LOADED) return command.reply("Home chunk is not loaded.");
    return command.reply(rc == TP_OK ? "Welcome home." : "Cannot teleport right now.");
  }

public:
  TpStatus onEnable() {
    auto status = command({"sethome", "sethome", "demo.home.use", TP_ARG_NONE, TP_DEFAULT_ALL},
                          [this](auto call) { return run(call, true); });
    if (status != TP_OK) return status;
    return command({"home", "home", "demo.home.use", TP_ARG_NONE, TP_DEFAULT_ALL},
                   [this](auto call) { return run(call, false); });
  }
};
TUFF_PLUGIN_ENTRY(Home, "demo.home", "1.0.0")
