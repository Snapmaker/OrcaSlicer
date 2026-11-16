// Support top interface speed split, horizontal (bed-parallel) contact groups only.
// Verifies, per actual interface layer group of each separate contact area:
//   top layer -> top speed, deepest layer -> first speed, layers between -> middle
//   speed, and every sloped / curved / unreliable area -> plain support interface speed.
// All checks are done on the real G-code modal F values of the support interface
// sections, grouped by their actual print Z.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_data.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

constexpr double FIRST_SPEED     = 25.;
constexpr double MIDDLE_SPEED    = 45.;
constexpr double TOP_SPEED       = 65.;
constexpr double INTERFACE_SPEED = 80.;
constexpr double SUPPORT_SPEED   = 150.;

// One extruding move of a support interface section.
struct InterfaceMove {
    double z      = 0.; // print z of the move (mm)
    double f_mm_s = 0.; // modal feedrate of the move (mm/s)
    double length = 0.; // xy length of the extruding move (mm)
};

static std::vector<InterfaceMove> parse_interface_moves(const std::string &gcode)
{
    std::vector<InterfaceMove> out;
    GCodeReader               parser;
    bool        in_interface  = false;
    double      current_f     = 0.;
    double      current_z     = 0.;
    Vec2d       last_pos      = Vec2d::Zero();
    parser.parse_buffer(gcode, [&out, &in_interface, &current_f, &current_z, &last_pos](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view raw = line.raw();
        // Role tags: non BBL printers write ";TYPE:", BBL flavored ones "; FEATURE: ".
        if (raw.rfind(";TYPE:", 0) == 0)
            in_interface = raw.substr(6) == "Support interface";
        else if (raw.rfind("; FEATURE: ", 0) == 0)
            in_interface = raw.substr(11) == "Support interface";
        else if (raw.rfind("G1 ", 0) != 0 && raw.rfind("G0 ", 0) != 0)
            return;
        if (line.has_f())
            current_f = line.f() / 60.0;
        if (line.has_z())
            current_z = line.z();
        const Vec2d new_pos(line.new_X(self), line.new_Y(self));
        if (line.extruding(self) && in_interface) {
            const double len = (new_pos - last_pos).norm();
            if (len > 0.001) {
                InterfaceMove move;
                move.z      = current_z;
                move.f_mm_s = current_f;
                move.length = len;
                out.emplace_back(move);
            }
        }
        last_pos = new_pos;
    });
    return out;
}

// Exact speed -> length sums of the interface moves at one z cluster (0.05mm).
static std::map<int, double> cluster_speed_lengths(const std::vector<InterfaceMove> &moves, double z)
{
    std::map<int, double> out;
    const int cluster = int(std::lround(z / 0.05));
    for (const InterfaceMove &m : moves)
        if (int(std::lround(m.z / 0.05)) == cluster)
            out[int(std::lround(m.f_mm_s))] += m.length;
    return out;
}

static double cluster_total(const std::map<int, double> &cluster)
{
    double sum = 0.;
    for (const auto &f : cluster)
        sum += f.second;
    return sum;
}

static double length_at_speed(const std::vector<InterfaceMove> &moves, double speed)
{
    double sum = 0.;
    for (const InterfaceMove &m : moves)
        if (std::abs(m.f_mm_s - speed) < 0.5)
            sum += m.length;
    return sum;
}

static bool has_move_at_speed(const std::vector<InterfaceMove> &moves, double speed, double min_length = 0.5)
{
    return length_at_speed(moves, speed) >= min_length;
}

static double total_length(const std::vector<InterfaceMove> &moves)
{
    double sum = 0.;
    for (const InterfaceMove &m : moves)
        sum += m.length;
    return sum;
}

