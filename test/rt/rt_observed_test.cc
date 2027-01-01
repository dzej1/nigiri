#include "gtest/gtest.h"

#include <chrono>
#include <optional>

#include "nigiri/loader/gtfs/load_timetable.h"
#include "nigiri/loader/load.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

using namespace nigiri;
using namespace nigiri::loader;
using namespace nigiri::rt;
using namespace date;
using namespace std::chrono_literals;

namespace {

// T1: A 10:00 -> B 10:10/10:11 -> C 10:20 (Europe/Berlin, UTC+2 in May).
mem_dir test_files() {
  return mem_dir::read(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
DB,Deutsche Bahn,https://deutschebahn.com,Europe/Berlin

# stops.txt
stop_id,stop_name,stop_desc,stop_lat,stop_lon,stop_url,location_type,parent_station
A,A,,0.0,1.0,,
B,B,,0.1,1.1,,
C,C,,0.2,1.2,,

# calendar_dates.txt
service_id,date,exception_type
S1,20190501,1

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type
R1,DB,RE 1,,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id
R1,S1,T1,RE 1,

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,pickup_type,drop_off_type
T1,10:00:00,10:00:00,A,1,0,0
T1,10:10:00,10:11:00,B,2,0,0
T1,10:20:00,10:20:00,C,3,0,0
)");
}

constexpr auto const kBaseDay = date::sys_days{2019_y / May / 1};

// Local time (Europe/Berlin, UTC+2) -> UTC.
std::chrono::sys_seconds at(std::chrono::seconds const local_time) {
  return std::chrono::sys_seconds{kBaseDay} + local_time - 2h;
}

std::uint64_t to_unix(std::chrono::sys_seconds const t) {
  return static_cast<std::uint64_t>(t.time_since_epoch().count());
}

// A feed with header time `header` and one entity for T1: a TripUpdate with a
// 2 min delay at B (vehicle = false), or a VehiclePosition at B.
transit_realtime::FeedMessage msg(std::chrono::sys_seconds const header,
                                  std::optional<std::chrono::sys_seconds> ts,
                                  bool const vehicle = false,
                                  bool const canceled = false) {
  auto m = transit_realtime::FeedMessage{};
  auto const hdr = m.mutable_header();
  hdr->set_gtfs_realtime_version("2.0");
  hdr->set_incrementality(
      transit_realtime::FeedHeader_Incrementality_FULL_DATASET);
  hdr->set_timestamp(to_unix(header));
  auto const e = m.add_entity();
  e->set_id("1");
  auto const fill = [](transit_realtime::TripDescriptor* td) {
    td->set_trip_id("T1");
    td->set_start_date("20190501");
    td->set_start_time("10:00:00");
  };
  if (vehicle) {
    auto const vp = e->mutable_vehicle();
    fill(vp->mutable_trip());
    vp->mutable_position()->set_latitude(0.1F);
    vp->mutable_position()->set_longitude(1.1F);
    if (ts.has_value()) {
      vp->set_timestamp(to_unix(*ts));
    }
    return m;
  }
  auto const tu = e->mutable_trip_update();
  fill(tu->mutable_trip());
  if (canceled) {
    tu->mutable_trip()->set_schedule_relationship(
        transit_realtime::TripDescriptor_ScheduleRelationship_CANCELED);
  } else {
    auto const stu = tu->add_stop_time_update();
    stu->set_stop_sequence(2);
    stu->mutable_arrival()->set_delay(120);
  }
  if (ts.has_value()) {
    tu->set_timestamp(to_unix(*ts));
  }
  return m;
}

struct fixture {
  fixture()
      : tt_{loader::load(test_files(),
                         {2019_y / March / 25, 2019_y / November / 1})},
        rtt_{rt::create_rt_timetable(tt_, kBaseDay)} {}

  statistics update(transit_realtime::FeedMessage const& m,
                    gtfsrt_options const& opt = {}) {
    return gtfsrt_update_msg(tt_, rtt_, source_idx_t{0}, "tag", m, opt);
  }

  frun fr() const {
    auto td = transit_realtime::TripDescriptor{};
    td.set_trip_id("T1");
    td.set_start_date("20190501");
    td.set_start_time("10:00:00");
    auto const [r, _] =
        rt::gtfsrt_resolve_run(kBaseDay, tt_, &rtt_, source_idx_t{0}, td);
    return frun{tt_, &rtt_, r};
  }

  timetable tt_;
  rt_timetable rtt_;
};

}  // namespace

TEST(rt, observed_unknown_without_real_time) {
  auto f = fixture{};
  EXPECT_FALSE(f.fr().get_observed().has_value());
}

TEST(rt, observed_from_trip_update_timestamp_else_header) {
  auto f = fixture{};
  EXPECT_EQ(
      1, f.update(msg(at(10h + 5min), at(10h + 4min))).total_entities_success_);
  EXPECT_EQ(at(10h + 4min), f.fr().get_observed());

  // without its own timestamp: the header's
  f.update(msg(at(10h + 6min), std::nullopt));
  EXPECT_EQ(at(10h + 6min), f.fr().get_observed());
}

TEST(rt, observed_set_by_cancel_of_a_trip_with_real_time) {
  auto f = fixture{};
  f.update(msg(at(10h + 2min), at(10h + 1min)));
  f.update(msg(at(10h + 5min), at(10h + 3min), false, true));
  EXPECT_TRUE(f.fr().is_cancelled());
  EXPECT_EQ(at(10h + 3min), f.fr().get_observed());
}

TEST(rt, max_age_skips_stale_entities) {
  auto f = fixture{};
  auto const opt = gtfsrt_options{.max_age_ = 5min};

  // 10 min older than the header: skipped, the trip keeps no real-time data
  auto const stale = f.update(msg(at(10h + 15min), at(10h + 5min)), opt);
  EXPECT_EQ(1, stale.stale_);
  EXPECT_EQ(0, stale.total_entities_success_);
  EXPECT_FALSE(f.fr().get_observed().has_value());
  EXPECT_EQ(f.fr()[1].scheduled_time(event_type::kArr),
            f.fr()[1].time(event_type::kArr));

  // 4 min old: applied
  auto const fresh = f.update(msg(at(10h + 15min), at(10h + 11min)), opt);
  EXPECT_EQ(0, fresh.stale_);
  EXPECT_EQ(1, fresh.total_entities_success_);
  EXPECT_EQ(at(10h + 11min), f.fr().get_observed());
  EXPECT_EQ(f.fr()[1].scheduled_time(event_type::kArr) + 2min,
            f.fr()[1].time(event_type::kArr));

  // no limit: the stale one is applied too
  auto const unlimited = f.update(msg(at(10h + 15min), at(10h + 5min)));
  EXPECT_EQ(1, unlimited.total_entities_success_);
  EXPECT_EQ(at(10h + 5min), f.fr().get_observed());
}

TEST(rt, observed_and_max_age_for_vehicle_positions) {
  auto f = fixture{};
  auto const opt =
      gtfsrt_options{.use_vehicle_position_ = true, .max_age_ = 5min};

  EXPECT_EQ(1,
            f.update(msg(at(10h + 20min), at(10h + 10min), true), opt).stale_);
  EXPECT_FALSE(f.fr().get_observed().has_value());

  EXPECT_EQ(1, f.update(msg(at(10h + 13min), at(10h + 12min), true), opt)
                   .total_entities_success_);
  EXPECT_EQ(at(10h + 12min), f.fr().get_observed());
}
