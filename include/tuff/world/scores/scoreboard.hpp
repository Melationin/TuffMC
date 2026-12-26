#pragma once
/// @file scoreboard.hpp
/// @brief 定义原版 26.1 计分板（`Scoreboard`）、计分项（`Objective`）与队伍（`PlayerTeam`）核心数据模型。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/saved_data.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tuff {

class Entity;
struct WorldObservers;

enum class DisplaySlot : std::uint8_t {
  List = 0,
  Sidebar = 1,
  BelowName = 2,
  TeamBlack = 3,
  TeamDarkBlue = 4,
  TeamDarkGreen = 5,
  TeamDarkAqua = 6,
  TeamDarkRed = 7,
  TeamDarkPurple = 8,
  TeamGold = 9,
  TeamGray = 10,
  TeamDarkGray = 11,
  TeamBlue = 12,
  TeamGreen = 13,
  TeamAqua = 14,
  TeamRed = 15,
  TeamLightPurple = 16,
  TeamYellow = 17,
  TeamWhite = 18,
  Count = 19,
};

enum class ScoreRenderType : std::uint8_t {
  Integer = 0,
  Hearts = 1,
};

enum class TeamVisibility : std::uint8_t {
  Always = 0,
  Never = 1,
  HideForOtherTeams = 2,
  HideForOwnTeam = 3,
};

enum class TeamCollisionRule : std::uint8_t {
  Always = 0,
  Never = 1,
  PushOtherTeams = 2,
  PushOwnTeam = 3,
};

struct ScoreNumberFormat {
  enum class Kind : std::uint8_t {
    None = 0,
    Blank = 1,
    Fixed = 2,
    Styled = 3,
  };
  Kind kind = Kind::None;
  nbt::Tag payload;
};

struct Score {
  int value = 0;
  bool locked = true;
  std::optional<std::string> display;
  ScoreNumberFormat numberFormat;
};

struct Objective {
  std::string name;
  std::string criteria;
  bool readOnly = false;
  std::string displayName;
  ScoreRenderType renderType = ScoreRenderType::Integer;
  bool displayAutoUpdate = false;
  ScoreNumberFormat numberFormat;

  std::string_view effectiveDisplayName() const noexcept {
    return displayName.empty() ? std::string_view(name)
                               : std::string_view(displayName);
  }
};

struct PlayerTeam {
  std::string name;
  std::string displayName;
  std::string prefix;
  std::string suffix;
  bool allowFriendlyFire = true;
  bool canSeeFriendlyInvisibles = true;
  TeamVisibility nameTagVisibility = TeamVisibility::Always;
  TeamVisibility deathMessageVisibility = TeamVisibility::Always;
  TeamCollisionRule collisionRule = TeamCollisionRule::Always;
  std::string color = "reset";
  std::set<std::string> players;

  std::string_view effectiveDisplayName() const noexcept {
    return displayName.empty() ? std::string_view(name)
                               : std::string_view(displayName);
  }
  std::string formattedName(std::string_view memberName) const {
    return prefix + std::string(memberName) + suffix;
  }
};

class Scoreboard : public SavedData {
public:
  Scoreboard();

  static std::filesystem::path
  savedDataPath(const std::filesystem::path &worldDir) {
    return worldDir / "data" / "minecraft" / "scoreboard.dat";
  }

  nbt::Tag saveNbt() const;
  void loadNbt(const nbt::Tag &tag);
  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;
  bool hasUnsavedDiffAgainstDocument() const;

  Objective *addObjective(std::string name, std::string criteria,
                          std::string displayName,
                          ScoreRenderType renderType = ScoreRenderType::Integer,
                          bool displayAutoUpdate = false,
                          ScoreNumberFormat numberFormat = {},
                          std::string *errorKey = nullptr);
  bool removeObjective(std::string_view name);
  Objective *getObjective(std::string_view name);
  const Objective *getObjective(std::string_view name) const;
  std::vector<const Objective *> listObjectives() const;