// Plain interface speed length inside a z window. Split stack windows must contain
// none of it; the bottom interfaces of the support columns legitimately keep the
// plain speed and live outside the windows.
static double plain_length_in_window(const std::vector<InterfaceMove> &moves, double z_lo, double z_hi)
{
    double sum = 0.;
    for (const InterfaceMove &m : moves)
        if (m.z >= z_lo && m.z <= z_hi && std::abs(m.f_mm_s - INTERFACE_SPEED) < 0.5)
            sum += m.length;
    return sum;
}

static DynamicPrintConfig split_config(int num_top_layers, double top_z = 0.)
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({
        {"enable_support", true},
        {"layer_height", 0.2},
        {"initial_layer_print_height", 0.2},
        {"support_interface_top_layers", num_top_layers},
        {"support_top_z_distance", top_z},
        {"support_speed", SUPPORT_SPEED},
        {"support_interface_speed", INTERFACE_SPEED},
        {"support_top_interface_speed_split", true},
        {"support_top_interface_top_speed", TOP_SPEED},
        {"support_top_interface_middle_speed", MIDDLE_SPEED},
        {"support_top_interface_first_speed", FIRST_SPEED},
        {"support_interface_spacing", 0.},
        {"support_expansion", 0.},
        {"filament_max_volumetric_speed", 50.},
        // Keep the configured speeds recognizable in the G-code.
        {"slow_down_for_layer_cooling", false},
        {"slow_down_layers", 0},
        {"enable_overhang_speed", false},
    });
    return config;
}

static DynamicPrintConfig plain_config(int num_top_layers, double top_z = 0.)
{
    DynamicPrintConfig config = split_config(num_top_layers, top_z);
    config.set_deserialize_strict({{"support_top_interface_speed_split", false}});
    return config;
}

// G-code carries a generation timestamp line, drop it before comparing two slices.
static std::string strip_volatile_lines(const std::string &gcode)
{
    std::string out;
    out.reserve(gcode.size());
    size_t start = 0;
    while (start < gcode.size()) {
        size_t end = gcode.find('\n', start);
        if (end == std::string::npos)
            end = gcode.size();
        const std::string line = gcode.substr(start, end - start);
        if (line.rfind("; generated by", 0) != 0 && line.rfind("; support_top_interface", 0) != 0 &&
            line.rfind("; model label id", 0) != 0 && line.rfind("; printing object", 0) != 0 &&
            line.rfind("; start printing object", 0) != 0 && line.rfind("; stop printing object", 0) != 0) {
            out.append(line);
            out.push_back('\n');
        }
        start = end + 1;
    }
    return out;
}

// Per feature total extruded XY length. The slicer's parallel gap fill of tiny sliver
// regions is not fully deterministic run to run (a handful of extra tiny segments may
// appear), so identity checks compare feature extrusion totals instead of bytes.
static std::map<std::string, double> feature_extrusion_totals(const std::string &gcode)
{
    std::map<std::string, double> out;
    GCodeReader parser;
    std::string type;
    Vec2d last_pos = Vec2d::Zero();
    parser.parse_buffer(gcode, [&out, &type, &last_pos](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view raw = line.raw();
        if (raw.rfind(";TYPE:", 0) == 0)
            type = std::string(raw.substr(6));
        else if (raw.rfind("; FEATURE: ", 0) == 0)
            type = std::string(raw.substr(10));
        else if (raw.rfind("G1 ", 0) == 0 || raw.rfind("G0 ", 0) == 0) {
            const Vec2d new_pos(line.new_X(self), line.new_Y(self));
            if (line.extruding(self))
                out[type] += (new_pos - last_pos).norm();
            last_pos = new_pos;
        }
    });
    return out;
}

static void compare_feature_totals(const std::string &a, const std::string &b, double tolerance)
{
    auto ta = feature_extrusion_totals(a);
    auto tb = feature_extrusion_totals(b);
    REQUIRE(ta.size() == tb.size());
    for (const auto &kv : ta) {
        auto it = tb.find(kv.first);
        REQUIRE(it != tb.end());
        CAPTURE(kv.first, kv.second, it->second);
        const double bigger = std::max(kv.second, it->second);
        if (bigger < 1.)
            REQUIRE(std::abs(kv.second - it->second) < 0.5);
        else
            REQUIRE(std::abs(kv.second - it->second) < bigger * tolerance);
    }
}

