#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/PerimeterGenerator.hpp"

using namespace Slic3r;

TEST_CASE("Sacrificial counterbore fills the center without unsupported hole walls", "[PerimeterGenerator][Counterbore]")
{
    const auto wall_generator  = GENERATE(PerimeterGeneratorType::Classic, PerimeterGeneratorType::Arachne);
    const bool support_enabled = GENERATE(false, true);
    CAPTURE(wall_generator, support_enabled);

    // The counterbore narrows from radius 15 to 5 at this layer.
    // The sacrificial bridge must span the entire lower opening, including its center.
    auto ring = [](double inner_radius) {
        ExPolygon polygon(make_circle_num_segments(scale_(30.), 128));
        Polygon   hole = make_circle_num_segments(scale_(inner_radius), 128);
        hole.make_clockwise();
        polygon.holes.push_back(std::move(hole));
        return ExPolygons{polygon};
    };
    SurfaceCollection slices;
    slices.append(ring(5.), stInternal);
    const ExPolygons  lower_slices = ring(15.);
    LayerRegionPtrs   compatible_regions;
    PrintRegionConfig region_config;
    region_config.counterbore_hole_bridging.value = chbFilled;
    region_config.wall_loops.value                = 3;
    region_config.detect_overhang_wall.value      = true;
    PrintObjectConfig object_config;
    object_config.enable_support.value = support_enabled;
    object_config.wall_generator.value = wall_generator;
    PrintConfig               print_config;
    ExtrusionEntityCollection loops, gap_fill;
    SurfaceCollection         fill_surfaces;
    ExPolygons                fill_no_overlap;
    const Flow                flow(0.42f, 0.2f, 0.4f);
    PerimeterGenerator generator(&slices, &compatible_regions, 0.2, 0.3, flow, &region_config, &object_config, &print_config, false, &loops,
                                 &gap_fill, &fill_surfaces, &fill_no_overlap);
    generator.layer_id      = 1;
    generator.lower_slices  = &lower_slices;
    generator.overhang_flow = Flow::bridging_flow(0.4f, 0.4f);
    if (wall_generator == PerimeterGeneratorType::Arachne)
        generator.process_arachne();
    else
        generator.process_classic();

    const ExPolygons fill = union_ex(to_expolygons(fill_surfaces.surfaces));
    // A disk well inside the lower opening must be completely covered by fill.
    const ExPolygons bridge_core{ExPolygon(make_circle_num_segments(scale_(12.), 128))};
    CHECK(diff_ex(bridge_core, fill).empty());
    // No wall or gap fill may run around the unsupported radius-5 hole.
    REQUIRE_FALSE(loops.empty());
    CHECK(intersection_ex(loops.polygons_covered_by_width(), to_polygons(bridge_core)).empty());
    CHECK(intersection_ex(gap_fill.polygons_covered_by_width(), to_polygons(bridge_core)).empty());
    // The supported outer wall still exists.
    CHECK_FALSE(intersection_ex(loops.polygons_covered_by_width(), to_polygons(ring(28.))).empty());
}
