#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdint>
#include <iterator>
#include <locale>
#include <regex>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "libslic3r/Print.hpp"

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

using namespace Slic3r;

// s_IsBBLPrinter is a mutable static selecting the tag dialect; restore it even if
// process_buffer/finalize throws (its default is true, so bbl=false cases depend on it).
struct ScopedBBLPrinter
{
    explicit ScopedBBLPrinter(bool bbl) : previous(GCodeProcessor::s_IsBBLPrinter) { GCodeProcessor::s_IsBBLPrinter = bbl; }
    ~ScopedBBLPrinter() { GCodeProcessor::s_IsBBLPrinter = previous; }
    bool previous;
};

// GCodeProcessorResult holds a std::mutex, so it cannot be copied/moved out of the
// processor. Process a gcode buffer and hand the (non-owning) result to a callback.
template <typename Fn>
static void with_processor(const std::string &gcode, bool bbl, Fn &&fn)
{
    GCodeProcessor p;
    p.apply_config(static_cast<const PrintConfig &>(FullPrintConfig::defaults()));
    ScopedBBLPrinter bbl_guard(bbl);
    p.initialize("test.gcode");
    p.process_buffer(gcode);
    p.finalize(false);
    fn(p.get_result());
}

SCENARIO("GCodeProcessor classifies roles from TYPE tags", "[GCodeProcessor]") {
    GIVEN("a gcode with ;TYPE: role tags") {
        with_processor(
            ";TYPE:Inner wall\n"
            "G1 X10 Y0 E1 F600\n"
            ";TYPE:Outer wall\n"
            "G1 X20 Y0 E1 F600\n"
            ";TYPE:Sparse infill\n"
            "G1 X30 Y0 E1 F600\n",
            /*bbl=*/false,
            [](const GCodeProcessorResult &result) {
                std::vector<ExtrusionRole> roles;
                for (const auto &m : result.moves)
                    if (m.type != EMoveType::Noop)
                        roles.push_back(m.extrusion_role);
                REQUIRE(roles.size() == 3);
                REQUIRE(roles[0] == erPerimeter);
                REQUIRE(roles[1] == erExternalPerimeter);
                REQUIRE(roles[2] == erInternalInfill);
            });
    }
}

SCENARIO("GCodeProcessor captures M106 and M104", "[GCodeProcessor]") {
    GIVEN("a gcode with fan and temperature commands") {
        with_processor(
            "M104 S200\n"
            "M106 S255\n"
            "G1 X10 Y0 E1 F600\n",
            /*bbl=*/false,
            [](const GCodeProcessorResult &result) {
                REQUIRE(!result.moves.empty());
                const auto &m = result.moves.back();
                // (100.0f/255.0f)*255.0f is a double-rounding hazard; use a tolerance.
                REQUIRE_THAT(m.fan_speed, Catch::Matchers::WithinRel(100.0f, 1e-6f));
                REQUIRE(m.temperature == 200.0f);
            });
    }
}

SCENARIO("GCodeProcessor time estimation produces a positive total", "[GCodeProcessor]") {
    GIVEN("a sequence of extrusion moves") {
        with_processor(
            ";TYPE:Inner wall\n"
            "G1 X10 Y0 E1 F600\n"
            "G1 X20 Y0 E1 F600\n"
            "G1 X30 Y0 E1 F600\n",
            /*bbl=*/false,
            [](const GCodeProcessorResult &result) {
                const auto &mode = result.print_statistics.modes[0]; // Normal
                REQUIRE(mode.time > 0.0f);
                REQUIRE(!mode.moves_times.empty());
            });
    }
}

SCENARIO("GCodeProcessor estimates a positive time per layer", "[GCodeProcessor]") {
    GIVEN("multiple physically-separated layers (Z moves + LAYER_CHANGE)") {
        // Each layer has a Z move so the speed chain is broken; per-layer time is
        // only asserted to be positive (not monotonic) — real layers vary in duration.
        with_processor(
            ";LAYER_CHANGE\n;TYPE:Inner wall\nG1 Z0.2 F600\nG1 X10 Y0 E1 F600\n"
            ";LAYER_CHANGE\n;TYPE:Inner wall\nG1 Z0.4 F600\nG1 X20 Y0 E1 F600\n"
            ";LAYER_CHANGE\n;TYPE:Inner wall\nG1 Z0.6 F600\nG1 X30 Y0 E1 F600\n",
            /*bbl=*/false,
            [](const GCodeProcessorResult &result) {
                const auto &layers = result.print_statistics.modes[0].layers_times;
                REQUIRE(layers.size() >= 3);
                for (float t : layers)
                    REQUIRE(t > 0.0f);
            });
    }
}

