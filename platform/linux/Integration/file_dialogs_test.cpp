#include "system_services.hpp"

#include <gio/gio.h>

#include <stdexcept>
#include <string>

namespace {
void Require(bool condition, char const* message) {
  if (!condition) throw std::runtime_error(message);
}
}  // namespace

int main() {
  using rivet::system::FileDialogs;
  auto* token = g_cancellable_new();
  g_cancellable_cancel(token);
  int delivered = 0;
  bool valid = true;
  auto completion = [&](auto result, std::string error) {
    ++delivered;
    valid = valid && !result.has_value() && error.empty();
  };
  // A pre-cancelled operation must not need a display or show a dialog.
  for (bool folders : {false, true}) {
    for (bool multiple : {false, true}) {
      FileDialogs::OpenFiles(nullptr, "", multiple, folders, {}, completion, token);
    }
  }
  FileDialogs::SaveFile(nullptr, "", "", {}, completion, token);
  Require(delivered == 5 && valid, "pre-cancelled chooser completion contract");
  int throwing_calls = 0;
  FileDialogs::SaveFile(nullptr, "", "", {}, [&](auto, auto) {
    ++throwing_calls;
    throw std::runtime_error("intentional test callback exception");
  }, token);
  Require(throwing_calls == 1, "throwing completion invoked exactly once");
  g_object_unref(token);
  return 0;
}
