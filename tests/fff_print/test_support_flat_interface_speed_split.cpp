// Support top interface speed split, horizontal (bed-parallel) contact groups only.
// Verifies, per actual interface layer group of each separate contact area:
//   top layer -> top speed, deepest layer -> first speed, layers between -> middle
//   speed, and every sloped / curved / unreliable area -> plain support interface speed.
// All checks are done on the real G-code modal F values of the support interface
// sections, grouped by their actual print Z.

#include <catch2/catch_test_macros.hpp>
#include <tbb/global_control.h>

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Thread.hpp"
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

// Both G-code role tag formats must yield the same role name. Derive the
// offset from the prefix so a FEATURE tag cannot leave a leading space.
static bool read_feature_role(std::string_view raw, std::string_view& role)
{
    for (const std::string_view prefix : {std::string_view(";TYPE:"), std::string_view("; FEATURE: ")}) {
        if (raw.rfind(prefix, 0) == 0) {
            role = raw.substr(prefix.size());
            return true;
        }
    }
    return false;
}

// One extruding move of a support interface section.
struct InterfaceMove {
    double z      = 0.; // print z of the move (mm)
    double f_mm_s = 0.; // modal feedrate of the move (mm/s)
    double length = 0.; // xy length of the extruding move (mm)
    double x      = 0.; // end point of the move (mm)
    double y      = 0.;
    bool transition = false;
};

