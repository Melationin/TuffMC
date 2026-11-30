#pragma once
/// @file string_reader.hpp
/// @brief 对齐 Mojang Brigadier `StringReader` 的命令行游标读取器与语法错误描述。

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::command {

/// 命令行解析失败时记录的可翻译语法错误及游标位置。
struct CommandSyntaxError {
  std::string key;
  std::vector<std::string> args;
  std::size_t cursor = 0;
  std::string message;
};

/// 对齐 Brigadier `StringReader` 的零拷贝游标扫描器（持有一份稳定的输入字符串副本）。
class StringReader {
public:
  explicit StringReader(std::string_view input) : string_(input) {}

  const std::string &string() const noexcept { return string_; }
  const std::string &getString() const noexcept { return string_; }

  std::size_t cursor() const noexcept { return cursor_; }
  std::size_t getCursor() const noexcept { return cursor_; }
  void setCursor(std::size_t cursor) noexcept;

  std::size_t totalLength() const noexcept { return string_.size(); }
  std::size_t remainingLength() const noexcept {
    return string_.size() - cursor_;
  }
  bool canRead(std::size_t length = 1) const noexcept;
  char peek(std::size_t offset = 0) const noexcept;
  char read() noexcept;
  void skip() noexcept;
  void skipWhitespace() noexcept;

  std::string_view getRemaining() const noexcept;
  std::string_view getRead() const noexcept;

  static bool isAllowedNumber(char c) noexcept;
  static bool isQuotedStringStart(char c) noexcept;
  static bool isAllowedInUnquotedString(char c) noexcept;
  static bool isAllowedInIdentifier(char c) noexcept;

  std::optional<int> readInt(CommandSyntaxError *err = nullptr);
  std::optional<std::int64_t> readLong(CommandSyntaxError *err = nullptr);
  std::optional<float> readFloat(CommandSyntaxError *err = nullptr);
  std::optional<double> readDouble(CommandSyntaxError *err = nullptr);
  std::optional<bool> readBoolean(CommandSyntaxError *err = nullptr);
  std::string readUnquotedString();
  std::optional<std::string> readQuotedString(CommandSyntaxError *err = nullptr);
  std::optional<std::string> readString(CommandSyntaxError *err = nullptr);
  std::optional<std::string> readStringUntil(char terminator,
                                             CommandSyntaxError *err = nullptr);
  /// 读取原版 `Identifier` 字符序列，并将简写 `"foo"` 规范化为 `"minecraft:foo"`。
  std::optional<std::string> readIdentifier(CommandSyntaxError *err = nullptr,
                                            bool requireNonEmpty = true);
  bool expect(char c, CommandSyntaxError *err = nullptr);

  const std::optional<CommandSyntaxError> &lastError() const noexcept {
    return lastError_;
  }
  void clearError() noexcept { lastError_.reset(); }
  void setError(std::string key, std::vector<std::string> args = {},
                std::string message = {});
  void setError(CommandSyntaxError *err, std::string key,
                std::vector<std::string> args = {}, std::string message = {});

private:
  std::string string_;
  std::size_t cursor_ = 0;
  std::optional<CommandSyntaxError> lastError_;
};

/// 将资源标识符规范化为 `"<namespace>:<path>"`（无冒号时补全 `"minecraft:"`）；格式非法返回 `std::nullopt`。
std::optional<std::string> normalizeCommandIdentifier(std::string_view token);

} // namespace tuff::command
