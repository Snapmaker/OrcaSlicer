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
// Maximum U-turn connector step between adjacent trimmed wall arcs, expressed
// as a multiple of inner perimeter spacing (~1.05 mm for 0.42 mm spacing).
static constexpr double INTERNAL_WALL_CONNECTOR_MAX_SPACING_MULT = 2.5;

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

bool paths_are_chainable_pair(const ExtrusionPath &a, const ExtrusionPath &b)
{
    return a.role() == b.role()
        && !is_bridge(a.role())
        && std::abs(a.height - b.height) <= 1e-4f
        && !a.is_force_no_extrusion()
        && !b.is_force_no_extrusion()
        && a.can_reverse()
        && b.can_reverse()
        && a.m_top_speed_split_class == b.m_top_speed_split_class;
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

struct EmittedEntity
{
    ExtrusionEntity *entity      = nullptr;
    bool             is_trimmed  = false;
};

struct ChainableArc
{
    ExtrusionPaths paths;
    int            inset_idx = -1;

    const Point &first_point() const { return paths.front().first_point(); }
    const Point &last_point() const { return paths.back().last_point(); }
    void reverse()
    {
        for (ExtrusionPath &p : paths)
            p.reverse();
        std::reverse(paths.begin(), paths.end());
    }
};

bool is_arc_chainable(const ExtrusionEntity *entity)
{
    if (entity == nullptr || entity->is_loop() || entity->is_collection())
        return false;
    if (entity->inset_idx < 0 || !entity->can_reverse())
        return false;

    auto check_path = [](const ExtrusionPath &p) {
        return p.polyline.points.size() >= 2
            && !is_bridge(p.role())
            && !p.is_force_no_extrusion()
            && p.can_reverse();
    };

    if (const auto *path = dynamic_cast<const ExtrusionPath *>(entity))
        return check_path(*path);

    if (const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(entity)) {
        if (mp->paths.empty() || !check_path(mp->paths.front()))
            return false;
        for (size_t i = 1; i < mp->paths.size(); ++i) {
            if (!check_path(mp->paths[i]))
                return false;
            if (!paths_are_chainable_pair(mp->paths.front(), mp->paths[i]))
                return false;
            if (mp->paths[i - 1].last_point() != mp->paths[i].first_point())
                return false;
        }
        return true;
    }

    return false;
}

ExtrusionPath first_path_of(const ExtrusionEntity *entity)
{
    if (const auto *path = dynamic_cast<const ExtrusionPath *>(entity))
        return *path;
    return static_cast<const ExtrusionMultiPath *>(entity)->paths.front();
}

ChainableArc take_chainable_arc(ExtrusionEntity *entity)
{
    ChainableArc arc;
    arc.inset_idx = entity->inset_idx;
    if (auto *path = dynamic_cast<ExtrusionPath *>(entity)) {
        arc.paths.emplace_back(std::move(*path));
    } else if (auto *mp = dynamic_cast<ExtrusionMultiPath *>(entity)) {
        arc.paths = std::move(mp->paths);
    }
    delete entity;
    return arc;
}

ExtrusionEntity *arc_to_entity(ChainableArc &&arc)
{
    if (arc.paths.size() == 1)
        return new ExtrusionPath(std::move(arc.paths.front()));
    auto *mp = new ExtrusionMultiPath();
    mp->paths = std::move(arc.paths);
    mp->inset_idx = arc.inset_idx;
    return mp;
}

// Group contiguous endpoint-matching paths from a single clipped loop/multipath
// so varying-width Arachne arcs stay intact as ExtrusionMultiPath entities and
// closed loops still stitch cleanly across their original seam.
std::vector<ExtrusionPaths> group_contiguous_arcs(ExtrusionPaths &paths, bool wrap_closed)
{
    std::vector<ExtrusionPaths> groups;
    for (ExtrusionPath &p : paths) {
        if (p.polyline.points.size() < 2)
            continue;
        if (!groups.empty()
            && groups.back().back().last_point() == p.first_point()
            && paths_are_chainable_pair(groups.back().back(), p)) {
            groups.back().emplace_back(std::move(p));
        } else {
            ExtrusionPaths group;
            group.emplace_back(std::move(p));
            groups.emplace_back(std::move(group));
        }
    }

    if (wrap_closed) {
        bool joined = true;
        while (joined && groups.size() >= 2) {
            joined = false;
            if (groups.back().back().last_point() == groups.front().front().first_point()
                && paths_are_chainable_pair(groups.back().back(), groups.front().front())) {
                ExtrusionPaths stitched = std::move(groups.back());
                groups.pop_back();
                for (ExtrusionPath &p : groups.front())
                    stitched.emplace_back(std::move(p));
                groups.front() = std::move(stitched);
                joined = true;
                continue;
            }
            for (size_t i = 0; i < groups.size() && !joined; ++i) {
                for (size_t j = 0; j < groups.size(); ++j) {
                    if (i == j)
                        continue;
                    if (groups[i].back().last_point() == groups[j].front().first_point()
                        && paths_are_chainable_pair(groups[i].back(), groups[j].front())) {
                        for (ExtrusionPath &p : groups[j])
                            groups[i].emplace_back(std::move(p));
                        groups.erase(groups.begin() + std::ptrdiff_t(j));
                        joined = true;
                        break;
                    }
                }
            }
        }
    }

    return groups;
}

void emit_grouped_arcs(ExtrusionPaths             &kept_paths,
                       bool                        wrap_closed,
                       coord_t                     min_segment_len,
                       std::vector<EmittedEntity> &out)
{
    merge_compatible_paths(kept_paths, wrap_closed);
    drop_short_non_bridge_stubs(kept_paths, min_segment_len);
    if (kept_paths.empty())
        return;

    for (ExtrusionPaths &group : group_contiguous_arcs(kept_paths, wrap_closed)) {
        if (group.empty())
            continue;
        const bool chainable = !is_bridge(group.front().role());
        if (group.size() == 1) {
            out.push_back({new ExtrusionPath(std::move(group.front())), chainable});
        } else {
            auto *mp = new ExtrusionMultiPath();
            mp->inset_idx = group.front().inset_idx;
            mp->paths = std::move(group);
            out.push_back({mp, chainable});
        }
    }
}

bool connector_is_valid(const Point      &a,
                        const Point      &b,
                        double            max_connector_len_sq,
                        const ExPolygons *connector_bounds,
                        double           &out_dist_sq)
{
    out_dist_sq = (b - a).cast<double>().squaredNorm();
    if (out_dist_sq > max_connector_len_sq)
        return false;
    if (out_dist_sq > 0.0 && connector_bounds != nullptr) {
        if (connector_bounds->empty())
            return false;
        Polyline seg;
        seg.points = {a, b};
        if (!diff_pl(Polylines{seg}, *connector_bounds).empty())
            return false;
    }
    return true;
}

// Chain consecutive trimmed non-bridge arcs with adjacent inset_idx values into
// continuous U-turn ExtrusionMultiPath entities to eliminate retractions and
// travel moves between cut wall ends.
void chain_trimmed_wall_arcs(std::vector<EmittedEntity> &items,
                             coord_t                     max_connector_len,
                             const ExPolygons           *connector_bounds,
                             ExtrusionEntitiesPtr       &out_entities)
{
    out_entities.clear();
    out_entities.reserve(items.size());

    if (max_connector_len <= 0 || items.size() < 2) {
        for (EmittedEntity &item : items)
            out_entities.emplace_back(item.entity);
        return;
    }

    const double max_len_sq = double(max_connector_len) * double(max_connector_len);

    size_t i = 0;
    while (i < items.size()) {
        if (!items[i].is_trimmed || !is_arc_chainable(items[i].entity)) {
            out_entities.emplace_back(items[i].entity);
            ++i;
            continue;
        }

        // Collect a maximal contiguous run of compatible trimmed arcs.
        const ExtrusionPath ref_path = first_path_of(items[i].entity);
        size_t run_end = i + 1;
        while (run_end < items.size()
               && items[run_end].is_trimmed
               && is_arc_chainable(items[run_end].entity)
               && paths_are_chainable_pair(ref_path, first_path_of(items[run_end].entity))) {
            ++run_end;
        }

        const size_t run_len = run_end - i;
        if (run_len < 2) {
            out_entities.emplace_back(items[i].entity);
            i = run_end;
            continue;
        }

        std::vector<ChainableArc> arcs;
        arcs.reserve(run_len);
        for (size_t k = i; k < run_end; ++k)
            arcs.emplace_back(take_chainable_arc(items[k].entity));

        std::vector<bool> used(arcs.size(), false);
        auto find_best_neighbor = [&](const Point &endpoint,
                                      int          curr_inset,
                                      size_t      &best_idx,
                                      bool        &best_rev) -> bool {
            double best_d2 = max_len_sq + 1.0;
            bool   found   = false;
            for (size_t j = 0; j < arcs.size(); ++j) {
                if (used[j] || std::abs(arcs[j].inset_idx - curr_inset) != 1)
                    continue;
                double d2 = 0.0;
                if (connector_is_valid(endpoint, arcs[j].first_point(), max_len_sq, connector_bounds, d2)
                    && d2 < best_d2) {
                    best_d2  = d2;
                    best_idx = j;
                    best_rev = false;
                    found    = true;
                }
                if (connector_is_valid(endpoint, arcs[j].last_point(), max_len_sq, connector_bounds, d2)
                    && d2 < best_d2) {
                    best_d2  = d2;
                    best_idx = j;
                    best_rev = true;
                    found    = true;
                }
            }
            return found;
        };

        for (size_t start = 0; start < arcs.size(); ++start) {
            if (used[start])
                continue;
            used[start] = true;

            ChainableArc chain = std::move(arcs[start]);
            size_t       dummy_idx = 0;
            bool         dummy_rev = false;
            // If the start arc's tail has no valid adjacent neighbor but its
            // head does, reverse it so the chain links immediately.
            if (!find_best_neighbor(chain.last_point(), chain.inset_idx, dummy_idx, dummy_rev)
                && find_best_neighbor(chain.first_point(), chain.inset_idx, dummy_idx, dummy_rev)) {
                chain.reverse();
            }

            int curr_inset = chain.inset_idx;
            while (true) {
                size_t best_idx = 0;
                bool   best_rev = false;
                if (!find_best_neighbor(chain.last_point(), curr_inset, best_idx, best_rev))
                    break;

                used[best_idx] = true;
                if (best_rev)
                    arcs[best_idx].reverse();

                const Point prev_end   = chain.last_point();
                const Point next_start = arcs[best_idx].first_point();
                if (prev_end != next_start) {
                    const ExtrusionPath &prev_p = chain.paths.back();
                    const ExtrusionPath &next_p = arcs[best_idx].paths.front();
                    ExtrusionPath conn(prev_p.role(),
                                       0.5 * (prev_p.mm3_per_mm + next_p.mm3_per_mm),
                                       0.5f * (prev_p.width + next_p.width),
                                       0.5f * (prev_p.height + next_p.height),
                                       false);
                    conn.inset_idx = curr_inset;
                    conn.m_top_speed_split_class = prev_p.m_top_speed_split_class;
                    conn.polyline.points = {prev_end, next_start};
                    chain.paths.emplace_back(std::move(conn));
                }

                for (ExtrusionPath &p : arcs[best_idx].paths)
                    chain.paths.emplace_back(std::move(p));
                curr_inset = arcs[best_idx].inset_idx;
            }

            out_entities.emplace_back(arc_to_entity(std::move(chain)));
        }

        i = run_end;
    }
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
                                     coord_t                    min_segment_len,
                                     coord_t                    max_connector_len,
                                     const ExPolygons          *connector_bounds)
{
    bool any_trimmed = false;
    std::vector<EmittedEntity> emitted;
    emitted.reserve(coll.entities.size());

    for (ExtrusionEntity *entity : coll.entities) {
        if (entity == nullptr)
            continue;

        if (entity->is_collection()) {
            auto *sub = static_cast<ExtrusionEntityCollection *>(entity);
            if (clip_entity_collection_in_place(*sub, safe_core, keep_loops, min_segment_len, max_connector_len, connector_bounds))
                any_trimmed = true;
            if (!sub->empty())
                emitted.push_back({sub, false});
            else
                delete sub;
            continue;
        }

        if (auto *loop = dynamic_cast<ExtrusionLoop *>(entity)) {
            const int eff_inset_idx = loop->inset_idx >= 0
                ? loop->inset_idx
                : (loop->paths.empty() ? -1 : loop->paths.front().inset_idx);
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || loop->paths.empty()) {
                emitted.push_back({loop, false});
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
                emitted.push_back({loop, false});
                continue;
            }

            any_trimmed = true;
            emit_grouped_arcs(kept_paths, /*wrap_closed=*/true, min_segment_len, emitted);
            delete loop;
            continue;
        }

        if (auto *multipath = dynamic_cast<ExtrusionMultiPath *>(entity)) {
            const int eff_inset_idx = multipath->inset_idx >= 0
                ? multipath->inset_idx
                : (multipath->paths.empty() ? -1 : multipath->paths.front().inset_idx);
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || multipath->paths.empty()) {
                emitted.push_back({multipath, false});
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
                emitted.push_back({multipath, false});
                continue;
            }

            any_trimmed = true;
            emit_grouped_arcs(kept_paths, /*wrap_closed=*/false, min_segment_len, emitted);
            delete multipath;
            continue;
        }

        if (auto *path = dynamic_cast<ExtrusionPath *>(entity)) {
            const int eff_inset_idx = path->inset_idx;
            if (eff_inset_idx < 0 || eff_inset_idx < keep_loops || is_bridge(path->role())) {
                emitted.push_back({path, false});
                continue;
            }

            ExtrusionPaths kept_paths;
            if (!clip_single_path(*path, eff_inset_idx, safe_core, min_segment_len, kept_paths)) {
                emitted.push_back({path, false});
                continue;
            }

            any_trimmed = true;
            emit_grouped_arcs(kept_paths, /*wrap_closed=*/false, min_segment_len, emitted);
            delete path;
            continue;
        }

        // Preserve any unknown entity type unmodified.
        emitted.push_back({entity, false});
    }

    if (any_trimmed && max_connector_len > 0) {
        chain_trimmed_wall_arcs(emitted, max_connector_len, connector_bounds, coll.entities);
    } else {
        coll.entities.clear();
        coll.entities.reserve(emitted.size());
        for (EmittedEntity &item : emitted)
            coll.entities.emplace_back(item.entity);
    }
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
                                  coord_t                    min_segment_len,
                                  coord_t                    max_connector_len,
                                  const ExPolygons          *connector_bounds)
{
    if (safe_core.empty() || perimeters.empty() || keep_loops < 0)
        return false;
    if (!has_trimmable_entity(perimeters, keep_loops))
        return false;
    return clip_entity_collection_in_place(perimeters, safe_core, keep_loops, min_segment_len, max_connector_len, connector_bounds);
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
    if (region_config.sparse_infill_density.value >= 100.0)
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

    const coord_t min_segment_len   = inner_spacing;
    const coord_t max_connector_len = coord_t(std::lround(INTERNAL_WALL_CONNECTOR_MAX_SPACING_MULT * double(inner_spacing)));
    ExPolygons    connector_bounds;
    if (max_connector_len > 0) {
        const ExPolygons region_inner = offset_ex(to_expolygons(slices.surfaces), -0.4f * float(inner_spacing));
        const ExPolygons safe_band    = offset_ex(safe_core, 0.75f * float(inner_spacing));
        if (!region_inner.empty() && !safe_band.empty())
            connector_bounds = intersection_ex(region_inner, safe_band);
    }
    if (!clip_perimeters_to_safe_core(perimeters, safe_core, effective_keep, min_segment_len, max_connector_len, &connector_bounds))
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