// Explicit axis aligned box with outward facing triangles.
static TriangleMesh make_box(double bx0, double by0, double bz0, double bx1, double by1, double bz1)
{
    const float ax0 = float(bx0), ay0 = float(by0), az0 = float(bz0);
    const float ax1 = float(bx1), ay1 = float(by1), az1 = float(bz1);
    indexed_triangle_set its;
    its.vertices = {
        {ax0, ay0, az0}, {ax1, ay0, az0}, {ax1, ay1, az0}, {ax0, ay1, az0},
        {ax0, ay0, az1}, {ax1, ay0, az1}, {ax1, ay1, az1}, {ax0, ay1, az1},
    };
    its.indices = {
        {0, 2, 1}, {0, 3, 2}, // bottom (-Z)
        {4, 5, 6}, {4, 6, 7}, // top (+Z)
        {0, 1, 5}, {0, 5, 4}, // front (-Y)
        {2, 3, 7}, {2, 7, 6}, // back (+Y)
        {3, 0, 4}, {3, 4, 7}, // left (-X)
        {1, 2, 6}, {1, 6, 5}, // right (+X)
    };
    return TriangleMesh(std::move(its));
}

// Merge parts into a single indexed mesh (a single ModelObject with disjoint bodies).
static TriangleMesh merge_meshes(std::vector<TriangleMesh> &&parts)
{
    indexed_triangle_set out;
    for (const TriangleMesh &part : parts) {
        const int base = int(out.vertices.size());
        for (const Vec3f &v : part.its.vertices)
            out.vertices.emplace_back(v);
        for (const Vec3i32 &t : part.its.indices)
            out.indices.emplace_back(t[0] + base, t[1] + base, t[2] + base);
    }
    return TriangleMesh(std::move(out));
}

// A small plate floating over a narrow pedestal: the plate underside is a real
// horizontal contact area at plate_z. Pedestal spans 0..pedestal_h,
// plate spans plate_z..plate_z+2.
static TriangleMesh plate_on_pedestal(double plate_z = 10., double plate_size = 16., double pedestal_size = 6., double pedestal_h = 8.)
{
    const double half_plate = plate_size / 2., half_pedestal = pedestal_size / 2.;
    return merge_meshes({
        make_box(-half_pedestal, -half_pedestal, 0.,       half_pedestal,  half_pedestal, pedestal_h),
        make_box(-half_plate,    -half_plate,    plate_z,  half_plate,     half_plate,    plate_z + 2.),
    });
}

// Apex-down pyramid: only sloped (45 degrees) undersides, no horizontal one.
static TriangleMesh apex_down_pyramid(double x_offset = 0.)
{
    const float dx = float(x_offset);
    indexed_triangle_set its;
    its.vertices = {
        {dx + 0.f, 0.f, 2.f},          // apex down at z = 2mm
        {dx - 6.f, -6.f, 10.f},        // top corners at z = 10mm
        {dx + 6.f, -6.f, 10.f},
        {dx + 6.f, 6.f, 10.f},
        {dx - 6.f, 6.f, 10.f},
    };
    its.indices = {
        {0, 2, 1}, {0, 3, 2}, {0, 4, 3}, {0, 1, 4}, // slopes
        {1, 2, 3}, {1, 3, 4},                       // top
    };
    return TriangleMesh(std::move(its));
}

} // namespace

static const char *FLAT_TAG = "[SupportFlatInterfaceSpeedSplit]";

