#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/InternalRegionWalls.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <cmath>
#include <memory>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

DynamicPrintConfig base_multimaterial_config(bool enable_limit,
                                             int  keep_loops,
                                             int  wall_loops     = 4,
                                             int  top_layers     = 3,
                                             int  bottom_layers  = 3,
                                             double infill_pct   = 15.0,
                                             bool interface_sh   = false,
                                             PerimeterGeneratorType generator = PerimeterGeneratorType::Classic)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(0.2));
    config.set_key_value("outer_wall_line_width", new ConfigOptionFloatOrPercent(0.42, false));
    config.set_key_value("inner_wall_line_width", new ConfigOptionFloatOrPercent(0.42, false));
    config.set_key_value("sparse_infill_line_width", new ConfigOptionFloatOrPercent(0.45, false));
    config.set_key_value("internal_solid_infill_line_width", new ConfigOptionFloatOrPercent(0.42, false));
    config.set_key_value("wall_loops", new ConfigOptionInt(wall_loops));
    config.set_key_value("alternate_extra_wall", new ConfigOptionBool(false));
    config.set_key_value("only_one_wall_top", new ConfigOptionBool(false));
    config.set_key_value("only_one_wall_first_layer", new ConfigOptionBool(false));
    config.set_key_value("detect_thin_wall", new ConfigOptionBool(false));
    config.set_key_value("elefant_foot_compensation", new ConfigOptionFloat(0.0));
    config.set_key_value("top_shell_layers", new ConfigOptionInt(top_layers));
    config.set_key_value("top_shell_thickness", new ConfigOptionFloat(0.0));
    config.set_key_value("bottom_shell_layers", new ConfigOptionInt(bottom_layers));
    config.set_key_value("bottom_shell_thickness", new ConfigOptionFloat(0.0));
    config.set_key_value("sparse_infill_density", new ConfigOptionPercent(infill_pct));
    config.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
    config.set_key_value("interface_shells", new ConfigOptionBool(interface_sh));
    config.set_key_value("internal_region_wall_loops_enable", new ConfigOptionBool(enable_limit));
    config.set_key_value("internal_region_wall_loops", new ConfigOptionInt(keep_loops));
    if (auto *wg = config.option<ConfigOptionEnum<PerimeterGeneratorType>>("wall_generator"))
        wg->value = generator;

    if (auto *opt = config.option<ConfigOptionStrings>("filament_colour"))
        opt->values = {"#808080", "#101010", "#0000FF", "#FFFF00"};
    if (auto *dia = config.option<ConfigOptionFloats>("filament_diameter"))
        dia->values = {1.75, 1.75, 1.75, 1.75};
    if (auto *noz = config.option<ConfigOptionFloats>("nozzle_diameter"))
        noz->values = {0.4, 0.4, 0.4, 0.4};

    return config;
}

std::unique_ptr<Print> make_touching_blocks(double width_a,
                                            double width_b,
                                            double depth_y,
                                            double height_z,
                                            const DynamicPrintConfig &config,
                                            double gap_x = 0.0,
                                            bool add_center_hole = false,
                                            double hole_radius = 2.0,
                                            bool add_top_step = false)
{
    Model model;
    ModelObject *object = model.add_object();

    auto add_box = [&](double sx, double sy, double sz, double ox, double oy, double oz, int extruder) {
        ModelVolume *vol = object->add_volume(make_cube(sx, sy, sz));
        vol->set_offset(vol->get_offset() + Vec3d(ox, oy, oz));
        vol->config.set("extruder", extruder);
        return vol;
    };

    // Region A (gray): [0, width_a] x [0, depth_y] x [0, height_z]
    add_box(width_a, depth_y, height_z, 0.0, 0.0, 0.0, 1);
    // Region B (black): [width_a + gap_x, width_a + gap_x + width_b] x [0, depth_y] x [0, height_z]
    add_box(width_b, depth_y, height_z, width_a + gap_x, 0.0, 0.0, 2);

    if (add_center_hole) {
        ModelVolume *hole = object->add_volume(make_cylinder(hole_radius, height_z + 1.0));
        hole->set_type(ModelVolumeType::NEGATIVE_VOLUME);
        hole->set_offset(hole->get_offset() + Vec3d(width_a + 0.5 * gap_x, 0.5 * depth_y, -0.5));
    }

    if (add_top_step) {
        // Upper cap covers only Region A (x in [0, width_a]), placing the exposed
        // top shelf edge directly at the internal seam x = width_a.
        add_box(width_a, depth_y, 2.0, 0.0, 0.0, height_z, 1);
    }

    object->add_instance();

    auto print = std::make_unique<Print>();
    print->set_status_silent();
    print->apply(model, config);
    REQUIRE(print->objects().size() == 1);
    print->process();
    return print;
}

