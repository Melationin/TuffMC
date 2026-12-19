#include "tuff/world/scores/scoreboard.hpp"

#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cstdio>

namespace tuff {

namespace {

nbt::RootTag emptyScoreboardDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(SavedData::kDefaultDataVersion));
  root.value.put("data", nbt::Tag::makeCompound());
  return root;
}

std::string readTextComponentString(const nbt::Tag *tag,
                                    std::string_view fallback = {}) {
  if (!tag)
    return std::string(fallback);
  if (auto s = DataFixer::textComponentTagToString(*tag))
    return *s;
  return std::string(fallback);
}

nbt::Tag encodeNumberFormat(const ScoreNumberFormat &fmt) {
  nbt::Tag tag = nbt::Tag::makeCompound();
  switch (fmt.kind) {
  case ScoreNumberFormat::Kind::Blank:
    tag.put("type", nbt::Tag::makeString("minecraft:blank"));
    break;
  case ScoreNumberFormat::Kind::Fixed:
    tag.put("type", nbt::Tag::makeString("minecraft:fixed"));
    tag.put("value", fmt.payload.isEnd() ? nbt::Tag::makeString("") : fmt.payload);
    break;
  case ScoreNumberFormat::Kind::Styled:
    tag.put("type", nbt::Tag::makeString("minecraft:styled"));
    if (fmt.payload.isCompound()) {
      for (const auto &[k, v] : fmt.payload.asCompound()) {
        if (k != "type")
          tag.put(k, v);
      }
    }
    break;
  case ScoreNumberFormat::Kind::None:
    break;
  }
  return tag;
}

ScoreNumberFormat decodeNumberFormat(const nbt::Tag *tag) {
  ScoreNumberFormat out;
  if (!tag || !tag->isCompound())
    return out;
  const nbt::Tag *typeTag = tag->get("type");
  if (!typeTag || !typeTag->isString())
    return out;
  const std::string_view type = typeTag->asStringView();
  if (type == "minecraft:blank" || type == "blank") {
    out.kind = ScoreNumberFormat::Kind::Blank;
  } else if (type == "minecraft:fixed" || type == "fixed") {
    out.kind = ScoreNumberFormat::Kind::Fixed;
    if (const nbt::Tag *v = tag->get("value"))
      out.payload = *v;
  } else if (type == "minecraft:styled" || type == "styled") {
    out.kind = ScoreNumberFormat::Kind::Styled;
    nbt::Tag style = nbt::Tag::makeCompound();
    bool hasFlatStyleFields = false;
    for (const auto &[k, v] : tag->asCompound()) {
      if (k == "type" || k == "style")
        continue;
      style.put(k, v);
      hasFlatStyleFields = true;
    }
    if (!hasFlatStyleFields) {
      if (const nbt::Tag *s = tag->get("style"); s && s->isCompound())
        style = *s;
    }
    out.payload = std::move(style);
  }
  return out;
}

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

Scoreboard::Scoreboard() : SavedData(emptyScoreboardDocument()) {
  clearDirty();
}

void Scoreboard::notifyObserver(std::string_view kind,
                                std::string_view name) const {
  if (!suppressObserver_ && observers_ && observers_->scoreboardObserver)
    observers_->scoreboardObserver(kind, name);
}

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
  setDirty();
  notifyObserver("objective_add", it->second.name);
  return &it->second;
}

