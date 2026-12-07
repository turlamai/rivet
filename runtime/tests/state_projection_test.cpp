#include "rivet/state_key.hpp"

#include <cassert>
#include <cstdint>
#include <variant>

using rivet::StateProjection;
using rivet::Value;
using Activity = StateProjection::Activity;

int main() {
  StateProjection store;
  auto number = [](std::int64_t n) { return Value(n); };
  auto count = [&] { return std::get<std::int64_t>(store.value("count").value().data); };
  assert(!store.value("count"));
  auto read = store.begin("count", Activity::refreshing);
  auto write = store.begin("count", Activity::writing);
  assert(store.activity("count") == Activity::writing);
  assert(!store.complete(read, number(1)));
  assert(store.activity("count") == Activity::writing);
  assert(store.receive("$state", Value(Value::List{Value("count"), number(4)})));
  assert(store.activity("count") == Activity::writing);
  assert(!store.complete(write, number(3)));
  assert(count() == 4);
  assert(!store.activity("count"));
  assert(!store.complete(write, number(99)));
  assert(!store.receive("other", Value{}));
  assert(!store.receive("$state", Value(Value::List{number(1), number(2)})));
  assert(!store.receive("$state", Value(Value::List{Value("count")})));
  auto stale = store.begin("count", Activity::refreshing);
  auto other = store.begin("other", Activity::writing);
  assert(store.complete(other, Value{}));
  assert(store.value("other").has_value());
  assert(std::holds_alternative<std::monostate>(store.value("other")->data));
  store.reset();
  auto fresh = store.begin("count", Activity::refreshing);
  assert(!store.complete(stale, number(5)));
  assert(store.activity("count") == Activity::refreshing);
  StateProjection foreign;
  auto foreign_ticket = foreign.begin("count", Activity::refreshing);
  assert(!store.complete(foreign_ticket, number(6)));
  assert(store.complete(fresh, number(7)));
  assert(count() == 7);
  auto failed = store.begin("count", Activity::writing);
  store.abandon(failed);
  assert(!store.activity("count"));
  assert(!store.complete(failed, number(8)));
  assert(count() == 7);

  auto key = rivet::primitive_state_key<std::int64_t>("count");
  assert(rivet::read_state(store, key) == 7);
  auto optional = rivet::optional_state_key(key);
  store.reset();
  assert(!rivet::read_state(store, optional));
  store.apply("count", Value{});
  auto loaded_null = rivet::read_state(store, optional);
  assert(loaded_null.has_value() && !loaded_null->has_value());
  store.apply("count", optional.encode(std::optional<std::int64_t>(9)));
  assert(rivet::read_state(store, optional).value().value() == 9);
  auto list = rivet::list_state_key(key);
  std::vector<std::int64_t> samples{1, 2, 3};
  store.apply("count", list.encode(samples));
  assert(rivet::read_state(store, list).value() == samples);
  bool rejected = false;
  try { (void)rivet::read_state(store, key); }
  catch (std::invalid_argument const&) { rejected = true; }
  assert(rejected);
  auto flags = rivet::list_state_key(rivet::primitive_state_key<bool>("flags"));
  std::vector<bool> bits{false, true};
  assert(flags.decode(flags.encode(bits)) == bits);
  auto bytes = rivet::primitive_state_key<rivet::Bytes>("bytes");
  assert(bytes.decode(bytes.encode({0, 255})) == rivet::Bytes({0, 255}));
  auto raw = rivet::primitive_state_key<Value>("raw");
  assert(std::get<std::string>(raw.decode(raw.encode(Value("text"))).data) == "text");
}