double layer_perimeter_volume(const Layer &layer)
{
    double vol = 0.0;
    for (const LayerRegion *lr : layer.regions())
        vol += lr->perimeters.total_volume();
    return vol;
}

double layer_total_volume(const Layer &layer)
{
    double vol = 0.0;
    for (const LayerRegion *lr : layer.regions()) {
        vol += lr->perimeters.total_volume();
        vol += lr->fills.total_volume();
    }
    return vol;
}

double layer_perimeter_length_mm(const Layer &layer)
{
    double len = 0.0;
    for (const LayerRegion *lr : layer.regions()) {
        Polylines pls;
        lr->perimeters.collect_polylines(pls);
        len += unscale<double>(total_length(pls));
    }
    return len;
}

double layer_fill_area_mm2(const Layer &layer)
{
    double area = 0.0;
    for (const LayerRegion *lr : layer.regions())
        for (const Surface &s : lr->fill_surfaces.surfaces)
            area += s.expolygon.area() * (SCALING_FACTOR * SCALING_FACTOR);
    return area;
}

// Count total perimeter segments crossing a horizontal scanline y = y_mm within x in [x_min_mm, x_max_mm],
// measured relative to the bottom-left corner of the layer's lslices bounding box (Print::apply centers objects).
int count_vertical_seam_crossings(const Layer &layer, double y_mm, double x_min_mm, double x_max_mm)
{
    const BoundingBox bbox    = get_extents(layer.lslices);
    const coord_t     ox      = bbox.defined ? bbox.min.x() : 0;
    const coord_t     oy      = bbox.defined ? bbox.min.y() : 0;
    const coord_t     y_sc    = oy + scale_(y_mm);
    const coord_t     x_min_s = ox + scale_(x_min_mm);
    const coord_t     x_max_s = ox + scale_(x_max_mm);
    int               hits    = 0;

    for (const LayerRegion *lr : layer.regions()) {
        Polylines pls;
        lr->perimeters.collect_polylines(pls);
        for (const Polyline &pl : pls) {
            for (size_t i = 1; i < pl.points.size(); ++i) {
                const Point &a = pl.points[i - 1];
                const Point &b = pl.points[i];
                if ((a.y() <= y_sc && b.y() > y_sc) || (b.y() <= y_sc && a.y() > y_sc)) {
                    const double t = double(y_sc - a.y()) / double(b.y() - a.y());
                    const double x = double(a.x()) + t * double(b.x() - a.x());
                    if (x >= double(x_min_s) && x <= double(x_max_s))
                        ++hits;
                }
            }
        }
    }
    return hits;
}

} // namespace

