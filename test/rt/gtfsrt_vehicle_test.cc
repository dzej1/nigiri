#include "gtest/gtest.h"

#include <stdexcept>
#include <string>

#include "gtfsrt/gtfs-realtime-OVapi.pb.h"

#include "nigiri/common/parse_time.h"
#include "nigiri/loader/gtfs/files.h"
#include "nigiri/loader/load.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_resolve_run.h"
#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "../raptor_search.h"

using namespace nigiri;
using namespace nigiri::loader;
using namespace date;
using namespace std::chrono_literals;
using namespace std::string_literals;
using namespace std::string_view_literals;

namespace {

constexpr auto const kAc = vehicle_amenity::kAirConditioning;
constexpr auto const kUsb = vehicle_amenity::kUsbCharging;

// TRIP_1 and TRIP_2 are wheelchair accessible, TRIP_3 is not.
mem_dir test_files() {
  return mem_dir::read(R"(
# agency.txt
agency_name,agency_url,agency_timezone,agency_lang,agency_phone,agency_id
test,https://test.com,Europe/Berlin,DE,0800123456,AGENCY_1

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,wheelchair_boarding
A,A,1.0,1.0,1
B,B,2.0,2.0,1

# calendar_dates.txt
service_id,date,exception_type
SERVICE_1,20230810,1

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
ROUTE_1,AGENCY_1,Route 1,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,wheelchair_accessible
ROUTE_1,SERVICE_1,TRIP_1,B,1
ROUTE_1,SERVICE_1,TRIP_2,B,1
ROUTE_1,SERVICE_1,TRIP_3,B,2

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
TRIP_1,10:00:00,10:00:00,A,1
TRIP_1,11:00:00,11:00:00,B,2
TRIP_2,12:00:00,12:00:00,A,1
TRIP_2,13:00:00,13:00:00,B,2
TRIP_3,14:00:00,14:00:00,A,1
TRIP_3,15:00:00,15:00:00,B,2
)");
}

timetable load_tt() {
  auto tt =
      loader::load(test_files(), {2023_y / August / 9, 2023_y / August / 11});
  tt.fwd_search_lb_graph_[kWheelchairProfile] =
      tt.fwd_search_lb_graph_[kDefaultProfile];
  tt.bwd_search_lb_graph_[kWheelchairProfile] =
      tt.bwd_search_lb_graph_[kDefaultProfile];
  tt.locations_.footpaths_out_[kWheelchairProfile].resize(tt.n_locations());
  tt.locations_.footpaths_in_[kWheelchairProfile].resize(tt.n_locations());
  return tt;
}

// Test hook: reads OVapi's `vehicle_type` as letters,
// A/a = air conditioning yes/no, U/u = USB yes/no, ! = throw.
vehicle_amenities test_hook(transit_realtime::VehicleDescriptor const& vd) {
  auto a = vehicle_amenities{};
  if (!vd.HasExtension(transit_realtime::ovapi_vehicle_descriptor)) {
    return a;
  }
  for (auto const c :
       vd.GetExtension(transit_realtime::ovapi_vehicle_descriptor)
           .vehicle_type()) {
    switch (c) {
      case 'A': a.set(kAc, true); break;
      case 'a': a.set(kAc, false); break;
      case 'U': a.set(kUsb, true); break;
      case 'u': a.set(kUsb, false); break;
      case '!': throw std::runtime_error{"bad vehicle_type"};
      default: break;
    }
  }
  return a;
}

auto const kOptions = rt::gtfsrt_options{.parse_vehicle_amenities_ = test_hook};

transit_realtime::FeedMessage empty_msg() {
  auto msg = transit_realtime::FeedMessage{};
  auto& h = *msg.mutable_header();
  h.set_gtfs_realtime_version("2.0");
  h.set_incrementality(
      transit_realtime::FeedHeader_Incrementality_FULL_DATASET);
  h.set_timestamp(1691660324U);
  return msg;
}

// Next-trip case: a TripUpdate without stop time updates.
transit_realtime::TripUpdate& add_tu(transit_realtime::FeedMessage& msg,
                                     std::string const& trip_id,
                                     std::string const& start_time) {
  auto& e = *msg.add_entity();
  e.set_id(trip_id + "-" + std::to_string(msg.entity_size()));
  auto& tu = *e.mutable_trip_update();
  tu.mutable_trip()->set_trip_id(trip_id);
  tu.mutable_trip()->set_start_date("20230810");
  tu.mutable_trip()->set_start_time(start_time);
  return tu;
}

void set_vehicle(transit_realtime::TripUpdate& tu,
                 std::string const& label,
                 std::string const& vehicle_type) {
  auto& vd = *tu.mutable_vehicle();
  vd.set_id("service-3-" + label);
  if (!label.empty()) {
    vd.set_label(label);
  }
  vd.MutableExtension(transit_realtime::ovapi_vehicle_descriptor)
      ->set_vehicle_type(vehicle_type);
}

// VehiclePosition of TRIP_1 at stop A (lat/lng 1.0) or elsewhere.
transit_realtime::VehiclePosition& add_vp(transit_realtime::FeedMessage& msg,
                                          bool const at_stop) {
  auto& e = *msg.add_entity();
  e.set_id("vp-" + std::to_string(msg.entity_size()));
  auto& vp = *e.mutable_vehicle();
  vp.mutable_trip()->set_trip_id("TRIP_1");
  vp.mutable_trip()->set_start_date("20230810");
  vp.mutable_trip()->set_start_time("10:00:00");
  vp.mutable_position()->set_latitude(at_stop ? 1.0F : 50.0F);
  vp.mutable_position()->set_longitude(at_stop ? 1.0F : 50.0F);
  return vp;
}

auto const kVehiclePositions = rt::gtfsrt_options{
    .use_vehicle_position_ = true, .parse_vehicle_amenities_ = test_hook};

rt::frun get_frun(timetable const& tt,
                  rt_timetable const& rtt,
                  std::string const& trip_id,
                  std::string const& start_time) {
  auto td = transit_realtime::TripDescriptor{};
  td.set_trip_id(trip_id);
  td.set_start_date("20230810");
  td.set_start_time(start_time);
  auto const [r, t] = rt::gtfsrt_resolve_run(
      date::sys_days{2023_y / August / 10}, tt, &rtt, source_idx_t{0}, td);
  EXPECT_TRUE(r.valid());
  return rt::frun{tt, &rtt, r};
}

}  // namespace

