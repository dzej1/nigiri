#pragma once

#include <cstdint>
#include <optional>

namespace nigiri {

// Amenities of the vehicle that serves a trip, as reported by real-time data.
enum class vehicle_amenity : std::uint8_t {
  kAirConditioning,
  kUsbCharging,
  kNumAmenities
};

// Per amenity: unknown, present or absent.
struct vehicle_amenities {
  using bits_t = std::uint16_t;

  static_assert(static_cast<unsigned>(vehicle_amenity::kNumAmenities) <=
                sizeof(bits_t) * 8U);

  static constexpr bits_t bit(vehicle_amenity const a) {
    return static_cast<bits_t>(1U << static_cast<unsigned>(a));
  }

  std::optional<bool> get(vehicle_amenity const a) const {
    return (known_ & bit(a)) == 0U ? std::nullopt
                                   : std::optional{(present_ & bit(a)) != 0U};
  }

  void set(vehicle_amenity const a, bool const present) {
    known_ |= bit(a);
    present_ = static_cast<bits_t>(present ? (present_ | bit(a))
                                           : (present_ & ~bit(a)));
  }

  bool empty() const { return known_ == 0U; }

  friend bool operator==(vehicle_amenities const&,
                         vehicle_amenities const&) = default;

  bits_t known_{0U};
  bits_t present_{0U};
};

}  // namespace nigiri
