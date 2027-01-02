#include <catch2/catch_test_macros.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MixedFilament.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/GCodeReader.hpp"

#include "test_data.hpp"

#include <cmath>
#include <cstdlib>
#include <sstream>
#include <iostream>
#include <limits>
#include <string>

using namespace Slic3r;

namespace Slic3r { namespace Test {

// A single cube on extruder 1 of a 2-extruder machine with the wipe tower enabled. The raft
// has one layer and the support/raft base filament is set to extruder 2. A one-layer raft is
// generated as an interface-only support layer that resolves to the object's extruder, so
// the print never changes tools. The raft layer below the object is marked has_wipe_tower
// regardless, which produces a degenerate zero-depth tower without any block;
// WipeTower2::finish_layer_new then builds a zero-height wall polygon and crashes in
// generate_support_wall_new dereferencing an empty union_ result.
static void init_degenerate_raft_print(Print& print)
{
    DynamicPrintConfig config = Test::default_print_config();
    config.set_deserialize_strict({
        { "nozzle_diameter", "0.4,0.4" },
        { "filament_diameter", "1.75,1.75" },
        { "filament_type", "PLA,PLA" },
        { "flush_volumes_matrix", "0,140,140,0" },
        { "enable_prime_tower", true },
        { "raft_layers", 1 },
        { "support_filament", 2 },
        { "machine_start_gcode", "" },
        // Relative-E Marlin flavor for a non-BBL printer requires G92 E0 at each layer
        // (Print::validate), while the wipe tower itself requires relative addressing.
        { "layer_change_gcode", "G92 E0" }
        });

    Model model;
    ModelObject* object = model.add_object();
    object->name = "cube.stl";
    object->add_volume(make_cube(20., 20., 10.));
    object->add_instance();
    object->ensure_on_bed();
    object->config.set("extruder", 1);

    print.set_status_silent();
    print.is_BBL_printer() = false; // make sure the WipeTower2 code path is taken
    print.apply(model, config);
    const StringObjectException validation = print.validate();
    INFO("validate() error: " << validation.string);
    REQUIRE(validation.string.empty());
}

// Two cubes on extruders 2 and 3 of a 3-extruder machine with the wipe tower enabled.
// "filament_adhesiveness_category" is deliberately shorter than the extruder count (the
// default single-entry value behaves the same way on a multi-extruder machine).
// WipeTower2::finish_layer_new used to dereference a null block when the wall filament's
// category had no block of its own (Sentry: EXC_BAD_ACCESS / KERN_INVALID_ADDRESS / 0x58).
// Print::_make_wipe_tower now pads the categories to the extruder count with the first
// entry, as WipeTower2::set_extruder does, so extruder 3 shares extruder 1's category and
// this print no longer reaches that path; it still guards slicing with a short list.
static void init_multi_extruder_print(Print& print, const std::string& adhesiveness_categories, int wall_filament)
{
    DynamicPrintConfig config = Test::default_print_config();
    config.set_deserialize_strict({
        { "nozzle_diameter",                "0.4,0.4,0.4" },
        { "filament_diameter",              "1.75,1.75,1.75" },
        { "filament_type",                  "PLA,PLA,PLA" },
        { "flush_volumes_matrix",           "0,140,140,140,0,140,140,140,0" },
        { "enable_prime_tower",             true },
        { "filament_adhesiveness_category", adhesiveness_categories },
        { "wipe_tower_filament",            wall_filament },
        { "machine_start_gcode",            "" },
        // Same validation constraint as above: relative-E Marlin needs G92 E0 per layer.
        { "layer_change_gcode",             "G92 E0" }
        });

    Model model;
    for (int i = 0; i < 2; ++i) {
        ModelObject* object = model.add_object();
        object->name = "cube_" + std::to_string(i + 1) + ".stl";
        object->add_volume(make_cube(20., 20., 10.));
        object->add_instance();
        object->instances[0]->set_offset(Vec3d(60. * i, 0., 0.));
        object->ensure_on_bed();
        // Extruder 1 is never used, so tool changes only ever involve extruders 2 and 3.
        object->config.set("extruder", i + 2);
    }

    print.set_status_silent();
    print.is_BBL_printer() = false; // make sure the WipeTower2 code path is taken
    print.apply(model, config);
    const StringObjectException validation = print.validate();
    INFO("validate() error: " << validation.string);
    REQUIRE(validation.string.empty());
}

// The mixed-filament definition is written by hand below, so the manager's auto
// generation must stay off while the test runs (it would otherwise rewrite the
// definition at apply time). The processor's BBL tagging is restored as well.
struct MixedFilamentSettingsGuard
{
    bool auto_generate = MixedFilamentManager::auto_generate_enabled();
    bool bbl_tags = GCodeProcessor::s_IsBBLPrinter;
    MixedFilamentSettingsGuard() { MixedFilamentManager::set_auto_generate_enabled(false); }
    ~MixedFilamentSettingsGuard()
    {
        MixedFilamentManager::set_auto_generate_enabled(auto_generate);
        GCodeProcessor::s_IsBBLPrinter = bbl_tags;
    }
};

// A cube whose upper half is painted with the mixed channel of extruder 5 (components
// extruders 1 and 3, both adhesiveness category 0) on a base of extruder 1, plus a short
// cube on extruder 2 (category 1). The wipe tower therefore gets one block per category,
// while the mixed region's local-z tool changes only ever consume the category-0 block.
// Layers above the short cube carry local-z changes without a nominal tool change, which
// drives WipeTower2::generate_new through the finish_layer_new(true, layer.extruder_fill)
// call whose multi-block fill boxes used to ignore the depth already consumed by the wipes.
static void init_mixed_local_z_multi_block_print(Print& print)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    for (const auto& key : config.keys()) {
        if (config.option(key)->type() != coEnums)
            continue;
        auto* option = config.def()->get(key)->create_default_option();
        option->set(config.option(key));
        config.set_key_value(key, option);
    }
    config.set_num_extruders(4);
    config.set_num_filaments(4);
    config.option<ConfigOptionFloats>("filament_diameter")->values = {1.75, 1.75, 1.75, 1.75};
    config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#00FF00", "#0000FF", "#FFFF00"};
    config.set_deserialize_strict({
        { "flush_volumes_matrix", "0,140,140,140,140,0,140,140,140,140,0,140,140,140,140,0" },
        { "filament_adhesiveness_category", "0,1,0,1" },
        { "enable_prime_tower", true },
        { "machine_start_gcode", "" },
        // Relative-E Marlin flavor requires G92 E0 at each layer (Print::validate),
        // while the wipe tower itself requires relative addressing.
        { "layer_change_gcode", "G92 E0" }
        });
    config.set("mixed_filament_definitions", "1,3,1,1,50,0,g,w,m2,z0,xa0,xb0,d0,o0,u101,cm0");
    config.set("dithering_local_z_mode", true);
    config.set("dithering_local_z_whole_objects", false);
    config.set("dithering_local_z_infill", true);
    config.set("layer_height", 0.2);
    config.set("initial_layer_print_height", 0.2);
    config.option<ConfigOptionFloats>("min_layer_height")->values.assign(4, 0.04);

