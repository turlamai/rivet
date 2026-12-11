#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include "rivet/detail/pending_request_registry.hpp"

namespace rivet::detail {

// Platform-independent ownership and completion for native backend requests.
// Transports decide when requests are sent and which thread receives replies;
// this class guarantees exactly-once removal and isolates application callback
// failures from the transport loop.
template <typename Value, typename Result, typename CompletionHandler>
class BackendCompletionRegistry final {
 public:
  struct FutureRegistration {
    std::uint64_t id{};
    std::future<Value> result;
  };

  explicit BackendCompletionRegistry(std::size_t max_pending)
      : pending_(max_pending) {}

  BackendCompletionRegistry(BackendCompletionRegistry const&) = delete;
  BackendCompletionRegistry& operator=(BackendCompletionRegistry const&) =
      delete;

  FutureRegistration insert_future() {
    auto promise = std::make_unique<std::promise<Value>>();
    auto future = promise->get_future();
    auto const id =
        pending_.insert(Pending{std::move(promise), CompletionHandler{}});
    return FutureRegistration{id, std::move(future)};
  }

  std::uint64_t insert_completion(CompletionHandler completion) {
    return pending_.insert(Pending{nullptr, std::move(completion)});
  }

  template <typename SendCancel>
  bool request_cancel(std::uint64_t id, SendCancel&& send_cancel) {
    return pending_.request_cancel(id,
                                   std::forward<SendCancel>(send_cancel));
  }

  bool mark_request_sent(std::uint64_t id) {
    return pending_.mark_request_sent(id);
  }

  using TimePoint = RequestDeadlineQueue::TimePoint;

  bool arm_deadline(std::uint64_t id, TimePoint deadline) {
    return pending_.arm_deadline(id, deadline);
  }

  std::optional<TimePoint> next_deadline() const {
    return pending_.next_deadline();
  }

  // Claim expiry while the transport writer is serialized. Return a delivery
  // closure so the caller can release the writer lock before resuming a
  // future or invoking application code.
  template <typename SendCancel>
  auto claim_expired(TimePoint now, SendCancel&& send_cancel) {
    auto expired = pending_.take_expired(
        now, std::forward<SendCancel>(send_cancel));
    return [expired = std::move(expired)]() mutable -> bool {
      if (!expired) return false;
      auto request = std::move(expired->payload);
      expired.reset();
      // Construct the exception inside a catch boundary, including allocation failure.
      try {
        throw std::runtime_error("Rivet RPC response timeout");
      } catch (...) {
        deliver_failure(request, std::current_exception());
      }
      return true;
    };
  }

  void resolve(std::uint64_t id, Value value) noexcept {
    auto pending = pending_.take(id);
    if (!pending.has_value()) {
      return;
    }

    if (pending->promise != nullptr) {
      try {
        pending->promise->set_value(std::move(value));
      } catch (...) {
      }
      return;
    }

    if (pending->completion) {
      try {
        pending->completion(Result{std::move(value), nullptr});
      } catch (...) {
        // Application completions are isolated from the transport loop.
      }
    }
  }

  void fail(std::uint64_t id, std::exception_ptr error) noexcept {
    auto pending = pending_.take(id);
    if (!pending.has_value()) {
      return;
    }

    deliver_failure(*pending, error);
  }

  void reject_all(std::exception_ptr error) noexcept {
    pending_.drain([&](Pending request) {
      deliver_failure(request, error);
    });
  }

  std::size_t size() const { return pending_.size(); }

 private:
  static std::exception_ptr normalize_error(std::exception_ptr error) noexcept {
    if (error) return error;
    try {
      throw std::runtime_error("Rivet request failed without an exception");
    } catch (...) {
      return std::current_exception();
    }
  }

  struct Pending {
    std::unique_ptr<std::promise<Value>> promise;
    CompletionHandler completion;
  };

  static void deliver_failure(Pending& request, std::exception_ptr error) noexcept {
    error = normalize_error(error);
    try {
      if (request.promise != nullptr) {
        request.promise->set_exception(error);
      } else if (request.completion) {
        request.completion(Result{std::nullopt, error});
      }
    } catch (...) {
      // Application completions are isolated from transport and shutdown.
    }
  }

  PendingRequestRegistry<Pending> pending_;
};

}  // namespace rivet::detail
