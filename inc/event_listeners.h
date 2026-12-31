// Modified for Cevik. See CEVIK.md.
#ifndef EVENT_LISTENERS_H
#define EVENT_LISTENERS_H

#include <bitset>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

#include "events.h"
#include "listeners/heartbeat.h"

inline auto listeners = std::make_tuple(Heartbeat(&std::cout));

template <typename>
struct listener_names_helper {
};
template <typename... Listeners>
struct listener_names_helper<std::tuple<Listeners...>> {
  constexpr static auto names = std::array<const char*, sizeof...(Listeners)>{{Listeners::cli_key...}};
};
constexpr inline auto listener_names = listener_names_helper<decltype(listeners)>::names;

inline std::bitset<std::tuple_size_v<decltype(listeners)>> listener_activation_map;

inline void init_event_listeners(const std::vector<std::string>& requested_listeners)
{
  listener_activation_map.reset();
  listener_activation_map[0] = true; // heartbeat is always enabled
  for (std::string name : requested_listeners) {
    bool found = false;
    for (size_t i = 0; i < listener_names.size(); i++) {
      if (listener_names[i] == name) {
        listener_activation_map[i] = true;
        found = true;
        break;
      }
    }
    if (!found) {
      std::cout << "WARNING: Listener \"" << name << "\" not found\n";
    }
  }
}

template <Event e, std::size_t Idx, typename... Args>
void handle_listener_event(Args&&... args)
{
  if (listener_activation_map[Idx]) {
    std::get<Idx>(listeners).template handle_event<e>(std::forward<Args>(args)...);
  }
}

template <Event e, typename... Args, std::size_t... Is>
void handle_listener_event(std::index_sequence<Is...>, Args&&... args)
{
  (handle_listener_event<e, Is>(std::forward<Args>(args)...), ...);
}

template <Event e, typename... Args>
void handle_event(Args&&... args)
{
  handle_listener_event<e>(std::make_index_sequence<std::tuple_size_v<decltype(listeners)>>{}, std::forward<Args>(args)...);
}

// If all listeners use only the number of retired instructions, the core may skip idle cycles and does not build a list of the instructions.
template <typename T, typename = void>
struct uses_retire_count_only : std::false_type {
};
template <typename T>
struct uses_retire_count_only<T, std::enable_if_t<T::uses_retire_count_only>> : std::true_type {
};
template <typename>
struct all_use_retire_count_only;
template <typename... L>
struct all_use_retire_count_only<std::tuple<L...>> : std::bool_constant<(uses_retire_count_only<L>::value && ...)> {
};
constexpr inline bool listeners_use_retire_count_only = all_use_retire_count_only<decltype(listeners)>::value;

template <std::size_t... Is>
void handle_retire_count(std::index_sequence<Is...>, uint32_t cpu, uint64_t count, uint64_t cycles)
{
  ((listener_activation_map[Is] ? std::get<Is>(listeners).retire(cpu, count, cycles) : void()), ...);
}

#endif