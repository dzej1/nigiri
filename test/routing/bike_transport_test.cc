
#include "gtest/gtest.h"

#include "utl/erase_if.h"
#include "utl/to_vec.h"

#include "nigiri/loader/gtfs/agency.h"
#include "nigiri/loader/gtfs/calendar.h"
#include "nigiri/loader/gtfs/calendar_date.h"
#include "nigiri/loader/gtfs/files.h"
#include "nigiri/loader/gtfs/local_to_utc.h"
#include "nigiri/loader/gtfs/noon_offsets.h"
#include "nigiri/loader/load.h"

#include "nigiri/routing/direct.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "../raptor_search.h"
#include "../rt/util.h"

using namespace nigiri;
using namespace date;
using namespace std::chrono_literals;
using namespace std::string_view_literals;
using nigiri::test::raptor_search;

namespace {

// Timetable 1:
// Bikes allowed in T1, T3, T4, T6, not allowed in T0, T2, T5
// Connections with bikes allowed are slower
// A -> C: 10:00 - 10:20 | T0 (no bikes)
//         10:00 - 10:30 | T1 (bikes allowed)
//         11:00 - 11:30 | T2 (no bikes)
//         20:00 - 20:30 | T1b (bikes allowed, route of T1: the forbidden
//                         transfer TZ -> T1b at A splits it, TZ -> T1 stays
//                         allowed; the split route has to keep the bike flag)
// C -> D: 10:35 - 10:40 | T3 (bikes allowed)
//         10:45 - 10:50 | T4 (bikes allowed)
// A -> D: 10:00 - 10:40 | T0, T3 (no bikes in T0)
//         10:00 - 10:40 | T1, T3 (bikes allowed)
// A -> F: 10:00 - 10:55 | T0, T3, T5 (no bikes in T0, T5)
//         10:00 - 11:05 | T1, T4, T6 (bikes allowed)
constexpr auto const test_files_1 = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
DB,Deutsche Bahn,https://deutschebahn.com,Europe/Berlin

# stops.txt
stop_id,stop_name,stop_desc,stop_lat,stop_lon,stop_url,location_type,parent_station
A,A,,0.0,1.0,,
B,B,,2.0,3.0,,
C,C,,4.0,5.0,,
D,D,,6.0,7.0,,
E,E,,8.0,9.0,,
F,F,,10.0,11.0,,
Z,Z,,-5.0,-5.0,,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type
R0,DB,0,,,3
R1,DB,1,,,3
R2,DB,2,,,3
R3,DB,3,,,3
R4,DB,4,,,3
R5,DB,5,,,3
R9,DB,9,,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id,bikes_allowed
R0,S1,T0,,,2
R1,S1,T1,,,1
R1,S1,T2,,,2
R2,S1,T3,,1,1
R2,S1,T4,,1,1
R3,S1,T5,,1,2
R3,S1,T6,,1,1
R1,S1,T1b,,,1
R9,S1,TZ,,,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T0,10:00:00,10:00:00,A,0
T0,10:10:00,10:10:00,B,1
T0,10:20:00,10:20:00,C,1
T1,10:00:00,10:00:00,A,0
T1,10:15:00,10:15:00,B,1
T1,10:30:00,10:30:00,C,1
T2,11:00:00,11:00:00,A,0
T2,11:15:00,11:15:00,B,1
T2,11:30:00,11:30:00,C,1
T3,10:35:00,10:35:00,C,0
T3,10:40:00,10:40:00,D,1
T4,10:45:00,10:45:00,C,0
T4,10:50:00,10:50:00,D,1
T5,10:42:00,10:42:00,D,0
T5,10:50:00,10:50:00,E,0
T5,10:55:00,10:55:00,F,0
T6,10:52:00,10:52:00,D,0
T6,11:00:00,11:00:00,E,0
T6,11:05:00,11:05:00,F,0
T1b,20:00:00,20:00:00,A,0
T1b,20:15:00,20:15:00,B,1
T1b,20:30:00,20:30:00,C,1
TZ,09:00:00,09:00:00,Z,0
TZ,09:55:00,09:55:00,A,1

# calendar_dates.txt
service_id,date,exception_type
S1,20190501,1

# transfers.txt
from_stop_id,to_stop_id,transfer_type,min_transfer_time,from_route_id,to_route_id,from_trip_id,to_trip_id
A,A,3,,,,TZ,T1b
)"sv;

