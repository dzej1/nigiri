#pragma once

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/types.h"

namespace nigiri::rt {

// Stores what one TripUpdate / VehiclePosition says about the vehicle serving
// `rt_t` (label, wheelchair accessibility, amenities). Each report replaces
// the previous one; `vd == nullptr` (no VehicleDescriptor) resets everything
// to unknown / the static value.
void apply_vehicle_descriptor(rt_timetable&,
                              rt_transport_idx_t,
                              transit_realtime::VehicleDescriptor const* vd,
                              gtfsrt_options const&,
                              statistics&);

}  // namespace nigiri::rt
