#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <algorithm>
#include <iterator>
#include "test_data.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/CoolingBuffer.hpp"
#include "libslic3r/GCode/FanMover.hpp"
#include "libslic3r/GCode/PressureEqualizer.hpp"
#include "libslic3r/GCode/SpiralVase.hpp"
#include "libslic3r/Utils.hpp"
using namespace Slic3r;

static std::string export_with_preview(Print& print, GCodeProcessorResult& preview)
{
    namespace fs    = boost::filesystem;
    const auto path = fs::temp_directory_path() / fs::unique_path("nul-script-%%%%-%%%%.gcode");
    ScopeGuard cleanup([&] {
        boost::system::error_code ec;
        fs::remove(path, ec);
        fs::remove(path.string() + ".tmp", ec);
    });
    GCode      generator;
    generator.do_export(&print, path.string().c_str(), &preview);
    boost::nowide::ifstream file(path.string(), std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

TEST_CASE("Export stops at a custom script NUL and resumes with the next script", "[NulCompatibility][GCodeExport]")
{
    const std::string setting = GENERATE("machine_start_gcode", "layer_change_gcode", "filament_end_gcode");
    auto              config  = Test::default_print_config();
    const std::string script  = std::string("G90\nG1 X137.25 Y7 F600") + '\0' + "\nG1 X138.5 Y7 F600\n{invalid_placeholder}";
    if (setting == "filament_end_gcode")
        config.set_key_value(setting, new ConfigOptionStrings{script});
    else
        config.set_key_value(setting, new ConfigOptionString(script));
    config.set_key_value("machine_end_gcode", new ConfigOptionString("G90\nG1 X139.75 Y7 F600\n"));
    Print print;
    Model model;
    Test::init_print({make_cube(2, 2, 0.4)}, print, model, config);
    CHECK((setting == "filament_end_gcode" ? config.opt_string(setting, 0u) : config.opt_string(setting)) == script);
    print.process();

    GCodeProcessorResult preview;
    const std::string    text = export_with_preview(print, preview);
    CHECK(text.find('\0') == std::string::npos);
    CHECK(text.find("\nG1 X137.25 Y7 F600\n") != std::string::npos);
    CHECK(text.find("X138.5") == std::string::npos);
    CHECK(text.find("\nG1 X139.75 Y7 F600\n") != std::string::npos);
    const auto has_move = [&](float x) {
        return std::any_of(preview.moves.begin(), preview.moves.end(), [x](const auto& move) { return move.position.x() == x; });
    };
    CHECK(has_move(137.25f));
    CHECK_FALSE(has_move(138.5f));
    CHECK(has_move(139.75f));
}

TEST_CASE("A NUL in a placeholder preserves subsequent G-code and extruder state", "[NulCompatibility][GCodeExport]")
{
    auto              config = Test::default_print_config();
    const std::string tail   = std::string(1, '\0') + "ignored\nG1 X138.5 Y7 F600";
    config.set_key_value("printer_notes", new ConfigOptionString("printer" + tail));
    config.set_key_value("filament_notes", new ConfigOptionStrings{"filament" + tail});
    config.set_key_value("use_relative_e_distances", new ConfigOptionBool(false));
    config.set_key_value("machine_start_gcode", new ConfigOptionString("G90\nM82\n;modern={printer_notes + \"-ok\"}/{filament_notes[0]}!\n"
                                                                       ";legacy=[printer_notes]/[filament_notes_0]!\n"
                                                                       "G92 E17\n{e_position[0]=17}\nG1 X137.25 Y7 E17 F600\n"));
    config.set_key_value("before_layer_change_gcode", new ConfigOptionString(";writer E={e_position[0]}"));
    Model model;
    Print print;
    Test::init_print({make_cube(2, 2, 0.4)}, print, model, config);
    print.process();

    GCodeProcessorResult preview;
    const std::string    text = export_with_preview(print, preview);
    CHECK(text.find('\0') == std::string::npos);
    CHECK(text.find("\n;modern=printer-ok/filament!\n;legacy=printer/filament!\nG92 E17\n") != std::string::npos);
    CHECK(text.find("\nG1 X137.25 Y7 E17 F600\n") != std::string::npos);
    CHECK(text.find("\n;writer E=17\n") != std::string::npos);
    CHECK(text.find("\nG1 X138.5 Y7 F600") == std::string::npos);
    const auto move = std::find_if(preview.moves.begin(), preview.moves.end(), [](const auto& m) { return m.position.x() == 137.25f; });
    REQUIRE(move != preview.moves.end());
    CHECK(move->delta_extruder == 0.f);
    CHECK(std::none_of(preview.moves.begin(), preview.moves.end(), [](const auto& m) { return m.position.x() == 138.5f; }));
}

TEST_CASE("G-code config keeps later filament notes after a NUL in one note", "[NulCompatibility][GCodeExport]")
{
    const std::vector<std::string> notes{std::string("A") + '\0' + "tail", "B", "C", "D"};
    auto                           config = Test::default_print_config();
    config.set_key_value("filament_notes", new ConfigOptionStrings(notes));
    Model model;
    Print print;
    Test::init_print({make_cube(2, 2, 0.4)}, print, model, config);
    print.process();

    GCodeProcessorResult preview;
    const auto           text = export_with_preview(print, preview);
    CHECK(text.find("\n; filament_notes = A;B;C;D\n") != std::string::npos);
    CHECK(text.find('\0') == std::string::npos);
    CHECK(print.full_print_config().option<ConfigOptionStrings>("filament_notes")->values == notes);
}

static std::string nul_layer(bool before_boundary, bool at_line_start, bool mid_number = false)
{
    std::string prefix =
        "G90\nG1 Z0.2 F600\nG1 X2 Y0 E0.1 F600 ;_EXTRUDE_SET_SPEED\nG1 X2 Y2 E0.1\nG1 X0 Y2 E0.1\nG1 X0 Y0 E0.1\n;_EXTRUDE_END\n";
    if (mid_number)
        prefix += "G1 X1";
    std::string comment(before_boundary ? GCodeString::BLOCK_SIZE - prefix.size() - 4 : 24, 'x');
    comment[0]                                   = ';';
    comment[mid_number || at_line_start ? 0 : 1] = '\0';
    comment.back()                               = '\n';
    return prefix + comment + "M106 S255\nG1 X99 Y12 E0.1 F600 ;_EXTRUDE_SET_SPEED\n;_EXTRUDE_END\n";
}
static const std::string clean_layer =
    "G1 Z0.4 F600\nG1 X2 Y0 E0.1 F600 ;_EXTRUDE_SET_SPEED\nG1 X2 Y2 E0.1\nG1 X0 Y2 E0.1\nG1 X0 Y0 E0.1\n;_EXTRUDE_END\n";
static void init_writer(GCodeWriter& writer)
{
    writer.config.gcode_flavor.value             = gcfMarlinFirmware;
    writer.config.use_relative_e_distances.value = true;
}
static FullPrintConfig config_for_nul()
{
    FullPrintConfig config                  = FullPrintConfig::defaults();
    config.use_relative_e_distances.value   = true;
    config.spiral_mode_smooth.value         = false;
    config.gcode_flavor.value               = gcfMarlinFirmware;
    config.adaptive_pressure_advance.values = {false};
    config.enable_pressure_advance.values   = {false};
    return config;
}
static void init_generator(GCode& generator, const FullPrintConfig& config)
{
    generator.apply_print_config(config);
    generator.writer().set_extruders({0});
    generator.writer().set_extruder(0);
}

TEST_CASE("FanMover preserves flattened NUL stop across blocks and resumes next layer", "[NulCompatibility][FanMover]")
{
    const bool        boundary   = GENERATE(false, true);
    const bool        line_start = GENERATE(false, true);
    const std::string input      = nul_layer(boundary, line_start);
    const auto        prefix     = std::string_view(input).substr(0, input.find('\0'));
    GCodeWriter       writer;
    init_writer(writer);
    FanMover reference(writer, 1.f, false, true, false, 0.f), actual(writer, 1.f, false, true, false, 0.f);
    REQUIRE(actual.process_gcode(GCodeString(input), true).to_string() == reference.process_gcode(GCodeString(prefix), true).to_string());
    REQUIRE(actual.process_gcode(GCodeString(clean_layer), true).to_string() ==
            reference.process_gcode(GCodeString(clean_layer), true).to_string());
}

TEST_CASE("SpiralVase preserves flattened NUL stop independently in every pass", "[NulCompatibility][SpiralVase]")
{
    const bool        boundary   = GENERATE(false, true);
    const bool        line_start = GENERATE(false, true);
    const bool        enabled    = GENERATE(false, true);
    const std::string input      = nul_layer(boundary, line_start);
    const auto        prefix     = std::string_view(input).substr(0, input.find('\0'));
    FullPrintConfig   config     = config_for_nul();
    SpiralVase        reference(config), actual(config);
    reference.enable(enabled);
    actual.enable(enabled);
    const auto expected = reference.process_layer(GCodeString(prefix), false).to_string();
    const auto got      = actual.process_layer(GCodeString(input), false).to_string();
    // Disabled vase returns all original bytes; its position reader still stops.
    REQUIRE(got == (enabled ? expected : input));
    reference.enable(true);
    actual.enable(true);
    REQUIRE(actual.process_layer(GCodeString(clean_layer), true).to_string() ==
            reference.process_layer(GCodeString(clean_layer), true).to_string());
}

TEST_CASE("CoolingBuffer stops NUL metadata but preserves the exact raw tail", "[NulCompatibility][CoolingBuffer]")
{
    const bool        boundary                 = GENERATE(false, true);
    const bool        line_start               = GENERATE(false, true);
    const bool        mid_number               = GENERATE(false, true);
    const std::string input                    = nul_layer(boundary, line_start, mid_number);
    const size_t      nul                      = input.find('\0');
    FullPrintConfig   config                   = config_for_nul();
    config.fan_min_speed.values                = {20};
    config.fan_max_speed.values                = {100};
    config.slow_down_layer_time.values         = {8};
    config.fan_cooling_layer_time.values       = {12};
    config.close_fan_the_first_x_layers.values = {0};
    config.full_fan_speed_layer.values         = {0};
    config.slow_down_min_speed.values          = {5};
    config.slow_down_for_layer_cooling.values  = {true};
    config.reduce_fan_stop_start_freq.values   = {false};
    config.auxiliary_fan.value                 = false;
    GCode expected_generator, actual_generator;
    init_generator(expected_generator, config);
    init_generator(actual_generator, config);
    CoolingBuffer reference(expected_generator), actual(actual_generator);
    const auto    expected_prefix = reference.process_layer(GCodeString(std::string_view(input).substr(0, nul)), 5, true).to_string();
    const auto    got             = actual.process_layer(GCodeString(input), 5, true).to_string();
    // Baseline parses only prefix metadata, then append(pos,end-pos) preserves
    // every tail byte including NUL and commands that must NOT alter state.
    REQUIRE(got.compare(expected_prefix + input.substr(nul)) == 0);
    REQUIRE(got.compare(got.size() - (input.size() - nul), input.size() - nul, input, nul, std::string::npos) == 0);
    REQUIRE(actual.process_layer(GCodeString(clean_layer), 6, true).to_string() ==
            reference.process_layer(GCodeString(clean_layer), 6, true).to_string());
}

TEST_CASE("PressureEqualizer stops at NUL and resumes processing a new layer", "[NulCompatibility][PressureEqualizer]")
{
    const bool        boundary                                       = GENERATE(false, true);
    const bool        line_start                                     = GENERATE(false, true);
    const bool        mid_number                                     = GENERATE(false, true);
    const std::string input                                          = nul_layer(boundary, line_start, mid_number);
    const auto        prefix                                         = std::string_view(input).substr(0, input.find('\0'));
    FullPrintConfig   config                                         = config_for_nul();
    config.max_volumetric_extrusion_rate_slope.values                = {1.f};
    config.max_volumetric_extrusion_rate_slope_segment_length.values = {2.f};
    config.extrusion_rate_smoothing_external_perimeter_only.values   = {false};
    PressureEqualizer reference(config), actual(config);
    auto              expected0 = reference.process_layer(LayerResult{GCodeString(prefix), 0, false, false, false});
    auto              actual0   = actual.process_layer(LayerResult{GCodeString(input), 0, false, false, false});
    REQUIRE(actual0.gcode.equals(expected0.gcode.to_string()));
    auto expected1 = reference.process_layer(LayerResult{GCodeString(clean_layer), 1, false, false, false});
    auto actual1   = actual.process_layer(LayerResult{GCodeString(clean_layer), 1, false, false, false});
    REQUIRE(actual1.gcode.equals(expected1.gcode.to_string()));
    auto expected2 = reference.process_layer(LayerResult::make_nop_layer_result());
    auto actual2   = actual.process_layer(LayerResult::make_nop_layer_result());
    REQUIRE(actual2.gcode.equals(expected2.gcode.to_string()));
}

TEST_CASE("AdaptivePA retains embedded NUL and continues like legacy getline", "[NulCompatibility][AdaptivePA]")
{
    const bool        boundary   = GENERATE(false, true);
    const bool        line_start = GENERATE(false, true);
    const std::string input      = nul_layer(boundary, line_start);
    FullPrintConfig   config     = config_for_nul();
    GCode             generator;
    init_generator(generator, config);
    AdaptivePAProcessor processor(generator, {0});
    REQUIRE(processor.process_layer(GCodeString(input)).equals(input));
    REQUIRE(processor.process_layer(GCodeString(clean_layer)).equals(clean_layer));
}