    Model model;
    ModelObject* mixed_object = model.add_object();
    mixed_object->name = "mixed_cube.stl";
    mixed_object->add_volume(make_cube(10., 10., 2.));
    // The upper half of the object is painted with the mixed channel (extruder 5),
    // which drives the local-z sub-layer subdivision; the lower half stays on the
    // object's base extruder 1.
    TriangleMesh upper_mesh = make_cube(10., 10., 2.);
    upper_mesh.translate(0., 0., 2.);
    ModelVolume* mixed_volume = mixed_object->add_volume(std::move(upper_mesh));
    TriangleSelector mixed_selector(mixed_volume->mesh());
    for (size_t triangle = 0; triangle < mixed_volume->mesh().its.indices.size(); ++ triangle)
        mixed_selector.set_facet(int(triangle), static_cast<EnforcerBlockerType>(5));
    mixed_volume->mmu_segmentation_facets.set(mixed_selector);
    mixed_object->add_instance();
    mixed_object->ensure_on_bed();
    mixed_object->config.set("extruder", 1);
    ModelObject* category_object = model.add_object();
    category_object->name = "category_cube.stl";
    category_object->add_volume(make_cube(10., 10., 2.));
    category_object->add_instance();
    category_object->instances[0]->set_offset(Vec3d(30., 0., 0.));
    category_object->ensure_on_bed();
    category_object->config.set("extruder", 2);

