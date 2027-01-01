#pragma once

#include <cinttypes>
#include <limits>

#include "geo/latlng.h"

namespace nigiri {

// Walking between a station entrance (GTFS stops.txt location_type=2) and a
// platform, the shortest path through the GTFS pathways (pathways.txt).
// Stored for the platform (where trips stop), one entry per entrance.
struct station_access {
  static constexpr auto const kNoPath = std::numeric_limits<std::uint16_t>::max();
  static constexpr auto const kNoLevel = std::numeric_limits<float>::max();

  // Bits of `modes_in_` / `modes_out_`: 1 << GTFS pathway_mode.
  enum pathway_mode : std::uint8_t {
    kWalkway = 1U,
    kStairs = 2U,
    kMovingSidewalk = 3U,
    kEscalator = 4U,
    kElevator = 5U,
    kFareGate = 6U,
    kExitGate = 7U
  };

  friend bool operator==(station_access const&,
                         station_access const&) = default;

  // In: from the entrance to the platform, out: from the platform to the
  // entrance. Seconds, kNoPath if there is none.
  std::uint16_t duration(bool const wheelchair, bool const in) const {
    return wheelchair ? (in ? wheelchair_in_ : wheelchair_out_)
                      : (in ? foot_in_ : foot_out_);
  }

  bool has_mode(bool const in, pathway_mode const m) const {
    return ((in ? modes_in_ : modes_out_) & (1U << m)) != 0U;
  }

  geo::latlng entrance_pos_;
  float entrance_level_{kNoLevel};  // levels.txt level_index
  float platform_level_{kNoLevel};
  std::uint16_t foot_in_{kNoPath};
  std::uint16_t foot_out_{kNoPath};
  std::uint16_t wheelchair_in_{kNoPath};
  std::uint16_t wheelchair_out_{kNoPath};
  std::uint16_t length_in_{0U};  // meters (foot), 0 = unknown
  std::uint16_t length_out_{0U};
  std::uint8_t modes_in_{0U};  // pathway modes on the foot path
  std::uint8_t modes_out_{0U};
};

}  // namespace nigiri
