#include <sstream>

#include "gtest/gtest.h"

#include "utl/to_vec.h"

#include "nigiri/loader/gtfs/bike_stop_rules.h"
#include "nigiri/loader/gtfs/files.h"
#include "nigiri/loader/load.h"
#include "nigiri/routing/direct.h"
#include "nigiri/rt/create_rt_timetable.h"
#include "nigiri/rt/frun.h"
#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/rt/rt_timetable.h"
#include "nigiri/timetable.h"

#include "../raptor_search.h"
#include "../rt/util.h"

// Per-stop bike rules: stop_times.txt `bikes_allowed` (0/empty = trip value,
// 1 = allowed, 2 = not allowed, 3 = stay on board only, 4 = board or stay,
// 5 = alight or stay).

using namespace nigiri;
using namespace date;
using namespace std::chrono_literals;
using nigiri::test::raptor_search;

namespace {

constexpr auto const kInOut = bike_stop_rule{true, true};
constexpr auto const kIn = bike_stop_rule{true, false};
constexpr auto const kOut = bike_stop_rule{false, true};
constexpr auto const kNone = bike_stop_rule{false, false};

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

std::vector<bike_stop_rule> route_rules(timetable const& tt,
                                        route_idx_t const r) {
  return utl::to_vec(tt.route_bike_stop_rules_[r]);
}

}  // namespace

TEST(loader, resolve_bike_stop_rules) {
  using loader::gtfs::resolve_bike_stop_rules;
  using loader::gtfs::trip;

  struct resolved {
    bool operator==(resolved const&) const = default;
    bool trip_flag_;
    std::vector<bool> sections_;
    std::vector<bike_stop_rule> rules_;
  };

  auto const resolve = [](std::vector<std::uint8_t> const& values,
                          bool const trip_flag) {
    auto t = trip{route_id_idx_t::invalid(),
                  nullptr,
                  nullptr,
                  "T",
                  translation_idx_t::invalid(),
                  translation_idx_t::invalid(),
                  direction_id_t::invalid(),
                  shape_idx_t::invalid(),
                  {trip_flag, false, false, true},
                  "",
                  false};
    t.stop_seq_.resize(
        values.size(),
        stop{location_idx_t{0U}, true, true, true, true}.value());
    t.stop_bikes_allowed_ =
        utl::to_vec(values, loader::gtfs::parse_stop_bikes_allowed);
    resolve_bike_stop_rules(t);
    EXPECT_TRUE(t.stop_bikes_allowed_.empty());
    return resolved{t.flags_[kBikesAllowed], t.bike_sections_,
                    t.bike_stop_rules_};
  };

  // no values / uniform -> trip flag only
  EXPECT_EQ((resolved{true, {}, {}}), resolve({}, true));
  EXPECT_EQ((resolved{true, {}, {}}), resolve({1, 1, 1}, false));
  EXPECT_EQ((resolved{false, {}, {}}), resolve({2, 2, 2}, true));
  EXPECT_EQ((resolved{true, {}, {}}), resolve({0, 0, 0}, true));
  // last value: no section after it
  EXPECT_EQ((resolved{false, {}, {}}), resolve({0, 0, 1}, false));

  // sections only (rules follow from the sections)
  EXPECT_EQ((resolved{false, {false, false, true}, {}}),
            resolve({2, 2, 1, 1}, false));
  EXPECT_EQ((resolved{false, {true, true, false}, {}}),
            resolve({1, 1, 2, 2}, false));
  EXPECT_EQ((resolved{true, {true, false, true}, {}}),
            resolve({0, 2, 0, 0}, true));

  // board / alight rules per stop
  EXPECT_EQ((resolved{true, {}, {kIn, kNone, kNone, kOut}}),
            resolve({1, 3, 3, 1}, false));
  EXPECT_EQ((resolved{true, {}, {kIn, kIn, kOut, kOut}}),
            resolve({1, 4, 5, 1}, false));
  EXPECT_EQ((resolved{true, {}, {kIn, kIn, kOut, kOut}}),
            resolve({0, 4, 5, 0}, true));
  EXPECT_EQ((resolved{false, {false, true, true}, {kNone, kIn, kNone, kOut}}),
            resolve({2, 4, 3, 1}, false));

  // values > 5 = no information
  EXPECT_EQ((resolved{true, {}, {}}), resolve({9, 9}, true));
}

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
    // Per-stop rules -> never "bikes on all sections", sections are stored.
    EXPECT_FALSE(tt.route_flags_[kBikesAllowed].test(to_idx(r) * 2U));
    EXPECT_TRUE(tt.route_flags_[kBikesAllowed].test(to_idx(r) * 2U + 1U));
    EXPECT_TRUE(tt.is_flag_set(kBikesAllowed, r));
    EXPECT_EQ((std::vector<bool>{true, true, true}),
              utl::to_vec(tt.route_flags_per_section_[kBikesAllowed][r]));
    EXPECT_EQ((std::vector{kIn, kNone, kNone, kOut}), route_rules(tt, r));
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

  // Two stops, one section.
  {
    auto const tt = load_stop_bike_rules("R1,S1,T,,,1", R"(T,10:00:00,10:00:00,A,1,4
T,10:10:00,10:10:00,B,2,4)");
    EXPECT_EQ("", bike_pairs(tt, nullptr, {"A", "B"}));
    EXPECT_EQ((std::vector{kIn, kNone}), route_rules(tt, route_idx_t{0}));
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
    EXPECT_EQ((std::vector{kIn, kInOut, kOut, kInOut, kOut}),
              route_rules(tt, route_idx_t{0}));
  }
}

