#include "tuff/world/scores/scoreboard.hpp"

#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"

#include <cstdio>

namespace tuff {

namespace {

constexpr std::array<std::string_view, 16> kChatColors = {
    "black",      "dark_blue",   "dark_green", "dark_aqua",
    "dark_red",   "dark_purple", "gold",       "gray",
    "dark_gray",  "blue",        "green",      "aqua",
    "red",        "light_purple","yellow",     "white",
};

constexpr std::array<std::string_view, 17> kAllTeamColors = {
    "black",      "dark_blue",   "dark_green", "dark_aqua",
    "dark_red",   "dark_purple", "gold",       "gray",
    "dark_gray",  "blue",        "green",      "aqua",
    "red",        "light_purple","yellow",     "white",
    "reset",
};

constexpr std::array<std::string_view, 19> kDisplaySlots = {
    "list",
    "sidebar",
    "below_name",
    "sidebar.team.black",
    "sidebar.team.dark_blue",
    "sidebar.team.dark_green",
    "sidebar.team.dark_aqua",
    "sidebar.team.dark_red",
    "sidebar.team.dark_purple",
    "sidebar.team.gold",
    "sidebar.team.gray",
    "sidebar.team.dark_gray",
    "sidebar.team.blue",
    "sidebar.team.green",
    "sidebar.team.aqua",
    "sidebar.team.red",
    "sidebar.team.light_purple",
    "sidebar.team.yellow",
    "sidebar.team.white",
};

bool isColorName(std::string_view s) {
  for (std::string_view c : kChatColors) {
    if (s == c)
      return true;
  }
  return false;
}

std::string formatUuidWords(const std::array<std::int32_t, 4> &w) {
  const std::uint32_t w0 = static_cast<std::uint32_t>(w[0]);
  const std::uint32_t w1 = static_cast<std::uint32_t>(w[1]);
  const std::uint32_t w2 = static_cast<std::uint32_t>(w[2]);
  const std::uint32_t w3 = static_cast<std::uint32_t>(w[3]);
  char buf[40]{};
  std::snprintf(buf, sizeof(buf),
                "%08x-%04x-%04x-%04x-%04x%08x",
                w0, (w1 >> 16) & 0xFFFFu, w1 & 0xFFFFu,
                (w2 >> 16) & 0xFFFFu, w2 & 0xFFFFu, w3);
  return std::string(buf);
}

} // namespace

Objective *Scoreboard::addObjective(std::string name, std::string criteria,
                                    std::string displayName,
                                    ScoreRenderType renderType,
                                    bool displayAutoUpdate,
                                    ScoreNumberFormat numberFormat,
                                    std::string *errorKey) {
  if (name.empty() || objectives_.find(name) != objectives_.end()) {
    if (errorKey)
      *errorKey = "commands.scoreboard.objectives.add.duplicate";
    return nullptr;
  }
  Objective obj;
  obj.name = std::move(name);
  obj.criteria = std::move(criteria);
  obj.readOnly = isReadOnlyObjectiveCriteria(obj.criteria);
  obj.displayName = displayName.empty() ? obj.name : std::move(displayName);
  obj.renderType = renderType;
  obj.displayAutoUpdate = displayAutoUpdate;
  obj.numberFormat = std::move(numberFormat);
  std::string key = obj.name;
  auto [it, _] = objectives_.emplace(std::move(key), std::move(obj));
  return &it->second;
}

bool Scoreboard::removeObjective(std::string_view name) {
  auto it = objectives_.find(name);
  if (it == objectives_.end())
    return false;
  for (std::string &slotName : displayObjectives_) {
    if (slotName == name)
      slotName.clear();
  }
  for (auto &[holder, objMap] : playerScores_) {
    auto sIt = objMap.find(name);
    if (sIt != objMap.end())
      objMap.erase(sIt);
  }
  objectives_.erase(it);
  return true;
}

Objective *Scoreboard::getObjective(std::string_view name) {
  auto it = objectives_.find(name);
  return it != objectives_.end() ? &it->second : nullptr;
}

const Objective *Scoreboard::getObjective(std::string_view name) const {
  auto it = objectives_.find(name);
  return it != objectives_.end() ? &it->second : nullptr;
}

std::vector<const Objective *> Scoreboard::listObjectives() const {
  std::vector<const Objective *> out;
  out.reserve(objectives_.size());
  for (const auto &[_, obj] : objectives_)
    out.push_back(&obj);
  return out;
}

void Scoreboard::setDisplayObjective(DisplaySlot slot,
                                     std::string_view objectiveName) {
  const auto idx = static_cast<std::size_t>(slot);
  if (idx >= displayObjectives_.size())
    return;
  if (objectiveName.empty() || objectives_.find(objectiveName) == objectives_.end()) {
    displayObjectives_[idx].clear();
  } else {
    displayObjectives_[idx] = std::string(objectiveName);
  }
}

const Objective *Scoreboard::getDisplayObjective(DisplaySlot slot) const {
  const std::string_view name = getDisplayObjectiveName(slot);
  if (name.empty())
    return nullptr;
  return getObjective(name);
}

std::string_view
Scoreboard::getDisplayObjectiveName(DisplaySlot slot) const {
  const auto idx = static_cast<std::size_t>(slot);
  if (idx >= displayObjectives_.size())
    return {};
  return displayObjectives_[idx];
}

Score *Scoreboard::getOrCreatePlayerScore(std::string_view holder,
                                          std::string_view objectiveName) {
  auto objIt = objectives_.find(objectiveName);
  if (objIt == objectives_.end())
    return nullptr;
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end()) {
    hIt = playerScores_.emplace(std::string(holder),
                                std::map<std::string, Score, std::less<>>{})
              .first;
  }
  auto sIt = hIt->second.find(objectiveName);
  if (sIt == hIt->second.end()) {
    Score init;
    init.value = 0;
    init.locked = !objIt->second.readOnly;
    sIt = hIt->second.emplace(std::string(objectiveName), std::move(init)).first;
  }
  return &sIt->second;
}

