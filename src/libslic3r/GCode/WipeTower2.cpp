// Orca: WipeTower2 for all non bbl printers, support all MMU device and toolchanger.
#include "WipeTower2.hpp"

#include <algorithm>
#include <Eigen/Geometry>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <math.h>
#include <limits>
#include <utility>
#include <vector>
#include <numeric>
#include <memory>
#include <sstream>
#include <iomanip>

#include "libslic3r/Circle.hpp"
#include "libslic3r/ArcFitter.hpp"
#include "ClipperUtils.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "GCodeProcessor.hpp"
#include "BoundingBox.hpp"
#include "libslic3r/Line.hpp"
#include "LocalesUtils.hpp"
#include "Geometry.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "PrintConfig.hpp"
#include "Surface.hpp"
#include "libslic3r/libslic3r.h"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include "libslic3r/Config.hpp"

namespace Slic3r {

constexpr float         flat_iron_speed                = 10.f * 60.f;
static const double     wipe_tower_wall_infill_overlap = 0.0;
static constexpr double WIPE_TOWER_RESOLUTION          = 0.1;
static constexpr double WT_SIMPLIFY_TOLERANCE_SCALED   = 0.001f / SCALING_FACTOR_INTERNAL;
static constexpr int    arc_fit_size                   = 20;
static constexpr size_t LEGACY_NO_TOOL                 = static_cast<size_t>(std::numeric_limits<unsigned int>::max());
#define SCALED_WIPE_TOWER_RESOLUTION (WIPE_TOWER_RESOLUTION / SCALING_FACTOR_INTERNAL)
enum class LimitFlow { None, LimitPrintFlow, LimitRammingFlow };
static const std::map<float, float> nozzle_diameter_to_nozzle_change_width{{0.2f, 0.5f}, {0.4f, 1.0f}, {0.6f, 1.2f}, {0.8f, 1.4f}};

inline bool is_no_tool_sentinel(size_t tool)
{
    return tool == LEGACY_NO_TOOL || tool == size_t(-1);
}

inline float align_round(float value, float base) { return std::round(value / base) * base; }

inline float align_ceil(float value, float base) { return std::ceil(value / base) * base; }

inline float align_floor(float value, float base) { return std::floor((value) / base) * base; }

static bool is_valid_gcode(const std::string& gcode)
{
    int  str_size    = gcode.size();
    int  start_index = 0;
    int  end_index   = 0;
    bool is_valid    = false;
    while (end_index < str_size) {
        if (gcode[end_index] != '\n') {
            end_index++;
            continue;
        }

        if (end_index > start_index) {
            std::string line_str = gcode.substr(start_index, end_index - start_index);
            line_str.erase(0, line_str.find_first_not_of(" "));
            line_str.erase(line_str.find_last_not_of(" ") + 1);
            if (!line_str.empty() && line_str[0] != ';') {
                is_valid = true;
                break;
            }
        }

        start_index = end_index + 1;
        end_index   = start_index;
    }

    return is_valid;
}

static Polygon chamfer_polygon(Polygon& polygon, double chamfer_dis = 2., double angle_tol = 30. / 180. * PI)
{
    if (polygon.points.size() < 3)
        return polygon;
    Polygon res;
    res.points.reserve(polygon.points.size() * 2);
    int    mod           = polygon.points.size();
    double cos_angle_tol = abs(std::cos(angle_tol));

    for (int i = 0; i < polygon.points.size(); i++) {
        Vec2d  a      = unscaled(polygon.points[(i - 1 + mod) % mod]);
        Vec2d  b      = unscaled(polygon.points[i]);
        Vec2d  c      = unscaled(polygon.points[(i + 1) % mod]);
        double ab_len = (a - b).norm();
        double bc_len = (b - c).norm();
        Vec2d  ab     = (b - a) / ab_len;
        Vec2d  bc     = (c - b) / bc_len;
        assert(ab_len != 0);
        assert(bc_len != 0);
        float cosangle = ab.dot(bc);
        // std::cout << " angle " << acos(cosangle) << " cosangle " << cosangle << std::endl;
        // std::cout << " ab_len " << ab_len << " bc_len " << bc_len << std::endl;
        if (abs(cosangle) < cos_angle_tol) {
            float real_chamfer_dis = std::min({chamfer_dis, ab_len / 2.1, bc_len / 2.1}); // 2.1 to ensure the points do not coincide
            Vec2d left             = b - ab * real_chamfer_dis;
            Vec2d right            = b + bc * real_chamfer_dis;
            res.points.push_back(scaled(left));
            res.points.push_back(scaled(right));
        } else
            res.points.push_back(polygon.points[i]);
    }
    res.points.shrink_to_fit();
    return res;
}

static Polygon rounding_polygon(Polygon& polygon, double rounding = 2., double angle_tol = 30. / 180. * PI)
{
    if (polygon.points.size() < 3)
        return polygon;
    Polygon res;
    res.points.reserve(polygon.points.size() * 2);
    int    mod           = polygon.points.size();
    double cos_angle_tol = abs(std::cos(angle_tol));

    for (int i = 0; i < polygon.points.size(); i++) {
        Vec2d  a      = unscaled(polygon.points[(i - 1 + mod) % mod]);
        Vec2d  b      = unscaled(polygon.points[i]);
        Vec2d  c      = unscaled(polygon.points[(i + 1) % mod]);
        double ab_len = (a - b).norm();
        double bc_len = (b - c).norm();
        Vec2d  ab     = (b - a) / ab_len;
        Vec2d  bc     = (c - b) / bc_len;
        assert(ab_len != 0);
        assert(bc_len != 0);
        float cosangle = ab.dot(bc);
        cosangle       = std::clamp(cosangle, -1.f, 1.f);
        bool is_ccw    = cross2(ab, bc) > 0;
        if (abs(cosangle) < cos_angle_tol) {
            float real_rounding_dis = std::min({rounding, ab_len / 2.1, bc_len / 2.1}); // 2.1 to ensure the points do not coincide
            Vec2d left              = b - ab * real_rounding_dis;
            Vec2d right             = b + bc * real_rounding_dis;
            // Point r_left            = scaled(left);
            // Point r_right            = scaled(right);
            // std::cout << " r_left  " << r_left[0] << " " << r_left[1] << std::endl;
            // std::cout << " r_right  " << r_right[0] << " " << r_right[1] << std::endl;
            {
                float half_angle = std::acos(cosangle) / 2.f;
                // std::cout << " half_angle  " << cos(half_angle) << std::endl;

                Vec2d dir  = (right - left).normalized();
                dir        = Vec2d{-dir[1], dir[0]};
                dir        = is_ccw ? dir : -dir;
                double dis = real_rounding_dis / sin(half_angle);
                // std::cout << " dis  " << dis << std::endl;

                Vec2d      center = b + dir * dis;
                double     radius = (left - center).norm();
                ArcSegment arc(scaled(center), scaled(radius), scaled(left), scaled(right),
                               is_ccw ? ArcDirection::Arc_Dir_CCW : ArcDirection::Arc_Dir_CW);
                int        n = arc_fit_size;
                // std::cout << "start  " << arc.start_point[0] << " " << arc.start_point[1] << std::endl;
                // std::cout << "end  " << arc.end_point[0] << " " << arc.end_point[1] << std::endl;
                // std::cout << "start angle   " << arc.polar_start_theta << " end angle " << arc.polar_end_theta << std::endl;
                for (int j = 0; j < n; j++) {
                    float cur_angle = arc.polar_start_theta + (float) j / n * arc.angle_radians;
                    // std::cout << " cur_angle " << cur_angle << std::endl;
                    if (cur_angle > 2 * PI)
                        cur_angle -= 2 * PI;
                    else if (cur_angle < 0)
                        cur_angle += 2 * PI;
                    Point tmp = arc.center + Point{arc.radius * std::cos(cur_angle), arc.radius * std::sin(cur_angle)};
                    // std::cout << "j = " << j << std::endl;
                    // std::cout << "tmp  = " << tmp[0]<<" "<<tmp[1] << std::endl;
                    res.points.push_back(tmp);
                }
            }
            res.points.push_back(scaled(right));
        } else
            res.points.push_back(polygon.points[i]);
    }
    res.remove_duplicate_points();
    res.points.shrink_to_fit();
    return res;
}

static Polygon rounding_rectangle(Polygon& polygon, double rounding = 2., double angle_tol = 30. / 180. * PI)
{
    if (polygon.points.size() < 3)
        return polygon;
    Polygon res;
    res.points.reserve(polygon.points.size() * 2);
    int    mod           = polygon.points.size();
    double cos_angle_tol = abs(std::cos(angle_tol));

    for (int i = 0; i < polygon.points.size(); i++) {
        Vec2d  a      = unscaled(polygon.points[(i - 1 + mod) % mod]);
        Vec2d  b      = unscaled(polygon.points[i]);
        Vec2d  c      = unscaled(polygon.points[(i + 1) % mod]);
        double ab_len = (a - b).norm();
        double bc_len = (b - c).norm();
        Vec2d  ab     = (b - a) / ab_len;
        Vec2d  bc     = (c - b) / bc_len;
        assert(ab_len != 0);
        assert(bc_len != 0);
        float cosangle = ab.dot(bc);
        cosangle       = std::clamp(cosangle, -1.f, 1.f);
        bool is_ccw    = cross2(ab, bc) > 0;
        if (abs(cosangle) < cos_angle_tol) {
            float real_rounding_dis = std::min({rounding, ab_len / 2.1, bc_len / 2.1}); // 2.1 to ensure the points do not coincide
            Vec2d left              = b - ab * real_rounding_dis;
            Vec2d right             = b + bc * real_rounding_dis;
            // Point r_left            = scaled(left);
            // Point r_right           = scaled(right);
            //  std::cout << " r_left  " << r_left[0] << " " << r_left[1] << std::endl;
            //  std::cout << " r_right  " << r_right[0] << " " << r_right[1] << std::endl;
            {
                Vec2d      center = b;
                double     radius = real_rounding_dis;
                ArcSegment arc(scaled(center), scaled(radius), scaled(left), scaled(right),
                               is_ccw ? ArcDirection::Arc_Dir_CCW : ArcDirection::Arc_Dir_CW);
                int        n = arc_fit_size;
                // std::cout << "start  " << arc.start_point[0] << " " << arc.start_point[1] << std::endl;
                // std::cout << "end  " << arc.end_point[0] << " " << arc.end_point[1] << std::endl;
                // std::cout << "start angle   " << arc.polar_start_theta << " end angle " << arc.polar_end_theta << std::endl;
                for (int j = 0; j < n; j++) {
                    float cur_angle = arc.polar_start_theta + (float) j / n * arc.angle_radians;
                    // std::cout << " cur_angle " << cur_angle << std::endl;
                    if (cur_angle > 2 * PI)
                        cur_angle -= 2 * PI;
                    else if (cur_angle < 0)
                        cur_angle += 2 * PI;
                    Point tmp = arc.center + Point{arc.radius * std::cos(cur_angle), arc.radius * std::sin(cur_angle)};
                    // std::cout << "j = " << j << std::endl;
                    // std::cout << "tmp  = " << tmp[0]<<" "<<tmp[1] << std::endl;
                    res.points.push_back(tmp);
                }
            }
            res.points.push_back(scaled(right));
        } else
            res.points.push_back(polygon.points[i]);
    }
    res.points.shrink_to_fit();
    return res;
}

static Polygon scale_polygon(const std::vector<Vec2f>& points)
{
    Polygon res;
    for (const auto& p : points)
        res.points.push_back(scaled(p));
    return res;
}
static std::vector<Vec2f> unscale_polygon(const Polygon& polygon)
{
    std::vector<Vec2f> res;
    for (const auto& p : polygon.points)
        res.push_back(unscaled<float>(p));
    return res;
}

static Polygon generate_rectange(const Line& line, coord_t offset)
{
    Point p1 = line.a;
    Point p2 = line.b;

    double dx = p2.x() - p1.x();
    double dy = p2.y() - p1.y();

    double length = std::sqrt(dx * dx + dy * dy);

    double ux = dx / length;
    double uy = dy / length;

    double vx = -uy;
    double vy = ux;

    double ox = vx * offset;
    double oy = vy * offset;

    Points rect;
    rect.resize(4);
    rect[0] = {p1.x() + ox, p1.y() + oy};
    rect[1] = {p1.x() - ox, p1.y() - oy};
    rect[2] = {p2.x() - ox, p2.y() - oy};
    rect[3] = {p2.x() + ox, p2.y() + oy};
    Polygon poly(rect);
    return poly;
};

// Straight or arc-fitted wall segment used by WipeTowerWriter2::generate_path().
struct Segment
{
    Vec2f      start;
    Vec2f      end;
    bool       is_arc = false;
    ArcSegment arcsegment;
    Segment(const Vec2f& s, const Vec2f& e) : start(s), end(e) {}
    bool is_valid() const { return start.y() < end.y(); }
};

static Polygon generate_rectange_polygon(const Vec2f& wt_box_min, const Vec2f& wt_box_max)
{
    Polygon res;
    res.points.push_back(scaled(wt_box_min));
    res.points.push_back(scaled(Vec2f{wt_box_max[0], wt_box_min[1]}));
    res.points.push_back(scaled(wt_box_max));
    res.points.push_back(scaled(Vec2f{wt_box_min[0], wt_box_max[1]}));
    return res;
}

// Calculates length of extrusion line to extrude given volume
static float volume_to_length(float volume, float line_width, float layer_height)
{
    return std::max(0.f, volume / (layer_height * (line_width - layer_height * (1.f - float(M_PI) / 4.f))));
}

static float length_to_volume(float length, float line_width, float layer_height)
{
    return std::max(0.f, length * layer_height * (line_width - layer_height * (1.f - float(M_PI) / 4.f)));
}

class WipeTowerWriter2
{
public:
    WipeTowerWriter2(float                                              layer_height,
                     float                                              line_width,
                     GCodeFlavor                                        flavor,
                     const std::vector<WipeTower2::FilamentParameters>& filament_parameters,
                     bool                                               enable_arc_fitting,
                     const std::string&                                 printer_model)
        : m_current_pos(std::numeric_limits<float>::max(), std::numeric_limits<float>::max())
        , m_current_z(0.f)
        , m_current_feedrate(0.f)
        , m_layer_height(layer_height)
        , m_extrusion_flow(0.f)
        , m_preview_suppressed(false)
        , m_elapsed_time(0.f)
        , m_gcode_flavor(flavor)
        , m_filpar(filament_parameters)
        , m_printer_model(printer_model)
    {
        // adds tag for analyzer:
        std::ostringstream str;
        str << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) << m_layer_height
            << "\n"; // don't rely on GCodeAnalyzer knowing the layer height - it knows nothing at priming
        str << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << ExtrusionEntity::role_to_string(erWipeTower) << "\n";
        m_gcode += str.str();
        change_analyzer_line_width(line_width);
    }

