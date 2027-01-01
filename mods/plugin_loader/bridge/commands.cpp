#include "commands.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include <stdexcept>
#include "tuff/commands/string_reader.hpp"

namespace tuff::plugin {
namespace {
struct Registration {
  command::Dispatcher *dispatcher;
  Manage &manage;
  unsigned hits = 0;
};
thread_local Registration *active = nullptr;
thread_local DirectCall *current = nullptr;
} // namespace

DirectCall::DirectCall(const command::Source &s, bool local)
    : source(s), console(local), previous(current) { current = this; }
DirectCall::~DirectCall() { current = previous; }
bool direct(const command::Source &s, bool console) noexcept {
  return current && current->console == console && &current->source == &s;
}

void DirectCall::expect(const command::Source &src, Parameter kind) {
  if (current && &current->source == &src)
    current->expected = kind;
}

// The shared dispatcher intentionally maps most parse failures to -1.
// Recover a cursor only for a plugin literal whose permission gate passed.
std::string DirectCall::diagnostic(std::string_view line) const {
  if (expected == Parameter::Unknown)
    return {};
  command::StringReader reader(line);
  reader.skipWhitespace();
  while (reader.canRead() && reader.peek() != ' ')
    reader.skip();
  reader.skipWhitespace();
  const auto start = reader.cursor();
  if (expected == Parameter::Integer && reader.readInt())
    reader.skipWhitespace();
  if (expected == Parameter::Word && !reader.readUnquotedString().empty())
    reader.skipWhitespace();
  return "Invalid plugin argument at byte " + std::to_string(
      reader.canRead() ? reader.cursor() : start);
}

void observeRegistration(command::Dispatcher &dispatcher) {
  if (!active || active->dispatcher != &dispatcher)
    return;
  ++active->hits;
  using namespace command;
  for (const auto &node : dispatcher.root().children)
    if (node->name == "plugin")
      throw std::runtime_error("plugin_loader: occupied root plugin");
  dispatcher.registerCommand(
      literal("plugin").require([](const Source &s) { return direct(s, true); })
          .then(argument("action", command::Node::ArgumentKind::StringGreedy)
                    .executes([&fn = active->manage](const Context &, Source &s,
                                                    const CommandContext &args) {
                      if (!direct(s, true) || !fn)
                        return 0;
                      fn(args.getString("action"));
                      return 1;
                    })));
}

void registerHostCommands(command::Dispatcher &dispatcher, Manage &manage) {
  Registration binding{&dispatcher, manage};
  struct Restore {
    Registration *previous = active;
    ~Restore() { active = previous; }
  } restore;
  active = &binding;
  command::registerVanillaCommands(dispatcher);
  if (binding.hits != 1)
    throw std::runtime_error("plugin_loader: expected one dispatcher injection");
}
} // namespace tuff::plugin
