#include "InternalRegionWalls.hpp"

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExtrusionEntity.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "Flow.hpp"
#include "Layer.hpp"
#include "Polyline.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "Surface.hpp"
#include "SurfaceCollection.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Small closing tolerance (20 um) welds microscopic CAD/STL seam gaps between
// touching separate bodies without closing intentional 0.1+ mm holes or slots.
static constexpr double INTERNAL_WALL_UNION_CLOSE_TOL_MM = 0.02;

bool region_prints_material(const PrintRegionConfig &config)
{
    return config.bottom_shell_layers.value > 0
        || config.top_shell_layers.value > 0
        || config.sparse_infill_density.value > 0.0
        || config.wall_loops.value > 0;
}

ExPolygons layer_solid_union(const Layer &layer, float union_close_tol)
{
    bool all_non_empty_print = true;
    for (const LayerRegion *layerm : layer.regions()) {
        if (layerm != nullptr && !layerm->slices.empty() && !region_prints_material(layerm->region().config())) {
            all_non_empty_print = false;
            break;
        }
    }

    Polygons polys;
    if (all_non_empty_print && !layer.lslices.empty()) {
        polys = to_polygons(layer.lslices);
    } else {
        for (const LayerRegion *layerm : layer.regions()) {
            if (layerm == nullptr || layerm->slices.empty())
                continue;
            if (!region_prints_material(layerm->region().config()))
                continue;
            polygons_append(polys, to_polygons(layerm->slices.surfaces));
        }
    }

    if (polys.empty())
        return {};
    if (union_close_tol > 0.f)
        return closing_ex(polys, union_close_tol);
    return union_ex(polys);
}

ExPolygons intersect_with_neighbor(const ExPolygons &core, const Layer &neighbor, float union_close_tol)
{
    if (core.empty())
        return {};

    ExPolygons neighbor_solid = layer_solid_union(neighbor, union_close_tol);
    if (neighbor_solid.empty())
        return {};

    BoundingBox core_bbox = get_extents(core);
    core_bbox.offset(SCALED_EPSILON);
    const Polygons clipped_neighbor = ClipperUtils::clip_clipper_polygons_with_subject_bbox(neighbor_solid, core_bbox);
    if (clipped_neighbor.empty())
        return {};

    return intersection_ex(core, clipped_neighbor);
}

bool paths_have_compatible_meta(const ExtrusionPath &a, const ExtrusionPath &b)
{
    return a.role() == b.role()
        && std::abs(a.width - b.width) <= 1e-4f
        && std::abs(a.height - b.height) <= 1e-4f
        && std::abs(a.mm3_per_mm - b.mm3_per_mm) <= 1e-6
        && a.inset_idx == b.inset_idx
        && a.is_force_no_extrusion() == b.is_force_no_extrusion()
        && a.can_reverse() == b.can_reverse()
        && a.m_top_speed_split_class == b.m_top_speed_split_class;
}

void merge_compatible_paths(ExtrusionPaths &paths, bool wrap_closed)
{
    if (paths.size() < 2)
        return;

    // First pass: merge consecutive matching paths in-order.
    ExtrusionPaths merged;
    merged.reserve(paths.size());
    for (ExtrusionPath &p : paths) {
        if (p.polyline.points.size() < 2)
            continue;
        if (!merged.empty()
            && paths_have_compatible_meta(merged.back(), p)
            && merged.back().last_point() == p.first_point()) {
            merged.back().polyline.points.insert(
                merged.back().polyline.points.end(),
                p.polyline.points.begin() + 1,
                p.polyline.points.end());
        } else {
            merged.emplace_back(std::move(p));
        }
    }

    // Wrap-around pass for closed loops so cuts only occur at safe_core
    // boundaries, never introducing an artificial seam on the exterior wall.
    if (wrap_closed) {
        bool joined = true;
        while (joined && merged.size() >= 2) {
            joined = false;
            if (paths_have_compatible_meta(merged.back(), merged.front())
                && merged.back().last_point() == merged.front().first_point()) {
                ExtrusionPath stitched = std::move(merged.back());
                merged.pop_back();
                stitched.polyline.points.insert(
                    stitched.polyline.points.end(),
                    merged.front().polyline.points.begin() + 1,
                    merged.front().polyline.points.end());
                merged.front() = std::move(stitched);
                joined = true;
                continue;
            }
            for (size_t i = 0; i < merged.size() && !joined; ++i) {
                for (size_t j = 0; j < merged.size(); ++j) {
                    if (i == j)
                        continue;
                    if (paths_have_compatible_meta(merged[i], merged[j])
                        && merged[i].last_point() == merged[j].first_point()) {
                        merged[i].polyline.points.insert(
                            merged[i].polyline.points.end(),
                            merged[j].polyline.points.begin() + 1,
                            merged[j].polyline.points.end());
                        merged.erase(merged.begin() + std::ptrdiff_t(j));
                        joined = true;
                        break;
                    }
                }
            }
        }
    }

    paths = std::move(merged);
}

