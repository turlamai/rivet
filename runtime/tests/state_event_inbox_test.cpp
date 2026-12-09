#include "rivet/state_event_relay.hpp"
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

static void test_relay() {
  using Relay = rivet::StateEventRelay;
  using R = Relay::Receipt;
  std::vector<Relay::Task> tasks;
  std::vector<std::int64_t> seen;
  unsigned overflows = 0;
  auto schedule = [&](Relay::Task task) {
    tasks.push_back(std::move(task));
    return true;
  };
  auto consume = [&](StateEventInbox::Batch batch) {
    if (batch.overflow) ++overflows;
    for (auto const& change : batch.changes)
      seen.push_back(std::get<std::int64_t>(change.value.data));
  };
  auto run = [&] {
    assert(!tasks.empty());
    auto task = std::move(tasks.front());
    tasks.erase(tasks.begin());
    task();
  };
  auto relay = Relay::create(schedule, consume, 3);
  assert(relay->receive("other", Value{}) == R::ignored);
  assert(tasks.empty());
  assert(relay->receive("$state", event("x", 1)) == R::queued);
  assert(relay->receive("$state", event("x", 2)) == R::queued);
  assert(tasks.size() == 1 && seen.empty());
  run();
  assert((seen == std::vector<std::int64_t>{1, 2}));
  assert(relay->receive("$state", event("x", 3)) == R::queued);
  assert(tasks.size() == 1);
  relay->close();
  run();
  assert(seen.size() == 2);
  assert(relay->receive("$state", event("x", 4)) == R::closed);

  auto limited = Relay::create(schedule, consume, 1);
  assert(limited->receive("$state", event("x", 5)) == R::queued);
  assert(limited->receive("$state", event("x", 6)) == R::overflow);
  assert(tasks.size() == 1);
  run();
  assert(overflows == 1 && seen.size() == 2);
  assert(limited->receive("$state", event("x", 7)) == R::closed);

  auto rejected = Relay::create([](Relay::Task) { return false; }, consume);
  assert(rejected->receive("$state", event("x", 8)) == R::schedule_failed);
  assert(rejected->receive("$state", event("x", 9)) == R::closed);
  auto throwing = Relay::create([](Relay::Task) -> bool {
    throw std::runtime_error("dispatcher unavailable");
  }, consume);
  assert(throwing->receive("$state", event("x", 10)) == R::schedule_failed);
  assert(throwing->receive("$state", event("x", 11)) == R::closed);

  auto destroyed = Relay::create(schedule, consume);
  assert(destroyed->receive("$state", event("x", 12)) == R::queued);
  destroyed.reset();
  run();
  assert(seen.size() == 2);

  auto bad_consumer = Relay::create(schedule, [](StateEventInbox::Batch) {
    throw std::runtime_error("consumer failed");
  });
  assert(bad_consumer->receive("$state", event("x", 13)) == R::queued);
  run();
  assert(bad_consumer->receive("$state", event("x", 14)) == R::closed);
}

int main() {
  test_relay();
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