TEST(rt, gtfsrt_ovapi_vehicle_descriptor_wire_format) {
  // VehicleDescriptor of bus 3031 from a real feed: OVapi extension with a
  // JSON vehicle_type.
  auto const hex =
      "0a0e736572766963652d332d333033311204333033312002da3e2f0801122b7b2261"
      "6972436f6e646974696f6e6564223a747275652c227573624368617267657273223a"
      "66616c73657d"sv;
  auto bytes = std::string{};
  for (auto i = 0U; i + 1U < hex.size(); i += 2U) {
    bytes.push_back(static_cast<char>(
        std::stoi(std::string{hex.substr(i, 2U)}, nullptr, 16)));
  }

  auto vd = transit_realtime::VehicleDescriptor{};
  ASSERT_TRUE(vd.ParseFromString(bytes));
  EXPECT_EQ("service-3-3031", vd.id());
  EXPECT_EQ("3031", vd.label());
  EXPECT_EQ(transit_realtime::VehicleDescriptor::WHEELCHAIR_ACCESSIBLE,
            vd.wheelchair_accessible());
  ASSERT_TRUE(vd.HasExtension(transit_realtime::ovapi_vehicle_descriptor));
  auto const& ext = vd.GetExtension(transit_realtime::ovapi_vehicle_descriptor);
  EXPECT_TRUE(ext.has_wheelchair_accessible());
  EXPECT_TRUE(ext.wheelchair_accessible());
  EXPECT_TRUE(ext.has_vehicle_type());
  EXPECT_FALSE(ext.has_vehicle_headsign());
}

