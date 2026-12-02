#include "rivet/detail/request_deadline_queue.hpp"
#include "rivet/detail/pending_request_registry.hpp"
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

int main() {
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