bool Scoreboard::removeObjective(std::string_view name) {
  auto it = objectives_.find(name);
  if (it == objectives_.end())
    return false;
  std::string removedName = it->second.name;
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
  setDirty();
  notifyObserver("objective_remove", removedName);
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
  std::string next;
  if (!objectiveName.empty() && objectives_.find(objectiveName) != objectives_.end())
    next = std::string(objectiveName);
  if (displayObjectives_[idx] != next) {
    displayObjectives_[idx] = std::move(next);
    setDirty();
    notifyObserver("display_slot", displaySlotName(slot));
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
  setDirty();
  notifyObserver("score_set", hIt->first);
  return &sIt->second;
}

Score *Scoreboard::setScore(std::string_view holder,
                            std::string_view objectiveName, int value) {
  const bool prevSuppress = suppressObserver_;
  suppressObserver_ = true;
  Score *s = getOrCreatePlayerScore(holder, objectiveName);
  suppressObserver_ = prevSuppress;
  if (!s)
    return nullptr;
  s->value = value;
  notifyObserver("score_set", holder);
  return s;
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
  setDirty();
  notifyObserver("score_reset", holder);
  return true;
}

int Scoreboard::resetAllPlayerScores(std::string_view holder) {
  auto hIt = playerScores_.find(holder);
  if (hIt == playerScores_.end())
    return 0;
  const int removed = static_cast<int>(hIt->second.size());
  playerScores_.erase(hIt);
  if (removed > 0) {
    setDirty();
    notifyObserver("score_reset", holder);
  }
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
  setDirty();
  notifyObserver("team_add", it->second.name);
  return &it->second;
}

bool Scoreboard::removePlayerTeam(std::string_view name) {
  auto it = teams_.find(name);
  if (it == teams_.end())
    return false;
  std::string removedName = it->second.name;
  for (const std::string &member : it->second.players)
    playersTeam_.erase(member);
  teams_.erase(it);
  setDirty();
  notifyObserver("team_remove", removedName);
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
  setDirty();
  notifyObserver("team_join", target->name);
  return true;
}

bool Scoreboard::removePlayerFromTeam(std::string_view playerName) {
  auto it = playersTeam_.find(std::string(playerName));
  if (it == playersTeam_.end())
    return false;
  std::string teamName = it->second;
  if (PlayerTeam *team = getPlayerTeam(teamName))
    team->players.erase(std::string(playerName));
  playersTeam_.erase(it);
  setDirty();
  notifyObserver("team_leave", teamName);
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
  setDirty();
  notifyObserver("team_leave", team->name);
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
  if (count > 0) {
    setDirty();
    notifyObserver("team_empty", team->name);
  }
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
  // Matches Java 26.1 ObjectiveCriteria.java:25-35,76-95: only health, food,
  // air, armor, xp, and level are registered with readOnly = true. All other
  // criteria (dummy, trigger, deathCount, playerKillCount, totalKillCount,
  // teamkill.*, killedByTeam.*, and stat criteria) are writable.
  return criteria == "health" || criteria == "food" || criteria == "air" ||
         criteria == "armor" || criteria == "xp" || criteria == "level";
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

nbt::Tag Scoreboard::saveNbt() const {
  nbt::Tag data = nbt::Tag::makeCompound();

  // Objectives
  {
    std::vector<nbt::Tag> objList;
    objList.reserve(objectives_.size());
    for (const auto &[_, obj] : objectives_) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("Name", nbt::Tag::makeString(obj.name));
      entry.put("CriteriaName", nbt::Tag::makeString(obj.criteria));
      entry.put("DisplayName",
                nbt::Tag::makeString(std::string(obj.effectiveDisplayName())));
      entry.put("RenderType",
                nbt::Tag::makeString(
                    std::string(scoreRenderTypeName(obj.renderType))));
      entry.put("display_auto_update",
                nbt::Tag::makeByte(obj.displayAutoUpdate ? 1 : 0));
      if (obj.numberFormat.kind != ScoreNumberFormat::Kind::None)
        entry.put("format", encodeNumberFormat(obj.numberFormat));
      objList.push_back(std::move(entry));
    }
    data.put("Objectives",
             nbt::Tag::makeList(objList.empty() ? 0 : 10, std::move(objList)));
  }

  // PlayerScores
  {
    std::vector<nbt::Tag> scoreList;
    for (const auto &[holder, objScores] : playerScores_) {
      for (const auto &[objName, score] : objScores) {
        nbt::Tag entry = nbt::Tag::makeCompound();
        entry.put("Name", nbt::Tag::makeString(holder));
        entry.put("Objective", nbt::Tag::makeString(objName));
        entry.put("Score", nbt::Tag::makeInt(score.value));
        entry.put("Locked", nbt::Tag::makeByte(score.locked ? 1 : 0));
        if (score.display.has_value())
          entry.put("display", nbt::Tag::makeString(*score.display));
        if (score.numberFormat.kind != ScoreNumberFormat::Kind::None)
          entry.put("format", encodeNumberFormat(score.numberFormat));
        scoreList.push_back(std::move(entry));
      }
    }
    data.put("PlayerScores",
             nbt::Tag::makeList(scoreList.empty() ? 0 : 10, std::move(scoreList)));
  }

  // DisplaySlots
  {
    nbt::Tag slots = nbt::Tag::makeCompound();
    for (std::size_t i = 0; i < displayObjectives_.size(); ++i) {
      if (displayObjectives_[i].empty())
        continue;
      const std::string_view slotName =
          displaySlotName(static_cast<DisplaySlot>(i));
      if (!slotName.empty())
        slots.put(std::string(slotName),
                  nbt::Tag::makeString(displayObjectives_[i]));
    }
    data.put("DisplaySlots", std::move(slots));
  }

  // Teams
  {
    std::vector<nbt::Tag> teamList;
    teamList.reserve(teams_.size());
    for (const auto &[_, team] : teams_) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("Name", nbt::Tag::makeString(team.name));
      entry.put("DisplayName",
                nbt::Tag::makeString(std::string(team.effectiveDisplayName())));
      if (!team.color.empty() && team.color != "reset")
        entry.put("TeamColor", nbt::Tag::makeString(team.color));
      entry.put("AllowFriendlyFire",
                nbt::Tag::makeByte(team.allowFriendlyFire ? 1 : 0));
      entry.put("SeeFriendlyInvisibles",
                nbt::Tag::makeByte(team.canSeeFriendlyInvisibles ? 1 : 0));
      entry.put("MemberNamePrefix", nbt::Tag::makeString(team.prefix));
      entry.put("MemberNameSuffix", nbt::Tag::makeString(team.suffix));
      entry.put("NameTagVisibility",
                nbt::Tag::makeString(
                    std::string(teamVisibilityName(team.nameTagVisibility))));
      entry.put("DeathMessageVisibility",
                nbt::Tag::makeString(
                    std::string(teamVisibilityName(team.deathMessageVisibility))));
      entry.put("CollisionRule",
                nbt::Tag::makeString(
                    std::string(teamCollisionRuleName(team.collisionRule))));
      std::vector<nbt::Tag> players;
      players.reserve(team.players.size());
      for (const std::string &member : team.players)
        players.push_back(nbt::Tag::makeString(member));
      entry.put("Players",
                nbt::Tag::makeList(players.empty() ? 0 : 8, std::move(players)));
      teamList.push_back(std::move(entry));
    }
    data.put("Teams",
             nbt::Tag::makeList(teamList.empty() ? 0 : 10, std::move(teamList)));
  }

  return data;
}