TEST_CASE("InternalRegionWalls: unit clipping preserves overhangs and exterior continuity", "[InternalRegionWalls][Algorithm]")
{
    // Build a 20x20 mm closed square loop at inset_idx = 2.
    Polygon square;
    square.points = {
        Point(scale_(0.0), scale_(0.0)),
        Point(scale_(20.0), scale_(0.0)),
        Point(scale_(20.0), scale_(20.0)),
        Point(scale_(0.0), scale_(20.0)),
    };

    // Safe core cuts strictly through the right edge x = 20 for y in [4, 16].
    ExPolygon core;
    core.contour.points = {
        Point(scale_(15.0), scale_(4.0)),
        Point(scale_(25.0), scale_(4.0)),
        Point(scale_(25.0), scale_(16.0)),
        Point(scale_(15.0), scale_(16.0)),
    };
    const ExPolygons safe_core{core};

    SECTION("Loop with inset_idx < keep_loops is untouched") {
        ExtrusionPath path(erExternalPerimeter, 0.08, 0.42f, 0.2f);
        path.inset_idx = 0;
        path.polyline  = square.split_at_first_point();
        ExtrusionEntityCollection coll;
        coll.append(ExtrusionLoop(std::move(path)));

        REQUIRE_FALSE(clip_perimeters_to_safe_core(coll, safe_core, /*keep_loops=*/1, scale_(0.42)));
        REQUIRE(coll.items_count() == 1);
        REQUIRE(coll.entities.front()->is_loop());
    }

    SECTION("Loop with inset_idx >= keep_loops is clipped once without splitting exterior seam") {
        ExtrusionPath path(erPerimeter, 0.08, 0.42f, 0.2f);
        path.inset_idx = 2;
        path.polyline  = square.split_at_first_point();
        ExtrusionEntityCollection coll;
        coll.append(ExtrusionLoop(std::move(path)));

        REQUIRE(clip_perimeters_to_safe_core(coll, safe_core, /*keep_loops=*/1, scale_(0.42)));
        // Wrap-around merge stitches the exterior segments into a single open path.
        REQUIRE(coll.entities.size() == 1);
        REQUIRE_FALSE(coll.entities.front()->is_loop());
        REQUIRE(coll.entities.front()->inset_idx == 2);
        REQUIRE_THAT(unscale<double>(coll.entities.front()->length()), WithinAbs(80.0 - 12.0, 0.05));
    }

    SECTION("Overhang path inside safe_core is never clipped") {
        ExtrusionPath overhang(erOverhangPerimeter, 0.08, 0.42f, 0.2f);
        overhang.inset_idx = 2;
        overhang.polyline.points = {Point(scale_(20.0), scale_(2.0)), Point(scale_(20.0), scale_(18.0))};
        ExtrusionEntityCollection coll;
        coll.append(std::move(overhang));

        REQUIRE_FALSE(clip_perimeters_to_safe_core(coll, safe_core, /*keep_loops=*/0, scale_(0.42)));
        REQUIRE(coll.entities.size() == 1);
        REQUIRE_THAT(unscale<double>(coll.entities.front()->length()), WithinAbs(16.0, 0.01));
    }
}

namespace {

ExtrusionLoop make_square_loop(double inset_mm, int inset_idx, ExtrusionRole role, float width_mm = 0.42f)
{
    Polygon sq;
    sq.points = {
        Point(scale_(inset_mm), scale_(inset_mm)),
        Point(scale_(20.0 - inset_mm), scale_(inset_mm)),
        Point(scale_(20.0 - inset_mm), scale_(20.0 - inset_mm)),
        Point(scale_(inset_mm), scale_(20.0 - inset_mm)),
    };
    ExtrusionPath path(role, 0.08, width_mm, 0.2f);
    path.inset_idx = inset_idx;
    path.polyline  = sq.split_at_first_point();
    ExtrusionLoop loop(std::move(path));
    loop.inset_idx = inset_idx;
    return loop;
}

void require_multipath_continuous(const ExtrusionMultiPath &mp)
{
    REQUIRE(mp.paths.size() >= 2);
    for (size_t i = 0; i < mp.paths.size(); ++i) {
        REQUIRE(mp.paths[i].polyline.points.size() >= 2);
        if (i > 0)
            REQUIRE(mp.paths[i - 1].last_point() == mp.paths[i].first_point());
    }
}

} // namespace