void drop_short_non_bridge_stubs(ExtrusionPaths &paths, coord_t min_segment_len)
{
    if (min_segment_len <= 0)
        return;

    paths.erase(
        std::remove_if(paths.begin(), paths.end(), [min_segment_len](const ExtrusionPath &p) {
            if (p.polyline.points.size() < 2)
                return true;
            if (is_bridge(p.role()))
                return false;
            return p.length() < double(min_segment_len);
        }),
        paths.end());
}

bool clip_single_path(const ExtrusionPath &src,
                      int                  eff_inset_idx,
                      const ExPolygons    &safe_core,
                      coord_t              min_segment_len,
                      ExtrusionPaths      &out_paths)
{
    if (src.polyline.points.size() < 2 || is_bridge(src.role())) {
        ExtrusionPath copy(src);
        if (copy.inset_idx < 0)
            copy.inset_idx = eff_inset_idx;
        out_paths.emplace_back(std::move(copy));
        return false;
    }

    const Polylines removed = intersection_pl(Polylines{src.polyline}, safe_core);
    if (removed.empty() || total_length(removed) < double(min_segment_len)) {
        ExtrusionPath copy(src);
        if (copy.inset_idx < 0)
            copy.inset_idx = eff_inset_idx;
        out_paths.emplace_back(std::move(copy));
        return false;
    }

    Polylines kept = diff_pl(Polylines{src.polyline}, safe_core);
    for (Polyline &pl : kept) {
        if (pl.points.size() < 2)
            continue;
        ExtrusionPath piece(std::move(pl), src);
        piece.inset_idx = eff_inset_idx;
        out_paths.emplace_back(std::move(piece));
    }
    return true;
}