    WipeTowerWriter2& change_analyzer_line_width(float line_width)
    {
        // adds tag for analyzer:
        std::stringstream str;
        str << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width) << line_width << "\n";
        m_gcode += str.str();
        return *this;
    }

    WipeTowerWriter2& set_initial_position(const Vec2f& pos, float width = 0.f, float depth = 0.f, float internal_angle = 0.f)
    {
        m_wipe_tower_width = width;
        m_wipe_tower_depth = depth;
        m_internal_angle   = internal_angle;
        m_start_pos        = this->rotate(pos);
        m_current_pos      = pos;
        return *this;
    }

    WipeTowerWriter2& set_position(const Vec2f& pos)
    {
        m_current_pos = pos;
        return *this;
    }

    WipeTowerWriter2& set_initial_tool(size_t tool)
    {
        m_current_tool = tool;
        return *this;
    }

    WipeTowerWriter2& set_z(float z)
    {
        m_current_z = z;
        return *this;
    }

    WipeTowerWriter2& set_extrusion_flow(float flow)
    {
        m_extrusion_flow = flow;
        return *this;
    }

    WipeTowerWriter2& set_y_shift(float shift)
    {
        m_current_pos.y() -= shift - m_y_shift;
        m_y_shift = shift;
        return (*this);
    }

    WipeTowerWriter2& disable_linear_advance()
    {
        if (m_gcode_flavor == gcfRepRapSprinter || m_gcode_flavor == gcfRepRapFirmware)
            m_gcode += (std::string("M572 D") + std::to_string(m_current_tool) + " S0\n");
        else if (m_gcode_flavor == gcfKlipper) {
            // m_gcode += "SET_PRESSURE_ADVANCE ADVANCE=0\n"; // Snapmaker U1

        }

        else
            m_gcode += "M900 K0\n";
        return *this;
    }

    // Sets the pressure advance of the active extruder (m_current_tool for the per-tool form).
    WipeTowerWriter2& set_linear_advance(float value)
    {
        if (m_gcode_flavor == gcfRepRapSprinter || m_gcode_flavor == gcfRepRapFirmware)
            m_gcode += (std::string("M572 D") + std::to_string(m_current_tool) + " S" + std::to_string(value) + "\n");
        else if (m_gcode_flavor == gcfKlipper) {
            m_gcode += "SET_PRESSURE_ADVANCE ADVANCE=" + Slic3r::float_to_string_decimal_point(value, 4) + "\n"; // Snapmaker U1
        }

        else
            m_gcode += "M900 K" + std::to_string(value) + "\n";
        return *this;
    }

    WipeTowerWriter2& switch_filament_monitoring(bool enable) {
        m_gcode += flush_planner_queue_command(m_gcode_flavor);
        m_gcode += enable ? "M591 R\n" : "M591 S0\n";
        return *this;
    }

    // Suppress / resume G-code preview in Slic3r. Slic3r will have difficulty to differentiate the various
    // filament loading and cooling moves from normal extrusion moves. Therefore the writer
    // is asked to suppres output of some lines, which look like extrusions.
    WipeTowerWriter2& suppress_preview()
    {
        m_preview_suppressed = true;
        return *this;
    }
    WipeTowerWriter2& resume_preview()
    {
        m_preview_suppressed = false;
        return *this;
    }

    WipeTowerWriter2& feedrate(float f)
    {
        if (f != m_current_feedrate) {
            m_gcode += "G1" + set_format_F(f) + "\n";
            m_current_feedrate = f;
        }
        return *this;
    }

    const std::string&                       gcode() const { return m_gcode; }
    const std::vector<WipeTower::Extrusion>& extrusions() const { return m_extrusions; }
    float                                    x() const { return m_current_pos.x(); }
    float                                    y() const { return m_current_pos.y(); }
    const Vec2f&                             pos() const { return m_current_pos; }
    const Vec2f                              start_pos_rotated() const { return m_start_pos; }
    const Vec2f                              pos_rotated() const { return this->rotate(m_current_pos); }
    const Vec2f                              rotated(const Vec2f &pt) const { return this->rotate(pt); }
    float                                    elapsed_time() const { return m_elapsed_time; }
    float                                    get_and_reset_used_filament_length()
    {
        float temp             = m_used_filament_length;
        m_used_filament_length = 0.f;
        return temp;
    }

    // Extrude with an explicitely provided amount of extrusion.
    WipeTowerWriter2& extrude_explicit(
        float x, float y, float e, float f = 0.f, bool record_length = false, bool limit_volumetric_flow = true)
    {
        if (x == m_current_pos.x() && y == m_current_pos.y() && e == 0.f && (f == 0.f || f == m_current_feedrate))
            // Neither extrusion nor a travel move.
            return *this;

        float dx  = x - m_current_pos.x();
        float dy  = y - m_current_pos.y();
        float len = std::sqrt(dx * dx + dy * dy);
        if (record_length)
            m_used_filament_length += e;

        // Now do the "internal rotation" with respect to the wipe tower center
        Vec2f rotated_current_pos(this->pos_rotated());
        Vec2f rot(this->rotate(Vec2f(x, y))); // this is where we want to go

        if (!m_preview_suppressed && e > 0.f && len > 0.f) {
            // Width of a squished extrusion, corrected for the roundings of the squished extrusions.
            // This is left zero if it is a travel move.
            float width = e * m_filpar[0].filament_area / (len * m_layer_height);
            // Correct for the roundings of a squished extrusion.
            width += m_layer_height * float(1. - M_PI / 4.);
            if (m_extrusions.empty() || m_extrusions.back().pos != rotated_current_pos)
                m_extrusions.emplace_back(WipeTower::Extrusion(rotated_current_pos, 0, m_current_tool));
            m_extrusions.emplace_back(WipeTower::Extrusion(rot, width, m_current_tool));
        }

        m_gcode += "G1";
        if (std::abs(rot.x() - rotated_current_pos.x()) > (float) EPSILON)
            m_gcode += set_format_X(rot.x());

        if (std::abs(rot.y() - rotated_current_pos.y()) > (float) EPSILON)
            m_gcode += set_format_Y(rot.y());

        if (e != 0.f)
            m_gcode += set_format_E(e);

        if (f != 0.f && f != m_current_feedrate) {
            if (limit_volumetric_flow) {
                float e_speed = e / (((len == 0.f) ? std::abs(e) : len) / f * 60.f);
                f /= std::max(1.f, e_speed / m_filpar[m_current_tool].max_e_speed);
            }
            m_gcode += set_format_F(f);
        }

        // Append newline if at least one of X,Y,E,F was changed.
        // Otherwise, remove the "G1".
        if (!boost::ends_with(m_gcode, "G1"))
            m_gcode += "\n";
        else
            m_gcode.erase(m_gcode.end() - 2, m_gcode.end());

        m_current_pos.x() = x;
        m_current_pos.y() = y;

        // Update the elapsed time with a rough estimate.
        m_elapsed_time += ((len == 0.f) ? std::abs(e) : len) / m_current_feedrate * 60.f;
        return *this;
    }

    WipeTowerWriter2& extrude_explicit(
        const Vec2f& dest, float e, float f = 0.f, bool record_length = false, bool limit_volumetric_flow = true)
    {
        return extrude_explicit(dest.x(), dest.y(), e, f, record_length);
    }

    // Travel to a new XY position. f=0 means use the current value.
    WipeTowerWriter2& travel(float x, float y, float f = 0.f) { return extrude_explicit(x, y, 0.f, f); }

    WipeTowerWriter2& travel(const Vec2f& dest, float f = 0.f) { return extrude_explicit(dest.x(), dest.y(), 0.f, f); }

    // Extrude a line from current position to x, y with the extrusion amount given by m_extrusion_flow.
    WipeTowerWriter2& extrude(float x, float y, float f = 0.f)
    {
        float dx = x - m_current_pos.x();
        float dy = y - m_current_pos.y();
        return extrude_explicit(x, y, std::sqrt(dx * dx + dy * dy) * m_extrusion_flow, f, true);
    }

    WipeTowerWriter2& extrude(const Vec2f& dest, const float f = 0.f) { return extrude(dest.x(), dest.y(), f); }

    WipeTowerWriter2& rectangle(const Vec2f& ld, float width, float height, const float f = 0.f)
    {
        Vec2f corners[4];
        corners[0]           = ld;
        corners[1]           = ld + Vec2f(width, 0.f);
        corners[2]           = ld + Vec2f(width, height);
        corners[3]           = ld + Vec2f(0.f, height);
        int index_of_closest = 0;
        if (x() - ld.x() > ld.x() + width - x()) // closer to the right
            index_of_closest = 1;
        if (y() - ld.y() > ld.y() + height - y()) // closer to the top
            index_of_closest = (index_of_closest == 0 ? 3 : 2);

        travel(corners[index_of_closest].x(), y()); // travel to the closest corner
        travel(x(), corners[index_of_closest].y());

        int i = index_of_closest;
        do {
            ++i;
            if (i == 4)
                i = 0;
            extrude(corners[i], f);
        } while (i != index_of_closest);
        return (*this);
    }

    WipeTowerWriter2& rectangle(const WipeTower::box_coordinates& box, const float f = 0.f)
    {
        rectangle(Vec2f(box.ld.x(), box.ld.y()), box.ru.x() - box.lu.x(), box.ru.y() - box.rd.y(), f);
        return (*this);
    }

    WipeTowerWriter2& load(float e, float f = 0.f)
    {
        if (e == 0.f && (f == 0.f || f == m_current_feedrate))
            return *this;
        m_gcode += "G1";
        if (e != 0.f)
            m_gcode += set_format_E(e);
        if (f != 0.f && f != m_current_feedrate)
            m_gcode += set_format_F(f);
        m_gcode += "\n";
        return *this;
    }

    WipeTowerWriter2& retract(float e, float f = 0.f) { return load(-e, f); }

    // Loads filament while also moving towards given points in x-axis (x feedrate is limited by cutting the distance short if necessary)
    WipeTowerWriter2& load_move_x_advanced(float farthest_x, float loading_dist, float loading_speed, float max_x_speed = 50.f)
    {
        float time       = std::abs(loading_dist / loading_speed); // time that the move must take
        float x_distance = std::abs(farthest_x - x());             // max x-distance that we can travel
        float x_speed    = x_distance / time;                      // x-speed to do it in that time

        if (x_speed > max_x_speed) {
            // Necessary x_speed is too high - we must shorten the distance to achieve max_x_speed and still respect the time.
            x_distance = max_x_speed * time;
            x_speed    = max_x_speed;
        }

        float end_point = x() + (farthest_x > x() ? 1.f : -1.f) * x_distance;
        return extrude_explicit(end_point, y(), loading_dist, x_speed * 60.f, false, false);
    }

    // Loads filament while also moving towards given point in x-axis. Unlike the previous function, this one respects
    // both the loading_speed and x_speed. Can shorten the move.
    WipeTowerWriter2& load_move_x_advanced_there_and_back(float farthest_x, float e_dist, float e_speed, float x_speed)
    {
        float old_x      = x();
        float time       = std::abs(e_dist / e_speed);           // time that the whole move must take
        float x_max_dist = std::abs(farthest_x - x());           // max x-distance that we can travel
        float x_dist     = x_speed * time;                       // totel x-distance to travel during the move
        int   n          = int(x_dist / (2 * x_max_dist) + 1.f); // how many there and back moves should we do
        float r          = 2 * n * x_max_dist / x_dist;          // actual/required dist if the move is not shortened

        float end_point = x() + (farthest_x > x() ? 1.f : -1.f) * x_max_dist / r;
        for (int i = 0; i < n; ++i) {
            extrude_explicit(end_point, y(), e_dist / (2.f * n), x_speed * 60.f, false, false);
            extrude_explicit(old_x, y(), e_dist / (2.f * n), x_speed * 60.f, false, false);
        }
        return *this;
    }

    // Elevate the extruder head above the current print_z position.
    WipeTowerWriter2& z_hop(float hop, float f = 0.f)
    {
        m_gcode += std::string("G1") + set_format_Z(m_current_z + hop);
        if (f != 0 && f != m_current_feedrate)
            m_gcode += set_format_F(f);
        m_gcode += "\n";
        return *this;
    }

    // Lower the extruder head back to the current print_z position.
    WipeTowerWriter2& z_hop_reset(float f = 0.f) { return z_hop(0, f); }

    // Move to x1, +y_increment,
    // extrude quickly amount e to x2 with feed f.
    WipeTowerWriter2& ram(float x1, float x2, float dy, float e0, float e, float f)
    {
        extrude_explicit(x1, m_current_pos.y() + dy, e0, f, true, false);
        extrude_explicit(x2, m_current_pos.y(), e, 0.f, true, false);
        return *this;
    }

    // Let the end of the pulled out filament cool down in the cooling tube
    // by moving up and down and moving the print head left / right
    // at the current Y position to spread the leaking material.
    WipeTowerWriter2& cool(float x1, float x2, float e1, float e2, float f)
    {
        extrude_explicit(x1, m_current_pos.y(), e1, f, false, false);
        extrude_explicit(x2, m_current_pos.y(), e2, false, false);
        return *this;
    }

    WipeTowerWriter2& set_tool(size_t tool)
    {
        m_current_tool = tool;
        return *this;
    }

    // Set extruder temperature, don't wait by default.
    WipeTowerWriter2& set_extruder_temp(int temperature, bool wait = false, const std::string& comment = std::string(), bool sync = true)
    {
        if (sync) // sync the temperature change with motion
            m_gcode += flush_planner_queue_command(m_gcode_flavor);
        m_gcode += "M" + std::to_string(wait ? 109 : 104) + " S" + std::to_string(temperature);
        if (!comment.empty())
            m_gcode += " " + comment;
        m_gcode += "\n";
        return *this;
    }

    // Wait for a period of time (seconds).
    WipeTowerWriter2& wait(float time)
    {
        if (time == 0.f)
            return *this;
        m_gcode += wait_command(m_gcode_flavor, time);
        return *this;
    }

    // Set speed factor override percentage.
    WipeTowerWriter2& speed_override(int speed)
    {
        m_gcode += "M220 S" + std::to_string(speed) + "\n";
        return *this;
    }

    // Let the firmware back up the active speed override value.
    WipeTowerWriter2& speed_override_backup()
    {
        // This is only supported by Prusa at this point (https://github.com/prusa3d/PrusaSlicer/issues/3114)
        if (m_gcode_flavor == gcfMarlinLegacy || m_gcode_flavor == gcfMarlinFirmware || is_snapmaker_u1()) {
            // u1 特殊处理
            m_gcode += "M220 B\n";
        }
        return *this;
    }

    // Let the firmware restore the active speed override value.
    WipeTowerWriter2& speed_override_restore()
    {
        if (m_gcode_flavor == gcfMarlinLegacy || m_gcode_flavor == gcfMarlinFirmware || is_snapmaker_u1()) {
            // u1 特殊处理
            m_gcode += "M220 R\n";
        }
        return *this;
    }

    // Set digital trimpot motor
    WipeTowerWriter2& set_extruder_trimpot(int current)
    {
        if (m_gcode_flavor == gcfKlipper)
            return *this;
        if (m_gcode_flavor == gcfRepRapSprinter || m_gcode_flavor == gcfRepRapFirmware)
            m_gcode += "M906 E";
        else
            m_gcode += "M907 E";
        m_gcode += std::to_string(current) + "\n";
        return *this;
    }

    WipeTowerWriter2& flush_planner_queue()
    {
        // Toolchange boundaries: on Klipper M400 here only stalls the toolhead over the tower.
        if (m_gcode_flavor != gcfKlipper)
            m_gcode += flush_planner_queue_command(m_gcode_flavor);
        return *this;
    }

    // Reset internal extruder counter.
    WipeTowerWriter2& reset_extruder()
    {
        m_gcode += "G92 E0\n";
        return *this;
    }

    WipeTowerWriter2& comment_with_value(const char* comment, int value)
    {
        m_gcode += std::string(";") + comment + std::to_string(value) + "\n";
        return *this;
    }

    WipeTowerWriter2& set_fan(unsigned speed)
    {
        if (speed == m_last_fan_speed)
            return *this;
        if (speed == 0)
            m_gcode += "M107\n";
        else
            m_gcode += "M106 S" + std::to_string(unsigned(255.0 * speed / 100.0)) + "\n";
        m_last_fan_speed = speed;
        return *this;
    }

    WipeTowerWriter2& append(const std::string& text)
    {
        m_gcode += text;
        return *this;
    }

    const std::vector<Vec2f>& wipe_path() const { return m_wipe_path; }

    WipeTowerWriter2& add_wipe_point(const Vec2f& pt)
    {
        m_wipe_path.push_back(rotate(pt));
        return *this;
    }

    WipeTowerWriter2& add_wipe_point(float x, float y) { return add_wipe_point(Vec2f(x, y)); }

    void spiral_flat_ironing(const Vec2f &center, float area, float step_length, float feedrate)
    {
        if (step_length <= 0.f)
            return;
        float edge_length = std::sqrt(area);
        Vec2f box_max     = center + Vec2f{step_length, step_length};
        Vec2f box_min     = center - Vec2f{step_length, step_length};
        int   n           = std::ceil(edge_length / step_length / 2.f);
        if (n <= 0)
            return;
        while (n--) {
            travel(box_max.x(), m_current_pos.y(), feedrate);
            travel(m_current_pos.x(), box_max.y(), feedrate);
            travel(box_min.x(), m_current_pos.y(), feedrate);
            travel(m_current_pos.x(), box_min.y(), feedrate);

            box_max += Vec2f{step_length, step_length};
            box_min -= Vec2f{step_length, step_length};
        }
    }

    // Extrude with an explicitely provided amount of extrusion.
    WipeTowerWriter2& extrude_arc_explicit(ArcSegment& arc,
                                           float       f             = 0.f,
                                           bool        record_length = false,
                                           LimitFlow   limit_flow    = LimitFlow::LimitPrintFlow)
    {
        float x   = (float) unscale(arc.end_point).x();
        float y   = (float) unscale(arc.end_point).y();
        float len = unscaled<float>(arc.length);
        float e   = len * m_extrusion_flow;
        if (len < (float) EPSILON && e == 0.f && (f == 0.f || f == m_current_feedrate))
            // Neither extrusion nor a travel move.
            return *this;
        if (record_length)
            m_used_filament_length += e;

        // Now do the "internal rotation" with respect to the wipe tower center
        Vec2f rotated_current_pos(this->pos_rotated());
        Vec2f rot(this->rotate(Vec2f(x, y))); // this is where we want to go

        if (!m_preview_suppressed && e > 0.f && len > 0.f) {
#if ENABLE_GCODE_VIEWER_DATA_CHECKING
            change_analyzer_mm3_per_mm(len, e);
#endif // ENABLE_GCODE_VIEWER_DATA_CHECKING
       // Width of a squished extrusion, corrected for the roundings of the squished extrusions.
       // This is left zero if it is a travel move.
            float width = e * m_filpar[0].filament_area / (len * m_layer_height);
            // Correct for the roundings of a squished extrusion.
            width += m_layer_height * float(1. - M_PI / 4.);
            if (m_extrusions.empty() || m_extrusions.back().pos != rotated_current_pos)
                m_extrusions.emplace_back(WipeTower::Extrusion(rotated_current_pos, 0, m_current_tool));
            {
                int n = arc_fit_size;
                for (int j = 0; j < n; j++) {
                    float cur_angle = arc.polar_start_theta + (float) j / n * arc.angle_radians;
                    if (cur_angle > 2 * PI)
                        cur_angle -= 2 * PI;
                    else if (cur_angle < 0)
                        cur_angle += 2 * PI;
                    Point tmp = arc.center + Point{arc.radius * std::cos(cur_angle), arc.radius * std::sin(cur_angle)};
                    m_extrusions.emplace_back(WipeTower::Extrusion(this->rotate(unscaled<float>(tmp)), width, m_current_tool));
                }
                m_extrusions.emplace_back(WipeTower::Extrusion(rot, width, m_current_tool));
            }
        }

        // if (e == 0.f) {
        //     m_gcode += set_travel_acceleration();
        // } else {
        //     m_gcode += set_normal_acceleration();
        // }

        m_gcode += arc.direction == ArcDirection::Arc_Dir_CCW ? "G3" : "G2";
        const Vec2f center_offset = this->rotate(unscaled<float>(arc.center)) - rotated_current_pos;
        m_gcode += set_format_X(rot.x());
        m_gcode += set_format_Y(rot.y());
        m_gcode += set_format_I(center_offset.x());
        m_gcode += set_format_J(center_offset.y());

        if (e != 0.f)
            m_gcode += set_format_E(e);

        if (f != 0.f && f != m_current_feedrate) {
            if (limit_flow != LimitFlow::None) {
                float e_speed = e / (((len == 0.f) ? std::abs(e) : len) / f * 60.f);
                float tmp     = m_filpar[m_current_tool].max_e_speed;
                // if (limit_flow == LimitFlow::LimitRammingFlow)
                //     tmp = m_filpar[m_current_tool].max_e_ramming_speed;
                f /= std::max(1.f, e_speed / tmp);
            }
            m_gcode += set_format_F(f);
        }

        m_current_pos.x() = x;
        m_current_pos.y() = y;

        // Update the elapsed time with a rough estimate.
        m_elapsed_time += ((len == 0.f) ? std::abs(e) : len) / m_current_feedrate * 60.f;
        m_gcode += "\n";
        return *this;
    }

    WipeTowerWriter2& extrude_arc(ArcSegment& arc, float f = 0.f, LimitFlow limit_flow = LimitFlow::LimitPrintFlow)
    {
        return extrude_arc_explicit(arc, f, false, limit_flow);
    }

    void generate_path(Polylines& pls, float feedrate, float retract_length, float retract_speed, bool used_fillet)
    {
        auto get_closet_idx = [this](std::vector<Segment>& corners) -> int {
            Vec2f anchor{this->m_current_pos.x(), this->m_current_pos.y()};
            int   closestIndex = -1;
            float minDistance  = std::numeric_limits<float>::max();
            for (int i = 0; i < corners.size(); ++i) {
                float distance = (corners[i].start - anchor).squaredNorm();
                if (distance < minDistance) {
                    minDistance  = distance;
                    closestIndex = i;
                }
            }
            return closestIndex;
        };
        std::vector<Segment> segments;
        if (m_enable_arc_fitting) {
            for (auto& pl : pls)
                pl.simplify_by_fitting_arc(SCALED_WIPE_TOWER_RESOLUTION);

            for (const auto& pl : pls) {
                if (pl.points.size() < 2)
                    continue;
                for (int i = 0; i < pl.fitting_result.size(); i++) {
                    if (pl.fitting_result[i].path_type == EMovePathType::Linear_move) {
                        for (int j = pl.fitting_result[i].start_point_index; j < pl.fitting_result[i].end_point_index; j++)
                            segments.push_back({unscaled<float>(pl.points[j]), unscaled<float>(pl.points[j + 1])});
                    } else {
                        int beg = pl.fitting_result[i].start_point_index;
                        int end = pl.fitting_result[i].end_point_index;
                        segments.push_back({unscaled<float>(pl.points[beg]), unscaled<float>(pl.points[end])});
                        segments.back().is_arc     = true;
                        segments.back().arcsegment = pl.fitting_result[i].arc_data;
                    }
                }
            }
            for (auto& pl : pls)
                pl.simplify(SCALED_WIPE_TOWER_RESOLUTION);

        } else {
            for (const auto& pl : pls) {
                if (pl.points.size() < 2)
                    continue;
                for (int i = 0; i < pl.size() - 1; i++) {
                    segments.push_back({unscaled<float>(pl.points[i]), unscaled<float>(pl.points[i + 1])});
                }
            }
        }

        int index_of_closest = get_closet_idx(segments);
        int i                = index_of_closest;
        travel(segments[i].start); // travel to the closest points
        segments[i].is_arc ? extrude_arc(segments[i].arcsegment, feedrate) : extrude(segments[i].end, feedrate);
        do {
            i = (i + 1) % segments.size();
            if (i == index_of_closest)
                break;
            float dx  = segments[i].start.x() - m_current_pos.x();
            float dy  = segments[i].start.y() - m_current_pos.y();
            float len = std::sqrt(dx * dx + dy * dy);
            if (len > EPSILON) {
                retract(retract_length, retract_speed);
                travel(segments[i].start, 600.);
                retract(-retract_length, retract_speed);
            }
            segments[i].is_arc ? extrude_arc(segments[i].arcsegment, feedrate) : extrude(segments[i].end, feedrate);
        } while (1);
    }

    void set_is_prime(bool is_prime) { m_is_prime = is_prime; }
    bool get_is_prime() const { return m_is_prime; }
private:
    Vec2f                                              m_start_pos;
    Vec2f                                              m_current_pos;
    std::vector<Vec2f>                                 m_wipe_path;
    float                                              m_current_z;
    float                                              m_current_feedrate;
    size_t                                             m_current_tool;
    float                                              m_layer_height;
    float                                              m_extrusion_flow;
    bool                                               m_preview_suppressed;
    std::string                                        m_gcode;
    std::vector<WipeTower::Extrusion>                  m_extrusions;
    float                                              m_elapsed_time;
    float                                              m_internal_angle       = 0.f;
    float                                              m_y_shift              = 0.f;
    float                                              m_wipe_tower_width     = 0.f;
    float                                              m_wipe_tower_depth     = 0.f;
    unsigned                                           m_last_fan_speed       = 0;
    int                                                current_temp           = -1;
    float                                              m_used_filament_length = 0.f;
    GCodeFlavor                                        m_gcode_flavor;
    bool                                               m_enable_arc_fitting = false;
    const std::vector<WipeTower2::FilamentParameters>& m_filpar;
    std::string                                        m_printer_model;
    bool m_is_prime = false;

    // 判断是否是 Snapmaker U1 打印机
    bool is_snapmaker_u1() const { return boost::icontains(m_printer_model, "Snapmaker") && boost::icontains(m_printer_model, "U1"); }

    std::string set_format_X(float x)
    {
        m_current_pos.x() = x;
        return " X" + Slic3r::float_to_string_decimal_point(x, 3);
    }

    std::string set_format_Y(float y)
    {
        m_current_pos.y() = y;
        return " Y" + Slic3r::float_to_string_decimal_point(y, 3);
    }

    std::string set_format_Z(float z) { return " Z" + Slic3r::float_to_string_decimal_point(z, 3); }

    std::string set_format_E(float e) { return " E" + Slic3r::float_to_string_decimal_point(e, 4); }

    std::string set_format_F(float f)
    {
        char buf[64];
        sprintf(buf, " F%d", int(floor(f + 0.5f)));
        m_current_feedrate = f;
        return buf;
    }
    std::string set_format_I(float i) { return " I" + Slic3r::float_to_string_decimal_point(i, 3); }
    std::string set_format_J(float j) { return " J" + Slic3r::float_to_string_decimal_point(j, 3); }

    WipeTowerWriter2& operator=(const WipeTowerWriter2& rhs);

