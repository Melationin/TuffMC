#include "events.hpp"
#include "logger.hpp"
#include <charconv>
#include <unordered_map>

namespace tuff::carpet::monitor {
namespace {
struct Point {
  Vec3 pos, motion;
};
struct Track {
  std::weak_ptr<const Entity> owner;
  std::string key;
  std::vector<Point> points;
};
std::unordered_map<const Entity *, Track> tracks;
std::map<std::string, std::vector<nbt::Tag>> pending;
std::int64_t lastTick = -1;
int sequence = 0;

std::string coords(Vec3 v, bool full) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(full ? 9 : 2)
      << '[' << v.x << ", " << v.y << ", " << v.z << ']';
  return out.str();
}

void emit(const std::string &key, auto compose) {
  for (const auto &[name, sub] : subscriptions) {
    auto it = sub.find(key);
    if (it == sub.end() || !connected.contains(name))
      continue;
    auto &queue = pending[name];
    auto submit = [&](menu::Line &line) {
      if (queue.size() < 512)
        queue.push_back(line.component());
      else if (queue.size() == 512)
        queue.push_back(nbt::Tag::makeString("Carpet log truncated (512 lines this tick)"));
    };
    compose(it->second, submit);
  }
}
} // namespace

void refreshAudience() {
  audience = {};
  for (const auto &[name, sub] : subscriptions) {
    if (!connected.contains(name))
      continue;
    audience.tnt |= sub.contains("tnt");
    audience.explosions |= sub.contains("explosions");
    audience.projectiles |= sub.contains("projectiles");
    audience.fallingBlocks |= sub.contains("fallingBlocks");
    audience.pathfinding |= sub.contains("pathfinding");
  }
  std::erase_if(tracks, [](auto &entry) {
    auto &key = entry.second.key;
    return (key == "tnt" && !audience.tnt) || (key == "projectiles" && !audience.projectiles) ||
           (key == "fallingBlocks" && !audience.fallingBlocks);
  });
}

void flushEvents(const std::function<void(std::string_view, const nbt::Tag &)> &send) {
  for (const auto &[name, lines] : pending)
    for (const auto &line : lines)
      send(name, line);
  pending.clear();
  if (!tracks.empty())
    std::erase_if(tracks, [](auto &entry) { return entry.second.owner.expired(); });
}

void sampleTrajectory(const Entity &e, bool falling) {
  auto &entry = tracks[&e];
  if (entry.owner.expired())
    entry = {e.weak_from_this(), falling ? "fallingBlocks" : "projectiles", {}};
  if (entry.points.size() < 4096)
    entry.points.push_back({e.position, e.deltaMovement});
}

void finishTrajectory(const Entity &e) {
  auto it = tracks.find(&e);
  if (it == tracks.end() || it->second.key == "tnt")
    return;
  auto node = tracks.extract(it);
  if (node.mapped().owner.expired())
    return;
  const auto &track = node.mapped();
  emit(track.key, [&](const auto &option, auto submit) {
    menu::Line line;
    for (size_t i = 0; i < track.points.size(); ++i) {
      const auto &p = track.points[i];
      auto text = "Tick: " + std::to_string(i) + " pos " + coords(p.pos, true) +
                  " mot " + coords(p.motion, true);
      if (option == "full")
        submit(menu::Line{}.add(text));
      else {
        line.add(" x").hover(text, "white");
        if (i % 20 == 19 || i + 1 == track.points.size()) {
          submit(line);
          line = {};
        }
      }
    }
  });
}

void tntPrimed(const Entity &e) {
  auto &entry = tracks[&e];
  if (entry.owner.expired())
    entry = {e.weak_from_this(), "tnt", {{e.position, e.deltaMovement}}};
}

void tntExploded(const Entity &e, std::int64_t time) {
  auto node = tracks.extract(&e);
  if (!node || node.mapped().points.empty())
    return;
  if (time != lastTick) {
    lastTick = time;
    sequence = 0;
  }
  ++sequence;
  const auto &p = node.mapped().points.front();
  emit("tnt", [&](const auto &option, auto submit) {
    bool full = option == "full";
    menu::Line line;
    if (full)
      line.add("#" + std::to_string(sequence) + " @" + std::to_string(time) + ": ", "red");
    submit(line.add("P " + coords(p.pos, full) + " " + coords(p.motion, full), "green")
               .add(" E " + coords(e.position, full), "red"));
  });
}

void explosion(Vec3 center, float radius, bool fire, int blocks, int players, std::int64_t tick) {
  emit("explosions", [&](const auto &option, auto submit) {
    const bool full = option == "full";
    menu::Line line;
    line.add("@" + std::to_string(tick) + " ", "gray").add(coords(center, full), "green")
        .add(blocks ? " (affects blocks)" : " (doesn't affect blocks)", "light_purple");
    if (full)
      line.add(" power: " + std::to_string(radius) + " fire: " + (fire ? "true" : "false") +
               " blocks: " + std::to_string(blocks) + " players hit: " + std::to_string(players));
    submit(line);
  });
}

void slowPath(const Entity &e, Vec3 goal, float ms, bool success) {
  emit("pathfinding", [&](const auto &option, auto submit) {
    int threshold = 20;
    std::from_chars(option.data(), option.data() + option.size(), threshold);
    if (ms >= std::max(1, threshold))
      submit(menu::Line{}.add(e.typeName() + " " + coords(e.position, false) + " -> " +
                 coords(goal, false) + " " + std::to_string(ms) + " ms", success ? "green" : "red"));
  });
}
} // namespace tuff::carpet::monitor
