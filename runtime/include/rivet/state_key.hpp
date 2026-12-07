#pragma once

#include "rivet/state_projection.hpp"

#include <functional>
#include <stdexcept>
#include <type_traits>

namespace rivet {

// Codecs are explicit for application records and enums. Primitive codecs
// use the exact RVT1 alternatives; no implicit numeric/string conversions.
template<class T>
struct StateKey {
  std::string name;
  std::function<Value(T const&)> encode;
  std::function<T(Value const&)> decode;
};

template<class T>
StateKey<T> primitive_state_key(std::string name) {
  static_assert(std::is_same_v<T, bool> || std::is_same_v<T, std::int64_t> ||
                std::is_same_v<T, std::string> || std::is_same_v<T, Bytes> ||
                std::is_same_v<T, Value>, "unsupported primitive state type");
  auto label = name;
  return {
    std::move(name),
    [](T const& v) -> Value { return Value(v); },
    [label = std::move(label)](Value const& v) -> T {
      if constexpr (std::is_same_v<T, Value>) {
        return v;
      } else {
        auto p = std::get_if<T>(&v.data);
        if (!p) throw std::invalid_argument("state codec mismatch: " + label);
        return *p;
      }
    }
  };
}

template<class T>
StateKey<std::vector<T>> list_state_key(StateKey<T> element) {
  return {
    element.name,
    [element](std::vector<T> const& values) {
      Value::List result;
      result.reserve(values.size());
      for (auto const& value : values) result.push_back(element.encode(value));
      return Value(std::move(result));
    },
    [element](Value const& raw) {
      auto list = std::get_if<Value::List>(&raw.data);
      if (!list) throw std::invalid_argument("expected state list: " + element.name);
      std::vector<T> result;
      result.reserve(list->size());
      for (auto const& value : *list) result.push_back(element.decode(value));
      return result;
    }
  };
}

template<class T>
StateKey<std::optional<T>> optional_state_key(StateKey<T> inner) {
  return {
    inner.name,
    [inner](std::optional<T> const& value) {
      return value ? inner.encode(*value) : Value{};
    },
    [inner](Value const& raw) -> std::optional<T> {
      if (std::holds_alternative<std::monostate>(raw.data)) return std::nullopt;
      return std::optional<T>(std::in_place, inner.decode(raw));
    }
  };
}

// Outer optional means loaded; an optional-valued key retains an independent
// inner optional. Incompatible loaded values throw rather than appear absent.
template<class T>
std::optional<T> read_state(StateProjection const& store, StateKey<T> const& key) {
  auto raw = store.value(key.name);
  if (!raw) return std::nullopt;
  return std::optional<T>(std::in_place, key.decode(*raw));
}

}  // namespace rivet