SCENARIO("GCodeProcessor supports both ;TYPE: and ; FEATURE: dialects", "[GCodeProcessor]") {
    GIVEN("the PrusaSlicer dialect (s_IsBBLPrinter=false)") {
        with_processor(";TYPE:Inner wall\nG1 X10 Y0 E1 F600\n", false,
            [](const GCodeProcessorResult &result) {
                REQUIRE(result.moves.back().extrusion_role == erPerimeter);
            });
    }
    GIVEN("the Bambu dialect (s_IsBBLPrinter=true)") {
        with_processor("; FEATURE: Inner wall\nG1 X10 Y0 E1 F600\n", true,
                       [](const GCodeProcessorResult& result) { REQUIRE(result.moves.back().extrusion_role == erPerimeter); });
    }
}

TEST_CASE("Processor comment tags do not retain borrowed input storage", "[GCodeProcessor][CommentView]")
{
    for (bool bbl : {false, true}) {
        ScopedBBLPrinter guard(bbl);
        GCodeProcessor   processor;
        processor.apply_config(static_cast<const PrintConfig&>(FullPrintConfig::defaults()));
        processor.initialize("comment-view.gcode");
        std::string tags = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) + "Outer wall\n" + ";" +
                           GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width) + "0.42\n" + ";" +
                           GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) + "0.2\n";
        processor.process_buffer(tags);
        std::fill(tags.begin(), tags.end(), 'x');
        tags.clear();
        tags.shrink_to_fit();
        // Long ignored comments exercise owning-substring allocation in the old
        // path. Reuse/overwrite the caller's storage before parsing the motion.
        std::string ignored = ";" + std::string(1024 * 1024 + 17, 'q') + "\n;\n; \n";
        ignored += "; binary ";
        ignored += char(0xff);
        ignored += char(0x80);
        ignored += " before NUL";
        ignored += char(0);
        ignored += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) + "Inner wall\n";
        processor.process_buffer(ignored);
        std::fill(ignored.begin(), ignored.end(), 'y');
        ignored.clear();
        ignored.shrink_to_fit();
        processor.process_buffer("G1 X10 Y0 E1 F600\n");
        processor.finalize(false);
        const auto& moves = processor.get_result().moves;
        REQUIRE(moves.size() > 1);
        REQUIRE(moves.back().extrusion_role == erExternalPerimeter);
        REQUIRE_THAT(moves.back().width, Catch::Matchers::WithinRel(0.42f, 1e-6f));
        REQUIRE_THAT(moves.back().height, Catch::Matchers::WithinRel(0.2f, 1e-6f));
    }
}

TEST_CASE("Reader scratch reuse preserves per-buffer stops and raw capacity", "[ReaderScratch]")
{
    GCodeReader                    reference, reused;
    GCodeReader::GCodeLine         scratch;
    const std::string              long_comment  = ";" + std::string(4097, 'q') + "\r\n";
    const std::vector<std::string> blocks        = {long_comment + "G91\nG1 X2 E0.1 F600\n", "G1 X3\n;quit\nG1 X99\n",
                                                    std::string("G90\nG1 X7\n;prefix") + char(0) + "G1 X99\n", "G1 X8\n"};
    size_t                         warm_capacity = 0;
    for (const auto& block : blocks) {
        std::vector<std::string> expected, actual;
        auto                     collect = [](std::vector<std::string>& trace, GCodeReader& reader, const GCodeReader::GCodeLine& line) {
            std::string item = line.raw();
            for (int axis = 0; axis < NUM_AXES; ++axis) {
                const auto value = static_cast<Axis>(axis);
                item += "|" + std::to_string(line.has(value)) + ":" + std::to_string(line.value(value));
            }
            item += "|" + std::to_string(reader.x()) + ":" + std::to_string(reader.relative_xyz());
            trace.push_back(item);
            if (line.raw() == ";quit")
                reader.quit_parsing();
        };
        reference.parse_buffer(block, [&](GCodeReader& reader, const GCodeReader::GCodeLine& line) { collect(expected, reader, line); });
        reused.parse_buffer(block, scratch, [&](GCodeReader& reader, const GCodeReader::GCodeLine& line) { collect(actual, reader, line); });
        REQUIRE(actual == expected);
        REQUIRE(reused.x() == reference.x());
        REQUIRE(reused.e() == reference.e());
        REQUIRE(reused.relative_xyz() == reference.relative_xyz());
        if (warm_capacity == 0)
            warm_capacity = scratch.raw().capacity();
        REQUIRE(scratch.raw().capacity() >= warm_capacity);
    }
}