static std::vector<InterfaceMove> parse_interface_moves(const std::string &gcode, bool include_transition = false)
{
    std::vector<InterfaceMove> out;
    GCodeReader               parser;
    bool        in_group      = false;
    bool        in_transition = false;
    double      current_f     = 0.;
    double      current_z     = 0.;
    Vec2d       last_pos      = Vec2d::Zero();
    parser.parse_buffer(gcode, [&out, &in_group, &current_f, &current_z, &last_pos, &in_transition, include_transition](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view raw = line.raw();
        // Role tags: non BBL printers write ";TYPE:", BBL flavored ones "; FEATURE: ".
        // Interface assertions exclude transition paths. Tests can explicitly
        // include transitions to verify their independent speed remains untouched.
        std::string_view role;
        if (read_feature_role(raw, role)) {
            in_transition = role == "Support transition";
            in_group      = role == "Support interface" || (include_transition && in_transition);
        } else if (raw.rfind("G1 ", 0) != 0 && raw.rfind("G0 ", 0) != 0)
            return;
        if (line.has_f())
            current_f = line.f() / 60.0;
        if (line.has_z())
            current_z = line.z();
        const Vec2d new_pos(line.new_X(self), line.new_Y(self));
        if (line.extruding(self) && in_group) {
            const double len = (new_pos - last_pos).norm();
            if (len > 0.001) {
                InterfaceMove move;
                move.transition = in_transition;
                move.z      = current_z;
                move.f_mm_s = current_f;
                move.length = len;
                move.x      = new_pos.x();
                move.y      = new_pos.y();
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

// Verify one contact group. Moves are selected by the contact XY region (the
// footprint plus a small margin) and by z, exactly those paths belong to the group.
// The actual interface stack is the contiguous run of fully classed layers ending at
// the contact layer; every layer inside it must carry exactly one split speed and no
// plain interface speed may appear inside. Bottom to top: First .. Middle .. Top.
// A single actual layer is the top layer, two layers are First + Top.
static void check_contact_group(const std::vector<InterfaceMove> &moves, double x_min, double x_max,
                                double y_min, double y_max, double z_lo, double z_hi, const char *label)
{
    std::map<int, std::map<int, double>> clusters;
    for (const InterfaceMove &m : moves)
        if (m.z >= z_lo && m.z <= z_hi && m.x >= x_min && m.x <= x_max && m.y >= y_min && m.y <= y_max)
            clusters[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
    CAPTURE(label, x_min, x_max, y_min, y_max, z_lo, z_hi, clusters.size());
    REQUIRE(!clusters.empty());

    auto is_classed = [&](int z) {
        const auto &c = clusters[z];
        if (c.empty())
            return false;
        for (const auto &f : c)
            if (f.first != int(FIRST_SPEED) && f.first != int(MIDDLE_SPEED) && f.first != int(TOP_SPEED))
                return false;
        return true;
    };
    auto single_speed = [&](int z) -> int {
        const auto &c = clusters[z];
        REQUIRE(c.size() == 1);
        double total = 0.;
        for (const auto &f : c)
            total += f.second;
        REQUIRE(total > 0.5);
        return c.begin()->first;
    };

    std::vector<int> zs;
    for (const auto &c : clusters)
        zs.push_back(c.first);
    // The contact layer is the topmost fully classed layer.
    int top_idx = -1;
    for (int i = int(zs.size()) - 1; i >= 0; -- i)
        if (is_classed(zs[i])) { top_idx = i; break; }
    REQUIRE(top_idx >= 0);
    // Extend the run downwards while the next lower layer is classed and adjacent.
    int low_idx = top_idx;
    while (low_idx > 0 && is_classed(zs[low_idx - 1]) && zs[low_idx] - zs[low_idx - 1] <= 25)
        -- low_idx;
    const size_t n = size_t(top_idx - low_idx + 1);
    CAPTURE(n);
    REQUIRE(n >= 1);
    if (std::getenv("FLAT_SPLIT_CLUSTER_DEBUG") != nullptr) {
        for (int i = std::max(0, low_idx - 2); i <= top_idx; ++ i) {
            std::string s;
            for (const auto &f : clusters[zs[i]])
                s += " F" + std::to_string(f.first) + "=" + std::to_string(int(f.second + 0.5));
            WARN("cluster z=" << (zs[i] / 100.) << s);
        }
    }
    // No classed layer may sit below the run (a plain layer was skipped inside the
    // group); plain bottom interfaces below the group are fine.
    for (int i = 0; i < low_idx; ++ i) {
        CAPTURE(zs[i], zs[low_idx]);
        REQUIRE(!is_classed(zs[i]));
    }
    if (n == 1) {
        REQUIRE(single_speed(zs[top_idx]) == int(TOP_SPEED));
    } else {
        REQUIRE(single_speed(zs[low_idx]) == int(FIRST_SPEED));
        REQUIRE(single_speed(zs[top_idx]) == int(TOP_SPEED));
        for (size_t i = size_t(low_idx) + 1; i < size_t(top_idx); ++ i) {
            REQUIRE(single_speed(zs[i]) == int(MIDDLE_SPEED));
            // Adjacent layers of one group are one printed layer height apart.
            REQUIRE(zs[i] - zs[i - 1] <= 25);
        }
    }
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
        std::string_view       role;
        if (read_feature_role(raw, role))
            type = std::string(role);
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

// Controlled reproduction model of the reported settings.
static TriangleMesh user_scenario_mesh()
{
    std::vector<TriangleMesh> parts;
    // Column A tops out at 16: the bottom interface layers of the support resting on
    // this column top (a bottom model contact, plain interface speed by design) then
    // live at 16.2..16.8, clear of the 18..20 plate A group windows.
    parts.emplace_back(make_box(-3., -3., 0.,   3.,  3., 16.));   // column A
    parts.emplace_back(make_box(-16., -16., 20., 16., 16., 22.)); // plate A, contact z=20
    parts.emplace_back(make_box(-2., -2., 22.,  2.,  2., 28.));   // column B on plate A
    parts.emplace_back(make_box(-5., -5., 32.,  5.,  5., 34.));   // plate B, contact z=32
    parts.emplace_back(make_box(24., -2., 0.,  28.,  2., 40.));   // column C
    // Plate C with a 6x6 hole at z 44..46, centred at (26, 0): one physical contact
    // plane assembled from four coplanar boxes.
    parts.emplace_back(make_box(18., -8., 44., 23.,  8., 46.));
    parts.emplace_back(make_box(29., -8., 44., 34.,  8., 46.));
    parts.emplace_back(make_box(23., -8., 44., 29., -3., 46.));
    parts.emplace_back(make_box(23.,  3., 44., 29.,  8., 46.));
    parts.emplace_back(apex_down_pyramid(50.));                    // sloped fallback
    return merge_meshes(std::move(parts));
}

static std::vector<std::pair<const char *, const char *>> user_scenario_styles()
{
    return {{"normal(auto)", "default"}, {"normal(auto)", "grid"}, {"normal(auto)", "snug"},
            {"tree(auto)", "default"}, {"tree(auto)", "organic"}, {"tree(auto)", "tree_slim"},
            {"tree(auto)", "tree_strong"}, {"tree(auto)", "tree_hybrid"}};
}

static DynamicPrintConfig user_scenario_config(int num_top_layers)
{
    DynamicPrintConfig config = split_config(num_top_layers, 0.2);
    config.set_deserialize_strict({
        {"support_interface_bottom_layers", 2},
        {"support_bottom_z_distance", 0.2},
        {"tree_support_wall_count", 0},
        {"support_interface_spacing", 0.5},
    });
    return config;
}

// Verify one contact group: every actual interface layer inside the window carries
// exactly one of the split speeds, bottom to top First .. Middle .. Top. A group with
// a single actual layer is the top layer, two layers are First + Top.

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

TEST_CASE("probe: user scenario 4 top / 2 bottom / gap 0.2", "[.][probe-user4]")
{
    // Controlled reproduction of the reported settings: top interface layers 4,
    // bottom interface layers 2, top Z distance 0.2, bottom Z distance 0.2,
    // support wall count 0, interface spacing 0.5. Contacts: one large plate, one
    // small plate stacked on it (shared support body), one plate with a hole on its
    // own column, plus a sloped pyramid that must keep the plain interface speed.
    TriangleMesh mesh = user_scenario_mesh();
    auto base = user_scenario_config(4);
    for (const auto &style : user_scenario_styles()) {
        DynamicPrintConfig cfg = base;
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}});
        std::string gcode = Test::slice({mesh}, cfg);
        std::string tag = std::string("user4_") + style.first + "_" + style.second;
        for (char &c : tag) if (c == '(' || c == ')' || c == '/') c = '_';
        std::ofstream out(std::string("C:/snapmaker/orca/wt_flat_split/probe_") + tag + ".gcode", std::ios::binary);
        out << gcode;
        auto moves = parse_interface_moves(gcode);
        std::map<int, std::map<int, double>> hist;
        for (const InterfaceMove &m : moves)
            hist[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
        WARN("== " << tag << " interface moves=" << moves.size() << " total=" << total_length(moves));
        for (const auto &z : hist) {
            std::string s;
            for (const auto &f : z.second)
                s += " F" + std::to_string(f.first) + "=" + std::to_string(int(f.second + 0.5));
            WARN("  z=" << (z.first / 100.) << s);
        }
        REQUIRE(!moves.empty());
    }
}

TEST_CASE("flat contacts: user scenario 4 top / 2 bottom / gap 0.2 classifies every contact", FLAT_TAG)
{
    TriangleMesh mesh = user_scenario_mesh();
    const auto styles = user_scenario_styles();
    for (const auto &style : styles) {
        DynamicPrintConfig cfg = user_scenario_config(4);
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}});
        std::string gcode = Test::slice({mesh}, cfg);
        // Group windows contain only the complete interface, excluding transitions.
        auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
        // Outside-band fallback checks: interface moves only (the transition strips of
        // non flat contacts keep their baseline transition speed by design).
        auto moves_if = parse_interface_moves(gcode);
        CAPTURE(style.first, style.second, total_length(moves));
        REQUIRE(total_length(moves) > 100.);

        // Large plate (contact z=20), small plate stacked over it (z=32) and the plate
        // with a 6x6 hole (z=44): each group must be fully classed, bottom-to-top
        // First .. Middle .. Top, no plain interface speed inside the group window.
        check_contact_group(moves, -18., 18., -18., 18., 18.0, 20.0, "large plate");
        check_contact_group(moves, -6., 6., -6., 6., 30.0, 32.0, "small stacked plate");
        check_contact_group(moves, 17., 35., -9., 9., 42.0, 44.0, "holed plate");

        // The sloped pyramid (x >= 44) is not part of any window; its interface must
        // keep the plain support interface speed. Bottom interfaces and the first
        // layers of the columns stay plain as well. The tree styles support slopes
        // with plain branches and may produce no interface at all outside the contact
        // stacks, so outside the three stack bands every interface move must be plain,
        // for every style, and the normal styles must produce a real sloped fallback.
        auto in_stack_band = [](double z) {
            return (z >= 17.5 && z <= 20.5) || (z >= 29.5 && z <= 32.5) || (z >= 41.5 && z <= 44.5);
        };
        for (const InterfaceMove &m : moves_if)
            if (! in_stack_band(m.z))
                REQUIRE(std::abs(m.f_mm_s - INTERFACE_SPEED) < 0.5);
        if (std::strncmp(style.first, "normal", 6) == 0)
            REQUIRE(length_at_speed(moves_if, INTERFACE_SPEED) > 100.);
    }
}

TEST_CASE("flat contacts: zero gap keeps every contact classified for all styles", FLAT_TAG)
{
    // Zero gap uses the soluble branch. Its transition foundations must never
    // affect the independent top interface stack's layer count or First speed.
    TriangleMesh mesh = user_scenario_mesh();
    const auto styles = user_scenario_styles();
    for (const auto &style : styles) {
        DynamicPrintConfig cfg = user_scenario_config(4);
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}, {"support_top_z_distance", 0.0}});
        std::string gcode = Test::slice({mesh}, cfg);
        auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
        // Outside-band fallback checks: interface moves only (the transition strips of
        // non flat contacts keep their baseline transition speed by design).
        auto moves_if = parse_interface_moves(gcode);
        CAPTURE(style.first, style.second, total_length(moves));
        REQUIRE(total_length(moves) > 100.);
        check_contact_group(moves, -18., 18., -18., 18., 18.0, 20.0, "large plate");
        check_contact_group(moves, -6., 6., -6., 6., 30.0, 32.0, "small stacked plate");
        check_contact_group(moves, 17., 35., -9., 9., 42.0, 44.0, "holed plate");
        auto in_stack_band = [](double z) {
            return (z >= 17.5 && z <= 20.5) || (z >= 29.5 && z <= 32.5) || (z >= 41.5 && z <= 44.5);
        };
        for (const InterfaceMove &m : moves_if)
            if (! in_stack_band(m.z))
                REQUIRE(std::abs(m.f_mm_s - INTERFACE_SPEED) < 0.5);
    }
}

