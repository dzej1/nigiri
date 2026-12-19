#pragma once

#include "nigiri/rt/gtfsrt_update.h"
#include "nigiri/types.h"

namespace nigiri::rt {

// Merges what one TripUpdate / VehiclePosition descriptor says about the
// vehicle serving `rt_t` into the stored data, field by field:
//  - label: set if present (an empty label clears it), else kept
//  - wheelchair_accessible (if gtfsrt_options::apply_wheelchair_accessible_):
//    ACCESSIBLE / INACCESSIBLE override the RT transport's flag,
//    NO_VALUE / UNKNOWN restore the static value, absent keeps it
//  - amenities: the amenities the hook reports as known replace the stored
//    ones, the others are kept
// Reports without a VehicleDescriptor don't call this (nothing changes).
void apply_vehicle_descriptor(rt_timetable&,
                              rt_transport_idx_t,
                              transit_realtime::VehicleDescriptor const&,
                              gtfsrt_options const&,
                              statistics&);

}  // namespace nigiri::rt
