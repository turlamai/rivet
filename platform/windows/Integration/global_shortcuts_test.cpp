#include "system_services.hpp"
#include <memory>
#include <stdexcept>

namespace {
void require(bool value, char const* message) {
  if (!value) throw std::runtime_error(message);
}
}

int main() {
  using rivet::system::GlobalShortcuts;
  auto shortcuts = std::make_unique<GlobalShortcuts>();
  // Use a rarely reserved combination. A failed registration is a test
  // failure, not a silently skipped lifecycle test.
  require(shortcuts->Register("first", "ctrl+alt+shift+f10"), "register first");
  HWND window = FindWindowExW(HWND_MESSAGE, nullptr, L"RivetGlobalShortcuts", nullptr);
  require(window != nullptr, "shortcut message window");
  int calls = 0;
  shortcuts->SetActivationHandler([&](std::string const& id, auto, auto const&) {
    require(id == "first", "first identifier");
    require(shortcuts->Unregister(id), "unregister from callback");
    require(id == "first", "identifier lifetime");
    ++calls;
    shortcuts->SetActivationHandler({});
    throw std::runtime_error("intentional callback exception");
  });
  SendMessageW(window, WM_HOTKEY, 1, 0);
  require(calls == 1, "first dispatch completed");
  SendMessageW(window, WM_HOTKEY, 1, 0);
  require(calls == 1, "stale hotkey ignored");
  require(shortcuts->Register("second", "ctrl+alt+shift+f10"), "register again");
  shortcuts->SetActivationHandler([&](std::string const& id, auto, auto const&) {
    require(id == "second", "second identifier");
    shortcuts.reset();
    require(id == "second", "identifier survives destruction");
    ++calls;
  });
  SendMessageW(window, WM_HOTKEY, 2, 0);
  require(!shortcuts && calls == 2, "destruction during dispatch");
}