bool clip_entity_collection_in_place(ExtrusionEntityCollection &coll,
                                     const ExPolygons          &safe_core,
                                     int                        keep_loops,
                                     coord_t                    min_segment_len)
{
    bool any_trimmed = false;
    ExtrusionEntitiesPtr new_entities;
    new_entities.reserve(coll.entities.size());

    for (ExtrusionEntity *entity : coll.entities) {
        if (entity == nullptr)
            continue;

        if (entity->is_collection()) {
            auto *sub = static_cast<ExtrusionEntityCollection *>(entity);
            if (clip_entity_collection_in_place(*sub, safe_core, keep_loops, min_segment_len))
                any_trimmed = true;
            if (!sub->empty())
                new_entities.emplace_back(sub);
            else
                delete sub;
            continue;
        }

        if (auto *loop = dynamic_cast<ExtrusionLoop *>(entity)) {
            const int eff_inset_idx = loop->inset_idx >= 0
                ? loop->inset_idx
                : (loop->paths.empty() ? -1 : loop->paths.front().inset_idx);
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || loop->paths.empty()) {
                new_entities.emplace_back(loop);
                continue;
            }

            bool loop_trimmed = false;
            ExtrusionPaths kept_paths;
            kept_paths.reserve(loop->paths.size());
            for (const ExtrusionPath &path : loop->paths) {
                if (clip_single_path(path, eff_inset_idx, safe_core, min_segment_len, kept_paths))
                    loop_trimmed = true;
            }

            if (!loop_trimmed) {
                new_entities.emplace_back(loop);
                continue;
            }

            any_trimmed = true;
            merge_compatible_paths(kept_paths, /*wrap_closed=*/true);
            drop_short_non_bridge_stubs(kept_paths, min_segment_len);
            for (ExtrusionPath &p : kept_paths)
                new_entities.emplace_back(new ExtrusionPath(std::move(p)));
            delete loop;
            continue;
        }

        if (auto *multipath = dynamic_cast<ExtrusionMultiPath *>(entity)) {
            const int eff_inset_idx = multipath->inset_idx >= 0
                ? multipath->inset_idx
                : (multipath->paths.empty() ? -1 : multipath->paths.front().inset_idx);
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || multipath->paths.empty()) {
                new_entities.emplace_back(multipath);
                continue;
            }

            bool mp_trimmed = false;
            ExtrusionPaths kept_paths;
            kept_paths.reserve(multipath->paths.size());
            for (const ExtrusionPath &path : multipath->paths) {
                if (clip_single_path(path, eff_inset_idx, safe_core, min_segment_len, kept_paths))
                    mp_trimmed = true;
            }

            if (!mp_trimmed) {
                new_entities.emplace_back(multipath);
                continue;
            }

            any_trimmed = true;
            merge_compatible_paths(kept_paths, /*wrap_closed=*/false);
            drop_short_non_bridge_stubs(kept_paths, min_segment_len);
            for (ExtrusionPath &p : kept_paths)
                new_entities.emplace_back(new ExtrusionPath(std::move(p)));
            delete multipath;
            continue;
        }

        if (auto *path = dynamic_cast<ExtrusionPath *>(entity)) {
            const int eff_inset_idx = path->inset_idx;
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || is_bridge(path->role())) {
                new_entities.emplace_back(path);
                continue;
            }

            ExtrusionPaths kept_paths;
            if (!clip_single_path(*path, eff_inset_idx, safe_core, min_segment_len, kept_paths)) {
                new_entities.emplace_back(path);
                continue;
            }

            any_trimmed = true;
            merge_compatible_paths(kept_paths, /*wrap_closed=*/false);
            drop_short_non_bridge_stubs(kept_paths, min_segment_len);
            for (ExtrusionPath &p : kept_paths)
                new_entities.emplace_back(new ExtrusionPath(std::move(p)));
            delete path;
            continue;
        }

        // Preserve any unknown entity type unmodified.
        new_entities.emplace_back(entity);
    }

    coll.entities = std::move(new_entities);
    return any_trimmed;
}

bool has_trimmable_entity(const ExtrusionEntityCollection &coll, int keep_loops)
{
    for (const ExtrusionEntity *entity : coll.entities) {
        if (entity == nullptr)
            continue;
        if (entity->is_collection()) {
            if (has_trimmable_entity(*static_cast<const ExtrusionEntityCollection *>(entity), keep_loops))
                return true;
            continue;
        }
        int eff_inset_idx = entity->inset_idx;
        if (eff_inset_idx < 0) {
            if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(entity); loop && !loop->paths.empty())
                eff_inset_idx = loop->paths.front().inset_idx;
            else if (const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(entity); mp && !mp->paths.empty())
                eff_inset_idx = mp->paths.front().inset_idx;
        }
        if (eff_inset_idx >= keep_loops && eff_inset_idx >= 0)
            return true;
    }
    return false;
}

} // namespace