Score *Scoreboard::getPlayerScoreInfo(std::string_view holder,
                                      std::string_view objectiveName) {
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return nullptr;
  auto sIt = hIt->second.find(objectiveName);
  return sIt != hIt->second.end() ? &sIt->second : nullptr;
}

const Score *Scoreboard::getPlayerScoreInfo(std::string_view holder,
                                            std::string_view objectiveName) const {
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return nullptr;
  auto sIt = hIt->second.find(objectiveName);
  return sIt != hIt->second.end() ? &sIt->second : nullptr;
}

bool Scoreboard::resetSinglePlayerScore(std::string_view holder,
                                        std::string_view objectiveName) {
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return false;
  auto sIt = hIt->second.find(objectiveName);
  if (sIt == hIt->second.end())
    return false;
  hIt->second.erase(sIt);
  if (hIt->second.empty())
    playerScores_.erase(hIt);
  return true;
}

int Scoreboard::resetAllPlayerScores(std::string_view holder) {
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return 0;
  const int removed = static_cast<int>(hIt->second.size());
  playerScores_.erase(hIt);
  return removed;
}

std::vector<std::string> Scoreboard::getTrackedPlayers() const {
  std::vector<std::string> out;
  out.reserve(playerScores_.size());
  for (const auto &[holder, scores] : playerScores_) {
    if (!scores.empty())
      out.push_back(holder);
  }
  return out;
}

std::vector<std::pair<std::string, const Score *>>
Scoreboard::listPlayerScores(std::string_view holder) const {
  std::vector<std::pair<std::string, const Score *>> out;
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return out;
  for (const auto &[obj, score] : hIt->second)
    out.emplace_back(obj, &score);
  return out;
}

std::vector<std::pair<std::string, const Score *>>
Scoreboard::listObjectiveScores(std::string_view objectiveName) const {
  std::vector<std::pair<std::string, const Score *>> out;
  for (const auto &[holder, scores] : playerScores_) {
    auto sIt = scores.find(objectiveName);
    if (sIt != scores.end())
      out.emplace_back(holder, &sIt->second);
  }
  return out;
}

PlayerTeam *Scoreboard::addPlayerTeam(std::string name, std::string *errorKey) {
  if (name.empty() || teams_.find(name) != teams_.end()) {
    if (errorKey)
      *errorKey = "commands.team.add.duplicate";
    return nullptr;
  }
  PlayerTeam team;
  team.name = std::move(name);
  team.displayName = team.name;
  std::string key = team.name;
  auto [it, _] = teams_.emplace(std::move(key), std::move(team));
  return &it->second;
}

bool Scoreboard::removePlayerTeam(std::string_view name) {
  auto it = teams_.find(name);
  if (it == teams_.end())
    return false;
  for (const std::string &member : it->second.players)
    playersTeam_.erase(member);
  teams_.erase(it);
  return true;
}