TEST(rt, gtfsrt_vehicle_amenities_get_set) {
  auto a = vehicle_amenities{};
  EXPECT_TRUE(a.empty());
  EXPECT_FALSE(a.get(kAc).has_value());

  a.set(kAc, true);
  a.set(kUsb, false);
  EXPECT_FALSE(a.empty());
  EXPECT_EQ(std::optional{true}, a.get(kAc));
  EXPECT_EQ(std::optional{false}, a.get(kUsb));

  a.set(kAc, false);
  EXPECT_EQ(std::optional{false}, a.get(kAc));
}

TEST(rt, gtfsrt_vehicle_amenities) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  // Without real-time data: unknown.
  {
    auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
    EXPECT_FALSE(fr.is_rt());
    EXPECT_TRUE(fr.get_vehicle_amenities().empty());
    EXPECT_EQ(""sv, fr.get_vehicle_label());
  }

  auto msg = empty_msg();
  set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "3031", "Au");
  add_tu(msg, "TRIP_2", "12:00:00");  // no vehicle
  auto const stats =
      rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);
  EXPECT_EQ(2, stats.total_entities_success_);
  EXPECT_EQ(1, stats.vehicle_amenities_parsed_);

  auto const fr1 = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  ASSERT_TRUE(fr1.is_rt());
  EXPECT_EQ(std::optional{true}, fr1.get_vehicle_amenities().get(kAc));
  EXPECT_EQ(std::optional{false}, fr1.get_vehicle_amenities().get(kUsb));
  EXPECT_EQ("3031"sv, fr1.get_vehicle_label());

  auto const fr2 = get_frun(tt, rtt, "TRIP_2", "12:00:00");
  ASSERT_TRUE(fr2.is_rt());
  EXPECT_TRUE(fr2.get_vehicle_amenities().empty());
  EXPECT_EQ(""sv, fr2.get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_amenities_without_hook) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto msg = empty_msg();
  set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "3031", "AU");
  auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg);
  EXPECT_EQ(1, stats.total_entities_success_);
  EXPECT_EQ(0, stats.vehicle_amenities_parsed_);

  auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  EXPECT_TRUE(fr.get_vehicle_amenities().empty());
  EXPECT_EQ("3031"sv, fr.get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_amenities_hook_empty_or_throwing) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto msg = empty_msg();
  set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "1", "-");
  set_vehicle(add_tu(msg, "TRIP_2", "12:00:00"), "2", "A!");
  auto const stats =
      rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);
  EXPECT_EQ(2, stats.total_entities_success_);
  EXPECT_EQ(0, stats.vehicle_amenities_parsed_);
  EXPECT_EQ(1, stats.vehicle_amenities_parse_error_);

  auto const fr1 = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  EXPECT_TRUE(fr1.get_vehicle_amenities().empty());
  EXPECT_EQ("1"sv, fr1.get_vehicle_label());

  // The trip update itself still applies.
  auto const fr2 = get_frun(tt, rtt, "TRIP_2", "12:00:00");
  ASSERT_TRUE(fr2.is_rt());
  EXPECT_TRUE(fr2.get_vehicle_amenities().empty());
  EXPECT_EQ("2"sv, fr2.get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_per_field_merge) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  // Within one message: the second report replaces what it reports (label,
  // air conditioning), USB charging stays from the first.
  {
    auto msg = empty_msg();
    set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "1", "AU");
    set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "2", "a");
    rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);

    auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
    EXPECT_EQ(std::optional{false}, fr.get_vehicle_amenities().get(kAc));
    EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kUsb));
    EXPECT_EQ("2"sv, fr.get_vehicle_label());
  }

  // Incremental update (copy of the RT timetable): a descriptor without label
  // and without amenities changes nothing ...
  auto rtt2 = rtt;
  {
    auto msg = empty_msg();
    set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), "", "-");
    rt::gtfsrt_update_msg(tt, rtt2, source_idx_t{0}, "", msg, kOptions);

    auto const fr = get_frun(tt, rtt2, "TRIP_1", "10:00:00");
    EXPECT_EQ(std::optional{false}, fr.get_vehicle_amenities().get(kAc));
    EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kUsb));
    EXPECT_EQ("2"sv, fr.get_vehicle_label());
  }

  // ... neither does a report without vehicle ...
  auto rtt3 = rtt;
  {
    auto msg = empty_msg();
    add_tu(msg, "TRIP_1", "10:00:00");
    rt::gtfsrt_update_msg(tt, rtt3, source_idx_t{0}, "", msg, kOptions);

    auto const fr = get_frun(tt, rtt3, "TRIP_1", "10:00:00");
    EXPECT_EQ(std::optional{false}, fr.get_vehicle_amenities().get(kAc));
    EXPECT_EQ("2"sv, fr.get_vehicle_label());
  }

  // ... while an explicitly empty label clears the label.
  auto rtt4 = rtt;
  {
    auto msg = empty_msg();
    add_tu(msg, "TRIP_1", "10:00:00").mutable_vehicle()->set_label("");
    rt::gtfsrt_update_msg(tt, rtt4, source_idx_t{0}, "", msg, kOptions);
    EXPECT_EQ(""sv,
              get_frun(tt, rtt4, "TRIP_1", "10:00:00").get_vehicle_label());
  }

  // The copied-from RT timetable is unchanged.
  EXPECT_EQ("2"sv, get_frun(tt, rtt, "TRIP_1", "10:00:00").get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_two_feeds) {
  using vd = transit_realtime::VehicleDescriptor;

  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  // Feed 1: TripUpdate with a full descriptor.
  {
    auto msg = empty_msg();
    auto& tu = add_tu(msg, "TRIP_1", "10:00:00");
    set_vehicle(tu, "3031", "Au");
    tu.mutable_vehicle()->set_wheelchair_accessible(
        vd::WHEELCHAIR_INACCESSIBLE);
    rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "tu", msg, kOptions);
  }

  auto const check = [&](std::string_view const what) {
    auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
    EXPECT_EQ("3031"sv, fr.get_vehicle_label()) << what;
    EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kAc))
        << what;
    EXPECT_EQ(std::optional{false}, fr.get_vehicle_amenities().get(kUsb))
        << what;
    EXPECT_FALSE(fr[0].is_flag_set(kWheelchairAccessible, event_type::kDep))
        << what;
  };
  check("after TU");

  // Feed 2: VehiclePosition without descriptor.
  {
    auto msg = empty_msg();
    add_vp(msg, true);
    auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "vp",
                                             msg, kVehiclePositions);
    EXPECT_EQ(1, stats.total_entities_success_);
  }
  check("after VP without descriptor");

  // Feed 2: VehiclePosition with an id-only descriptor.
  {
    auto msg = empty_msg();
    add_vp(msg, true).mutable_vehicle()->set_id("service-3-3031");
    rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "vp", msg,
                          kVehiclePositions);
  }
  check("after VP with id-only descriptor");

  // Feed 2 as TripUpdates: without descriptor and with an id-only one.
  {
    auto msg = empty_msg();
    add_tu(msg, "TRIP_1", "10:00:00");
    add_tu(msg, "TRIP_1", "10:00:00").mutable_vehicle()->set_id("x");
    rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "tu2", msg, kOptions);
  }
  check("after TU without / with id-only descriptor");
}