constexpr auto const expected_A_C_no_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:20]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (C, C) [2019-05-01 08:20]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:20]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=0, day=2019-05-01, id=T0, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  d: 01.05 08:10 [01.05 10:10]  [{name=0, day=2019-05-01, id=T0, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]


[2019-05-01 09:00, 2019-05-01 09:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 09:00]
       TO: (C, C) [2019-05-01 09:30]
leg 0: (A, A) [2019-05-01 09:00] -> (C, C) [2019-05-01 09:30]
   0: A       A...............................................                               d: 01.05 09:00 [01.05 11:00]  [{name=1, day=2019-05-01, id=T2, src=0}]
   1: B       B............................................... a: 01.05 09:15 [01.05 11:15]  d: 01.05 09:15 [01.05 11:15]  [{name=1, day=2019-05-01, id=T2, src=0}]
   2: C       C............................................... a: 01.05 09:30 [01.05 11:30]


[2019-05-01 18:00, 2019-05-01 18:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 18:00]
       TO: (C, C) [2019-05-01 18:30]
leg 0: (A, A) [2019-05-01 18:00] -> (C, C) [2019-05-01 18:30]
   0: A       A...............................................                               d: 01.05 18:00 [01.05 20:00]  [{name=1, day=2019-05-01, id=T1b, src=0}]
   1: B       B............................................... a: 01.05 18:15 [01.05 20:15]  d: 01.05 18:15 [01.05 20:15]  [{name=1, day=2019-05-01, id=T1b, src=0}]
   2: C       C............................................... a: 01.05 18:30 [01.05 20:30]


)"sv;

constexpr auto const expected_A_C_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (C, C) [2019-05-01 08:30]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:30]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:15 [01.05 10:15]  d: 01.05 08:15 [01.05 10:15]  [{name=1, day=2019-05-01, id=T1, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]


[2019-05-01 18:00, 2019-05-01 18:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 18:00]
       TO: (C, C) [2019-05-01 18:30]
leg 0: (A, A) [2019-05-01 18:00] -> (C, C) [2019-05-01 18:30]
   0: A       A...............................................                               d: 01.05 18:00 [01.05 20:00]  [{name=1, day=2019-05-01, id=T1b, src=0}]
   1: B       B............................................... a: 01.05 18:15 [01.05 20:15]  d: 01.05 18:15 [01.05 20:15]  [{name=1, day=2019-05-01, id=T1b, src=0}]
   2: C       C............................................... a: 01.05 18:30 [01.05 20:30]


)"sv;

constexpr auto const expected_A_D_no_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:40]
TRANSFERS: 1
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:40]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:20]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=0, day=2019-05-01, id=T0, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  d: 01.05 08:10 [01.05 10:10]  [{name=0, day=2019-05-01, id=T0, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]
leg 1: (C, C) [2019-05-01 08:20] -> (C, C) [2019-05-01 08:22]
  FOOTPATH (duration=2)
leg 2: (C, C) [2019-05-01 08:35] -> (D, D) [2019-05-01 08:40]
   0: C       C...............................................                               d: 01.05 08:35 [01.05 10:35]  [{name=2, day=2019-05-01, id=T3, src=0}]
   1: D       D............................................... a: 01.05 08:40 [01.05 10:40]


)"sv;

constexpr auto const expected_A_D_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:40]
TRANSFERS: 1
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:40]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:30]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:15 [01.05 10:15]  d: 01.05 08:15 [01.05 10:15]  [{name=1, day=2019-05-01, id=T1, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]
leg 1: (C, C) [2019-05-01 08:30] -> (C, C) [2019-05-01 08:32]
  FOOTPATH (duration=2)
leg 2: (C, C) [2019-05-01 08:35] -> (D, D) [2019-05-01 08:40]
   0: C       C...............................................                               d: 01.05 08:35 [01.05 10:35]  [{name=2, day=2019-05-01, id=T3, src=0}]
   1: D       D............................................... a: 01.05 08:40 [01.05 10:40]


)"sv;

constexpr auto const expected_C_D =
    R"(
[2019-05-01 08:35, 2019-05-01 08:40]
TRANSFERS: 0
     FROM: (C, C) [2019-05-01 08:35]
       TO: (D, D) [2019-05-01 08:40]
leg 0: (C, C) [2019-05-01 08:35] -> (D, D) [2019-05-01 08:40]
   0: C       C...............................................                               d: 01.05 08:35 [01.05 10:35]  [{name=2, day=2019-05-01, id=T3, src=0}]
   1: D       D............................................... a: 01.05 08:40 [01.05 10:40]


[2019-05-01 08:45, 2019-05-01 08:50]
TRANSFERS: 0
     FROM: (C, C) [2019-05-01 08:45]
       TO: (D, D) [2019-05-01 08:50]
leg 0: (C, C) [2019-05-01 08:45] -> (D, D) [2019-05-01 08:50]
   0: C       C...............................................                               d: 01.05 08:45 [01.05 10:45]  [{name=2, day=2019-05-01, id=T4, src=0}]
   1: D       D............................................... a: 01.05 08:50 [01.05 10:50]


)"sv;

