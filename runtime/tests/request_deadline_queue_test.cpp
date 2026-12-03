#include "rivet/detail/request_deadline_queue.hpp"
#include "rivet/detail/pending_request_registry.hpp"
#include "rivet/detail/backend_completion_registry.hpp"
#include <functional>
#include <string>
#include <stdexcept>

#include <cassert>
#include <chrono>

using rivet::detail::RequestDeadlineQueue;
using namespace std::chrono_literals;

void registry_deadlines() {
  using Registry = rivet::detail::PendingRequestRegistry<int>;
  Registry registry(2);
  auto now = RequestDeadlineQueue::TimePoint{};
  auto first = registry.insert(10);
  auto second = registry.insert(20);
  assert(!registry.mark_request_sent(first));
  assert(!registry.mark_request_sent(second));
  assert(registry.arm_deadline(first, now + 1ms));
  assert(registry.arm_deadline(second, now + 2ms));
  assert(!registry.arm_deadline(first, now));
  assert(registry.take(first) == 10);
  assert(registry.next_deadline() == now + 2ms);
  assert(!registry.arm_deadline(first, now));
  int cancels = 0;
  auto cancel = [&](std::uint64_t id) {
    assert(id == second);
    ++cancels;
    throw std::runtime_error("simulated transport failure");
  };
  assert(!registry.take_expired(now + 1ms, cancel));
  auto expired = registry.take_expired(now + 2ms, cancel);
  assert(expired && expired->id == second && expired->payload == 20);
  assert(cancels == 1);
  assert(!registry.take(second));
  assert(registry.size() == 0);
  assert(!registry.next_deadline());

  auto third = registry.insert(30);
  assert(!registry.mark_request_sent(third));
  assert(registry.arm_deadline(third, now));
  assert(registry.request_cancel(third));
  auto already_cancelled = registry.take_expired(now, cancel);
  assert(already_cancelled && already_cancelled->payload == 30);
  assert(cancels == 1);

  auto fourth = registry.insert(40);
  assert(registry.arm_deadline(fourth, now));
  registry.drain([](int value) { assert(value == 40); });
  assert(!registry.next_deadline());
  assert(!registry.take_expired(now, cancel));
}

struct CompletionResult {
  std::optional<int> value;
  std::exception_ptr error;
};

void completion_deadlines() {
  using Registry = rivet::detail::BackendCompletionRegistry<
      int, CompletionResult, std::function<void(CompletionResult)>>;
  Registry registry(2);
  auto now = RequestDeadlineQueue::TimePoint{};
  auto registration = registry.insert_future();
  assert(!registry.mark_request_sent(registration.id));
  assert(registry.arm_deadline(registration.id, now));
  int cancels = 0;
  auto delivery = registry.claim_expired(now, [&](std::uint64_t id) {
    assert(id == registration.id);
    ++cancels;
  });
  assert(registry.size() == 0);
  assert(registration.result.wait_for(0ms) == std::future_status::timeout);
  registry.resolve(registration.id, 123);
  assert(delivery());
  assert(!delivery());
  assert(cancels == 1);
  try {
    (void)registration.result.get();
    assert(false);
  } catch (std::runtime_error const& error) {
    assert(std::string(error.what()) == "Rivet RPC response timeout");
  }

  int callbacks = 0;
  auto id = registry.insert_completion([&](CompletionResult result) {
    ++callbacks;
    assert(!result.value && result.error);
    assert(registry.size() == 0);
    throw std::runtime_error("application callback");
  });
  assert(!registry.mark_request_sent(id));
  assert(registry.arm_deadline(id, now));
  auto callback = registry.claim_expired(now, [](std::uint64_t) {});
  assert(callbacks == 0);
  assert(callback());
  assert(callbacks == 1);
  registry.resolve(id, 456);
  assert(!callback());
  assert(callbacks == 1);

  // Null errors use the same terminal contract as the merged native registry.
  auto missing_error = registry.insert_future();
  assert(registry.arm_deadline(missing_error.id, now));
  registry.fail(missing_error.id, {});
  assert(!registry.next_deadline());
  try {
    (void)missing_error.result.get();
    assert(false);
  } catch (std::runtime_error const& error) {
    assert(std::string(error.what()) == "Rivet request failed without an exception");
  }

  auto normal = registry.insert_future();
  assert(registry.arm_deadline(normal.id, now));
  registry.resolve(normal.id, 42);
  auto empty = registry.claim_expired(now, [](std::uint64_t) { assert(false); });
  assert(!empty());
  assert(normal.result.get() == 42);
}

int main() {
  completion_deadlines();
  registry_deadlines();
  RequestDeadlineQueue queue;
  auto const start = RequestDeadlineQueue::TimePoint{};
  assert(!queue.next_deadline());
  assert(!queue.pop_due(start));
  assert(!queue.insert(0, start));
  assert(queue.insert(1, start + 10ms));
  assert(queue.insert(2, start + 5ms));
  assert(queue.insert(3, start + 5ms));
  assert(!queue.insert(1, start));
  assert(queue.next_deadline() == start + 5ms);
  assert(!queue.pop_due(start + 4ms));
  assert(queue.pop_due(start + 5ms) == 2);
  assert(queue.pop_due(start + 5ms) == 3);
  assert(!queue.pop_due(start + 5ms));
  assert(queue.erase(1));
  assert(!queue.erase(1));
  assert(!queue.next_deadline());

  // Completed long-deadline calls must not accumulate tombstones.
  for (std::uint64_t id = 1; id <= 10000; ++id) {
    assert(queue.insert(id, start + 24h));
    assert(queue.erase(id));
    assert(queue.size() == 0);
  }
  assert(queue.insert(7, start + 1ms));
  assert(queue.erase(7));
  assert(queue.insert(7, start + 2ms));
  assert(!queue.pop_due(start + 1ms));
  assert(queue.pop_due(start + 2ms) == 7);
  assert(queue.insert(8, start));
  queue.clear();
  assert(queue.size() == 0);
  assert(!queue.next_deadline());
}