    print.set_status_silent();
    print.is_BBL_printer() = false; // make sure the WipeTower2 code path is taken
    print.apply(model, config);
    const StringObjectException validation = print.validate();
    INFO("validate() error: " << validation.string);
    REQUIRE(validation.string.empty());
}

} } // namespace Slic3r::Test

SCENARIO("Wipe tower with a single cube on extruder 1 and the raft base on extruder 2", "[WipeTower]")
{
    GIVEN("2 extruders, one cube on extruder 1, wipe tower enabled, 1 raft layer printed with extruder 2")
    {
        Print print;
        Test::init_degenerate_raft_print(print);

        WHEN("the print is sliced")
        {
            THEN("the degenerate single-material tower does not crash the slicing")
            {
                REQUIRE_NOTHROW(print.process());
            }
            THEN("gcode is generated for the raft and the object without tool changes")
            {
                const std::string gcode = Test::gcode(print);
                REQUIRE(gcode.find(";TYPE:Support interface") != std::string::npos);
                REQUIRE(gcode.find("CP TOOLCHANGE") == std::string::npos);
            }
        }
    }
}

SCENARIO("Wipe tower wall filament without a block of its own category", "[WipeTower]")
{
    GIVEN("3 extruders, objects on extruders 2/3, adhesiveness categories for 2 extruders only")
    {
        Print print;
        Test::init_multi_extruder_print(print, "50,60", 3);

        WHEN("the print is sliced")
        {
            THEN("the layer finish does not dereference a null wipe tower block")
            {
                REQUIRE_NOTHROW(print.process());
            }
            THEN("wipe tower gcode is still generated")
            {
                const std::string gcode = Test::gcode(print);
                REQUIRE(gcode.find("WIPE_TOWER_START") != std::string::npos);
            }
        }
    }
}

SCENARIO("Wipe tower with fully defined adhesiveness categories", "[WipeTower]")
{
    GIVEN("the same print with one category per extruder")
    {
        Print print;
        Test::init_multi_extruder_print(print, "50,60,70", 3);

        WHEN("the print is sliced")
        {
            THEN("slicing succeeds") { REQUIRE_NOTHROW(print.process()); }

            THEN("wipe tower gcode with tool changes is generated")
            {
                const std::string gcode = Test::gcode(print);
                REQUIRE(gcode.find("WIPE_TOWER_START") != std::string::npos);
                REQUIRE(gcode.find("CP TOOLCHANGE START") != std::string::npos);
            }
        }
    }
}

