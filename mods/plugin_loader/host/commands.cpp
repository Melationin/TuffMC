#include "commands.hpp"

#include "../runtime/catalog.hpp"
#include "tuff/commands/command.hpp"

#include <cstdint>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tuff::plugin {
namespace {
using command::Node;
using command::Source;

std::string copyField(TpString value) {
  if (!value.size)
    return {};
  if (!value.data || value.size > 128)
    throw std::invalid_argument("invalid command string");
  return {value.data, value.size};
}

bool safeName(std::string_view name) {
  bool first = true;
  for (char c : name) {
    const bool letter = c >= 'a' && c <= 'z';
    const bool digit = c >= '0' && c <= '9';
    if (!letter && (first || (!digit && c != '_' && c != '-' && c != '.')))
      return false;
    first = c == '.';
  }
  return !first;
}

// The host adapters own the permission policy and invocation/reply scope.
// Never retain the borrowed ABI descriptor or install a DLL function on Node.
struct Binding {
  std::string name, alias, permission;
  std::uint32_t kind, permissionDefault;
  std::function<bool(const Source &)> allowed;
  std::function<int(Source &, std::string_view)> run;
};

Node::ArgumentKind argumentKind(std::uint32_t kind) {
  switch (kind) {
  case TP_ARG_INTEGER: return Node::ArgumentKind::Integer;
  case TP_ARG_WORD: return Node::ArgumentKind::StringWord;
  case TP_ARG_GREEDY: return Node::ArgumentKind::StringGreedy;
  default: throw std::invalid_argument("invalid command argument kind");
  }
}

} // namespace

struct CommandRoots::Impl {
  explicit Impl(command::Dispatcher &d) : dispatcher(d) {}

  command::Dispatcher &dispatcher;
  std::vector<std::shared_ptr<const Binding>> pending;
  std::string owner;
  bool published = false;

  struct Gate {
    const Impl *generation;
    const Node *node;
    std::shared_ptr<const Binding> binding;
    bool operator()(const Source &source) const { return binding->allowed(source); }
  };

  bool owns(const Node &node) const noexcept {
    const auto *gate = node.requirement.target<Gate>();
    return gate && gate->generation == this && gate->node == &node;
  }

  // Walk ownership edges only. Redirects can form cycles (e.g. execute run).
  // Check identity while all targets are still alive, before erasing any root.
  void detachRedirects(Node &node) const noexcept {
    if (node.redirectTarget && owns(*node.redirectTarget))
      node.redirectTarget = nullptr;
    for (auto &child : node.children)
      detachRedirects(*child);
  }

  std::unique_ptr<Node> build(const std::string &name,
                              const std::shared_ptr<const Binding> &binding) const {
    auto root = command::literal(name).build();
    root->requirement = Gate{this, root.get(), binding};
    auto execute = [binding](const command::Context &, Source &source,
                             const command::CommandContext &args) {
      // Redirect modifiers run after parsing and may change the actual sender.
      if (!binding->allowed(source)) {
        source.failure("commands.generic.permission");
        return 0;
      }
      return binding->run(source, args.rawInput("args"));
    };
    if (binding->kind == TP_ARG_NONE || binding->kind == TP_ARG_GREEDY)
      root->executesTyped = execute;
    if (binding->kind != TP_ARG_NONE) {
      auto arg = command::argument("args", argumentKind(binding->kind)).build();
      arg->requirement = Gate{this, arg.get(), binding};
      arg->executesTyped = std::move(execute);
      root->addChild(std::move(arg));
    }
    return root;
  }
};

CommandRoots::CommandRoots(command::Dispatcher &dispatcher)
    : impl_(std::make_unique<Impl>(dispatcher)) {}

CommandRoots::~CommandRoots() { clear(); }

void CommandRoots::add(const std::string &id, const TpCommand &spec,
                       std::function<bool(const Source &)> allowed,
                       std::function<int(Source &, std::string_view)> run) {
  if (impl_->published)
    throw std::logic_error("command generation already published");
  auto name = copyField(spec.name);
  auto alias = copyField(spec.alias);
  auto permission = copyField(spec.permission);
  if (!validId(id) || (!impl_->owner.empty() && impl_->owner != id) ||
      !safeName(name) || (!alias.empty() && !safeName(alias)) ||
      !permission.starts_with(id + ".") ||
      !safeName(std::string_view(permission).substr(id.size() + 1)) ||
      spec.arg_kind > TP_ARG_GREEDY || spec.permission_default > TP_DEFAULT_ALL ||
      !allowed || !run)
    throw std::invalid_argument("invalid command declaration for " + id);

  auto binding = std::make_shared<Binding>(Binding{
      id + ":" + name, std::move(alias), std::move(permission), spec.arg_kind,
      spec.permission_default, std::move(allowed), std::move(run)});
  impl_->owner = id;
  impl_->pending.push_back(std::move(binding));
}

void CommandRoots::publish(CommandRoots *previous) {
  if (impl_->published)
    throw std::logic_error("command generation already published");
  auto &children = impl_->dispatcher.root().children;
  std::map<std::string_view, std::string_view> names{{"plugin", "host"}};
  for (const auto &child : children) {
    if (previous && previous->impl_->owns(*child))
      continue;
    const auto *gate = child->requirement.target<Impl::Gate>();
    names.emplace(child->name, gate && gate->node == child.get()
                                   ? std::string_view(gate->generation->owner)
                                   : std::string_view("dispatcher"));
  }
  for (const auto &binding : impl_->pending) {
    for (const auto *name : {&binding->name, &binding->alias}) {
      if (name->empty())
        continue;
      auto [it, inserted] = names.emplace(*name, impl_->owner);
      if (!inserted)
        throw std::runtime_error("command root " + *name + " already reserved by " +
                                 std::string(it->second));
    }
  }

  std::vector<std::unique_ptr<Node>> roots;
  for (const auto &binding : impl_->pending) {
    roots.push_back(impl_->build(binding->name, binding));
    if (!binding->alias.empty())
      roots.push_back(impl_->build(binding->alias, binding));
  }
  // Last potentially throwing operation. Do not call Node::addChild on the
  // live root: it merges equal literals and would mutate foreign nodes.
  children.reserve(children.size() + roots.size());
  for (auto &root : roots)
    children.push_back(std::move(root));
  impl_->published = true;
  impl_->pending.clear();
}

void CommandRoots::clear() noexcept {
  if (impl_->published) {
    auto &root = impl_->dispatcher.root();
    impl_->detachRedirects(root);
    std::erase_if(root.children, [this](const auto &child) {
      return impl_->owns(*child);
    });
  }
  impl_->pending.clear();
  impl_->owner.clear();
  impl_->published = false;
}

} // namespace tuff::plugin