namespace {
struct ScopedVelocityParserLocale
{
    std::locale previous = std::locale();
    explicit ScopedVelocityParserLocale(const std::locale& locale) { std::locale::global(locale); }
    ~ScopedVelocityParserLocale() { std::locale::global(previous); }
};
struct VelocityParserWhitespace : std::ctype<char>
{
    static const mask* table()
    {
        static const std::array<mask, table_size> value = [] {
            std::array<mask, table_size> table{};
            std::copy_n(classic_table(), table_size, table.begin());
            table['@'] |= space;
            table[' '] = mask(table[' '] & ~space);
            return table;
        }();
        return value.data();
    }
    VelocityParserWhitespace() : std::ctype<char>(table()) {}
};
struct LegacyVelocityFields
{
    std::array<std::regex, 3> patterns = {std::regex("\\sSQUARE_CORNER_VELOCITY\\s*=\\s*([0-9]*\\.*[0-9]*)"),
                                          std::regex("\\sACCEL\\s*=\\s*([0-9]*\\.*[0-9]*)"),
                                          std::regex("\\sVELOCITY\\s*=\\s*([0-9]*\\.*[0-9]*)")};

    std::string normalized(const std::string& line) const
    {
        const char* keys[] = {"SQUARE_CORNER_VELOCITY", "ACCEL", "VELOCITY"};
        std::string result = "SET_VELOCITY_LIMIT";
        for (size_t i = 0; i < patterns.size(); ++i) {
            std::smatch matches;
            if (std::regex_search(line, matches, patterns[i]) && matches.size() == 2)
                result += " " + std::string(keys[i]) + "=" + matches[1].str();
        }
        return result;
    }
};
std::vector<uint32_t> velocity_parser_trace(const std::string& line)
{
    FullPrintConfig config    = FullPrintConfig::defaults();
    config.gcode_flavor.value = gcfKlipper;
    GCodeProcessor processor;
    processor.apply_config(static_cast<const PrintConfig&>(config));
    processor.initialize("velocity-match.gcode");
    processor.process_buffer("SET_VELOCITY_LIMIT ACCEL=777 SQUARE_CORNER_VELOCITY=3 VELOCITY=200\n");
    processor.process_buffer(line + "\n");
    processor.process_buffer("G90\nM83\nG1 X10 Y0 E1 F12000\nG1 X10 Y10 E1\nG1 X0 Y10 E1\nG1 X0 Y0 E1\n");
    processor.finalize(false);
    std::vector<uint32_t> trace;
    auto                  number = [&](float value) {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        trace.push_back(bits);
    };
    number(processor.get_time(PrintEstimatedStatistics::ETimeMode::Normal));
    for (const auto& move : processor.get_result().moves) {
        trace.push_back(static_cast<uint32_t>(move.type));
        trace.push_back(static_cast<uint32_t>(move.extrusion_role));
        for (size_t axis = 0; axis < 3; ++axis)
            number(move.position[axis]);
        number(move.delta_extruder);
        number(move.feedrate);
        number(move.width);
        number(move.height);
        number(move.mm3_per_mm);
        number(move.time);
    }
    return trace;
}
} // namespace

