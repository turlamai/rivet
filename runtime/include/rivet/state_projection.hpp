#pragma once

#include "rivet/protocol.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace rivet {

// Host-owned projection for WinUI/GTK and other native UI threads.
// All methods must run on the owner thread; marshal transport callbacks
// before calling them. No RPC or UI toolkit dependency.
class StateProjection final {
 public:
  enum class Activity { refreshing, writing };

  class Ticket {
   public:
    Ticket(Ticket const&) = default;
    Ticket& operator=(Ticket const&) = default;

    bool operator==(Ticket const& other) const noexcept {
      return identity_ == other.identity_;
    }

   private:
    friend class StateProjection;
    explicit Ticket(std::string name)
        : name_(std::move(name)), identity_(std::make_shared<int>(0)) {}
    std::string name_;
    std::shared_ptr<int const> identity_;
  };

  StateProjection() = default;
  StateProjection(StateProjection const&) = delete;
  StateProjection& operator=(StateProjection const&) = delete;

  // Return a snapshot: callers cannot retain a reference into mutable storage.
  std::optional<Value> value(std::string const& name) const {
    auto it = values_.find(name);
    if (it == values_.end()) return std::nullopt;
    return it->second;
  }

  std::optional<Activity> activity(std::string const& name) const {
    auto it = active_.find(name);
    if (it == active_.end()) return std::nullopt;
    return it->second.second;
  }

  Ticket begin(std::string name, Activity activity) {
    Ticket ticket(std::move(name));
    pending_.insert_or_assign(ticket.name_, ticket.identity_);
    active_.insert_or_assign(ticket.name_, std::make_pair(ticket.identity_, activity));
    return ticket;
  }

  // Returns true when an authoritative response was accepted, false for
  // superseded/duplicate/foreign tickets. Failure must call abandon instead.
  bool complete(Ticket const& ticket, Value value) {
    auto it = pending_.find(ticket.name_);
    bool accepted = it != pending_.end() && it->second == ticket.identity_;
    if (accepted) {
      values_.insert_or_assign(ticket.name_, std::move(value));
    }
    abandon(ticket);
    return accepted;
  }

  void abandon(Ticket const& ticket) {
    auto it = pending_.find(ticket.name_);
    if (it != pending_.end() && it->second == ticket.identity_)
      pending_.erase(it);
    auto active = active_.find(ticket.name_);
    if (active != active_.end() && active->second.first == ticket.identity_)
      active_.erase(active);
  }

  void apply(std::string name, Value value) {
    values_.insert_or_assign(name, std::move(value));
    pending_.erase(name);
  }

  // The RVT1 state event payload is exactly [name, value].
  bool receive(std::string const& event_name, Value const& payload) {
    if (event_name != "$state") return false;
    auto fields = std::get_if<Value::List>(&payload.data);
    if (!fields || fields->size() != 2) return false;
    auto name = std::get_if<std::string>(&(*fields)[0].data);
    if (!name) return false;
    apply(*name, (*fields)[1]);
    return true;
  }

  // Invalidates outstanding tickets without canceling backend operations.
  void reset() {
    pending_.clear();
    active_.clear();
    values_.clear();
  }

 private:
  using Identity = std::shared_ptr<int const>;
  std::map<std::string, Value> values_;
  std::map<std::string, Identity> pending_;
  std::map<std::string, std::pair<Identity, Activity>> active_;
};

}  // namespace rivet
