#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

#include "test_data.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>

#include <numeric>
#include <string>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

// "Prime into objects" (Snapmaker toolchangers): after each toolchange the prime volume goes into the objects
// marked "Flush into this object" instead of onto the prime tower.

namespace {

struct PrimeScene
{
    bool  enable_prime_tower = true;
    bool  prime_into_objects = false;
    bool  purge_object       = true;  // add a dedicated purge object ("Flush into this object")
    bool  semm               = false; // single extruder multi material
    float purge_object_height = 4.;
    float prime_volume        = 20.;
    float purge_layer_height  = 0.;    // > 0: object layer height of the purge object (the parts use 0.2 mm)
    bool  soluble_filament_1  = false; // filament 1 (used by the purge object) is soluble
    int   purge_extruder      = 1;     // filament of the purge object
    bool  single_color_model  = false; // both parts use filament 1: no toolchange needed
    bool  purge_brim          = false; // 5 mm outer brim on the purge object only
};

void init_prime_print(Print& print, Model& model, const PrimeScene& scene)
{
    DynamicPrintConfig config = Test::default_print_config();
    config.set_deserialize_strict({
        { "nozzle_diameter",                      "0.4,0.4" },
        { "filament_diameter",                    "1.75,1.75" },
        { "filament_type",                        "PLA,PLA" },
        { "flush_volumes_matrix",                 "0,140,140,0" },
        { "enable_prime_tower",                   scene.enable_prime_tower },
        { "prime_volume",                         std::to_string(scene.prime_volume) },
        { "filament_minimal_purge_on_wipe_tower", "5,5" },
        { "prime_into_objects",                   scene.prime_into_objects },
        { "single_extruder_multi_material",       scene.semm },
        { "layer_height",                         "0.2" },
        { "initial_layer_print_height",           "0.2" },
        { "machine_start_gcode",                  "" },
        // Relative-E Marlin flavor for a non-BBL printer requires G92 E0 at each layer (Print::validate).
        { "layer_change_gcode",                   "G92 E0" },
        { "filament_soluble",                     scene.soluble_filament_1 ? "1,0" : "0,0" },
    });

    // Two 3 mm high parts, one per extruder: every layer has a toolchange.
    for (int i = 0; i < 2; ++i) {
        ModelObject* object = model.add_object();
        object->name = "part_" + std::to_string(i + 1) + ".stl";
        object->add_volume(make_cube(15., 15., 3.));
        object->add_instance();
        object->instances[0]->set_offset(Vec3d(30. * i, 0., 0.));
        object->ensure_on_bed();
        object->config.set("extruder", scene.single_color_model ? 1 : i + 1);
    }
    if (scene.purge_object) {
        ModelObject* object = model.add_object();
        object->name = "purge.stl";
        object->add_volume(make_cube(20., 20., scene.purge_object_height));
        object->add_instance();
        object->instances[0]->set_offset(Vec3d(0., 40., 0.));
        object->ensure_on_bed();
        object->config.set("extruder", scene.purge_extruder);
        object->config.set("flush_into_objects", true);
        if (scene.purge_brim) {
            object->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btOuterOnly));
            object->config.set("brim_width", 5.);
        }
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(100.));
        if (scene.purge_layer_height > 0.f)
            object->config.set_key_value("layer_height", new ConfigOptionFloat(scene.purge_layer_height));
    }

    print.set_status_silent();
    print.is_BBL_printer() = false; // WipeTower2 code path, as on the Snapmaker U1
    print.apply(model, config);
    const StringObjectException validation = print.validate();
    INFO("validate() error: " << validation.string);
    REQUIRE(validation.string.empty());
}

float tower_filament(const Print& print)
{
    const std::vector<float>& used = print.wipe_tower_data().used_filament;
    return std::accumulate(used.begin(), used.end(), 0.f);
}

size_t count(const std::string& haystack, const std::string& needle)
{
    size_t n = 0;
    for (size_t pos = haystack.find(needle); pos != std::string::npos; pos = haystack.find(needle, pos + needle.size()))
        ++n;
    return n;
}

PrintEstimatedStatistics export_statistics(Print& print)
{
    const boost::filesystem::path temp = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    print.set_status_silent();
    print.process();
    GCodeProcessorResult result;
    const std::string output_path = print.export_gcode(temp.string(), &result, nullptr);
    boost::nowide::remove(output_path.c_str());
    return result.print_statistics;
}