// Two cubes on extruders 1 and 2 of a 2-extruder machine with the wipe tower enabled and a
// non-zero z_offset. Every layer prints both objects, so a toolchange with tower gcode runs
// right after the deferred layer change: the writer still sits at the previous layer's
// physical Z while nominal_z already names the new layer. The tower used to default its
// Two cubes on extruders 1 and 2 of a 2-extruder machine with the wipe tower enabled and a
// non-zero z_offset. Toolchanges with tower gcode run every layer; with the deferred layer
// change the tower used to default its print height and its tower-exit height to the writer's
// stale physical Z. Both heights must resolve to the logical layer Z instead, in the
// z_offset-shifted gcode frame. (The layer-top toolchange variant of this regression - tower
// ahead of the first extrusion of a layer, as produced by per-layer color changes - needs the
// GUI plate custom-gcode path to build the tower and is covered by the reviewer's exported
// G-code regression on MR !92 instead of this unit-level test.)
SCENARIO("Wipe tower toolchanges print and return at the logical layer height", "[WipeTower][LayerZ]")
{
    GIVEN("2 extruders, one cube per extruder, wipe tower enabled, z_offset 0.1")
    {
        Print print;
        DynamicPrintConfig config = Test::default_print_config();
        config.set_deserialize_strict({
            { "nozzle_diameter",                "0.4,0.4" },
            { "filament_diameter",              "1.75,1.75" },
            { "filament_type",                  "PLA,PLA" },
            { "flush_volumes_matrix",           "0,140,140,0" },
            { "filament_adhesiveness_category", "50,60" },
            { "enable_prime_tower",             true },
            { "layer_height",                   0.2 },
            { "initial_layer_print_height",     0.3 },
            { "z_offset",                       0.1 },
            { "z_hop",                          0. },
            { "machine_start_gcode",            "" },
            // Relative-E Marlin flavor requires G92 E0 at each layer (Print::validate).
            { "layer_change_gcode",             "G92 E0" }
        });

        Model model;
        for (int i = 0; i < 2; ++i) {
            ModelObject* object = model.add_object();
            object->name = "cube_" + std::to_string(i + 1) + ".stl";
            object->add_volume(make_cube(20., 20., 4.));
            object->add_instance();
            object->instances[0]->set_offset(Vec3d(60. * i, 0., 0.));
            object->ensure_on_bed();
            object->config.set("extruder", i + 1);
        }

        print.set_status_silent();
        print.is_BBL_printer() = false; // make sure the WipeTower2 code path is taken
        print.apply(model, config);
        const StringObjectException validation = print.validate();
        INFO("validate() error: " << validation.string);
        REQUIRE(validation.string.empty());

        WHEN("the print is sliced")
        {
            THEN("tower toolchanges extrude at the current layer Z and never dip below it")
            {
                const std::string gcode = Test::gcode(print);
                REQUIRE(gcode.find("CP TOOLCHANGE START") != std::string::npos);

                // Walk the gcode line by line: ";Z:" marks the layer being printed (raw frame,
                // without z_offset), G1 Z sets the modal height, extrusions inherit it. Every
                // extrusion must sit at the current layer's Z (z_offset-shifted frame); a tower
                // printed at the previous layer shows up as an extrusion below the current layer.
                const double z_offset = 0.1;
                double modal_z = -1., current_layer_z = -1.;
                int    extrusions = 0, wrong_height = 0, z_dips = 0;
                double last_extrusion_z = -std::numeric_limits<double>::max();
                std::istringstream lines(gcode);
                std::string line_str;
                while (std::getline(lines, line_str)) {
                    if (line_str.rfind(";Z:", 0) == 0) {
                        current_layer_z = std::atof(line_str.c_str() + 3);
                    } else if (line_str.rfind("G1 ", 0) == 0) {
                        const auto num = [&line_str](const char axis) -> double {
                            const size_t p = line_str.find(axis);
                            if (p == std::string::npos) return std::numeric_limits<double>::quiet_NaN();
                            return std::atof(line_str.c_str() + p + 1);
                        };
                        const double nz = num('Z'), ne = num('E');
                        const double nx = num('X'), ny = num('Y');
                        if (!std::isnan(nz)) modal_z = nz;
                        const bool has_xy = (!std::isnan(nx) && std::abs(nx) > 1e-9) || (!std::isnan(ny) && std::abs(ny) > 1e-9);
                        const bool extruding = !std::isnan(ne) && ne > 1e-9;
                        if (extruding && has_xy && modal_z > 0. && current_layer_z > 0.) {
                            // The first-layer skirt prints at the raw first-layer height, everything
                            // else (objects, tower toolchanges) at the z_offset-shifted layer Z.
                            const double expected = current_layer_z + z_offset;
                            const bool first_layer_skirt = std::abs(current_layer_z - 0.3) < 1e-9 && std::abs(modal_z - 0.3) < 0.05;
                            if (!first_layer_skirt && std::abs(modal_z - expected) > 0.05)
                                ++wrong_height;
                            if (modal_z < last_extrusion_z - 0.05)
                                ++z_dips;
                            last_extrusion_z = std::max(last_extrusion_z, modal_z);
                            ++extrusions;
                        } else if (!extruding && !std::isnan(nz) && nz < last_extrusion_z - 0.05) {
                            // A travel may not sink below the highest extruded Z (the old
                            // tower-exit leg did exactly that).
                            ++z_dips;
                        }
                    }
                }
                CAPTURE(extrusions, wrong_height, z_dips);
                REQUIRE(extrusions > 100);
                REQUIRE(wrong_height == 0);
                REQUIRE(z_dips == 0);
            }
        }
    }
}