constexpr auto const expected_A_F_no_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:55]
TRANSFERS: 1
     FROM: (A, A) [2019-05-01 08:00]
       TO: (F, F) [2019-05-01 08:55]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:20]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=0, day=2019-05-01, id=T0, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  d: 01.05 08:10 [01.05 10:10]  [{name=0, day=2019-05-01, id=T0, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]
leg 1: (C, C) [2019-05-01 08:20] -> (C, C) [2019-05-01 08:22]
  FOOTPATH (duration=2)
leg 2: (C, C) [2019-05-01 08:35] -> (F, F) [2019-05-01 08:55]
   0: C       C...............................................                               d: 01.05 08:35 [01.05 10:35]  [{name=2, day=2019-05-01, id=T3, src=0}]
   1: D       D............................................... a: 01.05 08:40 [01.05 10:40]  d: 01.05 08:42 [01.05 10:42]  [{name=3, day=2019-05-01, id=T5, src=0}]
   2: E       E............................................... a: 01.05 08:50 [01.05 10:50]  d: 01.05 08:50 [01.05 10:50]  [{name=3, day=2019-05-01, id=T5, src=0}]
   3: F       F............................................... a: 01.05 08:55 [01.05 10:55]


)"sv;

constexpr auto const expected_A_F_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 09:05]
TRANSFERS: 1
     FROM: (A, A) [2019-05-01 08:00]
       TO: (F, F) [2019-05-01 09:05]
leg 0: (A, A) [2019-05-01 08:00] -> (C, C) [2019-05-01 08:30]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:15 [01.05 10:15]  d: 01.05 08:15 [01.05 10:15]  [{name=1, day=2019-05-01, id=T1, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]
leg 1: (C, C) [2019-05-01 08:30] -> (C, C) [2019-05-01 08:32]
  FOOTPATH (duration=2)
leg 2: (C, C) [2019-05-01 08:45] -> (F, F) [2019-05-01 09:05]
   0: C       C...............................................                               d: 01.05 08:45 [01.05 10:45]  [{name=2, day=2019-05-01, id=T4, src=0}]
   1: D       D............................................... a: 01.05 08:50 [01.05 10:50]  d: 01.05 08:52 [01.05 10:52]  [{name=3, day=2019-05-01, id=T6, src=0}]
   2: E       E............................................... a: 01.05 09:00 [01.05 11:00]  d: 01.05 09:00 [01.05 11:00]  [{name=3, day=2019-05-01, id=T6, src=0}]
   3: F       F............................................... a: 01.05 09:05 [01.05 11:05]


)"sv;

std::string results_to_str(pareto_set<routing::journey> const& results,
                           timetable const& tt,
                           rt_timetable const* rtt = nullptr) {
  std::stringstream ss;
  ss << "\n";
  for (auto const& j : results) {
    j.print(ss, tt, rtt);
    ss << "\n\n";
  }
  return ss.str();
}

pareto_set<routing::journey> search(timetable const& tt,
                                    rt_timetable const* rtt,
                                    std::string_view const from,
                                    std::string_view const to,
                                    routing::start_time_t const start_time,
                                    direction const dir,
                                    bool const require_bikes_allowed) {
  return raptor_search(tt, rtt, dir == direction::kForward ? from : to,
                       dir == direction::kForward ? to : from, start_time, dir,
                       routing::all_clasz_allowed(), require_bikes_allowed);
}

}  // namespace

TEST(routing, bike_transport_test_1) {
  auto const tt = loader::load(loader::mem_dir::read(test_files_1),
                               {2019_y / May / 1, 2019_y / May / 2});

  for (auto const dir : {direction::kForward, direction::kBackward}) {

    {  // A->C, without bike
      auto const results =
          search(tt, nullptr, "A", "C", tt.date_range_, dir, false);
      EXPECT_EQ(expected_A_C_no_bike, results_to_str(results, tt));
    }

    {  // A->C, with bike
      auto const results =
          search(tt, nullptr, "A", "C", tt.date_range_, dir, true);
      EXPECT_EQ(expected_A_C_bike, results_to_str(results, tt));
    }

    {  // C->D, without bike
      auto const results =
          search(tt, nullptr, "C", "D", tt.date_range_, dir, false);
      EXPECT_EQ(expected_C_D, results_to_str(results, tt));
    }

    {  // C->D, with bike
      auto const results =
          search(tt, nullptr, "C", "D", tt.date_range_, dir, true);
      EXPECT_EQ(expected_C_D, results_to_str(results, tt));
    }

    {  // A->D, without bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, false);
      EXPECT_EQ(expected_A_D_no_bike, results_to_str(results, tt));
    }

    {  // A->D, with bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, true);
      EXPECT_EQ(expected_A_D_bike, results_to_str(results, tt));
    }

    {  // A->F, without bike
      auto const results =
          search(tt, nullptr, "A", "F", tt.date_range_, dir, false);
      EXPECT_EQ(expected_A_F_no_bike, results_to_str(results, tt));
    }

    {  // A->F, with bike
      auto const results =
          search(tt, nullptr, "A", "F", tt.date_range_, dir, true);
      EXPECT_EQ(expected_A_F_bike, results_to_str(results, tt));
    }
  }
}

