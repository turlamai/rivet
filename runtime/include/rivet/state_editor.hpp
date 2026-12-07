#pragma once

#include "rivet/state_key.hpp"

namespace rivet {

// Owner-thread editing model. The host owns the store and must keep it
// alive until the editor is destroyed. RPC submission is explicit.
template<class T>
class StateEditor final {
 public:
  struct Submission {
    StateProjection::Ticket ticket;
    Value payload;
  };

  StateEditor(StateProjection& store, StateKey<T> key, T initial)
      : store_(store), key_(std::move(key)), draft_(initial),
        baseline_(std::move(initial)) {}

  StateEditor(StateEditor const&) = delete;
  StateEditor& operator=(StateEditor const&) = delete;

  T const& draft() const noexcept { return draft_; }
  T const& baseline() const noexcept { return baseline_; }
  bool dirty() const { return !(draft_ == baseline_); }
  bool submitting() const noexcept { return pending_.has_value(); }

  void edit(T value) {
    if (draft_ == value) return;
    auto revision = std::make_shared<int>(0);
    draft_ = std::move(value);
    revision_ = std::move(revision);
  }

  void discard() { edit(baseline_); }

  bool synchronize(bool discard_edits = false) {
    if (submitting()) return false;
    auto value = read_state(store_, key_);
    if (!value) return false;
    bool replace = discard_edits || !dirty();
    baseline_ = *value;
    if (replace) edit(*value);
    return true;
  }

  // Encoding errors leave the editor and projection untouched. The caller
  // passes payload to set_state_async and returns the same ticket on reply.
  Submission begin_submit() {
    if (submitting()) throw std::logic_error("state editor already submitting");
    auto payload = key_.encode(draft_);
    auto ticket = store_.begin(key_.name, StateProjection::Activity::writing);
    pending_.emplace(ticket);
    submitted_revision_ = revision_;
    return {ticket, std::move(payload)};
  }

  // The completion must correspond to the current submission. In particular
  // a delayed callback after failure must not finish a retry.
  bool complete(StateProjection::Ticket const& ticket, Value confirmed) {
    if (!matches(ticket)) return false;
    auto revision = submitted_revision_;
    pending_.reset();
    submitted_revision_.reset();
    try {
      store_.complete(ticket, std::move(confirmed));
      auto current = read_state(store_, key_);
      if (current) {
        baseline_ = *current;
        if (revision_ == revision) edit(*current);
      }
    } catch (...) {
      store_.abandon(ticket);
      throw;
    }
    return true;
  }

  bool fail(StateProjection::Ticket const& ticket) {
    if (!matches(ticket)) return false;
    store_.abandon(ticket);
    pending_.reset();
    submitted_revision_.reset();
    return true;
  }

  ~StateEditor() {
    if (pending_) store_.abandon(*pending_);
  }

 private:
  bool matches(StateProjection::Ticket const& ticket) const {
    return pending_ && *pending_ == ticket;
  }

  StateProjection& store_;
  StateKey<T> key_;
  T draft_;
  T baseline_;
  std::shared_ptr<int> revision_ = std::make_shared<int>(0);
  std::shared_ptr<int> submitted_revision_;
  std::optional<StateProjection::Ticket> pending_;
};

}  // namespace rivet