TEST_CASE("Velocity limit commands preserve legacy field selection and numeric prefixes", "[GCodeProcessor][VelocityMatcher]")
{
    ScopedVelocityParserLocale     locale(std::locale::classic());
    LegacyVelocityFields           golden;
    const std::vector<std::string> lines =
        {"SET_VELOCITY_LIMIT ACCEL=500 ACCEL_TO_DECEL=250 SQUARE_CORNER_VELOCITY=5 VELOCITY=120",
         "SET_VELOCITY_LIMIT VELOCITY=120 SQUARE_CORNER_VELOCITY=0.25 ACCEL=500 ; adjust VELOCITY_LIMIT(accel/jerk)",
         "SET_VELOCITY_LIMIT ACCEL=500 ACCEL=900 SQUARE_CORNER_VELOCITY=5 SQUARE_CORNER_VELOCITY=9",
         "SET_VELOCITY_LIMIT ACCEL=500 UNKNOWN=3 VELOCITY=120",
         "SET_VELOCITY_LIMIT ACCEL = 500\tSQUARE_CORNER_VELOCITY\t=\t5 VELOCITY=120",
         "SET_VELOCITY_LIMIT ACCEL=-500 SQUARE_CORNER_VELOCITY=..5 VELOCITY=120",
         "SET_VELOCITY_LIMIT ACCEL=500.5.9 SQUARE_CORNER_VELOCITY=5. VELOCITY=120e2",
         "SET_VELOCITY_LIMIT ACCEL= VELOCITY=120 SQUARE_CORNER_VELOCITY=5",
         "SET_VELOCITY_LIMIT ACCEL=500 ; custom VELOCITY=120 SQUARE_CORNER_VELOCITY=5",
         "SET_VELOCITY_LIMIT ACCEL=500 ACCEL_TO_DECEL=nan SQUARE_CORNER_VELOCITY=5",
         "SET_VELOCITY_LIMIT ACCEL=" + std::string(32, '9'),
         "SET_VELOCITY_LIMIT ACCEL=" + std::string(33, '9'),
         "SET_VELOCITY_LIMIT ACCEL=500 " + std::string(300, 'x') + " VELOCITY=120"};
    for (const auto& line : lines) {
        INFO(line);
        REQUIRE(velocity_parser_trace(line) == velocity_parser_trace(golden.normalized(line)));
    }
}

TEST_CASE("Velocity regex keeps its first-use locale after the global locale changes", "[GCodeProcessor][VelocityMatcher]")
{
    ScopedVelocityParserLocale locale(std::locale::classic());
    LegacyVelocityFields       golden;
    // Initialize production's function-static patterns before changing the global locale.
    velocity_parser_trace("SET_VELOCITY_LIMIT ACCEL=500 SQUARE_CORNER_VELOCITY=5");
    std::locale::global(std::locale(std::locale::classic(), new VelocityParserWhitespace));
    for (const std::string line :
         {"SET_VELOCITY_LIMIT ACCEL = 500 SQUARE_CORNER_VELOCITY = 5", "SET_VELOCITY_LIMIT @ACCEL@=@500 @VELOCITY@=@120"})
        REQUIRE(velocity_parser_trace(line) == velocity_parser_trace(golden.normalized(line)));
}

TEST_CASE("Pathological velocity input preserves legacy regex resource failures", "[GCodeProcessor][VelocityMatcher]")
{
    ScopedVelocityParserLocale locale(std::locale::classic());
    LegacyVelocityFields       golden;
    const std::string          line     = "SET_VELOCITY_LIMIT ACCEL=" + std::string(20000, '9');
    int                        expected = -1, actual = -1;
    try {
        golden.normalized(line);
    } catch (const std::regex_error& error) {
        expected = int(error.code());
    }
    try {
        velocity_parser_trace(line);
    } catch (const std::regex_error& error) {
        actual = int(error.code());
    }
    REQUIRE(actual == expected);
}

