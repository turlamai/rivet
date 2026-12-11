#pragma once

#include "rivet/state_event_relay.hpp"

#include <winrt/Microsoft.UI.Dispatching.h>

namespace rivet::windows {

// Capture on the UI thread. TryEnqueue reports shutdown/rejection to the
// relay instead of silently dropping accepted state changes.
inline StateEventRelay::Scheduler state_scheduler(
    winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher) {
  if (!dispatcher) throw std::invalid_argument("state scheduler requires DispatcherQueue");
  return [dispatcher = std::move(dispatcher)](StateEventRelay::Task task) {
    return dispatcher.TryEnqueue([task = std::move(task)] { task(); });
  };
}

}  // namespace rivet::windows
