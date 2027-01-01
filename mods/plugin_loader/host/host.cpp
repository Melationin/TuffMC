#include "host.hpp"
#include "hub.hpp"
#include "instance.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace tuff::plugin {
namespace {
using Versions = std::map<std::string, std::string>;
struct Module {
  Package package;
  Library library;
  std::unique_ptr<Instance> instance;
  std::unique_ptr<Instance> retiring;
  explicit Module(Package p) : package(std::move(p)), library(package) {
    std::vector<unsigned char>{}.swap(package.image);
  }
};
struct Request {
  uint64_t serial;
  std::string verb, id;
  std::vector<std::string> extra;
};

std::vector<std::string> startupList(const std::filesystem::path &file) {
  std::vector<std::string> ids;
  if (!std::filesystem::exists(file))
    return ids;
  if (!std::filesystem::is_regular_file(file) || std::filesystem::file_size(file) > 65536)
    throw std::runtime_error("invalid plugins.enabled file");
  std::ifstream input(file);
  std::string line;
  while (std::getline(input, line)) {
    std::istringstream words(line);
    std::string id, tail;
    if (!(words >> id) || id.starts_with('#'))
      continue;
    if (!validId(id) || (words >> tail) || ids.size() >= 256 ||
        std::find(ids.begin(), ids.end(), id) != ids.end())
      throw std::runtime_error("invalid or repeated entry in plugins.enabled: " + id);
    ids.push_back(std::move(id));
  }
  if (!input.eof())
    throw std::runtime_error("cannot read plugins.enabled");
  return ids;
}
} // namespace

struct Host::Impl {
  std::filesystem::path root;
  command::Dispatcher &commands;
  Manage &manage;
  Game game;
  Scheduler scheduler;
  Hub hub;
  std::map<std::string, std::unique_ptr<Module>> modules;
  std::vector<Module *> order;
  std::deque<Request> requests;
  std::deque<std::pair<uint64_t, std::string>> history;
  std::future<std::vector<Package>> preparing;
  std::ofstream trace;
  uint64_t serial = 0;
  bool stopped = false;
  std::string lastFailure;

  Impl(const std::filesystem::path &dir, command::Dispatcher &dispatcher,
       Manage &control, Sessions sessions, std::vector<World *> worlds)
      : root(dir / "plugins"), commands(dispatcher), manage(control), game(std::move(sessions)),
        hub(game, dir, std::move(worlds)) {
    auto ids = startupList(dir / "plugins.enabled");
    for (auto &id : startupList(dir / "plugins.required")) {
      hub.required.insert(id);
      if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    }
    if (!ids.empty()) {
      auto packages = prepare(root, ids, {});
      install(std::move(packages));
    }
    hub.sync();
    manage = [this](std::string_view line) { request(line); };
    if (const char *file = std::getenv("TUFF_PLUGIN_TRACE"); file && *file) {
      trace.open(file);
      trace << "start" << std::endl;
    }
  }
  ~Impl() { stop(); }

  Versions versions() const {
    Versions active;
    for (const auto *mod : order)
      active.emplace(mod->package.id, mod->package.version);
    return active;
  }

  void activate(Module &mod) {
    if (mod.retiring) throw std::runtime_error("worker still quarantined");
    if (mod.instance)
      throw std::runtime_error("already active");
    for (const auto &dep : mod.package.dependencies)
      if (!modules.contains(dep) || !modules.at(dep)->instance)
        throw std::runtime_error("inactive dependency " + dep);
    auto instance = std::make_unique<Instance>(mod.package, mod.library, commands,
                                                game, scheduler, hub);
    instance->activate();
    hub.blocked.erase(mod.package.id);
    order.push_back(&mod);
    mod.instance = std::move(instance);
  }

  void install(std::vector<Package> candidates) {
    // Management is serialized. Activation checks dependencies again in case
    // a provider faulted during background preparation.
    for (const auto &p : candidates) {
      if (modules.contains(p.id))
        throw std::runtime_error("already installed, use enable " + p.id);
      revalidate(p);
      for (auto &warning : p.warnings)
        std::cerr << "PLUGIN WARN " << p.id << ' ' << warning << std::endl;
    }
    auto before = order.size();
    try {
      for (auto &p : candidates) {
        const auto id = p.id;
        auto mod = std::make_unique<Module>(std::move(p));
        auto it = modules.emplace(id, std::move(mod)).first;
        try {
          activate(*it->second);
        } catch (...) {
          modules.erase(it);
          throw;
        }
      }
    } catch (...) {
      // No world step, console dispatch or client refresh can interleave.
      while (order.size() > before) {
        auto *mod = order.back();
        order.pop_back();
        mod->instance.reset();
        modules.erase(mod->package.id);
      }
      throw;
    }
  }