TEST_CASE("Arc interpolation belongs only to actual arc preview moves", "[GCodeProcessor][ArcPayload]")
{
    FullPrintConfig config                = FullPrintConfig::defaults();
    config.gcode_flavor.value             = gcfMarlinFirmware;
    config.use_relative_e_distances.value = true;
    config.filament_diameter.values       = {1.75, 1.75};
    GCodeProcessor processor;
    processor.apply_config(static_cast<const PrintConfig&>(config));
    processor.initialize("arc-payload.gcode");
    processor.process_buffer("G90\nM83\nG1 X10 Y0 Z0.2 F6000\nG3 X0 Y10 Z0.4 I-10 J0\n");
    const auto first_arc_index = processor.get_result().moves.size() - 1;
    const auto first_arc       = processor.get_result().moves.back().interpolation_points;
    REQUIRE(processor.get_result().moves.back().move_path_type == EMovePathType::Arc_move_ccw);
    REQUIRE_FALSE(first_arc.empty());

    const std::string wipe_start = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Start) + "\n";
    const std::string wipe_end   = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_End) + "\n";
    processor.process_buffer("G1 X0 Y12 F6000\nG1 X2 Y12 E1 F600\n" + wipe_start + "G1 X3 Y12 E-0.1\n" + wipe_end + "G22\nG23\nT1\n");
    bool travel = false, extrusion = false, wipe = false, retract = false, unretract = false, tool_change = false;
    for (size_t i = first_arc_index + 1; i < processor.get_result().moves.size(); ++i) {
        const auto& move = processor.get_result().moves[i];
        REQUIRE_FALSE(move.is_arc_move());
        REQUIRE(move.interpolation_points.empty());
        travel |= move.type == EMoveType::Travel;
        extrusion |= move.type == EMoveType::Extrude;
        wipe |= move.type == EMoveType::Wipe;
        retract |= move.type == EMoveType::Retract;
        unretract |= move.type == EMoveType::Unretract;
        tool_change |= move.type == EMoveType::Tool_change;
    }
    REQUIRE(travel);
    REQUIRE(extrusion);
    REQUIRE(wipe);
    REQUIRE(retract);
    REQUIRE(unretract);
    REQUIRE(tool_change);

    const std::string second_arc = "G2 X13 Y12 I5 J0 E1 F600\n";
    processor.process_buffer(second_arc);
    const auto& last = processor.get_result().moves.back();
    REQUIRE(last.move_path_type == EMovePathType::Arc_move_cw);
    REQUIRE_FALSE(last.interpolation_points.empty());
    GCodeProcessor fresh;
    fresh.apply_config(static_cast<const PrintConfig&>(config));
    fresh.initialize("arc-payload-reference.gcode");
    fresh.process_buffer("G90\nM83\nG1 X3 Y12 Z0.4 F6000\nT1\n" + second_arc);
    const auto& expected = fresh.get_result().moves.back();
    REQUIRE(last.type == expected.type);
    REQUIRE(last.feedrate == expected.feedrate);
    REQUIRE(last.delta_extruder == expected.delta_extruder);
    REQUIRE(last.position.x() == expected.position.x());
    REQUIRE(last.position.y() == expected.position.y());
    REQUIRE(last.position.z() == expected.position.z());
    REQUIRE(last.arc_center_position.x() == expected.arc_center_position.x());
    REQUIRE(last.arc_center_position.y() == expected.arc_center_position.y());
    REQUIRE(last.arc_center_position.z() == expected.arc_center_position.z());
    REQUIRE(last.interpolation_points.size() == expected.interpolation_points.size());
    for (size_t i = 0; i < last.interpolation_points.size(); ++i) {
        REQUIRE(last.interpolation_points[i].x() == expected.interpolation_points[i].x());
        REQUIRE(last.interpolation_points[i].y() == expected.interpolation_points[i].y());
        REQUIRE(last.interpolation_points[i].z() == expected.interpolation_points[i].z());
    }
    const auto& first_stored = processor.get_result().moves[first_arc_index].interpolation_points;
    REQUIRE(first_stored.size() == first_arc.size());
    for (size_t i = 0; i < first_arc.size(); ++i) {
        REQUIRE(first_stored[i].x() == first_arc[i].x());
        REQUIRE(first_stored[i].y() == first_arc[i].y());
        REQUIRE(first_stored[i].z() == first_arc[i].z());
    }

    processor.reset();
    processor.apply_config(static_cast<const PrintConfig&>(config));
    processor.initialize("arc-payload-reused.gcode");
    processor.process_buffer("G90\nM83\nG1 X3 Y12 Z0.4 F6000\n");
    for (const auto& move : processor.get_result().moves)
        REQUIRE(move.interpolation_points.empty());
    processor.process_buffer("T1\n" + second_arc);
    const auto& reused = processor.get_result().moves.back();
    REQUIRE(reused.interpolation_points.size() == expected.interpolation_points.size());
    for (size_t i = 0; i < reused.interpolation_points.size(); ++i) {
        REQUIRE(reused.interpolation_points[i].x() == expected.interpolation_points[i].x());
        REQUIRE(reused.interpolation_points[i].y() == expected.interpolation_points[i].y());
        REQUIRE(reused.interpolation_points[i].z() == expected.interpolation_points[i].z());
    }
}