ExPolygons compute_internal_region_safe_core(const Layer &layer, coord_t ext_band_width, float union_close_tol)
{
    if (ext_band_width <= 0 || layer.lower_layer == nullptr || layer.upper_layer == nullptr)
        return {};

    // Require conservative top/bottom vertical shell clearance matching the
    // largest shell requirement among non-empty regions on this layer.
    int    protect_top_layers       = 1;
    double protect_top_thickness    = 0.0;
    int    protect_bottom_layers    = 1;
    double protect_bottom_thickness = 0.0;
    for (const LayerRegion *layerm : layer.regions()) {
        if (layerm == nullptr || layerm->slices.empty())
            continue;
        const PrintRegionConfig &rc = layerm->region().config();
        protect_top_layers       = std::max(protect_top_layers, rc.top_shell_layers.value);
        protect_top_thickness    = std::max(protect_top_thickness, rc.top_shell_thickness.value);
        protect_bottom_layers    = std::max(protect_bottom_layers, rc.bottom_shell_layers.value);
        protect_bottom_thickness = std::max(protect_bottom_thickness, rc.bottom_shell_thickness.value);
    }

    ExPolygons core = layer_solid_union(layer, union_close_tol);
    if (core.empty())
        return {};

    // Walk upward across top shell clearance layers. If we reach the top of
    // the object before satisfying clearance, skip the whole layer.
    const coordf_t print_z = layer.print_z;
    const Layer   *upper   = layer.upper_layer;
    int            up_cnt  = 0;
    while (up_cnt < protect_top_layers || (protect_top_thickness > EPSILON && (upper == nullptr || (upper->print_z - print_z) < protect_top_thickness - EPSILON))) {
        if (upper == nullptr)
            return {};
        core = intersect_with_neighbor(core, *upper, union_close_tol);
        if (core.empty())
            return {};
        ++up_cnt;
        if (up_cnt >= protect_top_layers && (protect_top_thickness <= EPSILON || (upper->print_z - print_z) >= protect_top_thickness - EPSILON))
            break;
        upper = upper->upper_layer;
    }

    // Walk downward across bottom shell clearance layers. If we reach the
    // bottom of the object before satisfying clearance, skip the whole layer.
    const coordf_t bottom_z = layer.bottom_z();
    const Layer   *lower    = layer.lower_layer;
    int            dn_cnt   = 0;
    while (dn_cnt < protect_bottom_layers || (protect_bottom_thickness > EPSILON && (lower == nullptr || (bottom_z - lower->bottom_z()) < protect_bottom_thickness - EPSILON))) {
        if (lower == nullptr)
            return {};
        core = intersect_with_neighbor(core, *lower, union_close_tol);
        if (core.empty())
            return {};
        ++dn_cnt;
        if (dn_cnt >= protect_bottom_layers && (protect_bottom_thickness <= EPSILON || (bottom_z - lower->bottom_z()) >= protect_bottom_thickness - EPSILON))
            break;
        lower = lower->lower_layer;
    }

    // Shrink inward away from all exterior walls, slopes, overhangs, and real
    // interior holes by the full wall stack thickness plus safety margin.
    return offset_ex(core, -float(ext_band_width));
}