double sum_volumes(const std::map<size_t, double>& volumes)
{
    double sum = 0.;
    for (const auto& [extruder, volume] : volumes)
        sum += volume;
    return sum;
}

} // namespace

TEST_CASE("Prime into objects is off by default", "[PrimeIntoObjects]")
{
    const DynamicPrintConfig config = Test::default_print_config();
    REQUIRE(config.has("prime_into_objects"));
    REQUIRE_FALSE(config.opt_bool("prime_into_objects"));
}

TEST_CASE("Prime into objects reduces the prime tower on a toolchanger", "[PrimeIntoObjects]")
{
    PrimeScene off_scene;
    PrimeScene on_scene;
    on_scene.prime_into_objects = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    const float tower_off = tower_filament(print_off);
    const float tower_on  = tower_filament(print_on);
    INFO("tower filament off=" << tower_off << " on=" << tower_on);

    SECTION("the tower receives less filament")
    {
        REQUIRE(tower_off > 0.f);
        REQUIRE(tower_on < tower_off * 0.75f);
    }

    SECTION("the toolchanges are unchanged")
    {
        REQUIRE(print_on.wipe_tower_data().number_of_toolchanges == print_off.wipe_tower_data().number_of_toolchanges);
        REQUIRE(count(gcode_on, "; CP TOOLCHANGE START") == count(gcode_off, "; CP TOOLCHANGE START"));
    }

    SECTION("the tower markers used by post-processors are still emitted")
    {
        REQUIRE(gcode_on.find("; WIPE_TOWER_START") != std::string::npos);
        REQUIRE(gcode_on.find("; CP TOOLCHANGE END") != std::string::npos);
    }

    SECTION("the purge object is printed right after the toolchanges")
    {
        // Overridden (purge) extrusions are emitted first, then "; PURGING FINISHED".
        REQUIRE(count(gcode_on, "; PURGING FINISHED") >= count(gcode_off, "; PURGING FINISHED"));
        // Every toolchange on layers where the purge object exists is followed by purge extrusions.
        size_t toolchanges_followed_by_purge = 0;
        for (size_t pos = gcode_on.find("; CP TOOLCHANGE END"); pos != std::string::npos;
             pos = gcode_on.find("; CP TOOLCHANGE END", pos + 1)) {
            const size_t purge_end   = gcode_on.find("; PURGING FINISHED", pos);
            const size_t next_change = gcode_on.find("; CP TOOLCHANGE START", pos);
            if (purge_end != std::string::npos && (next_change == std::string::npos || purge_end < next_change))
                ++toolchanges_followed_by_purge;
        }
        REQUIRE(toolchanges_followed_by_purge > 0);
    }
}

TEST_CASE("Prime into objects without a purge object changes nothing", "[PrimeIntoObjects]")
{
    PrimeScene off_scene;
    off_scene.purge_object = false;
    PrimeScene on_scene    = off_scene;
    on_scene.prime_into_objects = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    REQUIRE_THAT(tower_filament(print_on), WithinAbs(tower_filament(print_off), 1e-6));
    REQUIRE(gcode_on.find("; PURGING FINISHED") == std::string::npos);
    // Same extrusions: compare the number of lines and the number of G1 moves.
    REQUIRE(count(gcode_on, "\nG1 ") == count(gcode_off, "\nG1 "));
    REQUIRE(count(gcode_on, "\n") == count(gcode_off, "\n"));
}

TEST_CASE("Prime into objects is ignored in single extruder multi material mode", "[PrimeIntoObjects]")
{
    PrimeScene off_scene;
    off_scene.semm = true;
    PrimeScene on_scene = off_scene;
    on_scene.prime_into_objects = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    REQUIRE_THAT(tower_filament(print_on), WithinAbs(tower_filament(print_off), 1e-6));
    REQUIRE(count(gcode_on, "\n") == count(gcode_off, "\n"));
}

// ---- Without the prime tower (the whole prime goes into the dedicated objects) ----

namespace {

std::vector<std::string> wipe_tower_step_warnings(const Print& print)
{
    std::vector<std::string> out;
    for (const PrintStateBase::Warning& warning : print.step_state_with_warnings(psWipeTower).warnings)
        out.emplace_back(warning.message);
    return out;
}

bool has_warning_containing(const std::vector<std::string>& warnings, const std::string& text)
{
    for (const std::string& warning : warnings)
        if (warning.find(text) != std::string::npos)
            return true;
    return false;
}

} // namespace

