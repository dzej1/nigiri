#include "nigiri/loader/gtfs/pathways.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <vector>

#include "geo/latlng.h"

#include "utl/enumerate.h"
#include "utl/get_or_create.h"
#include "utl/parser/arg_parser.h"
#include "utl/parser/buf_reader.h"
#include "utl/parser/csv_range.h"
#include "utl/parser/line_range.h"
#include "utl/pipes/for_each.h"
#include "utl/progress_tracker.h"

#include "nigiri/loader/import_context.h"
#include "nigiri/footpath.h"
#include "nigiri/logging.h"
#include "nigiri/station_access.h"
#include "nigiri/timetable.h"

namespace nigiri::loader::gtfs {

namespace {

// Keep in sync with the osr foot profile (osr/routing/profiles/foot.h).
constexpr auto const kWalkSpeed = 1.2;  // m/s
constexpr auto const kStairsTimeFactor = 2.0;
constexpr auto const kEscalatorSpeed = 0.5;  // m/s
constexpr auto const kElevatorWait = 30.0;  // s
constexpr auto const kElevatorPerLevel = 5.0;  // s
// ~0.3 m horizontal per step at 0.5 m/s (Fruin: 0.5-0.6 m/s on stairs)
constexpr auto const kSecondsPerStep = 0.6;
// A level (~4 m) of stairs at ~0.3 m/s / an escalator at 0.25 m/s vertically
constexpr auto const kStairsSecondsPerLevel = 13.0;
constexpr auto const kEscalatorSecondsPerLevel = 16.0;
constexpr auto const kGateSeconds = 5.0;

// Longest pathway walk considered (seconds).
constexpr auto const kMaxDuration = 3600U;

constexpr auto const kUnreached = std::numeric_limits<std::uint32_t>::max();

std::optional<double> parse_number(utl::cstr s) {
  s = s.trim();
  if (s.empty()) {
    return std::nullopt;
  }
  auto x = 0.0;
  utl::parse_arg(s, x);
  return x;
}

struct node {
  std::string_view id_;
  std::string_view parent_;
  unsigned type_{0U};
  std::optional<geo::latlng> pos_;
  std::optional<float> level_;
};

struct edge {
  std::uint32_t to_;
  std::uint16_t duration_;
  std::uint16_t length_;
  std::uint8_t mode_;
};

bool wheelchair_ok(std::uint8_t const mode) {
  return mode != station_access::kStairs && mode != station_access::kEscalator;
}

struct search {
  explicit search(std::size_t const n)
      : dist_(n, kUnreached), pred_(n, kUnreached), pred_edge_(n) {}

  void reset() {
    for (auto const n : touched_) {
      dist_[n] = kUnreached;
      pred_[n] = kUnreached;
    }
    touched_.clear();
  }

  void run(std::vector<std::vector<edge>> const& g,
           std::vector<std::uint32_t> const& sources,
           bool const wheelchair) {
    reset();
    using label = std::pair<std::uint32_t, std::uint32_t>;  // dist, node
    auto pq = std::priority_queue<label, std::vector<label>, std::greater<>>{};
    for (auto const s : sources) {
      if (dist_[s] == kUnreached) {
        touched_.push_back(s);
      }
      dist_[s] = 0U;
      pq.emplace(0U, s);
    }
    while (!pq.empty()) {
      auto const [d, n] = pq.top();
      pq.pop();
      if (d > dist_[n]) {
        continue;
      }
      for (auto const& e : g[n]) {
        if (wheelchair && !wheelchair_ok(e.mode_)) {
          continue;
        }
        auto const next = d + e.duration_;
        if (next > kMaxDuration || next >= dist_[e.to_]) {
          continue;
        }
        if (dist_[e.to_] == kUnreached) {
          touched_.push_back(e.to_);
        }
        dist_[e.to_] = next;
        pred_[e.to_] = n;
        pred_edge_[e.to_] = e;
        pq.emplace(next, e.to_);
      }
    }
  }

