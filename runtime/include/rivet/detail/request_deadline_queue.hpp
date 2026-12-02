#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>

namespace rivet::detail {

// A bounded-by-live-requests deadline index. The owner serializes access
// with its request registry and uses a single steady-clock timer worker.
// No callbacks or sleeping threads are owned by this container.
class RequestDeadlineQueue final {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;
  using Id = std::uint64_t;

  RequestDeadlineQueue() = default;
  RequestDeadlineQueue(RequestDeadlineQueue const&) = delete;
  RequestDeadlineQueue& operator=(RequestDeadlineQueue const&) = delete;

  // A duplicate never replaces an existing registration's deadline.
  bool insert(Id id, TimePoint deadline) {
    if (id == 0 || by_id_.find(id) != by_id_.end()) return false;
    auto position = ordered_.emplace(deadline, id);
    try {
      by_id_.emplace(id, position);
    } catch (...) {
      ordered_.erase(position);
      throw;
    }
    return true;
  }

  bool erase(Id id) {
    auto found = by_id_.find(id);
    if (found == by_id_.end()) return false;
    ordered_.erase(found->second);
    by_id_.erase(found);
    return true;
  }

  std::optional<TimePoint> next_deadline() const {
    if (ordered_.empty()) return std::nullopt;
    return ordered_.begin()->first;
  }

  // Returns at most one due id. The caller must claim terminal ownership
  // under the same registry lock before delivering a timeout externally.
  std::optional<Id> pop_due(TimePoint now) {
    if (ordered_.empty() || ordered_.begin()->first > now) {
      return std::nullopt;
    }
    auto id = ordered_.begin()->second;
    erase(id);
    return id;
  }

  void clear() {
    by_id_.clear();
    ordered_.clear();
  }

  std::size_t size() const noexcept { return by_id_.size(); }

 private:
  using Ordered = std::multimap<TimePoint, Id>;
  Ordered ordered_;
  std::unordered_map<Id, Ordered::iterator> by_id_;
};

}  // namespace rivet::detail