public:
    // Rotate the point around center of the wipe tower about given angle (in degrees)
    Vec2f rotate(Vec2f pt) const
    {
        pt.x() -= m_wipe_tower_width / 2.f;
        pt.y() += m_y_shift - m_wipe_tower_depth / 2.f;
        double angle = m_internal_angle * float(M_PI / 180.);
        double c     = cos(angle);
        double s     = sin(angle);
        Vec2f  result(float(pt.x() * c - pt.y() * s) + m_wipe_tower_width / 2.f, float(pt.x() * s + pt.y() * c) + m_wipe_tower_depth / 2.f);

        return result;
    }

}; // class WipeTowerWriter2

WipeTower::ToolChangeResult WipeTower2::construct_tcr(WipeTowerWriter2& writer,
                                                     bool priming,
                                                     size_t old_tool,
                                                     bool is_finish,
                                                     bool is_contact) const
{
    WipeTower::ToolChangeResult result;
    result.priming         = priming;
    result.initial_tool    = int(old_tool);
    result.new_tool        = int(m_current_tool);
    result.print_z         = m_z_pos;
    result.layer_height    = m_layer_height;
    result.elapsed_time    = writer.elapsed_time();
    result.start_pos       = writer.start_pos_rotated();
    result.end_pos         = priming ? writer.pos() : writer.pos_rotated();
    result.gcode           = std::move(writer.gcode());
    result.extrusions      = std::move(writer.extrusions());
    result.wipe_path       = std::move(writer.wipe_path());
    result.is_finish_first = is_finish;
    result.is_contact = is_contact;
    // ORCA: Always initialize the tool_change_start_pos with a valid position
    // to avoid undefined variable travel on X in Gcode.cpp function std::string WipeTowerIntegration::post_process_wipe_tower_moves
    result.tool_change_start_pos = result.start_pos;  // always valid fallback

    return result;
}

bool WipeTower2::use_gap_wall(const PrintConfig& config)
{
    // The cone wall has its own fully separate generator with no gap machinery.
    // Snapmaker: the fork's wipe_tower_wall_gap switch must also allow the gaps.
    return config.prime_tower_skip_points.value && config.wipe_tower_wall_gap.value && config.wipe_tower_wall_type.value != wtwCone;
}

bool WipeTower2::wait_for_temp_enabled(const PrintConfig& config)
{
    // SEMM runs its own unload/load temperature sequence; the GUI hides the option
    // there but a profile may still carry it set.
    return config.wait_for_temp_on_wipe_tower.value && !config.single_extruder_multi_material.value;
}

WipeTower2::WipeTower2(const PrintConfig& config, const PrintRegionConfig& default_region_config,int plate_idx, Vec3d plate_origin, const std::vector<std::vector<float>>& wiping_matrix, size_t initial_tool) :
    m_semm(config.single_extruder_multi_material.value),
    m_enable_filament_ramming(config.enable_filament_ramming.value),
    m_wipe_tower_filament(config.wipe_tower_filament.value),
    m_wipe_tower_pos(config.wipe_tower_x.get_at(plate_idx), config.wipe_tower_y.get_at(plate_idx)),
    m_wipe_tower_width(float(config.prime_tower_width)),
    m_wipe_tower_rotation_angle(float(config.wipe_tower_rotation_angle)),
    m_wipe_tower_brim_width(float(config.prime_tower_brim_width)),
    m_prime_tower_brim_chamfer(config.prime_tower_brim_chamfer),
    m_prime_tower_brim_chamfer_max_width(float(config.prime_tower_brim_chamfer_max_width)),
    m_wipe_tower_cone_angle(float(config.wipe_tower_cone_angle)),
    m_extra_flow(float(config.wipe_tower_extra_flow/100.)),
    m_extra_spacing_wipe(float(config.wipe_tower_extra_spacing/100. * config.wipe_tower_extra_flow/100.)),
    m_extra_spacing_ramming(float(config.wipe_tower_extra_spacing/100.)),
    m_local_z_wipe_tower_purge_lines(float(config.local_z_wipe_tower_purge_lines)),
    m_y_shift(0.f),
    m_z_pos(0.f),
    m_bridging(float(config.wipe_tower_bridging)),
    m_sparse_layers_skipped(wipe_tower_sparse_layers_skipped(config)),
    m_sparse_layers_combined(wipe_tower_sparse_layers_combined(config)),
    m_gcode_flavor(config.gcode_flavor),
    m_head_infill_speed(default_region_config.sparse_infill_speed.values),
    m_head_perimeter_speed(default_region_config.inner_wall_speed.values),
    m_head_infill_volumetric_flow(default_region_config.sparse_infill_volumetric_flow.values),
    m_head_perimeter_volumetric_flow(default_region_config.inner_wall_volumetric_flow.values),
    m_current_tool(initial_tool),
    wipe_volumes(wiping_matrix), m_wipe_tower_max_purge_speed(float(config.wipe_tower_max_purge_speed)),
    m_change_pressure(config.enable_change_pressure_when_wiping),
    m_change_pressure_value(config.ramming_pressure_advance_value),
    m_ramming_width_ratio(config.ramming_line_width_ratio),
    m_enable_arc_fitting(config.enable_arc_fitting.value == ArcFittingMode::Enabled),
    m_used_fillet(config.wipe_tower_fillet_wall),
    m_rib_width(config.wipe_tower_rib_width),
    m_extra_rib_length(config.wipe_tower_extra_rib_length),
    m_wall_type((int)config.wipe_tower_wall_type),
    m_use_gap_wall(use_gap_wall(config)),
    m_enable_tower_interface_features(config.enable_tower_interface_features.value),
    m_enable_tower_interface_cooldown_during_tower(config.enable_tower_interface_cooldown_during_tower.value),
    m_wait_for_temp_on_wipe_tower(wait_for_temp_enabled(config))
{
    // The travel, first layer, infill and perimeter speeds are read per filament in set_extruder(),
    // in the slot of the tool head that holds it.

    // If this is a single extruder MM printer, we will use all the SE-specific config values.
    // Otherwise, the defaults will be used to turn off the SE stuff.
    if (m_semm) {
        m_cooling_tube_retraction = float(config.cooling_tube_retraction);
        m_cooling_tube_length     = float(config.cooling_tube_length);
        m_parking_pos_retraction  = float(config.parking_pos_retraction);
        m_extra_loading_move      = float(config.extra_loading_move);
        m_set_extruder_trimpot    = config.high_current_on_filament_swap;
    }

    m_is_mk4mmu3 = boost::icontains(config.printer_notes.value, "PRINTER_MODEL_MK4") && boost::icontains(config.printer_notes.value, "MMU");

    // 保存打印机型号信息
    m_printer_model = config.printer_model.value;

    // Calculate where the priming lines should be - very naive test not detecting parallelograms etc.
    const std::vector<Vec2d>& bed_points = config.printable_area.values;
    BoundingBoxf              bb(bed_points);
    m_bed_width = float(bb.size().x());
    m_bed_shape = (bed_points.size() == 4 ? RectangularBed : CircularBed);

    if (m_bed_shape == CircularBed) {
        // this may still be a custom bed, check that the points are roughly on a circle
        double r2     = std::pow(m_bed_width / 2., 2.);
        double lim2   = std::pow(m_bed_width / 10., 2.);
        Vec2d  center = bb.center();
        for (const Vec2d& pt : bed_points)
            if (std::abs(std::pow(pt.x() - center.x(), 2.) + std::pow(pt.y() - center.y(), 2.) - r2) > lim2) {
                m_bed_shape = CustomBed;
                break;
            }
    }

    m_bed_bottom_left = m_bed_shape == RectangularBed
                  ? Vec2f(bed_points.front().x(), bed_points.front().y())
                  : Vec2f::Zero();
    m_bed_polygon = Polygon::new_scale(bed_points);
}

void WipeTower2::set_extruder(size_t idx, const PrintConfig& config)
{
    // while (m_filpar.size() < idx+1)   // makes sure the required element is in the vector
    m_filpar.push_back(FilamentParameters());

    // Orca: one row per filament, indexed by the raw filament id. Under a per-layer nozzle
    // grouping the per-variant arrays may hold several columns per filament; the tower has no
    // layer dimension here, so it keeps the filament's first column (tower x per-layer
    // grouping is a documented follow-up).
    // The purge and ramming values of a filament hold one value per filament variant column.
    const size_t variant_column = first_filament_variant_column(config.filament_self_index.values, idx);
    m_filpar[idx].material = config.filament_type.get_at(idx);
    {
        // Snapmaker Orca: the tower prints this filament's lines with the speeds of the tool head
        // that holds it, not with the initial tool's. travel_speed and initial_layer_speed are
        // per slot (tool head, or tool head x volume type), as are infill and inner wall speeds.
        // Slot from set_filament_slots, else the tool head; 0 (autospeed): 30 mm/s first layer, 80 above.
        const size_t head     = idx < m_filament_slot.size() ? m_filament_slot[idx] : get_extruder_index(config, (unsigned int)idx);
        auto         value_at = [](const std::vector<double> &values, size_t i) {
            return values.empty() ? 0.f : float(values[i < values.size() ? i : 0]);
        };
        m_filpar[idx].travel_speed      = float(config.travel_speed.get_at(head));
        m_filpar[idx].first_layer_speed = float(config.initial_layer_speed.get_at(head));
        if (m_filpar[idx].first_layer_speed == 0.f)
            m_filpar[idx].first_layer_speed = 30.f;
        m_filpar[idx].infill_speed = value_at(m_head_infill_speed, head);
        if (m_filpar[idx].infill_speed == 0.f)
            m_filpar[idx].infill_speed = 80.f;
        m_filpar[idx].perimeter_speed = value_at(m_head_perimeter_speed, head);
        if (m_filpar[idx].perimeter_speed == 0.f)
            m_filpar[idx].perimeter_speed = 80.f;
        if (config.enable_volumetric_speeds) {
            const double max_volumetric_speed = config.filament_max_volumetric_speed.get_at(variant_column);
            auto         flow_at              = [&](const std::vector<FloatOrPercent> &values) {
                return values.empty() ? 0.f : float(values[head < values.size() ? head : 0].get_abs_value(max_volumetric_speed));
            };
            m_filpar[idx].infill_volumetric_flow      = flow_at(m_head_infill_volumetric_flow);
            m_filpar[idx].perimeter_volumetric_flow   = flow_at(m_head_perimeter_volumetric_flow);
            m_filpar[idx].first_layer_volumetric_flow = float(config.initial_layer_volumetric_flow.get_at(head).get_abs_value(max_volumetric_speed));
        }
    }
    if (m_wipe_tower_filament > 0)
        m_filpar[idx].is_soluble = (idx != size_t(m_wipe_tower_filament - 1));
    else
        m_filpar[idx].is_soluble = config.filament_soluble.get_at(idx);
    m_filpar[idx].is_support = config.filament_is_support.get_at(idx);
    m_filpar[idx].temperature = config.nozzle_temperature.get_at(idx);
    m_filpar[idx].first_layer_temperature              = config.nozzle_temperature_initial_layer.get_at(idx);
    m_filpar[idx].filament_minimal_purge_on_wipe_tower = config.filament_minimal_purge_on_wipe_tower.get_at(variant_column);
    m_filpar[idx].pressure_advance = config.enable_pressure_advance.get_at(variant_column) ? float(config.pressure_advance.get_at(variant_column)) : -1.f;
    {
        int interface_temp = config.filament_tower_interface_print_temp.get_at(idx);
        if (interface_temp == -1)
            interface_temp = config.nozzle_temperature_range_high.get_at(idx);
        m_filpar[idx].interface_print_temperature = interface_temp;
    }
    m_filpar[idx].tower_interface_pre_extrusion_dist = config.filament_tower_interface_pre_extrusion_dist.get_at(idx);
    m_filpar[idx].tower_interface_pre_extrusion_length = config.filament_tower_interface_pre_extrusion_length.get_at(idx);
    m_filpar[idx].tower_ironing_area = config.filament_tower_ironing_area.get_at(idx);
    m_filpar[idx].tower_interface_purge_length = config.filament_tower_interface_purge_volume.get_at(idx);

    // If this is a single extruder MM printer, we will use all the SE-specific config values.
    // Otherwise, the defaults will be used to turn off the SE stuff.
    if (m_semm) {
        m_filpar[idx].loading_speed                   = float(config.filament_loading_speed.get_at(idx));
        m_filpar[idx].loading_speed_start             = float(config.filament_loading_speed_start.get_at(idx));
        m_filpar[idx].unloading_speed                 = float(config.filament_unloading_speed.get_at(idx));
        m_filpar[idx].unloading_speed_start           = float(config.filament_unloading_speed_start.get_at(idx));
        m_filpar[idx].delay                           = float(config.filament_toolchange_delay.get_at(idx));
        m_filpar[idx].cooling_moves                   = config.filament_cooling_moves.get_at(idx);
        m_filpar[idx].cooling_initial_speed           = float(config.filament_cooling_initial_speed.get_at(idx));
        m_filpar[idx].cooling_final_speed             = float(config.filament_cooling_final_speed.get_at(idx));
        m_filpar[idx].filament_stamping_loading_speed = float(config.filament_stamping_loading_speed.get_at(idx));
        m_filpar[idx].filament_stamping_distance      = float(config.filament_stamping_distance.get_at(idx));
    }

    m_filpar[idx].filament_area = float(
        (M_PI / 4.f) *
        pow(config.filament_diameter.get_at(idx), 2)); // all extruders are assumed to have the same filament diameter at this point
    float nozzle_diameter         = float(config.nozzle_diameter.get_at(idx));
    m_filpar[idx].nozzle_diameter = nozzle_diameter; // to be used in future with (non-single) multiextruder MM

    // Orca: max_layer_height is per nozzle, so read it through the filament->nozzle map rather than
    // by filament id. Zero means three quarters of the nozzle diameter, as in Slicing.cpp.
    {
        const std::vector<int> &filament_map = config.filament_map.values; // 1 based nozzle indices
        const size_t nozzle_idx = idx < filament_map.size() && filament_map[idx] > 0 ? size_t(filament_map[idx] - 1) : 0;
        const float  max_layer_height = float(config.max_layer_height.get_at(nozzle_idx));
        m_filpar[idx].max_layer_height = max_layer_height > 0.f ? max_layer_height
                                                                : 0.75f * float(config.nozzle_diameter.get_at(nozzle_idx));
    }

    float max_vol_speed = float(config.filament_max_volumetric_speed.get_at(idx));
    if (max_vol_speed != 0.f)
        m_filpar[idx].max_e_speed = (max_vol_speed / filament_area());

    // ORCA: every tool purges with a width matching its own nozzle; the tower's geometric layout
    // (m_perimeter_width) uses the widest configured nozzle, not whichever was configured last.
    m_filpar[idx].perimeter_width = nozzle_diameter * Width_To_Nozzle_Ratio;
    m_perimeter_width = idx == 0 ? m_filpar[idx].perimeter_width : std::max(m_perimeter_width, m_filpar[idx].perimeter_width);

    if (m_semm) {
        std::istringstream stream{config.filament_ramming_parameters.get_at(idx)};
        float              speed = 0.f;
        stream >> m_filpar[idx].ramming_line_width_multiplicator >> m_filpar[idx].ramming_step_multiplicator;
        m_filpar[idx].ramming_line_width_multiplicator /= 100;
        m_filpar[idx].ramming_step_multiplicator /= 100;
        while (stream >> speed)
            m_filpar[idx].ramming_speed.push_back(speed);
        // ramming_speed now contains speeds to be used for every 0.25s piece of the ramming line.
        // This allows to have the ramming flow variable. The 0.25s value is how it is saved in config
        // and the same time step has to be used when the ramming is performed.
    } else {
        // We will use the same variables internally, but the correspondence to the configuration options will be different.
        float vol                                      = config.filament_multitool_ramming_volume.get_at(variant_column);
        float flow                                     = config.filament_multitool_ramming_flow.get_at(variant_column);
        m_filpar[idx].multitool_ramming                = config.filament_multitool_ramming.get_at(variant_column) && vol > 0.f && flow > 0.f;
        m_filpar[idx].ramming_line_width_multiplicator = m_ramming_width_ratio;
        m_filpar[idx].ramming_step_multiplicator       = 1.;

        // Now the ramming speed vector. In this case it contains just one value (flow).
        // The time is calculated and saved separately. This is here so that the MM ramming
        // is not limited by the 0.25s granularity - it is not possible to create a SEMM-style
        // ramming_speed vector that would respect both the volume and flow (because of
        // rounding issues with small volumes and high flow).
        m_filpar[idx].ramming_speed.push_back(flow);
        m_filpar[idx].multitool_ramming_time = flow > 0.f ? vol / flow : 0.f;
        m_filpar[idx].multitool_ramming_volume = vol;
    }

    m_used_filament_length.resize(
        std::max(m_used_filament_length.size(), idx + 1)); // makes sure that the vector is big enough so we don't have to check later

    m_filpar[idx].retract_length = config.retraction_length.get_at(idx);
    m_filpar[idx].retract_speed  = config.retraction_speed.get_at(idx);
}

// Returns gcode to prime the nozzles at the front edge of the print bed.
std::vector<WipeTower::ToolChangeResult> WipeTower2::prime(
    // print_z of the first layer.
    float initial_layer_print_height,
    // Extruder indices, in the order to be primed. The last extruder will later print the wipe tower brim, print brim and the object.
    const std::vector<unsigned int>& tools,
    // If true, the last priming are will be the same as the other priming areas, and the rest of the wipe will be performed inside the wipe
    // tower. If false, the last priming are will be large enough to wipe the last extruder sufficiently.
    bool /*last_wipe_inside_wipe_tower*/)
{
    this->set_layer(initial_layer_print_height, initial_layer_print_height, tools.size(), true, false);
    m_current_tool = tools.front();

    // The Prusa i3 MK2 has a working space of [0, -2.2] to [250, 210].
    // Due to the XYZ calibration, this working space may shrink slightly from all directions,
    // therefore the homing position is shifted inside the bed by 0.2 in the firmware to [0.2, -2.0].
    //	WipeTower::box_coordinates cleaning_box(xy(0.5f, - 1.5f), m_wipe_tower_width, wipe_area);

    float                      prime_section_width = std::min(0.9f * m_bed_width / tools.size(), 60.f);
    WipeTower::box_coordinates cleaning_box(Vec2f(0.02f * m_bed_width, 0.01f + m_perimeter_width / 2.f), prime_section_width, 100.f);
    if (m_bed_shape == CircularBed) {
        cleaning_box           = WipeTower::box_coordinates(Vec2f(0.f, 0.f), prime_section_width, 100.f);
        float total_width_half = tools.size() * prime_section_width / 2.f;
        cleaning_box.translate(-total_width_half,
                               -std::sqrt(std::max(0.f, std::pow(m_bed_width / 2, 2.f) - std::pow(1.05f * total_width_half, 2.f))));
    } else
        cleaning_box.translate(m_bed_bottom_left);

    std::vector<WipeTower::ToolChangeResult> results;

    // Iterate over all priming toolchanges and push respective ToolChangeResults into results vector.
    for (size_t idx_tool = 0; idx_tool < tools.size(); ++idx_tool) {
        size_t old_tool = m_current_tool;

        WipeTowerWriter2 writer(m_layer_height, tool_perimeter_width(m_current_tool), m_gcode_flavor, m_filpar, m_enable_arc_fitting, m_printer_model);
        writer.set_extrusion_flow(m_extrusion_flow).set_z(m_z_pos).set_initial_tool(m_current_tool);
        writer.set_is_prime(true);

        // This is the first toolchange - initiate priming
        if (idx_tool == 0) {
            writer
                .append(";--------------------\n"
                        "; CP PRIMING START\n")
                .append(";--------------------\n")
                .speed_override_backup()
                .speed_override(100)
                .set_initial_position(Vec2f::Zero()) // Always move to the starting position
                .travel(cleaning_box.ld, 7200);
            if (m_set_extruder_trimpot)
                writer.set_extruder_trimpot(750); // Increase the extruder driver current to allow fast ramming.
        } else
            writer.set_initial_position(results.back().end_pos);

        unsigned int tool = tools[idx_tool];
        m_left_to_right = true;
        toolchange_Change(writer, tool, m_filpar[tool].material, m_filpar[tool].first_layer_temperature, false); // Select the tool, set a speed override for soluble and flex materials.
        toolchange_Load(writer, cleaning_box); // Prime the tool.
        if (idx_tool + 1 == tools.size()) {
            // Last tool should not be unloaded, but it should be wiped enough to become of a pure color.
            const float wipe_volume = idx_tool == 0 ? 0.f : wipe_volumes[tools[idx_tool - 1]][tool];
            toolchange_Wipe(writer, cleaning_box, wipe_volume, false, true);
        } else {
            // Ram the hot material out of the melt zone, retract the filament into the cooling tubes and let it cool.
            //writer.travel(writer.x(), writer.y() + m_perimeter_width, 7200);
            toolchange_Wipe(writer, cleaning_box , 20.f, false, true);
            WipeTower::box_coordinates box = cleaning_box;
            box.translate(0.f, writer.y() - cleaning_box.ld.y() + m_perimeter_width);
            toolchange_Unload(writer, box, m_filpar[m_current_tool].material, m_filpar[m_current_tool].first_layer_temperature,
                              m_filpar[tools[idx_tool + 1]].first_layer_temperature, tools[idx_tool + 1]);
            cleaning_box.translate(prime_section_width, 0.f);
            writer.travel(cleaning_box.ld, 7200);
        }
        ++m_num_tool_changes;

        // Ask our writer about how much material was consumed:
        if (m_current_tool < m_used_filament_length.size())
            m_used_filament_length[m_current_tool] += writer.get_and_reset_used_filament_length();

        // This is the last priming toolchange - finish priming
        if (idx_tool + 1 == tools.size()) {
            // Reset the extruder current to a normal value.
            if (m_set_extruder_trimpot)
                writer.set_extruder_trimpot(550);
            writer.speed_override_restore()
                .feedrate(travel_speed() * 60.f)
                .flush_planner_queue()
                .reset_extruder()
                .append("; CP PRIMING END\n"
                        ";------------------\n"
                        "\n\n");
        }

        results.emplace_back(construct_tcr(writer, true, old_tool, true, false));
    }

    m_old_temperature = -1; // If the priming is turned off in config, the temperature changing commands will not actually appear
                            // in the output gcode - we should not remember emitting them (we will output them twice in the worst case)

    return results;
}