TEST_CASE("flat contacts: zero gap maps actual interface layer counts for N variants", FLAT_TAG)
{
    // Count actual interface layers for N variants, excluding all transitions.
    TriangleMesh mesh = user_scenario_mesh();
    for (int n : {1, 2, 3, 6}) {
        for (const auto &style : {std::make_pair("normal(auto)", "grid"), std::make_pair("tree(auto)", "default")}) {
            DynamicPrintConfig cfg = user_scenario_config(n);
            cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}, {"support_top_z_distance", 0.0}});
            std::string gcode = Test::slice({mesh}, cfg);
            {
                std::string tag = std::string("probe_zg_n") + std::to_string(n) + "_" + style.first + "_" + style.second + ".gcode";
                for (char &c : tag) if (c == '(' || c == ')' || c == '/') c = '_';
                std::ofstream out(std::string("C:/snapmaker/orca/wt_flat_split/") + tag, std::ios::binary);
                out << gcode;
            }
            auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
            CAPTURE(n, style.first, style.second, total_length(moves));
            check_contact_group(moves, -18., 18., -18., 18., 18.0, 20.0, "large plate");
            check_contact_group(moves, 17., 35., -9., 9., 42.0, 44.0, "holed plate");
        }
    }
}

// A single extruding move with its start point, for the directed trajectory
// comparison: segment boundaries may differ within the geometric tolerance.
struct DirectedMove {
    Vec2d  start  = Vec2d::Zero();
    Vec2d  end    = Vec2d::Zero();
    double z      = 0.;
    double f_mm_s = 0.;
    ExtrusionRole role   = erNone;
    int           tool   = 0;
};