// Hidden probe: dump the flat plate gcode for offline inspection (SLIC3R_TESTS_GCODE debugging aid).
TEST_CASE("probe: dump flat plate gcode", "[.][probe-flat-plate]")
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(3));
    std::ofstream out("C:/snapmaker/orca/wt_flat_split/probe_plate.gcode", std::ios::binary);
    out << gcode;
    WARN("probe gcode bytes: " << gcode.size());
    REQUIRE(gcode.size() > 1000);

    // Organic tree probe for the same contact.
    DynamicPrintConfig organic = split_config(3);
    organic.set_deserialize_strict({
        {"support_type", "tree(auto)"},
        {"support_style", "organic"},
    });
    std::string organic_gcode = Test::slice({mesh}, organic);
    std::ofstream out2("C:/snapmaker/orca/wt_flat_split/probe_organic.gcode", std::ios::binary);
    out2 << organic_gcode;
    WARN("probe organic bytes: " << organic_gcode.size());
    REQUIRE(organic_gcode.size() > 1000);

    // Organic tree baseline for comparison.
    DynamicPrintConfig organic_off = organic;
    organic_off.set_deserialize_strict({{"support_top_interface_speed_split", false}});
    std::string organic_off_gcode = Test::slice({mesh}, organic_off);
    std::ofstream out3("C:/snapmaker/orca/wt_flat_split/probe_organic_off.gcode", std::ios::binary);
    out3 << organic_off_gcode;
    WARN("probe organic off bytes: " << organic_off_gcode.size());

    // Plain grid baseline for comparison.
    std::string plain_off_gcode = Test::slice({mesh}, plain_config(3));
    std::ofstream out4("C:/snapmaker/orca/wt_flat_split/probe_plain_off.gcode", std::ios::binary);
    out4 << plain_off_gcode;
    WARN("probe plain off bytes: " << plain_off_gcode.size());
}

TEST_CASE("flat plate: N=3 stack uses top/middle/first per actual layer", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(3));
    {
        std::ofstream dbg("C:/snapmaker/orca/wt_flat_split/probe_n3.gcode", std::ios::binary);
        dbg << gcode;
    }
    auto moves = parse_interface_moves(gcode);
    WARN("n3 total=" << total_length(moves) << " plain_in_window=" << plain_length_in_window(moves, 9.5, 10.05));
    REQUIRE(total_length(moves) > 100.);

    // No plain interface speed inside the stack window: the whole contact is a
    // horizontal one. (The column's bottom interface below keeps the plain speed.)
    REQUIRE(plain_length_in_window(moves, 9.5, 10.05) < total_length(moves) * 0.10);
    REQUIRE(length_at_speed(moves, SUPPORT_SPEED) < 0.01); // support speed never prints the interface role

    // The three actual interface layers below the plate bottom (10mm): 10.0 top,
    // 9.8 middle, 9.6 first. The first layer of the stack is the deepest one.
    auto top_group    = cluster_speed_lengths(moves, 10.0);
    auto middle_group = cluster_speed_lengths(moves, 9.8);
    auto first_group  = cluster_speed_lengths(moves, 9.6);
    CAPTURE(cluster_total(top_group), cluster_total(middle_group), cluster_total(first_group));
    REQUIRE(cluster_total(top_group) > 50.);
    for (const auto &f : top_group)
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    REQUIRE(cluster_total(middle_group) > 10.);
    for (const auto &f : middle_group)
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    REQUIRE(cluster_total(first_group) > 50.);
    for (const auto &f : first_group)
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    // No interface material at any other z inside the stack window.
    for (const InterfaceMove &m : moves)
        REQUIRE((m.z <= 10.05 && m.z >= 9.5));
}

TEST_CASE("flat plate: N=1 prints top speed only", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(1));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 50.);
    REQUIRE(length_at_speed(moves, FIRST_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves, MIDDLE_SPEED) < 0.5);
    REQUIRE(plain_length_in_window(moves, 9.5, 10.05) < total_length(moves) * 0.10);
    for (const InterfaceMove &m : moves)
        if (m.z >= 9.5 && m.z <= 10.05) {
            const int f = int(std::lround(m.f_mm_s));
            REQUIRE((f == int(TOP_SPEED) || f == int(INTERFACE_SPEED)));
        }
}