TEST_CASE("InternalRegionWalls: U-turn chaining links adjacent trimmed arcs safely", "[InternalRegionWalls][Algorithm]")
{
    // Safe core cuts the right edge x in [15, 25], y in [4, 16].
    ExPolygon core;
    core.contour.points = {
        Point(scale_(15.0), scale_(4.0)),
        Point(scale_(25.0), scale_(4.0)),
        Point(scale_(25.0), scale_(16.0)),
        Point(scale_(15.0), scale_(16.0)),
    };
    const ExPolygons safe_core{core};

    ExPolygon bounds_poly;
    bounds_poly.contour.points = {
        Point(scale_(0.1), scale_(0.1)),
        Point(scale_(19.9), scale_(0.1)),
        Point(scale_(19.9), scale_(19.9)),
        Point(scale_(0.1), scale_(19.9)),
    };
    const ExPolygons bounds{bounds_poly};

    SECTION("Three adjacent trimmed inner loops chain into one continuous U-turn ExtrusionMultiPath") {
        ExtrusionEntityCollection coll;
        coll.append(make_square_loop(1.47, 3, erPerimeter));
        coll.append(make_square_loop(1.05, 2, erPerimeter));
        coll.append(make_square_loop(0.63, 1, erPerimeter));
        coll.append(make_square_loop(0.21, 0, erExternalPerimeter));

        REQUIRE(clip_perimeters_to_safe_core(coll, safe_core, /*keep_loops=*/1, scale_(0.42), scale_(1.05), &bounds));
        REQUIRE(coll.entities.size() == 2);

        const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(coll.entities[0]);
        REQUIRE(mp != nullptr);
        require_multipath_continuous(*mp);
        // 3 trimmed arcs + 2 short 0.42 mm connector segments = 5 sub-paths.
        REQUIRE(mp->paths.size() == 5);
        CHECK_THAT(unscale<double>(mp->paths[1].length()), WithinAbs(0.42, 0.01));
        CHECK_THAT(unscale<double>(mp->paths[3].length()), WithinAbs(0.42, 0.01));
        CHECK(coll.entities[1]->is_loop());
        CHECK(coll.entities[1]->inset_idx == 0);
    }

    SECTION("Role mismatch keeps erExternalPerimeter separate from erPerimeter chain") {
        ExtrusionEntityCollection coll;
        coll.append(make_square_loop(1.47, 3, erPerimeter));
        coll.append(make_square_loop(1.05, 2, erPerimeter));
        coll.append(make_square_loop(0.63, 1, erPerimeter));
        coll.append(make_square_loop(0.21, 0, erExternalPerimeter));

        REQUIRE(clip_perimeters_to_safe_core(coll, safe_core, /*keep_loops=*/0, scale_(0.42), scale_(1.05), &bounds));
        REQUIRE(coll.entities.size() == 2);
        const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(coll.entities[0]);
        REQUIRE(mp != nullptr);
        require_multipath_continuous(*mp);
        CHECK(mp->role() == erPerimeter);
        CHECK(coll.entities[1]->role() == erExternalPerimeter);
        CHECK_FALSE(coll.entities[1]->is_loop());
    }

    SECTION("Connector exceeding max_connector_len or leaving bounds is skipped") {
        ExtrusionEntityCollection coll_short_limit;
        coll_short_limit.append(make_square_loop(1.47, 3, erPerimeter));
        coll_short_limit.append(make_square_loop(1.05, 2, erPerimeter));
        REQUIRE(clip_perimeters_to_safe_core(coll_short_limit, safe_core, 1, scale_(0.42), scale_(0.20), &bounds));
        REQUIRE(coll_short_limit.entities.size() == 2);

        const ExPolygons empty_bounds;
        ExtrusionEntityCollection coll_blocked;
        coll_blocked.append(make_square_loop(1.47, 3, erPerimeter));
        coll_blocked.append(make_square_loop(1.05, 2, erPerimeter));
        REQUIRE(clip_perimeters_to_safe_core(coll_blocked, safe_core, 1, scale_(0.42), scale_(1.05), &empty_bounds));
        REQUIRE(coll_blocked.entities.size() == 2);
    }

    SECTION("Non-adjacent inset_idx values and bridge paths do not chain") {
        ExtrusionEntityCollection coll_gap;
        coll_gap.append(make_square_loop(1.47, 3, erPerimeter));
        coll_gap.append(make_square_loop(0.63, 1, erPerimeter));
        REQUIRE(clip_perimeters_to_safe_core(coll_gap, safe_core, 1, scale_(0.42), scale_(1.05), &bounds));
        REQUIRE(coll_gap.entities.size() == 2);

        ExtrusionEntityCollection coll_bridge;
        coll_bridge.append(make_square_loop(1.47, 3, erOverhangPerimeter));
        coll_bridge.append(make_square_loop(1.05, 2, erOverhangPerimeter));
        REQUIRE_FALSE(clip_perimeters_to_safe_core(coll_bridge, safe_core, 1, scale_(0.42), scale_(1.05), &bounds));
        REQUIRE(coll_bridge.entities.size() == 2);
    }

    SECTION("Two-region PrintObject chains trimmed inner walls into one continuous multi-path per region") {
        auto keep_1 = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 1, 4));
        const size_t mid = keep_1->get_object(0)->layers().size() / 2;
        const Layer &layer = *keep_1->get_object(0)->layers()[mid];
        REQUIRE(layer.regions().size() == 2);
        for (const LayerRegion *lr : layer.regions()) {
            REQUIRE(lr->perimeters.entities.size() == 1);
            const auto *island = dynamic_cast<const ExtrusionEntityCollection *>(lr->perimeters.entities.front());
            REQUIRE(island != nullptr);
            // 1 chained ExtrusionMultiPath (loops 3->2->1) + 1 untouched ExtrusionLoop (loop 0).
            REQUIRE(island->entities.size() == 2);
            const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(island->entities[0]);
            REQUIRE(mp != nullptr);
            require_multipath_continuous(*mp);
            CHECK(island->entities[1]->is_loop());
        }
    }
}

