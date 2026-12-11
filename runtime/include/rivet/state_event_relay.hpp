#pragma once

#include "rivet/state_event_inbox.hpp"

#include <functional>
#include <memory>

namespace rivet {

// Host supplies a nonblocking enqueue operation that schedules exactly one
// asynchronous callback on the UI owner thread when it returns true. False
// means the callback was not queued. Never invoke it inline.
// The relay owns no toolkit objects; queued callbacks use weak ownership.
class StateEventRelay final : public std::enable_shared_from_this<StateEventRelay> {
 public:
  using Task = std::function<void()>;
  using Scheduler = std::function<bool(Task)>;
  using Consumer = std::function<void(StateEventInbox::Batch)>;

  enum class Receipt { ignored, queued, overflow, closed, schedule_failed };

  static std::shared_ptr<StateEventRelay> create(
      Scheduler scheduler, Consumer consumer, std::size_t capacity = 256) {
    if (!scheduler || !consumer)
      throw std::invalid_argument("state relay requires scheduler and consumer");
    return std::shared_ptr<StateEventRelay>(
        new StateEventRelay(std::move(scheduler), std::move(consumer), capacity));
  }

  // Thread-safe producer entry. A schedule failure invalidates the session;
  // the caller must report the failure through an available host error path.
  Receipt receive(std::string const& name, Value const& payload) {
    bool schedule = false;
    StateEventInbox::Receipt result;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (closed_) return Receipt::closed;
      result = inbox_.receive(name, payload);
      if (result == StateEventInbox::Receipt::ignored) return Receipt::ignored;
      if (result == StateEventInbox::Receipt::closed) return Receipt::closed;
      if (!scheduled_) {
        scheduled_ = true;
        schedule = true;
      }
    }
    if (schedule) {
      try {
        auto weak = weak_from_this();
        if (scheduler_([weak] {
              if (auto self = weak.lock()) self->deliver();
            })) return translate(result);
      } catch (...) {
        // Reject a failed enqueue through the same explicit recovery path.
      }
      close();
      return Receipt::schedule_failed;
    }
    return translate(result);
  }

  // Owner-thread teardown, or producer-side enqueue failure. The host must
  // discard a batch already delivered before resetting/replacing its model.
  void close() {
    std::lock_guard<std::mutex> guard(mutex_);
    closed_ = true;
    inbox_.close();
  }

 private:
  StateEventRelay(Scheduler scheduler, Consumer consumer, std::size_t capacity)
      : scheduler_(std::move(scheduler)), consumer_(std::move(consumer)),
        inbox_(capacity) {}

  static Receipt translate(StateEventInbox::Receipt result) {
    return result == StateEventInbox::Receipt::overflow
        ? Receipt::overflow : Receipt::queued;
  }

  void deliver() {
    StateEventInbox::Batch batch;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      scheduled_ = false;
      if (closed_) return;
      batch = inbox_.drain();
      if (batch.overflow) closed_ = true;
    }
    // Never invoke application callbacks while holding a transport lock.
    // Owner-thread callbacks must handle errors without throwing through
    // the toolkit dispatcher. Producers can queue the next batch meanwhile.
    if (batch.overflow || !batch.changes.empty()) {
      try {
        consumer_(std::move(batch));
      } catch (...) {
        close();
        // The host must handle/report consumer errors inside its callback.
      }
    }
  }

  const Scheduler scheduler_;
  const Consumer consumer_;
  StateEventInbox inbox_;
  std::mutex mutex_;
  bool scheduled_ = false;
  bool closed_ = false;
};

}  // namespace rivet
