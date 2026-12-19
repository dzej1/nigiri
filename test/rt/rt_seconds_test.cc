#include "gtest/gtest.h"

#include <chrono>
#include <optional>
#include <vector>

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
constexpr auto const kArr = event_type::kArr;
constexpr auto const kDep = event_type::kDep;

// Local time (Europe/Berlin, UTC+2) -> UTC.
std::chrono::sys_seconds at(std::chrono::seconds const local_time) {
  return std::chrono::sys_seconds{kBaseDay} + local_time - 2h;
}

std::int64_t to_unix(std::chrono::sys_seconds const t) {
  return t.time_since_epoch().count();
}

struct event_update {
  unsigned stop_seq_;
  event_type ev_type_;
  std::optional<int> delay_{};
  std::optional<std::chrono::sys_seconds> time_{};
  bool no_data_{false};
};

// Built by hand: test::to_feed_msg can only express whole minutes.
transit_realtime::FeedMessage to_msg(std::vector<event_update> const& upds) {
  auto msg = transit_realtime::FeedMessage{};
  auto const hdr = msg.mutable_header();
  hdr->set_gtfs_realtime_version("2.0");
  hdr->set_incrementality(
      transit_realtime::FeedHeader_Incrementality_FULL_DATASET);
  hdr->set_timestamp(static_cast<std::uint64_t>(to_unix(at(9h))));

  auto const e = msg.add_entity();
  e->set_id("1");
  e->set_is_deleted(false);
  auto const tu = e->mutable_trip_update();
  auto const td = tu->mutable_trip();
  td->set_trip_id("T1");
  td->set_start_date("20190501");
  td->set_start_time("10:00:00");

  auto last_seq = 0U;
  transit_realtime::TripUpdate_StopTimeUpdate* stu = nullptr;
  for (auto const& u : upds) {
    if (stu == nullptr || u.stop_seq_ != last_seq) {
      stu = tu->add_stop_time_update();
      stu->set_stop_sequence(u.stop_seq_);
      last_seq = u.stop_seq_;
    }
    if (u.no_data_) {
      stu->set_schedule_relationship(
          transit_realtime::
              TripUpdate_StopTimeUpdate_ScheduleRelationship_NO_DATA);
      continue;
    }
    auto const ev = u.ev_type_ == kArr ? stu->mutable_arrival()
                                       : stu->mutable_departure();
    if (u.delay_.has_value()) {
      ev->set_delay(*u.delay_);
    }
    if (u.time_.has_value()) {
      ev->set_time(static_cast<std::uint64_t>(to_unix(*u.time_)));
    }
  }
  return msg;
}

frun get_frun(timetable const& tt, rt_timetable const& rtt) {
  auto td = transit_realtime::TripDescriptor{};
  td.set_trip_id("T1");
  td.set_start_date("20190501");
  td.set_start_time("10:00:00");
  auto const [r, _] =
      rt::gtfsrt_resolve_run(kBaseDay, tt, &rtt, source_idx_t{0}, td);
  return frun{tt, &rtt, r};
}

struct fixture {
  fixture()
      : tt_{loader::load(test_files(),
                         {2019_y / March / 25, 2019_y / November / 1})},
        rtt_{rt::create_rt_timetable(tt_, kBaseDay)} {}

  void update(std::vector<event_update> const& upds) {
    auto const stats =
        gtfsrt_update_msg(tt_, rtt_, source_idx_t{0}, "tag", to_msg(upds));
    EXPECT_EQ(1U, stats.total_entities_success_);
  }

  frun fr() const { return get_frun(tt_, rtt_); }

  timetable tt_;
  rt_timetable rtt_;
};

// The minute routing uses is floor(exact), and exact_time() is consistent with
// unix_event_time_s().
void expect_event(frun const& fr,
                  stop_idx_t const stop_idx,
                  event_type const ev_type,
                  std::chrono::sys_seconds const expected_exact) {
  auto const rs = fr[stop_idx];
  EXPECT_EQ(expected_exact, rs.exact_time(ev_type))
      << "stop=" << stop_idx << ", ev_type=" << static_cast<int>(ev_type);
  EXPECT_EQ(std::chrono::floor<i32_minutes>(expected_exact), rs.time(ev_type))
      << "stop=" << stop_idx << ", ev_type=" << static_cast<int>(ev_type);
  EXPECT_EQ(rs.exact_time(ev_type) - rs.exact_scheduled_time(ev_type),
            rs.exact_delay(ev_type));
  EXPECT_EQ(std::chrono::floor<i32_minutes>(rs.exact_time(ev_type)) -
                rs.scheduled_time(ev_type),
            rs.delay(ev_type));
}

}  // namespace