TEST_CASE("InternalRegionWalls: side-by-side multi-color blocks reduce interior seam walls", "[InternalRegionWalls][PrintObject]")
{
    auto baseline = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(false, 1, 4));
    auto keep_1   = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 1, 4));
    auto keep_2   = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 2, 4));
    auto keep_0   = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 0, 4));
    auto keep_4   = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 4, 4));

    const size_t mid = baseline->get_object(0)->layers().size() / 2;
    const Layer &l_base = *baseline->get_object(0)->layers()[mid];
    const Layer &l_k1   = *keep_1->get_object(0)->layers()[mid];
    const Layer &l_k2   = *keep_2->get_object(0)->layers()[mid];
    const Layer &l_k0   = *keep_0->get_object(0)->layers()[mid];
    const Layer &l_k4   = *keep_4->get_object(0)->layers()[mid];

    // Internal seam sits at x = 20.0; exterior walls sit at x = 0.0 and x = 40.0.
    CHECK(count_vertical_seam_crossings(l_base, 10.0, 17.5, 22.5) == 8);
    CHECK(count_vertical_seam_crossings(l_k2,   10.0, 17.5, 22.5) == 4);
    CHECK(count_vertical_seam_crossings(l_k1,   10.0, 17.5, 22.5) == 2);
    CHECK(count_vertical_seam_crossings(l_k0,   10.0, 17.5, 22.5) == 0);
    CHECK(count_vertical_seam_crossings(l_k4,   10.0, 17.5, 22.5) == 8);

    // Exterior walls remain 100% preserved (4 loops on left and 4 on right).
    CHECK(count_vertical_seam_crossings(l_k1, 10.0, -0.5, 2.5) == 4);
    CHECK(count_vertical_seam_crossings(l_k1, 10.0, 37.5, 40.5) == 4);
    CHECK(count_vertical_seam_crossings(l_k0, 10.0, -0.5, 2.5) == 4);
    CHECK(count_vertical_seam_crossings(l_k0, 10.0, 37.5, 40.5) == 4);

    // Perimeter length and filament volume decrease monotonically with smaller keep_loops.
    CHECK(layer_perimeter_length_mm(l_k0) < layer_perimeter_length_mm(l_k1));
    CHECK(layer_perimeter_length_mm(l_k1) < layer_perimeter_length_mm(l_k2));
    CHECK(layer_perimeter_length_mm(l_k2) < layer_perimeter_length_mm(l_base));
    CHECK(layer_perimeter_volume(l_k1) < layer_perimeter_volume(l_base));
    CHECK(layer_total_volume(l_k1) < layer_total_volume(l_base));
    CHECK(layer_total_volume(l_k0) < layer_total_volume(l_k1));
    CHECK_THAT(layer_perimeter_volume(l_k4), WithinRel(layer_perimeter_volume(l_base), 1e-6));

    // Report exact net volume (perimeters + fills) for visibility in verbose output.
    CAPTURE(layer_perimeter_length_mm(l_base), layer_perimeter_length_mm(l_k2),
            layer_perimeter_length_mm(l_k1), layer_perimeter_length_mm(l_k0),
            layer_total_volume(l_base), layer_total_volume(l_k2),
            layer_total_volume(l_k1), layer_total_volume(l_k0));

    // Freed wall strip is handed back to fill_surfaces so no empty gap is left.
    CHECK(layer_fill_area_mm2(l_k1) > layer_fill_area_mm2(l_base));
    CHECK(layer_fill_area_mm2(l_k0) > layer_fill_area_mm2(l_k1));

    // First, bottom shell, and top shell layers are skipped completely for quality.
    const size_t n = keep_1->get_object(0)->layers().size();
    for (size_t z : {size_t(0), size_t(1), size_t(2), n - 3, n - 2, n - 1}) {
        DYNAMIC_SECTION("Protected boundary layer z=" << z) {
            CHECK(count_vertical_seam_crossings(*keep_1->get_object(0)->layers()[z], 10.0, 17.5, 22.5) == 8);
        }
    }
}