WipeTower::ToolChangeResult WipeTower2::emit_planned_tool_change(const WipeTowerInfo::ToolChange *tool_change)
{
    if (tool_change != nullptr && m_current_tool != tool_change->old_tool) {
        BOOST_LOG_TRIVIAL(warning) << "Wipe tower tool state mismatch, realigning to planned toolchange"
                                   << " layer_z=" << (m_layer_info != m_plan.end() ? m_layer_info->z : -1.f)
                                   << " current_tool=" << m_current_tool
                                   << " planned_old_tool=" << tool_change->old_tool
                                   << " planned_new_tool=" << tool_change->new_tool;
        m_current_tool = tool_change->old_tool;
    }

    const size_t tool     = tool_change != nullptr ? tool_change->new_tool : LEGACY_NO_TOOL;
    const size_t old_tool = m_current_tool;
    float wipe_area     = 0.f;
    float wipe_volume   = 0.f;
    float ramming_depth = 0.f;
    bool  interface_layer = m_enable_tower_interface_features && m_current_layer_has_interface;

    if (tool_change != nullptr) {
        wipe_volume   = tool_change->wipe_volume;
        wipe_area     = tool_change->required_depth;
        ramming_depth = tool_change->ramming_depth;
    }
    if (interface_layer && !is_no_tool_sentinel(tool) && tool < m_filpar.size()) {
        float extra_purge_length = m_filpar[tool].tower_interface_purge_length;
        if (extra_purge_length > 0.f) {
            wipe_volume += extra_purge_length * m_filpar[tool].filament_area;
        }
    }

    WipeTower::box_coordinates cleaning_box(Vec2f(m_perimeter_width / 2.f, m_perimeter_width / 2.f), m_wipe_tower_width - m_perimeter_width,
                                            (!is_no_tool_sentinel(tool) ? wipe_area + m_depth_traversed - 0.5f * m_perimeter_width :
                                                                          m_wipe_tower_depth - m_perimeter_width));

    WipeTowerWriter2 writer(m_layer_height, tool_perimeter_width(m_current_tool), m_gcode_flavor, m_filpar, m_enable_arc_fitting, m_printer_model);
    writer.set_extrusion_flow(m_extrusion_flow)
        .set_z(m_z_pos)
        .set_initial_tool(m_current_tool)
        .set_y_shift(m_y_shift + (!is_no_tool_sentinel(tool) && (m_current_shape == SHAPE_REVERSED) ?
                                      m_layer_info->depth - m_layer_info->toolchanges_depth() :
                                      0.f))
        .append(";--------------------\n"
                "; CP TOOLCHANGE START\n");

    if (!is_no_tool_sentinel(tool)) {
        writer.comment_with_value(" toolchange #", m_num_tool_changes + 1); // the number is zero-based
        writer
            .append(std::string("; material : " + (m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].material : "(NONE)") +
                                " -> " + m_filpar[tool].material + "\n")
                        .c_str())
            .append(";--------------------\n");
    }

    writer.speed_override_backup();
    writer.speed_override(100);

    // On a boundary wipe start this enters at the wall gap on the first wipe row;
    // toolchange_Unload() then climbs back up to the ram band along the box interior.
    Vec2f initial_position = toolchange_entry_pos(m_depth_traversed, ramming_depth, is_no_tool_sentinel(tool) ? m_current_tool : tool, is_first_layer());
    writer.set_initial_position(initial_position, m_wipe_tower_width, m_wipe_tower_depth, m_internal_rotation);

    // Increase the extruder driver current to allow fast ramming.
    if (m_set_extruder_trimpot)
        writer.set_extruder_trimpot(750);

    m_active_tool_change = tool_change;

    // Ram the hot material out of the melt zone, retract the filament into the cooling tubes and let it cool.
    if (!is_no_tool_sentinel(tool)) { // This is not the last change.
        writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_Start) + "\n");
        // Without a ram — or with the boundary wipe start, where the ram band is
        // quantized to whole rows — the box is planned as whole wipe rows; the wipe
        // then fills it completely so adjacent purge blocks stay contiguous. Uses the
        // old tool (m_current_tool before toolchange_Change).
        const bool fill_box = !tool_ramming_enabled(m_current_tool) || boundary_wipe_start_enabled(m_current_tool);
        auto new_tool_temp = is_first_layer() ? m_filpar[tool].first_layer_temperature : m_filpar[tool].temperature;
        toolchange_Unload(writer, cleaning_box, m_filpar[m_current_tool].material,
                          (is_first_layer() ? m_filpar[m_current_tool].first_layer_temperature : m_filpar[m_current_tool].temperature),
                          new_tool_temp, tool);
        // Wait-at-tower target: the interface temp when an interface boost applies on this layer,
        // otherwise the print temp (nozzle_temperature == 0 means "use the first layer temp").
        int wait_for_temp = interface_layer && m_filpar[tool].interface_print_temperature > 0 ?
                                m_filpar[tool].interface_print_temperature :
                                (is_first_layer() || m_filpar[tool].temperature == 0 ? m_filpar[tool].first_layer_temperature : m_filpar[tool].temperature);
        toolchange_Change(writer, tool, m_filpar[tool].material, wait_for_temp, true); // Change the tool, set a speed override for soluble and flex materials.
        toolchange_Load(writer, cleaning_box);
        writer.travel(writer.x(), writer.y()-m_perimeter_width); // cooling and loading were done a bit down the road
        int base_temp = is_first_layer() ? m_filpar[tool].first_layer_temperature : m_filpar[tool].temperature;
        if (interface_layer) {
            int interface_temp = m_filpar[tool].interface_print_temperature;
            // With wait-for-temp-on-wipe-tower the toolchange already blocked for the interface temp.
            if (interface_temp > 0 && interface_temp != base_temp && !m_wait_for_temp_on_wipe_tower)
                writer.set_extruder_temp(interface_temp, true);
            if (m_enable_tower_interface_cooldown_during_tower && interface_temp > 0 && interface_temp != base_temp)
                writer.set_extruder_temp(base_temp, false, {}, m_gcode_flavor != gcfKlipper); // a cooldown back to base isn't timing-critical
            float pre_dist = m_filpar[tool].tower_interface_pre_extrusion_dist;
            float pre_len = m_filpar[tool].tower_interface_pre_extrusion_length;
            if (pre_dist > 0.f && pre_len > 0.f) {
                float target_x = writer.x() + pre_dist;
                target_x = std::max(cleaning_box.ld.x(), std::min(cleaning_box.rd.x(), target_x));
                writer.extrude_explicit(target_x, writer.y(), pre_len, 600.f);
            }
        }
        toolchange_Wipe(writer, cleaning_box, wipe_volume, interface_layer, false, fill_box);     // Wipe the newly loaded filament until the end of the assigned wipe area.
        if (interface_layer) {
            int interface_temp = m_filpar[tool].interface_print_temperature;
            if (!m_enable_tower_interface_cooldown_during_tower && interface_temp > 0 && interface_temp != base_temp)
                writer.set_extruder_temp(base_temp, false, {}, m_gcode_flavor != gcfKlipper); // on Klipper M400 would stall the head over the tower
        }
        writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_End) + "\n");
        ++m_num_tool_changes;
    } else
        toolchange_Unload(writer, cleaning_box, m_filpar[m_current_tool].material, m_filpar[m_current_tool].temperature,
                          m_filpar[m_current_tool].temperature, m_current_tool);

    m_active_tool_change = nullptr;
    m_depth_traversed += wipe_area;

    if (m_set_extruder_trimpot)
        writer.set_extruder_trimpot(550); // Reset the extruder current to a normal value.
    writer.speed_override_restore();
    writer.feedrate(travel_speed() * 60.f)
        .flush_planner_queue()
        .reset_extruder()
        .append("; CP TOOLCHANGE END\n"
                ";------------------\n"
                "\n\n");

    // Ask our writer about how much material was consumed:
    if (m_current_tool < m_used_filament_length.size())
        m_used_filament_length[m_current_tool] += writer.get_and_reset_used_filament_length();

    WipeTower::ToolChangeResult result = construct_tcr(writer, false, old_tool, false, interface_layer);
    result.purge_volume                = wipe_volume;
    return result;
}

WipeTower::ToolChangeResult WipeTower2::tool_change(size_t tool)
{
    // Snapmaker: no final unload on a tower that never changes tools.
    if (is_no_tool_sentinel(tool) && std::none_of(m_plan.begin(), m_plan.end(), [](const WipeTowerInfo &layer) {
            return !layer.tool_changes.empty() || !layer.local_z_tool_changes.empty();
        }))
        return {};

    const WipeTowerInfo::ToolChange *planned_tool_change = nullptr;
    if (!is_no_tool_sentinel(tool)) {
        for (const WipeTowerInfo::ToolChange &entry : m_layer_info->tool_changes) {
            if (entry.old_tool == m_current_tool && entry.new_tool == tool) {
                planned_tool_change = &entry;
                break;
            }
        }
        if (planned_tool_change == nullptr) {
            for (const WipeTowerInfo::ToolChange &entry : m_layer_info->tool_changes) {
                if (entry.new_tool == tool) {
                    planned_tool_change = &entry;
                    break;
                }
            }
        }
        if (planned_tool_change == nullptr) {
            std::ostringstream planned_sequence;
            for (size_t idx = 0; idx < m_layer_info->tool_changes.size(); ++idx) {
                if (idx != 0)
                    planned_sequence << ",";
                planned_sequence << m_layer_info->tool_changes[idx].old_tool << "->" << m_layer_info->tool_changes[idx].new_tool;
            }
            BOOST_LOG_TRIVIAL(error) << "Wipe tower toolchange not found in plan"
                                     << " layer_z=" << (m_layer_info != m_plan.end() ? m_layer_info->z : -1.f)
                                     << " current_tool=" << m_current_tool
                                     << " requested_new_tool=" << tool
                                     << " planned_sequence=[" << planned_sequence.str() << "]";
            return {};
        }
    }

    return emit_planned_tool_change(planned_tool_change);
}

WipeTower::ToolChangeResult WipeTower2::local_z_tool_change(size_t new_tool,
                                                            const WipeTower::box_coordinates& cleaning_box,
                                                            float wipe_volume)
{
    const size_t old_tool = m_current_tool;

    WipeTowerWriter2 writer(m_layer_height, tool_perimeter_width(m_current_tool), m_gcode_flavor, m_filpar, m_enable_arc_fitting, m_printer_model);
    writer.set_extrusion_flow(m_extrusion_flow)
        .set_z(m_z_pos)
        .set_initial_tool(m_current_tool)
        .append(";--------------------\n"
                "; CP TOOLCHANGE START\n");

    writer.comment_with_value(" toolchange #", m_num_tool_changes + 1);
    writer.append(std::string("; material : " + (m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].material : "(NONE)") + " -> " +
                              m_filpar[new_tool].material + "\n")
                      .c_str())
        .append(";--------------------\n");
    writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_Start) + "\n");

    writer.speed_override_backup();
    writer.speed_override(100);
    writer.set_initial_position(cleaning_box.ld, m_wipe_tower_width, m_wipe_tower_depth, 0.f);

    if (m_set_extruder_trimpot)
        writer.set_extruder_trimpot(750);

    const int old_tool_temp = is_first_layer() ? m_filpar[m_current_tool].first_layer_temperature : m_filpar[m_current_tool].temperature;
    const int new_tool_temp = is_first_layer() ? m_filpar[new_tool].first_layer_temperature : m_filpar[new_tool].temperature;

    toolchange_Unload(writer, cleaning_box, m_filpar[m_current_tool].material, old_tool_temp, new_tool_temp, new_tool);
    toolchange_Change(writer, new_tool, m_filpar[new_tool].material, new_tool_temp, true);
    toolchange_Load(writer, cleaning_box);
    writer.travel(writer.x(), writer.y() - m_perimeter_width * m_filpar[m_current_tool].ramming_line_width_multiplicator);
    toolchange_Wipe(writer, cleaning_box, wipe_volume, false);
    writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_End) + "\n");

    ++m_num_tool_changes;

    if (m_set_extruder_trimpot)
        writer.set_extruder_trimpot(550);
    writer.speed_override_restore();
    writer.feedrate(travel_speed() * 60.f)
        .flush_planner_queue()
        .reset_extruder()
        .append("; CP TOOLCHANGE END\n"
                ";------------------\n"
                "\n\n");

    if (m_current_tool < m_used_filament_length.size())
        m_used_filament_length[m_current_tool] += writer.get_and_reset_used_filament_length();

    // toolchange_Change already updated m_current_tool, but be explicit
    // so construct_tcr returns the correct new_tool for the caller.
    m_current_tool = new_tool;

    WipeTower::ToolChangeResult result = construct_tcr(writer, false, old_tool, false);
    result.purge_volume                = wipe_volume;
    return result;
}