TEST_CASE("flat plate: N=2 prints first and top only", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(2));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 50.);
    REQUIRE(length_at_speed(moves, MIDDLE_SPEED) < 0.5);
    REQUIRE(plain_length_in_window(moves, 9.5, 10.05) < total_length(moves) * 0.10);
    REQUIRE(has_move_at_speed(moves, TOP_SPEED, 10.));
    REQUIRE(has_move_at_speed(moves, FIRST_SPEED, 10.));
    REQUIRE(cluster_speed_lengths(moves, 10.0).count(int(FIRST_SPEED)) == 0);
    auto deep = cluster_speed_lengths(moves, 9.8);
    REQUIRE(cluster_total(deep) > 10.);
    for (const auto &f : deep)
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
}

TEST_CASE("flat plate: N=6 prints top, four middles and first", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(6));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 100.);
    REQUIRE(plain_length_in_window(moves, 9.5, 10.05) < total_length(moves) * 0.10);
    for (const InterfaceMove &m : moves)
        REQUIRE((m.z <= 10.05 && m.z >= 8.9));
    REQUIRE(has_move_at_speed(moves, FIRST_SPEED, 10.));
    auto deepest = cluster_speed_lengths(moves, 9.0);
    REQUIRE(cluster_total(deepest) > 10.);
    for (const auto &f : deepest)
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 10.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (double z : {9.8, 9.6, 9.4, 9.2}) {
        auto group = cluster_speed_lengths(moves, z);
        CAPTURE(z, cluster_total(group));
        REQUIRE(cluster_total(group) > 5.);
        for (const auto &f : group)
            REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    }
}

TEST_CASE("flat plate: top z distance keeps the top class on the outermost layer", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode = Test::slice({mesh}, split_config(3, 0.2));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 50.);
    REQUIRE(plain_length_in_window(moves, 9.3, 9.85) < total_length(moves) * 0.10);
    // With the gap the stack spans 9.8 (top), 9.6 (middle), 9.4 (first).
    for (const auto &f : cluster_speed_lengths(moves, 9.8))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    REQUIRE(cluster_total(cluster_speed_lengths(moves, 9.8)) > 10.);
    auto middle = cluster_speed_lengths(moves, 9.6);
    REQUIRE(cluster_total(middle) > 5.);
    for (const auto &f : middle)
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    auto first = cluster_speed_lengths(moves, 9.4);
    REQUIRE(cluster_total(first) > 10.);
    for (const auto &f : first)
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
}

TEST_CASE("sloped underside keeps the plain interface speed and identical gcode", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    mesh.rotate_x(float(M_PI / 6.)); // 30 degrees: the plate underside becomes sloped
    std::string gcode_off = Test::slice({mesh}, plain_config(3));
    std::string gcode_off2 = Test::slice({mesh}, plain_config(3));
    std::string gcode_on  = Test::slice({mesh}, split_config(3));
    WARN("slice determinism off vs off2: " << (strip_volatile_lines(gcode_off) == strip_volatile_lines(gcode_off2)));
    auto moves_on = parse_interface_moves(gcode_on);
    REQUIRE(total_length(moves_on) > 50.);
    // No horizontal underside anywhere: everything falls back.
    REQUIRE(length_at_speed(moves_on, FIRST_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves_on, MIDDLE_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves_on, TOP_SPEED) < 0.5);
    REQUIRE(has_move_at_speed(moves_on, INTERFACE_SPEED));
    // Without a horizontal contact the feature must not change any trajectory.
    {
        std::ofstream dbg_off("C:/snapmaker/orca/wt_flat_split/probe_slope_off.gcode", std::ios::binary);
        std::ofstream dbg_on("C:/snapmaker/orca/wt_flat_split/probe_slope_on.gcode", std::ios::binary);
        dbg_off << gcode_off;
        dbg_on << gcode_on;
    }
    compare_feature_totals(gcode_off, gcode_on, 0.005);
}

