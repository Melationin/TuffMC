#include "../host/commands.hpp"

#include "tuff/commands/command.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace tuff::command;
using tuff::plugin::CommandRoots;

void check(bool ok, std::string_view message) {
  if (!ok)
    throw std::runtime_error(std::string(message));
}

template <class Error> void rejects(auto fn) {
  try {
    fn();
  } catch (const Error &) {
    return;
  }
  throw std::runtime_error("expected registration to fail");
}

TpString borrow(std::string_view s) {
  return {s.data(), static_cast<std::uint32_t>(s.size())};
}

Node *findRoot(Dispatcher &d, std::string_view name) {
  for (auto &child : d.root().children)
    if (child->name == name)
      return child.get();
  return nullptr;
}

void testCommands() {
  Dispatcher d;
  Context ctx;
  Source op, guest;
  op.permissionLevel = 4;
  auto original = literal("native").build();
  auto leaf = literal("child").build();
  leaf->executesTyped = [](const Context &, Source &, const CommandContext &) { return 17; };
  original->addChild(std::move(leaf));
  Node &native = d.registerCommand(std::move(original));
  Node &redirect = d.registerCommand(literal("via").redirect(native));
  d.registerCommand(literal("lower").redirect(d.root(),
      [](const Context &, const Source &s, const CommandContext &) {
        return std::vector<Source>{s.withPermission(0)};
      }));
  const auto initial = d.root().children.size();
  auto intact = [&] {
    check(findRoot(d, "native") == &native && redirect.redirectTarget == &native &&
          native.children.size() == 1 && !native.requirement && !native.executable() &&
          d.run("via child", guest, ctx) == 17, "foreign tree modified");
  };
  int calls = 0;
  bool enabled = true;
  auto allowed = [&](const Source &s) { return enabled && s.permissionLevel == 4; };
  auto run = [&](Source &s, std::string_view args) {
    ++calls;
    s.success("reply", {std::string(args)});
    return 9;
  };
  auto add = [&](CommandRoots &roots, std::string name, std::string alias,
                 unsigned kind = TP_ARG_NONE, std::string permission = "demo.test.use") {
    TpCommand spec{borrow(name), borrow(alias), borrow(permission), kind,
                   TP_DEFAULT_OP, nullptr, nullptr};
    roots.add("demo.test", spec, allowed, run);
    name.assign(name.size(), 'x');
    alias.assign(alias.size(), 'x');
  };

  CommandRoots roots(d);
  for (auto alias : {"plugin", "native", "early"}) {
    CommandRoots failed(d);
    add(failed, "first", "early");
    add(failed, "second", alias);
    rejects<std::runtime_error>([&] { failed.publish(); });
    check(d.root().children.size() == initial, "partial publication");
    intact();
  }
  for (auto bad : {"", "a:b", "a b", "a/b", "..", "A", "a*"})
    rejects<std::invalid_argument>([&] { add(roots, bad, "ok"); });
  for (auto bad : {"", "demo.test", "demo.test.", "demo.test2.use", "demo.test.*"})
    rejects<std::invalid_argument>([&] { add(roots, "ok", "", TP_ARG_NONE, bad); });
  rejects<std::invalid_argument>([&] { add(roots, "ok", "demo.other:name"); });
  rejects<std::invalid_argument>([&] { add(roots, "ok", "", 99); });
  rejects<std::invalid_argument>([&] { add(roots, "ok", std::string("x\0y", 3)); });

  rejects<std::invalid_argument>([&] {
    add(roots, "ok", "", TP_ARG_NONE, "demo.test." + std::string(119, 'a'));
  });

  add(roots, "ping", "");
  add(roots, "hello", "hello", TP_ARG_GREEDY);
  add(roots, "number", "num", TP_ARG_INTEGER);
  add(roots, "word", "word", TP_ARG_WORD);
  check(d.root().children.size() == initial, "add published early");
  roots.publish();
  intact();
  check(d.root().children.size() == initial + 7, "unexpected roots");
  check(!findRoot(d, "ping"), "implicit short alias");
  auto *hello = findRoot(d, "demo.test:hello");
  check(hello && hello->executable() && hello->requirement(op) &&
        !hello->requirement(guest) && hello->children.size() == 1 &&
        hello->children.front()->argumentKind == Node::ArgumentKind::StringGreedy &&
        hello->children.front()->executable(), "greedy tree");
  auto visible = [&](const Source &s, std::string prefix, std::string name) {
    auto result = d.suggestions(prefix, s);
    return std::find(result.texts.begin(), result.texts.end(), name) != result.texts.end();
  };
  check(visible(op, "demo.test:h", "demo.test:hello") && visible(op, "he", "hello") &&
        !visible(guest, "demo.test:h", "demo.test:hello") && !visible(guest, "", "hello"),
        "completion permission");
  auto expect = [&](std::string_view input, std::string args) {
    op.messages.clear();
    check(d.run(input, op, ctx) == 9 && op.messages.size() == 1 &&
          op.messages[0].key == "reply" && op.messages[0].args == std::vector{args} &&
          !op.messages[0].broadcast, input);
  };
  expect("demo.test:ping", "");
  expect("hello", "");
  expect("hello  ", "");
  expect("demo.test:hello two  words ", "two  words ");
  expect("num -2147483648", "-2147483648");
  expect("demo.test:number 2147483647", "2147483647");
  expect("num 0041", "0041");
  expect("word abc_12", "abc_12");
  const auto before = calls;
  for (auto bad : {"num", "num 2147483648", "num abc", "num 1x", "num 1 2",
                   "word", "word two words", "demo.test:ping extra"})
    check(d.run(bad, op, ctx) == -1, bad);
  check(d.run("hello", guest, ctx) == -1 && d.run("lower hello x", op, ctx) == 0,
        "source recheck");
  enabled = false;
  check(!visible(op, "he", "hello") && !hello->requirement(op) &&
        d.run("hello x", op, ctx) == -1 && calls == before, "revoked permission");
  enabled = true;

  CommandRoots next(d);
  add(next, "hello", "hey");
  rejects<std::runtime_error>([&] { next.publish(); });
  check(!findRoot(d, "hey") && findRoot(d, "demo.test:hello") == hello, "generation collision");
  Node &late = d.registerCommand(literal("late").redirect(hello));
  roots.clear();
  roots.clear();
  intact();
  check(!late.redirectTarget && !visible(op, "he", "hello") &&
        d.run("hello", op, ctx) == -1 && d.run("demo.test:hello", op, ctx) == -1,
        "stale command");
  next.publish();
  roots.clear();
  expect("hey", "");
  intact();

  // A different owner can replace a root between generations. A matching
  // spelling must never authorize deletion, even when storage gets reused.
  {
    CommandRoots temporary(d);
    add(temporary, "temp", "short");
    temporary.publish();
    std::erase_if(d.root().children, [](const auto &node) { return node->name == "short"; });
    Node &replacement = d.registerCommand(literal("short").redirect(native));
    d.registerCommand(literal("to_short").redirect(replacement));
  }
  check(!findRoot(d, "demo.test:temp") && findRoot(d, "short") &&
        d.run("to_short child", guest, ctx) == 17, "removed replacement node or redirect");
  intact();
}
} // namespace

int main() {
  testCommands();
  std::cout << "plugin command tests passed\n";
}