// Ram the hot material out of the melt zone, retract the filament into the cooling tubes and let it cool.
void WipeTower2::toolchange_Unload(WipeTowerWriter2&                 writer,
                                   const WipeTower::box_coordinates& cleaning_box,
                                   const std::string&                current_material,
                                   const int                         old_temperature,
                                   const int                         new_temperature,
                                   size_t                            new_tool)
{
    float xl = cleaning_box.ld.x() + 1.f * m_perimeter_width;
    float xr = cleaning_box.rd.x() - 1.f * m_perimeter_width;

    const float line_width = tool_perimeter_width(m_current_tool) *
                             m_filpar[m_current_tool].ramming_line_width_multiplicator; // desired ramming line thickness
    const float y_step = line_width * m_filpar[m_current_tool].ramming_step_multiplicator *
                         m_extra_spacing_ramming; // spacing between lines in mm

    const Vec2f ramming_start_pos = Vec2f(xl, cleaning_box.ld.y() + m_depth_traversed + y_step / 2.f);

    writer.append("; CP TOOLCHANGE UNLOAD\n").change_analyzer_line_width(line_width);

    unsigned i      = 0;       // iterates through ramming_speed
    m_left_to_right = true;    // current direction of ramming
    float remaining = xr - xl; // keeps track of distance to the next turnaround
    float e_done    = 0;       // measures E move done from each segment

    // Do ramming when SEMM and ramming is enabled or when multi tool head when ramming is enabled on the multi tool.
    const bool do_ramming = tool_ramming_enabled(m_current_tool) && xr - xl > float(EPSILON);
    const bool cold_ramming = m_is_mk4mmu3;
    // Snapmaker: the ramming pressure advance (enable_change_pressure_when_wiping) is set on the old
    // tool, still active until toolchange_Change(), and restored after the ram to its filament's value.
    // Firmware-managed pressure advance (< 0) is left alone: there is no known value to restore.
    const float restore_pressure_advance = m_filpar[m_current_tool].pressure_advance;
    const bool  change_pressure          = m_change_pressure && restore_pressure_advance >= 0.f;
    bool        pressure_advance_changed = false;
    // Orca: see set_toolchange() — quantized ram band + wipe restart at the boundary.
    // Snapmaker: read the depth from the active planned toolchange; it is null for
    // Local-Z reserve-slot and priming unloads, which keep the stock behavior.
    const bool boundary_wipe_start = boundary_wipe_start_enabled(m_current_tool);
    float planned_ramming_depth = 0.f;
    if (boundary_wipe_start && m_active_tool_change != nullptr)
        planned_ramming_depth = m_active_tool_change->ramming_depth;

    if (do_ramming) {
        if (boundary_wipe_start)
            // The entry sits at the wall gap on the first wipe row past the reserved
            // ram band; step inward first, then move to the band clear of the wall.
            writer.travel(Vec2f(ramming_start_pos.x(), writer.y()));
        writer.travel(ramming_start_pos); // move to starting position
        if (!m_is_mk4mmu3 && change_pressure) {
            writer.set_linear_advance(m_change_pressure_value);
            pressure_advance_changed = true;
        }

        if (cold_ramming)
            writer.set_extruder_temp(old_temperature - 20);
    } else
        writer.set_position(ramming_start_pos);

    // if the ending point of the ram would end up in mid air, align it with the end of the wipe tower:
    // (with a boundary wipe start the band is quantized to whole rows below, so no phase alignment is needed)
    if (do_ramming && !boundary_wipe_start &&
        (m_layer_info > m_plan.begin() && m_layer_info < m_plan.end() && (m_layer_info - 1 != m_plan.begin() || !m_adhesion))) {
        // this is y of the center of previous sparse infill border
        float sparse_beginning_y = 0.f;
        if (m_current_shape == SHAPE_REVERSED)
            sparse_beginning_y += ((m_layer_info - 1)->depth - (m_layer_info - 1)->toolchanges_depth()) -
                                  ((m_layer_info)->depth - (m_layer_info)->toolchanges_depth());
        else
            sparse_beginning_y += (m_layer_info - 1)->toolchanges_depth() + m_perimeter_width;

        if (m_active_tool_change != nullptr) {
            float ramming_end_y = cumulative_toolchange_depth_before(m_active_tool_change) + m_active_tool_change->ramming_depth;
            ramming_end_y -= (y_step / m_extra_spacing_ramming - line_width) / 2.f; // center of final ramming line

            if ((m_current_shape == SHAPE_REVERSED && ramming_end_y < sparse_beginning_y - 0.5f * m_perimeter_width) ||
                (m_current_shape == SHAPE_NORMAL && ramming_end_y > sparse_beginning_y + 0.5f * m_perimeter_width)) {
                writer.extrude(xl + m_active_tool_change->first_wipe_line - 1.f * line_width, writer.y());
                remaining -= m_active_tool_change->first_wipe_line - 1.f * line_width;
            }
        }
    }

    if (m_is_mk4mmu3) {
        writer.switch_filament_monitoring(false);
        writer.wait(1.5f);
    }

    bool is_over_tower_height = false;
    if (m_plan.size() > 0 && m_num_layer_changes == m_plan.size()) {
        is_over_tower_height = true;
    }

    // now the ramming itself:
    while (do_ramming && i < m_filpar[m_current_tool].ramming_speed.size() && !is_over_tower_height) {
        // The time step is different for SEMM ramming and the MM ramming. See comments in set_extruder() for details.
        const float time_step = m_semm ? 0.25f : m_filpar[m_current_tool].multitool_ramming_time;

        const float x    = volume_to_length(m_filpar[m_current_tool].ramming_speed[i] * time_step, line_width, m_layer_height);
        const float e    = m_filpar[m_current_tool].ramming_speed[i] * time_step / filament_area(); // transform volume per sec to E move;
        const float dist = std::min(x - e_done, remaining);
        const float actual_time = dist / x * time_step;
        writer.ram(writer.x(), writer.x() + (m_left_to_right ? 1.f : -1.f) * dist, 0.f, 0.f, e * (dist / x), dist / (actual_time / 60.f));
        remaining -= dist;

        if (remaining < WT_EPSILON) { // we reached a turning point
            writer.travel(writer.x(), writer.y() + y_step, 7200);
            m_left_to_right = !m_left_to_right;
            remaining       = xr - xl;
        }
        e_done += dist;                // subtract what was actually done
        if (e_done > x - WT_EPSILON) { // current segment finished
            ++i;
            e_done = 0;
        }
    }

    // Orca: quantize the ram band up to the whole reserved rows (BBL quantizes the
    // old-tool purge the same way) so no unprinted void is left between the band and
    // the wipe restarting at the boundary below it.
    if (planned_ramming_depth > 0.f) {
        const int   reserved_rows = std::max(1, int(std::round(planned_ramming_depth / y_step)));
        const float last_row_y    = ramming_start_pos.y() + (reserved_rows - 1) * y_step;
        // Same bead model as the ramming segments above: E per mm of ram line.
        const float e_per_mm      = 1.f / (volume_to_length(1.f, line_width, m_layer_height) * filament_area());
        const float fill_feed     = m_filpar[m_current_tool].ramming_speed.empty() ? 3000.f :
            60.f * volume_to_length(m_filpar[m_current_tool].ramming_speed.back(), line_width, m_layer_height);
        while (true) {
            const float target_x = m_left_to_right ? xr : xl;
            if (std::abs(target_x - writer.x()) > WT_EPSILON)
                writer.ram(writer.x(), target_x, 0.f, 0.f, e_per_mm * std::abs(target_x - writer.x()), fill_feed);
            if (writer.y() + 0.5f * y_step > last_row_y)
                break;
            writer.travel(writer.x(), writer.y() + y_step, 7200);
            m_left_to_right = !m_left_to_right;
        }
    }

    Vec2f end_of_ramming(writer.x(), writer.y());
    writer.change_analyzer_line_width(tool_perimeter_width(m_current_tool)); // so the next lines are not affected by ramming_line_width_multiplier

    // Retraction:
    if (m_enable_filament_ramming)
        writer.append("; Ramming start\n");

    float old_x         = writer.x();
    float turning_point = (!m_left_to_right ? xl : xr);
    if (m_enable_filament_ramming && m_semm && (m_cooling_tube_retraction != 0 || m_cooling_tube_length != 0)) {
        writer.append("; Retract(unload)\n");
        float total_retraction_distance = m_cooling_tube_retraction + m_cooling_tube_length / 2.f -
                                          15.f; // the 15mm is reserved for the first part after ramming
        writer.suppress_preview()
            .retract(15.f, m_filpar[m_current_tool].unloading_speed_start * 60.f) // feedrate 5000mm/min = 83mm/s
            .retract(0.70f * total_retraction_distance, 1.0f * m_filpar[m_current_tool].unloading_speed * 60.f)
            .retract(0.20f * total_retraction_distance, 0.5f * m_filpar[m_current_tool].unloading_speed * 60.f)
            .retract(0.10f * total_retraction_distance, 0.3f * m_filpar[m_current_tool].unloading_speed * 60.f)
            .resume_preview();
    }

    const int& number_of_cooling_moves = m_filpar[m_current_tool].cooling_moves;
    const bool cooling_will_happen     = m_enable_filament_ramming && m_semm && number_of_cooling_moves > 0 && m_cooling_tube_length != 0;
    bool       change_temp_later       = false;

    // Wipe tower should only change temperature with single extruder MM. Otherwise, all temperatures should
    // be already set and there is no need to change anything. Also, the temperature could be changed
    // for wrong extruder.
    if (m_semm) {
        if (new_temperature != 0 &&
            (new_temperature != m_old_temperature || is_first_layer() || cold_ramming)) { // Set the extruder temperature, but don't wait.
            // If the required temperature is the same as last time, don't emit the M104 again (if user adjusted the value, it would be
            // reset) However, always change temperatures on the first layer (this is to avoid issues with priming lines turned off).
            if (cold_ramming && cooling_will_happen)
                change_temp_later = true;
            else
                writer.set_extruder_temp(new_temperature, false);
            m_old_temperature = new_temperature;
        }
    }

    // Cooling:
    if (cooling_will_happen) {
        writer.append("; Cooling\n");
        const float& initial_speed = m_filpar[m_current_tool].cooling_initial_speed;
        const float& final_speed   = m_filpar[m_current_tool].cooling_final_speed;

        float speed_inc = (final_speed - initial_speed) / (2.f * number_of_cooling_moves - 1.f);

        if (m_is_mk4mmu3 && change_pressure) {
            writer.set_linear_advance(m_change_pressure_value);
            pressure_advance_changed = true;
        }

        writer.suppress_preview().travel(writer.x(), writer.y() + y_step);
        old_x                 = writer.x();
        turning_point         = xr - old_x > old_x - xl ? xr : xl;
        float stamping_dist_e = m_filpar[m_current_tool].filament_stamping_distance + m_cooling_tube_length / 2.f;

        for (int i = 0; i < number_of_cooling_moves; ++i) {
            // Stamping - happens after every cooling move except for the last one.
            if (i > 0 && m_filpar[m_current_tool].filament_stamping_distance != 0) {
                // Stamping turning point shall be no farther than 20mm from the current nozzle position:
                float stamping_turning_point = std::clamp(old_x + 20.f * (turning_point - old_x > 0.f ? 1.f : -1.f), xl, xr);

                // Only last 5mm will be done with the fast x travel. The point is to spread possible blobs
                // along the whole wipe tower.
                if (stamping_dist_e > 5) {
                    float cent = writer.x();
                    writer.load_move_x_advanced(stamping_turning_point, (stamping_dist_e - 5),
                                                m_filpar[m_current_tool].filament_stamping_loading_speed, 200);
                    writer.load_move_x_advanced(cent, 5, m_filpar[m_current_tool].filament_stamping_loading_speed, travel_speed());
                    writer.travel(cent, writer.y());
                } else
                    writer.load_move_x_advanced_there_and_back(stamping_turning_point, stamping_dist_e,
                                                               m_filpar[m_current_tool].filament_stamping_loading_speed, travel_speed());

                // Retract while the print head is stationary, so if there is a blob, it is not dragged along.
                writer.retract(stamping_dist_e, m_filpar[m_current_tool].unloading_speed * 60.f);
            }

            if (i == number_of_cooling_moves - 1 && change_temp_later) {
                // If cold_ramming, the temperature change should be done before the last cooling move.
                writer.set_extruder_temp(new_temperature, false);
            }

            float speed = initial_speed + speed_inc * 2 * i;
            writer.load_move_x_advanced(turning_point, m_cooling_tube_length, speed);
            speed += speed_inc;
            writer.load_move_x_advanced(old_x, -m_cooling_tube_length, speed);
        }
    }

    if (m_enable_filament_ramming && m_semm) {
        writer.append("; Cooling park\n");
        // let's wait is necessary:
        writer.wait(m_filpar[m_current_tool].delay);
        // we should be at the beginning of the cooling tube again - let's move to parking position:
        const auto _e = -m_cooling_tube_length / 2.f + m_parking_pos_retraction - m_cooling_tube_retraction;
        if (_e != 0.f)
            writer.retract(_e, 2000);
    }

    if (m_enable_filament_ramming)
        writer.append("; Ramming end\n");
    if (pressure_advance_changed)
        writer.set_linear_advance(restore_pressure_advance);

    // this is to align ramming and future wiping extrusions, so the future y-steps can be uniform from the start:
    // the perimeter_width will later be subtracted, it is there to not load while moving over just extruded material
    Vec2f pos = Vec2f(end_of_ramming.x(),
        end_of_ramming.y() + (y_step / m_extra_spacing_ramming - m_perimeter_width) / 2.f + m_perimeter_width);
    if (planned_ramming_depth > 0.f) {
        // Orca: restart the wipe at the left-edge boundary on a fresh row below the
        // quantized ram band so the entry scrub always runs at the wall gap (BBL keeps
        // CP_TOOLCHANGE_WIPE starting at a box corner the same way). Same lattice
        // formula as the no-ram branch below, offset by the ram band.
        writer.travel(Vec2f(ramming_start_pos.x(),
            cleaning_box.ld.y() + m_depth_traversed +
                wipe_start_offset_after_ram(planned_ramming_depth, new_tool, is_first_layer()) + m_perimeter_width), 2400.f);
        m_left_to_right = true;
    }
    else if (do_ramming)
        writer.travel(pos, 2400.f);
    else {
        // Orca: with no ram printed there is no ramming geometry to align with. Start the
        // first wipe row so the purge row lattice continues across the block boundary
        // (previous box's last row top edge sits at its box top): with the planned depth
        // of rows * dy, the last row's top edge then lands exactly on this box's top and
        // no blank band is left between adjacent purge blocks.
        writer.set_position(Vec2f(end_of_ramming.x(),
            cleaning_box.ld.y() + m_depth_traversed + wipe_start_offset_after_ram(0.f, new_tool, is_first_layer()) + m_perimeter_width));
    }

    // Sync even on Klipper: [change_filament_gcode] and Tn must not run while the unload is still queued.
    writer.resume_preview().append(flush_planner_queue_command(m_gcode_flavor));
}

// Change the tool, set a speed override for soluble and flex materials.
void WipeTower2::toolchange_Change(
	WipeTowerWriter2 &writer,
    const size_t 	new_tool,
    const std::string&  new_material,
    const int       wait_for_temp,
    const bool      wait_beside_tower)
{
    // Ask the writer about how much of the old filament we consumed:
    if (m_current_tool < m_used_filament_length.size())
        m_used_filament_length[m_current_tool] += writer.get_and_reset_used_filament_length();

    // This is where we want to place the custom gcodes. We will use placeholders for this.
    // These will be substituted by the actual gcodes when the gcode is generated.
    //writer.append("[end_filament_gcode]\n");
    // Lift to the layer Z so change_filament_gcode can't hit taller printed parts.
    writer.append("[restore_layer_z_before_toolchange]\n");
    writer.append("[change_filament_gcode]\n");

    // Snapmaker Orca: the Tn is issued above, so the park move and the repositioning travel below
    // move the new tool and run at the travel speed of its slot; m_current_tool names the tool
    // rammed out until the end of this function (travel_speed() reads it).
    const float new_tool_travel_speed = new_tool < m_filpar.size() ? m_filpar[new_tool].travel_speed : travel_speed();

    if (m_is_mk4mmu3)
        writer.switch_filament_monitoring(true);

    const bool wait_for_temp_here = m_wait_for_temp_on_wipe_tower && wait_for_temp > 0;

    // The Tn above was issued without a blocking temperature wait (GCode::set_extruder only raises
    // the target, ahead of the Tn); block here, before the deretraction below, which must not
    // extrude on a cold nozzle. Like the Bambu H2C, park beside the tower for the heat-up so drool lands
    // next to it instead of on its top surface — nearest x side first, then that side clamped
    // toward the bed edge, then the far side, in place if all would leave the bed. Raw
    // pre-rotated moves (see the repositioning move below) keep the writer's tracked position
    // at the tower entry. The tag keeps the
    // interface-temp deduplication pass in append_tcr2 from stripping the M109.
    if (wait_for_temp_here && wait_beside_tower) {
        // The rib wall and the stabilization cone bulge past the nominal width rectangle
        // (widest near the bottom), and the first-layer brim is printed around the wall later
        // in the layer — clear the widest of them, not just the rectangle, so the park point
        // and its drool stay off the tower.
        float min_x = 0.f, max_x = m_wipe_tower_width;
        if (m_wall_type == (int)wtwRib) {
            WipeTower::box_coordinates wt_box(Vec2f(0.f, 0.f), m_wipe_tower_width, m_layer_info->depth + m_perimeter_width);
            const BoundingBox rib_bbox = get_extents(generate_rib_polygon(wt_box)); // the fillet stays within this bbox
            min_x = std::min(min_x, unscaled<float>(rib_bbox.min.x()));
            max_x = std::max(max_x, unscaled<float>(rib_bbox.max.x()));
        } else if (m_wall_type == (int)wtwCone) {
            const double support_scale = get_wipe_tower_cone_base(m_wipe_tower_width, m_wipe_tower_height, m_wipe_tower_depth,
                                                                  m_wipe_tower_cone_angle).second;
            const double z = m_sparse_layers_skipped ? (m_current_height + m_layer_info->height) : m_layer_info->z;
            const double r = std::tan(Geometry::deg2rad(m_wipe_tower_cone_angle / 2.f)) * (m_wipe_tower_height - z);
            const double w = m_layer_info->depth + m_perimeter_width;
            if (r > 0.5 * w + 0.01) { // same guard as generate_support_cone_wall
                const float bulge = float(std::sqrt(r * r - 0.25 * w * w) / support_scale);
                min_x = std::min(min_x, m_wipe_tower_width / 2.f - bulge);
                max_x = std::max(max_x, m_wipe_tower_width / 2.f + bulge);
            }
        }
        if (is_first_layer()) {
            const float brim = m_wipe_tower_brim_width < 0.f ? WipeTower::get_auto_brim_by_height(m_wipe_tower_height) :
                                                               m_wipe_tower_brim_width;
            min_x -= brim;
            max_x += brim;
        }
        constexpr float gap     = 2.f;
        constexpr float min_gap = 0.5f;
        const bool      on_left = writer.x() < m_wipe_tower_width / 2.f;
        const float     near_x  = on_left ? min_x - gap : max_x + gap;
        const float     far_x   = on_left ? max_x + gap : min_x - gap;
        const Eigen::Rotation2Df to_bed(float(Geometry::deg2rad(m_wipe_tower_rotation_angle)));
        auto park_pt_on_bed = [this, &writer, to_bed](float side_x) {
            const Vec2f bed_pt = to_bed * (writer.rotated(Vec2f(side_x, writer.y())) + m_rib_offset) + m_wipe_tower_pos;
            return m_bed_polygon.contains(Point::new_scale(bed_pt.x(), bed_pt.y()));
        };
        float park_x    = near_x;
        bool  have_park = park_pt_on_bed(near_x);
        if (!have_park) {
            // The ideal near point hangs off the bed: pull it back to the bed edge as long
            // as that still clears the tower envelope by min_gap (the BBL tower clamps its
            // stop_pos against the bed the same way in append_tcr). Bisection, because with
            // tower rotation and non-rectangular beds the bed edge is not axis-aligned.
            const float limit_x = on_left ? min_x - min_gap : max_x + min_gap;
            if (park_pt_on_bed(limit_x)) {
                float on = limit_x, off = near_x;
                for (int i = 0; i < 8; ++i) {
                    const float mid = 0.5f * (on + off);
                    if (park_pt_on_bed(mid))
                        on = mid;
                    else
                        off = mid;
                }
                park_x    = on;
                have_park = true;
            }
        }
        if (!have_park && park_pt_on_bed(far_x)) {
            park_x    = far_x;
            have_park = true;
        }
        if (have_park) {
            const Vec2f stop = writer.rotated(Vec2f(park_x, writer.y()));
            writer.feedrate(new_tool_travel_speed * 60.f)
                  .append(std::string("G1 X") + Slic3r::float_to_string_decimal_point(stop.x())
                                     +  " Y"  + Slic3r::float_to_string_decimal_point(stop.y())
                                     + never_skip_tag() + "\n");
        }
        writer.set_extruder_temp(wait_for_temp, true, wait_for_temp_tag());
    }

    // Travel to where we assume we are. Custom toolchange or some special T code handling (parking extruder etc)
    // gcode could have left the extruder somewhere, we cannot just start extruding. We should also inform the
    // postprocessor that we absolutely want to have this in the gcode, even if it thought it is the same as before.
    Vec2f current_pos = writer.pos_rotated();
    writer
        .feedrate(new_tool_travel_speed * 60.f) // see https://github.com/prusa3d/PrusaSlicer/issues/5483
        .append(std::string("G1 X") + Slic3r::float_to_string_decimal_point(current_pos.x()) + " Y" +
            Slic3r::float_to_string_decimal_point(current_pos.y()) + never_skip_tag() + "\n");

    // Priming has no tower to park beside — wait right at the priming line instead.
    if (wait_for_temp_here && !wait_beside_tower)
        writer.set_extruder_temp(wait_for_temp, true, wait_for_temp_tag());

    writer.append("[deretraction_from_wipe_tower_generator]\n");

    // The toolchange Tn command will be inserted later, only in case that the user does
    // not provide a custom toolchange gcode.
    writer.set_tool(new_tool); // This outputs nothing, the writer just needs to know the tool has changed.
                               // writer.append("[filament_start_gcode]\n");

    writer.flush_planner_queue();
    m_current_tool = new_tool;
    // The new toolhead may have a different nozzle, so the extrusion flow must follow the tool change.
    m_extrusion_flow = extrusion_flow(m_layer_height);
}

void WipeTower2::toolchange_Load(WipeTowerWriter2& writer, const WipeTower::box_coordinates& cleaning_box)
{
    if (m_semm && m_enable_filament_ramming && (m_parking_pos_retraction != 0 || m_extra_loading_move != 0)) {
        float xl   = cleaning_box.ld.x() + m_perimeter_width * 0.75f;
        float xr   = cleaning_box.rd.x() - m_perimeter_width * 0.75f;
        float oldx = writer.x(); // the nozzle is in place to do the first wiping moves, we will remember the position

        // Load the filament while moving left / right, so the excess material will not create a blob at a single position.
        float turning_point = (oldx - xl < xr - oldx ? xr : xl);
        float edist         = m_parking_pos_retraction + m_extra_loading_move;

        writer.append("; CP TOOLCHANGE LOAD\n")
            .suppress_preview()
            .load(0.2f * edist, 60.f * m_filpar[m_current_tool].loading_speed_start)
            .load_move_x_advanced(turning_point, 0.7f * edist, m_filpar[m_current_tool].loading_speed) // Fast phase
            .load_move_x_advanced(oldx, 0.1f * edist, 0.1f * m_filpar[m_current_tool].loading_speed)   // Super slow*/

            .travel(oldx, writer.y()) // in case last move was shortened to limit x feedrate
            .resume_preview();

        // Reset the extruder current to the normal value.
        if (m_set_extruder_trimpot)
            writer.set_extruder_trimpot(550);
    }
}

// Wipe the newly loaded filament until the end of the assigned wipe area.
void WipeTower2::toolchange_Wipe(
	WipeTowerWriter2 &writer,
	const WipeTower::box_coordinates  &cleaning_box,
	float wipe_volume,
    bool interface_layer,
    bool priming,
    bool fill_box)
{
    // Increase flow on first layer, slow down print.
    writer.set_extrusion_flow(m_extrusion_flow * (is_first_layer() ? 1.18f : 1.f)).append("; CP TOOLCHANGE WIPE\n");
    const float& xl = cleaning_box.ld.x();
    const float& xr = cleaning_box.rd.x();

    writer.set_extrusion_flow(m_extrusion_flow * m_extra_flow);
    // Purge lines and their row pitch dy use the tool's own width; set_toolchange() plans the depth with the same lattice.
    const float line_width = tool_perimeter_width(m_current_tool) * m_extra_flow;
    writer.change_analyzer_line_width(line_width);

    // Variables x_to_wipe and traversed_x are here to be able to make sure it always wipes at least
    //   the ordered volume, even if it means violating the box. This can later be removed and simply
    // wipe until the end of the assigned area.

    // Snapmaker: convert the purge volume with the tool's own line width (multi-nozzle).
    float x_to_wipe = volume_to_length(wipe_volume, tool_perimeter_width(m_current_tool), m_layer_height) / m_extra_flow;
    float dy = wipe_row_spacing(m_current_tool, is_first_layer()); // Don't use the extra spacing for the first layer, but do use the spacing resulting from increased flow.
    // All the calculations in all other places take the spacing into account for all the layers.

    // If spare layers are excluded->if 1 or less toolchange has been done, it must be sill the first layer, too.So slow down.
    const float target_speed = is_first_layer() || (m_num_tool_changes <= 1 && m_sparse_layers_skipped) ?
                                   first_layer_speed() * 60.f :
                                   std::min(m_wipe_tower_max_purge_speed * 60.f, infill_speed() * 60.f);
    float       wipe_speed   = 0.33f * target_speed;

    // if there is less than 2.5*line_width to the edge, advance straightaway (there is likely a blob anyway)
    if ((m_left_to_right ? xr - writer.x() : writer.x() - xl) < 2.5f * line_width) {
        writer.travel((m_left_to_right ? xr - line_width : xl + line_width), writer.y() + dy);
        m_left_to_right = !m_left_to_right;
    }

    // now the wiping itself:
	for (int i = 0; true; ++i)	{
		if (i!=0) {
            if      (wipe_speed < 0.34f * target_speed) wipe_speed = 0.375f * target_speed;
            else if (wipe_speed < 0.377 * target_speed) wipe_speed = 0.458f * target_speed;
            else if (wipe_speed < 0.46f * target_speed) wipe_speed = 0.875f * target_speed;
            else wipe_speed = std::min(target_speed, wipe_speed + 50.f);
		}

		float traversed_x = writer.x();

        // BBS gap wall: iron the first few mm of the purge, then drag the retracted nozzle
        // back out through the wall gap and scrub it with a dry spiral centred on the entry
        // point so the toolchange start blob is not left on the wall (same sequence as the
        // BBL tower's toolchange_wipe_new; the spiral self-disables when the filament's
        // tower ironing area is 0). WT2's entry gap always sits at the left-edge entry
        // point, so only iron when the purge actually starts there heading right (in-place
        // toolchangers do; SEMM ram/cooling moves leave the nozzle mid-box, far from any gap).
        if (i == 0 && m_use_gap_wall && !interface_layer && !priming && m_left_to_right &&
            writer.x() - xl < 2.5f * line_width) {
            float ironing_length = 3.f;
            if (xr - writer.x() < ironing_length)
                ironing_length = std::max(xr - writer.x(), 0.f);
            const float retract_length = m_filpar[m_current_tool].retract_length;
            const float retract_speed  = m_filpar[m_current_tool].retract_speed * 60.f;
            writer.extrude(writer.x() + ironing_length, writer.y(), wipe_speed);
            writer.retract(retract_length, retract_speed);
            writer.travel(writer.x() - 1.5f * ironing_length, writer.y(), 600.f);
            writer.travel(writer.x() + 0.5f * ironing_length, writer.y(), 240.f);
            const Vec2f iron_end(writer.x() + ironing_length, writer.y());
            writer.spiral_flat_ironing(writer.pos(), m_filpar[m_current_tool].tower_ironing_area, m_perimeter_width, flat_iron_speed);
            writer.travel(iron_end, wipe_speed);
            writer.retract(-retract_length, retract_speed);
        }

		if (m_left_to_right)
            writer.extrude(xr - (i % 4 == 0 ? 0 : 1.5f*line_width), writer.y(), wipe_speed);
		else
            writer.extrude(xl + (i % 4 == 1 ? 0 : 1.5f*line_width), writer.y(), wipe_speed);

        if (writer.y()+float(EPSILON) > cleaning_box.lu.y()-0.5f*line_width)
            break;		// in case next line would not fit

		traversed_x -= writer.x();
        x_to_wipe -= std::abs(traversed_x);
        // Orca: with no ram printed the box was planned as whole wipe rows; fill it
        // completely (quantizing the purge up to the planned rows) so the next block
        // can start right above it without a blank band in between.
        if (!fill_box && x_to_wipe < WT_EPSILON) {
            writer.travel(m_left_to_right ? xl + 1.5f*line_width : xr - 1.5f*line_width, writer.y(), 7200);
			break;
		}
		// stepping to the next line:
        writer.extrude(writer.x() + (i % 4 == 0 ? -1.f : (i % 4 == 1 ? 1.f : 0.f)) * 1.5f*line_width, writer.y() + dy);
		m_left_to_right = !m_left_to_right;
	}

    // We may be going back to the model - wipe the nozzle. If this is followed
    // by finish_layer, this wipe path will be overwritten.
    writer.add_wipe_point(writer.x(), writer.y())
          .add_wipe_point(writer.x(), writer.y() - dy)
          .add_wipe_point(! m_left_to_right ? m_wipe_tower_width : 0.f, writer.y() - dy);

    if (m_layer_info != m_plan.end()) {
        size_t final_tool_on_layer = m_current_tool;
        if (!m_layer_info->tool_changes.empty())
            final_tool_on_layer = m_layer_info->tool_changes.back().new_tool;
        else if (!m_layer_info->local_z_tool_changes.empty())
            final_tool_on_layer = m_layer_info->local_z_tool_changes.back().new_tool;

        if (m_current_tool != final_tool_on_layer)
            m_left_to_right = !m_left_to_right;
    }

    writer.set_extrusion_flow(m_extrusion_flow); // Reset the extrusion flow.
    writer.change_analyzer_line_width(tool_perimeter_width(m_current_tool));
}

