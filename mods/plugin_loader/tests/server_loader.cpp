// SDK / dynamic loader smoke test. For gameplay and wire checks use server.py.
#include "runtime/library.hpp"
#include <iostream>
#include <stdexcept>
#include <tuff_plugin/server.h>

namespace {
void check(bool ok) {
  if (!ok)
    throw std::runtime_error("server loader smoke failed");
}
TpStatus registerCommand(void *ctx, const TpCommand *cmd) {
  if (!cmd || !cmd->run || !cmd->user ||
      cmd->permission_default != TP_DEFAULT_OP ||
      std::string_view(cmd->name.data, cmd->name.size) != "serverprobe")
    return TP_INVALID;
  ++*static_cast<int *>(ctx);
  return TP_OK;
}
} // namespace
int main(int argc, char **argv) {
  check(argc == 2);
  auto packages = tuff::plugin::prepare(argv[1], {"test.server"}, {});
  check(packages.size() == 1);
  tuff::plugin::Library lib(packages.front());
  auto &entry = lib.descriptor();
  TpHost host{};
  host.header = {TP_ABI_MAJOR, TP_ABI_MINOR, sizeof host};
  int registrations = 0;
  host.context = &registrations;
  host.command = registerCommand;
  TpServerApi server{};
  server.header = {TP_ABI_MAJOR, TP_ABI_MINOR, sizeof server};
  for (int pass = 0; pass < 3; ++pass) {
    host.server = pass ? &server : nullptr;
    server.header.size = pass == 1 ? TP_END(TpServerApi, info) : sizeof server;
    void *user = nullptr;
    check(entry.create(&host, &user) == TP_OK && user);
    check(entry.load(user) == TP_OK);
    check(entry.enable(user) == (pass == 2 ? TP_OK : TP_UNSUPPORTED));
    if (pass == 2)
      check(entry.disable(user) == TP_OK);
    entry.destroy(user);
  }
  check(registrations == 1);
  std::cout << "PASS test.server load, reject missing/short API, register "
               "command, disable\n";
}
