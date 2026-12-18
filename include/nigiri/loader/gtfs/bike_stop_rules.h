#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "nigiri/loader/gtfs/trip.h"

// Per-stop bike rules from stop_times.txt `bikes_allowed`
// (see stop_bikes_allowed): resolved per trip into bike carriage per section
// and boarding/alighting rules per stop (timetable::route_bike_stop_rules_).

namespace nigiri::loader::gtfs {

// Values outside 0-5 are treated as 0 (trip value).
stop_bikes_allowed parse_stop_bikes_allowed(std::uint8_t);

// Resolves t.stop_bikes_allowed_ against t.flags_[kBikesAllowed] (the trip
// value incl. defaults and script changes, overridden by explicit per-stop
// values) into t.bike_sections_ and t.bike_stop_rules_. Uniform sections
// collapse into t.flags_[kBikesAllowed], rules implied by the sections are
// dropped. Clears t.stop_bikes_allowed_.
void resolve_bike_stop_rules(trip& t);

// Bike carriage on section i (stop i -> i+1) of the trip.
bool bike_section(trip const&, unsigned section);

// Per-stop rules of the trip chain `trips` (block_id / stay seated) given the
// chain's bike sections. At a joint, alighting follows the arriving trip and
// boarding the departing one. `out` is empty if the sections imply all rules.
void merge_bike_stop_rules(trip_data const&,
                           std::span<gtfs_trip_idx_t const> trips,
                           bitvec const& sections,
                           std::vector<bike_stop_rule>& out);

}  // namespace nigiri::loader::gtfs
