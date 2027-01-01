#pragma once

#ifdef NO_DATA
#undef NO_DATA
#endif
#include "gtfsrt/gtfs-realtime.pb.h"

#include <functional>

#include "date/date.h"

#include "nigiri/rt/vehicle_amenities.h"
#include "nigiri/types.h"

namespace nigiri {
struct rt_timetable;
struct timetable;
}  // namespace nigiri

namespace nigiri::rt {

struct statistics {
  friend std::ostream& operator<<(std::ostream& out, statistics const& s);

  bool parser_error_{false};
  bool no_header_{false};
  int total_entities_{0};
  int total_entities_success_{0};
  int total_entities_fail_{0};
  int total_alerts_{0};
  int total_vehicles_{0};
  int alert_total_informed_entities_{0};
  int alert_total_resolve_success_{0};
  int alert_trip_not_found_{0};
  int alert_empty_selector_{0};
  int alert_stop_not_found_{0};
  int alert_direction_without_route_{0};
  int alert_route_id_not_found_{0};
  int alert_agency_id_not_found_{0};
  int alert_invalid_route_type_{0};
  int unsupported_deleted_{0};
  int unsupported_no_trip_id_{0};
  int no_vehicle_position_{0};
  int vehicle_position_without_position_{0};
  int vehicle_position_without_trip_{0};
  int vehicle_position_trip_without_trip_id_{0};
  int vehicle_position_position_not_at_stop_{0};
  int no_trip_update_{0};
  int trip_update_without_trip_{0};
  int trip_resolve_error_{0};
  int unsupported_schedule_relationship_{0};
  int vehicle_amenities_parsed_{0};
  int vehicle_amenities_parse_error_{0};
  int stale_{0};  // entities older than gtfsrt_options::max_age_, skipped
  date::sys_seconds feed_timestamp_{};
};

// Reads amenities from a feed-specific extension of the VehicleDescriptor.
// Returns an empty `vehicle_amenities` if the descriptor contains none.
using vehicle_amenities_fn = std::function<vehicle_amenities(
    transit_realtime::VehicleDescriptor const&)>;

struct gtfsrt_options {
  bool use_vehicle_position_{false};

  // Apply VehicleDescriptor.wheelchair_accessible to the RT transport
  // (changes wheelchair routing). Disable for feeds with unreliable values.
  bool apply_wheelchair_accessible_{true};

  vehicle_amenities_fn parse_vehicle_amenities_{};

  // Skip TripUpdates and VehiclePositions whose timestamp is more than this
  // before the feed header's (a vehicle the feed still lists long after it
  // last reported). Zero: no limit. Entities without a timestamp count as
  // observed at the header's time.
  std::chrono::seconds max_age_{0};
};

statistics gtfsrt_update_msg(timetable const&,
                             rt_timetable&,
                             source_idx_t const,
                             std::string_view tag,
                             transit_realtime::FeedMessage const&,
                             gtfsrt_options const& = {});

statistics gtfsrt_update_buf(timetable const&,
                             rt_timetable&,
                             source_idx_t const,
                             std::string_view tag,
                             std::string_view protobuf,
                             transit_realtime::FeedMessage&,
                             gtfsrt_options const& = {});

statistics gtfsrt_update_buf(timetable const&,
                             rt_timetable&,
                             source_idx_t const,
                             std::string_view tag,
                             std::string_view protobuf,
                             gtfsrt_options const& = {});

}  // namespace nigiri::rt
