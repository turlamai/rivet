#include "rivet/detail/request_deadline_queue.hpp"

#include <cassert>
#include <chrono>

using rivet::detail::RequestDeadlineQueue;
using namespace std::chrono_literals;

int main() {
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
