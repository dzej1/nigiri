#pragma once

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "utl/enumerate.h"

#include "cista/reflection/comparable.h"

#include "nigiri/loader/gtfs/flat_map.h"
#include "nigiri/loader/gtfs/parse_time.h"
#include "nigiri/loader/gtfs/route.h"
#include "nigiri/loader/gtfs/services.h"
#include "nigiri/loader/gtfs/shape.h"
#include "nigiri/loader/gtfs/stop.h"
#include "nigiri/loader/gtfs/translations.h"
#include "nigiri/loader/import_context.h"
#include "nigiri/timetable.h"
#include "nigiri/types.h"

namespace nigiri::loader::gtfs {

struct trip;

using gtfs_trip_idx_t = cista::strong<std::uint32_t, struct _gtfs_trip_idx>;

struct trip_data;

static auto const kSingleTripTransportationAllowed = bitvec{"1"};
static auto const kSingleTripTransportationNotAllowed = bitvec{"0"};

struct block {
  std::vector<std::pair<basic_string<gtfs_trip_idx_t>, bitfield>> rule_services(
      trip_data&);

  std::vector<gtfs_trip_idx_t> trips_;
};

using stop_seq_t = basic_string<stop::value_type>;

struct frequency {
  unsigned number_of_iterations() const {
    return static_cast<unsigned>((end_time_ - start_time_) / headway_);
  }
  minutes_after_midnight_t get_iteration_start_time(
      unsigned const iteration) const {
    return start_time_ + iteration * headway_;
  }
  friend bool operator==(frequency const&, frequency const&) = default;
  minutes_after_midnight_t start_time_{0U};
  minutes_after_midnight_t end_time_{0U};
  duration_t headway_{0U};
  enum class schedule_relationship : std::uint8_t {
    kScheduled,
    kUnscheduled
  } schedule_relationship_;
};

struct stop_events {
  minutes_after_midnight_t arr_{kInterpolate}, dep_{kInterpolate};
};

struct stop_time_window {
  booking_rule_idx_t pickup_booking_rule_{booking_rule_idx_t::invalid()};
  booking_rule_idx_t drop_off_booking_rule_{booking_rule_idx_t::invalid()};
  minutes_after_midnight_t start_, end_;
};

struct trip {
  trip(route_id_idx_t,
       bitfield const*,
       block*,
       std::string id,
       translation_idx_t headsign,
       translation_idx_t short_name,
       direction_id_t,
       shape_idx_t,
       std::array<bool, kNumRouteFlags> flags,
       std::string ticketing_trip_id,
       bool ticketing_unavailable);

  trip(trip&&) = default;
  trip& operator=(trip&&) = default;

  trip(trip const&) = delete;
  trip& operator=(trip const&) = delete;

  ~trip() = default;

  void print_stop_times(std::ostream&,
                        timetable const&,
                        unsigned indent = 0) const;

  std::string display_name() const;

  bool has_seated_transfers() const;

  route_id_idx_t route_{route_id_idx_t::invalid()};
  bitfield const* service_{nullptr};
  block* block_{nullptr};
  std::string id_;
  translation_idx_t headsign_;
  direction_id_t direction_id_{direction_id_t::invalid()};
  translation_idx_t short_name_;
  shape_idx_t shape_idx_;

  stop_seq_t stop_seq_;
  std::vector<std::uint16_t> seq_numbers_;
  std::vector<stop_events> event_times_;
  std::vector<translation_idx_t> stop_headsigns_;
  std::vector<double> distance_traveled_;

  std::vector<flex_stop_t> flex_stops_;
  std::vector<stop_time_window> flex_time_windows_;

  std::vector<gtfs_trip_idx_t> seated_out_, seated_in_;

  std::optional<std::vector<frequency>> frequency_;
  bool requires_interpolation_{false};
  bool requires_sorting_{false};
  std::array<bool, kNumRouteFlags> flags_{false, false, false, true};
  std::uint32_t from_line_{0U}, to_line_{0U};

  // GTFS extension (MBTA): trips.txt `trip_route_type` overrides the
  // route-level clasz for this trip (e.g. rail route, replacement-bus trip).
  std::optional<clasz> clasz_{};

