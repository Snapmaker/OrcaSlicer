#include <catch2/catch_test_macros.hpp>
#include <tbb/global_control.h>

#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "test_data.hpp"

#include <tuple>
#include <vector>

using namespace Slic3r;

namespace {

using SupportPaths = std::vector<std::tuple<coordf_t, ExtrusionRole, Points>>;

void append_paths(const ExtrusionEntity& entity, coordf_t z, SupportPaths& paths)
{
    if (const auto* collection = dynamic_cast<const ExtrusionEntityCollection*>(&entity)) {
        for (const auto* child : collection->entities)
            append_paths(*child, z, paths);
    } else {
        for (const auto& line : entity.as_polylines())
            paths.emplace_back(z, entity.role(), line.points);
    }
}

SupportPaths slice_shelf(SupportMaterialStyle style, bool bed_only, size_t threads)
{
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, threads);
    // The upper shelf reaches beyond the lower one. Branches can land on either the shelf or the bed.
    TriangleMesh mesh  = make_cube(30., 30., 3.);
    TriangleMesh post  = make_cube(8., 8., 15.);
    TriangleMesh shelf = make_cube(50., 50., 3.);
    post.translate(11.f, 11.f, 2.f);
    shelf.translate(-10.f, -10.f, 16.f);
    mesh.merge(post);
    mesh.merge(shelf);

    DynamicPrintConfig config = Test::default_print_config();
    config.set("enable_support", true);
    config.set("support_on_build_plate_only", bed_only);
    config.set("support_critical_regions_only", false);
    config.set("max_bridge_length", 0.);
    config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTreeAuto));
    config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(style));

    Model model;
    Print print;
    Test::init_print({mesh}, print, model, config);
    REQUIRE(print.objects().size() == 1);
    SupportPaths paths;
    for (auto* object : print.objects()) {
        object->slice();
        object->generate_support_preview();
        for (const auto* layer : object->support_layers())
            append_paths(layer->support_fills, layer->print_z, paths);
    }
    return paths;
}

} // namespace

TEST_CASE("Tree support preserves ordered paths across worker limits", "[TreeSupport][ParallelDrop]")
{
    SupportMaterialStyle style    = smsTreeSlim;
    bool                 bed_only = false;
    SECTION("Slim with model contacts") {}
    SECTION("Strong on the build plate")
    {
        style    = smsTreeStrong;
        bed_only = true;
    }
    SECTION("Hybrid polygon branches") { style = smsTreeHybrid; }

    const auto serial = slice_shelf(style, bed_only, 1);
    REQUIRE_FALSE(serial.empty());
    for (size_t threads : {4, 8, 4}) {
        CAPTURE(threads);
        const auto parallel = slice_shelf(style, bed_only, threads);
        REQUIRE(parallel.size() == serial.size());
        for (size_t i = 0; i < serial.size(); ++i) {
            if (parallel[i] != serial[i]) {
                CAPTURE(i, std::get<0>(serial[i]));
                FAIL("Support role, path order or point sequence changed");
            }
        }
    }
}
