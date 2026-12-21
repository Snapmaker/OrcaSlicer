#include "../GCode.hpp"
#include "CoolingBuffer.hpp"
#include <boost/log/trivial.hpp>
#include <iostream>
#include <float.h>
#include <cstring>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <fast_float/fast_float.h>

#if 0
    #define DEBUG
    #define _DEBUG
    #undef NDEBUG
#endif

#include <assert.h>

namespace Slic3r {

// Feature types that can be adjusted during cooling slowdown
// Used by ConsistentSurface logic to control which features are slowed first
enum class AdjustableFeatureType : uint32_t {
    None                    = 0,
    ExternalPerimeters      = 1 << 0,
    FirstInternalPerimeters = 1 << 1,
};

inline AdjustableFeatureType operator|(AdjustableFeatureType a, AdjustableFeatureType b) {
    return static_cast<AdjustableFeatureType>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline AdjustableFeatureType operator&(AdjustableFeatureType a, AdjustableFeatureType b) {
    return static_cast<AdjustableFeatureType>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}

CoolingBuffer::CoolingBuffer(GCode &gcodegen) : m_config(gcodegen.config()), m_toolchange_prefix(gcodegen.writer().toolchange_prefix()), m_current_extruder(0)
{
    this->reset(gcodegen.writer().get_position());

    const std::vector<Extruder> &extruders = gcodegen.writer().extruders();
    m_extruder_ids.reserve(extruders.size());
    for (const Extruder &ex : extruders) {
        m_num_extruders = std::max(ex.id() + 1, m_num_extruders);
        m_extruder_ids.emplace_back(ex.id());
    }
}

void CoolingBuffer::reset(const Vec3d &position)
{
    // BBS: add I and J axis to store center of arc
    m_current_pos.fill(0.f);
    m_current_pos[0] = float(position.x());
    m_current_pos[1] = float(position.y());
    m_current_pos[2] = float(position.z());
    m_current_pos[4] = float(get_value_at(m_config, m_config.travel_speed, ConfigFlowDomain::Process));
    m_fan_speed = -1;
    m_additional_fan_speed = -1;
    m_current_fan_speed = -1;
}

struct CoolingLine
{
    enum Type {
        TYPE_SET_TOOL           = 1 << 0,
        TYPE_EXTRUDE_END        = 1 << 1,
        TYPE_OVERHANG_FAN_START = 1 << 2,
        TYPE_OVERHANG_FAN_END   = 1 << 3,
        TYPE_G0                 = 1 << 4,
        TYPE_G1                 = 1 << 5,
        TYPE_ADJUSTABLE         = 1 << 6,
        TYPE_EXTERNAL_PERIMETER = 1 << 7,
        // The line sets a feedrate.
        TYPE_HAS_F              = 1 << 8,
        TYPE_WIPE               = 1 << 9,
        TYPE_G4                 = 1 << 10,
        TYPE_G92                = 1 << 11,
        //BBS: add G2 G3 type
        TYPE_G2                 = 1 << 12,
        TYPE_G3                 = 1 << 13,
        TYPE_FORCE_RESUME_FAN   = 1 << 14,
        TYPE_SUPPORT_INTERFACE_FAN_START     = 1 << 15,
        TYPE_SUPPORT_INTERFACE_FAN_END       = 1 << 16,
        // ORCA: Add support for separate internal bridge fan speed control
        TYPE_INTERNAL_BRIDGE_FAN_START = 1 << 17,
        TYPE_INTERNAL_BRIDGE_FAN_END   = 1 << 18,
        // ORCA: Add support for ironing fan speed control
        TYPE_IRONING_FAN_START         = 1 << 19,
        TYPE_IRONING_FAN_END           = 1 << 20,
    };

    CoolingLine(unsigned int type, size_t  line_start, size_t  line_end) :
        type(type), line_start(line_start), line_end(line_end),
        length(0.f), feedrate(0.f), time(0.f), time_max(0.f), slowdown(false) {}

    bool adjustable(bool slowdown_external_perimeters) const {
        return (this->type & TYPE_ADJUSTABLE) && 
               (! (this->type & TYPE_EXTERNAL_PERIMETER) || slowdown_external_perimeters) &&
               this->time < this->time_max;
    }

    bool adjustable() const {
        return (this->type & TYPE_ADJUSTABLE) && this->time < this->time_max;
    }

    // New method for ConsistentSurface logic - allows fine-grained control over which features are adjustable
    bool adjustable(AdjustableFeatureType additional_slowdown_features) const {
        if (! (this->type & TYPE_ADJUSTABLE) || this->adjustable_time >= this->adjustable_time_max)
            return false;

        if (this->type & TYPE_EXTERNAL_PERIMETER)
            return (additional_slowdown_features & AdjustableFeatureType::ExternalPerimeters) != AdjustableFeatureType::None;

        return true;
    }

    size_t  type;
    // Start of this line at the G-code snippet.
    size_t  line_start;
    // End of this line at the G-code snippet.
    size_t  line_end;
    // XY Euclidian length of this segment.
    float   length;
    // Current feedrate, possibly adjusted.
    float   feedrate;
    // Current duration of this segment.
    float   time;
    // Maximum duration of this segment.
    float   time_max;
    // If marked with the "slowdown" flag, the line has been slowed down.
    bool    slowdown;
    // For ConsistentSurface logic - split adjustable vs non-adjustable portions
    float adjustable_length  = 0.f;
    float non_adjustable_length = 0.f;
    float adjustable_time = 0.f;
    float non_adjustable_time = 0.f;
    float adjustable_time_max = 0.f;
};

// Calculate the required per extruder time stretches.
struct PerExtruderAdjustments 
{
    // Calculate the total elapsed time per this extruder, adjusted for the slowdown.
    float elapsed_time_total() const {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
            time_total += line.time;
        return time_total;
    }
    // Calculate the total elapsed time when slowing down 
    // to the minimum extrusion feed rate defined for the current material.
    float maximum_time_after_slowdown(bool slowdown_external_perimeters) const {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
            if (line.adjustable(slowdown_external_perimeters)) {
                if (line.time_max == FLT_MAX)
                    return FLT_MAX;
                else
                    time_total += line.time_max;
            } else
                time_total += line.time;
        return time_total;
    }
    // Calculate the adjustable part of the total time.
    float adjustable_time(bool slowdown_external_perimeters) const {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
            if (line.adjustable(slowdown_external_perimeters))
                time_total += line.time;
        return time_total;
    }
    // Calculate the non-adjustable part of the total time.
    float non_adjustable_time(bool slowdown_external_perimeters) const {
        float time_total = 0.f;
        for (const CoolingLine &line : lines)
            if (! line.adjustable(slowdown_external_perimeters))
                time_total += line.time;
        return time_total;
    }
    // Slow down the adjustable extrusions to the minimum feedrate allowed for the current extruder material.
    // Used by both proportional and non-proportional slow down.
    float slowdown_to_minimum_feedrate(bool slowdown_external_perimeters) {
        float time_total = 0.f;
        for (CoolingLine &line : lines) {
            if (line.adjustable(slowdown_external_perimeters)) {
                assert(line.time_max >= 0.f && line.time_max < FLT_MAX);
                line.slowdown = true;
                line.time     = line.time_max;
                line.feedrate = line.length / line.time;
            }
            time_total += line.time;
        }
        this->time_total = time_total;
        return time_total;
    }
    // Slow down each adjustable G-code line proportionally by a factor.
    // Used by the proportional slow down.
    float slow_down_proportional(float factor, bool slowdown_external_perimeters) {
        assert(factor >= 1.f);
        float time_total = 0.f;
        for (CoolingLine &line : lines) {
            if (line.adjustable(slowdown_external_perimeters)) {
                line.slowdown = true;
                line.time     = std::min(line.time_max, line.time * factor);
                line.feedrate = line.length / line.time;
            }
            time_total += line.time;
        }
        this->time_total = time_total;
        return time_total;
    }

    // Sort the lines, adjustable first, higher feedrate first.
    // Used by non-proportional slow down.
    void sort_lines_by_decreasing_feedrate() {
        std::sort(lines.begin(), lines.end(), [](const CoolingLine &l1, const CoolingLine &l2) {
            bool adj1 = l1.adjustable();
            bool adj2 = l2.adjustable();
            return (adj1 == adj2) ? l1.feedrate > l2.feedrate : adj1;
        });
        for (n_lines_adjustable = 0; 
            n_lines_adjustable < lines.size() && this->lines[n_lines_adjustable].adjustable();
            ++ n_lines_adjustable);
        time_non_adjustable = 0.f;
        for (size_t i = n_lines_adjustable; i < lines.size(); ++ i)
            time_non_adjustable += lines[i].time;
    }

    // Calculate the maximum time stretch when slowing down to min_feedrate.
    // Slowdown to min_feedrate shall be allowed for this extruder's material.
    // Used by non-proportional slow down.
    float time_stretch_when_slowing_down_to_feedrate(float min_feedrate) const {
        float time_stretch = 0.f;
        assert(this->slow_down_min_speed < min_feedrate + EPSILON);
        for (size_t i = 0; i < n_lines_adjustable; ++ i) {
            const CoolingLine &line = lines[i];
            if (line.feedrate > min_feedrate)
                time_stretch += line.time * (line.feedrate / min_feedrate - 1.f);
        }
        return time_stretch;
    }

    // Slow down all adjustable lines down to min_feedrate.
    // Slowdown to min_feedrate shall be allowed for this extruder's material.
    // Used by non-proportional slow down.
    void slow_down_to_feedrate(float min_feedrate) {
        assert(this->slow_down_min_speed < min_feedrate + EPSILON);
        float time_total = 0.f;
        for (size_t i = 0; i < n_lines_adjustable; ++ i) {
            CoolingLine &line = lines[i];
            if (line.feedrate > min_feedrate) {
                line.time *= std::max(1.f, line.feedrate / min_feedrate);
                line.feedrate = min_feedrate;
                line.slowdown = true;
            }
            time_total += line.time;
        }
        this->time_total = time_total;
    }

    // Calculate the maximum time stretch when slowing down to min_feedrate,
    // considering only features allowed by additional_slowdown_features.
    float time_stretch_when_slowing_down_to_feedrate(float min_feedrate, AdjustableFeatureType additional_slowdown_features) const {
        float time_stretch = 0.f;
        for (size_t i = 0; i < n_lines_adjustable; ++i) {
            const CoolingLine &line = lines[i];
            if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate)
                time_stretch += line.adjustable_time * (line.feedrate / min_feedrate - 1.f);
        }
        return time_stretch;
    }

    // Slow down all lines matching the feature type to min_feedrate.
    void slow_down_to_feedrate(float min_feedrate, AdjustableFeatureType additional_slowdown_features) {
        float time_total = 0.f;
        for (size_t i = 0; i < n_lines_adjustable; ++i) {
            CoolingLine &line = lines[i];
            if (line.adjustable(additional_slowdown_features) && line.feedrate > min_feedrate) {
                line.adjustable_time = line.adjustable_length / min_feedrate;
                line.time = line.adjustable_time + line.non_adjustable_time;
                line.feedrate = min_feedrate;
                line.slowdown = true;
            }
            time_total += line.time;
        }
        for (size_t i = n_lines_adjustable; i < lines.size(); ++ i)
            time_total += lines[i].time;
        this->time_total = time_total;
    }

    // Create non-adjustable segments at the end of perimeter loops for transition smoothing.
    // This preserves speed in the last non_adjustable_length mm of each perimeter loop.
    void create_non_adjustable_segments(float non_adjustable_length) {
        if (non_adjustable_length <= 0)
            return;

        // Process lines in reverse to accumulate length from the end of each perimeter loop.
        float accumulated_length = 0.f;
        for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
            CoolingLine &line = *it;

            // Reset accumulator at perimeter boundaries (non-adjustable lines or different feature types).
            if (!(line.type & CoolingLine::TYPE_ADJUSTABLE) ||
                (line.type & CoolingLine::TYPE_EXTRUDE_END)) {
                accumulated_length = 0.f;
                continue;
            }

            // Initialize adjustable fields if not set.
            if (line.adjustable_length == 0.f && line.length > 0.f) {
                line.adjustable_length = line.length;
                line.adjustable_time = line.time;
                line.adjustable_time_max = line.time_max;
            }

            float remaining_non_adjustable = non_adjustable_length - accumulated_length;
            if (remaining_non_adjustable > 0.f && line.adjustable_length > 0.f) {
                float convert_length = std::min(line.adjustable_length, remaining_non_adjustable);
                float convert_ratio = convert_length / line.adjustable_length;

                line.non_adjustable_length += convert_length;
                line.non_adjustable_time += line.adjustable_time * convert_ratio;
                line.adjustable_length -= convert_length;
                line.adjustable_time -= line.adjustable_time * convert_ratio;
                line.adjustable_time_max = (line.adjustable_length > 0.f && slow_down_min_speed > 0.f) ?
                    line.adjustable_length / slow_down_min_speed : 0.f;

                accumulated_length += convert_length;
            }
            else {
                accumulated_length += line.length;
            }
        }
    }