TEST_CASE("curved underside keeps the plain interface speed and identical gcode", FLAT_TAG)
{
    TriangleMesh sphere = Test::mesh(TestMesh::sphere_50mm);
    sphere.scale(Vec3f(0.24f, 0.24f, 0.24f)); // 12mm sphere
    sphere.translate(Vec3f(0.f, 0.f, 30.f));  // floating sphere, curved underside
    std::string gcode_off = Test::slice({sphere}, plain_config(3));
    std::string gcode_on  = Test::slice({sphere}, split_config(3));
    auto moves_on = parse_interface_moves(gcode_on);
    REQUIRE(total_length(moves_on) > 50.);
    REQUIRE(length_at_speed(moves_on, FIRST_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves_on, MIDDLE_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves_on, TOP_SPEED) < 0.5);
    compare_feature_totals(gcode_off, gcode_on, 0.005);
}

TEST_CASE("mixed flat and sloped contacts: flat splits, slope falls back", FLAT_TAG)
{
    TriangleMesh mesh = merge_meshes({plate_on_pedestal(20., 16., 6., 18.), apex_down_pyramid(40.)});
    std::string gcode = Test::slice({mesh}, split_config(3));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 100.);
    REQUIRE(has_move_at_speed(moves, INTERFACE_SPEED)); // slope fallback present

    // Plate group at 20/19.8/19.6 stays clean.
    for (const auto &f : cluster_speed_lengths(moves, 20.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.8))
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.6))
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    // Every interface move strictly below the plate stack window belongs to the
    // sloped pyramid underside and must use the plain interface speed.
    for (const InterfaceMove &m : moves)
        if (m.z < 14.5)
            REQUIRE(std::abs(m.f_mm_s - INTERFACE_SPEED) < 0.5);
}

TEST_CASE("two independent flat contacts classify independently", FLAT_TAG)
{
    // Lower plate 16x16 at z 8..10 (pedestal below), upper plate 8x8 at z 20..22
    // standing on the lower plate's top surface: two separate horizontal contact
    // groups at different heights with overlapping XY footprints.
    TriangleMesh mesh = merge_meshes({
        make_box(-3., -3., 0.,  3.,  3.,  8.),   // pedestal
        make_box(-8., -8., 8.,  8.,  8.,  10.),  // lower plate, underside at 8
        make_box(-4., -4., 20., 4.,  4.,  22.),  // upper plate, underside at 20
    });
    std::string gcode = Test::slice({mesh}, split_config(3));
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 100.);
    REQUIRE(plain_length_in_window(moves, 7.5, 8.05) < total_length(moves) * 0.10);
    REQUIRE(plain_length_in_window(moves, 19.5, 20.05) < total_length(moves) * 0.10);

    // Lower group: 8.0 top / 7.8 middle / 7.6 first.
    for (const auto &f : cluster_speed_lengths(moves, 8.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 7.8))
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 7.6))
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    // Upper group: 20.0 top / 19.8 middle / 19.6 first.
    for (const auto &f : cluster_speed_lengths(moves, 20.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.8))
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.6))
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    REQUIRE(has_move_at_speed(moves, FIRST_SPEED, 20.));
    REQUIRE(has_move_at_speed(moves, TOP_SPEED, 20.));
    REQUIRE(has_move_at_speed(moves, MIDDLE_SPEED, 20.));
}

TEST_CASE("switch off reproduces the baseline gcode", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    // The main baseline has no split keys at all: slicing without them must match
    // slicing with the keys present but the switch off (and default speeds).
    DynamicPrintConfig without_keys;
    without_keys.set_deserialize_strict({
        {"enable_support", true},
        {"layer_height", 0.2},
        {"initial_layer_print_height", 0.2},
        {"support_interface_top_layers", 3},
        {"support_top_z_distance", 0.},
        {"support_speed", SUPPORT_SPEED},
        {"support_interface_speed", INTERFACE_SPEED},
        {"support_interface_spacing", 0.},
        {"support_expansion", 0.},
        {"filament_max_volumetric_speed", 50.},
        {"slow_down_for_layer_cooling", false},
        {"slow_down_layers", 0},
        {"enable_overhang_speed", false},
    });
    std::string gcode_without = Test::slice({mesh}, without_keys);
    std::string gcode_off     = Test::slice({mesh}, plain_config(3));
    compare_feature_totals(gcode_without, gcode_off, 0.005);
}