  std::string ticketing_trip_id_;
  bool ticketing_unavailable_{false};
  std::vector<bool> stop_ticketing_unavailable_;

  // stop_times.txt `bikes_allowed` (extension, 0-5) per stop, empty if the
  // trip has no value. Cleared by resolve_stop_bikes_allowed().
  std::vector<std::uint8_t> stop_bikes_allowed_;

  // Resolved by resolve_stop_bikes_allowed():
  // bike carriage per section (stop i -> i+1), empty = flags_[kBikesAllowed]
  std::vector<bool> bike_sections_;
  // kBikeBoardAllowed / kBikeAlightAllowed per stop,
  // empty = follows bike_sections_ (see bike_stop_rules_from_sections)
  basic_string<std::uint8_t> bike_stop_rules_;

  trip_idx_t trip_idx_{trip_idx_t::invalid()};
};

// Bike rules implied by the sections alone: board at i if section i allows
// bikes, alight at i if section i-1 does. `section(i)` for i in [0, n-1).
template <typename SectionFn>
std::uint8_t bike_stop_rule_from_sections(SectionFn&& section,
                                          std::size_t const i,
                                          std::size_t const n) {
  return static_cast<std::uint8_t>(
      (i + 1U < n && section(i) ? kBikeBoardAllowed : 0U) |
      (i != 0U && section(i - 1U) ? kBikeAlightAllowed : 0U));
}

// Drops what the sections already forbid (boarding into a section without
// bikes, alighting from one) from `rules`. Returns true if the remaining rules
// equal the ones implied by the sections (-> no per-stop rules needed).
template <typename SectionFn>
bool normalize_bike_stop_rules(SectionFn&& section,
                               basic_string<std::uint8_t>& rules) {
  auto const n = rules.size();
  auto trivial = true;
  for (auto i = 0U; i != n; ++i) {
    auto const implied = bike_stop_rule_from_sections(section, i, n);
    rules[i] = static_cast<std::uint8_t>(rules[i] & implied);
    trivial &= rules[i] == implied;
  }
  return trivial;
}

// Resolves stop_bikes_allowed_ (stop_times.txt `bikes_allowed`) against the
// trip's bike flag into bike_sections_ / bike_stop_rules_. Values:
// 0/empty = trip flag (1 if allowed, else 2), 1 = allowed,
// 2 = not allowed (may still alight here coming from an allowed section),
// 3 = stay on board only, 4 = board or stay, 5 = alight or stay.
// An explicit per-stop value overrides the trip flag. Uniform results collapse
// into flags_[kBikesAllowed].
void resolve_stop_bikes_allowed(trip&);

struct trip_data {
  trip const& get(gtfs_trip_idx_t const idx) const { return data_[idx]; }
  trip& get(gtfs_trip_idx_t const idx) { return data_[idx]; }
  trip const& get(std::string_view id) const { return data_[trips_.at(id)]; }
  trip& get(std::string_view id) { return data_[trips_.at(id)]; }

  hash_map<std::string, gtfs_trip_idx_t> trips_;
  hash_map<std::string, std::unique_ptr<block>> blocks_;
  vector_map<gtfs_trip_idx_t, trip> data_;
  hash_set<pair<gtfs_trip_idx_t, gtfs_trip_idx_t>> no_stay_seated_;
};

enum class interpolate_result { kOk, kErrorLastMissing, kErrorFirstMissing };

interpolate_result interpolate(std::vector<stop_events>&);

trip_data read_trips(
    source_idx_t,
    source_file_idx_t,
    timetable&,
    import_context&,
    translator&,
    route_map_t const&,
    traffic_days_t const&,
    shape_loader_state const&,
    std::string_view file_content,
    std::array<bool, kNumClasses> const& bikes_allowed_default,
    std::array<bool, kNumClasses> const& cars_allowed_default,
    std::array<bool, kNumClasses> const& reservation_not_required_default,
    script_runner const& = script_runner{});

void read_frequencies(trip_data&, std::string_view);

}  // namespace nigiri::loader::gtfs