    // Extruder, for which the G-code will be adjusted.
    unsigned int                extruder_id         = 0;
    // Is the cooling slow down logic enabled for this extruder's material?
    bool                        cooling_slow_down_enabled = false;
    // Slow down the print down to slow_down_min_speed if the total layer time is below slow_down_layer_time.
    float                       slow_down_layer_time = 0.f;
    // Minimum print speed allowed for this extruder.
    float                       slow_down_min_speed     = 0.f;
    
    bool                        dont_slow_down_outer_wall = false;
    // Cooling slowdown logic type for this extruder (Uniform or ConsistentSurface)
    CoolingSlowdownLogicType cooling_slowdown_logic = cslUniformCooling;
    // Distance before perimeters where speed transitions back to normal
    float cooling_perimeter_transition_distance = 5.0f;


    // Parsed lines.
    std::vector<CoolingLine>    lines;
    // The following two values are set by sort_lines_by_decreasing_feedrate():
    // Number of adjustable lines, at the start of lines.
    size_t                      n_lines_adjustable  = 0;
    // Non-adjustable time of lines starting with n_lines_adjustable. 
    float                       time_non_adjustable = 0;
    // Current total time for this extruder.
    float                       time_total          = 0;
    // Maximum time for this extruder, when the maximum slow down is applied.
    float                       time_maximum        = 0;

    // Temporaries for processing the slow down. Both thresholds go from 0 to n_lines_adjustable.
    size_t                      idx_line_begin      = 0;
    size_t                      idx_line_end        = 0;
};

// Calculate a new feedrate when slowing down by time_stretch for segments faster than min_feedrate.
// Used by non-proportional slow down.
float new_feedrate_to_reach_time_stretch(
    std::vector<PerExtruderAdjustments*>::const_iterator it_begin, std::vector<PerExtruderAdjustments*>::const_iterator it_end, 
    float min_feedrate, float time_stretch, size_t max_iter = 20)
{
	float new_feedrate = min_feedrate;
    for (size_t iter = 0; iter < max_iter; ++ iter) {
        double nomin = 0;
        double denom = time_stretch;
        for (auto it = it_begin; it != it_end; ++ it) {
			assert((*it)->slow_down_min_speed < min_feedrate + EPSILON);
			for (size_t i = 0; i < (*it)->n_lines_adjustable; ++i) {
				const CoolingLine &line = (*it)->lines[i];
                if (line.feedrate > min_feedrate) {
                    nomin += (double)line.time * (double)line.feedrate;
                    denom += (double)line.time;
                }
            }
        }
        assert(denom > 0);
        if (denom < 0)
            return min_feedrate;
        new_feedrate = (float)(nomin / denom);
        assert(new_feedrate > min_feedrate - EPSILON);
        if (new_feedrate < min_feedrate + EPSILON)
            goto finished;
        for (auto it = it_begin; it != it_end; ++ it)
			for (size_t i = 0; i < (*it)->n_lines_adjustable; ++i) {
				const CoolingLine &line = (*it)->lines[i];
                if (line.feedrate > min_feedrate && line.feedrate < new_feedrate)
                    // Some of the line segments taken into account in the calculation of nomin / denom are now slower than new_feedrate, 
                    // which makes the new_feedrate lower than it should be.
                    // Re-run the calculation with a new min_feedrate limit, so that the segments with current feedrate lower than new_feedrate
                    // are not taken into account.
                    goto not_finished_yet;
            }
        goto finished;
not_finished_yet:
        min_feedrate = new_feedrate;
    }
    // Failed to find the new feedrate for the time_stretch.

finished:
    // Test whether the time_stretch was achieved.
#ifndef NDEBUG
    {
        float time_stretch_final = 0.f;
        for (auto it = it_begin; it != it_end; ++ it)
            time_stretch_final += (*it)->time_stretch_when_slowing_down_to_feedrate(new_feedrate);
        assert(std::abs(time_stretch - time_stretch_final) < EPSILON);
    }
#endif /* NDEBUG */

	return new_feedrate;
}