PlayerTeam *Scoreboard::getPlayerTeam(std::string_view name) {
  auto it = teams_.find(name);
  return it != teams_.end() ? &it->second : nullptr;
}

const PlayerTeam *Scoreboard::getPlayerTeam(std::string_view name) const {
  auto it = teams_.find(name);
  return it != teams_.end() ? &it->second : nullptr;
}

std::vector<const PlayerTeam *> Scoreboard::listPlayerTeams() const {
  std::vector<const PlayerTeam *> out;
  out.reserve(teams_.size());
  for (const auto &[_, team] : teams_)
    out.push_back(&team);
  return out;
}

PlayerTeam *Scoreboard::getPlayersTeam(std::string_view playerName) {
  auto it = playersTeam_.find(std::string(playerName));
  if (it == playersTeam_.end())
    return nullptr;
  return getPlayerTeam(it->second);
}

const PlayerTeam *Scoreboard::getPlayersTeam(std::string_view playerName) const {
  auto it = playersTeam_.find(std::string(playerName));
  if (it == playersTeam_.end())
    return nullptr;
  return getPlayerTeam(it->second);
}

bool Scoreboard::addPlayerToTeam(std::string playerName,
                                 std::string_view teamName) {
  PlayerTeam *target = getPlayerTeam(teamName);
  if (!target)
    return false;
  if (PlayerTeam *prev = getPlayersTeam(playerName)) {
    if (prev == target)
      return true;
    prev->players.erase(playerName);
  }
  playersTeam_[playerName] = target->name;
  target->players.insert(std::move(playerName));
  return true;
}

bool Scoreboard::removePlayerFromTeam(std::string_view playerName) {
  auto it = playersTeam_.find(std::string(playerName));
  if (it == playersTeam_.end())
    return false;
  if (PlayerTeam *team = getPlayerTeam(it->second))
    team->players.erase(std::string(playerName));
  playersTeam_.erase(it);
  return true;
}

bool Scoreboard::removePlayerFromTeam(std::string_view playerName,
                                      std::string_view teamName) {
  PlayerTeam *team = getPlayerTeam(teamName);
  if (!team)
    return false;
  auto it = playersTeam_.find(std::string(playerName));
  if (it == playersTeam_.end() || it->second != teamName)
    return false;
  team->players.erase(std::string(playerName));
  playersTeam_.erase(it);
  return true;
}

int Scoreboard::emptyTeam(std::string_view teamName) {
  PlayerTeam *team = getPlayerTeam(teamName);
  if (!team)
    return 0;
  const int count = static_cast<int>(team->players.size());
  for (const std::string &member : team->players)
    playersTeam_.erase(member);
  team->players.clear();
  return count;
}

std::optional<DisplaySlot> parseDisplaySlot(std::string_view name) {
  for (std::size_t i = 0; i < kDisplaySlots.size(); ++i) {
    if (kDisplaySlots[i] == name)
      return static_cast<DisplaySlot>(i);
  }
  if (name == "belowName")
    return DisplaySlot::BelowName;
  return std::nullopt;
}

std::string_view displaySlotName(DisplaySlot slot) {
  const auto idx = static_cast<std::size_t>(slot);
  return idx < kDisplaySlots.size() ? kDisplaySlots[idx] : std::string_view{};
}

const std::array<std::string_view, 19> &allDisplaySlotNames() {
  return kDisplaySlots;
}

std::optional<ScoreRenderType> parseScoreRenderType(std::string_view name) {
  if (name == "integer")
    return ScoreRenderType::Integer;
  if (name == "hearts")
    return ScoreRenderType::Hearts;
  return std::nullopt;
}

std::string_view scoreRenderTypeName(ScoreRenderType type) {
  return type == ScoreRenderType::Hearts ? "hearts" : "integer";
}

std::optional<TeamVisibility> parseTeamVisibility(std::string_view name) {
  if (name == "always")
    return TeamVisibility::Always;
  if (name == "never")
    return TeamVisibility::Never;
  if (name == "hideForOtherTeams")
    return TeamVisibility::HideForOtherTeams;
  if (name == "hideForOwnTeam")
    return TeamVisibility::HideForOwnTeam;
  return std::nullopt;
}

std::string_view teamVisibilityName(TeamVisibility visibility) {
  switch (visibility) {
  case TeamVisibility::Always:
    return "always";
  case TeamVisibility::Never:
    return "never";
  case TeamVisibility::HideForOtherTeams:
    return "hideForOtherTeams";
  case TeamVisibility::HideForOwnTeam:
    return "hideForOwnTeam";
  }
  return "always";
}