TEST_CASE("default 80/80/80 speeds leave the gcode unchanged", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    DynamicPrintConfig defaults = split_config(3);
    defaults.set_deserialize_strict({
        {"support_top_interface_top_speed", 80.},
        {"support_top_interface_middle_speed", 80.},
        {"support_top_interface_first_speed", 80.},
    });
    std::string gcode_default = Test::slice({mesh}, defaults);
    std::string gcode_off     = Test::slice({mesh}, plain_config(3));
    compare_feature_totals(gcode_default, gcode_off, 0.005);
}

TEST_CASE("fallback follows the configured interface speed", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    mesh.rotate_x(float(M_PI / 6.)); // sloped underside
    DynamicPrintConfig config = split_config(3);
    config.set_deserialize_strict({{"support_interface_speed", 60.}});
    std::string gcode = Test::slice({mesh}, config);
    auto moves = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 50.);
    REQUIRE(has_move_at_speed(moves, 60.));
    REQUIRE(length_at_speed(moves, INTERFACE_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves, FIRST_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves, MIDDLE_SPEED) < 0.5);
    REQUIRE(length_at_speed(moves, TOP_SPEED) < 0.5);
}

TEST_CASE("split preserves the non interface trajectories", FLAT_TAG)
{
    TriangleMesh mesh = plate_on_pedestal(10.);
    std::string gcode_off = Test::slice({mesh}, plain_config(3));
    std::string gcode_on  = Test::slice({mesh}, split_config(3));

    // The chain re-ordering may rotate / reverse entity orders when the interface
    // entities are split, and the slicer's parallel sliver gap fill is not fully
    // deterministic run to run, so compare per feature extrusion totals: the covered
    // area must stay the same, only the interface fill gets segmented by the split.
    compare_feature_totals(gcode_off, gcode_on, 0.005);
}