  // pathway modes and length on the path to n
  std::pair<std::uint8_t, std::uint32_t> path_info(std::uint32_t n) const {
    auto modes = std::uint8_t{0U};
    auto length = std::uint32_t{0U};
    while (pred_[n] != kUnreached) {
      modes |= static_cast<std::uint8_t>(1U << pred_edge_[n].mode_);
      length += pred_edge_[n].length_;
      n = pred_[n];
    }
    return {modes, length};
  }

  std::vector<std::uint32_t> dist_;
  std::vector<std::uint32_t> pred_;
  std::vector<edge> pred_edge_;
  std::vector<std::uint32_t> touched_;
};

}  // namespace

std::uint16_t pathway_duration(unsigned const pathway_mode,
                               double const length,
                               std::optional<int> const stair_count,
                               std::optional<float> const levels) {
  auto const walk = length / kWalkSpeed;
  auto const n_levels = static_cast<double>(levels.value_or(1.0F));
  auto t = 0.0;
  switch (pathway_mode) {
    case station_access::kStairs:
      t = std::max({walk * kStairsTimeFactor,
                    std::abs(stair_count.value_or(0)) * kSecondsPerStep,
                    n_levels * kStairsSecondsPerLevel});
      break;
    case station_access::kEscalator:
      t = std::max(length / kEscalatorSpeed,
                   n_levels * kEscalatorSecondsPerLevel);
      break;
    case station_access::kElevator:
      t = kElevatorWait + std::max(1.0, n_levels) * kElevatorPerLevel;
      break;
    case station_access::kFareGate: [[fallthrough]];
    case station_access::kExitGate: t = kGateSeconds + walk; break;
    default: t = walk; break;
  }
  return static_cast<std::uint16_t>(std::clamp(std::round(t), 1.0, 65000.0));
}

void read_pathways(timetable const& tt,
                   import_context& ctx,
                   stops_map_t const& stops,
                   std::string_view stops_file,
                   std::string_view pathways_file,
                   std::string_view levels_file) {
  if (pathways_file.empty()) {
    return;
  }

  auto const timer = scoped_timer{"loader.gtfs.pathways"};

  struct csv_pathway {
    utl::csv_col<utl::cstr, UTL_NAME("from_stop_id")> from_;
    utl::csv_col<utl::cstr, UTL_NAME("to_stop_id")> to_;
    utl::csv_col<unsigned, UTL_NAME("pathway_mode")> mode_;
    utl::csv_col<unsigned, UTL_NAME("is_bidirectional")> bidirectional_;
    utl::csv_col<utl::cstr, UTL_NAME("length")> length_;
    utl::csv_col<utl::cstr, UTL_NAME("traversal_time")> traversal_time_;
    utl::csv_col<utl::cstr, UTL_NAME("stair_count")> stair_count_;
  };
  struct pathway {
    std::string_view from_, to_;
    unsigned mode_;
    bool bidirectional_;
    std::optional<double> length_, traversal_time_, stair_count_;
  };
  auto pathways = std::vector<pathway>{};
  auto node_idx = hash_map<std::string_view, std::uint32_t>{};
  auto nodes = std::vector<node>{};
  auto const get_node = [&](std::string_view const id) {
    return utl::get_or_create(node_idx, id, [&]() {
      nodes.push_back(node{.id_ = id,
                           .parent_ = {},
                           .type_ = 0U,
                           .pos_ = std::nullopt,
                           .level_ = std::nullopt});
      return static_cast<std::uint32_t>(nodes.size() - 1U);
    });
  };
  utl::line_range{utl::make_buf_reader(pathways_file)}  //
      | utl::csv<csv_pathway>()  //
      | utl::for_each([&](csv_pathway const& p) {
          auto const from = p.from_->trim().view();
          auto const to = p.to_->trim().view();
          if (from.empty() || to.empty()) {
            return;
          }
          get_node(from);
          get_node(to);
          pathways.push_back(
              pathway{.from_ = from,
                      .to_ = to,
                      .mode_ = *p.mode_,
                      .bidirectional_ = *p.bidirectional_ == 1U,
                      .length_ = parse_number(*p.length_),
                      .traversal_time_ = parse_number(*p.traversal_time_),
                      .stair_count_ = parse_number(*p.stair_count_)});
        });
  if (pathways.empty()) {
    return;
  }

  struct csv_level {
    utl::csv_col<utl::cstr, UTL_NAME("level_id")> id_;
    utl::csv_col<float, UTL_NAME("level_index")> index_;
  };
  auto levels = hash_map<std::string_view, float>{};
  utl::line_range{utl::make_buf_reader(levels_file)}  //
      | utl::csv<csv_level>()  //
      | utl::for_each([&](csv_level const& l) {
          levels.emplace(l.id_->trim().view(), *l.index_);
        });

  struct csv_node {
    utl::csv_col<utl::cstr, UTL_NAME("stop_id")> id_;
    utl::csv_col<unsigned, UTL_NAME("location_type")> location_type_;
    utl::csv_col<utl::cstr, UTL_NAME("parent_station")> parent_station_;
    utl::csv_col<utl::cstr, UTL_NAME("stop_lat")> lat_;
    utl::csv_col<utl::cstr, UTL_NAME("stop_lon")> lon_;
    utl::csv_col<utl::cstr, UTL_NAME("level_id")> level_id_;
  };
  utl::line_range{utl::make_buf_reader(stops_file)}  //
      | utl::csv<csv_node>()  //
      | utl::for_each([&](csv_node const& s) {
          auto const it = node_idx.find(s.id_->trim().view());
          if (it == end(node_idx)) {
            return;
          }
          auto& n = nodes[it->second];
          n.type_ = *s.location_type_;
          n.parent_ = s.parent_station_->trim().view();
          auto const lat = parse_number(*s.lat_);
          auto const lon = parse_number(*s.lon_);
          if (lat.has_value() && lon.has_value()) {
            n.pos_ = geo::latlng{*lat, *lon};
          }
          if (auto const l = levels.find(s.level_id_->trim().view());
              l != end(levels)) {
            n.level_ = l->second;
          }
        });

  // Graph.
  auto fwd = std::vector<std::vector<edge>>(nodes.size());
  auto bwd = std::vector<std::vector<edge>>(nodes.size());
  for (auto const& p : pathways) {
    auto const from = node_idx.at(p.from_);
    auto const to = node_idx.at(p.to_);
    auto const& a = nodes[from];
    auto const& b = nodes[to];
    auto const length =
        p.length_.has_value()
            ? *p.length_
            : (a.pos_.has_value() && b.pos_.has_value()
                   ? geo::distance(*a.pos_, *b.pos_)
                   : 0.0);
    auto const level_diff =
        a.level_.has_value() && b.level_.has_value()
            ? std::optional{std::abs(*a.level_ - *b.level_)}
            : std::nullopt;
    auto const duration =
        p.traversal_time_.has_value() && *p.traversal_time_ > 0.0
            ? static_cast<std::uint16_t>(
                  std::clamp(std::round(*p.traversal_time_), 1.0, 65000.0))
            : pathway_duration(
                  p.mode_, length,
                  p.stair_count_.transform(
                      [](double const x) { return static_cast<int>(x); }),
                  level_diff);
    auto const e = [&](std::uint32_t const x) {
      return edge{
          .to_ = x,
          .duration_ = duration,
          .length_ = static_cast<std::uint16_t>(
              std::clamp(std::round(length), 0.0, 65000.0)),
          .mode_ = static_cast<std::uint8_t>(p.mode_ > 7U ? 1U : p.mode_)};
    };
    fwd[from].push_back(e(to));
    bwd[to].push_back(e(from));
    if (p.bidirectional_) {
      fwd[to].push_back(e(from));
      bwd[from].push_back(e(to));
    }
  }

  // Platforms: stops (location_type 0) and boarding areas (4, the platform is
  // their parent) that are timetable locations.
  auto const lookup_location = [&](std::string_view const id) {
    auto const it = stops.find(std::string{id});
    return it == end(stops) ? location_idx_t::invalid() : it->second;
  };
  auto platform = std::vector<location_idx_t>(nodes.size());
  auto platform_nodes = hash_map<location_idx_t, std::vector<std::uint32_t>>{};
  auto entrances = std::vector<std::uint32_t>{};
  for (auto const [i, n] : utl::enumerate(nodes)) {
    auto l = location_idx_t::invalid();
    switch (n.type_) {
      case 0U: l = lookup_location(n.id_); break;
      case 2U: entrances.push_back(static_cast<std::uint32_t>(i)); break;
      case 4U: l = lookup_location(n.parent_); break;
      default: break;
    }
    platform[i] = l;
    if (l != location_idx_t::invalid()) {
      platform_nodes[l].push_back(static_cast<std::uint32_t>(i));
    }
  }

  auto s = search{nodes.size()};

  // Entrance -> platform access.
  auto n_access = 0U;
  auto access = hash_map<location_idx_t, station_access>{};
  for (auto const e : entrances) {
    if (!nodes[e].pos_.has_value()) {
      continue;
    }
    access.clear();
    auto const get = [&](location_idx_t const l) -> station_access& {
      return utl::get_or_create(access, l, [&]() {
        auto a = station_access{};
        a.entrance_pos_ = *nodes[e].pos_;
        a.entrance_level_ = nodes[e].level_.value_or(station_access::kNoLevel);
        return a;
      });
    };
    for (auto const wheelchair : {false, true}) {
      for (auto const in : {true, false}) {
        s.run(in ? fwd : bwd, {e}, wheelchair);
        for (auto const n : s.touched_) {
          auto const l = platform[n];
          if (l == location_idx_t::invalid()) {
            continue;
          }
          auto& a = get(l);
          auto& d = wheelchair ? (in ? a.wheelchair_in_ : a.wheelchair_out_)
                               : (in ? a.foot_in_ : a.foot_out_);
          if (s.dist_[n] >= d) {
            continue;
          }
          d = static_cast<std::uint16_t>(s.dist_[n]);
          if (!wheelchair) {
            auto const [modes, length] = s.path_info(n);
            (in ? a.modes_in_ : a.modes_out_) = modes;
            (in ? a.length_in_ : a.length_out_) =
                static_cast<std::uint16_t>(std::min(length, 65000U));
            if (in || a.platform_level_ == station_access::kNoLevel) {
              a.platform_level_ =
                  nodes[n].level_.value_or(station_access::kNoLevel);
            }
          }
        }
      }
    }
    for (auto const& [l, a] : access) {
      if (to_idx(l) >= ctx.station_access_.size()) {
        ctx.station_access_.resize(to_idx(l) + 1U);
      }
      ctx.station_access_[l].push_back(a);
      ++n_access;
    }
  }

  // Platform -> platform walks.
  auto n_walks = 0U;
  auto best = hash_map<location_idx_t, std::uint32_t>{};
  for (auto const& [from, sources] : platform_nodes) {
    s.run(fwd, sources, false);
    best.clear();
    for (auto const n : s.touched_) {
      auto const to = platform[n];
      if (to == location_idx_t::invalid() || to == from) {
        continue;
      }
      auto& b = utl::get_or_create(best, to, []() { return kUnreached; });
      b = std::min(b, s.dist_[n]);
    }
    for (auto const& [to, seconds] : best) {
      auto const minutes = std::max(
          1U, static_cast<unsigned>(std::ceil(seconds / 60.0)));
      if (minutes > static_cast<unsigned>(footpath::kMax.count())) {
        continue;
      }
      ctx.pathway_walks_.push_back(
          {from, to, duration_t{static_cast<duration_t::rep>(minutes)}});
      ++n_walks;
    }
  }

  log(log_lvl::info, "loader.gtfs.pathways",
      "{} pathways, {} nodes, {} entrances: {} entrance-platform accesses, {} "
      "platform-platform walks (tt has {} locations)",
      pathways.size(), nodes.size(), entrances.size(), n_access, n_walks,
      tt.n_locations());
}

}  // namespace nigiri::loader::gtfs
