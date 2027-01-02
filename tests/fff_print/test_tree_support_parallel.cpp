#include <catch2/catch_test_macros.hpp>
#include <tbb/global_control.h>

#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Thread.hpp"
#include "test_data.hpp"

#include <array>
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

TriangleMesh make_shelf()
{
    // The upper shelf reaches beyond the lower one. Branches can land on either the shelf or the bed.
    TriangleMesh mesh  = make_cube(30., 30., 3.);
    TriangleMesh post  = make_cube(8., 8., 15.);
    TriangleMesh shelf = make_cube(50., 50., 3.);
    post.translate(11.f, 11.f, 2.f);
    shelf.translate(-10.f, -10.f, 16.f);
    mesh.merge(post);
    mesh.merge(shelf);
    return mesh;
}

DynamicPrintConfig shelf_config(SupportMaterialStyle style, bool bed_only)
{
    DynamicPrintConfig config = Test::default_print_config();
    config.set("enable_support", true);
    config.set("support_on_build_plate_only", bed_only);
    config.set("support_critical_regions_only", false);
    config.set("max_bridge_length", 0.);
    config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTreeAuto));
    config.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(style));
    return config;
}

SupportPaths support_paths(const PrintObject& object)
{
    SupportPaths paths;
    for (const auto* layer : object.support_layers())
        append_paths(layer->support_fills, layer->print_z, paths);
    return paths;
}

SupportPaths slice_shelf(SupportMaterialStyle style, bool bed_only, size_t threads)
{
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, threads);
    Model               model;
    Print               print;
    Test::init_print({make_shelf()}, print, model, shelf_config(style, bed_only));
    REQUIRE(print.objects().size() == 1);
    auto& object = *print.get_object(0);
    object.slice();
    object.generate_support_preview();
    return support_paths(object);
}

std::array<SupportPaths, 2> slice_shelf_pair(size_t threads)
{
    tbb::global_control limit(tbb::global_control::max_allowed_parallelism, threads);
    Model               model;
    Print               print;
    // Independent objects exercise the parallel support pass in Print::process().
    const std::array<double, 2> angles{0., 15.};
    for (size_t i = 0; i < angles.size(); ++i) {
        auto* object = model.add_object();
        object->add_volume(make_shelf());
        object->add_instance()->set_offset(Vec3d(40. + 70. * i, 75., 0.));
        object->ensure_on_bed();
        object->config.set("tree_support_branch_diameter_angle", angles[i]);
    }
    print.set_status_silent();
    print.apply(model, shelf_config(smsTreeSlim, false));
    REQUIRE(print.objects().size() == angles.size());
    print.process();
    std::array<SupportPaths, 2> paths;
    for (size_t i = 0; i < angles.size(); ++i) {
        const auto& object = *print.objects()[i];
        REQUIRE(object.config().tree_support_branch_diameter_angle.value == angles[i]);
        paths[i] = support_paths(object);
    }
    return paths;
}

} // namespace

TEST_CASE("Tree support keeps each object's branch diameter angle during parallel slicing", "[TreeSupport][ParallelDrop][BranchAngle]")
{
    // The pool initialization barrier needs all workers before we limit parallelism.
    name_tbb_thread_pool_threads_set_locale();
    const auto serial = slice_shelf_pair(1);
    REQUIRE_FALSE(serial[0].empty());
    REQUIRE_FALSE(serial[1].empty());
    REQUIRE((serial[0] != serial[1]));
    for (size_t threads : {4, 8}) {
        const auto parallel = slice_shelf_pair(threads);
        for (size_t i = 0; i < serial.size(); ++i) {
            CAPTURE(threads, i);
            REQUIRE(parallel[i].size() == serial[i].size());
            REQUIRE((parallel[i] == serial[i]));
        }
    }
}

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