// Timetable 2:
// Bikes allowed in all trips except T1, blocks T1>T2 and T3>T4
// A -> D: 10:00 - 10:25 | T1, T2 (no bikes in T1)
//         10:00 - 10:35 | T3, T4 (bikes allowed)
constexpr auto const test_files2 = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
DB,Deutsche Bahn,https://deutschebahn.com,Europe/Berlin

# stops.txt
stop_id,stop_name,stop_desc,stop_lat,stop_lon,stop_url,location_type,parent_station
A,A,,0.0,1.0,,
B,B,,2.0,3.0,,
C,C,,4.0,5.0,,
D,D,,6.0,7.0,,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type
R1,DB,1,,,3
R2,DB,2,,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id,bikes_allowed
R1,S1,T1,,1,2
R1,S1,T3,,2,1
R2,S1,T2,,1,1
R2,S1,T4,,2,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,A,0
T1,10:10:00,10:10:00,B,1
T2,10:15:00,10:15:00,B,0
T2,10:20:00,10:20:00,C,1
T2,10:25:00,10:25:00,D,2
T3,10:00:00,10:00:00,A,0
T3,10:20:00,10:20:00,B,1
T4,10:25:00,10:25:00,B,0
T4,10:30:00,10:30:00,C,1
T4,10:35:00,10:35:00,D,2

# calendar_dates.txt
service_id,date,exception_type
S1,20190501,1
)"sv;

constexpr auto const expected2_A_D_no_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:25]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:25]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:25]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  d: 01.05 08:15 [01.05 10:15]  [{name=2, day=2019-05-01, id=T2, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]  d: 01.05 08:20 [01.05 10:20]  [{name=2, day=2019-05-01, id=T2, src=0}]
   3: D       D............................................... a: 01.05 08:25 [01.05 10:25]


)"sv;

constexpr auto const expected2_A_D_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:35]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:35]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:35]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T3, src=0}]
   1: B       B............................................... a: 01.05 08:20 [01.05 10:20]  d: 01.05 08:25 [01.05 10:25]  [{name=2, day=2019-05-01, id=T4, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]  d: 01.05 08:30 [01.05 10:30]  [{name=2, day=2019-05-01, id=T4, src=0}]
   3: D       D............................................... a: 01.05 08:35 [01.05 10:35]


)"sv;

constexpr auto const expected2_A_D_no_bike_rt =
    R"(
[2019-05-01 08:00, 2019-05-01 08:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:30]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:30]
   0: A       A...............................................                                                             d: 01.05 08:00 [01.05 10:00]  RT 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  RT 01.05 08:10 [01.05 10:10]  d: 01.05 08:15 [01.05 10:15]  RT 01.05 08:20 [01.05 10:20]  [{name=2, day=2019-05-01, id=T2, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]  RT 01.05 08:25 [01.05 10:25]  d: 01.05 08:20 [01.05 10:20]  RT 01.05 08:25 [01.05 10:25]  [{name=2, day=2019-05-01, id=T2, src=0}]
   3: D       D............................................... a: 01.05 08:25 [01.05 10:25]  RT 01.05 08:30 [01.05 10:30]


)"sv;

constexpr auto const expected2_A_D_bike_rt =
    R"(
[2019-05-01 08:00, 2019-05-01 08:37]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:37]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:37]
   0: A       A...............................................                                                             d: 01.05 08:00 [01.05 10:00]  RT 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T3, src=0}]
   1: B       B............................................... a: 01.05 08:20 [01.05 10:20]  RT 01.05 08:20 [01.05 10:20]  d: 01.05 08:25 [01.05 10:25]  RT 01.05 08:27 [01.05 10:27]  [{name=2, day=2019-05-01, id=T4, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]  RT 01.05 08:32 [01.05 10:32]  d: 01.05 08:30 [01.05 10:30]  RT 01.05 08:32 [01.05 10:32]  [{name=2, day=2019-05-01, id=T4, src=0}]
   3: D       D............................................... a: 01.05 08:35 [01.05 10:35]  RT 01.05 08:37 [01.05 10:37]


)"sv;

