#pragma once

#include <cinttypes>
#include <optional>
#include <string_view>

#include "nigiri/loader/gtfs/stop.h"

namespace nigiri {
struct timetable;
}

namespace nigiri::loader {
struct import_context;
}

namespace nigiri::loader::gtfs {

// Traversal time of a pathway without traversal_time (seconds), consistent
// with the street routing (osr foot profile): 1.2 m/s on flat ground, stairs
// take twice as long, escalators 0.5 m/s, elevators 30 s + 5 s per level.
//   length: pathways.txt length or the distance of both stops (meters)
//   levels: level_index difference if both stops have levels
std::uint16_t pathway_duration(unsigned pathway_mode,
                               double length,
                               std::optional<int> stair_count,
                               std::optional<float> levels);

// Reads levels.txt, pathways.txt and the nodes of stops.txt (entrances,
// generic nodes and boarding areas that are not timetable locations) and
// stores
//  - the access from every entrance to the platforms it reaches
//    (ctx.station_access_, boarding areas count as their platform)
//  - the walking time between platforms connected by pathways
//    (ctx.pathway_walks_, replace the generated footpaths).
void read_pathways(timetable const&,
                   import_context&,
                   stops_map_t const&,
                   std::string_view stops_file,
                   std::string_view pathways_file,
                   std::string_view levels_file);

}  // namespace nigiri::loader::gtfs