// Regression test for the mixed local-z prime tower interference: with more than one
// adhesiveness-category block in the tower, finish_layer_new's multi-block fill boxes
// were computed from the static block geometry and ignored cur_depth, so the sparse
// grid printed over the area the local-z tool-change wipes had already covered at the
// same Z (cross-tool path interference). The fill must start below the wipes, and a
// block whose layer budget is consumed must not be filled at all.
SCENARIO("Mixed local-z tower fill stays below the wipes", "[WipeTower][MixedLocalZ]")
{
    Test::MixedFilamentSettingsGuard settings_guard;

    GIVEN("4 extruders in 2 adhesiveness categories, a mixed-painted cube, a short cube on extruder 2")
    {
        Print print;
        Test::init_mixed_local_z_multi_block_print(print);

        WHEN("the print is sliced")
        {
            REQUIRE_NOTHROW(print.process());

            THEN("the multi-block finish fill never overlaps the local-z wipes")
            {
                const WipeTowerData& wtd = print.wipe_tower_data();
                const auto& tool_changes = wtd.tool_changes;
                const auto& local_z_tool_changes = wtd.local_z_tool_changes;
                REQUIRE(tool_changes.size() > 1);
                REQUIRE(local_z_tool_changes.size() == tool_changes.size());

                // Extruding y extents (width > 0) of one tool-change result.
                auto wipe_y_range = [](const WipeTower::ToolChangeResult& tcr) {
                    float y0 = std::numeric_limits<float>::max();
                    float y1 = -y0;
                    for (const auto& extrusion : tcr.extrusions) {
                        if (extrusion.width <= 0.f)
                            continue;
                        y0 = std::min(y0, extrusion.pos.y());
                        y1 = std::max(y1, extrusion.pos.y());
                    }
                    return y0 > y1 ? std::make_pair(-1.f, -1.f) : std::make_pair(y0, y1);
                };
                // y extents of the "; CP EMPTY GRID" section of an entry's gcode: the
                // sparse ribs span the whole fill box, so this bounds the area the
                // finish fill claims.
                auto grid_y_range = [](const WipeTower::ToolChangeResult& tcr) {
                    std::istringstream gcode(tcr.gcode);
                    std::string line;
                    bool in_grid = false;
                    float y0 = std::numeric_limits<float>::max();
                    float y1 = -y0;
                    while (std::getline(gcode, line)) {
                        if (line.find("CP EMPTY GRID START") != std::string::npos) {
                            in_grid = true;
                            continue;
                        }
                        if (line.find("CP EMPTY GRID END") != std::string::npos)
                            in_grid = false;
                        if (!in_grid || line.compare(0, 2, "G1") != 0)
                            continue;
                        const size_t y_pos = line.find(" Y");
                        if (y_pos == std::string::npos)
                            continue;
                        const float y = std::atof(line.c_str() + y_pos + 2);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
                    return y0 > y1 ? std::make_pair(-1.f, -1.f) : std::make_pair(y0, y1);
                };

                // Layers with local-z changes but without a real nominal tool change
                // take the finish_layer_new(true, extrude_fill) path under test.
                int local_z_only_layers = 0;
                for (size_t i = 0; i < tool_changes.size(); ++ i) {
                    if (local_z_tool_changes[i].empty())
                        continue;
                    bool real_nominal_change = false;
                    for (const auto& tcr : tool_changes[i])
                        if (tcr.initial_tool != tcr.new_tool)
                            real_nominal_change = true;
                    if (!real_nominal_change)
                        ++ local_z_only_layers;
                }
                REQUIRE(local_z_only_layers > 0);

                // A nominal tool change involving tool 1 (the second adhesiveness
                // category) must exist, otherwise the tower would have a single block
                // and the multi-block fill path would not be exercised at all.
                bool category_change = false;
                for (const auto& layer : tool_changes)
                    for (const auto& tcr : layer)
                        if (tcr.initial_tool == 1 || tcr.new_tool == 1)
                            category_change = true;
                REQUIRE(category_change);

                int mixed_layers = 0;
                int layers_with_grid = 0;
                float worst_overlap = 0.f;
                for (size_t i = 0; i < tool_changes.size(); ++ i) {
                    if (local_z_tool_changes[i].empty())
                        continue;
                    ++ mixed_layers;
                    float wipe_top = std::numeric_limits<float>::max();
                    float wipe_bottom = -wipe_top;
                    for (const auto& tcr : local_z_tool_changes[i]) {
                        const auto wipe = wipe_y_range(tcr);
                        if (wipe.first < 0.f)
                            continue;
                        wipe_top = std::min(wipe_top, wipe.first);
                        wipe_bottom = std::max(wipe_bottom, wipe.second);
                    }
                    if (wipe_top > wipe_bottom)
                        continue;
                    for (const auto& tcr : tool_changes[i]) {
                        const auto grid = grid_y_range(tcr);
                        if (grid.first < 0.f)
                            continue;
                        ++ layers_with_grid;
                        const float overlap = std::min(grid.second, wipe_bottom) - std::max(grid.first, wipe_top);
                        if (overlap > worst_overlap)
                            worst_overlap = overlap;
                        INFO("layer " << i << ": grid y [" << grid.first << ", " << grid.second
                             << "] vs local-z wipes y [" << wipe_top << ", " << wipe_bottom
                             << "], overlap " << overlap);
                        // The fill starts at cur_depth, at or below the last wipe;
                        // allow half an extrusion width for the touching boundary.
                        CHECK(overlap <= 0.5f);
                    }
                }
                REQUIRE(mixed_layers > 0);
                // The finish still fills the remaining depth below the wipes somewhere.
                REQUIRE(layers_with_grid > 0);
            }
        }
    }
}

SCENARIO("Wipe tower with a single adhesiveness category for all extruders", "[WipeTower]")
{
    GIVEN("3 extruders, objects on extruders 2/3, the single-entry category of pre-2.4.1 presets")
    {
        Print print;
        Test::init_multi_extruder_print(print, "100", 2);

        WHEN("the print is sliced")
        {
            THEN("the tool changes between extruders 2 and 3 are kept")
            {
                const std::string gcode = Test::gcode(print);
                REQUIRE(gcode.find("CP TOOLCHANGE START") != std::string::npos);
                REQUIRE(gcode.find("\nT1") != std::string::npos);
                REQUIRE(gcode.find("\nT2") != std::string::npos);
            }
        }
    }
}