TEST(routing, bike_transport_test_2) {
  auto const tt = loader::load(loader::mem_dir::read(test_files2),
                               {2019_y / May / 1, 2019_y / May / 2});

  for (auto const dir : {direction::kForward, direction::kBackward}) {
    {  // A->D, without bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, false);
      EXPECT_EQ(expected2_A_D_no_bike, results_to_str(results, tt));
    }

    {  // A->D, with bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, true);
      EXPECT_EQ(expected2_A_D_bike, results_to_str(results, tt));
    }
  }

  // RT Update
  auto rtt = rt::create_rt_timetable(tt, sys_days{2019_y / May / 1});
  auto const msg =
      test::to_feed_msg({test::trip{.trip_id_ = "T2",
                                    .delays_ = {{.stop_id_ = "B",
                                                 .ev_type_ = event_type::kDep,
                                                 .delay_minutes_ = 5}}},
                         test::trip{.trip_id_ = "T4",
                                    .delays_ = {{.stop_id_ = "B",
                                                 .ev_type_ = event_type::kDep,
                                                 .delay_minutes_ = 2}}}},
                        date::sys_days{2019_y / May / 1} + 1h);
  rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg);

  for (auto const dir : {direction::kForward, direction::kBackward}) {
    {  // A->D, without bike
      auto const results =
          search(tt, &rtt, "A", "D", tt.date_range_, dir, false);
      EXPECT_EQ(expected2_A_D_no_bike_rt, results_to_str(results, tt, &rtt));
    }

    {  // A->D, with bike
      auto const results =
          search(tt, &rtt, "A", "D", tt.date_range_, dir, true);
      EXPECT_EQ(expected2_A_D_bike_rt, results_to_str(results, tt, &rtt));
    }
  }
}

// Timetable 3:
// Bikes allowed in all trips except T2, blocks T1>T2>T3 and T4>T5>T6
// A -> D: 10:00 - 10:30 | T1, T2, T3 (no bikes in T2)
//         10:00 - 10:40 | T4, T5, T6 (bikes allowed)
constexpr auto const test_files3 = R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
DB,Deutsche Bahn,https://deutschebahn.com,Europe/Berlin

# stops.txt
stop_id,stop_name,stop_desc,stop_lat,stop_lon,stop_url,location_type,parent_station
A,A,,0.0,1.0,,
B,B,,2.0,3.0,,
C,C,,4.0,5.0,,
D,D,,6.0,7.0,,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type
R1,DB,1,,,3
R2,DB,2,,,3
R3,DB,3,,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id,bikes_allowed
R1,S1,T1,,1,1
R1,S1,T4,,2,1
R2,S1,T2,,1,2
R2,S1,T5,,2,1
R3,S1,T3,,1,1
R3,S1,T6,,2,1

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,A,0
T1,10:10:00,10:10:00,B,1
T2,10:15:00,10:15:00,B,0
T2,10:20:00,10:20:00,C,1
T3,10:25:00,10:25:00,C,0
T3,10:30:00,10:30:00,D,1
T4,10:00:00,10:00:00,A,0
T4,10:20:00,10:20:00,B,1
T5,10:25:00,10:25:00,B,0
T5,10:30:00,10:30:00,C,1
T6,10:35:00,10:35:00,C,0
T6,10:40:00,10:40:00,D,1

# calendar_dates.txt
service_id,date,exception_type
S1,20190501,1
)"sv;

constexpr auto const expected3_A_D_no_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:30]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:30]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:30]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T1, src=0}]
   1: B       B............................................... a: 01.05 08:10 [01.05 10:10]  d: 01.05 08:15 [01.05 10:15]  [{name=2, day=2019-05-01, id=T2, src=0}]
   2: C       C............................................... a: 01.05 08:20 [01.05 10:20]  d: 01.05 08:25 [01.05 10:25]  [{name=3, day=2019-05-01, id=T3, src=0}]
   3: D       D............................................... a: 01.05 08:30 [01.05 10:30]


)"sv;

constexpr auto const expected3_A_D_bike =
    R"(
[2019-05-01 08:00, 2019-05-01 08:40]
TRANSFERS: 0
     FROM: (A, A) [2019-05-01 08:00]
       TO: (D, D) [2019-05-01 08:40]
leg 0: (A, A) [2019-05-01 08:00] -> (D, D) [2019-05-01 08:40]
   0: A       A...............................................                               d: 01.05 08:00 [01.05 10:00]  [{name=1, day=2019-05-01, id=T4, src=0}]
   1: B       B............................................... a: 01.05 08:20 [01.05 10:20]  d: 01.05 08:25 [01.05 10:25]  [{name=2, day=2019-05-01, id=T5, src=0}]
   2: C       C............................................... a: 01.05 08:30 [01.05 10:30]  d: 01.05 08:35 [01.05 10:35]  [{name=3, day=2019-05-01, id=T6, src=0}]
   3: D       D............................................... a: 01.05 08:40 [01.05 10:40]


)"sv;

TEST(routing, bike_transport_test_3) {
  auto const tt = loader::load(loader::mem_dir::read(test_files3),
                               {2019_y / May / 1, 2019_y / May / 2});

  for (auto const dir : {direction::kForward, direction::kBackward}) {
    {  // A->D, without bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, false);
      EXPECT_EQ(expected3_A_D_no_bike, results_to_str(results, tt));
    }

    {  // A->D, with bike
      auto const results =
          search(tt, nullptr, "A", "D", tt.date_range_, dir, true);
      EXPECT_EQ(expected3_A_D_bike, results_to_str(results, tt));
    }
  }
}