std::optional<TeamCollisionRule>
parseTeamCollisionRule(std::string_view name) {
  if (name == "always")
    return TeamCollisionRule::Always;
  if (name == "never")
    return TeamCollisionRule::Never;
  if (name == "pushOtherTeams")
    return TeamCollisionRule::PushOtherTeams;
  if (name == "pushOwnTeam")
    return TeamCollisionRule::PushOwnTeam;
  return std::nullopt;
}

std::string_view teamCollisionRuleName(TeamCollisionRule rule) {
  switch (rule) {
  case TeamCollisionRule::Always:
    return "always";
  case TeamCollisionRule::Never:
    return "never";
  case TeamCollisionRule::PushOtherTeams:
    return "pushOtherTeams";
  case TeamCollisionRule::PushOwnTeam:
    return "pushOwnTeam";
  }
  return "always";
}

bool isValidTeamColor(std::string_view color) {
  for (std::string_view c : kAllTeamColors) {
    if (c == color)
      return true;
  }
  return false;
}

const std::array<std::string_view, 17> &allTeamColorNames() {
  return kAllTeamColors;
}

bool isValidObjectiveCriteria(std::string_view criteria) {
  if (criteria.empty())
    return false;
  if (criteria == "dummy" || criteria == "trigger" ||
      criteria == "deathCount" || criteria == "playerKillCount" ||
      criteria == "totalKillCount" || criteria == "health" ||
      criteria == "food" || criteria == "air" || criteria == "armor" ||
      criteria == "xp" || criteria == "level") {
    return true;
  }
  constexpr std::string_view kTeamKill = "teamkill.";
  constexpr std::string_view kKilledByTeam = "killedByTeam.";
  if (criteria.starts_with(kTeamKill))
    return isColorName(criteria.substr(kTeamKill.size()));
  if (criteria.starts_with(kKilledByTeam))
    return isColorName(criteria.substr(kKilledByTeam.size()));
  // Vanilla Stat criteria formatted as "<stat_type>:<id>" or "minecraft.<stat>:<id>".
  const std::size_t colon = criteria.find(':');
  if (colon != std::string_view::npos && colon > 0 &&
      colon + 1 < criteria.size()) {
    const std::string_view prefix = criteria.substr(0, colon);
    for (std::string_view stat :
         {"mined", "crafted", "used", "broken", "picked_up", "dropped",
          "killed", "killed_by", "custom"}) {
      if (prefix == stat ||
          (prefix.starts_with("minecraft.") &&
           prefix.substr(10) == stat)) {
        return true;
      }
    }
  }
  return false;
}

bool isReadOnlyObjectiveCriteria(std::string_view criteria) {
  return criteria != "dummy" && criteria != "trigger";
}

ScoreRenderType defaultRenderTypeForCriteria(std::string_view criteria) {
  return criteria == "health" ? ScoreRenderType::Hearts
                              : ScoreRenderType::Integer;
}

const std::vector<std::string_view> &builtinObjectiveCriteriaNames() {
  static const std::vector<std::string_view> kBuiltin = {
      "dummy",          "trigger",        "deathCount",
      "playerKillCount","totalKillCount", "health",
      "food",           "air",            "armor",
      "xp",             "level",          "teamkill.black",
      "teamkill.dark_blue","teamkill.dark_green","teamkill.dark_aqua",
      "teamkill.dark_red","teamkill.dark_purple","teamkill.gold",
      "teamkill.gray",  "teamkill.dark_gray","teamkill.blue",
      "teamkill.green", "teamkill.aqua",  "teamkill.red",
      "teamkill.light_purple","teamkill.yellow","teamkill.white",
      "killedByTeam.black","killedByTeam.dark_blue","killedByTeam.dark_green",
      "killedByTeam.dark_aqua","killedByTeam.dark_red","killedByTeam.dark_purple",
      "killedByTeam.gold","killedByTeam.gray","killedByTeam.dark_gray",
      "killedByTeam.blue","killedByTeam.green","killedByTeam.aqua",
      "killedByTeam.red","killedByTeam.light_purple","killedByTeam.yellow",
      "killedByTeam.white",
  };
  return kBuiltin;
}

std::string entityScoreboardName(const Entity &entity) {
  if (entity.isPlayer_) {
    const auto &player = static_cast<const ServerPlayer &>(entity);
    if (!player.username.empty())
      return player.username;
  }
  return formatUuidWords(entity.uuid);
}

} // namespace tuff