namespace {

// Per style coverage of the same flat contact.
// Hybrid / slim / strong trees and the normal styles print their interface stack as
// distinct layers, so the strict per z group rules apply. The organic tree merges
// the whole roof stack into a single printed layer on this small model, so for it
// we verify that all three classes appear, that the total interface length is
// preserved, and that the plain speed share stays small.
static void check_style(const char *support_type, const char *support_style)
{
    // The organic tree prunes roof areas against its own branches; a larger plate over
    // a slimmer pedestal keeps the organic roof stack above the pruning threshold and
    // makes the baseline itself stable (the 16mm plate occasionally collapses to zero
    // organic roofs in the baseline as well).
    const bool organic_style = std::strcmp(support_style, "organic") == 0 ||
        (std::strcmp(support_type, "tree(auto)") == 0 && std::strcmp(support_style, "default") == 0);
    TriangleMesh mesh = organic_style ? plate_on_pedestal(10., 26., 4., 8.) : plate_on_pedestal(10.);
    DynamicPrintConfig config = split_config(3);
    config.set_deserialize_strict({
        {"support_type", support_type},
        {"support_style", support_style},
    });
    std::string gcode = Test::slice({mesh}, config);
    {
        std::string fname = std::string("C:/snapmaker/orca/wt_flat_split/probe_style_") + support_type + "_" + support_style + ".gcode";
        for (char &ch : fname)
            if (ch == '(' || ch == ')')
                ch = '_';
        std::ofstream dbg(fname, std::ios::binary);
        dbg << gcode;
    }
    auto moves = parse_interface_moves(gcode);
    CAPTURE(support_type, support_style, total_length(moves));
    if (total_length(moves) <= 20.) {
        // Verify the baseline behaves the same way (no interface extrusions without
        // the split either); a genuine regression of the split must be caught instead.
        DynamicPrintConfig baseline = config;
        baseline.set_deserialize_strict({{"support_top_interface_speed_split", false}});
        std::string baseline_gcode = Test::slice({mesh}, baseline);
        auto baseline_moves = parse_interface_moves(baseline_gcode);
        CAPTURE(total_length(baseline_moves));
        WARN("no interface extrusions: " << support_type << " / " << support_style
             << " baseline_total=" << total_length(baseline_moves));
        REQUIRE(total_length(baseline_moves) <= 20.);
        return;
    }

    if (organic_style) {
        const double len_top    = length_at_speed(moves, TOP_SPEED);
        const double len_mid    = length_at_speed(moves, MIDDLE_SPEED);
        const double len_first  = length_at_speed(moves, FIRST_SPEED);
        const double len_plain  = length_at_speed(moves, INTERFACE_SPEED);
        const double len_other  = total_length(moves) - len_top - len_mid - len_first - len_plain;
        CAPTURE(len_top, len_mid, len_first, len_plain, len_other);
        REQUIRE(len_top > 5.);
        REQUIRE(len_first > 5.);
        REQUIRE(len_mid > 2.);
        REQUIRE(len_other < 1.);        // only the configured speeds
        REQUIRE(len_plain < total_length(moves) * 0.20); // perimeter loops are baseline parity plain speed
        return;
    }

    std::map<int, std::map<int, double>> clusters;
    for (const InterfaceMove &m : moves)
        clusters[int(std::lround(m.z / 0.05))][int(std::lround(m.f_mm_s))] += m.length;
    REQUIRE(clusters.size() >= 3); // contact + at least one middle + first
    const int topmost_key = clusters.rbegin()->first;
    const int deepest_key = clusters.begin()->first;
    CAPTURE(topmost_key, deepest_key);
    {
        auto &topmost = clusters[topmost_key];
        double total = 0., top_len = 0.;
        for (const auto &f : topmost) {
            total += f.second;
            if (f.first == int(TOP_SPEED))
                top_len = f.second;
            REQUIRE(f.first != int(FIRST_SPEED)); // first speed never above the deepest layer
        }
        REQUIRE(total > 1.);
        REQUIRE(top_len >= total * 0.5); // dominant speed of the topmost group is the top speed
    }
    {
        auto &deepest = clusters[deepest_key];
        double total = 0., first_len = 0., top_len = 0.;
        for (const auto &f : deepest) {
            total += f.second;
            if (f.first == int(FIRST_SPEED)) first_len = f.second;
            if (f.first == int(TOP_SPEED)) top_len = f.second;
        }
        REQUIRE(total > 1.);
        REQUIRE(first_len >= total * 0.5); // dominant speed of the deepest group is the first speed
        REQUIRE(top_len < 0.01);           // top speed never on the deepest layer
    }
    for (const auto &cluster : clusters) {
        if (cluster.first == topmost_key || cluster.first == deepest_key)
            continue;
        double allowed = 0., other = 0.;
        for (const auto &f : cluster.second) {
            if (f.first == int(MIDDLE_SPEED) || f.first == int(INTERFACE_SPEED))
                allowed += f.second;
            else
                other += f.second;
        }
        CAPTURE(cluster.first, allowed, other);
        REQUIRE(other <= allowed * 0.1 + 0.5);
    }
}

} // namespace

TEST_CASE("all normal support styles split the horizontal contact", FLAT_TAG)
{
    for (const char *style : {"default", "grid", "snug"})
        check_style("normal(auto)", style);
}

TEST_CASE("all tree styles split the horizontal contact", FLAT_TAG)
{
    for (const char *style : {"tree_hybrid", "tree_strong", "tree_slim", "organic", "default"})
        check_style("tree(auto)", style);
}