TEST_CASE("Prime into objects without a prime tower", "[PrimeIntoObjects]")
{
    PrimeScene off_scene;
    off_scene.enable_prime_tower = false;
    PrimeScene on_scene          = off_scene;
    on_scene.prime_into_objects  = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    SECTION("no prime tower is generated")
    {
        REQUIRE(gcode_on.find("; CP TOOLCHANGE START") == std::string::npos);
        REQUIRE(gcode_on.find("WIPE_TOWER_START") == std::string::npos);
    }

    SECTION("the purge object is printed first after every toolchange")
    {
        // Each nominal toolchange on the purge object's layers is followed by the purge block.
        const size_t purges = count(gcode_on, "; PURGING FINISHED");
        INFO("PURGING FINISHED markers: on=" << purges << " off=" << count(gcode_off, "; PURGING FINISHED"));
        REQUIRE(purges > count(gcode_off, "; PURGING FINISHED"));
    }

    SECTION("the toolchanges are unchanged")
    {
        REQUIRE(count(gcode_on, "\nT0") == count(gcode_off, "\nT0"));
        REQUIRE(count(gcode_on, "\nT1") == count(gcode_off, "\nT1"));
    }

    SECTION("no warning when the purge object absorbs every prime")
    {
        const std::vector<std::string> warnings = wipe_tower_step_warnings(print_on);
        REQUIRE_FALSE(has_warning_containing(warnings, "Prime into objects"));
    }
}

TEST_CASE("Prime into objects without a prime tower warns when the purge object is too low", "[PrimeIntoObjects]")
{
    PrimeScene scene;
    scene.enable_prime_tower  = false;
    scene.prime_into_objects  = true;
    scene.purge_object_height = 1.; // parts are 3 mm high

    Print print;
    Model model;
    init_prime_print(print, model, scene);
    Test::gcode(print);

    const std::vector<std::string> warnings = wipe_tower_step_warnings(print);
    REQUIRE(has_warning_containing(warnings, "above the objects marked"));
}

TEST_CASE("Prime into objects without a prime tower warns when the purge object is too small", "[PrimeIntoObjects]")
{
    PrimeScene scene;
    scene.enable_prime_tower = false;
    scene.prime_into_objects = true;
    scene.prime_volume       = 500.; // far more than one layer of the 20 x 20 mm purge object

    Print print;
    Model model;
    init_prime_print(print, model, scene);
    Test::gcode(print);

    const std::vector<std::string> warnings = wipe_tower_step_warnings(print);
    REQUIRE(has_warning_containing(warnings, "could not be fully primed"));
}

TEST_CASE("Prime into objects without a prime tower and without a purge object changes nothing", "[PrimeIntoObjects]")
{
    PrimeScene off_scene;
    off_scene.enable_prime_tower = false;
    off_scene.purge_object       = false;
    PrimeScene on_scene          = off_scene;
    on_scene.prime_into_objects  = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    REQUIRE(count(gcode_on, "\n") == count(gcode_off, "\n"));
    REQUIRE(count(gcode_on, "\nG1 ") == count(gcode_off, "\nG1 "));
    REQUIRE(wipe_tower_step_warnings(print_on).empty());
}

TEST_CASE("Purge objects are reported with the prime tower in the filament statistics", "[PrimeIntoObjects]")
{
    PrimeScene purge_scene;
    purge_scene.enable_prime_tower = false;
    purge_scene.prime_into_objects = true;
    PrimeScene parts_scene         = purge_scene;
    parts_scene.purge_object       = false;

    Print print_purge, print_parts;
    Model model_purge, model_parts;
    init_prime_print(print_purge, model_purge, purge_scene);
    init_prime_print(print_parts, model_parts, parts_scene);
    const PrintEstimatedStatistics purge = export_statistics(print_purge);
    const PrintEstimatedStatistics parts = export_statistics(print_parts);

    const double purge_model = sum_volumes(purge.model_volumes_per_extruder);
    const double purge_tower = sum_volumes(purge.wipe_tower_volumes_per_extruder);
    const double parts_model = sum_volumes(parts.model_volumes_per_extruder);
    const double parts_tower = sum_volumes(parts.wipe_tower_volumes_per_extruder);
    INFO("with purge object: model=" << purge_model << " tower=" << purge_tower << "; parts only: model=" << parts_model
                                     << " tower=" << parts_tower);

    REQUIRE(purge.has_purge_objects);
    REQUIRE_FALSE(parts.has_purge_objects);
    // The purge object is reported in the tower column, the parts stay in the model column.
    REQUIRE(purge_tower > 0.);
    REQUIRE_THAT(parts_tower, WithinAbs(0., 1e-6));
    REQUIRE_THAT(purge_model, WithinAbs(parts_model, 0.05 * parts_model));
    // Nothing is lost: the totals still match the sum of the columns.
    REQUIRE_THAT(sum_volumes(purge.total_volumes_per_extruder), WithinAbs(purge_model + purge_tower, 0.01 * (purge_model + purge_tower)));
}

