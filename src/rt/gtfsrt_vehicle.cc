#include "nigiri/rt/gtfsrt_vehicle.h"

#include <optional>

#include "nigiri/logging.h"
#include "nigiri/rt/rt_timetable.h"

namespace gtfsrt = transit_realtime;

namespace nigiri::rt {

namespace {

// GTFS-RT reference, VehicleDescriptor.wheelchair_accessible: "If provided,
// can overwrite the wheelchair_accessible value from the static GTFS."
// NO_VALUE and UNKNOWN: back to the static value.
std::optional<bool> wheelchair_accessible(gtfsrt::VehicleDescriptor const& vd) {
  switch (vd.wheelchair_accessible()) {
    case gtfsrt::VehicleDescriptor::WHEELCHAIR_ACCESSIBLE: return true;
    case gtfsrt::VehicleDescriptor::WHEELCHAIR_INACCESSIBLE: return false;
    default: return std::nullopt;
  }
}

vehicle_amenities parse_amenities(gtfsrt::VehicleDescriptor const& vd,
                                  gtfsrt_options const& opt,
                                  statistics& stats) {
  if (!opt.parse_vehicle_amenities_) {
    return {};
  }
  try {
    auto const a = opt.parse_vehicle_amenities_(vd);
    if (!a.empty()) {
      ++stats.vehicle_amenities_parsed_;
    }
    return a;
  } catch (std::exception const& e) {
    ++stats.vehicle_amenities_parse_error_;
    log(log_lvl::debug, "rt.gtfs.vehicle",
        "vehicle amenities error (vehicle={}): {}", vd.id(), e.what());
    return {};
  }
}

}  // namespace

void apply_vehicle_descriptor(rt_timetable& rtt,
                              rt_transport_idx_t const rt_t,
                              gtfsrt::VehicleDescriptor const& vd,
                              gtfsrt_options const& opt,
                              statistics& stats) {
  if (vd.has_label()) {
    rtt.set_vehicle_label(rt_t, vd.label());
  }
  if (opt.apply_wheelchair_accessible_ && vd.has_wheelchair_accessible()) {
    rtt.set_wheelchair_accessible(rt_t, wheelchair_accessible(vd));
  }
  if (auto const update = parse_amenities(vd, opt, stats); !update.empty()) {
    auto a = rtt.get_vehicle_amenities(rt_t);
    a.merge(update);
    rtt.set_vehicle_amenities(rt_t, a);
  }
}

}  // namespace nigiri::rt
