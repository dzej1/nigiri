#pragma once

#include "nigiri/loader/gtfs/trip.h"

namespace nigiri::loader::gtfs {

struct route_key_t {
  clasz clasz_;
  stop_seq_t stop_seq_;
  std::array<bitvec, kNumRouteFlags> flags_;
  basic_string<std::uint8_t> bike_stop_rules_;
};

struct route_key_ptr_t {
  clasz clasz_;
  stop_seq_t const* stop_seq_;
  std::array<bitvec const*, kNumRouteFlags> flags_;
  basic_string<std::uint8_t> const* bike_stop_rules_;
};

struct route_key_hash {
  using is_transparent = void;

  cista::hash_t operator()(route_key_t const& x) const {
    auto h = cista::BASE_HASH;
    h = cista::hash_combine(h, cista::hashing<stop_seq_t>{}(x.stop_seq_));
    h = cista::hash_combine(h, x.clasz_);
    for (auto const& f : x.flags_) {
      if (!f.empty()) {
        h = cista::hash_combine(h, cista::hashing<bitvec>{}(f));
      }
    }
    if (!x.bike_stop_rules_.empty()) {
      h = cista::hash_combine(
          h, cista::hashing<basic_string<std::uint8_t>>{}(x.bike_stop_rules_));
    }
    return h;
  }

  cista::hash_t operator()(route_key_ptr_t const& x) const {
    auto h = cista::BASE_HASH;
    h = cista::hash_combine(h, cista::hashing<stop_seq_t>{}(*x.stop_seq_));
    h = cista::hash_combine(h, x.clasz_);
    for (auto const* f : x.flags_) {
      if (f != nullptr && !f->empty()) {
        h = cista::hash_combine(h, cista::hashing<bitvec>{}(*f));
      }
    }
    if (x.bike_stop_rules_ != nullptr && !x.bike_stop_rules_->empty()) {
      h = cista::hash_combine(
          h, cista::hashing<basic_string<std::uint8_t>>{}(*x.bike_stop_rules_));
    }
    return h;
  }
};

struct route_key_equals {
  using is_transparent = void;

  bool operator()(route_key_t const& a, route_key_t const& b) const {
    return std::tie(a.clasz_, a.stop_seq_, a.flags_, a.bike_stop_rules_) ==
           std::tie(b.clasz_, b.stop_seq_, b.flags_, b.bike_stop_rules_);
  }

  bool operator()(route_key_ptr_t const& a, route_key_t const& b) const {
    if (a.clasz_ != b.clasz_ || *a.stop_seq_ != b.stop_seq_) {
      return false;
    }
    for (auto f = 0U; f != kNumRouteFlags; ++f) {
      auto const* pf = a.flags_[f];
      auto const empty_a = pf == nullptr || pf->empty();
      auto const empty_b = b.flags_[f].empty();
      if (empty_a != empty_b) {
        return false;
      }
      if (!empty_a && *pf != b.flags_[f]) {
        return false;
      }
    }
    auto const* ar = a.bike_stop_rules_;
    return ar == nullptr ? b.bike_stop_rules_.empty()
                         : *ar == b.bike_stop_rules_;
  }
};

}  // namespace nigiri::loader::gtfs
