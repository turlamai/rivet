#include "system_services.hpp"

#include <stdexcept>
#include <thread>

namespace {
void Require(bool condition, char const* message) {
  if (!condition) throw std::runtime_error(message);
}
}  // namespace

int main() {
  using rivet::system::FileDialogCancellation;
  using rivet::system::FileDialogs;
  FileDialogCancellation cancellation;
  Require(!cancellation.IsCancelled(), "new token must be active");
  std::thread worker([&] { cancellation.Cancel(); cancellation.Cancel(); });
  worker.join();
  Require(cancellation.IsCancelled(), "worker cancellation must be visible");

  // No COM initialization or desktop session: pre-cancelled calls must
  // return before creating a native dialog.
  for (bool folders : {false, true}) {
    for (bool multiple : {false, true}) {
      Require(!FileDialogs::OpenFiles(nullptr, L"", multiple, folders, {},
                                      cancellation).has_value(),
              "pre-cancelled open must return no selection");
    }
  }
  Require(!FileDialogs::SaveFile(nullptr, L"", L"", {}, cancellation).has_value(),
          "pre-cancelled save must return no selection");
  return 0;
}
