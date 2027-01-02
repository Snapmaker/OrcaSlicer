#include <catch2/catch_test_macros.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>

#include "test_data.hpp"

#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/GCode/CoolingBuffer.hpp"
#include "libslic3r/GCode/FanMover.hpp"
#include "libslic3r/GCode/PressureEqualizer.hpp"
#include "libslic3r/GCode/SpiralVase.hpp"
#include "libslic3r/Utils.hpp"

using namespace Slic3r;

TEST_CASE("Per-object skirts share the layer's arena pages", "[Skirt][GCodeArenaConsumers]")
{
    auto config = Test::default_print_config();
    config.set_deserialize_strict({{"skirt_type", "perobject"},
                                   {"skirt_loops", 1},
                                   {"skirt_distance", 2},
                                   {"brim_type", "no_brim"},
                                   {"initial_layer_print_height", 0.2},
                                   {"layer_height", 0.2}});
    Model model;
    auto* object = model.add_object();
    object->add_volume(make_cube(2, 2, 0.2));
    constexpr int copies = 36;
    for (int i = 0; i < copies; ++i)
        object->add_instance()->set_offset(Vec3d(10 + 12 * (i % 6), 10 + 12 * (i / 6), 0));
    Print print;
    print.set_status_silent();
    print.apply(model, config);
    print.process();

    namespace fs    = boost::filesystem;
    const auto path = (fs::temp_directory_path() / fs::unique_path("skirts-%%%%-%%%%.gcode")).string();
    ScopeGuard cleanup([&] { boost::nowide::remove(path.c_str()); });
    GCode      generator;
    generator.do_export(&print, path.c_str());
    boost::nowide::ifstream file(path);
    int                     skirts = 0;
    for (std::string line; std::getline(file, line);)
        if (line == ";TYPE:Skirt")
            ++skirts;
    REQUIRE(skirts == copies);
    // This tiny layer used to retain at least one 512 KiB page per instance.
    REQUIRE(generator.gcode_arena()->statistics().allocated_pages < copies);
}

static FullPrintConfig arena_config()
{
    FullPrintConfig config                                           = FullPrintConfig::defaults();
    config.gcode_flavor.value                                        = gcfMarlinFirmware;
    config.use_relative_e_distances.value                            = true;
    config.adaptive_pressure_advance.values                          = {false};
    config.enable_pressure_advance.values                            = {false};
    config.spiral_mode_smooth.value                                  = false;
    config.close_fan_the_first_x_layers.values                       = {2};
    config.reduce_fan_stop_start_freq.values                         = {false};
    config.auxiliary_fan.value                                       = false;
    config.max_volumetric_extrusion_rate_slope.values                = {1.};
    config.max_volumetric_extrusion_rate_slope_segment_length.values = {2.};
    config.extrusion_rate_smoothing_external_perimeter_only.values   = {false};
    return config;
}

static void arena_generator(GCode& generator, const FullPrintConfig& config)
{
    generator.apply_print_config(config);
    generator.writer().set_extruders({0});
    generator.writer().set_extruder(0);
}

static GCodeString arena_text(const GCodeString::ArenaHandle& arena, std::string_view text)
{
    GCodeString result(arena);
    result.append(text);
    return result;
}

TEST_CASE("Cooling packs selected ranges and retains output across source reuse", "[GCodeArenaConsumers]")
{
    const auto config = arena_config();
    GCode      generator;
    arena_generator(generator, config);
    const auto        arena = GCodeString::make_arena();
    const std::string fan   = GCodeWriter::full_gcode_comment ? "M106 S0 ; disable fan\n" : "M106 S0\n";
    REQUIRE(generator.make_gcode_string("G1 X1\n").to_string() == "G1 X1\n");

    SECTION("small source ranges pack without changing any output byte")
    {
        CoolingBuffer     cooling(generator);
        const std::string text   = ";unchanged cooling input\n";
        auto              input  = arena_text(arena, text);
        auto              output = cooling.process_layer(std::move(input), 0, true);
        input.clear();
        REQUIRE(output.arena() == arena);
        REQUIRE(output.equals(fan + text));
        size_t spans = 0;
        output.for_each_block([&](const char*, size_t) { ++spans; });
        REQUIRE(spans <= 2);
        auto later = cooling.process_layer(arena_text(arena, ";later layer\n"), 1, true);
        REQUIRE(later.equals(";later layer\n"));
        REQUIRE(output.equals(fan + text));
    }
    SECTION("large source ranges pack across source release and later allocations")
    {
        CoolingBuffer cooling(generator);
        // Long unchanged ranges follow the same compact-output policy.
        const std::string text     = ";" + std::string(2048, 'q') + "\n";
        auto              input    = arena_text(arena, text);
        auto              output   = cooling.process_layer(std::move(input), 0, true);
        input.clear();
        REQUIRE(output.arena() == arena);
        REQUIRE(output.equals(fan + text));
        size_t spans = 0;
        output.for_each_block([&](const char*, size_t) { ++spans; });
        REQUIRE(spans <= 2);
        const auto offset = fan.size();
        const char* packed = output.view_at(offset, text.size()).data();
        input.append(";source buffer reused\n");
        REQUIRE(input.equals(";source buffer reused\n"));
        auto later = cooling.process_layer(arena_text(arena, ";later layer\n"), 1, true);
        REQUIRE(later.equals(";later layer\n"));
        REQUIRE(output.view_at(offset, text.size()).data() == packed);
        REQUIRE(output.equals(fan + text));
    }
}

