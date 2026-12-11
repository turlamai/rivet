#pragma once

// Main-thread bridge for GTK hosts (issue #247): backend completions and
// events arrive on the embedded runtime's reader thread, and nothing in
// that context may touch GTK objects. Hosts flatten one completion into an
// Unpacked<T> (value or error, no exception flow across threads) and hand a
// closure to post_to_main, which runs it on the GTK main loop and frees it
// there. The template main.cpp shows the pattern end to end.

#include <glib.h>

#include <exception>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>

#include "GeneratedBackend.hpp"
#include "state_scheduler.hpp"

namespace rivet_app {

// One completion, flattened for widget code: exactly one of value/error is
// meaningful, decided on the reader thread before the hop.
template <typename T>
struct Unpacked {
  bool ok{false};
  T value{};
  std::string error;
};

template <>
struct Unpacked<void> {
  bool ok{false};
  std::string error;
};

template <typename T>
Unpacked<T> unpack(Result<T> result) {
  Unpacked<T> flat;
  try {
    if constexpr (!std::is_void_v<T>) {
      flat.value = result.get();
    } else {
      result.get();
    }
    flat.ok = true;
  } catch (std::exception const& error) {
    flat.error = error.what();
  } catch (...) {
    flat.error = "unknown backend failure";
  }
  return flat;
}

// Share the state relay's deferred dispatcher: GLib owns the closure until
// source destruction, even when the main loop never invokes it.
inline void post_to_main(std::function<void()> work) {
  auto schedule = rivet::linux_runtime::state_scheduler(g_main_context_default());
  if (!schedule(std::move(work)))
    g_warning("Rivet could not enqueue a UI callback");
}

}  // namespace rivet_app
