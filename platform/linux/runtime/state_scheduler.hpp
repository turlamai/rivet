#pragma once

#include "rivet/state_event_relay.hpp"

#include <glib.h>

#include <exception>

namespace rivet::linux_runtime {

// Use an idle source, not g_main_context_invoke(), which can invoke inline.
// The selected context must be iterated exclusively on the UI owner thread.
inline StateEventRelay::Scheduler state_scheduler(GMainContext* context) {
  if (!context) throw std::invalid_argument("state scheduler requires GMainContext");
  auto retained = std::shared_ptr<GMainContext>(
      g_main_context_ref(context), g_main_context_unref);
  return [retained = std::move(retained)](StateEventRelay::Task task) {
    auto pending = std::make_unique<StateEventRelay::Task>(std::move(task));
    auto source = std::unique_ptr<GSource, decltype(&g_source_unref)>(
        g_idle_source_new(), g_source_unref);
    g_source_set_callback(
        source.get(),
        +[](gpointer data) -> gboolean {
          try {
            (*static_cast<StateEventRelay::Task*>(data))();
          } catch (std::exception const& error) {
            g_warning("Rivet UI callback failed: %s", error.what());
          } catch (...) {
            g_warning("Rivet UI callback failed with an unknown exception");
          }
          return G_SOURCE_REMOVE;
        },
        pending.release(),
        +[](gpointer data) { delete static_cast<StateEventRelay::Task*>(data); });
    return g_source_attach(source.get(), retained.get()) != 0;
  };
}

}  // namespace rivet::linux_runtime