TEST(rt, seconds_positive_sub_minute_delay) {
  auto f = fixture{};
  f.update({{.stop_seq_ = 1U, .ev_type_ = kDep, .delay_ = 109}});

  auto const fr = f.fr();
  ASSERT_TRUE(fr.is_rt());
  expect_event(fr, 0U, kDep, at(10h + 1min + 49s));
  EXPECT_EQ(109s, fr[0U].exact_delay(kDep));
  EXPECT_EQ(duration_t{1}, fr[0U].delay(kDep));
  EXPECT_EQ(at(10h), fr[0U].exact_scheduled_time(kDep));

  // Propagated to the following events.
  expect_event(fr, 1U, kArr, at(10h + 11min + 49s));
  expect_event(fr, 1U, kDep, at(10h + 12min + 49s));
  expect_event(fr, 2U, kArr, at(10h + 21min + 49s));
  EXPECT_EQ(rt_data_state::kPropagated, fr[2U].data_state(kArr));
}

TEST(rt, seconds_negative_sub_minute_delay_floors) {
  auto f = fixture{};

  auto delays = std::vector<std::pair<event_type, duration_t>>{};
  f.rtt_.set_change_callback(
      [&](transport, stop_idx_t const stop_idx, event_type const ev_type,
          std::optional<location_idx_t>, std::optional<bool>,
          std::optional<duration_t> const delay) {
        if (stop_idx == 1U && delay.has_value()) {
          delays.emplace_back(ev_type, *delay);
        }
      });
  f.update({{.stop_seq_ = 2U, .ev_type_ = kArr, .delay_ = -30}});
  f.rtt_.reset_change_callback();

  auto const fr = f.fr();
  // The minute moves down to 10:09 (truncation of the delay kept 10:10).
  expect_event(fr, 1U, kArr, at(10h + 9min + 30s));
  EXPECT_EQ(-30s, fr[1U].exact_delay(kArr));
  EXPECT_EQ(duration_t{-1}, fr[1U].delay(kArr));
  expect_event(fr, 1U, kDep, at(10h + 10min + 30s));
  expect_event(fr, 2U, kArr, at(10h + 19min + 30s));

  // Before the update: scheduled.
  expect_event(fr, 0U, kDep, at(10h));
  EXPECT_EQ(rt_data_state::kNoRtData, fr[0U].data_state(kDep));

  // The change callback gets the minute delay routing uses.
  ASSERT_EQ(2U, delays.size());
  EXPECT_EQ(kArr, delays[0].first);
  EXPECT_EQ(duration_t{-1}, delays[0].second);
  EXPECT_EQ(kDep, delays[1].first);
  EXPECT_EQ(duration_t{-1}, delays[1].second);
}

TEST(rt, seconds_absolute_time) {
  auto f = fixture{};
  f.update(
      {{.stop_seq_ = 2U, .ev_type_ = kDep, .time_ = at(10h + 11min + 59s)}});

  auto const fr = f.fr();
  expect_event(fr, 1U, kDep, at(10h + 11min + 59s));
  EXPECT_EQ(59s, fr[1U].exact_delay(kDep));
  EXPECT_EQ(duration_t{0}, fr[1U].delay(kDep));
  EXPECT_EQ(rt_data_state::kPredicted, fr[1U].data_state(kDep));

  // Propagated: C arr +59 s.
  expect_event(fr, 2U, kArr, at(10h + 20min + 59s));
}

TEST(rt, seconds_propagation) {
  auto f = fixture{};
  f.update({{.stop_seq_ = 2U, .ev_type_ = kDep, .delay_ = 59}});

  auto const fr = f.fr();
  expect_event(fr, 1U, kDep, at(10h + 11min + 59s));
  expect_event(fr, 2U, kArr, at(10h + 20min + 59s));
  EXPECT_EQ(rt_data_state::kPropagated, fr[2U].data_state(kArr));
  EXPECT_EQ(duration_t{0}, fr[2U].delay(kArr));
  EXPECT_EQ(59s, fr[2U].exact_delay(kArr));
}

