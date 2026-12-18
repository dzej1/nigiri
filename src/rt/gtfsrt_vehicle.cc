#include "nigiri/rt/gtfsrt_vehicle.h"

#include <optional>

#include "nigiri/logging.h"
#include "nigiri/rt/rt_timetable.h"

namespace gtfsrt = transit_realtime;

namespace nigiri::rt {

namespace {

// GTFS-RT reference, VehicleDescriptor.wheelchair_accessible: "If provided,
// can overwrite the wheelchair_accessible value from the static GTFS."
// NO_VALUE and UNKNOWN keep the static value.
std::optional<bool> wheelchair_accessible(gtfsrt::VehicleDescriptor const* vd) {
  if (vd == nullptr || !vd->has_wheelchair_accessible()) {
    return std::nullopt;
  }
  switch (vd->wheelchair_accessible()) {
    case gtfsrt::VehicleDescriptor::WHEELCHAIR_ACCESSIBLE: return true;
    case gtfsrt::VehicleDescriptor::WHEELCHAIR_INACCESSIBLE: return false;
    default: return std::nullopt;
  }
}

vehicle_amenities amenities(gtfsrt::VehicleDescriptor const* vd,
                            gtfsrt_options const& opt,
                            statistics& stats) {
  if (vd == nullptr || !opt.parse_vehicle_amenities_) {
    return {};
  }
  try {
    auto const a = opt.parse_vehicle_amenities_(*vd);
    if (!a.empty()) {
      ++stats.vehicle_amenities_;
    }
    return a;
  } catch (std::exception const& e) {
    ++stats.vehicle_amenities_error_;
    log(log_lvl::debug, "rt.gtfs.vehicle",
        "vehicle amenities error (vehicle={}): {}", vd->id(), e.what());
    return {};
  }
}

}  // namespace

void apply_vehicle_descriptor(rt_timetable& rtt,
                              rt_transport_idx_t const rt_t,
                              gtfsrt::VehicleDescriptor const* vd,
                              gtfsrt_options const& opt,
                              statistics& stats) {
  rtt.set_vehicle_label(rt_t, vd != nullptr && vd->has_label()
                                  ? std::string_view{vd->label()}
                                  : std::string_view{});
  rtt.set_flag(kWheelchairAccessible, rt_t, wheelchair_accessible(vd));
  rtt.set_vehicle_amenities(rt_t, amenities(vd, opt, stats));
}

}  // namespace nigiri::rt