void Scoreboard::loadNbt(const nbt::Tag &tag) {
  struct SuppressGuard {
    bool &flag;
    bool prev;
    explicit SuppressGuard(bool &f) : flag(f), prev(f) { flag = true; }
    ~SuppressGuard() { flag = prev; }
  } suppressGuard(suppressObserver_);

  objectives_.clear();
  playerScores_.clear();
  displayObjectives_.fill({});
  teams_.clear();
  playersTeam_.clear();

  if (!tag.isCompound()) {
    clearDirty();
    return;
  }

  // Objectives
  if (const nbt::Tag *objs = tag.get("Objectives"); objs && objs->isList()) {
    for (const nbt::Tag &entry : objs->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *nameTag = entry.get("Name");
      if (!nameTag || !nameTag->isString() || nameTag->asStringView().empty())
        continue;
      std::string name(nameTag->asStringView());
      std::string criteria = "dummy";
      if (const nbt::Tag *critTag = entry.get("CriteriaName");
          critTag && critTag->isString() && !critTag->asStringView().empty()) {
        criteria = std::string(critTag->asStringView());
      }
      std::string displayName =
          readTextComponentString(entry.get("DisplayName"), name);
      ScoreRenderType renderType = defaultRenderTypeForCriteria(criteria);
      if (const nbt::Tag *rtTag = entry.get("RenderType");
          rtTag && rtTag->isString()) {
        if (auto parsed = parseScoreRenderType(rtTag->asStringView()))
          renderType = *parsed;
      }
      bool autoUpdate = false;
      if (const nbt::Tag *auTag = entry.get("display_auto_update");
          auTag && auTag->isInteger()) {
        autoUpdate = (auTag->asNumber() != 0);
      }
      ScoreNumberFormat fmt = decodeNumberFormat(entry.get("format"));
      (void)addObjective(std::move(name), std::move(criteria),
                         std::move(displayName), renderType, autoUpdate,
                         std::move(fmt));
    }
  }

  // PlayerScores
  if (const nbt::Tag *scores = tag.get("PlayerScores");
      scores && scores->isList()) {
    for (const nbt::Tag &entry : scores->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *holderTag = entry.get("Name");
      const nbt::Tag *objTag = entry.get("Objective");
      if (!holderTag || !holderTag->isString() || !objTag ||
          !objTag->isString()) {
        continue;
      }
      Score *s = getOrCreatePlayerScore(holderTag->asStringView(),
                                        objTag->asStringView());
      if (!s)
        continue;
      if (const nbt::Tag *valTag = entry.get("Score");
          valTag && valTag->isInteger()) {
        s->value = static_cast<int>(valTag->asNumber());
      }
      if (const nbt::Tag *lockTag = entry.get("Locked");
          lockTag && lockTag->isInteger()) {
        s->locked = (lockTag->asNumber() != 0);
      } else {
        // Java 26.1 Score.Packed.MAP_CODEC defaults missing "Locked" to false.
        s->locked = false;
      }
      if (const nbt::Tag *dispTag = entry.get("display")) {
        s->display = readTextComponentString(dispTag);
      }
      if (const nbt::Tag *fmtTag = entry.get("format")) {
        s->numberFormat = decodeNumberFormat(fmtTag);
      }
    }
  }

  // DisplaySlots
  if (const nbt::Tag *slots = tag.get("DisplaySlots");
      slots && slots->isCompound()) {
    for (const auto &[slotKey, objVal] : slots->asCompound()) {
      if (!objVal.isString())
        continue;
      if (auto slot = parseDisplaySlot(slotKey))
        setDisplayObjective(*slot, objVal.asStringView());
    }
  }

  // Teams
  if (const nbt::Tag *teams = tag.get("Teams"); teams && teams->isList()) {
    for (const nbt::Tag &entry : teams->asList()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *nameTag = entry.get("Name");
      if (!nameTag || !nameTag->isString() || nameTag->asStringView().empty())
        continue;
      PlayerTeam *team = addPlayerTeam(std::string(nameTag->asStringView()));
      if (!team)
        continue;
      team->displayName =
          readTextComponentString(entry.get("DisplayName"), team->name);
      if (const nbt::Tag *colTag = entry.get("TeamColor");
          colTag && colTag->isString() &&
          isValidTeamColor(colTag->asStringView())) {
        team->color = std::string(colTag->asStringView());
      }
      if (const nbt::Tag *ffTag = entry.get("AllowFriendlyFire");
          ffTag && ffTag->isInteger()) {
        team->allowFriendlyFire = (ffTag->asNumber() != 0);
      }
      if (const nbt::Tag *invTag = entry.get("SeeFriendlyInvisibles");
          invTag && invTag->isInteger()) {
        team->canSeeFriendlyInvisibles = (invTag->asNumber() != 0);
      }
      team->prefix = readTextComponentString(entry.get("MemberNamePrefix"));
      team->suffix = readTextComponentString(entry.get("MemberNameSuffix"));
      if (const nbt::Tag *ntTag = entry.get("NameTagVisibility");
          ntTag && ntTag->isString()) {
        if (auto parsed = parseTeamVisibility(ntTag->asStringView()))
          team->nameTagVisibility = *parsed;
      }
      if (const nbt::Tag *dmTag = entry.get("DeathMessageVisibility");
          dmTag && dmTag->isString()) {
        if (auto parsed = parseTeamVisibility(dmTag->asStringView()))
          team->deathMessageVisibility = *parsed;
      }
      if (const nbt::Tag *crTag = entry.get("CollisionRule");
          crTag && crTag->isString()) {
        if (auto parsed = parseTeamCollisionRule(crTag->asStringView()))
          team->collisionRule = *parsed;
      }
      if (const nbt::Tag *players = entry.get("Players");
          players && players->isList()) {
        for (const nbt::Tag &member : players->asList()) {
          if (member.isString() && !member.asStringView().empty())
            (void)addPlayerToTeam(std::string(member.asStringView()), team->name);
        }
      }
    }
  }

  clearDirty();
}

void Scoreboard::loadFromDocument(const nbt::RootTag &root) {
  document_ = root;
  const nbt::Tag *data = root.value.get("data");
  if (data && data->isCompound())
    loadNbt(*data);
  else
    loadNbt(root.value);
}

void Scoreboard::saveToDocument(nbt::RootTag &document) const {
  if (!document.value.isCompound())
    document = emptyScoreboardDocument();
  document.value.put("DataVersion", nbt::Tag::makeInt(expectedDataVersion()));
  document.value.put("data", saveNbt());
}

bool Scoreboard::hasUnsavedDiffAgainstDocument() const {
  if (dirty())
    return true;
  const nbt::Tag current = saveNbt();
  const nbt::Tag *prev = document_.value.get("data");
  if (!prev || !prev->isCompound()) {
    return !objectives_.empty() || !playerScores_.empty() || !teams_.empty();
  }
  return !(current == *prev);
}

} // namespace tuff
