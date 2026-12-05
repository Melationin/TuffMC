#pragma once
/// @file eula.hpp
/// @brief `eula.txt` 检查、生成与 `--accept-eula` / `TUFF_EULA` / `--init-settings` 流程（对齐 §4.4 与 `Eula.java`）。

#include "tuff/network/server_properties.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::server {

struct EulaCheckOptions {
  std::filesystem::path serverDir = ".";
  std::optional<std::filesystem::path> configPath;
  bool initSettings = false;
  bool acceptEulaCli = false;
  /// 若设置则直接作为 `TUFF_EULA` 值；为 `std::nullopt` 时读取进程环境变量 `TUFF_EULA`。
  std::optional<bool> envTuffEula;
  tuff::net::PropertiesWriteMode propertiesWriteMode =
      tuff::net::PropertiesWriteMode::Preserve;
};

struct EulaOutcome {
  enum class Status {
    Accepted,
    InitializedExitZero,
    NotAgreedExitOne,
    Error,
  };

  Status status = Status::NotAgreedExitOne;
  int exitCode = 1;
  bool eulaAgreed = false;
  bool generatedEulaFile = false;
  bool generatedPropertiesFile = false;
  bool generatedTomlFile = false;
  std::filesystem::path eulaPath;
  std::filesystem::path propertiesPath;
  std::filesystem::path tomlPath;
  std::vector<std::string> promptLines;
  std::string error;
};

/// 检查 `<serverDir>/eula.txt` 是否已同意（`eula=true`，大小写不敏感）。
bool readEulaAgreed(const std::filesystem::path &eulaPath);

/// 写出 `eula.txt`（`agreed=false` 时对齐 `Eula.java` 默认模板；`agreed=true` 时附带接受方式与时间戳注释）。
bool writeEulaFile(const std::filesystem::path &eulaPath, bool agreed,
                   std::string_view acceptanceMethod = {},
                   std::string *outError = nullptr);

/// 返回 §4.4 规定的中英双语 2 行 EULA 指引。
std::vector<std::string> eulaPromptLines();

/// 返回拼接后的 2 行 EULA 指引文本（含换行）。
std::string eulaPromptText();

/// 执行完整 EULA 与初始配置文件流程（对齐 §4.4 表格的四种情形）。
EulaOutcome runEulaAndInitFlow(const EulaCheckOptions &options);

} // namespace tuff::server