namespace {
struct PostprocessFixtureFile
{
    std::string path = (boost::filesystem::temp_directory_path() /
                        boost::filesystem::unique_path("postprocess-reuse-%%%%-%%%%.gcode")).string();
    ~PostprocessFixtureFile()
    {
        boost::system::error_code ignored;
        boost::filesystem::remove(path, ignored);
        boost::filesystem::remove(path + ".postprocess", ignored);
    }
    void write(const std::string &bytes) const
    {
        boost::nowide::ofstream file(path, std::ios::binary);
        REQUIRE(file.is_open());
        file.write(bytes.data(), std::streamsize(bytes.size()));
        REQUIRE(file.good());
    }
    std::string read() const
    {
        boost::nowide::ifstream file(path, std::ios::binary);
        REQUIRE(file.is_open());
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
};
std::vector<size_t> postprocess_line_ends(const std::string &bytes)
{
    std::vector<size_t> ends;
    for (size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] == '\n') ends.push_back(i + 1);
    return ends;
}
FullPrintConfig postprocess_config(bool backtrace)
{
    FullPrintConfig config = FullPrintConfig::defaults();
    config.gcode_flavor.value = gcfMarlinFirmware;
    config.disable_m73.value = true;
    config.single_extruder_multi_material.value = false;
    config.filament_diameter.values = {1.75, 1.75};
    config.use_relative_e_distances.value = true;
    config.preheat_time.value = backtrace ? 120.f : 0.f;
    config.preheat_steps.value = 4;
    config.nozzle_temperature.values = {200, 210};
    config.nozzle_temperature_initial_layer.values = {200, 210};
    return config;
}
}

TEST_CASE("Postprocessing preserves mixed line bytes and maps across both retention policies", "[GCodeProcessor][PostprocessReuse]")
{
    for (bool backtrace : {false, true}) {
        const auto config = postprocess_config(backtrace);
        std::string input = "G90\nM83\n\n; opaque metadata\r\n";
        for (size_t i = 0; i < 2200; ++i) {
            input += "G1 X" + std::to_string(i % 2 ? 100 : 0) +
                     " Y0 E1 F600 ; immutable motion text retained across the backtrace window";
            input += i % 3 ? "\n" : "\r\n";
        }
        // Larger than both the 64KiB pool and 128KiB retained output scratch.
        input += ";" + std::string(196608, 'q') + "\r\n";
        for (size_t i = 0; i < 40; ++i)
            input += "G1 X" + std::to_string(i % 2 ? 100 : 0) + " Y0 E1 F600\n";
        input += "; binary prefix";
        input += char(0);
        input += "preserved raw tail\n; tail after NUL\n";
        PostprocessFixtureFile file;
        file.write(input);
        Print print;
        GCodeProcessor processor;
        processor.set_print(&print);
        processor.apply_config(static_cast<const PrintConfig &>(config));
        processor.initialize(file.path);
        processor.process_buffer(input);
        REQUIRE(processor.get_result().backtrace_enabled == backtrace);
        std::vector<unsigned int> original_ids;
        for (const auto &move : processor.get_result().moves) original_ids.push_back(move.gcode_id);
        processor.finalize(true);
        REQUIRE(file.read() == input);
        REQUIRE(processor.get_result().lines_ends == postprocess_line_ends(input));
        REQUIRE(processor.get_result().moves.size() == original_ids.size());
        for (size_t i = 0; i < original_ids.size(); ++i)
            REQUIRE(processor.get_result().moves[i].gcode_id == original_ids[i]);
    }
}

