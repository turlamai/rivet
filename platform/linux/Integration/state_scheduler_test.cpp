#include "../runtime/state_scheduler.hpp"
#include "rivet/state_projection.hpp"

#include <cassert>
#include <thread>

using Relay = rivet::StateEventRelay;

int main() {
  auto context = std::unique_ptr<GMainContext, decltype(&g_main_context_unref)>(
      g_main_context_new(), g_main_context_unref);
  auto owner = std::this_thread::get_id();
  rivet::StateProjection store;
  unsigned deliveries = 0;
  auto relay = Relay::create(rivet::linux_runtime::state_scheduler(context.get()),
      [&](rivet::StateEventInbox::Batch batch) {
        assert(std::this_thread::get_id() == owner);
        assert(g_main_context_is_owner(context.get()));
        assert(!batch.overflow);
        ++deliveries;
        for (auto& change : batch.changes)
          store.apply(std::move(change.name), std::move(change.value));
      });
  auto send = [&](std::int64_t n) {
    return relay->receive("$state", rivet::Value(rivet::Value::List{
        rivet::Value("counter"), rivet::Value(n)}));
  };
  // Even if the caller already owns the context, delivery must be deferred.
  assert(g_main_context_acquire(context.get()));
  assert(send(1) == Relay::Receipt::queued);
  assert(deliveries == 0);
  g_main_context_release(context.get());
  std::thread producer([&] {
    assert(send(2) == Relay::Receipt::queued);
    assert(send(3) == Relay::Receipt::queued);
  });
  producer.join();
  assert(deliveries == 0);
  assert(g_main_context_iteration(context.get(), FALSE));
  assert(deliveries == 1);
  assert(std::get<std::int64_t>(store.value("counter")->data) == 3);
  assert(send(4) == Relay::Receipt::queued);
  relay->close();
  store.reset();
  assert(g_main_context_iteration(context.get(), FALSE));
  assert(deliveries == 1 && !store.value("counter"));
}