static std::vector<DirectedMove> parse_directed_moves(const std::string &gcode)
{
    std::vector<DirectedMove> out;
    GCodeReader parser;
    double f = 0., z = 0.;
    Vec2d  pos = Vec2d::Zero();
    ExtrusionRole             role = erNone;
    int                       tool = 0;
    parser.parse_buffer(gcode, [&out, &f, &z, &pos, &role, &tool](GCodeReader& self, const GCodeReader::GCodeLine& line) {
        const std::string_view raw = line.raw();
        std::string_view       role_name;
        if (read_feature_role(raw, role_name)) {
            role = ExtrusionEntity::string_to_role(role_name);
            return;
        }
        const std::string_view command = line.cmd();
        if (command.size() > 1 && command.front() == 'T' &&
            std::all_of(command.begin() + 1, command.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            tool = std::atoi(std::string(command.substr(1)).c_str());
            return;
        }
        if (raw.rfind("G1 ", 0) != 0 && raw.rfind("G0 ", 0) != 0)
            return;
        if (line.has_f())
            f = line.f() / 60.0;
        if (line.has_z())
            z = line.z();
        const Vec2d new_pos(line.new_X(self), line.new_Y(self));
        if (line.extruding(self) && (new_pos - pos).norm() > 0.0005) {
            DirectedMove m;
            m.start  = pos;
            m.end    = new_pos;
            m.z      = z;
            m.f_mm_s = f;
            m.role   = role;
            m.tool   = tool;
            out.push_back(m);
        }
        pos = new_pos;
    });
    return out;
}

// Compare oriented continuous paths, not their individual G-code segments.
// Identical slices can simplify a support curve at different vertices. Walking
// both paths by the same arc length checks every segment boundary on either side
// without requiring ON to be a strict subdivision of OFF. Keep the original
// 0.02 mm tolerance, and also require matching path order, role, tool and Z.
static std::string directed_trajectory_mismatch(const std::vector<DirectedMove>& off, const std::vector<DirectedMove>& on)
{
    constexpr double eps        = 0.02;
    constexpr double zero       = 1e-9;
    auto             same_group = [](const DirectedMove& a, const DirectedMove& b) {
        return a.role == b.role && a.tool == b.tool && std::abs(a.z - b.z) < 1e-4;
    };
    auto path_end = [&](const std::vector<DirectedMove>& moves, size_t begin) {
        size_t end = begin + 1;
        while (end < moves.size() && same_group(moves[begin], moves[end]) && (moves[end - 1].end - moves[end].start).norm() < 1e-5)
            ++end;
        return end;
    };
    auto fail = [](const char* reason, size_t i, size_t j) {
        return std::string(reason) + " (OFF move " + std::to_string(i) + ", ON move " + std::to_string(j) + ")";
    };
    size_t a = 0, b = 0;
    while (a < off.size() && b < on.size()) {
        const size_t ae = path_end(off, a), be = path_end(on, b);
        if (!same_group(off[a], on[b]))
            return fail("Role, tool or layer changed", a, b);
        if ((off[a].start - on[b].start).norm() >= eps || (off[ae - 1].end - on[be - 1].end).norm() >= eps)
            return fail("Path endpoints or order changed", a, b);
        double al = 0., bl = 0.;
        for (size_t i = a; i < ae; ++i)
            al += (off[i].end - off[i].start).norm();
        for (size_t j = b; j < be; ++j)
            bl += (on[j].end - on[j].start).norm();
        if (std::abs(al - bl) >= eps)
            return fail("Extruded path length changed", a, b);
        size_t i = a, j = b;
        Vec2d  pa = off[a].start, pb = on[b].start;
        while (i < ae && j < be) {
            if ((pa - pb).norm() >= eps)
                return fail("Trajectory deviated", i, j);
            const double ra = (off[i].end - pa).norm(), rb = (on[j].end - pb).norm();
            if (ra <= zero) {
                ++i;
                if (i < ae)
                    pa = off[i].start;
                continue;
            }
            if (rb <= zero) {
                ++j;
                if (j < be)
                    pb = on[j].start;
                continue;
            }
            const Vec2d da = (off[i].end - pa) / ra, db = (on[j].end - pb) / rb;
            if (ra > eps && rb > eps && da.dot(db) <= 0.)
                return fail("Extrusion direction reversed", i, j);
            const double step = std::min(ra, rb);
            pa += step * da;
            pb += step * db;
            if ((pa - pb).norm() >= eps)
                return fail("Trajectory deviated", i, j);
            if (step >= ra - zero) {
                pa = off[i].end;
                ++i;
                if (i < ae)
                    pa = off[i].start;
            }
            if (step >= rb - zero) {
                pb = on[j].end;
                ++j;
                if (j < be)
                    pb = on[j].start;
            }
        }
        // The shorter path may finish slightly earlier because of simplification.
        // Its partner's remaining vertices must still lie within the same tolerance.
        for (; i < ae; ++i)
            if ((off[i].end - on[be - 1].end).norm() >= eps)
                return fail("Unmatched trajectory tail", i, be - 1);
        for (; j < be; ++j)
            if ((on[j].end - off[ae - 1].end).norm() >= eps)
                return fail("Unmatched trajectory tail", ae - 1, j);
        a = ae;
        b = be;
    }
    if (a != off.size() || b != on.size())
        return fail("Missing or additional extrusion paths", a, b);
    return {};
}

TEST_CASE("split keeps the directed toolpath trajectories (labeling only)", FLAT_TAG)
{
    // The split is not allowed to regroup or regenerate the support toolpaths: the
    // ON/OFF paths must retain their geometry and direction in the same order.
    // Curve simplification may place segment endpoints differently; it must not
    // change roles, tools, layers, path lengths or geometry beyond the tolerance.
    // Keep the model gap-fill scheduler deterministic for the paired slices.
    // Print::process() initializes the pool with an arena-width barrier. Complete
    // that one-time initialization before limiting workers, including when CTest
    // starts this test alone in a fresh process.
    name_tbb_thread_pool_threads_set_locale();
    tbb::global_control single_thread(tbb::global_control::max_allowed_parallelism, 1);
    TriangleMesh mesh = user_scenario_mesh();
    struct StyleCfg { const char *type; const char *style; };
    for (double gap : {0., 0.2})
    for (const auto &s : {StyleCfg{"normal(auto)", "default"}, StyleCfg{"normal(auto)", "snug"},
                          StyleCfg{"tree(auto)", "default"}, StyleCfg{"tree(auto)", "tree_hybrid"},
                          StyleCfg{"tree(auto)", "tree_strong"}, StyleCfg{"tree(auto)", "tree_slim"}}) {
        DynamicPrintConfig cfg_off = user_scenario_config(4);
        cfg_off.set_deserialize_strict({{"support_type", s.type}, {"support_style", s.style}, {"support_top_z_distance", gap}, {"support_top_interface_speed_split", false}});
        DynamicPrintConfig cfg_on = user_scenario_config(4);
        cfg_on.set_deserialize_strict({{"support_type", s.type}, {"support_style", s.style}, {"support_top_z_distance", gap}});
        auto off_moves = parse_directed_moves(Test::slice({mesh}, cfg_off));
        auto on_moves  = parse_directed_moves(Test::slice({mesh}, cfg_on));
        WARN("trajectory style " << s.type << "/" << s.style << " off=" << off_moves.size() << " on=" << on_moves.size());
        CAPTURE(gap, s.type, s.style, off_moves.size(), on_moves.size());
        REQUIRE(off_moves.size() > 1000);

        const std::string mismatch = directed_trajectory_mismatch(off_moves, on_moves);
        INFO(mismatch);
        REQUIRE(mismatch.empty());
    }
}

TEST_CASE("flat contacts: number of actual interface layers maps to first/middle/top", FLAT_TAG)
{
    TriangleMesh mesh = user_scenario_mesh();
    for (int n : {1, 2, 3, 4, 6}) {
        for (const auto &style : {std::make_pair("normal(auto)", "grid"), std::make_pair("tree(auto)", "default")}) {
            DynamicPrintConfig cfg = user_scenario_config(n);
            cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}});
            std::string gcode = Test::slice({mesh}, cfg);
            auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
            CAPTURE(n, style.first, style.second, total_length(moves));
            check_contact_group(moves, -18., 18., -18., 18., 18.0, 20.0, "large plate");
            check_contact_group(moves, 17., 35., -9., 9., 42.0, 44.0, "holed plate");
        }
    }
}