  void setDisplayObjective(DisplaySlot slot, std::string_view objectiveName);
  void setDisplaySlot(DisplaySlot slot, std::string_view objectiveName) {
    setDisplayObjective(slot, objectiveName);
  }
  const Objective *getDisplayObjective(DisplaySlot slot) const;
  std::string_view getDisplayObjectiveName(DisplaySlot slot) const;

  Score *getOrCreatePlayerScore(std::string_view holder,
                                std::string_view objectiveName);
  Score *setScore(std::string_view holder, std::string_view objectiveName,
                  int value);
  Score *getPlayerScoreInfo(std::string_view holder,
                            std::string_view objectiveName);
  const Score *getPlayerScoreInfo(std::string_view holder,
                                  std::string_view objectiveName) const;
  bool resetSinglePlayerScore(std::string_view holder,
                              std::string_view objectiveName);
  bool resetScore(std::string_view holder, std::string_view objectiveName) {
    return resetSinglePlayerScore(holder, objectiveName);
  }
  int resetAllPlayerScores(std::string_view holder);
  std::vector<std::string> getTrackedPlayers() const;
  std::vector<std::pair<std::string, const Score *>>
  listPlayerScores(std::string_view holder) const;
  std::vector<std::pair<std::string, const Score *>>
  listObjectiveScores(std::string_view objectiveName) const;

  PlayerTeam *addPlayerTeam(std::string name, std::string *errorKey = nullptr);
  bool removePlayerTeam(std::string_view name);
  PlayerTeam *getPlayerTeam(std::string_view name);
  const PlayerTeam *getPlayerTeam(std::string_view name) const;
  std::vector<const PlayerTeam *> listPlayerTeams() const;
  bool hasTeamMembers() const noexcept { return !playersTeam_.empty(); }
  PlayerTeam *getPlayersTeam(std::string_view playerName);
  const PlayerTeam *getPlayersTeam(std::string_view playerName) const;
  bool addPlayerToTeam(std::string playerName, std::string_view teamName);
  bool removePlayerFromTeam(std::string_view playerName);
  bool removePlayerFromTeam(std::string_view playerName,
                            std::string_view teamName);
  int emptyTeam(std::string_view teamName);

  void setObservers(const WorldObservers *observers) noexcept {
    observers_ = observers;
  }

private:
  void notifyObserver(std::string_view kind, std::string_view name) const;

  std::map<std::string, Objective, std::less<>> objectives_;
  std::map<std::string, std::map<std::string, Score, std::less<>>, std::less<>>
      playerScores_;
  std::array<std::string, static_cast<std::size_t>(DisplaySlot::Count)>
      displayObjectives_{};
  std::map<std::string, PlayerTeam, std::less<>> teams_;
  std::unordered_map<std::string, std::string> playersTeam_;
  const WorldObservers *observers_ = nullptr;
  bool suppressObserver_ = false;
};

std::optional<DisplaySlot> parseDisplaySlot(std::string_view name);
std::string_view displaySlotName(DisplaySlot slot);
const std::array<std::string_view, 19> &allDisplaySlotNames();

std::optional<ScoreRenderType> parseScoreRenderType(std::string_view name);
std::string_view scoreRenderTypeName(ScoreRenderType type);

std::optional<TeamVisibility> parseTeamVisibility(std::string_view name);
std::string_view teamVisibilityName(TeamVisibility visibility);

std::optional<TeamCollisionRule> parseTeamCollisionRule(std::string_view name);
std::string_view teamCollisionRuleName(TeamCollisionRule rule);

bool isValidTeamColor(std::string_view color);
const std::array<std::string_view, 17> &allTeamColorNames();

bool isValidObjectiveCriteria(std::string_view criteria);
bool isReadOnlyObjectiveCriteria(std::string_view criteria);
ScoreRenderType defaultRenderTypeForCriteria(std::string_view criteria);
const std::vector<std::string_view> &builtinObjectiveCriteriaNames();

/// 返回实体在计分板中对应的持有者名称（玩家用用户名，其余实体用标准小写连字符 UUID）。
std::string entityScoreboardName(const Entity &entity);

} // namespace tuff