TEST_CASE("Purge objects are not tagged or reported as purge with the option off", "[PrimeIntoObjects]")
{
    PrimeScene scene; // prime tower on, purge object present
    {
        Print print;
        Model model;
        init_prime_print(print, model, scene);
        const std::string gcode = Test::gcode(print);
        REQUIRE(count(gcode, "PURGE_OBJECT_START") == 0);
        REQUIRE(count(gcode, "PURGE_OBJECT_END") == 0);
    }
    Print print;
    Model model;
    init_prime_print(print, model, scene);
    REQUIRE_FALSE(export_statistics(print).has_purge_objects);
}

TEST_CASE("Prime into objects warns when the purge object has another layer height", "[PrimeIntoObjects]")
{
    PrimeScene scene;
    scene.enable_prime_tower = false;
    scene.prime_into_objects = true;
    scene.purge_layer_height = 0.3f; // the parts use 0.2 mm: the purge object misses most toolchange layers

    Print print;
    Model model;
    init_prime_print(print, model, scene);
    print.process();

    bool found = false;
    for (const PrintStateBase::Warning& warning : print.step_state_with_warnings(psWipeTower).warnings)
        if (warning.message.find("another layer height") != std::string::npos) {
            found = true;
            // Both parts share the same layer settings: the GUI can offer "Match layers to the model".
            REQUIRE(warning.message_id == int(PrintStateBase::SlicingPurgeLayersMismatch));
        }
    REQUIRE(found);
}

TEST_CASE("Prime into objects warns when the purge object uses a soluble filament", "[PrimeIntoObjects]")
{
    PrimeScene scene;
    scene.enable_prime_tower = false;
    scene.prime_into_objects = true;
    scene.soluble_filament_1 = true;

    Print print;
    Model model;
    init_prime_print(print, model, scene);
    print.process();
    REQUIRE(has_warning_containing(wipe_tower_step_warnings(print), "soluble or support filament"));
}

TEST_CASE("Prime into objects does not warn about layers when the purge object matches the model", "[PrimeIntoObjects]")
{
    PrimeScene scene;
    scene.enable_prime_tower = false;
    scene.prime_into_objects = true;

    Print print;
    Model model;
    init_prime_print(print, model, scene);
    print.process();
    const std::vector<std::string> warnings = wipe_tower_step_warnings(print);
    REQUIRE_FALSE(has_warning_containing(warnings, "another layer height"));
    REQUIRE_FALSE(has_warning_containing(warnings, "soluble or support filament"));
}

TEST_CASE("Prime into objects prints the purge object with the filament of the model", "[PrimeIntoObjects]")
{
    // The model uses filament 1 only, the purge object filament 2.
    PrimeScene off_scene;
    off_scene.enable_prime_tower = false;
    off_scene.single_color_model = true;
    off_scene.purge_extruder     = 2;
    PrimeScene on_scene          = off_scene;
    on_scene.prime_into_objects  = true;
    off_scene.purge_brim         = true;
    on_scene.purge_brim          = true;

    Print print_off, print_on;
    Model model_off, model_on;
    init_prime_print(print_off, model_off, off_scene);
    init_prime_print(print_on, model_on, on_scene);
    const std::string gcode_off = Test::gcode(print_off);
    const std::string gcode_on  = Test::gcode(print_on);

    SECTION("the brim of the purge object is printed")
    {
        // Without the option the purge object's filament is not on the first layer either, and its brim is lost.
        REQUIRE(count(gcode_on, ";TYPE:Brim") > 0);
    }

    SECTION("option off: unchanged toolchanges")
    {
        // Flush into this object already ignores the purge object's filament on regular layers.
        REQUIRE(count(gcode_off, "\nT1") == count(gcode_on, "\nT1"));
    }

    SECTION("option on: no toolchange for the purge object, also above the model")
    {
        REQUIRE(count(gcode_on, "\nT1") == 0);
        REQUIRE(gcode_on.find("; printing object purge.stl") != std::string::npos);
    }
}