TEST(rt, gtfsrt_vehicle_position_not_at_stop) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  // Position matching fails: the descriptor is not applied.
  auto msg = empty_msg();
  auto& vp = add_vp(msg, false);
  vp.mutable_vehicle()->set_label("3031");
  auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg,
                                           kVehiclePositions);
  EXPECT_EQ(1, stats.vehicle_position_position_not_at_stop_);

  auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  EXPECT_EQ(""sv, fr.get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_label_length) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto msg = empty_msg();
  set_vehicle(add_tu(msg, "TRIP_1", "10:00:00"), std::string(100U, 'x'), "");
  // 63 ASCII bytes, then a 2-byte UTF-8 character across the limit.
  set_vehicle(add_tu(msg, "TRIP_2", "12:00:00"),
              std::string(63U, 'y') + "\xc3\xa9", "");
  rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);

  EXPECT_EQ(std::string(kMaxVehicleLabelLength, 'x'),
            get_frun(tt, rtt, "TRIP_1", "10:00:00").get_vehicle_label());
  EXPECT_EQ(std::string(63U, 'y'),
            get_frun(tt, rtt, "TRIP_2", "12:00:00").get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_amenities_cancelled_and_added) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  // TRIP_2 gets an RT transport first.
  {
    auto msg = empty_msg();
    set_vehicle(add_tu(msg, "TRIP_2", "12:00:00"), "1", "u");
    rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);
  }

  auto msg = empty_msg();

  // Cancelled trip with an RT transport: the vehicle applies.
  auto& cancelled = add_tu(msg, "TRIP_2", "12:00:00");
  cancelled.mutable_trip()->set_schedule_relationship(
      transit_realtime::TripDescriptor_ScheduleRelationship_CANCELED);
  set_vehicle(cancelled, "2", "A");

  // NEW trip: A -> B.
  auto& added = add_tu(msg, "TRIP_NEW", "11:15:00");
  added.mutable_trip()->set_schedule_relationship(
      transit_realtime::TripDescriptor_ScheduleRelationship_NEW);
  added.mutable_trip()->set_route_id("ROUTE_1");
  auto const add_stu = [&](std::string const& stop_id, std::uint32_t seq,
                           std::int64_t time) {
    auto& stu = *added.add_stop_time_update();
    stu.set_stop_sequence(seq);
    stu.set_stop_id(stop_id);
    stu.mutable_arrival()->set_time(time);
    stu.mutable_departure()->set_time(time);
  };
  add_stu("A", 1U, 1691658900);
  add_stu("B", 2U, 1691666100);
  set_vehicle(added, "9", "AU");

  auto const stats =
      rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg, kOptions);
  EXPECT_EQ(2, stats.total_entities_success_);
  EXPECT_EQ(2, stats.vehicle_amenities_parsed_);

  auto found_added = false;
  auto found_cancelled = false;
  for (auto i = 0U; i != rtt.n_rt_transports(); ++i) {
    auto const fr = rt::frun::from_rt(tt, &rtt, rt_transport_idx_t{i});
    if (fr.is_cancelled()) {
      found_cancelled = true;
      EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kAc));
      EXPECT_EQ(std::optional{false}, fr.get_vehicle_amenities().get(kUsb));
      EXPECT_EQ("2"sv, fr.get_vehicle_label());
    } else {
      found_added = true;
      EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kAc));
      EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kUsb));
      EXPECT_EQ("9"sv, fr.get_vehicle_label());
    }
  }
  EXPECT_TRUE(found_added);
  EXPECT_TRUE(found_cancelled);
}