WipeTower::ToolChangeResult WipeTower2::finish_layer()
{
    assert(!this->layer_finished());
    m_current_layer_finished = true;

    size_t old_tool = m_current_tool;

    WipeTowerWriter2 writer(m_layer_height, tool_perimeter_width(m_current_tool), m_gcode_flavor, m_filpar, m_enable_arc_fitting, m_printer_model);
    writer.set_extrusion_flow(m_extrusion_flow)
        .set_z(m_z_pos)
        .set_initial_tool(m_current_tool)
        .set_y_shift(m_y_shift - (m_current_shape == SHAPE_REVERSED ? m_layer_info->toolchanges_depth() : 0.f));

    writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_Start) + "\n");

    // Slow down on the 1st layer.
    // If spare layers are excluded -> if 1 or less toolchange has been done, it must be still the first layer, too. So slow down.
    bool  first_layer   = is_first_layer() || (m_num_tool_changes <= 1 && m_sparse_layers_skipped);
    float feedrate      = first_layer ? first_layer_speed() * 60.f : std::min(m_wipe_tower_max_purge_speed * 60.f, infill_speed() * 60.f);
    // Orca: after an interface layer, slow the sparse fill down so it bonds to the interface surface.
    if (m_enable_tower_interface_features && m_prev_layer_had_interface)
        feedrate = std::min(feedrate, 20.f * 60.f);
    // Snapmaker: keep the Local-Z reserve slots out of the sparse fill region.
    float reserve_depth = m_layer_info->local_z_reserve_depth();
    float current_depth = std::max(0.f, m_layer_info->depth - m_layer_info->toolchanges_depth() - reserve_depth);
    float fill_depth    = std::max(0.f, current_depth - m_perimeter_width);
    WipeTower::box_coordinates fill_box(Vec2f(m_perimeter_width, m_layer_info->depth - fill_depth),
                                        m_wipe_tower_width - 2 * m_perimeter_width, fill_depth);

    writer.set_initial_position((m_left_to_right ? fill_box.ru : fill_box.lu), // so there is never a diagonal travel
                                m_wipe_tower_width, m_wipe_tower_depth, m_internal_rotation);

    bool toolchanges_on_layer = m_layer_info->toolchanges_depth() > WT_EPSILON;

    // inner perimeter of the sparse section, if there is space for it:
    if (fill_box.ru.y() - fill_box.rd.y() > m_perimeter_width - WT_EPSILON)
        writer.rectangle(fill_box.ld, fill_box.rd.x() - fill_box.ld.x(), fill_box.ru.y() - fill_box.rd.y(), feedrate);

    // we are in one of the corners, travel to ld along the perimeter:
    if (writer.x() > fill_box.ld.x() + EPSILON)
        writer.travel(fill_box.ld.x(), writer.y());
    if (writer.y() > fill_box.ld.y() + EPSILON)
        writer.travel(writer.x(), fill_box.ld.y());

    // Extrude infill to support the material to be printed above.
    const float dy    = (fill_box.lu.y() - fill_box.ld.y() - m_perimeter_width);
    float       left  = fill_box.lu.x() + 2 * m_perimeter_width;
    float       right = fill_box.ru.x() - 2 * m_perimeter_width;
    if (dy > m_perimeter_width) {
        writer.travel(fill_box.ld + Vec2f(m_perimeter_width * 2, 0.f))
            .append(";--------------------\n"
                    "; CP EMPTY GRID START\n")
            .comment_with_value(" layer #", m_num_layer_changes + 1);

        // Is there a soluble filament wiped/rammed at the next layer?
        // If so, the infill should not be sparse.
        bool solid_infill = m_layer_info + 1 == m_plan.end() ? false : layer_has_soluble_toolchange(*(m_layer_info + 1));
        solid_infill |= first_layer && m_adhesion;

        if (solid_infill) {
            float sparse_factor = 1.5f; // 1=solid, 2=every other line, etc.
            if (first_layer) {          // the infill should touch perimeters
                left -= m_perimeter_width;
                right += m_perimeter_width;
                sparse_factor = 1.f;
            }
            // Snapmaker: the rows are the finishing tool's lines, so their pitch is its width; the widest
            // nozzle's pitch would leave a thin head's first layer sparse.
            float y       = fill_box.ld.y() + m_perimeter_width;
            int   n       = dy / (tool_perimeter_width(m_current_tool) * sparse_factor);
            float spacing = (dy - m_perimeter_width) / (n - 1);
            int   i       = 0;
            for (i = 0; i < n; ++i) {
                writer.extrude(writer.x(), y, feedrate).extrude(i % 2 ? left : right, y);
                y = y + spacing;
            }
            writer.extrude(writer.x(), fill_box.lu.y());
        } else {
            // Extrude an inverse U at the left of the region and the sparse infill.
            writer.extrude(fill_box.lu + Vec2f(m_perimeter_width * 2, 0.f), feedrate);

            const int   n  = 1 + int((right - left) / m_bridging);
            const float dx = (right - left) / n;
            for (int i = 1; i <= n; ++i) {
                float x = left + dx * i;
                writer.travel(x, writer.y());
                writer.extrude(x, i % 2 ? fill_box.rd.y() : fill_box.ru.y());
            }
        }

        writer.append("; CP EMPTY GRID END\n"
                      ";------------------\n\n\n\n\n\n\n");
    }

    // Snapmaker: the brim (and the cone wall infill) is laid by the finishing tool, so the loops
    // sit one of its line widths apart; with the widest nozzle's pitch a 0.2 mm head left gaps.
    const float spacing = tool_perimeter_width(m_current_tool) - m_layer_height * float(1. - M_PI_4);
    feedrate = first_layer ? first_layer_speed() * 60.f : std::min(m_wipe_tower_max_purge_speed * 60.f, perimeter_speed() * 60.f);

    Polygon poly;
    if (m_wall_type == (int) wtwCone) {
        WipeTower::box_coordinates wt_box(Vec2f(0.f, (m_current_shape == SHAPE_REVERSED ? m_layer_info->toolchanges_depth() : 0.f)),
                                          m_wipe_tower_width, m_layer_info->depth + m_perimeter_width);
        // outer contour (always)
        bool infill_cone = first_layer && m_wipe_tower_width > 2 * spacing && m_wipe_tower_depth > 2 * spacing;
        std::vector<Vec2f> skip_points = get_wall_skip_points(m_layer_info - m_plan.begin());
        poly = generate_support_cone_wall(writer, wt_box, feedrate, infill_cone, spacing, skip_points);
    } else {
        WipeTower::box_coordinates wt_box(Vec2f(0.f, 0.f), m_wipe_tower_width, m_layer_info->depth + m_perimeter_width);
        std::vector<Vec2f> skip_points = get_wall_skip_points(m_layer_info - m_plan.begin());
        poly = generate_support_rib_wall(writer, wt_box, feedrate, first_layer, m_wall_type == (int) wtwRib, true, skip_points);
    }

    // Orca: negative brim width means automatic, from the tower height.
    float brim_width = m_wipe_tower_brim_width;
    if (brim_width < 0.f)
        brim_width = WipeTower::get_auto_brim_by_height(m_wipe_tower_height);

    // brim with chamfer (gradual layer-by-layer reduction)
    int loops_num = (brim_width + spacing / 2.f) / spacing;

    // Apply brim logic based on chamfer setting
    if (brim_width > 0) {
        if (first_layer) {
            // First layer: always print full brim (loops_num unchanged)
        } else if (m_prime_tower_brim_chamfer) {
            // Non-first layer + chamfer enabled: apply gradual reduction
            // Calculate distance from first layer with tool changes
            size_t current_idx = m_layer_info - m_plan.begin();
            int    dist_to_1st = (int) current_idx - (int) m_first_layer_idx;

            // Validate m_first_layer_idx to prevent invalid index access
            if (m_first_layer_idx == size_t(-1) || m_first_layer_idx >= m_plan.size()) {
                // Invalid first layer index, don't print brim
                loops_num = 0;
            } else {
            // Stop print chamfer if depth changes
            bool depth_changed = (m_layer_info->depth != m_plan[m_first_layer_idx].depth);
            if (depth_changed) {
                loops_num = 0;
            } else {
                // Limit max chamfer width to configured value
                int chamfer_loops_num = (int) (m_prime_tower_brim_chamfer_max_width / spacing);
                loops_num             = std::min(loops_num, chamfer_loops_num) - dist_to_1st;
                // Ensure loops_num doesn't go negative
                if (loops_num < 0)
                    loops_num = 0;
            }
        }
        } else {
            // Non-first layer + chamfer disabled: don't print brim (revert to original behavior)
            loops_num = 0;
        }
    }

    if (loops_num > 0) {
        writer.append("; WIPE_TOWER_BRIM_START\n");

        for (int i = 0; i < loops_num; ++i) {
            poly   = offset(poly, scale_(spacing)).front();
            m_outer_wall[m_z_pos].push_back(to_polyline(poly));
            int cp = poly.closest_point_index(Point::new_scale(writer.x(), writer.y()));
            writer.travel(unscale(poly.points[cp]).cast<float>());
            for (int j = cp + 1; true; ++j) {
                if (j == int(poly.points.size()))
                    j = 0;
                writer.extrude(unscale(poly.points[j]).cast<float>());
                if (j == cp)
                    break;
            }
        }

        writer.append("; WIPE_TOWER_BRIM_END\n");

        // Save actual brim width only on first layer, to be later passed to the Print
        // object, which will use it for skirt calculation and pass it to GLCanvas for
        // precise preview box (later layers shrink via the chamfer).
        if (first_layer) {
            m_wipe_tower_brim_width_real = loops_num * spacing;
        }
    }

    if (first_layer) {
        // Compute actual first-layer bounding box from the outermost polygon (wall or
        // brim), matching how WipeTower::get_bbx() uses m_outer_wall extents.
        BoundingBox first_layer_box = get_extents(poly);
        m_first_layer_bbx = BoundingBoxf(unscale(first_layer_box.min), unscale(first_layer_box.max));
    }

    // Now prepare future wipe.
    int i = poly.closest_point_index(Point::new_scale(writer.x(), writer.y()));
    writer.add_wipe_point(writer.pos());
    writer.add_wipe_point(unscale(poly.points[i == 0 ? int(poly.points.size()) - 1 : i - 1]).cast<float>());

    writer.append(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_End) + "\n");

    // Ask our writer about how much material was consumed.
    // Skip this in case the layer is sparse and config option to not print sparse layers is enabled.
    // A folded layer prints nothing, so it consumes nothing and adds no height of its own.
    const bool combined_away = m_layer_info != m_plan.end() && m_layer_info->combined_away;
    if ((! m_sparse_layers_skipped || toolchanges_on_layer || first_layer) && ! combined_away) {
        if (m_current_tool < m_used_filament_length.size())
            m_used_filament_length[m_current_tool] += writer.get_and_reset_used_filament_length();
        m_current_height += m_layer_info->height;
    }

    return construct_tcr(writer, false, old_tool, true, false);
}

// Static method to get the radius and x-scaling of the stabilizing cone base.
std::pair<double, double> WipeTower2::get_wipe_tower_cone_base(double width, double height, double depth, double angle_deg)
{
    double R             = std::tan(Geometry::deg2rad(angle_deg / 2.)) * height;
    double fake_width    = 0.66 * width;
    double diag          = std::hypot(fake_width / 2., depth / 2.);
    double support_scale = 1.;
    if (R > diag) {
        double w      = fake_width;
        double sin    = 0.5 * depth / diag;
        double tan    = depth / w;
        double t      = (R - diag) * sin;
        support_scale = (w / 2. + t / tan + t * tan) / (w / 2.);
    }
    return std::make_pair(R, support_scale);
}

Polygon WipeTower2::cone_base_polygon(double width, double depth, double height, double angle_deg)
{
    Polygon box({Point::new_scale(Vec2d(0., 0.)), Point::new_scale(Vec2d(width, 0.)),
                 Point::new_scale(Vec2d(width, depth)), Point::new_scale(Vec2d(0., depth))});
    if (angle_deg <= EPSILON || height <= EPSILON || width <= EPSILON || depth <= EPSILON)
        return box;
    const auto [R, x_scale] = get_wipe_tower_cone_base(width, height, depth, angle_deg);
    if (R <= EPSILON)
        return box;
    const Vec2d center(width / 2., depth / 2.);
    Polygon ellipse;
    for (double alpha = 0.; alpha < 2. * M_PI; alpha += M_PI / 20.)
        ellipse.points.push_back(Point::new_scale(center + R * Vec2d(std::cos(alpha) / x_scale, std::sin(alpha))));
    Polygons u = union_({box, ellipse});
    return u.empty() ? box : u.front();
}

// Static method to extract wipe_volumes[from][to] from the configuration.
// Takes a ConfigBase so the GUI's wipe tower size estimate can pass the plate's
// DynamicPrintConfig directly instead of materializing a full PrintConfig per call.
std::vector<std::vector<float>> WipeTower2::extract_wipe_volumes(const ConfigBase& config)
{
    // flush_volumes_matrix holds one filaments x filaments block per nozzle (written by
    // PresetBundle::update_multi_material_filament_presets), so the filament count is
    // sqrt(size / nozzles). One tower serves every nozzle and the filament to nozzle assignment is
    // only decided later by ToolOrdering, so fold the blocks with std::max: the depth reserved here
    // has to cover the worst nozzle. With a single nozzle the fold has one term.
    const std::vector<double> &raw_matrix      = config.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
    const auto                *nozzle_diameter = config.option<ConfigOptionFloats>("nozzle_diameter");
    size_t       nozzle_nums         = (nozzle_diameter == nullptr || nozzle_diameter->values.empty()) ? 1 : nozzle_diameter->values.size();
    unsigned int number_of_extruders = (unsigned int)(sqrt(raw_matrix.size() / nozzle_nums) + EPSILON);
    if (size_t(number_of_extruders) * number_of_extruders * nozzle_nums != raw_matrix.size()) {
        // Saved for a different nozzle count (older project, or the printer was just switched):
        // fall back to reading the whole option as one block, as this did before.
        nozzle_nums         = 1;
        number_of_extruders = (unsigned int)(sqrt(raw_matrix.size()) + EPSILON);
    }

    // The values shall only be used when SEMM is enabled. The purging for other printers
    // is determined by filament_minimal_purge_on_wipe_tower.
    const bool purge = config.option<ConfigOptionBool>("purge_in_prime_tower")->value
                    && config.option<ConfigOptionBool>("single_extruder_multi_material")->value;

    // Extract purging volumes for each extruder pair, each nozzle's block scaled by its own multiplier:
    std::vector<std::vector<float>> wipe_volumes(number_of_extruders, std::vector<float>(number_of_extruders, 0.f));
    if (purge) {
        const auto *multiplier = config.option<ConfigOptionFloats>("flush_multiplier");
        for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
            const std::vector<double> block = get_flush_volumes_matrix(raw_matrix, nozzle_id, nozzle_nums);
            const double              scale = multiplier->get_at(nozzle_id);
            for (unsigned int i = 0; i<number_of_extruders; ++i)
                for (unsigned int j = 0; j<number_of_extruders; ++j)
                    wipe_volumes[i][j] = std::max<float>(wipe_volumes[i][j], float(block[size_t(i) * number_of_extruders + j]) * scale);
        }
    }

    // Also include filament_minimal_purge_on_wipe_tower. This is needed for the preview.
    // The minimal purge holds one value per filament variant column; without the index (or once the
    // columns were narrowed) the column of a filament is its id.
    const auto *minimal_purge = config.option<ConfigOptionFloats>("filament_minimal_purge_on_wipe_tower");
    const auto *self_index    = config.option<ConfigOptionInts>("filament_self_index");
    const std::vector<int> no_index;
    const std::vector<int> &columns = self_index ? self_index->values : no_index;
    for (unsigned int i = 0; i<number_of_extruders; ++i)
        for (unsigned int j = 0; j<number_of_extruders; ++j)
            wipe_volumes[i][j] = std::max<float>(wipe_volumes[i][j], minimal_purge->get_at(first_filament_variant_column(columns, j)));

    return wipe_volumes;
}

float WipeTower2::estimate_semm_flush_volume(const ConfigBase& config, size_t filaments_cnt)
{
    const std::vector<std::vector<float>> wipe_volumes = extract_wipe_volumes(config);
    if (wipe_volumes.empty()) // an empty flush matrix would make the average below 0/0
        return 0.f;
    float maximum = 0.f;
    for (const std::vector<float> &v : wipe_volumes)
        maximum += *std::max_element(v.begin(), v.end());
    maximum = maximum * filaments_cnt / wipe_volumes.size();

    // Orca: it's overshooting a bit, so let's reduce it a bit
    maximum *= 0.6;
    return maximum;
}

// purge_line_width is what the purging tool extrudes and row_spacing_width its row pitch: the tool's own width for both
// (wipe_row_spacing()); the Local-Z reserve slot, which does not know its tool, passes each tool in turn.
static float get_wipe_depth(float volume, float layer_height, float purge_line_width, float row_spacing_width, float extra_flow, float extra_spacing, float width)
{
    float length_to_extrude = (volume_to_length(volume, purge_line_width, layer_height)) / extra_flow;
    length_to_extrude       = std::max(length_to_extrude, 0.f);

    return (int(length_to_extrude / width) + 1) * row_spacing_width * extra_spacing;
}