  void retire(Module &mod) {
    mod.instance->retire();
    if (hub.worker.drain(mod.instance->generation())) {
      mod.instance.reset();
    } else {
      std::cerr << "PLUGIN QUARANTINE " << mod.package.id << " owner="
                << mod.instance->generation() << std::endl;
      mod.retiring = std::move(mod.instance);
    }
  }

  void reap() {
    for (auto &[_, mod] : modules)
      if (mod->retiring && !hub.worker.pending(mod->retiring->generation()))
        mod->retiring.reset();
    if (hub.failed.empty()) return;
    // Include hard dependants before tearing down in reverse activation order.
    std::set<std::string> broken;
    for (auto *m : order) {
      if (hub.failed.contains(m->instance->generation()) ||
          std::ranges::any_of(m->package.dependencies, [&](const auto &d) { return broken.contains(d); }))
        broken.insert(m->package.id);
    }
    hub.failed.clear();
    for (size_t i = order.size(); i-- > 0;) {
      auto *m = order[i];
      if (!broken.contains(m->package.id)) continue;
      if (hub.required.contains(m->package.id)) hub.blocked.insert(m->package.id);
      order.erase(order.begin() + i);
      retire(*m);
    }
    game.refreshTrees();
  }

  void replace(std::vector<Package> batch, const std::string &id) {
    auto &slot = modules.at(id);
    auto &old = *slot;
    if (!old.instance || batch.size() != 1 || batch.front().id != id)
      throw std::runtime_error("replacement requires one active plugin with resolved dependencies");
    auto &p = batch.front();
    for (const auto &dep : p.dependencies)
      if (!modules.contains(dep) || !modules.at(dep)->instance)
        throw std::runtime_error("dependency became inactive: " + dep);
    if (p.version == old.package.version)
      throw std::runtime_error("replacement requires a different version");
    if (p.dependencies != old.package.dependencies)
      throw std::runtime_error("changing hard dependencies requires restart");
    for (const auto &[_, consumer] : modules)
      if (consumer->package.constraints.contains(id))
        throw std::runtime_error("required by " + consumer->package.id);
    if (hub.worker.pending(old.instance->generation()))
      throw std::runtime_error("drain background work before replacing");
    revalidate(p);
    auto candidate = std::make_unique<Module>(std::move(p));
    auto instance = std::make_unique<Instance>(candidate->package, candidate->library,
                                              commands, game, scheduler, hub, true);
    // No world step or nested command dispatch while both sets of roots exist.
    // All potentially failing registration work precedes service publication.
    instance->activate(old.instance.get());
    candidate->instance = std::move(instance);
    std::replace(order.begin(), order.end(), &old, candidate.get());
    slot.swap(candidate);
    hub.blocked.erase(id);
    candidate->instance.reset();
  }

  void disable(Module &mod) {
    if (hub.required.contains(mod.package.id))
      throw std::runtime_error("required guard, explicitly release first");
    if (!mod.instance)
      throw std::runtime_error("already disabled");
    for (auto *consumer : order) {
      const auto &deps = consumer->package.dependencies;
      if (std::find(deps.begin(), deps.end(), mod.package.id) != deps.end())
        throw std::runtime_error("required by " + consumer->package.id);
    }
    std::erase(order, &mod);
    retire(mod);
  }