TEST_CASE("Stateful filter outputs retain the input export arena", "[GCodeArenaConsumers]")
{
    const auto config = arena_config();
    GCode      generator;
    arena_generator(generator, config);
    const auto        arena = GCodeString::make_arena();
    const std::string ring  = "G1 Z0.2 F600\nG1 X2 Y0 E0.1 F600\nG1 X2 Y2 E0.1\nG1 X0 Y2 E0.1\nG1 X0 Y0 E0.1\n";

    SECTION("adaptive pressure advance bypass")
    {
        AdaptivePAProcessor pa(generator, {0});
        auto                output = pa.process_layer(arena_text(arena, ring));
        REQUIRE(output.arena() == arena);
        REQUIRE(output.to_string() == ring);
    }
    SECTION("spiral rewrite")
    {
        SpiralVase spiral(config);
        spiral.enable(true);
        auto output = spiral.process_layer(arena_text(arena, ring), false);
        REQUIRE(output.arena() == arena);
        REQUIRE_FALSE(output.empty());
    }
    SECTION("fan retained buffer and flush")
    {
        FanMover fan(generator.writer(), 1.f, false, true, false, 0.f);
        auto     first = fan.process_gcode(arena_text(arena, ring), false);
        auto     final = fan.process_gcode(GCodeString(), true);
        REQUIRE(first.arena() == arena);
        REQUIRE(final.arena() == arena);
        REQUIRE(first.to_string() + final.to_string() == ring);
    }
    SECTION("pressure equalizer delayed layer")
    {
        PressureEqualizer pe(config);
        auto              first = pe.process_layer(LayerResult{arena_text(arena, ring), 0, false, true, false});
        REQUIRE(first.nop_layer_result);
        auto output = pe.process_layer(LayerResult::make_nop_layer_result());
        REQUIRE(output.gcode.arena() == arena);
        REQUIRE(output.gcode.to_string() == ring);
    }
}

TEST_CASE("Canceling a delayed pressure-equalizer layer releases its arena", "[GCodeArenaConsumers]")
{
    std::weak_ptr<GCodeString::Arena> previous;
    {
        auto arena = GCodeString::make_arena();
        previous   = arena;
        PressureEqualizer pe(arena_config());
        REQUIRE(pe.process_layer(LayerResult{arena_text(arena, "G1 X1 F600\n"), 0, false, true, false}).nop_layer_result);
        arena.reset();
        REQUIRE_FALSE(previous.expired());
        // Destroy without the normal final NOP, as a canceled pipeline does.
    }
    REQUIRE(previous.expired());
}

TEST_CASE("Repeated exports replace the arena after releasing previous filter state", "[GCodeArenaConsumers]")
{
    Print print;
    Model model;
    Test::init_print({make_cube(2, 2, 0.4)}, print, model,
                     {{"layer_height", 0.2},
                      {"initial_layer_print_height", 0.2},
                      {"wall_loops", 1},
                      {"sparse_infill_density", 0},
                      {"skirt_loops", 0},
                      {"spiral_mode", true},
                      {"max_volumetric_extrusion_rate_slope", 1.0},
                      {"fan_speedup_time", 1.0}});
    print.set_status_silent();
    print.process();
    const auto directory = boost::filesystem::temp_directory_path();
    struct OwnOutputs
    {
        std::vector<std::string> paths;
        ~OwnOutputs()
        {
            for (const auto& path : paths) {
                boost::nowide::remove(path.c_str());
                boost::nowide::remove((path + ".tmp").c_str());
            }
        }
    } outputs;
    outputs.paths.push_back((directory / boost::filesystem::unique_path("gcode-arena-%%%%-%%%%.gcode")).string());
    outputs.paths.push_back((directory / boost::filesystem::unique_path("gcode-arena-%%%%-%%%%.gcode")).string());
    GCode generator;
    REQUIRE_FALSE(generator.gcode_arena());
    generator.do_export(&print, outputs.paths[0].c_str());
    REQUIRE(generator.gcode_arena());
    std::weak_ptr<GCodeString::Arena> first = generator.gcode_arena();
    REQUIRE(boost::filesystem::file_size(outputs.paths[0]) > 0);
    generator.do_export(&print, outputs.paths[1].c_str());
    REQUIRE(first.expired());
    REQUIRE(generator.gcode_arena());
    REQUIRE(boost::filesystem::file_size(outputs.paths[1]) > 0);
}