WipeTower2::ToolChangeDepth WipeTower2::toolchange_depth(const ToolChangeGeometry &g)
{
    ToolChangeDepth out;
    // The ram uses the OLD tool's own line width and the wipe the NEW tool's; the planned depths
    // must match the widths toolchange_Unload() / toolchange_Wipe() will actually use.
    const float ramming_lw        = g.old_line_width * g.ramming_line_width_multiplicator;
    const float row_width         = g.tower_width - g.widest_line_width - 2.f * ramming_lw;
    out.narrow                    = !(row_width > g.new_line_width);
    const float width             = out.narrow ? g.new_line_width : row_width;
    // toolchange_Unload() rams 1.5 wall lines in from each side.
    const float ram_width         = std::min(width, g.tower_width - 3.f * g.widest_line_width);
    const bool  ramming           = g.ramming && ram_width > float(EPSILON);
    const float length_to_extrude = volume_to_length(g.ramming_volume, ramming_lw, g.layer_height);
    // Orca: ramming depth only when toolchange_Unload() will actually ram, otherwise the unprinted
    // reservation leaves blank bands between the purge boxes.
    const float num_lines = ramming ? std::max(1.0f, std::ceil(length_to_extrude / ram_width)) : 0.f;
    out.ramming_depth     = num_lines * ramming_lw * g.ramming_step_multiplicator * g.extra_spacing_ramming;
    // first_wipe_line rides for free on the last (partially used) ramming row, which is already
    // covered by ramming_depth. Without ramming that row does not exist (and with a boundary wipe
    // start the ram band is quantized to whole rows), so the whole wipe volume needs reserved depth.
    out.first_wipe_line = (ramming && !g.boundary_wipe_start) ?
        -(ram_width * ((length_to_extrude / ram_width) - int(length_to_extrude / ram_width)) - ram_width) : 0.f;
    const float first_wipe_volume = length_to_volume(out.first_wipe_line, g.new_line_width * g.extra_flow, g.layer_height);
    out.wiping_depth = get_wipe_depth(g.wipe_volume - first_wipe_volume, g.layer_height, g.new_line_width, g.new_line_width,
                                      g.extra_flow, g.extra_spacing_wipe, width);
    return out;
}

// Appends a toolchange into m_plan and calculates neccessary depth of the corresponding box
void WipeTower2::plan_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume)
{
    assert(m_plan.empty() || m_plan.back().z <= z_par + WT_EPSILON); // refuses to add a layer below the last one

    if (m_plan.empty() || m_plan.back().z + WT_EPSILON < z_par) { // if we moved to a new layer, we'll add it to m_plan first
        m_plan.push_back(WipeTowerInfo(z_par, layer_height_par));
        m_plan.back().start_tool = int(old_tool);
    }

    if (m_first_layer_idx == size_t(-1) && (!m_sparse_layers_skipped || old_tool != new_tool || m_plan.size() == 1))
        m_first_layer_idx = m_plan.size() - 1;

    if (old_tool == new_tool) // new layer without toolchanges - we are done
        return;

    // this is an actual toolchange - let's calculate depth to reserve on the wipe tower
    const bool first_layer_plan = (m_plan.size() - 1) == m_first_layer_idx;
    m_plan.back().tool_changes.push_back(set_toolchange(old_tool, new_tool, layer_height_par, wipe_volume, first_layer_plan));
}

WipeTower2::WipeTowerInfo::ToolChange WipeTower2::set_toolchange(size_t old_tool, size_t new_tool, float layer_height, float wipe_volume, bool first_layer_plan)
{
    ToolChangeGeometry g;
    g.tower_width                      = m_wipe_tower_width;
    g.widest_line_width                = m_perimeter_width;
    g.layer_height                     = layer_height;
    g.old_line_width                   = tool_perimeter_width(old_tool);
    g.ramming_line_width_multiplicator = m_filpar[old_tool].ramming_line_width_multiplicator;
    g.ramming_step_multiplicator       = m_filpar[old_tool].ramming_step_multiplicator;
    // Orca: For non-SEMM multi-toolhead, ramming_speed contains only flow (not speed), so 0.25f * flow is meaningless.
    // Use the actual multitool_ramming_volume instead.
    g.ramming_volume = m_semm
        ? 0.25f * std::accumulate(m_filpar[old_tool].ramming_speed.begin(), m_filpar[old_tool].ramming_speed.end(), 0.f)
        : m_filpar[old_tool].multitool_ramming_volume;
    g.ramming = tool_ramming_enabled(old_tool);
    // Orca: with the gap wall on a multi-tool printer the ram band is quantized up to
    // the whole reserved rows and the wipe restarts at the left-edge boundary on a
    // fresh row below it (BBL parity: the old-tool purge is whole rows and the wipe
    // always starts at the box corner, where the entry scrub runs).
    g.boundary_wipe_start = boundary_wipe_start_enabled(old_tool);
    g.new_line_width      = tool_perimeter_width(new_tool);
    g.wipe_volume         = wipe_volume;
    g.extra_flow          = m_extra_flow;
    // ORCA: same row pitch as toolchange_Wipe() (wipe_row_spacing(): m_extra_flow on the first layer,
    // else m_extra_spacing_wipe), so reserved depth matches consumed depth and first-layer purge has no gaps.
    g.extra_spacing_wipe    = first_layer_plan ? m_extra_flow : m_extra_spacing_wipe;
    g.extra_spacing_ramming = m_extra_spacing_ramming;

    const ToolChangeDepth d = toolchange_depth(g);
    return WipeTowerInfo::ToolChange(old_tool, new_tool, d.total(), d.ramming_depth, d.first_wipe_line, wipe_volume);
}

void WipeTower2::plan_local_z_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume)
{
    assert(m_plan.empty() || m_plan.back().z <= z_par + WT_EPSILON);

    if (m_plan.empty() || m_plan.back().z + WT_EPSILON < z_par) {
        m_plan.push_back(WipeTowerInfo(z_par, layer_height_par));
        m_plan.back().start_tool = int(old_tool);
    }

    if (m_first_layer_idx == size_t(-1) && (!m_sparse_layers_skipped || old_tool != new_tool || m_plan.size() == 1))
        m_first_layer_idx = m_plan.size() - 1;

    if (old_tool == new_tool)
        return;

    // ramming uses the OLD tool's own line width and the wipe the NEW tool's (see plan_toolchange()).
    float ramming_lw         = tool_perimeter_width(old_tool) * m_filpar[old_tool].ramming_line_width_multiplicator;
    float width             = m_wipe_tower_width - m_perimeter_width - 2 * ramming_lw;
    float ramming_volume    = m_semm
        ? 0.25f * std::accumulate(m_filpar[old_tool].ramming_speed.begin(), m_filpar[old_tool].ramming_speed.end(), 0.f)
        : m_filpar[old_tool].multitool_ramming_volume;
    float length_to_extrude = volume_to_length(ramming_volume, ramming_lw, layer_height_par);
    bool  has_ramming       = m_enable_filament_ramming || m_filpar[old_tool].multitool_ramming;
    float num_lines         = has_ramming ? std::max(1.0f, std::ceil(length_to_extrude / width)) : 0.f;
    float ramming_depth     = num_lines * ramming_lw * m_filpar[old_tool].ramming_step_multiplicator *
                              m_extra_spacing_ramming;
    float first_wipe_line   = -(width * ((length_to_extrude / width) - int(length_to_extrude / width)) - width);

    float first_wipe_volume = length_to_volume(first_wipe_line, tool_perimeter_width(new_tool) * m_extra_flow, layer_height_par);
    float wiping_depth      = get_wipe_depth(wipe_volume - first_wipe_volume, layer_height_par, tool_perimeter_width(new_tool),
                                             tool_perimeter_width(new_tool), m_extra_flow, m_extra_spacing_wipe, width);

    m_plan.back().local_z_tool_changes.push_back(
        WipeTowerInfo::ToolChange(old_tool, new_tool, ramming_depth + wiping_depth, ramming_depth, first_wipe_line, wipe_volume));
}

void WipeTower2::plan_local_z_reserve(float z_par, float layer_height_par, size_t reserve_slot_count, float wipe_volume)
{
    if (reserve_slot_count == 0)
        return;

    assert(m_plan.empty() || m_plan.back().z <= z_par + WT_EPSILON);

    if (m_plan.empty() || m_plan.back().z + WT_EPSILON < z_par)
        m_plan.push_back(WipeTowerInfo(z_par, layer_height_par));

    const float mini_wipe_depth = m_local_z_wipe_tower_purge_lines * m_perimeter_width * m_extra_spacing_wipe;
    const float wipe_width      = std::max(0.f, m_wipe_tower_width - 3.f * m_perimeter_width);
    // The reserving slot does not know which tool will purge into it; reserve the deepest wipe any
    // tool needs, each with its own line width and row pitch (see toolchange_Wipe()).
    float wiping_depth = 0.f;
    if (wipe_width > WT_EPSILON) {
        wiping_depth = get_wipe_depth(std::max(0.f, wipe_volume), layer_height_par, m_perimeter_width, m_perimeter_width,
                                      m_extra_flow, m_extra_spacing_wipe, wipe_width);
        for (const FilamentParameters& filament : m_filpar)
            if (filament.perimeter_width > 0.f)
                wiping_depth = std::max(wiping_depth, get_wipe_depth(std::max(0.f, wipe_volume), layer_height_par, filament.perimeter_width,
                                                                     filament.perimeter_width, m_extra_flow, m_extra_spacing_wipe, wipe_width));
    }

    float max_ramming_depth = 0.f;
    if (wipe_width > WT_EPSILON) {
        for (const FilamentParameters& filament : m_filpar) {
            const bool do_ramming = (m_semm && m_enable_filament_ramming) || filament.multitool_ramming;
            if (!do_ramming || filament.ramming_speed.empty())
                continue;

            // Each tool rams with its own line width (see toolchange_Unload()).
            const float tool_width = filament.perimeter_width > 0.f ? filament.perimeter_width : m_perimeter_width;
            const float line_width = tool_width * filament.ramming_line_width_multiplicator;
            const float line_step =
                (tool_width * filament.ramming_line_width_multiplicator * filament.ramming_step_multiplicator) *
                m_extra_spacing_ramming;
            if (line_width <= WT_EPSILON || line_step <= WT_EPSILON)
                continue;

            const float ramming_volume = m_semm
                ? 0.25f * std::accumulate(filament.ramming_speed.begin(), filament.ramming_speed.end(), 0.f)
                : filament.multitool_ramming_volume;
            const float length_to_extrude = volume_to_length(ramming_volume, line_width, layer_height_par);
            const float ramming_depth =
                (std::max(1.0f, std::ceil(length_to_extrude / wipe_width)) * line_step);
            max_ramming_depth = std::max(max_ramming_depth, ramming_depth);
        }
    }

    const float full_toolchange_depth = max_ramming_depth + wiping_depth;
    const float slot_depth =
        std::max(2.5f * m_perimeter_width, std::max(mini_wipe_depth + m_perimeter_width, full_toolchange_depth + m_perimeter_width));

    WipeTowerInfo &layer = m_plan.back();
    layer.local_z_reserve_slot_depth = std::max(layer.local_z_reserve_slot_depth, slot_depth);
    layer.local_z_reserve_slot_count += reserve_slot_count;
}

void WipeTower2::plan_tower()
{
    // Calculate m_wipe_tower_depth (maximum depth for all the layers) and propagate depths downwards
    m_wipe_tower_depth = 0.f;
    for (auto& layer : m_plan)
        layer.depth = 0.f;
    m_wipe_tower_height = m_plan.empty() ? 0.f : m_plan.back().z;
    m_current_height    = 0.f;

    for (int layer_index = int(m_plan.size()) - 1; layer_index >= 0; --layer_index) {
        float this_layer_depth    = std::max(m_plan[layer_index].depth, m_plan[layer_index].planned_depth());
        m_plan[layer_index].depth = this_layer_depth;

        if (this_layer_depth > m_wipe_tower_depth - m_perimeter_width)
            m_wipe_tower_depth = this_layer_depth + m_perimeter_width;

        for (int i = layer_index - 1; i >= 0; i--) {
            if (m_plan[i].depth - this_layer_depth < 2 * m_perimeter_width)
                m_plan[i].depth = this_layer_depth;
        }
    }
}

void WipeTower2::save_on_last_wipe()
{
    for (m_layer_info = m_plan.begin(); m_layer_info < m_plan.end(); ++m_layer_info) {
        set_layer(m_layer_info->z, m_layer_info->height, 0, m_layer_info->z == m_plan.front().z, m_layer_info->z == m_plan.back().z);
        if (m_layer_info->tool_changes.size() == 0) // we have no way to save anything on an empty layer
            continue;

        // Which toolchange will finish_layer extrusions be subtracted from?
        int idx = first_toolchange_to_nonsoluble_nonsupport(m_layer_info->tool_changes);

        if (idx == -1) {
            // In this case, finish_layer will be called at the very beginning.
            finish_layer().total_extrusion_length_in_plane();
        }

        const float width = m_wipe_tower_width - 3 * m_perimeter_width; // width we draw into
        auto recompute_toolchange = [this, width](WipeTowerInfo::ToolChange& toolchange, float volume_to_save) {
            float volume_left_to_wipe = std::max(m_filpar[toolchange.new_tool].filament_minimal_purge_on_wipe_tower,
                                                 toolchange.wipe_volume_total - volume_to_save);
            // Snapmaker: the wipe is extruded by the new tool with its own line width.
            float volume_we_need_depth_for = std::max(0.f, volume_left_to_wipe - length_to_volume(toolchange.first_wipe_line,
                                                                                                  tool_perimeter_width(toolchange.new_tool) * m_extra_flow,
                                                                                                  m_layer_info->height));

            // ORCA: Keep wipe-depth planning consistent with toolchange_Wipe().
            // ORCA: On the first layer, toolchange_Wipe() advances purge rows using
            // ORCA: m_extra_flow * m_perimeter_width, while later layers use
            // ORCA: m_extra_spacing_wipe * m_perimeter_width.
            // ORCA: float dy = (is_first_layer() ? m_extra_flow : m_extra_spacing_wipe) * m_perimeter_width;
            // ORCA: Use the same spacing here so reserved depth matches consumed depth
            // ORCA: and first-layer purge segments do not leave visible gaps.
            const bool first_layer_plan = size_t(m_layer_info - m_plan.begin()) == m_first_layer_idx;
            const float planning_spacing = first_layer_plan ? m_extra_flow : m_extra_spacing_wipe;

            float depth_to_wipe = get_wipe_depth(volume_we_need_depth_for, m_layer_info->height,
                                                 tool_perimeter_width(toolchange.new_tool), tool_perimeter_width(toolchange.new_tool),
                                                 m_extra_flow, planning_spacing, width);

            toolchange.required_depth = toolchange.ramming_depth + depth_to_wipe;
            toolchange.wipe_volume = volume_left_to_wipe;
        };

        for (int i = 0; i < int(m_layer_info->tool_changes.size()); ++i) {
            auto& toolchange = m_layer_info->tool_changes[i];
            emit_planned_tool_change(&toolchange);

            if (i == idx) {
                // ORCA: the finish layer is extruded by the new tool with its own line width.
                recompute_toolchange(toolchange, length_to_volume(finish_layer().total_extrusion_length_in_plane(),
                                                                  tool_perimeter_width(toolchange.new_tool),
                                                                  m_layer_info->height));
            } else if (toolchange.wipe_volume < m_filpar[toolchange.new_tool].filament_minimal_purge_on_wipe_tower) {
                // Keep filament_minimal_purge_on_wipe_tower enforced for toolchanges that get
                // no finish-layer saving, e.g. a support/soluble filament skipped as the
                // finish filament above. Recomputing only when the clamp binds leaves all
                // other toolchanges with their planned values bit-for-bit.
                recompute_toolchange(toolchange, 0.f);
            }
        }
    }
}

// Return the index of the toolchange whose new filament should print the layer's
// finish extrusions (sparse infill + wall + brim), or -1 to print them with the
// layer's incoming filament before any toolchange happens.
// Like WipeTower::first_toolchange_to_nonsoluble_nonsupport(): support and soluble
// filaments bond poorly to the material printed on top of them, so they must not
// print the tower's shell when another filament is available on the layer.
int WipeTower2::first_toolchange_to_nonsoluble_nonsupport(
        const std::vector<WipeTowerInfo::ToolChange>& tool_changes) const
{
    if (tool_changes.empty())
        return -1;

    // If a specific wipe tower filament is forced, use it to decide where to finish the layer.
    if (m_wipe_tower_filament > 0) {
        for (size_t idx = 0; idx < tool_changes.size(); ++idx) {
            if (!m_filpar[tool_changes[idx].new_tool].is_soluble)
                return idx;
        }
        return -1;
    }

    auto is_wall_filament = [this](size_t tool) {
        return !m_filpar[tool].is_soluble && !m_filpar[tool].is_support;
    };
    for (size_t idx = 0; idx < tool_changes.size(); ++idx)
        if (is_wall_filament(tool_changes[idx].new_tool))
            return idx;
    if (is_wall_filament(tool_changes.front().old_tool))
        return -1;
    // Only support/soluble filaments on this layer: keep the first toolchange so the
    // finish-layer saving and the minimal-purge clamp still apply to it (Orca depth
    // and wipe volume accounting, see save_on_last_wipe()).
    return 0;
}

bool WipeTower2::layer_has_soluble_toolchange(const WipeTowerInfo &layer) const
{
    auto has_soluble = [this](const std::vector<WipeTowerInfo::ToolChange> &tool_changes) {
        return std::any_of(tool_changes.begin(), tool_changes.end(), [this](const WipeTowerInfo::ToolChange &toolchange) {
            return m_filpar[toolchange.new_tool].is_soluble || m_filpar[toolchange.old_tool].is_soluble;
        });
    };

    return has_soluble(layer.local_z_tool_changes) || has_soluble(layer.tool_changes);
}

float WipeTower2::cumulative_toolchange_depth_before(const WipeTowerInfo::ToolChange *tool_change) const
{
    if (tool_change == nullptr || m_layer_info == m_plan.end())
        return 0.f;

    float depth = 0.f;
    for (const WipeTowerInfo::ToolChange &entry : m_layer_info->local_z_tool_changes) {
        if (&entry == tool_change)
            return depth;
        depth += entry.required_depth;
    }
    for (const WipeTowerInfo::ToolChange &entry : m_layer_info->tool_changes) {
        if (&entry == tool_change)
            return depth;
        depth += entry.required_depth;
    }

    return depth;
}

static WipeTower::ToolChangeResult merge_tcr(WipeTower::ToolChangeResult& first, WipeTower::ToolChangeResult& second)
{
    assert(first.new_tool == second.initial_tool);
    WipeTower::ToolChangeResult out = first;
    out.is_contact = first.is_contact || second.is_contact;
    if ((first.end_pos - second.start_pos).norm() > float(EPSILON))
        out.gcode += "G1 X" + Slic3r::float_to_string_decimal_point(second.start_pos.x(), 3) + " Y" +
                     Slic3r::float_to_string_decimal_point(second.start_pos.y(), 3) + " F7200\n";
    out.gcode += second.gcode;
    out.extrusions.insert(out.extrusions.end(), second.extrusions.begin(), second.extrusions.end());
    out.end_pos      = second.end_pos;
    out.wipe_path    = second.wipe_path;
    out.initial_tool = first.initial_tool;
    out.new_tool     = second.new_tool;
    // The merged result keeps the toolchange's own entry position (the second part when the
    // finish layer is printed first) and the purge volume of both parts.
    if (first.is_finish_first && !second.is_finish_first)
        out.tool_change_start_pos = second.tool_change_start_pos;
    out.purge_volume += second.purge_volume;
    return out;
}

// Precompute, for every plan layer, the wall openings ("skip points") at each toolchange's
// entry position, like WipeTower::get_all_wall_skip_points(). toolchange_entry_pos()
// reproduces from the finalized plan where tool_change() will start, so each gap coincides
// with the entry travel's target (tcr.start_pos, pre-rotation frame). BBL parity: the gap
// sits at the CP_TOOLCHANGE_WIPE start row, never at the ram band.
void WipeTower2::compute_wall_skip_points()
{
    m_wall_skip_points.assign(m_plan.size(), std::vector<Vec2f>());
    for (size_t layer_id = 0; layer_id < m_plan.size(); ++layer_id) {
        float depth_traversed = 0.f;
        for (const auto& toolchange : m_plan[layer_id].tool_changes) {
            m_wall_skip_points[layer_id].emplace_back(
                toolchange_entry_pos(depth_traversed, toolchange.ramming_depth, toolchange.new_tool, layer_id == m_first_layer_idx));
            depth_traversed += toolchange.required_depth;
        }
    }
}

