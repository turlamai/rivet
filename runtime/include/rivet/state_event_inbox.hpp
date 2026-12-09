#pragma once

#include "rivet/protocol.hpp"

#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace rivet {

// One inbox per session. Producers may run on transport threads; one
// owner-thread consumer drains batches in order. No toolkit dependency.
class StateEventInbox final {
 public:
  struct Change {
    std::string name;
    Value value;
  };
  enum class Receipt { ignored, queued, overflow, closed };
  struct Batch {
    std::vector<Change> changes;
    bool overflow = false;
  };

  explicit StateEventInbox(std::size_t capacity = 256) : capacity_(capacity) {
    if (!capacity_) throw std::invalid_argument("state inbox capacity must be positive");
  }

  Receipt receive(std::string const& event_name, Value const& payload) {
    if (event_name != "$state") return Receipt::ignored;
    auto fields = std::get_if<Value::List>(&payload.data);
    if (!fields || fields->size() != 2) return Receipt::ignored;
    auto name = std::get_if<std::string>(&(*fields)[0].data);
    if (!name) return Receipt::ignored;
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_ || lost_) return Receipt::closed;
    if (queued_.size() == capacity_) {
      queued_.clear();
      lost_ = true;
      return Receipt::overflow;
    }
    queued_.push_back(Change{*name, (*fields)[1]});
    return Receipt::queued;
  }

  // Consume the overflow notification exactly once, invalidating the session.
  // Already drained changes cannot be recalled. The host must reset and
  // refresh/reconnect after overflow, not continue with a partial stream.
  Batch drain() {
    std::lock_guard<std::mutex> guard(mutex_);
    if (closed_) return {};
    if (lost_) {
      closed_ = true;
      return Batch{{}, true};
    }
    Batch batch;
    batch.changes.swap(queued_);
    return batch;
  }

  // Call on the owner thread before resetting the projection. Discard any
  // batch previously taken but not yet applied.
  void close() {
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    queued_.clear();
  }

 private:
  const std::size_t capacity_;
  std::mutex mutex_;
  std::vector<Change> queued_;
  bool closed_ = false;
  bool lost_ = false;
};

}  // namespace rivet
