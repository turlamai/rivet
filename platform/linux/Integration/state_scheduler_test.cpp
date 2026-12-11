#include "../runtime/state_scheduler.hpp"
#include "rivet/state_projection.hpp"

#include <cassert>
#include <thread>

using Relay = rivet::StateEventRelay;

// A private context makes pending-source destruction deterministic without
// shutting down GTK's process-wide default context.
void test_pending_source_cleanup() {
  std::weak_ptr<int> lifetime;
  bool invoked = false;
  {
    auto context = std::unique_ptr<GMainContext, decltype(&g_main_context_unref)>(
        g_main_context_new(), g_main_context_unref);
    auto schedule = rivet::linux_runtime::state_scheduler(context.get());
    auto retained = std::make_shared<int>(42);
    lifetime = retained;
    assert(schedule([retained, &invoked] { invoked = true; }));
    retained.reset();
    assert(!lifetime.expired());
    assert(!invoked);
    // Both scheduler and context go away without dispatching the task.
  }
  assert(lifetime.expired());
  assert(!invoked);
}

void test_callback_exception_boundary() {
  auto context = std::unique_ptr<GMainContext, decltype(&g_main_context_unref)>(
      g_main_context_new(), g_main_context_unref);
  auto schedule = rivet::linux_runtime::state_scheduler(context.get());
  auto retained = std::make_shared<int>(1);
  std::weak_ptr<int> lifetime = retained;
  // GLib warnings are expected for both exception categories.
  g_test_expect_message(nullptr, G_LOG_LEVEL_WARNING, "*Rivet UI callback failed: expected*");
  g_test_expect_message(nullptr, G_LOG_LEVEL_WARNING, "*Rivet UI callback failed with an unknown exception*");
  assert(schedule([retained] { throw std::runtime_error("expected"); }));
  retained.reset();
  assert(schedule([] { throw 7; }));
  unsigned completed = 0;
  assert(schedule([&] { ++completed; }));
  // A bounded number of nonblocking iterations covers both batching and
  // single-source dispatch without hanging if a callback is lost.
  for (unsigned i = 0; i < 3 && completed == 0; ++i)
    assert(g_main_context_iteration(context.get(), FALSE));
  g_test_assert_expected_messages();
  assert(completed == 1 && lifetime.expired());
  assert(!g_main_context_pending(context.get()));
}

int main() {
  test_pending_source_cleanup();
  test_callback_exception_boundary();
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