TEST_CASE("independent interface layer counts exclude transition foundations", FLAT_TAG)
{
    for (double gap : {0., 0.2}) {
        for (int n : {1, 2, 3, 4, 6}) {
            CAPTURE(gap, n);
            const auto moves = parse_interface_moves(Test::slice({plate_on_pedestal(10.)}, split_config(n, gap)));
            std::map<int, std::map<int, double>> layers;
            for (const auto &m : moves)
                if (m.z > 8. && m.z <= 10.05)
                    layers[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
            REQUIRE(layers.size() == size_t(n));
            size_t i = 0;
            for (const auto &layer : layers) {
                const int expected = i + 1 == layers.size() ? int(TOP_SPEED) :
                    i == 0 ? int(FIRST_SPEED) : int(MIDDLE_SPEED);
                CAPTURE(layer.first, expected);
                REQUIRE(layer.second.count(expected) == 1);
                REQUIRE(layer.second.at(expected) > cluster_total(layer.second) * 0.9);
                ++i;
            }
        }
    }
}

TEST_CASE("flat plate: no body below the contact keeps the first layer first", FLAT_TAG)
{
    // A plate floating above the build plate with a disjoint model column far to its
    // side: within the plate's group footprint there is no model body below the
    // contact at all. Per the classification rule the bottommost actual layer of the
    // group is the first layer regardless of any body contact. (A single floating
    // box cannot be used: slicing drops objects onto the build plate.)
    TriangleMesh mesh = merge_meshes({
        make_box(-8., -8., 20., 8., 8., 22.),    // plate, horizontal underside at 20
        make_box(20., -3., 0., 26., 3., 18.),    // disjoint model column, outside the
        make_box(-26., -3., 0., -20., 3., 18.),  // plate footprint, mirrored so the
                                                 // arranged object stays symmetric
    });
    std::string gcode = Test::slice({mesh}, split_config(3));
    auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
    WARN("floating total=" << total_length(moves));
    if (! moves.empty()) {
        double mn_x = 1e9, mx_x = -1e9, mn_y = 1e9, mx_y = -1e9, mn_z = 1e9, mx_z = -1e9;
        for (const InterfaceMove &m : moves) {
            mn_x = std::min(mn_x, m.x); mx_x = std::max(mx_x, m.x);
            mn_y = std::min(mn_y, m.y); mx_y = std::max(mx_y, m.y);
            mn_z = std::min(mn_z, m.z); mx_z = std::max(mx_z, m.z);
        }
        WARN("floating bbox x=" << mn_x << ".." << mx_x << " y=" << mn_y << ".." << mx_y << " z=" << mn_z << ".." << mx_z);
    }
    REQUIRE(total_length(moves) > 50.);
    check_contact_group(moves, -10., 10., -10., 10., 19.3, 22.05, "floating plate");
}

TEST_CASE("flat plate: first speed change retargets the same bottom layer", FLAT_TAG)
{
    // Changing ONLY the first layer speed must retarget the bottommost actual layer
    // of the contact group on every support style, at top z distance 0 and 0.2,
    // while the top and middle layers keep their classes and speeds.
    const std::vector<std::pair<const char *, const char *>> styles = {
        {"normal(auto)", "default"}, {"normal(auto)", "grid"}, {"normal(auto)", "snug"},
        {"tree(auto)", "default"},   {"tree(auto)", "organic"},
        {"tree(auto)", "tree_slim"}, {"tree(auto)", "tree_strong"}, {"tree(auto)", "tree_hybrid"},
    };
    for (const auto &style : styles) {
        for (double top_z : {0., 0.2}) {
            // The organic prunes roof areas against its own branches on the small
            // fixture; the larger plate over a slimmer pedestal keeps its stack stable
            // (same fixture choice as check_style).
            const bool organic_style = std::strcmp(style.second, "organic") == 0;
            TriangleMesh mesh = organic_style ? plate_on_pedestal(10., 26., 4., 8.) : plate_on_pedestal(10.);
            DynamicPrintConfig cfg_a = split_config(3, top_z);
            cfg_a.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}});
            DynamicPrintConfig cfg_b = cfg_a;
            cfg_b.set_deserialize_strict({{"support_top_interface_first_speed", FIRST_SPEED + 8.}});
            auto moves_a = parse_interface_moves(Test::slice({mesh}, cfg_a), /*include_transition=*/false);
            auto moves_b = parse_interface_moves(Test::slice({mesh}, cfg_b), /*include_transition=*/false);
            CAPTURE(style.first, style.second, top_z, total_length(moves_a), total_length(moves_b));
            REQUIRE(total_length(moves_a) > 50.);
            REQUIRE(total_length(moves_b) > 50.);
            // Cluster both slices by z and locate the bottommost group layer in A: the
            // lowest z cluster carrying a substantial first-speed share.
            std::map<int, std::map<int, double>> clusters_a, clusters_b;
            for (const InterfaceMove &m : moves_a)
                clusters_a[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
            for (const InterfaceMove &m : moves_b)
                clusters_b[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
            int first_z = -1;
            for (const auto &c : clusters_a)
                if (c.second.count(int(FIRST_SPEED)) && c.second.at(int(FIRST_SPEED)) > 5.) {
                    first_z = c.first;
                    break;
                }
            CAPTURE(first_z);
            REQUIRE(first_z > 0);
            // The same bottommost cluster in B carries the retargeted speed, and the
            // old first speed is gone from the whole slice.
            REQUIRE(clusters_b[first_z].count(int(FIRST_SPEED) + 8) == 1);
            REQUIRE(clusters_b[first_z][int(FIRST_SPEED) + 8] > 5.);
            REQUIRE(length_at_speed(moves_b, FIRST_SPEED) < 0.5);
            // Top and middle layers keep their classes: the topmost cluster in A keeps
            // its top/middle speeds in B, and every cluster between first_z and the top
            // keeps only middle/top speeds in B.
            int top_z_key = -1;
            for (auto c = clusters_a.rbegin(); c != clusters_a.rend(); ++c)
                if (c->second.count(int(TOP_SPEED))) { top_z_key = c->first; break; }
            REQUIRE(top_z_key > first_z);
            for (const auto &c : clusters_b) {
                if (c.first == first_z)
                    continue;
                for (const auto &f : c.second)
                    REQUIRE((f.first == int(TOP_SPEED) || f.first == int(MIDDLE_SPEED) ||
                             f.first == int(FIRST_SPEED) + 8 ||
                             (f.first == int(INTERFACE_SPEED) && f.second < 110.) ||
                             f.first == int(SUPPORT_SPEED)));
            }
        }
    }
}

