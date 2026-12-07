#include "rivet/state_event_inbox.hpp"
#include "rivet/state_projection.hpp"

#include <array>
#include <cassert>
#include <thread>

using rivet::StateEventInbox;
using rivet::Value;
using Receipt = StateEventInbox::Receipt;

static Value event(std::string name, std::int64_t value) {
  return Value(Value::List{Value(std::move(name)), Value(value)});
}

int main() {
  StateEventInbox inbox(128);
  assert(inbox.receive("other", Value{}) == Receipt::ignored);
  assert(inbox.receive("$state", Value{}) == Receipt::ignored);
  assert(inbox.receive("$state", Value(Value::List{Value(true), Value{}})) == Receipt::ignored);
  std::array<std::thread, 4> workers;
  for (std::size_t i = 0; i < workers.size(); ++i) {
    workers[i] = std::thread([&, i] {
      auto key = std::to_string(i);
      for (std::int64_t j = 0; j < 32; ++j)
        assert(inbox.receive("$state", event(key, j)) == Receipt::queued);
    });
  }
  for (auto& worker : workers) worker.join();
  auto batch = inbox.drain();
  assert(!batch.overflow && batch.changes.size() == 128);
  std::array<std::int64_t, 4> next{};
  rivet::StateProjection store;
  for (auto& change : batch.changes) {
    auto producer = std::stoul(change.name);
    assert(producer < next.size());
    assert(std::get<std::int64_t>(change.value.data) == next[producer]++);
    store.apply(change.name, std::move(change.value));
  }
  for (std::size_t i = 0; i < next.size(); ++i) {
    assert(next[i] == 32);
    assert(std::get<std::int64_t>(store.value(std::to_string(i))->data) == 31);
  }
  assert(inbox.drain().changes.empty());
  assert(inbox.receive("$state", event("new", 1)) == Receipt::queued);
  inbox.close();
  inbox.close();
  assert(inbox.drain().changes.empty());
  assert(inbox.receive("$state", event("new", 2)) == Receipt::closed);

  StateEventInbox limited(2);
  assert(limited.receive("$state", event("x", 1)) == Receipt::queued);
  assert(limited.receive("$state", event("x", 2)) == Receipt::queued);
  assert(limited.receive("$state", event("x", 3)) == Receipt::overflow);
  assert(limited.receive("$state", event("x", 4)) == Receipt::closed);
  auto lost = limited.drain();
  assert(lost.overflow && lost.changes.empty());
  assert(!limited.drain().overflow);
  assert(limited.receive("$state", event("x", 5)) == Receipt::closed);

  bool rejected = false;
  try { StateEventInbox invalid(0); }
  catch (std::invalid_argument const&) { rejected = true; }
  assert(rejected);
}
