#include "nigiri/loader/gtfs/bike_stop_rules.h"

#include <cassert>

#include "utl/enumerate.h"
#include "utl/helpers/algorithm.h"

namespace nigiri::loader::gtfs {

namespace {

// Rule implied by the sections alone: board at i if section i allows bikes,
// alight at i if section i-1 does. `section(j)` for j in [0, n-1).
template <typename SectionFn>
bike_stop_rule rule_from_sections(SectionFn const& section,
                                  std::size_t const i,
                                  std::size_t const n) {
  return {.in_allowed_ = i + 1U < n && section(i),
          .out_allowed_ = i != 0U && section(i - 1U)};
}

// Drops what the sections already forbid (boarding into a section without
// bikes, alighting from one). Returns true if the remaining rules equal the
// ones implied by the sections (-> no per-stop rules needed).
template <typename SectionFn>
bool normalize(SectionFn const& section, std::span<bike_stop_rule> rules) {
  auto const n = rules.size();
  auto trivial = true;
  for (auto i = 0U; i != n; ++i) {
    auto const implied = rule_from_sections(section, i, n);
    rules[i].in_allowed_ &= implied.in_allowed_;
    rules[i].out_allowed_ &= implied.out_allowed_;
    trivial &= rules[i] == implied;
  }
  return trivial;
}

}  // namespace

stop_bikes_allowed parse_stop_bikes_allowed(std::uint8_t const x) {
  return x > static_cast<std::uint8_t>(stop_bikes_allowed::kAlightOrStay)
             ? stop_bikes_allowed::kTripValue
             : static_cast<stop_bikes_allowed>(x);
}

void resolve_bike_stop_rules(trip& t) {
  auto const raw = std::move(t.stop_bikes_allowed_);
  t.stop_bikes_allowed_ = {};
  t.bike_sections_.clear();
  t.bike_stop_rules_.clear();

  auto const n = t.stop_seq_.size();
  if (raw.empty() || n < 2U || raw.size() != n) {
    return;
  }

  using enum stop_bikes_allowed;
  auto const trip_value = t.flags_[kBikesAllowed] ? kAllowed : kNotAllowed;
  auto sections = std::vector<bool>(n - 1U);
  auto rules = std::vector<bike_stop_rule>(n);
  for (auto i = 0U; i != n; ++i) {
    auto const v = raw[i] == kTripValue ? trip_value : raw[i];
    if (i + 1U != n) {
      sections[i] = v != kNotAllowed;
    }
    rules[i] = {.in_allowed_ = v == kAllowed || v == kBoardOrStay,
                .out_allowed_ =
                    v == kAllowed || v == kNotAllowed || v == kAlightOrStay};
  }

  auto const section = [&](std::size_t const i) { return sections[i]; };
  if (!normalize(section, rules)) {
    t.bike_stop_rules_ = std::move(rules);
  }

  if (utl::all_of(sections, [&](bool const x) { return x == sections[0]; })) {
    t.flags_[kBikesAllowed] = sections[0];
  } else {
    t.bike_sections_ = std::move(sections);
  }
}

bool bike_section(trip const& t, unsigned const section) {
  return t.bike_sections_.empty() ? t.flags_[kBikesAllowed]
                                  : t.bike_sections_[section];
}

void merge_bike_stop_rules(trip_data const& trip_data,
                           std::span<gtfs_trip_idx_t const> trips,
                           bitvec const& sections,
                           std::vector<bike_stop_rule>& out) {
  out.clear();
  if (utl::all_of(trips, [&](gtfs_trip_idx_t const t) {
        return trip_data.get(t).bike_stop_rules_.empty();
      })) {
    return;
  }

  for (auto const [k, t_idx] : utl::enumerate(trips)) {
    auto const& trp = trip_data.get(t_idx);
    auto const n = trp.stop_seq_.size();
    auto const section = [&](std::size_t const j) {
      return bike_section(trp, static_cast<unsigned>(j));
    };
    for (auto i = 0U; i != n; ++i) {
      auto const rule = trp.bike_stop_rules_.empty()
                            ? rule_from_sections(section, i, n)
                            : trp.bike_stop_rules_[i];
      if (k != 0U && i == 0U) {
        out.back().in_allowed_ = rule.in_allowed_;  // joint
      } else {
        out.push_back(rule);
      }
    }
  }

  assert(sections.size() + 1U == out.size());
  auto const section = [&](std::size_t const j) {
    return sections.test(static_cast<bitvec::size_type>(j));
  };
  if (normalize(section, out)) {
    out.clear();
  }
}

}  // namespace nigiri::loader::gtfs