TEST_CASE("InternalRegionWalls: quality guards skip thin parts, holes, steps, interface_shells, and hollow prints", "[InternalRegionWalls][Quality]")
{
    SECTION("Thin multi-color part is skipped") {
        auto base = make_touching_blocks(1.5, 1.5, 20.0, 6.0, base_multimaterial_config(false, 1, 4));
        auto lim  = make_touching_blocks(1.5, 1.5, 20.0, 6.0, base_multimaterial_config(true,  0, 4));
        const size_t mid = base->get_object(0)->layers().size() / 2;
        CHECK_THAT(layer_perimeter_length_mm(*lim->get_object(0)->layers()[mid]),
                   WithinRel(layer_perimeter_length_mm(*base->get_object(0)->layers()[mid]), 1e-6));
    }

    SECTION("Real vertical hole along the seam keeps all 4 walls around the hole") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 1, 4),
                                        /*gap_x=*/0.0, /*add_center_hole=*/true, /*hole_radius=*/2.0);
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        const Layer &l   = *lim->get_object(0)->layers()[mid];
        // Just outside the left and right edges of the 4 mm diameter hole at (20, 10):
        CHECK(count_vertical_seam_crossings(l, 10.0, 15.8, 18.0) == 4);
        CHECK(count_vertical_seam_crossings(l, 10.0, 22.0, 24.2) == 4);
        // Farther down the same seam inside safe_core, walls are still reduced to 1+1 = 2.
        CHECK(count_vertical_seam_crossings(l, 4.0, 17.5, 22.5) == 2);
    }

    SECTION("Real 0.5 mm air gap is not treated as an internal seam") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 0, 4), /*gap_x=*/0.5);
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[mid], 10.0, 17.5, 23.0) == 8);
    }

    SECTION("Tiny 0.01 mm CAD gap is welded and treated as an internal seam") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 1, 4), /*gap_x=*/0.01);
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[mid], 10.0, 17.5, 22.5) == 2);
    }

    SECTION("Top step protects layers underneath the exposed shelf") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0, base_multimaterial_config(true, 1, 4),
                                        /*gap_x=*/0.0, /*add_center_hole=*/false, /*hole_radius=*/2.0, /*add_top_step=*/true);
        // Layer just below z = 6.0 (the exposed shelf) must stay full 8 walls.
        const size_t under_step = size_t(std::lround(5.6 / 0.2));
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[under_step], 10.0, 17.5, 22.5) == 8);
    }

    SECTION("interface_shells disables internal region wall reduction") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0,
                                        base_multimaterial_config(true, 0, 4, 3, 3, 15.0, /*interface_sh=*/true));
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[mid], 10.0, 17.5, 22.5) == 8);
    }

    SECTION("0% infill clamps keep_loops to at least 1 wall") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0,
                                        base_multimaterial_config(true, 0, 4, 3, 3, /*infill_pct=*/0.0));
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[mid], 10.0, 17.5, 22.5) == 2);
    }

    SECTION("100% infill disables internal region wall reduction") {
        auto lim = make_touching_blocks(20.0, 20.0, 20.0, 6.0,
                                        base_multimaterial_config(true, 0, 4, 3, 3, /*infill_pct=*/100.0));
        const size_t mid = lim->get_object(0)->layers().size() / 2;
        CHECK(count_vertical_seam_crossings(*lim->get_object(0)->layers()[mid], 10.0, 17.5, 22.5) == 8);
    }

    SECTION("Arachne wall generator also reduces interior seam walls safely") {
        auto base = make_touching_blocks(20.0, 20.0, 20.0, 6.0,
                                         base_multimaterial_config(false, 1, 4, 3, 3, 15.0, false, PerimeterGeneratorType::Arachne));
        auto lim  = make_touching_blocks(20.0, 20.0, 20.0, 6.0,
                                         base_multimaterial_config(true,  1, 4, 3, 3, 15.0, false, PerimeterGeneratorType::Arachne));
        const size_t mid = base->get_object(0)->layers().size() / 2;
        const Layer &l_base = *base->get_object(0)->layers()[mid];
        const Layer &l_lim  = *lim->get_object(0)->layers()[mid];
        CHECK(count_vertical_seam_crossings(l_lim, 10.0, 17.5, 22.5) < count_vertical_seam_crossings(l_base, 10.0, 17.5, 22.5));
        CHECK(count_vertical_seam_crossings(l_lim, 10.0, -0.5, 2.5) == 4);
        CHECK(layer_perimeter_volume(l_lim) < layer_perimeter_volume(l_base));
    }
}