TEST(rt, seconds_clamp_to_predecessor) {
  auto f = fixture{};
  f.update(
      {{.stop_seq_ = 2U, .ev_type_ = kArr, .delay_ = -30},
       {.stop_seq_ = 2U, .ev_type_ = kDep, .time_ = at(10h + 9min + 10s)}});

  auto const fr = f.fr();
  expect_event(fr, 1U, kArr, at(10h + 9min + 30s));
  EXPECT_EQ(rt_data_state::kPredicted, fr[1U].data_state(kArr));

  // Lower bounded by the arrival, second included.
  expect_event(fr, 1U, kDep, at(10h + 9min + 30s));
  EXPECT_EQ(rt_data_state::kInconsistent, fr[1U].data_state(kDep));
}

TEST(rt, seconds_no_data_reset) {
  auto f = fixture{};
  f.update({{.stop_seq_ = 1U, .ev_type_ = kDep, .delay_ = 109},
            {.stop_seq_ = 2U, .ev_type_ = kArr, .no_data_ = true}});

  auto const fr = f.fr();
  expect_event(fr, 0U, kDep, at(10h + 1min + 49s));
  expect_event(fr, 1U, kArr, at(10h + 10min));
  expect_event(fr, 1U, kDep, at(10h + 11min));
  expect_event(fr, 2U, kArr, at(10h + 20min));
  EXPECT_EQ(rt_data_state::kNoRtData, fr[1U].data_state(kArr));
  EXPECT_EQ(0U, f.rtt_.event_second(fr.rt_, 1U, kArr));
}

TEST(rt, seconds_whole_minute_feed) {
  auto f = fixture{};
  f.update({{.stop_seq_ = 1U, .ev_type_ = kDep, .delay_ = 120}});

  auto const fr = f.fr();
  expect_event(fr, 0U, kDep, at(10h + 2min));
  expect_event(fr, 2U, kArr, at(10h + 22min));
  EXPECT_EQ(0U, f.rtt_.event_second(fr.rt_, 0U, kDep));
  EXPECT_EQ(0U, f.rtt_.event_second(fr.rt_, 2U, kArr));
}

TEST(rt, seconds_reupdate_overwrites_seconds) {
  auto f = fixture{};
  f.update({{.stop_seq_ = 1U, .ev_type_ = kDep, .delay_ = 109}});
  f.update({{.stop_seq_ = 1U, .ev_type_ = kDep, .delay_ = 60}});

  auto const fr = f.fr();
  expect_event(fr, 0U, kDep, at(10h + 1min));
  expect_event(fr, 2U, kArr, at(10h + 21min));
}

TEST(rt, seconds_vehicle_position) {
  auto f = fixture{};

  auto msg = transit_realtime::FeedMessage{};
  auto const hdr = msg.mutable_header();
  hdr->set_gtfs_realtime_version("2.0");
  hdr->set_incrementality(
      transit_realtime::FeedHeader_Incrementality_FULL_DATASET);
  hdr->set_timestamp(static_cast<std::uint64_t>(to_unix(at(10h + 13min))));

  auto const e = msg.add_entity();
  e->set_id("1");
  auto const vp = e->mutable_vehicle();
  auto const td = vp->mutable_trip();
  td->set_trip_id("T1");
  td->set_start_date("20190501");
  td->set_start_time("10:00:00");
  vp->mutable_position()->set_latitude(0.1F);  // at B
  vp->mutable_position()->set_longitude(1.1F);
  vp->set_timestamp(
      static_cast<std::uint64_t>(to_unix(at(10h + 12min + 37s))));

  auto const stats = gtfsrt_update_msg(
      f.tt_, f.rtt_, source_idx_t{0}, "tag", msg,
      gtfsrt_options{.use_vehicle_position_ = true});
  EXPECT_EQ(1U, stats.total_entities_success_);

  // At B (scheduled arrival 10:10) at 10:12:37: +157 s.
  auto const fr = f.fr();
  ASSERT_TRUE(fr.is_rt());
  expect_event(fr, 1U, kArr, at(10h + 12min + 37s));
  EXPECT_EQ(rt_data_state::kObserved, fr[1U].data_state(kArr));
  expect_event(fr, 1U, kDep, at(10h + 13min + 37s));
  expect_event(fr, 2U, kArr, at(10h + 22min + 37s));
}

TEST(rt, seconds_static_only) {
  auto f = fixture{};
  auto const fr = f.fr();
  ASSERT_FALSE(fr.is_rt());
  EXPECT_EQ(at(10h + 11min), fr[1U].exact_time(kDep));
  EXPECT_EQ(at(10h + 11min), fr[1U].exact_scheduled_time(kDep));
  EXPECT_EQ(0s, fr[1U].exact_delay(kDep));
}
