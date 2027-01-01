#pragma once
#include <functional>
#include <string_view>
#include <string>

namespace tuff::command {
class Dispatcher;
struct Source;
}
namespace tuff::plugin {
// A copied Source (execute as, command block, function) is not a direct
// invocation. The original source is valid only within the scope of run().
struct DirectCall {
  explicit DirectCall(const command::Source &, bool console = false);
  ~DirectCall();
  DirectCall(const DirectCall &) = delete;
  DirectCall &operator=(const DirectCall &) = delete;
  const command::Source &source;
  bool console;
  DirectCall *previous;
  enum class Parameter { Unknown, None, Word, Integer, Text };
  Parameter expected = Parameter::Unknown;
  static void expect(const command::Source &, Parameter);
  std::string diagnostic(std::string_view line) const;
};
bool direct(const command::Source &, bool console) noexcept;

using Manage = std::function<void(std::string_view)>;
void observeRegistration(command::Dispatcher &);
void registerHostCommands(command::Dispatcher &, Manage &);
} // namespace tuff::plugin