// Return pre-computed gap points for a given layer, with bounds check.
std::vector<Vec2f> WipeTower2::get_wall_skip_points(size_t layer_id)
{
    if (layer_id < m_wall_skip_points.size())
        return m_wall_skip_points[layer_id];
    return {};
}
// Processes vector m_plan and calls respective functions to generate G-code for the wipe tower.
// Normal per-layer toolchanges are appended into "result", while Local-Z phase-b toolchanges are
// emitted into "local_z_result" so G-code can consume them before the nominal layer loop.
void WipeTower2::generate(std::vector<std::vector<WipeTower::ToolChangeResult>>& result,
                          std::vector<std::vector<WipeTower::ToolChangeResult>>& local_z_result)
{
    if (m_plan.empty())
        return;

    // Before planning: the layer heights this rewrites feed the extrusion flow of every later pass.
    // Local-Z toolchanges and reserve slots purge at their own z, so a plan holding any stays uncombined.
    const bool plan_has_local_z = std::any_of(m_plan.begin(), m_plan.end(), [](const WipeTowerInfo &layer) {
        return !layer.local_z_tool_changes.empty() || layer.local_z_reserve_slot_count > 0;
    });
    if (m_sparse_layers_combined && !plan_has_local_z)
        combine_sparse_wipe_tower_plan(m_plan, m_filpar, m_first_layer_idx, m_current_tool);

    plan_tower();

    if (m_wall_type == (int)wtwRib) {
        // Rib wall: force a square tower like WipeTower::plan_tower_new(), ignoring the
        // configured prime_tower_width (the GUI greys it out in rib mode). The planned depths
        // already include the extra-spacing factors, so sqrt(depth * width) preserves the
        // purge area. Replan every toolchange for the new width, then re-derive the depths.
        float max_depth = 0.f;
        bool  rams      = false;
        for (const auto& current_plan : m_plan) {
            max_depth = std::max(max_depth, current_plan.depth);
            for (const auto& toolchange : current_plan.tool_changes)
                rams = rams || tool_ramming_enabled(toolchange.old_tool);
            for (const auto& toolchange : current_plan.local_z_tool_changes)
                rams = rams || tool_ramming_enabled(toolchange.old_tool);
        }
        if (max_depth > EPSILON) {
            m_wipe_tower_width = align_ceil(std::sqrt(max_depth * m_wipe_tower_width), m_perimeter_width);
            // toolchange_Unload() rams 1.5 wall lines in from each side; keep one line between them.
            if (rams)
                m_wipe_tower_width = std::max(m_wipe_tower_width, 4.f * m_perimeter_width);
            for (size_t idx = 0; idx < m_plan.size(); ++idx) {
                for (auto& toolchange : m_plan[idx].tool_changes)
                    toolchange = set_toolchange(toolchange.old_tool, toolchange.new_tool,
                                                m_plan[idx].height, toolchange.wipe_volume,
                                                idx == m_first_layer_idx);
                // Snapmaker: the Local-Z phase-b toolchanges purge into the same tower, so
                // their reserved depths must follow the new width as well.
                for (auto& toolchange : m_plan[idx].local_z_tool_changes)
                    toolchange = set_toolchange(toolchange.old_tool, toolchange.new_tool,
                                                m_plan[idx].height, toolchange.wipe_volume,
                                                idx == m_first_layer_idx);
            }
            plan_tower();
        }

        // Like WipeTower::plan_tower_new(): extend the ribs instead of the tower when the
        // tower is smaller than the height-based stability minimum.
        const float min_depth = WipeTower::get_limit_depth_by_height(m_wipe_tower_height);
        if (m_wipe_tower_depth + EPSILON < min_depth)
            m_rib_length = std::max(m_rib_length, min_depth * (float)std::sqrt(2.f));
    }

    const float diagonal = std::sqrt(m_wipe_tower_depth * m_wipe_tower_depth + m_wipe_tower_width * m_wipe_tower_width);
    m_rib_length = std::max(m_rib_length, diagonal);
    m_rib_length += m_extra_rib_length;
    m_rib_length = std::max(diagonal, m_rib_length); // a negative extra length must not shrink the ribs below the diagonal
    m_rib_width  = std::min(m_rib_width, std::min(m_wipe_tower_depth, m_wipe_tower_width) /
                                             2.f); // Ensure that the rib wall of the wipetower are attached to the infill.

    if (m_use_gap_wall)
        compute_wall_skip_points();

    m_layer_info = m_plan.begin();
    m_current_height = 0.f;

    // Start with the tool loaded at the first planned layer; fall back to the first
    // actual toolchange on the tower for plans that did not record it.
    bool start_tool_known = false;
    for (const auto& layer : m_plan)
        if (layer.start_tool >= 0) {
            m_current_tool   = size_t(layer.start_tool);
            start_tool_known = true;
            break;
        }
    if (!start_tool_known)
        for (const auto& layer : m_plan) {
            if (!layer.local_z_tool_changes.empty()) {
                m_current_tool = layer.local_z_tool_changes.front().old_tool;
                break;
            }
            if (!layer.tool_changes.empty()) {
                m_current_tool = layer.tool_changes.front().old_tool;
                break;
            }
        }

    m_used_filament_length.assign(m_used_filament_length.size(), 0.f); // reset used filament stats
    assert(m_used_filament_length_until_layer.empty());
    m_used_filament_length_until_layer.emplace_back(0.f, m_used_filament_length);

    m_old_temperature = -1; // reset last temperature written in the gcode

    for (const WipeTower2::WipeTowerInfo& layer : m_plan) {
        std::vector<WipeTower::ToolChangeResult> layer_result;
        std::vector<WipeTower::ToolChangeResult> local_z_layer_result;
        BOOST_LOG_TRIVIAL(debug) << "Wipe tower layer plan"
                                 << " z=" << layer.z
                                 << " height=" << layer.height
                                 << " nominal_toolchanges=" << layer.tool_changes.size()
                                 << " local_z_toolchanges=" << layer.local_z_tool_changes.size()
                                 << " reserve_slots=" << layer.local_z_reserve_slot_count
                                 << " planned_depth=" << layer.planned_depth();
        set_layer(layer.z, layer.height, 0, false /*layer.z == m_plan.front().z*/, layer.z == m_plan.back().z);
        m_internal_rotation += 180.f;
        // Re-sync to the tool actually loaded at this layer: a filament change may have
        // happened off the tower since the previous layer.
        if (layer.start_tool >= 0 && size_t(layer.start_tool) != m_current_tool)
            m_current_tool = size_t(layer.start_tool);

        if (m_layer_info->depth < m_wipe_tower_depth - m_perimeter_width)
            m_y_shift = (m_wipe_tower_depth - m_layer_info->depth - m_perimeter_width) / 2.f;

        int idx = first_toolchange_to_nonsoluble_nonsupport(layer.tool_changes);
        WipeTower::ToolChangeResult finish_layer_tcr;

        for (const WipeTowerInfo::ToolChange &toolchange : layer.local_z_tool_changes)
            local_z_layer_result.emplace_back(emit_planned_tool_change(&toolchange));

        if (idx == -1) {
            // If there is no nominal-layer toolchange switching to non-soluble,
            // finish_layer still runs after any Local-Z toolchanges already planned
            // onto this tower layer.
            finish_layer_tcr = finish_layer();
        }

        for (int i = 0; i < int(layer.tool_changes.size()); ++i) {
            layer_result.emplace_back(emit_planned_tool_change(&layer.tool_changes[i]));
            if (i == idx) // finish_layer will be called after this toolchange
                finish_layer_tcr = finish_layer();
        }

        if (layer_result.empty()) {
            // there is nothing to merge finish_layer with
            layer_result.emplace_back(std::move(finish_layer_tcr));
        } else {
            if (idx == -1) {
                layer_result[0]              = merge_tcr(finish_layer_tcr, layer_result[0]);
                layer_result[0].force_travel = true;
            } else
                layer_result[idx] = merge_tcr(layer_result[idx], finish_layer_tcr);
        }

        if (layer.combined_away)
            for (WipeTower::ToolChangeResult &tcr : layer_result)
                tcr.combined_away = true;

        result.emplace_back(std::move(layer_result));
        local_z_result.emplace_back(std::move(local_z_layer_result));

        if (m_used_filament_length_until_layer.empty() || m_used_filament_length_until_layer.back().first != layer.z)
            m_used_filament_length_until_layer.emplace_back();
        m_used_filament_length_until_layer.back() = std::make_pair(layer.z, m_used_filament_length);
    }
}

std::vector<std::pair<float, float>> WipeTower2::get_z_and_depth_pairs() const
{
    std::vector<std::pair<float, float>> out = {{0.f, m_wipe_tower_depth}};
    for (const WipeTowerInfo& wti : m_plan) {
        assert(wti.depth < wti.depth + WT_EPSILON);
        if (wti.depth < out.back().second - WT_EPSILON)
            out.emplace_back(wti.z, wti.depth);
    }
    if (out.back().first < m_wipe_tower_height - WT_EPSILON)
        out.emplace_back(m_wipe_tower_height, 0.f);
    return out;
}

static Vec2f rotate_local_z_reserve_point(const Vec2f& pt, float tower_width, float tower_depth, float y_shift, float internal_angle_deg)
{
    Vec2f shifted = pt;
    shifted.x() -= tower_width / 2.f;
    shifted.y() += y_shift - tower_depth / 2.f;
    const double angle = internal_angle_deg * double(M_PI / 180.);
    const double c     = std::cos(angle);
    const double s     = std::sin(angle);
    return Vec2f(float(shifted.x() * c - shifted.y() * s) + tower_width / 2.f,
                 float(shifted.x() * s + shifted.y() * c) + tower_depth / 2.f);
}

std::vector<std::vector<WipeTower::box_coordinates>> WipeTower2::get_local_z_reserve_boxes() const
{
    std::vector<std::vector<WipeTower::box_coordinates>> out;
    out.reserve(m_plan.size());

    for (size_t layer_idx = 0; layer_idx < m_plan.size(); ++layer_idx) {
        const WipeTowerInfo& layer = m_plan[layer_idx];
        std::vector<WipeTower::box_coordinates> layer_boxes;
        layer_boxes.reserve(layer.local_z_reserve_slot_count);

        if (layer.local_z_reserve_slot_count > 0 && layer.local_z_reserve_slot_depth > WT_EPSILON) {
            const float y_shift = layer.depth < m_wipe_tower_depth - m_perimeter_width ?
                (m_wipe_tower_depth - layer.depth - m_perimeter_width) / 2.f : 0.f;
            const float internal_angle = (layer_idx % 2 == 0) ? 180.f : 0.f;

            for (size_t slot_idx = 0; slot_idx < layer.local_z_reserve_slot_count; ++slot_idx) {
                const float slot_start = layer.toolchanges_depth() + float(slot_idx) * layer.local_z_reserve_slot_depth;
                const float width      = std::max(0.f, m_wipe_tower_width - 2.f * m_perimeter_width);
                const float height     = std::max(0.f, layer.local_z_reserve_slot_depth - m_perimeter_width);
                if (width <= WT_EPSILON || height <= WT_EPSILON)
                    continue;

                const Vec2f ld_unrotated(m_perimeter_width, slot_start + m_perimeter_width);
                const Vec2f rd_unrotated = ld_unrotated + Vec2f(width, 0.f);
                const Vec2f ru_unrotated = ld_unrotated + Vec2f(width, height);
                const Vec2f lu_unrotated = ld_unrotated + Vec2f(0.f, height);

                const Vec2f ld = rotate_local_z_reserve_point(ld_unrotated, m_wipe_tower_width, m_wipe_tower_depth, y_shift, internal_angle);
                const Vec2f rd = rotate_local_z_reserve_point(rd_unrotated, m_wipe_tower_width, m_wipe_tower_depth, y_shift, internal_angle);
                const Vec2f ru = rotate_local_z_reserve_point(ru_unrotated, m_wipe_tower_width, m_wipe_tower_depth, y_shift, internal_angle);
                const Vec2f lu = rotate_local_z_reserve_point(lu_unrotated, m_wipe_tower_width, m_wipe_tower_depth, y_shift, internal_angle);

                const float min_x = std::min({ld.x(), rd.x(), ru.x(), lu.x()});
                const float max_x = std::max({ld.x(), rd.x(), ru.x(), lu.x()});
                const float min_y = std::min({ld.y(), rd.y(), ru.y(), lu.y()});
                const float max_y = std::max({ld.y(), rd.y(), ru.y(), lu.y()});
                layer_boxes.emplace_back(Vec2f(min_x, min_y), max_x - min_x, max_y - min_y);
            }
        }

        out.emplace_back(std::move(layer_boxes));
    }

    return out;
}

Polygon WipeTower2::generate_rib_polygon(const WipeTower::box_coordinates& wt_box)
{
    auto get_current_layer_rib_len = [](float cur_height, float max_height, float max_len) -> float {
        return std::abs(max_height - cur_height) / max_height * max_len;
    };
    coord_t diagonal_width = scaled(m_rib_width) / 2;
    float   a = this->m_wipe_tower_width, b = this->m_wipe_tower_depth;
    Line    line_1(Point::new_scale(Vec2f{0, 0}), Point::new_scale(Vec2f{a, b}));
    Line    line_2(Point::new_scale(Vec2f{a, 0}), Point::new_scale(Vec2f{0, b}));
    float   diagonal_extra_length = std::max(0.f, m_rib_length - (float) unscaled(line_1.length())) / 2.f;
    diagonal_extra_length         = scaled(get_current_layer_rib_len(this->m_z_pos, this->m_wipe_tower_height, diagonal_extra_length));
    Point y_shift{0, scaled(this->m_y_shift)};

    line_1.extend(double(diagonal_extra_length));
    line_2.extend(double(diagonal_extra_length));
    line_1.translate(-y_shift);
    line_2.translate(-y_shift);

    Polygon poly_1 = generate_rectange(line_1, diagonal_width);
    Polygon poly_2 = generate_rectange(line_2, diagonal_width);
    Polygon poly;
    poly.points.push_back(Point::new_scale(wt_box.ld));
    poly.points.push_back(Point::new_scale(wt_box.rd));
    poly.points.push_back(Point::new_scale(wt_box.ru));
    poly.points.push_back(Point::new_scale(wt_box.lu));

    Polygons p_1_2 = union_({poly_1, poly_2, poly});
    // Polygon            res_poly = p_1_2.front();
    // for (auto &p : res_poly.points) res.push_back(unscale(p).cast<float>());
    /*if (p_1_2.front().points.size() != 16)
        std::cout << "error " << std::endl;*/
    return p_1_2.front();
}

Polygon WipeTower2::generate_support_rib_wall(WipeTowerWriter2&                 writer,
                                              const WipeTower::box_coordinates& wt_box,
                                              double                            feedrate,
                                              bool                              first_layer,
                                              bool                              rib_wall,
                                              bool                              extrude_perimeter,
                                              const std::vector<Vec2f>&         skip_points)
{
    float     retract_length = m_filpar[m_current_tool].retract_length;
    float     retract_speed  = m_filpar[m_current_tool].retract_speed * 60;
    Polygon   wall_polygon   = rib_wall ? generate_rib_polygon(wt_box) : generate_rectange_polygon(wt_box.ld, wt_box.ru);
    Polylines result_wall;
    Polygon   insert_skip_polygon;
    if (m_used_fillet) {
        if (!rib_wall && m_y_shift > EPSILON) // do nothing because the fillet will cause it to be suspended.
        {
        } else {
            wall_polygon           = rib_wall ? rounding_polygon(wall_polygon) : wall_polygon; // rectangle_wall do nothing
            Polygon wt_box_polygon = generate_rectange_polygon(wt_box.ld, wt_box.ru);
            wall_polygon           = union_({wall_polygon, wt_box_polygon}).front();
        }
    }
    if (!extrude_perimeter)
        return wall_polygon;

    if (!skip_points.empty()) {
        // Cut the wall open at each toolchange's entry (see compute_wall_skip_points()).
        result_wall = construct_gap_for_skip_points(wall_polygon, skip_points, m_wipe_tower_width, 2.5 * m_perimeter_width,
                                                   insert_skip_polygon);
    } else {
        result_wall.push_back(to_polyline(wall_polygon));
        insert_skip_polygon = wall_polygon;
    }
    writer.generate_path(result_wall, feedrate, retract_length, retract_speed, m_used_fillet);
    // Tower-local shift that puts the rib wall's protruding first-layer min corner at the
    // configured tower position, like WipeTower::generate_support_wall_new(). Measured on
    // the un-gapped outline so a wall gap cannot shift the tower.
    if (rib_wall && is_first_layer()) {
        BoundingBox bbox = get_extents(insert_skip_polygon);
        m_rib_offset     = Vec2f(-unscaled<float>(bbox.min.x()), -unscaled<float>(bbox.min.y()));
    }

    return insert_skip_polygon;
}

// This block creates the stabilization cone.
// First define a lambda to draw the rectangle with stabilization.
Polygon WipeTower2::generate_support_cone_wall(
    WipeTowerWriter2& writer, const WipeTower::box_coordinates& wt_box, double feedrate, bool infill_cone, float spacing, const std::vector<Vec2f>& skip_points)
{
    const auto [R, support_scale] = get_wipe_tower_cone_base(m_wipe_tower_width, m_wipe_tower_height, m_wipe_tower_depth,
                                                             m_wipe_tower_cone_angle);

    double z = m_sparse_layers_skipped ?
                   (m_current_height + m_layer_info->height) :
                   m_layer_info->z; // the former should actually work in both cases, but let's stay on the safe side (the 2.6.0 is close)

    double r      = std::tan(Geometry::deg2rad(m_wipe_tower_cone_angle / 2.f)) * (m_wipe_tower_height - z);
    Vec2f  center = (wt_box.lu + wt_box.rd) / 2.;
    double w      = wt_box.lu.y() - wt_box.ld.y();
    enum Type { Arc, Corner, ArcStart, ArcEnd };

    // First generate vector of annotated point which form the boundary.
    std::vector<std::pair<Vec2f, Type>> pts = {{wt_box.ru, Corner}};
    if (double alpha_start = std::asin((0.5 * w) / r); !std::isnan(alpha_start) && r > 0.5 * w + 0.01) {
        for (double alpha = alpha_start; alpha < M_PI - alpha_start + 0.001; alpha += (M_PI - 2 * alpha_start) / 40.)
            pts.emplace_back(Vec2f(center.x() + r * std::cos(alpha) / support_scale, center.y() + r * std::sin(alpha)),
                             alpha == alpha_start ? ArcStart : Arc);
        pts.back().second = ArcEnd;
    }
    pts.emplace_back(wt_box.lu, Corner);
    pts.emplace_back(wt_box.ld, Corner);
    for (int i = int(pts.size()) - 3; i > 0; --i)
        pts.emplace_back(Vec2f(pts[i].first.x(), 2 * center.y() - pts[i].first.y()), i == int(pts.size()) - 3 ? ArcStart :
                                                                                     i == 1                   ? ArcEnd :
                                                                                                                Arc);
    pts.emplace_back(wt_box.rd, Corner);

    // Create a Polygon from the points.
    Polygon poly;
    for (const auto& [pt, tag] : pts)
        poly.points.push_back(Point::new_scale(pt));

    // Prepare polygons to be filled by infill.
    Polylines polylines;
    if (infill_cone && m_wipe_tower_width > 2 * spacing && m_wipe_tower_depth > 2 * spacing) {
        ExPolygons infill_areas;
        ExPolygon  wt_contour(poly);
        Polygon    wt_rectangle(
            Points{Point::new_scale(wt_box.ld), Point::new_scale(wt_box.rd), Point::new_scale(wt_box.ru), Point::new_scale(wt_box.lu)});
        wt_rectangle = offset(wt_rectangle, scale_(-spacing / 2.)).front();
        wt_contour   = offset_ex(wt_contour, scale_(-spacing / 2.)).front();
        infill_areas = diff_ex(wt_contour, wt_rectangle);
        if (infill_areas.size() == 2) {
            ExPolygon& bottom_expoly = infill_areas.front().contour.points.front().y() < infill_areas.back().contour.points.front().y() ?
                                           infill_areas[0] :
                                           infill_areas[1];
            std::unique_ptr<Fill> filler(Fill::new_from_type(ipMonotonicLine));
            filler->angle   = Geometry::deg2rad(45.f);
            filler->spacing = spacing;
            FillParams params;
            params.density = 1.f;
            Surface surface(stBottom, bottom_expoly);
            filler->bounding_box = get_extents(bottom_expoly);
            polylines            = filler->fill_surface(&surface, params);
            if (!polylines.empty()) {
                if (polylines.front().points.front().x() > polylines.back().points.back().x()) {
                    std::reverse(polylines.begin(), polylines.end());
                    for (Polyline& p : polylines)
                        p.reverse();
                }
            }
        }
    }

    // Build result polylines: wall (with gap if requested) + infill
    Polylines result_wall;
    Polygon   insert_skip_polygon;

    if (!skip_points.empty()) {
        result_wall = construct_gap_for_skip_points(poly, skip_points, m_wipe_tower_width,
                                                   2.5 * m_perimeter_width, insert_skip_polygon);
    } else {
        result_wall.push_back(to_polyline(poly));
        insert_skip_polygon = poly;
    }

    // First layer cone infill (direct + mirrored = same behavior as two extrusions in original code)
    if (infill_cone && !polylines.empty()) {
        result_wall.insert(result_wall.end(), polylines.begin(), polylines.end());
        for (const Polyline& line : polylines) {
            Polyline mirrored;
            for (const Point& p : line.points)
                mirrored.points.push_back(
                    Point::new_scale(center - (unscale(p).cast<float>() - center)));
            result_wall.push_back(mirrored);
        }
    }

    float retract_length = m_filpar[m_current_tool].retract_length;
    float retract_speed  = m_filpar[m_current_tool].retract_speed * 60;
    writer.generate_path(result_wall, feedrate, retract_length, retract_speed, m_used_fillet);

    return insert_skip_polygon;
}
} // namespace Slic3r