TEST(rt, gtfsrt_vehicle_amenities_vehicle_position) {
  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto msg = empty_msg();
  auto& vd = *add_vp(msg, true).mutable_vehicle();
  vd.set_label("3031");
  vd.MutableExtension(transit_realtime::ovapi_vehicle_descriptor)
      ->set_vehicle_type("A");

  auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg,
                                           kVehiclePositions);
  EXPECT_EQ(1, stats.vehicle_amenities_parsed_);

  auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  ASSERT_TRUE(fr.is_rt());
  EXPECT_EQ(std::optional{true}, fr.get_vehicle_amenities().get(kAc));
  EXPECT_EQ("3031"sv, fr.get_vehicle_label());
}

TEST(rt, gtfsrt_vehicle_wheelchair_accessible) {
  using vd = transit_realtime::VehicleDescriptor;

  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto const is_accessible = [&](rt_timetable const& x,
                                 std::string const& trip_id,
                                 std::string const& start_time) {
    return get_frun(tt, x, trip_id, start_time)[0].is_flag_set(
        kWheelchairAccessible, event_type::kDep);
  };
  auto const wheelchair_arrival = [&](rt_timetable const& x) {
    auto const res = test::raptor_search(
        tt, &x, "A", "B", parse_time("2023-08-10T09:55:00+02:00", "%FT%T%Ez"),
        direction::kForward, routing::all_clasz_allowed(), false, false, false,
        kWheelchairProfile);
    return res.size() == 1U ? res.begin()->arrival_time() : unixtime_t{};
  };

  EXPECT_TRUE(is_accessible(rtt, "TRIP_1", "10:00:00"));
  EXPECT_TRUE(is_accessible(rtt, "TRIP_2", "12:00:00"));
  EXPECT_FALSE(is_accessible(rtt, "TRIP_3", "14:00:00"));
  EXPECT_EQ(sys_days{2023_y / August / 10} + 9h, wheelchair_arrival(rtt));

  auto msg = empty_msg();
  add_tu(msg, "TRIP_1", "10:00:00")
      .mutable_vehicle()
      ->set_wheelchair_accessible(vd::WHEELCHAIR_INACCESSIBLE);
  add_tu(msg, "TRIP_2", "12:00:00")
      .mutable_vehicle()
      ->set_wheelchair_accessible(vd::NO_VALUE);
  add_tu(msg, "TRIP_3", "14:00:00")
      .mutable_vehicle()
      ->set_wheelchair_accessible(vd::WHEELCHAIR_ACCESSIBLE);
  auto const stats = rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg);
  EXPECT_EQ(3, stats.total_entities_success_);

  EXPECT_FALSE(is_accessible(rtt, "TRIP_1", "10:00:00"));
  EXPECT_TRUE(is_accessible(rtt, "TRIP_2", "12:00:00"));
  EXPECT_TRUE(is_accessible(rtt, "TRIP_3", "14:00:00"));

  // The wheelchair profile skips TRIP_1 and takes TRIP_2.
  EXPECT_EQ(sys_days{2023_y / August / 10} + 11h, wheelchair_arrival(rtt));

  // Incremental update: an explicit UNKNOWN restores the static value, a
  // report without a value keeps the override.
  auto rtt2 = rtt;
  auto msg2 = empty_msg();
  add_tu(msg2, "TRIP_1", "10:00:00")
      .mutable_vehicle()
      ->set_wheelchair_accessible(vd::UNKNOWN);
  add_tu(msg2, "TRIP_3", "14:00:00");
  add_tu(msg2, "TRIP_3", "14:00:00").mutable_vehicle()->set_label("7");
  rt::gtfsrt_update_msg(tt, rtt2, source_idx_t{0}, "", msg2);

  EXPECT_TRUE(is_accessible(rtt2, "TRIP_1", "10:00:00"));
  EXPECT_TRUE(is_accessible(rtt2, "TRIP_3", "14:00:00"));
  EXPECT_EQ(sys_days{2023_y / August / 10} + 9h, wheelchair_arrival(rtt2));

  // Repeated overrides: UNKNOWN restores the static value, not the previous
  // override.
  auto msg3 = empty_msg();
  for (auto const w : {vd::WHEELCHAIR_INACCESSIBLE, vd::WHEELCHAIR_ACCESSIBLE,
                       vd::WHEELCHAIR_INACCESSIBLE, vd::NO_VALUE}) {
    add_tu(msg3, "TRIP_3", "14:00:00")
        .mutable_vehicle()
        ->set_wheelchair_accessible(w);
  }
  rt::gtfsrt_update_msg(tt, rtt2, source_idx_t{0}, "", msg3);
  EXPECT_FALSE(is_accessible(rtt2, "TRIP_3", "14:00:00"));
}

