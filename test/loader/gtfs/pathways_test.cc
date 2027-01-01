#include "gtest/gtest.h"

#include <algorithm>

#include "nigiri/loader/gtfs/pathways.h"
#include "nigiri/loader/load.h"
#include "nigiri/station_access.h"
#include "nigiri/timetable.h"

using namespace nigiri;
using namespace nigiri::loader::gtfs;
using namespace date;
using namespace std::string_view_literals;

namespace {

// Station S: entrance E (level 0), node N (level -1), platform P1 (level -2,
// reached via its boarding area B1) and platform P2 (level -2).
//   E <-> N   stairs, 20 steps, untimed (13 s: one level)
//   E <-> N   elevator, 50 s
//   N  -> B1  escalator, 120 s (down only)
//   B1  -> N  stairs, 40 s (up only)
//   N <-> P2  elevator, untimed (30 s + 5 s for one level)
constexpr auto const kFeed = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
A,A,https://example.com,Europe/Prague

# levels.txt
level_id,level_index,level_name
L0,0,street
L1,-1,hall
L2,-2,platforms

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,location_type,parent_station,level_id
S,Station,50.0,14.0,1,,
P1,Station,50.0,14.0,0,S,L2
P2,Station,50.0003,14.0,0,S,L2
B1,Station track 1,50.0,14.0,4,P1,L2
E,Entrance,50.001,14.0,2,S,L0
N,,50.001,14.0,3,S,L1

# pathways.txt
pathway_id,from_stop_id,to_stop_id,pathway_mode,is_bidirectional,length,traversal_time,stair_count
W1,E,N,2,1,,,20
W2,E,N,5,1,,50,
W3,N,B1,4,0,,120,
W4,B1,N,2,0,,40,
W5,N,P2,5,1,,,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,pickup_type,drop_off_type

# calendar_dates.txt
service_id,date,exception_type
)"sv;

timetable load(bool const pathways) {
  return loader::load(
      {{loader::mem_dir::read(kFeed),
        {.pathways_ = pathways, .default_tz_ = "Europe/Prague"}}},
      {2024_y / March / 1, 2024_y / March / 2});
}

location_idx_t lidx(timetable const& tt, std::string_view const id) {
  return tt.locations_.location_id_to_idx_.at({id, source_idx_t{0U}});
}

std::optional<duration_t> footpath_duration(timetable const& tt,
                                            std::string_view const from,
                                            std::string_view const to) {
  for (auto const fp :
       tt.locations_.footpaths_out_[kDefaultProfile][lidx(tt, from)]) {
    if (fp.target() == lidx(tt, to)) {
      return fp.duration();
    }
  }
  return std::nullopt;
}

}  // namespace

TEST(gtfs, pathway_duration_defaults) {
  // walkway: 1.2 m/s
  EXPECT_EQ(50U, pathway_duration(station_access::kWalkway, 60.0, {}, {}));
  // stairs: 0.6 m/s, at least 0.6 s per step and 13 s per level
  EXPECT_EQ(100U, pathway_duration(station_access::kStairs, 60.0, {}, {}));
  EXPECT_EQ(24U, pathway_duration(station_access::kStairs, 0.0, -40, 1.0F));
  EXPECT_EQ(26U, pathway_duration(station_access::kStairs, 0.0, {}, 2.0F));
  // escalator: 0.5 m/s
  EXPECT_EQ(150U, pathway_duration(station_access::kEscalator, 75.0, {}, {}));
  // elevator: 30 s + 5 s per level
  EXPECT_EQ(45U, pathway_duration(station_access::kElevator, 0.0, {}, 3.0F));
  EXPECT_EQ(35U, pathway_duration(station_access::kElevator, 10.0, {}, {}));
  // gates: 5 s
  EXPECT_EQ(5U, pathway_duration(station_access::kFareGate, 0.0, {}, {}));
}

TEST(gtfs, pathways_station_access) {
  auto const tt = load(true);

  EXPECT_TRUE(tt.locations_.get_station_access(lidx(tt, "S")).empty());

  auto const p1 = tt.locations_.get_station_access(lidx(tt, "P1"));
  ASSERT_EQ(1U, p1.size());
  EXPECT_NEAR(50.001, p1[0].entrance_pos_.lat(), 1e-6);
  EXPECT_EQ(0.0F, p1[0].entrance_level_);
  EXPECT_EQ(-2.0F, p1[0].platform_level_);
  EXPECT_EQ(13U + 120U, p1[0].foot_in_);  // stairs + escalator
  EXPECT_EQ(40U + 13U, p1[0].foot_out_);  // stairs + stairs
  EXPECT_TRUE(p1[0].has_mode(true, station_access::kEscalator));
  EXPECT_TRUE(p1[0].has_mode(true, station_access::kStairs));
  EXPECT_FALSE(p1[0].has_mode(true, station_access::kElevator));
  // no step-free path to P1
  EXPECT_EQ(station_access::kNoPath, p1[0].wheelchair_in_);
  EXPECT_EQ(station_access::kNoPath, p1[0].wheelchair_out_);

  auto const p2 = tt.locations_.get_station_access(lidx(tt, "P2"));
  ASSERT_EQ(1U, p2.size());
  EXPECT_EQ(13U + 35U, p2[0].duration(false, true));
  EXPECT_EQ(13U + 35U, p2[0].duration(false, false));
  EXPECT_EQ(50U + 35U, p2[0].duration(true, true));
  EXPECT_EQ(50U + 35U, p2[0].duration(true, false));
}

TEST(gtfs, pathways_platform_footpaths) {
  auto const with = load(true);
  // P1 -> P2: stairs 40 s + elevator 35 s = 2 min (= transfer time)
  EXPECT_EQ(duration_t{2}, footpath_duration(with, "P1", "P2"));
  // P2 -> P1: elevator 35 s + escalator 120 s = 3 min
  EXPECT_EQ(duration_t{3}, footpath_duration(with, "P2", "P1"));

  // Without pathways: beelines (33 m -> 2 min), no station access.
  auto const without = load(false);
  EXPECT_EQ(duration_t{2}, footpath_duration(without, "P2", "P1"));
  EXPECT_TRUE(
      without.locations_.get_station_access(lidx(without, "P1")).empty());
}