TEST(routing, bike_stop_rules_frun) {
  auto const tt = load_stop_bike_rules("R1,S1,T,,,", abcd("2", "4", "3", "1"));
  auto const fr =
      rt::frun{tt, nullptr,
               rt::run{.t_ = transport{transport_idx_t{0}, day_idx_t{0}},
                       .stop_range_ = {stop_idx_t{0U}, stop_idx_t{4U}}}};

  // A: no section, B: board only, C: stay only, D: alight
  using alight_board = std::pair<bool, bool>;
  EXPECT_EQ((std::vector<alight_board>{
                {false, false}, {false, true}, {false, false}, {true, false}}),
            utl::to_vec(fr, [](rt::run_stop const& stp) {
              return alight_board{stp.bikes_allowed(event_type::kArr),
                                  stp.bikes_allowed(event_type::kDep)};
            }));

  auto const leg = [&](stop_idx_t const from, stop_idx_t const to) {
    return fr.bikes_allowed({from, static_cast<stop_idx_t>(to + 1U)});
  };
  EXPECT_FALSE(leg(0U, 1U));  // A-B: no section
  EXPECT_FALSE(leg(0U, 3U));  // A-D: no bike boarding at A
  EXPECT_FALSE(leg(1U, 2U));  // B-C: no alighting at C
  EXPECT_TRUE(leg(1U, 3U));  // B-D
  EXPECT_FALSE(leg(2U, 3U));  // C-D: no boarding at C
  EXPECT_FALSE(fr.bikes_allowed({stop_idx_t{1U}, stop_idx_t{2U}}));  // 1 stop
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
  EXPECT_EQ(route_rules(tt, route_idx_t{0}),
            utl::to_vec(rtt.rt_bike_stop_rules_[rt_transport_idx_t{0}]));
  EXPECT_FALSE(rtt.rt_transport_flags_[kBikesAllowed].test(0U));
  EXPECT_EQ("A-C A-D B-C B-D", bike_pairs(tt, &rtt, {"A", "B", "C", "D"}));

  auto const fr = rt::frun::from_rt(tt, &rtt, rt_transport_idx_t{0});
  EXPECT_TRUE(fr.bikes_allowed({stop_idx_t{1U}, stop_idx_t{3U}}));  // B-C
  EXPECT_FALSE(fr.bikes_allowed({stop_idx_t{0U}, stop_idx_t{2U}}));  // A-B
}

TEST(routing, bike_stop_rules_rt_detour) {
  // A changed stop sequence can't map the per-stop rules -> no bikes.
  auto tt = load_stop_bike_rules("R1,S1,T,,,", abcd("1", "4", "5", "1"));
  auto rtt = rt::create_rt_timetable(tt, sys_days{2019_y / May / 1});
  auto const r = route_idx_t{0};
  auto stop_seq = utl::to_vec(tt.route_location_seq_[r]);
  stop_seq.erase(begin(stop_seq) + 1);  // skip B
  auto times = std::vector<delta_t>(stop_seq.size() * 2U - 2U, 0);
  auto const rt_t = rtt.add_rt_transport(
      source_idx_t{0}, tt, transport{transport_idx_t{0}, day_idx_t{0}},
      stop_seq, times);
  EXPECT_TRUE(rtt.rt_bike_stop_rules_[rt_t].empty());
  EXPECT_FALSE(rtt.is_flag_set(kBikesAllowed, rt_t));
  auto const fr = rt::frun::from_rt(tt, &rtt, rt_t);
  EXPECT_FALSE(fr.bikes_allowed({stop_idx_t{0U}, stop_idx_t{3U}}));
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