  void doctor() const {
    const auto [mappings, bytes] = residentImages();
    std::ostringstream out;
    out << R"({"mappings":)" << mappings << R"(,"bytes":)" << bytes
        << R"(,"stale":)" << (hub.worker.stale() + hub.expired) << R"(,"requests":)" << requests.size()
        << R"(,"max_boundary_us":)" << hub.maxBoundaryUs
        << R"(,"last_failure":")" << lastFailure << R"(","plugins":[)";
    size_t isolated = 0;
    bool first = true;
    for (const auto &[id, m] : modules) {
      if (!first) out << ',';
      first = false;
      isolated += bool(m->retiring);
      const auto *inst = m->instance ? m->instance.get() : m->retiring.get();
      auto gen = inst ? inst->generation() : 0;
      const auto it = hub.stats.find(id);
      const auto metrics = it == hub.stats.end() ? Hub::Measurements{} : it->second;
      out << std::boolalpha << R"({"id":")" << id << R"(","version":")" << m->package.version
          << R"(","generation":)" << gen << R"(,"active":)" << bool(m->instance)
          << R"(,"blocked":)" << hub.blocked.contains(id)
          << R"(,"required":)" << hub.required.contains(id)
          << R"(,"quarantined":)" << bool(m->retiring)
          << R"(,"pending":)" << hub.worker.pending(gen)
          << R"(,"listeners":)" << hub.events.count(gen)
          << R"(,"services":)" << hub.services.count(gen)
          << R"(,"tasks":)" << (m->instance ? m->instance->taskCount() : 0)
          << R"(,"commands":)" << (m->instance ? m->instance->commandCount() : 0)
          << R"(,"calls":)" << metrics.calls << R"(,"faults":)" << metrics.faults
          << R"(,"slow":)" << metrics.slow << R"(,"max_us":)" << metrics.maxUs
          << R"(,"events":[)";
      for (uint32_t k = TP_JOIN; k <= TP_EVENT_LAST; ++k) {
        if (k > TP_JOIN) out << ',';
        out << R"({"kind":)" << k << R"(,"calls":)" << metrics.eventCalls[k]
            << R"(,"us":)" << metrics.eventUs[k] << '}';
      }
      out << R"(],"requires":[)";
      bool comma = false;
      for (const auto &cap : m->package.required) {
        if (comma) out << ',';
        comma = true;
        out << '"' << cap << '"';
      }
      out << R"(],"dependencies":[)";
      comma = false;
      for (const auto &dependency : m->package.dependencies) {
        if (comma) out << ',';
        comma = true;
        out << '"' << dependency << '"';
      }
      out << "]}";
    }
    out << R"(],"quarantined":)" << isolated << '}';
    std::cout << "PLUGIN DOCTOR " << out.str() << std::endl;
  }

  void request(std::string_view text) {
    std::istringstream input{std::string(text)};
    Request r{};
    input >> r.verb >> r.id;
    for (std::string word; input >> word;)
      r.extra.push_back(word);
    if (r.verb == "doctor" && r.id.empty()) return doctor();
    if ((r.verb == "list" && r.id.empty()) || (r.verb == "info" && validId(r.id))) {
      for (const auto &[id, m] : modules) {
        if (r.verb != "list" && id != r.id)
          continue;
        std::cout << "PLUGIN " << id << ' ' << m->package.version
                  << (m->instance ? " active" : " disabled") << std::endl;
        if (r.verb == "info") {
          std::cout << "generation=" << (m->instance ? m->instance->generation() : 0);
          std::cout << " commands=" << (m->instance ? m->instance->commandCount() : 0)
                    << " tasks=" << (m->instance ? m->instance->taskCount() : 0)
                    << " permissionRevision=" << game.permissionRevision();
          for (const auto &dep : m->package.dependencies)
            std::cout << " depends=" << dep;
          for (const auto &cap : m->package.required)
            std::cout << " requires=" << cap;
          std::cout << std::endl;
        }
      }
      if (r.verb == "info" && !modules.contains(r.id))
        std::cout << "PLUGIN ERROR info " << r.id << " not installed" << std::endl;
      if (r.verb == "list")
        std::cout << "PLUGIN count=" << modules.size() << " active=" << order.size()
                  << " tasks=" << scheduler.size() << std::endl;
      return;
    }
    if (r.verb == "status") {
      for (const auto &[number, message] : history)
        if (std::to_string(number) == r.id) {
          std::cout << message << std::endl;
          return;
        }
      for (auto &pending : requests)
        if (std::to_string(pending.serial) == r.id) {
          std::cout << "PLUGIN PENDING " << r.id << std::endl;
          return;
        }
      std::cout << "PLUGIN ERROR status unknown request" << std::endl;
      return;
    }
    const bool change = r.verb == "replace" || r.verb == "load" || r.verb == "enable" || r.verb == "disable" ||
                        r.verb == "release" || r.verb == "reload-config";
    if (stopped || requests.size() >= 32 ||
        !((change && validId(r.id) && r.extra.empty()) ||
          (r.verb == "permission" && r.extra.size() == 2))) {
      std::cout << "PLUGIN ERROR " << r.verb << ' ' << r.id
                << " invalid request or queue full" << std::endl;
      return;
    }
    r.serial = ++serial;
    requests.push_back(std::move(r));
    std::cout << "PLUGIN QUEUED " << serial << std::endl;
  }

  void boundary() {
    if (trace.is_open())
      trace << "boundary" << std::endl;
    if (requests.empty())
      return;
    const auto &r = requests.front();
    std::string failure;
    try {
      if (r.verb == "load" || r.verb == "replace") {
        const bool replacing = r.verb == "replace";
        if (!preparing.valid()) {
          if (modules.contains(r.id) != replacing)
            throw std::runtime_error(replacing ? "not installed" : "already installed");
          auto active = versions();
          if (replacing) active.erase(r.id);
          preparing = std::async(std::launch::async,
              [dir = replacing ? hub.dir / "plugin-updates" : root, id = r.id, active] {
                return prepare(dir, {id}, active);
              });
          return;
        }
        if (preparing.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
          return;
        auto batch = preparing.get();
        if (replacing) replace(std::move(batch), r.id);
        else install(std::move(batch));
      } else if (r.verb == "permission") {
        game.permission(r.id, r.extra[0], r.extra[1]);
      } else {
        if (!modules.contains(r.id))
          throw std::runtime_error("not installed");
        auto &mod = *modules.at(r.id);
        if (r.verb == "release") {
          if (!hub.required.erase(r.id)) throw std::runtime_error("not required");
          hub.blocked.erase(r.id);
          std::cerr << "PLUGIN AUDIT local release " << r.id << std::endl;
        } else if (r.verb == "reload-config") {
          if (!mod.instance) throw std::runtime_error("not active");
          mod.instance->reload();
        } else if (r.verb == "enable")
          activate(mod);
        else
          disable(mod);
      }
      if (r.verb != "permission")
        game.refreshTrees();
    } catch (const std::exception &error) {
      failure = error.what();
    } catch (...) {
      failure = "unknown failure";
    }
    const std::string message = std::string("PLUGIN ") +
        (failure.empty() ? "OK " : "ERROR ") + r.verb + ' ' + r.id +
        (failure.empty() ? "" : " " + failure);
    if (!failure.empty()) lastFailure = r.verb + " " + (validId(r.id) ? r.id : "invalid");
    history.emplace_back(r.serial, message);
    if (history.size() > 128)
      history.pop_front();
    requests.pop_front();
    std::cout << message << std::endl;
  }

  void stop() noexcept {
    if (stopped)
      return;
    stopped = true;
    manage = {};
    requests.clear();
    if (preparing.valid())
      preparing.wait();
    while (!order.empty()) {
      retire(*order.back());
      order.pop_back();
    }
    // A native job ignoring cancellation may outlive the server. Never run its
    // destructor on a live user pointer, including during process teardown.
    for (auto &[_, m] : modules)
      if (m && m->retiring && hub.worker.pending(m->retiring->generation()))
        (void)m.release();
    if (trace.is_open())
      trace << "stop" << std::endl;
  }
};

Host::Host(const std::filesystem::path &dir, command::Dispatcher &commands,
           Manage &manage, Sessions sessions, std::vector<World *> worlds)
    : impl_(std::make_unique<Impl>(dir, commands, manage, std::move(sessions), std::move(worlds))) {}
Host::~Host() = default;
void Host::player(Online p, bool joining) { impl_->hub.player(p, joining); }
void Host::boundary() {
  auto &hub = impl_->hub;
  const bool timing = !impl_->requests.empty() || !hub.failed.empty();
  const auto start = timing ? Hub::Clock::now() : Hub::Clock::time_point{};
  impl_->reap();
  impl_->boundary();
  impl_->hub.sync();
  impl_->hub.pump();
  if (timing) {
    const uint64_t us = std::chrono::duration_cast<std::chrono::microseconds>(
        Hub::Clock::now() - start).count();
    hub.maxBoundaryUs = std::max(hub.maxBoundaryUs, us);
  }
}
void Host::step() {
  if (impl_->trace.is_open())
    impl_->trace << "step" << std::endl;
  impl_->scheduler.step();
}
void Host::stop() noexcept { impl_->stop(); }
} // namespace tuff::plugin