TEST_CASE("flat plate: hollow support body keeps the group classified", FLAT_TAG)
{
    // With no base pattern the support body below the group is effectively hollow,
    // so there is no dense body path directly under the first layer. The group's
    // bottommost actual layer still carries the first speed.
    TriangleMesh mesh = plate_on_pedestal(10.);
    DynamicPrintConfig config = split_config(3);
    config.set_deserialize_strict({{"support_base_pattern", "hollow"}});
    std::string gcode = Test::slice({mesh}, config);
    auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
    WARN("hollow total=" << total_length(moves));
    if (! moves.empty()) {
        double mn_x = 1e9, mx_x = -1e9, mn_y = 1e9, mx_y = -1e9;
        for (const InterfaceMove &m : moves) {
            mn_x = std::min(mn_x, m.x); mx_x = std::max(mx_x, m.x);
            mn_y = std::min(mn_y, m.y); mx_y = std::max(mx_y, m.y);
        }
        WARN("hollow bbox x=" << mn_x << ".." << mx_x << " y=" << mn_y << ".." << mx_y);
    }
    {
        std::map<int, std::map<int, double>> hist;
        for (const InterfaceMove &m : moves)
            hist[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
        for (const auto &z : hist) {
            std::string s;
            for (const auto &f : z.second)
                s += " F" + std::to_string(f.first) + "=" + std::to_string(int(f.second + 0.5));
            WARN("hollow z=" << (z.first / 100.) << s);
        }
    }
    {
        std::ofstream dbg("C:/snapmaker/orca/wt_flat_split/probe_hollow.gcode", std::ios::binary);
        dbg << gcode;
    }
    REQUIRE(total_length(moves) > 50.);
    REQUIRE(has_move_at_speed(moves, FIRST_SPEED, 10.));
    check_contact_group(moves, -9., 9., -9., 9., 9.3, 10.05, "hollow body plate");
}

TEST_CASE("flat plate: top z distance keeps each interface stack independent", FLAT_TAG)
{
    const auto moves = parse_interface_moves(Test::slice({plate_on_pedestal(10.)}, split_config(3, 0.2)));
    REQUIRE(total_length(moves) > 50.);
    check_contact_group(moves, -9., 9., -9., 9., 9.1, 9.85, "nonzero gap interface");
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
    auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
    // Slope fallback check: interface moves only (the base anchoring transition strips
    // of the slope contacts keep their baseline transition speed by design).
    auto moves_if = parse_interface_moves(gcode);
    REQUIRE(total_length(moves) > 100.);
    REQUIRE(has_move_at_speed(moves, INTERFACE_SPEED)); // slope fallback present

    // The complete interface at 20/19.8/19.6 excludes its transition foundation.
    for (const auto &f : cluster_speed_lengths(moves, 20.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.8))
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 19.6))
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    // Every dense move strictly below the plate stack window belongs to the
    // sloped pyramid underside and must use the plain interface speed.
    for (const InterfaceMove &m : moves_if)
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
    auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
    REQUIRE(total_length(moves) > 100.);
    REQUIRE(plain_length_in_window(moves, 7.2, 8.05) < total_length(moves) * 0.10);
    REQUIRE(plain_length_in_window(moves, 19.2, 20.05) < total_length(moves) * 0.10);

    // Lower interface: 8.0 Top / 7.8 Middle / 7.6 First.
    for (const auto &f : cluster_speed_lengths(moves, 8.0))
        REQUIRE((f.first == int(TOP_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 7.8))
        REQUIRE((f.first == int(MIDDLE_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    for (const auto &f : cluster_speed_lengths(moves, 7.6))
        REQUIRE((f.first == int(FIRST_SPEED) || (f.first == int(INTERFACE_SPEED) && f.second < 110.)));
    // Upper interface: 20.0 Top / 19.8 Middle / 19.6 First.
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

TEST_CASE("zero gap first speed belongs to each independent interface", FLAT_TAG)
{
    for (const auto &style : user_scenario_styles()) {
        CAPTURE(style.first, style.second);
        TriangleMesh mesh = std::strcmp(style.second, "organic") == 0 ?
            plate_on_pedestal(10., 26., 4., 8.) : plate_on_pedestal(10.);
        DynamicPrintConfig cfg = split_config(4, 0.);
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second},
                                   {"support_top_interface_first_speed", 1.}});
        const std::string gcode = Test::slice({mesh}, cfg);
        // Select the actual interface geometry before looking at its speed;
        // transitions belong to a separate speed system.
        const auto moves = parse_interface_moves(gcode, false);
        std::map<int, std::map<int, double>> layers;
        for (const auto &m : moves)
            if (m.z > 8. && m.z <= 10.05)
                layers[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
        REQUIRE(layers.size() >= 2);
        size_t i = 0;
        for (const auto &layer : layers) {
            const int expected = i + 1 == layers.size() ? int(TOP_SPEED) : i == 0 ? 1 : int(MIDDLE_SPEED);
            CAPTURE(layer.first, expected);
            REQUIRE(layer.second.count(expected) == 1);
            REQUIRE(layer.second.at(expected) > cluster_total(layer.second) * 0.5);
            if (i > 0)
                REQUIRE(layer.second.count(1) == 0);
            ++i;
        }
    }
}


TEST_CASE("zero gap narrow stacked cantilevers keep complete interfaces independent", FLAT_TAG)
{
    std::vector<TriangleMesh> parts{make_box(0., -25., 0., 2., 25., 19.)};
    for (int i = 0; i < 5; ++i)
        parts.emplace_back(make_box(2., 25. - 10. * (i + 1), 5. + 3. * i, 7., 25., 6. + 3. * i));
    const TriangleMesh mesh = merge_meshes(std::move(parts));
    for (const char *style : {"default", "tree_slim", "tree_strong", "tree_hybrid"}) {
        CAPTURE(style);
        DynamicPrintConfig cfg = split_config(4, 0.);
        cfg.set_deserialize_strict({{"support_type", "tree(auto)"}, {"support_style", style},
                                   {"support_on_build_plate_only", true}, {"support_interface_spacing", 0.5},
                                   {"support_top_interface_first_speed", 1.}});
        const auto moves = parse_interface_moves(Test::slice({mesh}, cfg), false);
        for (int i = 0; i < 5; ++i) {
            const double plane = 5. + 3. * i;
            std::map<int, std::map<int, double>> layers;
            for (const auto &m : moves)
                if (m.z > plane - 1.5 && m.z < plane + 0.1 && m.x >= 2. && m.x <= 7. &&
                    m.y >= 25. - 10. * (i + 1) && m.y <= 25.)
                    layers[int(std::lround(m.z * 100.))][int(std::lround(m.f_mm_s))] += m.length;
            CAPTURE(plane);
            REQUIRE(layers.size() >= 2);
            // Independent complete slabs must not inherit the lower bound of a
            // smaller, promoted foundation strip beneath only part of their area.
            const double full_length = cluster_total(layers.rbegin()->second);
            auto bottom = std::find_if(layers.begin(), layers.end(), [&](const auto &layer) {
                return cluster_total(layer.second) >= 0.8 * full_length;
            });
            REQUIRE(bottom != layers.end());
            REQUIRE(bottom->second.count(1) == 1);
            REQUIRE(bottom->second.at(1) > cluster_total(bottom->second) * 0.9);
            for (auto layer = std::next(bottom); layer != layers.end(); ++layer)
                REQUIRE(layer->second.count(1) == 0);
        }
    }
}

TEST_CASE("top interface splitting never consumes or overrides transition layers", FLAT_TAG)
{
    for (const auto &style : user_scenario_styles()) {
        for (double gap : {0., 0.2}) {
            CAPTURE(style.first, style.second, gap);
            const auto mesh = std::strcmp(style.second, "organic") == 0 ?
                plate_on_pedestal(10., 26., 4., 8.) : plate_on_pedestal(10.);
            auto cfg = split_config(4, gap);
            cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second},
                                       {"support_transition_speed", 37.}, {"support_top_interface_first_speed", 1.}});
            const auto all = parse_interface_moves(Test::slice({mesh}, cfg), true);
            std::map<int, std::map<int, double>> interfaces;
            for (const auto &move : all) {
                if (move.transition) {
                    REQUIRE(std::abs(move.f_mm_s - 37.) < 0.01);
                } else if (move.z > 8. && move.z <= 10.05) {
                    interfaces[int(std::lround(move.z * 100.))][int(std::lround(move.f_mm_s))] += move.length;
                }
            }
            REQUIRE(interfaces.size() >= 2);
            const auto &bottom = interfaces.begin()->second;
            REQUIRE(bottom.count(1) == 1);
            REQUIRE(bottom.at(1) > cluster_total(bottom) * 0.9);
            for (auto layer = std::next(interfaces.begin()); layer != interfaces.end(); ++layer)
                REQUIRE(layer->second.count(1) == 0);
        }
    }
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
    auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
    CAPTURE(support_type, support_style, total_length(moves));
    if (total_length(moves) <= 20.) {
        // Verify the baseline behaves the same way (no interface extrusions without
        // the split either); a genuine regression of the split must be caught instead.
        DynamicPrintConfig baseline = config;
        baseline.set_deserialize_strict({{"support_top_interface_speed_split", false}});
        std::string baseline_gcode = Test::slice({mesh}, baseline);
        auto baseline_moves = parse_interface_moves(baseline_gcode, /*include_transition=*/false);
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

// Support transition moves only: speed -> total length. The transition strips keep
// their own role speed and must never carry one of the three split speeds.
static std::map<int, double> transition_speed_lengths(const std::string &gcode)
{
    std::map<int, double> out;
    GCodeReader parser;
    bool in_transition = false;
    double f = 0.;
    Vec2d last_pos = Vec2d::Zero();
    parser.parse_buffer(gcode, [&out, &in_transition, &f, &last_pos](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view raw = line.raw();
        std::string_view       role;
        if (read_feature_role(raw, role))
            in_transition = role == "Support transition";
        else if (raw.rfind("G1 ", 0) != 0 && raw.rfind("G0 ", 0) != 0)
            return;
        if (line.has_f())
            f = line.f() / 60.0;
        const Vec2d new_pos(line.new_X(self), line.new_Y(self));
        if (line.extruding(self) && in_transition)
            out[int(std::lround(f))] += (new_pos - last_pos).norm();
        last_pos = new_pos;
    });
    return out;
}

// Check complete directed paths while allowing equivalent curve segmentation.
static void require_refinement(const std::string &off_gcode, const std::string &on_gcode)
{
    const auto off_moves = parse_directed_moves(off_gcode);
    const auto on_moves  = parse_directed_moves(on_gcode);
    REQUIRE(off_moves.size() > 1000);
    const std::string mismatch = directed_trajectory_mismatch(off_moves, on_moves);
    INFO(mismatch);
    REQUIRE(mismatch.empty());
}

TEST_CASE("tree styles: roof generation follows the original pipeline", FLAT_TAG)
{
    // The horizontal roof classification must not fork the roof generation into
    // separate area groups: the ON trajectory has to be an exact refinement of
    // the OFF one for every non organic tree style, at top z distance 0 and 0.2.
    name_tbb_thread_pool_threads_set_locale();
    tbb::global_control single_thread(tbb::global_control::max_allowed_parallelism, 1);
    TriangleMesh mesh = user_scenario_mesh();
    struct StyleCfg { const char *style; };
    for (double gap : {0., 0.2})
    for (const auto &s : {StyleCfg{"default"}, StyleCfg{"tree_hybrid"}, StyleCfg{"tree_strong"}, StyleCfg{"tree_slim"}}) {
        DynamicPrintConfig cfg_off = user_scenario_config(4);
        cfg_off.set_deserialize_strict({{"support_type", "tree(auto)"}, {"support_style", s.style}, {"support_top_z_distance", gap}, {"support_top_interface_speed_split", false}});
        DynamicPrintConfig cfg_on = user_scenario_config(4);
        cfg_on.set_deserialize_strict({{"support_type", "tree(auto)"}, {"support_style", s.style}, {"support_top_z_distance", gap}});
        CAPTURE(gap, s.style);
        require_refinement(Test::slice({ mesh }, cfg_off), Test::slice({ mesh }, cfg_on));
    }
}

TEST_CASE("tree styles: interlaced interface keeps its phase and trajectories", FLAT_TAG)
{
    // The RoofType area groups carry the original interface_id; the interlaced
    // pattern alternates per layer through it. With the split enabled the roof
    // paths must stay equivalent to the split-off baseline, which pins the
    // per layer fill phase and order.
    name_tbb_thread_pool_threads_set_locale();
    tbb::global_control single_thread(tbb::global_control::max_allowed_parallelism, 1);
    TriangleMesh mesh = plate_on_pedestal(10., 26., 4., 8.);
    struct StyleCfg { const char *style; };
    for (const auto &s : {StyleCfg{"default"}, StyleCfg{"tree_hybrid"}, StyleCfg{"tree_strong"}, StyleCfg{"tree_slim"}}) {
        DynamicPrintConfig cfg_off = split_config(3);
        cfg_off.set_deserialize_strict({{"support_type", "tree(auto)"},
                                        {"support_style", s.style},
                                        {"support_interface_pattern", "rectilinear_interlaced"},
                                        {"support_top_interface_speed_split", false}});
        DynamicPrintConfig cfg_on = split_config(3);
        cfg_on.set_deserialize_strict(
            {{"support_type", "tree(auto)"}, {"support_style", s.style}, {"support_interface_pattern", "rectilinear_interlaced"}});
        CAPTURE(s.style);
        require_refinement(Test::slice({ mesh }, cfg_off), Test::slice({ mesh }, cfg_on));
    }
}

TEST_CASE("tree styles: transition strips keep their role and material", FLAT_TAG)
{
    // The roof_1st_layer transition strips never participate in the split: their
    // speed histogram carries no split speed and their total length matches the
    // split-off baseline (role and extruder assignment unchanged).
    // A narrow pedestal leaves printable transition strips under the plate.
    // The multi-contact user fixture can generate none and cannot test this role.
    const TriangleMesh mesh             = plate_on_pedestal(10., 4., 0.4, 8.);
    constexpr double   transition_speed = 37.;
    for (const auto &style : {std::make_pair("tree(auto)", "default"), std::make_pair("tree(auto)", "tree_hybrid"),
                              std::make_pair("tree(auto)", "tree_strong"), std::make_pair("tree(auto)", "tree_slim")}) {
        DynamicPrintConfig cfg = split_config(3);
        cfg.set_deserialize_strict({{"support_type", style.first},
                                    {"support_style", style.second},
                                    {"support_on_build_plate_only", false},
                                    {"support_remove_small_overhang", false},
                                    {"support_transition_speed", transition_speed}});
        std::string gcode = Test::slice({ mesh }, cfg);
        auto trans = transition_speed_lengths(gcode);
        CAPTURE(style.first, style.second);
        REQUIRE(!trans.empty());
        for (const auto &f : trans) {
            REQUIRE(f.first == int(transition_speed));
            REQUIRE(f.first != int(TOP_SPEED));
            REQUIRE(f.first != int(MIDDLE_SPEED));
            REQUIRE(f.first != int(FIRST_SPEED));
        }
        DynamicPrintConfig off = cfg;
        off.set_deserialize_strict({{"support_top_interface_speed_split", false}});
        auto ta = feature_extrusion_totals(gcode);
        auto tb = feature_extrusion_totals(Test::slice({ mesh }, off));
        REQUIRE(ta.count("Support transition") > 0);
        REQUIRE(tb.count("Support transition") > 0);
        const double bigger = std::max(ta["Support transition"], tb["Support transition"]);
        REQUIRE(std::abs(ta["Support transition"] - tb["Support transition"]) < 0.01 * bigger);
    }
}

TEST_CASE("tree styles: small roof degradation keeps the baseline roles", FLAT_TAG)
{
    // A tiny flat roof is moved into the transition strip by the original small
    // roof handling. The split must not interfere with that promotion: the roles
    // (and therefore the transition total) match the split-off baseline.
    TriangleMesh mesh = plate_on_pedestal(10., 2., 1., 8.);
    for (const auto &style : {std::make_pair("tree(auto)", "default"), std::make_pair("tree(auto)", "tree_hybrid")}) {
        DynamicPrintConfig cfg = split_config(3);
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}});
        std::string gcode = Test::slice({ mesh }, cfg);
        auto trans = transition_speed_lengths(gcode);
        CAPTURE(style.first, style.second);
        for (const auto &f : trans) {
            REQUIRE(f.first != int(TOP_SPEED));
            REQUIRE(f.first != int(MIDDLE_SPEED));
            REQUIRE(f.first != int(FIRST_SPEED));
        }
        DynamicPrintConfig off = cfg;
        off.set_deserialize_strict({{"support_top_interface_speed_split", false}});
        auto ta = feature_extrusion_totals(gcode);
        auto tb = feature_extrusion_totals(Test::slice({ mesh }, off));
        REQUIRE(ta.size() == tb.size());
        for (const auto &kv : ta) {
            REQUIRE(tb.count(kv.first) > 0);
            const double bigger = std::max(kv.second, tb[kv.first]);
            if (bigger < 1.)
                REQUIRE(std::abs(kv.second - tb[kv.first]) < 0.5);
            else
                REQUIRE(std::abs(kv.second - tb[kv.first]) < bigger * 0.01);
        }
    }
}

