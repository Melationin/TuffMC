#pragma once
namespace tuff::net { class Session; }
namespace tuff::plugin {
// Network-only targets do not link the server host. Installed on the world
// thread while there are virtual windows. No callbacks into plugin libraries.
struct GuiHooks {
  bool (*click)(net::Session &, int cid, int state, int slot, int button, int input);
  bool (*close)(net::Session &, int cid);
  bool (*correct)(net::Session &);
  void (*detach)(net::Session &, bool disconnect) noexcept;
};
inline thread_local const GuiHooks *guiHooks = nullptr;
} // namespace tuff::plugin