GCodeString CoolingBuffer::process_layer(GCodeString&& gcode, size_t layer_id, bool flush)
{
    // Cache the input G-code. Block-stealing append, zero byte copies (falls back to
    // a copying append by itself if our tail would split a line across blocks).
    if (m_gcode.empty())
        m_gcode = std::move(gcode);
    else
        m_gcode.append(std::move(gcode));

    GCodeString out(m_gcode.arena());
    if (flush) {
        // This is either an object layer or the very last print layer. Calculate cool down over the collected support layers
        // and one object layer.
        std::vector<PerExtruderAdjustments> per_extruder_adjustments = this->parse_layer_gcode(m_gcode, m_current_pos);
        float layer_time_stretched = this->calculate_layer_slowdown(per_extruder_adjustments);
        // Selected source ranges are packed into compact output storage.
        // Clearing the input leaves the returned output bytes intact.
        out = this->apply_layer_cooldown(m_gcode, layer_id, layer_time_stretched, per_extruder_adjustments);
        m_gcode.clear();
    }
    return out;
}

// Parse a floating point value from a G-code word, which is not terminated by a null character.
// Parse normal decimal G-code values directly from the bounded line. Keep atof
// as a fallback for unusual custom input (hexadecimal, overflow, invalid words).
static inline double atof_in_line(const char* begin, const char* end)
{
    // Skip the leading white spaces of the value the same way atof() does.
    for (; begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r' || *begin == '\v' || *begin == '\f'); ++begin)
        ;
    const char* number = begin;
    if (number != end && *number == '+')
        ++number;
    double     value;
    const auto result = fast_float::from_chars(number, end, value);
    if (result.ec == std::errc() && !(result.ptr != end && (*result.ptr == 'x' || *result.ptr == 'X')))
        return value;
    std::string str(begin, end);
    return atof(str.c_str());
}

// Parse an integer value from the rest of a G-code line with atoi() semantics
// (leading white spaces skipped, optional sign, then digits), but bounded to the
// line, since the line lives in a chunked GCodeString and is not null terminated.
static inline int atoi_in_line(std::string_view sv)
{
    size_t i = 0;
    for (; i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\n' || sv[i] == '\v' || sv[i] == '\f' || sv[i] == '\r'); ++i)
        ;
    bool negative = false;
    if (i < sv.size() && (sv[i] == '+' || sv[i] == '-')) {
        negative = (sv[i] == '-');
        ++i;
    }
    int value = 0;
    for (; i < sv.size() && sv[i] >= '0' && sv[i] <= '9'; ++i)
        value = value * 10 + (sv[i] - '0');
    return negative ? -value : value;
}

// Parse the layer G-code for the moves, which could be adjusted.
// Return the list of parsed lines, bucketed by an extruder.
std::vector<PerExtruderAdjustments> CoolingBuffer::parse_layer_gcode(const GCodeString& gcode, std::array<float, 7>& current_pos) const
{
    std::vector<PerExtruderAdjustments> per_extruder_adjustments(m_extruder_ids.size());
    std::vector<size_t>                 map_extruder_to_per_extruder_adjustment(m_num_extruders, 0);
    for (size_t i = 0; i < m_extruder_ids.size(); ++ i) {
        PerExtruderAdjustments &adj         = per_extruder_adjustments[i];
        unsigned int            extruder_id = m_extruder_ids[i];
        adj.extruder_id               = extruder_id;
        adj.cooling_slow_down_enabled = m_config.slow_down_for_layer_cooling.get_at(extruder_id);
        adj.slow_down_layer_time = float(m_config.slow_down_layer_time.get_at(extruder_id));
        adj.slow_down_min_speed           = float(m_config.slow_down_min_speed.get_at(extruder_id));
        // ORCA: To enable dont slow down external perimeters feature per filament (extruder)
        adj.dont_slow_down_outer_wall   = m_config.dont_slow_down_outer_wall.get_at(extruder_id);
        
        if (m_config.cooling_slowdown_logic.values.size() > extruder_id)
            adj.cooling_slowdown_logic = static_cast<CoolingSlowdownLogicType>(m_config.cooling_slowdown_logic.get_at(extruder_id));
        if (m_config.cooling_perimeter_transition_distance.values.size() > extruder_id)
            adj.cooling_perimeter_transition_distance = float(m_config.cooling_perimeter_transition_distance.get_at(extruder_id));
        map_extruder_to_per_extruder_adjustment[extruder_id] = i;
    }

    unsigned int      current_extruder  = m_current_extruder;
    PerExtruderAdjustments *adjustment  = &per_extruder_adjustments[map_extruder_to_per_extruder_adjustment[current_extruder]];
    // Index of an existing CoolingLine of the current adjustment, which holds the feedrate setting command
    // for a sequence of extrusion moves.
    size_t            active_speed_modifier = size_t(-1);

    // Orca: Whether we had our first extrusion in this layer.
    // Time of any other movements before the first extrusion will be excluded from the layer time.
    bool layer_had_extrusion = false;

    // Zero-copy line walk over the chunked buffer. The CoolingLine line_start / line_end
    // stay global byte offsets into "gcode", numerically identical to the former
    // c_str() pointer arithmetic, so apply_layer_cooldown can revisit them.
    GCodeString::LineCursor cursor(gcode);
    std::string_view        sline;
    size_t                  gstart = 0;
    size_t                  glen   = 0;
    bool parsing_stopped = false;
    while (!parsing_stopped && cursor.next(sline, gstart, glen)) {
        // The legacy C-string scan stops at the first NUL, including one in
        // the middle of a line. Keep raw tail bytes for apply_layer_cooldown.
        const size_t nul = sline.find('\0');
        if (nul != std::string_view::npos) {
            if (nul == 0)
                break;
            sline = sline.substr(0, nul);
            glen = nul;
            parsing_stopped = true;
        }
        // sline will not contain the trailing '\n'.
        const char* sline_end = sline.data() + sline.size();
        // CoolingLine will contain the trailing '\n'.
        CoolingLine line(0, gstart, gstart + glen);
        if (sline.rfind("G0 ", 0) == 0)
            line.type = CoolingLine::TYPE_G0;
        else if (sline.rfind("G1 ", 0) == 0)
            line.type = CoolingLine::TYPE_G1;
        else if (sline.rfind("G92 ", 0) == 0)
            line.type = CoolingLine::TYPE_G92;
        else if (sline.rfind("G2 ", 0) == 0)
            line.type = CoolingLine::TYPE_G2;
        else if (sline.rfind("G3 ", 0) == 0)
            line.type = CoolingLine::TYPE_G3;
        if (line.type) {
            // G0, G1 or G92
            // Parse the G-code line.
            std::array<float, 7> new_pos(current_pos);
            const char *c = sline.data() + 3;
            for (;;) {
                // Skip whitespaces. Bounded by sline_end: the byte at sline_end is
                // '\n' (or one past the final line) and is never a whitespace, so the
                // bound does not change the outcome of the former unbounded loop.
                for (; c != sline_end && (*c == ' ' || *c == '\t'); ++c)
                    ;
                if (c == sline_end || *c == 0 || *c == ';')
                    break;

                assert(is_decimal_separator_point()); // for atof
                //BBS: Parse the axis.
                size_t axis = (*c >= 'X' && *c <= 'Z') ? (*c - 'X') :
                              (*c == 'E') ? 3 : (*c == 'F') ? 4 :
                              (*c == 'I') ? 5 : (*c == 'J') ? 6 : size_t(-1);
                if (axis != size_t(-1)) {
                    new_pos[axis] = float(atof_in_line(++c, sline_end));
                    if (axis == 4) {
                        // Convert mm/min to mm/sec.
                        new_pos[4] /= 60.f;
                        if ((line.type & CoolingLine::TYPE_G92) == 0)
                            // This is G0 or G1 line and it sets the feedrate. This mark is used for reducing the duplicate F calls.
                            line.type |= CoolingLine::TYPE_HAS_F;
                    } else if (axis == 5 || axis == 6) {
                        // BBS: get position of arc center
                        new_pos[axis] += current_pos[axis - 5];
                    }
                }
                // Skip this word.
                for (; c != sline_end && *c != ' ' && *c != '\t' && *c != 0; ++c)
                    ;
            }
            bool external_perimeter = sline.find(";_EXTERNAL_PERIMETER") != std::string_view::npos;
            bool wipe               = sline.find(";_WIPE") != std::string_view::npos;
            if (external_perimeter)
                line.type |= CoolingLine::TYPE_EXTERNAL_PERIMETER;
            if (wipe)
                line.type |= CoolingLine::TYPE_WIPE;

            // Orca: only slow down movements since the first extrusion
            if (sline.find(";_EXTRUDE_SET_SPEED") != std::string_view::npos)
                layer_had_extrusion = true;
            
            // ORCA: Dont slowdown external perimeters for layer time feature
            // use the adjustment pointer to ensure the value for the current extruder (filament) is used.
            bool adjust_external = true;
            if(adjustment->dont_slow_down_outer_wall && external_perimeter) adjust_external = false;
            
            // ORCA: Dont slowdown external perimeters for layer time works by not marking the external perimeter as adjustable, 
            // hence the slowdown algorithm ignores it.
            if (sline.find(";_EXTRUDE_SET_SPEED") != std::string_view::npos && !wipe && adjust_external) {
                line.type |= CoolingLine::TYPE_ADJUSTABLE;
                active_speed_modifier = adjustment->lines.size();
            }
            if ((line.type & CoolingLine::TYPE_G92) == 0) {
                //BBS: G0, G1, G2, G3. Calculate the duration.
                if (m_config.use_relative_e_distances.value)
                    // Reset extruder accumulator.
                    current_pos[3] = 0.f;
                float dif[4];
                for (size_t i = 0; i < 4; ++ i)
                    dif[i] = new_pos[i] - current_pos[i];
                float dxy2 = 0;
                //BBS: support to calculate length of arc
                if (line.type & CoolingLine::TYPE_G2 || line.type & CoolingLine::TYPE_G3) {
                    Vec3f start(current_pos[0], current_pos[1], 0);
                    Vec3f end(new_pos[0], new_pos[1], 0);
                    Vec3f center(new_pos[5], new_pos[6], 0);
                    bool is_ccw = line.type & CoolingLine::TYPE_G3;
                    float dxy = ArcSegment::calc_arc_length(start, end, center, is_ccw);
                    dxy2 = dxy * dxy;
                } else {
                    dxy2 = dif[0] * dif[0] + dif[1] * dif[1];
                }
                float dxyz2 = dxy2 + dif[2] * dif[2];
                if (dxyz2 > 0.f) {
                    // Movement in xyz, calculate time from the xyz Euclidian distance.
                    line.length = sqrt(dxyz2);
                } else if (std::abs(dif[3]) > 0.f) {
                    // Movement in the extruder axis.
                    line.length = std::abs(dif[3]);
                }
                line.feedrate = new_pos[4];
                assert((line.type & CoolingLine::TYPE_ADJUSTABLE) == 0 || line.feedrate > 0.f);
                if (line.length > 0)
                    line.time = line.length / line.feedrate;
                line.time_max = line.time;
                if ((line.type & CoolingLine::TYPE_ADJUSTABLE) || active_speed_modifier != size_t(-1))
                    line.time_max = (adjustment->slow_down_min_speed == 0.f) ? FLT_MAX : std::max(line.time, line.length / adjustment->slow_down_min_speed);
                // BBS: add G2 and G3 support
                if (active_speed_modifier < adjustment->lines.size() && ((line.type & CoolingLine::TYPE_G1) ||
                                                                         (line.type & CoolingLine::TYPE_G2) ||
                                                                         (line.type & CoolingLine::TYPE_G3))) {
                    // Inside the ";_EXTRUDE_SET_SPEED" blocks, there must not be a G1 Fxx entry.
                    assert((line.type & CoolingLine::TYPE_HAS_F) == 0);
                    CoolingLine &sm = adjustment->lines[active_speed_modifier];
                    assert(sm.feedrate > 0.f);
                    sm.length   += line.length;
                    sm.time     += line.time;
                    if (sm.time_max != FLT_MAX) {
                        if (line.time_max == FLT_MAX)
                            sm.time_max = FLT_MAX;
                        else
                            sm.time_max += line.time_max;
                    }
                    // Don't store this line.
                    line.type = 0;
                }
            }
            current_pos = new_pos;
        } else if (sline.rfind(";_EXTRUDE_END", 0) == 0) {
            line.type = CoolingLine::TYPE_EXTRUDE_END;
            active_speed_modifier = size_t(-1);
        } else if (sline.rfind(m_toolchange_prefix, 0) == 0) {
            unsigned int new_extruder = 0;
            auto ret = std::from_chars(sline.data() + m_toolchange_prefix.size(), sline.data() + sline.size(), new_extruder);
            if (std::errc::invalid_argument != ret.ec) {
                // Only change extruder in case the number is meaningful. User could provide an out-of-range index through custom gcodes -
                // those shall be ignored.
                if (new_extruder < map_extruder_to_per_extruder_adjustment.size()) {
                    if (new_extruder != current_extruder) {
                        // Switch the tool.
                        line.type        = CoolingLine::TYPE_SET_TOOL;
                        current_extruder = new_extruder;
                        adjustment       = &per_extruder_adjustments[map_extruder_to_per_extruder_adjustment[current_extruder]];
                    }
                } else {
                    // Only log the error in case of MM printer. Single extruder printers likely ignore any T anyway.
                    if (map_extruder_to_per_extruder_adjustment.size() > 1)
                        BOOST_LOG_TRIVIAL(error) << "CoolingBuffer encountered an invalid toolchange, maybe from a custom gcode: " << sline;
                }
            }
        } else if (sline.rfind(";_OVERHANG_FAN_START", 0) == 0) {
            line.type = CoolingLine::TYPE_OVERHANG_FAN_START;
        } else if (sline.rfind(";_OVERHANG_FAN_END", 0) == 0) {
            line.type = CoolingLine::TYPE_OVERHANG_FAN_END;
        } else if (sline.rfind(";_INTERNAL_BRIDGE_FAN_START", 0) == 0) { // ORCA: Add support for separate internal bridge fan speed control
            line.type = CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START;
        } else if (sline.rfind(";_INTERNAL_BRIDGE_FAN_END", 0) == 0) { // ORCA: Add support for separate internal bridge fan speed control
            line.type = CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_END;
        } else if (sline.rfind(";_SUPP_INTERFACE_FAN_START", 0) == 0) {
            line.type = CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START;
        } else if (sline.rfind(";_SUPP_INTERFACE_FAN_END", 0) == 0) {
            line.type = CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_END;
        } else if (sline.rfind(";_IRONING_FAN_START", 0) == 0) { // ORCA: Add support for ironing fan speed control
            line.type = CoolingLine::TYPE_IRONING_FAN_START;
        } else if (sline.rfind(";_IRONING_FAN_END", 0) == 0) { // ORCA: Add support for ironing fan speed control
            line.type = CoolingLine::TYPE_IRONING_FAN_END;
        } else if (sline.rfind("G4 ", 0) == 0) {
            // Parse the wait time.
            line.type = CoolingLine::TYPE_G4;
            size_t pos_S = sline.find('S', 3);
            size_t pos_P = sline.find('P', 3);
            assert(is_decimal_separator_point()); // for atof
            line.time = line.time_max = float((pos_S != std::string_view::npos) ? atof_in_line(sline.data() + pos_S + 1, sline_end) :
                                              (pos_P != std::string_view::npos) ? atof_in_line(sline.data() + pos_P + 1, sline_end) * 0.001 :
                                                                                  0.);
        } else if (sline.rfind(";_FORCE_RESUME_FAN_SPEED", 0) == 0) {
            line.type = CoolingLine::TYPE_FORCE_RESUME_FAN;
        }

        // Orca: For any movements before this layer's first ever extrusion, we exclude them from the layer time calculation.
        if (!layer_had_extrusion) {
            assert((line.type & CoolingLine::TYPE_ADJUSTABLE) == 0);
            line.time = line.time_max = 0;
        }

        if (line.type != 0)
            adjustment->lines.emplace_back(std::move(line));
    }

    return per_extruder_adjustments;
}

// Slow down an extruder range for ConsistentSurface logic.
// This function first tries to slow down only non-visible features (infill, internal perimeters),
// and only slows down external perimeters if more time is needed.
// Returns the remaining time stretch that couldn't be achieved.
static inline float extruder_range_slow_down_consistent_surface(
    std::vector<PerExtruderAdjustments*>::iterator it_begin,
    std::vector<PerExtruderAdjustments*>::iterator it_end,
    float time_stretch, AdjustableFeatureType additional_slowdown_features)
{
    if (time_stretch <= 0.f)
        return 0.f;

    // Slow down. Try to equalize the feedrates for the allowed feature types.
    std::vector<PerExtruderAdjustments*> by_min_print_speed(it_begin, it_end);

    // Find the highest adjustable feedrate among the extruders for allowed features.
    float feedrate = 0.f;
    for (PerExtruderAdjustments *adj : by_min_print_speed) {
        adj->idx_line_begin = 0;
        adj->idx_line_end   = 0;
        for (size_t i = 0; i < adj->n_lines_adjustable; ++ i) {
            const CoolingLine &line = adj->lines[i];
            if (line.adjustable(additional_slowdown_features) && line.feedrate > feedrate)
                feedrate = line.feedrate;
        }
    }

    if (feedrate == 0.f)
        return time_stretch; // No adjustable features found.

    // Sort by slow_down_min_speed, maximum speed first.
    std::sort(by_min_print_speed.begin(), by_min_print_speed.end(),
        [](const PerExtruderAdjustments *p1, const PerExtruderAdjustments *p2) { return p1->slow_down_min_speed > p2->slow_down_min_speed; });

    // Slow down, fast moves first.
    for (auto adj = by_min_print_speed.begin(); adj != by_min_print_speed.end();) {
        float feedrate_limit = (*adj)->slow_down_min_speed;
        float time_stretch_max = 0.f;

        for (auto it = adj; it != by_min_print_speed.end(); ++it)
            time_stretch_max += (*it)->time_stretch_when_slowing_down_to_feedrate(feedrate_limit, additional_slowdown_features);

        if (time_stretch_max >= time_stretch) {
            // We can achieve the required time stretch by slowing down to some feedrate above feedrate_limit.
            // Binary search for the right feedrate.
            float feedrate_high = feedrate;
            float feedrate_low = feedrate_limit;
            for (int iter = 0; iter < 20; ++iter) {
                float feedrate_mid = (feedrate_high + feedrate_low) / 2.f;
                float stretch = 0.f;
                for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                    stretch += (*it)->time_stretch_when_slowing_down_to_feedrate(feedrate_mid, additional_slowdown_features);
                if (stretch < time_stretch)
                    feedrate_high = feedrate_mid;
                else
                    feedrate_low = feedrate_mid;
                if (std::abs(stretch - time_stretch) < 0.01f)
                    break;
            }
            for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                (*it)->slow_down_to_feedrate(feedrate_low, additional_slowdown_features);
            return 0.f; // Time stretch achieved.
        }
        else {
            // Slow down to minimum for these features.
            time_stretch -= time_stretch_max;
            for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                (*it)->slow_down_to_feedrate(feedrate_limit, additional_slowdown_features);
        }

        // Skip extruders with nearly the same slow_down_min_speed.
        auto next = adj;
        for (++ next; next != by_min_print_speed.end() && (*next)->slow_down_min_speed > (*adj)->slow_down_min_speed - EPSILON; ++ next);
        adj = next;
    }

    return time_stretch; // Return remaining time stretch that couldn't be achieved.
}

// Slow down an extruder range to slow_down_layer_time.
// Return the total time for the complete layer.
static inline void extruder_range_slow_down_non_proportional(
    std::vector<PerExtruderAdjustments*>::iterator it_begin,
    std::vector<PerExtruderAdjustments*>::iterator it_end,
    float time_stretch)
{
    // Slow down. Try to equalize the feedrates.
    std::vector<PerExtruderAdjustments*> by_min_print_speed(it_begin, it_end);
    // Find the next highest adjustable feedrate among the extruders.
    float feedrate = 0;
    for (PerExtruderAdjustments *adj : by_min_print_speed) {
        adj->idx_line_begin = 0;
        adj->idx_line_end   = 0;
        if (adj->idx_line_begin < adj->n_lines_adjustable && adj->lines[adj->idx_line_begin].feedrate> feedrate)
            feedrate = adj->lines[adj->idx_line_begin].feedrate;
    }
    assert(feedrate > 0.f);
    // Sort by slow_down_min_speed, maximum speed first.
    std::sort(by_min_print_speed.begin(), by_min_print_speed.end(), 
        [](const PerExtruderAdjustments *p1, const PerExtruderAdjustments *p2){ return p1->slow_down_min_speed > p2->slow_down_min_speed; });
    // Slow down, fast moves first.
    for (;;) {
        // For each extruder, find the span of lines with a feedrate close to feedrate.
        for (PerExtruderAdjustments *adj : by_min_print_speed) {
            for (adj->idx_line_end = adj->idx_line_begin;
                adj->idx_line_end < adj->n_lines_adjustable && adj->lines[adj->idx_line_end].feedrate > feedrate - EPSILON;
                 ++ adj->idx_line_end) ;
        }
        // Find the next highest adjustable feedrate among the extruders.
        float feedrate_next = 0.f;
        for (PerExtruderAdjustments *adj : by_min_print_speed)
            if (adj->idx_line_end < adj->n_lines_adjustable && adj->lines[adj->idx_line_end].feedrate > feedrate_next)
                feedrate_next = adj->lines[adj->idx_line_end].feedrate;
        // Slow down, limited by max(feedrate_next, slow_down_min_speed).
        for (auto adj = by_min_print_speed.begin(); adj != by_min_print_speed.end();) {
            // Slow down at most by time_stretch.
            if ((*adj)->slow_down_min_speed == 0.f) {
                // All the adjustable speeds are now lowered to the same speed,
                // and the minimum speed is set to zero.
                float time_adjustable = 0.f;
                for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                    time_adjustable += (*it)->adjustable_time(true);
                float rate = (time_adjustable + time_stretch) / time_adjustable;
                for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                    (*it)->slow_down_proportional(rate, true);
                return;
            } else {
                float feedrate_limit = std::max(feedrate_next, (*adj)->slow_down_min_speed);
                bool  done           = false;
                float time_stretch_max = 0.f;
                for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                    time_stretch_max += (*it)->time_stretch_when_slowing_down_to_feedrate(feedrate_limit);
                if (time_stretch_max >= time_stretch) {
                    feedrate_limit = new_feedrate_to_reach_time_stretch(adj, by_min_print_speed.end(), feedrate_limit, time_stretch, 20);
                    done = true;
                } else
                    time_stretch -= time_stretch_max;
                for (auto it = adj; it != by_min_print_speed.end(); ++ it)
                    (*it)->slow_down_to_feedrate(feedrate_limit);
                if (done)
                    return;
            }
            // Skip the other extruders with nearly the same slow_down_min_speed, as they have been processed already.
            auto next = adj;
            for (++ next; next != by_min_print_speed.end() && (*next)->slow_down_min_speed > (*adj)->slow_down_min_speed - EPSILON; ++ next);
            adj = next;
        }
        if (feedrate_next == 0.f)
            // There are no other extrusions available for slow down.
            break;
        for (PerExtruderAdjustments *adj : by_min_print_speed) {
            adj->idx_line_begin = adj->idx_line_end;
            feedrate = feedrate_next;
        }
    }
}

// Calculate slow down for all the extruders.
float CoolingBuffer::calculate_layer_slowdown(std::vector<PerExtruderAdjustments> &per_extruder_adjustments)
{
    // Sort the extruders by an increasing slow_down_layer_time.
    // The layers with a lower slow_down_layer_time are slowed down
    // together with all the other layers with slow_down_layer_time above.
    std::vector<PerExtruderAdjustments*> by_slowdown_time;
    by_slowdown_time.reserve(per_extruder_adjustments.size());
    // Only insert entries, which are adjustable (have cooling enabled and non-zero stretchable time).
    // Collect total print time of non-adjustable extruders.
    float elapsed_time_total0 = 0.f;
    for (PerExtruderAdjustments &adj : per_extruder_adjustments) {
        // Curren total time for this extruder.
        adj.time_total  = adj.elapsed_time_total();
        // Maximum time for this extruder, when all extrusion moves are slowed down to min_extrusion_speed.
        adj.time_maximum = adj.maximum_time_after_slowdown(true);
        if (adj.cooling_slow_down_enabled && adj.lines.size() > 0) {
            by_slowdown_time.emplace_back(&adj);

            // For ConsistentSurface logic, prepare the non-adjustable segments
            if (adj.cooling_slowdown_logic == cslConsistentSurface) {
                // Initialize adjustable fields for all lines
                for (CoolingLine &line : adj.lines) {
                    if (line.type & CoolingLine::TYPE_ADJUSTABLE) {
                        line.adjustable_length = line.length;
                        line.adjustable_time = line.time;
                        line.adjustable_time_max = line.time_max;
                    }
                }
                // Create non-adjustable segments at the end of perimeter loops.
                adj.create_non_adjustable_segments(adj.cooling_perimeter_transition_distance);
            }

            // sorts the lines, also sets adj.time_non_adjustable
            adj.sort_lines_by_decreasing_feedrate();
        } else
            elapsed_time_total0 += adj.elapsed_time_total();
    }

    std::sort(by_slowdown_time.begin(), by_slowdown_time.end(),
        [](const PerExtruderAdjustments *adj1, const PerExtruderAdjustments *adj2)
            { return adj1->slow_down_layer_time < adj2->slow_down_layer_time; });

    for (auto cur_begin = by_slowdown_time.begin(); cur_begin != by_slowdown_time.end(); ++ cur_begin) {
        PerExtruderAdjustments &adj = *(*cur_begin);
        // Calculate the current adjusted elapsed_time_total over the non-finalized extruders.
        float total = elapsed_time_total0;
        for (auto it = cur_begin; it != by_slowdown_time.end(); ++ it)
            total += (*it)->time_total;
        float slow_down_layer_time = adj.slow_down_layer_time * 1.001f;
        if (total > slow_down_layer_time) {
            // The current total time is above the minimum threshold of the rest of the extruders, don't adjust anything.
        } else {
            // Adjust this and all the following (higher m_config.slow_down_layer_time) extruders.
            // Sum maximum slow down time as if everything was slowed down including the external perimeters.
            float max_time = elapsed_time_total0;
            for (auto it = cur_begin; it != by_slowdown_time.end(); ++ it)
                max_time += (*it)->time_maximum;
            if (max_time > slow_down_layer_time) {
                float time_stretch = slow_down_layer_time - total;
                if (adj.cooling_slowdown_logic == cslConsistentSurface) {
                    // ConsistentSurface: Two-phase slowdown
                    // Phase 1: Try slowing down only non-external perimeter features (infill, internal perimeters)
                    float remaining = extruder_range_slow_down_consistent_surface(
                        cur_begin, by_slowdown_time.end(), time_stretch, AdjustableFeatureType::None);
                    // Phase 2: if still not enough time, allow external perimeter slowdown.
                    if (remaining > 0.f) {
                        extruder_range_slow_down_consistent_surface(
                            cur_begin, by_slowdown_time.end(), remaining,
                            AdjustableFeatureType::ExternalPerimeters | AdjustableFeatureType::FirstInternalPerimeters);
                    }
                } 
                else {
                    extruder_range_slow_down_non_proportional(cur_begin, by_slowdown_time.end(), time_stretch);
                }
            } else {
                // Slow down to maximum possible.
                for (auto it = cur_begin; it != by_slowdown_time.end(); ++ it)
                    (*it)->slowdown_to_minimum_feedrate(true);
            }
        }
        elapsed_time_total0 += adj.elapsed_time_total();
    }

    return elapsed_time_total0;
}

// Append the "rest of line" comment to "out" with the cooling markers stripped.
// Byte-identical to the former std::string + boost::replace_all(comment, marker, "")
// chain: every occurrence of ";_EXTRUDE_SET_SPEED" (always) and, depending on the
// line type, ";_EXTERNAL_PERIMETER" / ";_WIPE" is removed, all other bytes pass
// through verbatim. All markers start with ';' and none contains another, so a
// single left-to-right scan at the original positions matches the sequential
// replace_all passes exactly.
static void append_comment_markers_stripped(GCodeString& out, std::string_view comment, bool strip_external_perimeter, bool strip_wipe)
{
    static constexpr std::string_view marker_set_speed = ";_EXTRUDE_SET_SPEED";
    static constexpr std::string_view marker_external  = ";_EXTERNAL_PERIMETER";
    static constexpr std::string_view marker_wipe      = ";_WIPE";
    size_t                            i                = 0;
    while (i < comment.size()) {
        // Copy everything up to the next ';' in one chunk.
        const size_t semicolon = comment.find(';', i);
        const size_t plain_end = (semicolon == std::string_view::npos) ? comment.size() : semicolon;
        if (plain_end > i)
            out.append(comment.data() + i, plain_end - i);
        if (semicolon == std::string_view::npos)
            break;
        // At a ';': drop the marker if it matches, otherwise emit the ';' verbatim.
        size_t marker_len = 0;
        if (comment.compare(semicolon, marker_set_speed.size(), marker_set_speed) == 0)
            marker_len = marker_set_speed.size();
        else if (strip_external_perimeter && comment.compare(semicolon, marker_external.size(), marker_external) == 0)
            marker_len = marker_external.size();
        else if (strip_wipe && comment.compare(semicolon, marker_wipe.size(), marker_wipe) == 0)
            marker_len = marker_wipe.size();
        if (marker_len > 0)
            i = semicolon + marker_len;
        else {
            out.append(';');
            i = semicolon + 1;
        }
    }
}

static void append_cooling_source_range(GCodeString& output, const GCodeString& source, size_t begin, size_t end)
{
    // Pack all selected ranges to keep output spans compact. This avoids
    // retaining source fragments and repeated downstream parse/write calls
    // for lines separated by removed cooling markers.
    output.append_copy(source, begin, end);
}

// Apply slow down over G-code lines stored in per_extruder_adjustments, enable fan if needed.
// Returns the adjusted G-code.
GCodeString CoolingBuffer::apply_layer_cooldown(
    // Source G-code for the current layer.
    const GCodeString& gcode,
    // ID of the current layer, used to disable fan for the first n layers.
    size_t layer_id,
    // Total time of this layer after slow down, used to control the fan.
    float layer_time,
    // Per extruder list of G-code lines and their cool down attributes.
    std::vector<PerExtruderAdjustments>& per_extruder_adjustments)
{
    // First sort the adjustment lines by of multiple extruders by their position in the source G-code.
    std::vector<const CoolingLine*> lines;
    {
        size_t n_lines = 0;
        for (const PerExtruderAdjustments &adj : per_extruder_adjustments)
            n_lines += adj.lines.size();
        lines.reserve(n_lines);
        for (const PerExtruderAdjustments &adj : per_extruder_adjustments)
            for (const CoolingLine &line : adj.lines)
                lines.emplace_back(&line);
        std::sort(lines.begin(), lines.end(), [](const CoolingLine *ln1, const CoolingLine *ln2) { return ln1->line_start < ln2->line_start; } );
    }
    // Second generate the adjusted G-code.
    GCodeString new_gcode(gcode.arena());
    bool overhang_fan_control= false;
    int  overhang_fan_speed   = 0;
    bool internal_bridge_fan_control= false; // ORCA: Add support for separate internal bridge fan speed control
    int  internal_bridge_fan_speed   = 0; // ORCA: Add support for separate internal bridge fan speed control
    bool supp_interface_fan_control= false;
    int  supp_interface_fan_speed = 0;
    bool ironing_fan_control= false; // ORCA: Add support for ironing fan speed control
    int  ironing_fan_speed   = 0; // ORCA: Add support for ironing fan speed control
    auto change_extruder_set_fan = [ this, layer_id, layer_time, &new_gcode,
        &overhang_fan_control, &overhang_fan_speed,
        &internal_bridge_fan_control, &internal_bridge_fan_speed,
        &supp_interface_fan_control, &supp_interface_fan_speed,
        &ironing_fan_control, &ironing_fan_speed
    ](bool immediately_apply) {
#define EXTRUDER_CONFIG(OPT) m_config.OPT.get_at(m_current_extruder)
        float fan_min_speed = get_value_at(m_config, m_config.fan_min_speed, ConfigFlowDomain::Filament, m_current_extruder);
        float fan_speed_new = EXTRUDER_CONFIG(reduce_fan_stop_start_freq) ? fan_min_speed : 0;
        //BBS
        int additional_fan_speed_new = get_value_at(m_config, m_config.additional_cooling_fan_speed, ConfigFlowDomain::Filament, m_current_extruder);
        int close_fan_the_first_x_layers = EXTRUDER_CONFIG(close_fan_the_first_x_layers);
        // Is the fan speed ramp enabled?
        int full_fan_speed_layer = EXTRUDER_CONFIG(full_fan_speed_layer);
        supp_interface_fan_speed = EXTRUDER_CONFIG(support_material_interface_fan_speed);

        if (close_fan_the_first_x_layers <= 0 && full_fan_speed_layer > 0) {
            // When ramping up fan speed from close_fan_the_first_x_layers to full_fan_speed_layer, force close_fan_the_first_x_layers above zero,
            // so there will be a zero fan speed at least at the 1st layer.
            close_fan_the_first_x_layers = 1;
        }
        if (int(layer_id) >= close_fan_the_first_x_layers) {
            float   fan_max_speed             = get_value_at(m_config, m_config.fan_max_speed, ConfigFlowDomain::Filament, m_current_extruder);
            float slow_down_layer_time = float(EXTRUDER_CONFIG(slow_down_layer_time));
            float fan_cooling_layer_time      = float(EXTRUDER_CONFIG(fan_cooling_layer_time));
            //BBS: always enable the fan speed interpolation according to layer time
            //if (EXTRUDER_CONFIG(cooling)) {
                if (layer_time < slow_down_layer_time) {
                    // Layer time very short. Enable the fan to a full throttle.
                    fan_speed_new = fan_max_speed;
                } else if (layer_time < fan_cooling_layer_time) {
                    // Layer time quite short. Enable the fan proportionally according to the current layer time.
                    assert(layer_time >= slow_down_layer_time);
                    double t = (layer_time - slow_down_layer_time) / (fan_cooling_layer_time - slow_down_layer_time);
                    fan_speed_new = int(floor(t * fan_min_speed + (1. - t) * fan_max_speed) + 0.5);
                }
            //}
            overhang_fan_speed   = EXTRUDER_CONFIG(overhang_fan_speed);
            if (int(layer_id) >= close_fan_the_first_x_layers && int(layer_id) + 1 < full_fan_speed_layer) {
                // Ramp up the fan speed from close_fan_the_first_x_layers to full_fan_speed_layer.
                float factor = float(int(layer_id + 1) - close_fan_the_first_x_layers) / float(full_fan_speed_layer - close_fan_the_first_x_layers);
                fan_speed_new    = std::clamp(int(float(fan_speed_new) * factor + 0.5f), 0, 255);
                overhang_fan_speed = std::clamp(int(float(overhang_fan_speed) * factor + 0.5f), 0, 255);
            }
            supp_interface_fan_speed = EXTRUDER_CONFIG(support_material_interface_fan_speed);
            supp_interface_fan_control = supp_interface_fan_speed >= 0;

            overhang_fan_control = overhang_fan_speed > fan_speed_new;
            
            // ORCA: Add support for separate internal bridge fan speed control
            internal_bridge_fan_speed   = EXTRUDER_CONFIG(internal_bridge_fan_speed);
            internal_bridge_fan_control = internal_bridge_fan_speed >=0;
            
            if( internal_bridge_fan_speed < 0 ) { // ORCA: Backwards compatibility setting for Orca internal bridge fan speed setting - if set at -1 (which is the default) use the overhang fan speed settings.
                internal_bridge_fan_speed = overhang_fan_speed;
                internal_bridge_fan_control = overhang_fan_control;
            }

            // ORCA: Add support for ironing fan speed control
            ironing_fan_speed   = EXTRUDER_CONFIG(ironing_fan_speed);
            ironing_fan_control = ironing_fan_speed >= 0;
#undef EXTRUDER_CONFIG
            
        } else {
            overhang_fan_control = false;
            overhang_fan_speed   = 0;
            fan_speed_new      = 0;
            additional_fan_speed_new = 0;
            supp_interface_fan_control = false; 
            supp_interface_fan_speed   = 0;
            internal_bridge_fan_control = false; // ORCA: Add support for separate internal bridge fan speed control
            internal_bridge_fan_speed = 0; // ORCA: Add support for separate internal bridge fan speed control
            ironing_fan_control = false; // ORCA: Add support for ironing fan speed control
            ironing_fan_speed = 0; // ORCA: Add support for ironing fan speed control
        }
        if (fan_speed_new != m_fan_speed || (immediately_apply && m_current_fan_speed != fan_speed_new)) {
            m_fan_speed = fan_speed_new;
            m_current_fan_speed = fan_speed_new;
            if (immediately_apply)
                new_gcode  += GCodeWriter::set_fan(m_config.gcode_flavor, m_fan_speed);
        }
        //BBS
        if (additional_fan_speed_new != m_additional_fan_speed) {
            m_additional_fan_speed = additional_fan_speed_new;
            if (immediately_apply && m_config.auxiliary_fan.value)
                new_gcode += GCodeWriter::set_additional_fan(m_additional_fan_speed);
        }
    };

    // Current read position as a global byte offset into "gcode".
    size_t              pos               = 0;
    int                 current_feedrate  = 0;
    change_extruder_set_fan(true);

    // Orca: Reduce set fan commands by deferring the GCodeWriter::set_fan calls. Inspired by SuperSlicer
    // define fan_speed_change_requests and initialize it with all possible types fan speed change requests
    std::unordered_map<int, bool> fan_speed_change_requests = {{CoolingLine::TYPE_OVERHANG_FAN_START, false},
                                                               {CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START, false}, // ORCA: Add support for separate internal bridge fan speed control
                                                               {CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START, false},
                                                               {CoolingLine::TYPE_IRONING_FAN_START, false}, // ORCA: Add support for ironing fan speed control
                                                               {CoolingLine::TYPE_FORCE_RESUME_FAN, false}};
    bool need_set_fan = false;

    for (const CoolingLine *line : lines) {
        const size_t line_start = line->line_start;
        const size_t line_end   = line->line_end;
        if (line_start > pos)
            // Append the segment between the previous line and this one, possibly
            // spanning block boundaries.
            append_cooling_source_range(new_gcode, gcode, pos, line_start);
        if (line->type & CoolingLine::TYPE_SET_TOOL) {
            unsigned int new_extruder = 0;
            // A line never crosses a block boundary (I1), so a contiguous view is safe.
            std::string_view lv  = gcode.view_at(line_start, line_end - line_start);
            auto             ret = std::from_chars(lv.data() + m_toolchange_prefix.size(), lv.data() + lv.size(), new_extruder);
            if (std::errc::invalid_argument != ret.ec) {
                if (new_extruder != m_current_extruder) {
                    m_current_extruder = new_extruder;
                    change_extruder_set_fan(true);
                }
            }
            append_cooling_source_range(new_gcode, gcode, line_start, line_end);
        } else if (line->type & CoolingLine::TYPE_OVERHANG_FAN_START) {
            if (overhang_fan_control && !fan_speed_change_requests[CoolingLine::TYPE_OVERHANG_FAN_START]) {
                need_set_fan = true;
                fan_speed_change_requests[CoolingLine::TYPE_OVERHANG_FAN_START] = true;
           }
        } else if (line->type & CoolingLine::TYPE_OVERHANG_FAN_END) {
            if (overhang_fan_control && fan_speed_change_requests[CoolingLine::TYPE_OVERHANG_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_OVERHANG_FAN_START] = false;
            }
            need_set_fan = true;
        } else if (line->type & CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START) { // ORCA: Add support for separate internal bridge fan speed control
            if (internal_bridge_fan_control && !fan_speed_change_requests[CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START]) {
                need_set_fan = true;
                fan_speed_change_requests[CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START] = true;
           }
        } else if (line->type & CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_END) { // ORCA: Add support for separate internal bridge fan speed control
            if (internal_bridge_fan_control && fan_speed_change_requests[CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START] = false;
            }
            need_set_fan = true;
        } else if (line->type & CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START) {
            if (supp_interface_fan_control && !fan_speed_change_requests[CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START] = true;
                need_set_fan = true;
            }
        } else if (line->type & CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_END) {
            if (supp_interface_fan_control && fan_speed_change_requests[CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START] = false;
            }
            need_set_fan = true;
        } else if (line->type & CoolingLine::TYPE_IRONING_FAN_START) {
            if (ironing_fan_control && !fan_speed_change_requests[CoolingLine::TYPE_IRONING_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_IRONING_FAN_START] = true;
                need_set_fan = true;
            }
        } else if (line->type & CoolingLine::TYPE_IRONING_FAN_END) {
            if (ironing_fan_control && fan_speed_change_requests[CoolingLine::TYPE_IRONING_FAN_START]) {
                fan_speed_change_requests[CoolingLine::TYPE_IRONING_FAN_START] = false;
            }
            need_set_fan = true;
        } else if (line->type & CoolingLine::TYPE_FORCE_RESUME_FAN) {
            // check if any fan speed change request is active
            if (m_fan_speed != -1 && !std::any_of(fan_speed_change_requests.begin(), fan_speed_change_requests.end(), [](const std::pair<int, bool>& p) { return p.second; })){
                fan_speed_change_requests[CoolingLine::TYPE_FORCE_RESUME_FAN] = true;
                need_set_fan = true;
            } else if (m_current_fan_speed != -1) {
                // Another fan request is active (an internal bridge cut short by a tool change, say). The custom G-code
                // before this line may still have changed the fan (a tool change prime that cools its strand), so put
                // it back to the speed it had before that G-code.
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_current_fan_speed);
            }
            if (m_additional_fan_speed != -1 && m_config.auxiliary_fan.value)
                new_gcode += GCodeWriter::set_additional_fan(m_additional_fan_speed);
        }
        else if (line->type & CoolingLine::TYPE_EXTRUDE_END) {
            // Just remove this comment.
        } else if (line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_WIPE | CoolingLine::TYPE_HAS_F)) {
            // This line is a G0/G1/G2/G3 word never crossing a block boundary (I1):
            // take a contiguous zero-copy view of it. lv includes the trailing '\n'.
            const std::string_view lv = gcode.view_at(line_start, line_end - line_start);
            // Find the start of a comment, or roll to the end of line.
            size_t end_idx = 0;
            for (; end_idx < lv.size() && lv[end_idx] != ';'; ++end_idx)
                ;
            size_t end_pos = line_start + end_idx;
            // Find the 'F' word: the first " F" starting at line_start + 2. The search is
            // bounded to this line; the former strstr() ran past the line end, relying on
            // the NUL terminator of the whole buffer (every marked line emitted by this
            // slicer carries its F word, so the found position is identical).
            size_t fpos_idx = lv.substr(0, end_idx).find(" F", 2);
            if (fpos_idx == std::string_view::npos) {
                // A marker in custom G-code need not have a feedrate word.
                // Preserve the command and clean only its internal markers.
                new_gcode.append(lv.data(), end_idx);
                append_comment_markers_stripped(new_gcode, lv.substr(end_idx), (line->type & CoolingLine::TYPE_EXTERNAL_PERIMETER) != 0,
                                                (line->type & CoolingLine::TYPE_WIPE) != 0);
                pos = line_end;
                continue;
            }
            // First char of the F value (just past the 'F').
            const size_t fpos_pos     = std::min(line_start + fpos_idx + 2, line_end);
            int          new_feedrate = current_feedrate;
            // Modify the F word of the current G-code line.
            bool modify = false;
            // Remove the F word from the current G-code line.
            bool remove  = false;
            new_feedrate = line->slowdown ? int(floor(60. * line->feedrate + 0.5)) :
                                            atoi_in_line(lv.substr(std::min(fpos_idx + 2, lv.size())));
            if (new_feedrate == current_feedrate) {
                // No need to change the F value.
                if ((line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_WIPE)) || line->length == 0.)
                    // Feedrate does not change and this line does not move the print head. Skip the complete G-code line including the G-code comment.
                    end_idx = lv.size();
                else
                    // Remove the feedrate from the G0/G1 line. The G-code line may become empty!
                    remove = true;
            } else if (line->slowdown) {
                // The F value will be overwritten.
                modify = true;
            } else {
                // The F value is different from current_feedrate, but not slowed down, thus the G-code line will not be modified.
                current_feedrate = new_feedrate;
                if ((line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_WIPE)) == 0) {
                    // No cooling markers need stripping. Append the complete unchanged
                    // line in one range instead of joining command and comment copies.
                    append_cooling_source_range(new_gcode, gcode, line_start, line_end);
                    end_idx = lv.size();
                } else {
                    // The command is unchanged, but its cooling markers are removed below.
                    append_cooling_source_range(new_gcode, gcode, line_start, end_pos);
                }
            }
            if (modify || remove) {
                if (modify) {
                    // Replace the feedrate.
                    append_cooling_source_range(new_gcode, gcode, line_start, fpos_pos);
                    current_feedrate = new_feedrate;
                    char buf[64];
                    int  buf_len = snprintf(buf, sizeof(buf), "%d", int(current_feedrate));
                    new_gcode.append(buf, buf_len);
                } else {
                    // Remove the feedrate word.
                    // Roll the index before the 'F' word (onto the space of " F").
                    size_t f_idx = fpos_idx;
                    for (; f_idx > 0 && (lv[f_idx] == ' ' || lv[f_idx] == '\t'); --f_idx)
                        ;

                    if ((f_idx == 1) && lv[0] == 'G' && (lv[1] == '1' || lv[1] == '0')) {
                        // BBS: only remain "G1" or "G0" of this line after remove 'F' part, don't save
                    } else {
                        // Append up to the F word, without the trailing whitespace.
                        append_cooling_source_range(new_gcode, gcode, line_start, line_start + f_idx + 1);
                    }
                }
                // Skip the non-whitespaces of the F parameter up the comment or end of line.
                size_t fpos = fpos_idx + 2;
                for (; fpos < end_idx && lv[fpos] != ' ' && lv[fpos] != ';' && lv[fpos] != '\n'; ++fpos)
                    ;
                // Append the rest of the line without the comment.
                if (fpos < end_idx)
                    // The G-code line is not empty yet. Emit the rest of it.
                    append_cooling_source_range(new_gcode, gcode, line_start + fpos, end_pos);
                else if (remove && new_gcode.equals("G1")) {
                    // The G-code line only contained the F word, now it is empty. Remove it completely including the comments.
                    new_gcode.rewind_to(new_gcode.size() - 2);
                    end_idx = lv.size();
                    end_pos = line_end;
                }
            }
            // Process the rest of the line.
            if (end_idx < lv.size()) {
                if (line->type & (CoolingLine::TYPE_ADJUSTABLE | CoolingLine::TYPE_EXTERNAL_PERIMETER | CoolingLine::TYPE_WIPE)) {
                    // Process comments, remove ";_EXTRUDE_SET_SPEED", ";_EXTERNAL_PERIMETER", ";_WIPE"
                    append_comment_markers_stripped(new_gcode, lv.substr(end_idx), (line->type & CoolingLine::TYPE_EXTERNAL_PERIMETER) != 0,
                                                    (line->type & CoolingLine::TYPE_WIPE) != 0);
                } else {
                    // Just attach the rest of the source line.
                    append_cooling_source_range(new_gcode, gcode, end_pos, line_end);
                }
            }
        } else {
            append_cooling_source_range(new_gcode, gcode, line_start, line_end);
        }

        if (need_set_fan) {
            if (fan_speed_change_requests[CoolingLine::TYPE_OVERHANG_FAN_START]){
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, overhang_fan_speed);
                m_current_fan_speed = overhang_fan_speed;
            } else if (fan_speed_change_requests[CoolingLine::TYPE_INTERNAL_BRIDGE_FAN_START]){ // ORCA: Add support for separate internal bridge fan speed control
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, internal_bridge_fan_speed);
                m_current_fan_speed = internal_bridge_fan_speed;
            }
            else if (fan_speed_change_requests[CoolingLine::TYPE_SUPPORT_INTERFACE_FAN_START]){
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, supp_interface_fan_speed);
                m_current_fan_speed = supp_interface_fan_speed;
            }
            else if (fan_speed_change_requests[CoolingLine::TYPE_IRONING_FAN_START]){
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, ironing_fan_speed);
                m_current_fan_speed = ironing_fan_speed;
            }
            else if(fan_speed_change_requests[CoolingLine::TYPE_FORCE_RESUME_FAN] && m_current_fan_speed != -1){
                new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_current_fan_speed);
                fan_speed_change_requests[CoolingLine::TYPE_FORCE_RESUME_FAN] = false;
            } else {
                if (m_current_fan_speed != m_fan_speed) {
                    new_gcode += GCodeWriter::set_fan(m_config.gcode_flavor, m_fan_speed);
                    m_current_fan_speed = m_fan_speed;
                }
            }
            need_set_fan = false;
        }
        pos = line_end;
    }
    if (pos < gcode.size())
        append_cooling_source_range(new_gcode, gcode, pos, gcode.size());

    return new_gcode;
}

} // namespace Slic3r
