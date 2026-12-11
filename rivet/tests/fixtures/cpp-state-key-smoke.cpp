#include "GeneratedBackend.hpp"

#include <cassert>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

int main() {
  using namespace rivet_app;
  rivet::StateProjection store;
  auto counter = state_key_counter();
  assert(!rivet::read_state(store, counter));
  auto ticket = store.begin(counter.name, rivet::StateProjection::Activity::refreshing);
  store.apply(counter.name, counter.encode(42));
  assert(!store.complete(ticket, counter.encode(1)));
  assert(rivet::read_state(store, counter).value() == 42);

  auto access = state_key_access_state();
  store.apply(access.name, access.encode(AccessLevel::owner));
  assert(rivet::read_state(store, access).value() == AccessLevel::owner);
  auto user = state_key_current_user();
  store.apply(user.name, user.encode(MatrixUser{7, "Ada", AccessLevel::editor}));
  auto loaded = rivet::read_state(store, user).value();
  assert(loaded.id == 7 && loaded.name == "Ada" && loaded.access == AccessLevel::editor);

  auto optional = state_key_optional_string_state();
  assert(!rivet::read_state(store, optional));
  store.apply(optional.name, optional.encode(std::nullopt));
  auto empty = rivet::read_state(store, optional);
  assert(empty.has_value() && !empty->has_value());
  store.apply(optional.name, optional.encode(std::string("present")));
  assert(rivet::read_state(store, optional).value().value() == "present");

  auto nested = state_key_nested_list_state();
  std::vector<std::optional<std::string>> items{"first", std::nullopt, "last"};
  store.apply(nested.name, nested.encode(items));
  assert(rivet::read_state(store, nested).value() == items);

  store.apply(access.name, rivet::Value("unknown"));
  bool rejected = false;
  try {
    (void)rivet::read_state(store, access);
  } catch (std::runtime_error const&) {
    rejected = true;
  }
  assert(rejected);
  store.reset();
  assert(!rivet::read_state(store, counter));
  assert(!rivet::read_state(store, user));
}