TEST_CASE("Postprocessing retains preheat insertion and move line references", "[GCodeProcessor][PostprocessReuse]")
{
    const auto config = postprocess_config(true);
    std::string input = "G90\nM83\nG28\nT0\nM104 S120 T1 ; cooldown\n";
    for (size_t i = 0; i < 20; ++i)
        input += "G1 X" + std::to_string(i % 2 ? 100 : 0) + " Y0 E1 F600\n";
    input += "T1\nG1 X50 Y0 E1 F600\n";
    PostprocessFixtureFile file;
    file.write(input);
    Print print;
    GCodeProcessor processor;
    processor.set_print(&print);
    processor.apply_config(static_cast<const PrintConfig &>(config));
    processor.initialize(file.path);
    processor.process_buffer(input);
    processor.finalize(true);
    const auto output = file.read();
    REQUIRE(output.find("M104 S210 T1") != std::string::npos);
    REQUIRE(output.find("preheat T1") != std::string::npos);
    REQUIRE(output.find("preheat T1") < output.find("\nT1\n"));
    REQUIRE(processor.get_result().lines_ends == postprocess_line_ends(output));
    const std::string expected_output =
        "G90\n"
        "M83\n"
        "G28\n"
        "T0\n"
        "M104 S120 T1 ; cooldown\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "M104 S210 T1 ; preheat T1 time: 130s\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "M104 S210 T1 ; preheat T1 time: 100s\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "M104 S210 T1 ; preheat T1 time: 60s\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "M104 S210 T1 ; preheat T1 time: 30s\n"
        "G1 X100 Y0 E1 F600\n"
        "G1 X0 Y0 E1 F600\n"
        "G1 X100 Y0 E1 F600\n"
        "T1\n"
        "G1 X50 Y0 E1 F600\n";
    // Freeze the unchanged R3 backtrace mapping, including its existing
    // convention: move7 (an extrusion) points at inserted preheat line13.
    // Buffer reuse must preserve every legacy ID, not reinterpret that map.
    const std::vector<unsigned int> expected_ids = {0, 6, 7, 8, 9, 10, 12, 13, 14, 15, 17, 18, 19, 20, 21, 23, 24, 25, 26, 28, 29, 30, 31};
    const std::vector<size_t> expected_ends = {4, 8, 12, 15, 39, 56, 75, 92, 111, 128, 147, 164, 201, 220, 237, 256, 293, 310, 329, 346, 365, 401, 418, 437, 454, 490, 509, 526, 545, 548, 566};
    REQUIRE(output == expected_output);
    REQUIRE(processor.get_result().lines_ends == expected_ends);
    std::vector<unsigned int> actual_ids;
    for (const auto &move : processor.get_result().moves) actual_ids.push_back(move.gcode_id);
    REQUIRE(actual_ids == expected_ids);
    const auto &moves = processor.get_result().moves;
    const auto scalar_bits = [](float value) { uint32_t bits; std::memcpy(&bits, &value, sizeof(bits)); return bits; };
    REQUIRE(moves.front().type == EMoveType::Noop);
    for (size_t i = 1; i <= 20; ++i) {
        REQUIRE(moves[i].type == (i == 1 ? EMoveType::Unretract : EMoveType::Extrude));
        REQUIRE(moves[i].position.x() == (i % 2 ? 0.f : 100.f));
        REQUIRE(scalar_bits(moves[i].feedrate) == 0x41200001u); // Exact unchanged-R3 mm/min conversion result.
        REQUIRE(moves[i].delta_extruder == 1.f);
    }
    REQUIRE(moves[7].type == EMoveType::Extrude);
    REQUIRE(moves[7].gcode_id == 13);
    REQUIRE(std::string_view(output).substr(expected_ends[11], expected_ends[12] - expected_ends[11]) ==
            "M104 S210 T1 ; preheat T1 time: 130s\n");
    REQUIRE(moves[21].type == EMoveType::Tool_change);
    REQUIRE(moves[21].extruder_id == 1);
    REQUIRE(moves[22].type == EMoveType::Extrude);
    REQUIRE(moves[22].position.x() == 50.f);
    REQUIRE(scalar_bits(moves[22].feedrate) == 0x41200001u); // Same exact conversion for the final move.
    REQUIRE(moves[22].delta_extruder == 1.f);

}