bool clip_perimeters_to_safe_core(ExtrusionEntityCollection &perimeters,
                                  const ExPolygons          &safe_core,
                                  int                        keep_loops,
                                  coord_t                    min_segment_len)
{
    if (safe_core.empty() || perimeters.empty() || keep_loops < 0)
        return false;
    if (!has_trimmable_entity(perimeters, keep_loops))
        return false;
    return clip_entity_collection_in_place(perimeters, safe_core, keep_loops, min_segment_len);
}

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
                                      ExPolygons                *fill_no_overlap)
{
    if (!object_config.internal_region_wall_loops_enable.value)
        return false;
    if (print_config.spiral_mode.value || object_config.interface_shells.value)
        return false;
    if (region_config.fuzzy_skin.value != FuzzySkinType::None)
        return false;
    if (layer.regions().size() <= 1 || slices.empty() || perimeters.empty())
        return false;
    if (layer.id() == 0 || layer.id() < size_t(std::max(0, object_config.raft_layers.value)))
        return false;
    if (layer.lower_layer == nullptr || layer.upper_layer == nullptr)
        return false;

    const int requested_keep = std::max(0, object_config.internal_region_wall_loops.value);
    // For hollow prints (0% infill), never drop internal walls to zero to
    // prevent colors mixing inside an empty cavity.
    const int effective_keep = (region_config.sparse_infill_density.value <= 0.0)
        ? std::max(1, requested_keep)
        : requested_keep;

    if (!has_trimmable_entity(perimeters, effective_keep))
        return false;

    // Conservative exterior wall band: largest wall count among non-empty
    // regions on this layer plus one extra inner wall spacing safety margin.
    int max_wall_loops = std::max(0, region_config.wall_loops.value);
    if (region_config.alternate_extra_wall.value && layer.id() % 2 == 1 && region_config.sparse_infill_density.value > 0.0)
        ++max_wall_loops;
    for (const LayerRegion *layerm : layer.regions()) {
        if (layerm == nullptr || layerm->slices.empty())
            continue;
        const PrintRegionConfig &rc = layerm->region().config();
        int rc_loops = std::max(0, rc.wall_loops.value);
        if (rc.alternate_extra_wall.value && layer.id() % 2 == 1 && rc.sparse_infill_density.value > 0.0)
            ++rc_loops;
        max_wall_loops = std::max(max_wall_loops, rc_loops);
    }
    if (max_wall_loops <= effective_keep)
        return false;

    const coord_t ext_width     = ext_perimeter_flow.scaled_width();
    const coord_t inner_spacing = perimeter_flow.scaled_spacing();
    const coord_t ext_band_width = ext_width + coord_t(std::max(0, max_wall_loops - 1)) * inner_spacing + inner_spacing;
    const float   union_close_tol = float(scale_(INTERNAL_WALL_UNION_CLOSE_TOL_MM));

    ExPolygons safe_core = compute_internal_region_safe_core(layer, ext_band_width, union_close_tol);
    if (safe_core.empty())
        return false;

    // When removing walls completely (keep_loops == 0), skip tiny buried
    // islands that are too narrow to hold meaningful infill after wall removal.
    if (effective_keep == 0) {
        ExPolygons skip_islands;
        for (const Surface &surface : slices.surfaces) {
            if (offset_ex(surface.expolygon, -float(2 * inner_spacing)).empty())
                skip_islands.emplace_back(surface.expolygon);
        }
        if (!skip_islands.empty()) {
            safe_core = diff_ex(safe_core, skip_islands);
            if (safe_core.empty())
                return false;
        }
    }

    const coord_t min_segment_len = inner_spacing;
    if (!clip_perimeters_to_safe_core(perimeters, safe_core, effective_keep, min_segment_len))
        return false;

    // Expand fill_surfaces and fill_no_overlap into the area freed by removed
    // internal wall loops so no unprinted void is left behind.
    if (fill_surfaces != nullptr || fill_no_overlap != nullptr) {
        Polygons kept_covered;
        perimeters.polygons_covered_by_spacing(kept_covered, 0.f);
        thin_fills.polygons_covered_by_spacing(kept_covered, 0.f);

        const coord_t solid_infill_spacing = solid_infill_flow.scaled_spacing();
        const coord_t min_perimeter_infill_spacing = coord_t(solid_infill_spacing * (1.0 - INSET_OVERLAP_TOLERANCE));

        // Do not apply infill-wall overlap when keep_loops == 0, preventing
        // neighboring filament infills from crossing over the shared boundary.
        coord_t infill_peri_overlap = 0;
        if (effective_keep > 0) {
            const coord_t ref_inset = (effective_keep == 1)
                ? ext_perimeter_flow.scaled_spacing() / 2
                : inner_spacing / 2;
            infill_peri_overlap = coord_t(scale_(region_config.infill_wall_overlap.get_abs_value(
                unscale<double>(ref_inset + solid_infill_spacing / 2))));
        }

        const ExPolygons safe_region_core = intersection_ex(to_expolygons(slices.surfaces), safe_core);
        ExPolygons freed_no_overlap = diff_ex(safe_region_core, kept_covered);
        if (min_perimeter_infill_spacing > 0 && !freed_no_overlap.empty())
            freed_no_overlap = opening_ex(freed_no_overlap, 0.5f * float(min_perimeter_infill_spacing));

        if (!freed_no_overlap.empty()) {
            if (fill_surfaces != nullptr) {
                const ExPolygons freed_with_overlap = (infill_peri_overlap > 0)
                    ? intersection_ex(offset_ex(freed_no_overlap, float(infill_peri_overlap)), safe_region_core)
                    : freed_no_overlap;

                Surfaces preserved;
                ExPolygons internal_ex;
                for (Surface &s : fill_surfaces->surfaces) {
                    if (s.surface_type == stInternal)
                        internal_ex.emplace_back(std::move(s.expolygon));
                    else
                        preserved.emplace_back(std::move(s));
                }
                append(internal_ex, freed_with_overlap);
                internal_ex = union_ex(internal_ex);

                fill_surfaces->clear();
                fill_surfaces->append(std::move(internal_ex), stInternal);
                fill_surfaces->append(preserved);
            }

            if (fill_no_overlap != nullptr) {
                append(*fill_no_overlap, freed_no_overlap);
                *fill_no_overlap = union_ex(*fill_no_overlap);
            }
        }
    }

    return true;
}

} // namespace Slic3r
