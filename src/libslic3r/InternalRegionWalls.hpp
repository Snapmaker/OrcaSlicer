#ifndef slic3r_InternalRegionWalls_hpp_
#define slic3r_InternalRegionWalls_hpp_

#include "libslic3r.h"
#include "ExPolygon.hpp"

namespace Slic3r {

class ExtrusionEntityCollection;
class Flow;
class Layer;
class PrintConfig;
class PrintObjectConfig;
class PrintRegionConfig;
class SurfaceCollection;

// Parameters controlling quality-preserving internal region wall reduction.
// When enabled, internal boundaries between distinct solid regions of the same
// object keep at most `keep_loops` walls (the inner wall group count), while
// all exterior, sloped, top/bottom shell, overhang, bridge, hole, and thin
// areas keep their full wall count.
struct InternalRegionWallParams
{
    int     keep_loops                   = 1;
    coord_t ext_band_width               = 0;
    coord_t min_segment_len              = 0;
    coord_t min_island_inset             = 0;
    coord_t min_perimeter_infill_spacing = 0;
    coord_t infill_wall_overlap          = 0;
};

// Compute the safe deep-interior XY region on `layer` where reducing internal
// region-to-region walls will not degrade exterior walls, slopes, top/bottom
// solid shells, overhangs, bridges, or real holes.
// Returns empty when the entire layer must be skipped.
ExPolygons compute_internal_region_safe_core(const Layer &layer, coord_t ext_band_width, float union_close_tol);

// Clip perimeter entities in-place against `safe_core`, preserving:
// - all loops with inset_idx < keep_loops,
// - all thin walls / gap fills (inset_idx < 0),
// - all overhang/bridging paths (is_bridge(role)),
// - any loop whose overlap with `safe_core` is shorter than `min_segment_len`.
// When `max_connector_len > 0`, consecutive trimmed non-bridge arcs with
// adjacent `inset_idx` values are chained into continuous U-turn
// ExtrusionMultiPath entities when their endpoints are within
// `max_connector_len` (and, if `connector_bounds` is provided, the short
// connector segment lies wholly inside `*connector_bounds`).
// Returns true if at least one entity was trimmed.
bool clip_perimeters_to_safe_core(ExtrusionEntityCollection &perimeters,
                                  const ExPolygons          &safe_core,
                                  int                        keep_loops,
                                  coord_t                    min_segment_len,
                                  coord_t                    max_connector_len = 0,
                                  const ExPolygons          *connector_bounds  = nullptr);

// High-level entry point called from LayerRegion::make_perimeters().
// Returns true if any internal region wall segment was trimmed and fill
// surfaces were expanded accordingly.
bool apply_internal_region_wall_limit(const Layer               &layer,
                                      const SurfaceCollection   &slices,
                                      const PrintRegionConfig   &region_config,
                                      const PrintObjectConfig   &object_config,
                                      const PrintConfig         &print_config,
                                      const Flow                &ext_perimeter_flow,
                                      const Flow                &perimeter_flow,
                                      const Flow                &solid_infill_flow,
                                      ExtrusionEntityCollection &perimeters,
                                      ExtrusionEntityCollection &thin_fills,
                                      SurfaceCollection         *fill_surfaces,
                                      ExPolygons                *fill_no_overlap);

} // namespace Slic3r

#endif // slic3r_InternalRegionWalls_hpp_
