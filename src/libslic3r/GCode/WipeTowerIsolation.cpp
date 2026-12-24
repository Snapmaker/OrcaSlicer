// Prime tower material isolation: each filament adhesiveness category owns a walled section of
// the tower, printed only by filaments of that category, so dissimilar materials never stack.
//
// This file holds the isolation-specific bodies for WipeTower2 and ToolOrdering. The call sites in
// WipeTower2.cpp and ToolOrdering.cpp are kept to a few lines each so that the feature stays easy
// to carry across upstream changes to those files. See docs/prime_tower_isolation_design.md.

#include "libslic3r.h"
#include "ClipperUtils.hpp"
#include "Polygon.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "ToolOrdering.hpp"
#include "WipeTower2.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
#include <set>

#include <boost/log/trivial.hpp>

namespace Slic3r {

// Defined in WipeTower2.cpp.
Polylines contrust_gap_for_skip_points(
    const Polygon& polygon, const std::vector<Vec2f>& skip_points, float wt_width, float gap_length, Polygon& insert_skip_polygon);
Polygon generate_rectange_polygon(const Vec2f& wt_box_min, const Vec2f& wt_box_max);

// ---------------------------------------------------------------------------------------------
// WipeTower2
// ---------------------------------------------------------------------------------------------

std::vector<WipeTower2::Section> WipeTower2::get_sections() const
{
    std::vector<Section> out;
    for (const auto& block : m_wipe_tower_blocks)
        out.push_back({block.filament_adhesiveness_category, block.start_depth, block.start_depth + block.depth});
    return out;
}

// Called from plan_tower_new() before the wall type is used. Isolation draws one wall per
// section. Rectangle and rib walls work per section (a rib wall is the footprint rectangle plus
// a fin at each corner, and each fin goes to the section that owns the corner). The cone is a
// skirt printed on every layer by that layer's tool, which would stack categories like the shared
// wall did, so it falls back to rectangle (validate() warns). The internal-ribs depth copy (which
// would extend a section past its last use) does not apply. With a single category there is only
// one section and the tower is printed as configured (see isolation_active()), so decide from the
// categories the toolchanges actually use.
void WipeTower2::isolation_plan_wall_type()
{
    std::set<int> categories;
    for (const WipeTowerInfo& layer : m_plan) {
        for (const auto* changes : {&layer.tool_changes, &layer.local_z_tool_changes})
            for (const WipeTowerInfo::ToolChange& tc : *changes)
                if (tc.old_tool != tc.new_tool) {
                    categories.insert(get_filament_category(tc.old_tool));
                    categories.insert(get_filament_category(tc.new_tool));
                }
    }
    if (categories.size() > 1) {
        if (m_wall_type == (int) WipeTowerWallType::wtwCone)
            m_wall_type = (int) WipeTowerWallType::wtwRectangle;
        m_tower_framework = false;
    }
}

// Called from plan_tower_new() in the rib branch, which squares the footprint from the sum of
// the section depths: under isolation the footprint also carries the spacing between sections.
float WipeTower2::isolation_extra_depth() const
{
    return isolation_active() ? section_spacing() * float(m_wipe_tower_blocks.size() - 1) : 0.f;
}

// Called from generate_wipe_tower_blocks() after the per-layer depths are known. A section's
// depth on a layer is what its purges there and above need (the caller has already made the
// depths non-increasing upwards, as for the stock tower), at least m_min_section_depth; the section
// ends where its category is no longer active. With rib walls the fins brace a section at its
// corners, so every section keeps its largest depth instead (the stock rib tower keeps its full
// footprint too). block.depth, the largest of these, lays out the footprint, so a section that
// shrinks leaves a gap towards the next one and never moves it. Each layer's depth also carries
// the spacing between the sections active on it. Depths are aligned to the line-width grid so that
// align_perimeter() leaves the section walls where they are laid out; otherwise it would push
// neighbouring walls into each other and close the air gap.
void WipeTower2::isolation_layout_blocks()
{
    auto aligned = [this](float depth) { return std::ceil(std::max(depth, m_min_section_depth) / m_perimeter_width) * m_perimeter_width; };
    for (auto& block : m_wipe_tower_blocks)
        block.depth = aligned(block.depth);
    for (size_t layer_id = 0; layer_id < m_plan.size(); ++layer_id) {
        int active = 0;
        m_plan[layer_id].depth = 0;
        for (auto& block : m_wipe_tower_blocks) {
            if (block.layer_depths[layer_id] > WT_EPSILON) {
                block.layer_depths[layer_id] = m_use_rib_wall ? block.depth : aligned(block.layer_depths[layer_id]);
                ++active;
            }
            m_plan[layer_id].depth += block.layer_depths[layer_id];
        }
        if (active > 1)
            m_plan[layer_id].depth += section_spacing() * float(active - 1);
    }
}

// Called from generate_new() on a sparse layer (no toolchange). Only the current tool's category
// can be active here, so every active section (its wall and fill) is printed with the current
// tool. Returns one result per active section; the caller merges them.
std::vector<WipeTower::ToolChangeResult> WipeTower2::isolation_finish_sparse_sections(bool extrude_fill)
{
    std::vector<WipeTower::ToolChangeResult> out;
    for (WipeTowerBlock& block : m_wipe_tower_blocks) {
        if (block.layer_depths[m_cur_layer_id] <= WT_EPSILON) {
            block.finish_depth[m_cur_layer_id] = block.start_depth;
            continue;
        }
        assert(block.filament_adhesiveness_category == get_filament_category(m_current_tool));
        if (block.filament_adhesiveness_category != get_filament_category(m_current_tool))
            BOOST_LOG_TRIVIAL(error) << "WipeTower2 isolation: layer " << m_cur_layer_id << " has no toolchange, but the section of category "
                                     << block.filament_adhesiveness_category << " is active and is printed by filament " << m_current_tool
                                     << " of another category";
        out.emplace_back(finish_block(block, m_current_tool, extrude_fill));
        block.finish_depth[m_cur_layer_id] = block.cur_depth;
    }
    return out;
}

// Called from generate_new() when choosing which filament finishes a section on a toolchange
// layer. Only the section's own category may print it. Prefer the filament that purged into it
// (candidate); otherwise any filament of its category present on this layer, which ToolOrdering
// guarantees exists while the section is active.
int WipeTower2::isolation_finish_filament(const WipeTowerBlock& block, const WipeTowerInfo& layer, int candidate, int fallback)
{
    int filament = candidate;
    if (filament != -1 && get_filament_category(filament) != block.filament_adhesiveness_category)
        filament = -1;
    if (filament == -1) {
        for (const auto& tc : layer.tool_changes) {
            if (get_filament_category(int(tc.new_tool)) == block.filament_adhesiveness_category) { filament = int(tc.new_tool); break; }
            if (get_filament_category(int(tc.old_tool)) == block.filament_adhesiveness_category) { filament = int(tc.old_tool); break; }
        }
    }
    assert(filament != -1 && "isolation: no filament of the section's category on this layer");
    if (filament == -1) {
        BOOST_LOG_TRIVIAL(error) << "WipeTower2 isolation: no filament of category " << block.filament_adhesiveness_category
                                 << " on layer " << m_cur_layer_id << ", its section is printed by filament " << fallback;
        filament = fallback; // keep the output valid in release builds
    }
    return filament;
}

// Called from finish_block(). This section's own wall replaces the shared outer wall. It sits at
// the same X as the old outer wall, one line below and at the end of this section's interior (the
// same convention the shared wall used for the whole tower). With rib walls the outline is the
// whole tower's rib outline clipped to this section's band, so the first section carries the two
// front fins and the last section the two back fins, each printed as part of that section's loop.
// Leaves the entry gap at this layer's toolchange entry points that lie on this section's side
// walls, exactly as the shared outer wall did. Returns the wall paths to extrude and the section's
// brim paths in brim_paths (extruded after the whole wall, see isolation_section_brim()); wall_box
// receives the wall rectangle and the closed wall outline is recorded in m_outer_wall.
Polylines WipeTower2::isolation_section_wall(const WipeTowerBlock& block, WipeTower::box_coordinates& wall_box, Polylines& brim_paths)
{
    wall_box = WipeTower::box_coordinates(
        Vec2f(0.f, block.start_depth - m_perimeter_width),
        m_wipe_tower_width,
        block.layer_depths[m_cur_layer_id] + m_perimeter_width);
    wall_box = align_perimeter(wall_box);
    Polygon wall_polygon = generate_rectange_polygon(wall_box.ld, wall_box.ru);
    if (m_use_rib_wall) {
        // Clip the whole tower's rib outline to this section: its own band, extended outwards past
        // the footprint on the sides where it owns the corners.
        WipeTower::box_coordinates tower_box = align_perimeter(WipeTower::box_coordinates(Vec2f(0.f, 0.f), m_wipe_tower_width, m_wipe_tower_depth));
        Polygon rib_polygon = generate_rib_polygon(tower_box);
        const bool  first = &block == &m_wipe_tower_blocks.front();
        const bool  last  = &block == &m_wipe_tower_blocks.back();
        const float far   = m_rib_length + m_wipe_tower_width + m_wipe_tower_depth;
        Polygon band = generate_rectange_polygon(
            Vec2f(-far, first ? -far : wall_box.ld.y()),
            Vec2f(m_wipe_tower_width + far, last ? m_wipe_tower_depth + far : wall_box.lu.y()));
        Polygons clipped = intersection(Polygons{rib_polygon}, Polygons{band});
        if (!clipped.empty()) {
            wall_polygon = *std::max_element(clipped.begin(), clipped.end(), [](const Polygon& a, const Polygon& b) { return std::abs(a.area()) < std::abs(b.area()); });
            if (m_used_fillet) // round the fins, keep the rectangle's corners (as generate_support_wall_new does)
                wall_polygon = union_({rounding_polygon(wall_polygon), generate_rectange_polygon(wall_box.ld, wall_box.ru)}).front();
        }
    }
    std::vector<Vec2f> skip_points;
    if (m_use_gap_wall && m_cur_layer_id < m_wall_skip_points.size()) {
        for (const Vec2f& pt : m_wall_skip_points[m_cur_layer_id])
            if (pt.y() >= wall_box.ld.y() - WT_EPSILON && pt.y() <= wall_box.lu.y() + WT_EPSILON)
                skip_points.push_back(pt);
    }
    Polygon   insert_skip_polygon;
    Polylines wall_paths = contrust_gap_for_skip_points(wall_polygon, skip_points, m_wipe_tower_width, 2.5f * m_perimeter_width, insert_skip_polygon);
    Polyline wall_line = to_polyline(insert_skip_polygon);
    wall_line.translate(0, scaled(m_y_shift));
    m_outer_wall[m_z_pos].push_back(wall_line);
    isolation_section_brim(block, wall_polygon, brim_paths);
    return wall_paths;
}

// Called from isolation_section_wall(). Each section has its own brim, printed by its own
// material right after its wall (as its own path list, so the wall is finished first). The loops
// the stock tower would draw around the whole footprint (first-layer brim, then the chamfer that
// tapers it into the wall over the next few layers when prime_tower_brim_chamfer is on) are drawn
// around this section's outline. The sections are spaced so that the innermost loop goes all the
// way around (see section_spacing()). The outer loops cannot: on a side shared with a neighbour
// they are clipped at the innermost loop's gap-side line, and that line is extended outwards past
// the footprint as far as the outermost loop (a bar). Every cut loop starts and ends on a bar, so
// it ends on this section's own material, the two neighbours' bars run parallel, and no loose end
// faces the other material. The order the loops and bars are printed in is described below.
void WipeTower2::isolation_section_brim(const WipeTowerBlock& block, const Polygon& outline, Polylines& paths)
{
    const float spacing   = m_perimeter_width - m_layer_height * float(1. - M_PI_4);
    int         loops_num = int((m_wipe_tower_brim_width + spacing / 2.f) / spacing);
    const bool  first_layer = is_first_layer();
    if (!first_layer) {
        const int layer_idx = int(m_layer_info - m_plan.begin());
        if (!m_prime_tower_brim_chamfer || m_first_layer_idx == size_t(-1) || m_first_layer_idx >= m_plan.size())
            loops_num = 0;
        else if (block.layer_depths[layer_idx] != block.layer_depths[m_first_layer_idx])
            loops_num = 0; // stop the chamfer if the section's depth changes (as the stock tower does for the whole tower)
        else {
            const float max_chamfer_width = 3.f;
            loops_num = std::min(loops_num, int(max_chamfer_width / spacing)) - (layer_idx - int(m_first_layer_idx));
        }
    }
    if (loops_num <= 0)
        return;
    if (first_layer) // actual brim width, for the skirt and the preview box (as finish_layer_new does)
        m_wipe_tower_brim_width_real = loops_num * spacing + spacing / 2.f;

    auto record = [this, &paths](Polyline part) {
        Polyline recorded = part;
        recorded.translate(0, scaled(m_y_shift));
        m_outer_wall[m_z_pos].push_back(recorded);
        paths.push_back(std::move(part));
    };

    // The innermost loop goes all the way around. Its gap-side lines (at the outline's x extent,
    // which on the gap side is the plain wall, fins being at the owned corners only) are where the
    // outer loops end and the bars run.
    const bool  first = &block == &m_wipe_tower_blocks.front();
    const bool  last  = &block == &m_wipe_tower_blocks.back();
    const float far   = m_wipe_tower_brim_width + m_rib_length + m_wipe_tower_width + m_wipe_tower_depth;
    Polygon ring = offset(outline, scaled(spacing)).front();
    if (loops_num == 1) {
        record(to_polyline(ring));
        return;
    }
    const BoundingBox ring_bbox = get_extents(ring);
    const float bar_low  = unscaled<float>(ring_bbox.min.y());
    const float bar_high = unscaled<float>(ring_bbox.max.y());
    const float low  = first ? -far : bar_low;
    const float high = last ? m_wipe_tower_depth + far : bar_high;
    Polygon band = generate_rectange_polygon(Vec2f(-far, low), Vec2f(m_wipe_tower_width + far, high));

    // Loop k (k = 1 innermost) clipped to the band: one piece per strip, i.e. one around the owned
    // sides for an end section, or one down each side for a middle section. Clipping a closed
    // polyline can split a piece at the loop's start point; join such pieces back up.
    const coord_t eps = scaled(0.01f);
    auto clipped_loop = [&](int k) {
        Polygon loop = offset(outline, scaled(spacing * float(k))).front();
        Polylines pieces = intersection_pl(Polylines{to_polyline(loop)}, band);
        for (bool joined = true; joined;) {
            joined = false;
            for (size_t i = 0; i < pieces.size() && !joined; ++i)
                for (size_t j = 0; j < pieces.size() && !joined; ++j) {
                    if (i == j) continue;
                    Polyline& a = pieces[i];
                    Polyline& b = pieces[j];
                    if ((a.last_point() - b.first_point()).cwiseAbs().maxCoeff() <= eps) {
                        a.points.insert(a.points.end(), b.points.begin() + 1, b.points.end());
                        pieces.erase(pieces.begin() + j);
                        joined = true;
                    } else if ((a.last_point() - b.last_point()).cwiseAbs().maxCoeff() <= eps) {
                        a.points.insert(a.points.end(), b.points.rbegin() + 1, b.points.rend());
                        pieces.erase(pieces.begin() + j);
                        joined = true;
                    }
                }
        }
        return pieces;
    };
    // The bar's inner end for a piece end on the gap side: on the innermost loop's side line.
    auto bar_inner = [&](const Point& p) {
        const float x = unscaled<float>(p.x()) < m_wipe_tower_width / 2.f ? -spacing : m_wipe_tower_width + spacing;
        return Point::new_scale(Vec2f(x, unscaled<float>(p.y())));
    };
    // The piece of loop k on the same strip as point p (same side of the tower, ending on the same
    // bar line), turned so that it starts there.
    auto next_piece = [&](Polylines& pieces, const Point& p) -> Polyline* {
        const bool left = unscaled<float>(p.x()) < m_wipe_tower_width / 2.f;
        for (Polyline& piece : pieces) {
            if (piece.points.size() < 2)
                continue; // already used
            for (bool at_front : {true, false}) {
                const Point& e = at_front ? piece.first_point() : piece.last_point();
                if (std::abs(e.y() - p.y()) <= eps && (unscaled<float>(e.x()) < m_wipe_tower_width / 2.f) == left) {
                    if (!at_front) piece.reverse();
                    return &piece;
                }
            }
        }
        return nullptr;
    };

    // Each strip is one flow: from the innermost loop out along the bar, round the outermost loop,
    // back in along the other bar, then the loops in between as a serpentine from the inside out,
    // each stepping out one spacing along the bar it ends on (retracing that much of the bar). The
    // innermost loop itself leads into the first strip's flow: it starts and ends at the corner
    // the bar leaves from. So the whole brim needs one pickup, and every path end lies on this
    // section's own material.
    std::vector<Polylines> inner_loops;
    for (int k = 2; k < loops_num; ++k)
        inner_loops.push_back(clipped_loop(k));
    bool ring_pending = true;
    for (Polyline& outer : clipped_loop(loops_num)) {
        Polyline flow;
        const Point corner = bar_inner(outer.first_point());
        if (ring_pending) {
            auto at = std::find_if(ring.points.begin(), ring.points.end(), [&](const Point& p) { return (p - corner).cwiseAbs().maxCoeff() <= eps; });
            if (at != ring.points.end()) {
                std::rotate(ring.points.begin(), at, ring.points.end());
                flow = to_polyline(ring); // closed: ends back at the corner
                ring_pending = false;
            }
        }
        if (flow.points.empty())
            flow.points.push_back(corner);
        flow.points.insert(flow.points.end(), outer.points.begin(), outer.points.end());
        flow.points.push_back(bar_inner(outer.last_point()));
        for (Polylines& pieces : inner_loops) {
            Polyline* piece = next_piece(pieces, flow.last_point());
            assert(piece != nullptr);
            if (piece == nullptr)
                break;
            flow.points.insert(flow.points.end(), piece->points.begin(), piece->points.end());
            piece->points.clear(); // used
        }
        record(std::move(flow));
    }
    if (ring_pending) // no strip starts at a ring corner (cannot happen with a rectangular gap side)
        record(to_polyline(ring));
}

// Called from finish_layer_new() on the first layer. The stock tower records how far the rib
// fins reach past the origin so the whole tower is shifted to keep them inside its placement;
// under isolation the brim-only pass gets the same outline, so record it from there.
void WipeTower2::isolation_set_rib_offset(const Polygon& outer_wall)
{
    if (m_use_rib_wall) {
        BoundingBox bbox = get_extents(outer_wall);
        m_rib_offset = Vec2f(-unscaled<float>(bbox.min.x()), -unscaled<float>(bbox.min.y()));
    } else
        m_rib_offset = Vec2f(0.f, 0.f); // rectangle walls start at the tower origin
}

// ---------------------------------------------------------------------------------------------
// ToolOrdering
// ---------------------------------------------------------------------------------------------

int ToolOrdering::filament_category(unsigned int extruder) const
{
    return Slic3r::filament_category(*m_print_config_ptr, extruder);
}

// Called from insert_wipe_tower_extruder(). Every adhesiveness category still active at this
// height (used on this layer or on any layer above) needs a filament of that category on this
// layer, so that its section of the tower is printed by its own material. Walk top-down and
// remember the filament seen nearest above for each category; that is the one inserted, so two
// spools of the same material never ping-pong. Only WipeTower2 (non-BBL printers) prints isolated
// sections, so the BBL tower gets no extra toolchanges.
bool ToolOrdering::insert_isolation_extruders()
{
    if (!m_print_config_ptr->prime_tower_isolate_materials || m_is_BBL_printer)
        return false;
    bool changed = false;
    std::map<int, unsigned int> representative; // category -> filament seen nearest above
    for (int i = int(m_layer_tools.size()) - 1; i >= 0; --i) {
        LayerTools& lt = m_layer_tools[i];
        if (lt.extruders.empty())
            continue;
        std::set<int> present;
        for (unsigned int extruder : lt.extruders) {
            int category = filament_category(extruder);
            present.insert(category);
            representative[category] = extruder;
        }
        if (!lt.has_wipe_tower)
            continue;
        bool layer_changed = false;
        for (const auto& [category, extruder] : representative) {
            if (present.count(category) == 0) {
                lt.extruders.emplace_back(extruder);
                layer_changed = true;
            }
        }
        if (layer_changed) {
            sort_remove_duplicates(lt.extruders);
            changed = true;
        }
    }
    return changed;
}

} // namespace Slic3r