// Per-stop bike rules: stop_times.txt `bikes_allowed` (0/empty = trip value,
// 1 = allowed, 2 = not allowed, 3 = stay on board only, 4 = board or stay,
// 5 = alight or stay).
namespace {

timetable load_stop_bike_rules(std::string_view const trips,
                               std::string_view const stop_times) {
  return loader::load(loader::mem_dir::read(fmt::format(R"(
# agency.txt
agency_id,agency_name,agency_url,agency_timezone
DPP,Tram,https://example.com,Europe/Prague

# stops.txt
stop_id,stop_name,stop_desc,stop_lat,stop_lon,stop_url,location_type,parent_station
A,A,,0.0,1.0,,
B,B,,2.0,3.0,,
C,C,,4.0,5.0,,
D,D,,6.0,7.0,,
E,E,,8.0,9.0,,

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_desc,route_type
R1,DPP,1,,,0
R2,DPP,2,,,0

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id,bikes_allowed
{}

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence,bikes_allowed
{}

# calendar_dates.txt
service_id,date,exception_type
S1,20190501,1
)",
                                                        trips, stop_times)),
                      {2019_y / May / 1, 2019_y / May / 2});
}

// Stop pairs (from before to in the trip's stop order) connected with a bike,
// e.g. "A-B C-D". Checks that forward and backward search agree and that
// every pair is connected without a bike.
std::string bike_pairs(timetable const& tt,
                       rt_timetable const* rtt,
                       std::vector<std::string_view> const& stops) {
  auto ss = std::stringstream{};
  for (auto i = 0U; i != stops.size(); ++i) {
    for (auto j = i + 1U; j != stops.size(); ++j) {
      auto found = std::optional<bool>{};
      for (auto const dir : {direction::kForward, direction::kBackward}) {
        EXPECT_FALSE(
            search(tt, rtt, stops[i], stops[j], tt.date_range_, dir, false)
                .empty())
            << stops[i] << "-" << stops[j] << " without bike";
        auto const with_bike =
            !search(tt, rtt, stops[i], stops[j], tt.date_range_, dir, true)
                 .empty();
        if (found.has_value()) {
          EXPECT_EQ(*found, with_bike)
              << stops[i] << "-" << stops[j] << " fwd/bwd differ";
        }
        found = with_bike;
      }
      if (*found) {
        ss << (ss.tellp() == 0 ? "" : " ") << stops[i] << "-" << stops[j];
      }
    }
  }
  return ss.str();
}

constexpr auto const kABCD = R"(T,10:00:00,10:00:00,A,1,{}
T,10:10:00,10:10:00,B,2,{}
T,10:20:00,10:20:00,C,3,{}
T,10:30:00,10:30:00,D,4,{})";

std::string abcd(std::string_view const a,
                 std::string_view const b,
                 std::string_view const c,
                 std::string_view const d) {
  return fmt::format(kABCD, a, b, c, d);
}

}  // namespace