TEST(rt, gtfsrt_vehicle_wheelchair_accessible_opt_out) {
  using vd = transit_realtime::VehicleDescriptor;

  auto const tt = load_tt();
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  auto msg = empty_msg();
  auto& v = *add_tu(msg, "TRIP_1", "10:00:00").mutable_vehicle();
  v.set_label("1");
  v.set_wheelchair_accessible(vd::WHEELCHAIR_INACCESSIBLE);
  rt::gtfsrt_update_msg(tt, rtt, source_idx_t{0}, "", msg,
                        {.apply_wheelchair_accessible_ = false});

  auto const fr = get_frun(tt, rtt, "TRIP_1", "10:00:00");
  ASSERT_TRUE(fr.is_rt());
  EXPECT_EQ("1"sv, fr.get_vehicle_label());
  EXPECT_TRUE(fr[0].is_flag_set(kWheelchairAccessible, event_type::kDep));
}

TEST(rt, rt_timetable_set_wheelchair_accessible_per_section) {
  // T1 (A-B, accessible) stays seated into T2 (B-C, not accessible): one
  // transport with per-section wheelchair flags.
  auto const tt = loader::load(mem_dir::read(R"(
# agency.txt
agency_name,agency_url,agency_timezone,agency_lang,agency_phone,agency_id
test,https://test.com,Europe/Berlin,DE,0800123456,AGENCY_1

# stops.txt
stop_id,stop_name,stop_lat,stop_lon,wheelchair_boarding
A,A,1.0,1.0,1
B,B,2.0,2.0,1
C,C,3.0,3.0,1

# calendar_dates.txt
service_id,date,exception_type
SERVICE_1,20230810,1

# routes.txt
route_id,agency_id,route_short_name,route_long_name,route_type
ROUTE_1,AGENCY_1,Route 1,,3

# trips.txt
route_id,service_id,trip_id,trip_headsign,block_id,wheelchair_accessible
ROUTE_1,SERVICE_1,T1,C,B1,1
ROUTE_1,SERVICE_1,T2,C,B1,2

# stop_times.txt
trip_id,arrival_time,departure_time,stop_id,stop_sequence
T1,10:00:00,10:00:00,A,1
T1,11:00:00,11:00:00,B,2
T2,11:05:00,11:05:00,B,1
T2,12:00:00,12:00:00,C,2
)"),
                               {2023_y / August / 9, 2023_y / August / 11});
  auto rtt = rt::create_rt_timetable(tt, date::sys_days{2023_y / August / 10});

  ASSERT_EQ(1U, tt.n_routes());
  auto const r = tt.route_transport_ranges_[route_idx_t{0}].from_;
  auto const rt_t = rtt.add_rt_transport(
      source_idx_t{0}, tt, transport{r, tt.day_idx(2023_y / August / 10)});
  auto const sections = [&]() {
    auto const fr = rt::frun::from_rt(tt, &rtt, rt_t);
    return std::vector<bool>{
        fr[0].is_flag_set(kWheelchairAccessible, event_type::kDep),
        fr[1].is_flag_set(kWheelchairAccessible, event_type::kDep)};
  };

  EXPECT_EQ((std::vector{true, false}), sections());
  rtt.set_wheelchair_accessible(rt_t, true);
  EXPECT_EQ((std::vector{true, true}), sections());
  rtt.set_wheelchair_accessible(rt_t, false);
  EXPECT_EQ((std::vector{false, false}), sections());
  rtt.set_wheelchair_accessible(rt_t, std::nullopt);
  EXPECT_EQ((std::vector{true, false}), sections());
  rtt.set_wheelchair_accessible(rt_t, std::nullopt);  // no override: no-op
  EXPECT_EQ((std::vector{true, false}), sections());
}
