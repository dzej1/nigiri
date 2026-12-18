#pragma once

#include <compare>

#include "cista/cuda_check.h"

#include "nigiri/types.h"

namespace nigiri {

struct stop {
  using value_type = location_idx_t::value_t;

  CISTA_CUDA_COMPAT stop(location_idx_t::value_t const val) {
    std::memcpy(this, &val, sizeof(value_type));
  }

  constexpr stop(location_idx_t const location,
                 bool const in_allowed,
                 bool const out_allowed,
                 bool const in_allowed_wheelchair,
                 bool const out_allowed_wheelchair)
      : location_{location},
        in_allowed_{in_allowed ? 1U : 0U},
        out_allowed_{out_allowed ? 1U : 0U},
        in_allowed_wheelchair_{in_allowed_wheelchair ? 1U : 0U},
        out_allowed_wheelchair_{out_allowed_wheelchair ? 1U : 0U} {}

  constexpr location_idx_t location_idx() const {
    return location_idx_t{location_};
  }

  constexpr stop with_location(location_idx_t const l) const {
    return stop{l, in_allowed(), out_allowed(), in_allowed_wheelchair(),
                out_allowed_wheelchair()};
  }
  constexpr bool in_allowed_wheelchair() const {
    return in_allowed_wheelchair_ != 0U;
  }
  constexpr bool out_allowed_wheelchair() const {
    return out_allowed_wheelchair_ != 0U;
  }
  constexpr bool in_allowed() const { return in_allowed_ != 0U; }
  constexpr bool out_allowed() const { return out_allowed_ != 0U; }
  constexpr bool is_cancelled() const {
    return !in_allowed() && !out_allowed();
  }

  constexpr bool in_allowed(profile_idx_t const p) const {
    return p == kWheelchairProfile ? in_allowed_wheelchair() : in_allowed();
  }
  constexpr bool out_allowed(profile_idx_t const p) const {
    return p == kWheelchairProfile ? out_allowed_wheelchair() : out_allowed();
  }

  template <direction SearchDir>
  constexpr bool can_start(bool const is_wheelchair) const {
    if constexpr (SearchDir == direction::kForward) {
      return is_wheelchair ? in_allowed_wheelchair() : in_allowed();
    } else {
      return is_wheelchair ? out_allowed_wheelchair() : out_allowed();
    }
  }

  template <direction SearchDir>
  constexpr bool can_finish(bool const is_wheelchair) const {
    if constexpr (SearchDir == direction::kForward) {
      return is_wheelchair ? out_allowed_wheelchair() : out_allowed();
    } else {
      return is_wheelchair ? in_allowed_wheelchair() : in_allowed();
    }
  }

  friend std::ostream& operator<<(std::ostream& out, stop const& s) {
    return out << "[out=" << s.out_allowed() << ", in=" << s.in_allowed()
               << ", wout=" << s.out_allowed_wheelchair()
               << ", win=" << s.in_allowed_wheelchair() << "]";
  }

  cista::hash_t hash() const {
    return cista::hash_combine(cista::BASE_HASH, value());
  }

  location_idx_t::value_t value() const {
    return *reinterpret_cast<location_idx_t::value_t const*>(this);
  }

  friend auto operator<=>(stop const&, stop const&) = default;

  location_idx_t::value_t location_ : 28;
  location_idx_t::value_t in_allowed_ : 1;
  location_idx_t::value_t out_allowed_ : 1;
  location_idx_t::value_t in_allowed_wheelchair_ : 1;
  location_idx_t::value_t out_allowed_wheelchair_ : 1;
};

static_assert(sizeof(stop) == sizeof(location_idx_t));

// Boarding (in) / alighting (out) with a bike at one stop of a route with
// per-stop bike rules (timetable::route_bike_stop_rules_). Bike carriage on
// the sections (route_flags_*[kBikesAllowed]) is checked separately.
struct bike_stop_rule {
  template <direction SearchDir>
  constexpr bool can_start() const {
    return SearchDir == direction::kForward ? in_allowed_ : out_allowed_;
  }

  template <direction SearchDir>
  constexpr bool can_finish() const {
    return SearchDir == direction::kForward ? out_allowed_ : in_allowed_;
  }

  friend constexpr bool operator==(bike_stop_rule const&,
                                   bike_stop_rule const&) = default;

  friend std::ostream& operator<<(std::ostream& out, bike_stop_rule const& r) {
    return out << "[in=" << r.in_allowed_ << ", out=" << r.out_allowed_
               << "]";
  }

  bool in_allowed_{true};
  bool out_allowed_{true};
};

// Rule at stop i of a route / rt transport. Without per-stop rules (empty),
// only the sections decide: boarding and alighting are not restricted.
template <typename Rules>
constexpr bike_stop_rule get_bike_stop_rule(Rules const& rules,
                                            stop_idx_t const i) {
  return rules.empty() ? bike_stop_rule{} : rules[i];
}

}  // namespace nigiri