TEST(routing, bike_stop_rules_sections) {
  // PID tram 97 style: no bikes until C, then bikes.
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,", abcd("2", "2", "1", "1"));
    EXPECT_EQ("C-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
    EXPECT_TRUE(tt.route_bike_stop_rules_[route_idx_t{0}].empty());
  }

  // Reverse: ride into the first "no bikes" stop and alight there.
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,", abcd("1", "1", "2", "2"));
    EXPECT_EQ("A-B A-C B-C", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }

  // Empty and 0 fall back to the trip value (here: allowed).
  {
    auto const tt = load_stop_bike_rules("R1,S1,T,,,1", abcd("", "2", "0", ""));
    EXPECT_EQ("A-B C-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }

  // Empty/0 with the default (trams: no bikes).
  {
    auto const tt = load_stop_bike_rules("R1,S1,T,,,", abcd("1", "", "0", "1"));
    EXPECT_EQ("A-B", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }

  // Per-stop values beat the trip value.
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,1", abcd("2", "2", "2", "2"));
    EXPECT_EQ("", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,2", abcd("1", "1", "1", "1"));
    EXPECT_EQ("A-B A-C A-D B-C B-D C-D",
              bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }
}

TEST(routing, bike_stop_rules_board_alight) {
  // IDS JMK style (after mapping): bikes on board between marked stops,
  // boarding and alighting with a bike only at A and D.
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,", abcd("1", "3", "3", "1"));
    EXPECT_EQ("A-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
    auto const r = route_idx_t{0};
    EXPECT_TRUE(tt.route_flags_[kBikesAllowed].test(to_idx(r) * 2U));
    EXPECT_EQ(3U, tt.route_flags_per_section_[kBikesAllowed][r].size());
    EXPECT_EQ((std::vector<std::uint8_t>{kBikeBoardAllowed, 0U, 0U,
                                         kBikeAlightAllowed}),
              utl::to_vec(tt.route_bike_stop_rules_[r]));
  }

  // 4 = board or stay (not alight), 5 = alight or stay (not board).
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,", abcd("1", "4", "5", "1"));
    EXPECT_EQ("A-C A-D B-C B-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }

  // Mixed: no bikes A-B, board only at B, carried until D.
  {
    auto const tt =
        load_stop_bike_rules("R1,S1,T,,,", abcd("2", "4", "3", "1"));
    EXPECT_EQ("B-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
  }
}

TEST(routing, bike_stop_rules_out_of_order_stop_sequence) {
  auto const tt =
      load_stop_bike_rules("R1,S1,T,,,", R"(T,10:20:00,10:20:00,C,3,1
T,10:00:00,10:00:00,A,1,2
T,10:30:00,10:30:00,D,4,1
T,10:10:00,10:10:00,B,2,2)");
  EXPECT_EQ("C-D", bike_pairs(tt, nullptr, {"A", "B", "C", "D"}));
}

TEST(routing, bike_stop_rules_uniform_collapse) {
  // All 1 with an empty trip value -> same route as a trip with
  // bikes_allowed=1. All 2 -> same route as a trip without bikes.
  auto const tt =
      load_stop_bike_rules("R1,S1,T,,,1\nR1,S1,U,,,\nR1,S1,V,,,\nR1,S1,W,,,",
                           R"(T,10:00:00,10:00:00,A,1,
T,10:10:00,10:10:00,B,2,
U,11:00:00,11:00:00,A,1,1
U,11:10:00,11:10:00,B,2,1
V,12:00:00,12:00:00,A,1,
V,12:10:00,12:10:00,B,2,
W,13:00:00,13:00:00,A,1,2
W,13:10:00,13:10:00,B,2,2)");
  EXPECT_EQ(2U, tt.n_routes());
  for (auto r = route_idx_t{0U}; r != tt.n_routes(); ++r) {
    EXPECT_TRUE(tt.route_bike_stop_rules_[r].empty());
    EXPECT_EQ(2U, tt.route_transport_ranges_[r].size());
  }
}

TEST(routing, bike_stop_rules_block) {
  // T1 (A-C, bikes) stays seated into T2 (C-E, 1,2,2): sections only.
  {
    auto const tt = load_stop_bike_rules("R1,S1,T1,,1,1\nR2,S1,T2,,1,",
                                         R"(T1,10:00:00,10:00:00,A,1,
T1,10:10:00,10:10:00,B,2,
T1,10:20:00,10:20:00,C,3,
T2,10:25:00,10:25:00,C,1,1
T2,10:30:00,10:30:00,D,2,2
T2,10:40:00,10:40:00,E,3,2)");
    EXPECT_EQ("A-B A-C A-D B-C B-D C-D",
              bike_pairs(tt, nullptr, {"A", "B", "C", "D", "E"}));
    EXPECT_EQ(1U, tt.n_routes());
    EXPECT_TRUE(tt.route_bike_stop_rules_[route_idx_t{0}].empty());
  }

  // T3 (A-C, bikes) stays seated into T4 (C-E, 3,1,1): one may alight at the
  // joint C (T3 allows it), but not board there (T4: 3).
  {
    auto const tt = load_stop_bike_rules("R1,S1,T3,,1,1\nR2,S1,T4,,1,",
                                         R"(T3,10:00:00,10:00:00,A,1,
T3,10:10:00,10:10:00,B,2,
T3,10:20:00,10:20:00,C,3,
T4,10:25:00,10:25:00,C,1,3
T4,10:30:00,10:30:00,D,2,1
T4,10:40:00,10:40:00,E,3,1)");
    EXPECT_EQ("A-B A-C A-D A-E B-C B-D B-E D-E",
              bike_pairs(tt, nullptr, {"A", "B", "C", "D", "E"}));
    EXPECT_EQ(1U, tt.n_routes());
    EXPECT_EQ((std::vector<std::uint8_t>{
                  kBikeBoardAllowed, kBikeBoardAllowed | kBikeAlightAllowed,
                  kBikeAlightAllowed, kBikeBoardAllowed | kBikeAlightAllowed,
                  kBikeAlightAllowed}),
              utl::to_vec(tt.route_bike_stop_rules_[route_idx_t{0}]));
  }
}

TEST(routing, bike_stop_rules_frun) {
  auto const tt = load_stop_bike_rules("R1,S1,T,,,", abcd("2", "4", "3", "1"));
  auto const fr =
      rt::frun{tt, nullptr,
               rt::run{.t_ = transport{transport_idx_t{0}, day_idx_t{0}},
                       .stop_range_ = {stop_idx_t{0U}, stop_idx_t{4U}}}};
  auto ss = std::stringstream{};
  for (auto const stp : fr) {
    ss << stp.bikes_allowed(event_type::kArr)
       << stp.bikes_allowed(event_type::kDep) << " ";
  }
  // A: no section, B: board only, C: stay only, D: alight
  EXPECT_EQ("00 01 00 10 ", ss.str());
}

TEST(routing, bike_stop_rules_rt) {
  auto tt = load_stop_bike_rules("R1,S1,T,,,", abcd("1", "4", "5", "1"));
  auto rtt = rt::create_rt_timetable(tt, sys_days{2019_y / May / 1});
  auto const msg =
      test::to_feed_msg({test::trip{.trip_id_ = "T",
                                    .delays_ = {{.stop_id_ = "B",
                                                 .ev_type_ = event_type::kDep,
                                                 .delay_minutes_ = 2}}}},
                        date::sys_days{2019_y / May / 1} + 1h);
  auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg);
  EXPECT_EQ(1U, stats.total_entities_success_);
  ASSERT_EQ(1U, rtt.rt_bike_stop_rules_.size());
  EXPECT_EQ(utl::to_vec(tt.route_bike_stop_rules_[route_idx_t{0}]),
            utl::to_vec(rtt.rt_bike_stop_rules_[rt_transport_idx_t{0}]));
  EXPECT_EQ("A-C A-D B-C B-D", bike_pairs(tt, &rtt, {"A", "B", "C", "D"}));
}

TEST(routing, bike_stop_rules_direct) {
  auto const tt = load_stop_bike_rules("R1,S1,T,,,", abcd("1", "4", "5", "1"));
  auto const loc = [&](std::string_view const id) {
    return tt.locations_.location_id_to_idx_.at({id, source_idx_t{0U}});
  };
  auto const n_direct = [&](std::string_view const from,
                            std::string_view const to) {
    auto q = routing::query{
        .start_time_ = tt.date_range_.from_,
        .start_match_mode_ = routing::location_match_mode::kEquivalent,
        .dest_match_mode_ = routing::location_match_mode::kEquivalent,
        .start_ = {{loc(from), 0_minutes, 0U}},
        .destination_ = {{loc(to), 0_minutes, 0U}},
        .require_bike_transport_ = true};
    auto n = 0U;
    for (auto&& legs : routing::get_direct_journeys<direction::kForward>(
             tt, nullptr, q, unixtime_t{sys_days{2019_y / May / 1}} + 7h)) {
      CISTA_UNUSED_PARAM(legs)
      ++n;
    }
    return n;
  };
  EXPECT_EQ(1U, n_direct("A", "D"));
  EXPECT_EQ(1U, n_direct("B", "C"));
  EXPECT_EQ(0U, n_direct("A", "B"));
  EXPECT_EQ(0U, n_direct("C", "D"));
}

TEST(routing, bike_stop_rules_raptor_label) {
  // T would be faster, but doesn't allow alighting at B (4) / boarding at C
  // (5) with a bike. RAPTOR must not use these labels (reconstruction would
  // fail and U1 / U2 would be lost).
  auto const tt = load_stop_bike_rules(
      "R1,S1,T,,,\nR2,S1,U1,,,1\nR2,S1,U2,,,1",
      abcd("1", "4", "5", "1") + "\n" + R"(U1,09:00:00,09:00:00,A,1,
U1,09:10:00,09:10:00,B,2,
U1,09:20:00,09:20:00,C,3,
U1,09:30:00,09:30:00,D,4,
U2,11:00:00,11:00:00,A,1,
U2,11:10:00,11:10:00,B,2,
U2,11:20:00,11:20:00,C,3,
U2,11:30:00,11:30:00,D,4,)");
  auto const day = sys_days{2019_y / May / 1};  // Europe/Prague = UTC+2

  {
    auto const results =
        search(tt, nullptr, "A", "B", unixtime_t{day + 7h + 30min},
               direction::kForward, true);
    ASSERT_EQ(1U, results.size());
    EXPECT_EQ(unixtime_t{day + 9h + 10min}, results.begin()->arrival_time());
  }
  {
    auto const results =
        search(tt, nullptr, "A", "B", unixtime_t{day + 7h + 30min},
               direction::kForward, false);
    ASSERT_EQ(1U, results.size());
    EXPECT_EQ(unixtime_t{day + 8h + 10min}, results.begin()->arrival_time());
  }
  {
    auto const results =
        search(tt, nullptr, "C", "D", unixtime_t{day + 8h + 45min},
               direction::kBackward, true);
    ASSERT_EQ(1U, results.size());
    EXPECT_EQ(unixtime_t{day + 7h + 20min}, results.begin()->departure_time());
  }
}