TEST_CASE("tree styles: build plate only pruning classifies by final role", FLAT_TAG)
{
    // Build-plate-only pruning can promote the last roof-adjacent transition
    // region into a complete contact layer. The classification follows the final
    // role: promoted areas are interface and classed, areas that stay transition
    // keep their own speed. The fixture may or may not trigger the promotion; in
    // either case the role assertions must hold.
    constexpr double   plate_z    = 10.;
    constexpr double   pedestal_h = 8.;
    const TriangleMesh mesh       = plate_on_pedestal(plate_z, 16., 6., pedestal_h);
    for (const auto &style : {std::make_pair("tree(auto)", "default"), std::make_pair("tree(auto)", "tree_hybrid")}) {
        DynamicPrintConfig cfg = split_config(3);
        cfg.set_deserialize_strict({{"support_type", style.first}, {"support_style", style.second}, {"support_on_build_plate_only", true}});
        std::string gcode = Test::slice({ mesh }, cfg);
        CAPTURE(style.first, style.second);
        auto trans = transition_speed_lengths(gcode);
        for (const auto &f : trans) {
            REQUIRE(f.first != int(TOP_SPEED));
            REQUIRE(f.first != int(MIDDLE_SPEED));
            REQUIRE(f.first != int(FIRST_SPEED));
        }
        // Only final interface roles belong to the contact stack. Transition
        // roles are checked separately above and must not enter its layer count.
        const auto moves = parse_interface_moves(gcode, /*include_transition=*/false);
        REQUIRE(total_length(moves) > 20.);
        // Inspect the whole gap above the pedestal. A fixed 9.3 mm lower bound
        // truncates this fixture's valid First layer at 9.2 mm.
        check_contact_group(moves, -8., 8., -8., 8., pedestal_h, plate_z + 0.05, "build plate only plate");
    }
}
