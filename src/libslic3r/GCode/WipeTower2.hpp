// Orca: WipeTower2 for all non bbl printers, support all MMU device and toolchanger

#ifndef WipeTower2_
#define WipeTower2_

#include <cmath>
#include <cstddef>
#include <limits>
#include <math.h>
#include <string>
#include <sstream>
#include <utility>
#include <algorithm>
#include <vector>

#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "WipeTower.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/PrintConfig.hpp"
namespace Slic3r
{

class WipeTowerWriter2;
class PrintRegionConfig;
class ConfigBase;

class WipeTower2
{
public:
    static const std::string never_skip_tag() { return "_GCODE_WIPE_TOWER_NEVER_SKIP_TAG"; }
    // Marks the wait-for-temp-on-wipe-tower M109 so the interface-temp deduplication pass
    // in WipeTowerIntegration::append_tcr2 does not strip it.
    static const std::string wait_for_temp_tag() { return ";_WAIT_FOR_TEMP_ON_WIPE_TOWER"; }
	static std::pair<double, double> get_wipe_tower_cone_base(double width, double height, double depth, double angle_deg);
	// First-layer outline of a cone-wall tower in tower-local (scaled) coordinates: body box
	// unioned with the cone's base ellipse — the model first_layer_wipe_tower_corners uses,
	// and generate_support_cone_wall stays within it. Brim not included.
	static Polygon cone_base_polygon(double width, double depth, double height, double angle_deg);
	static std::vector<std::vector<float>> extract_wipe_volumes(const ConfigBase& config);
	// Estimated total flush volume of a SEMM print with the given number of filaments,
	// used to reserve wipe tower space before the tower is generated.
	static float estimate_semm_flush_volume(const ConfigBase& config, size_t filaments_cnt);

    
    // Construct ToolChangeResult from current state of WipeTower2 and WipeTowerWriter2.
    // WipeTowerWriter2 is moved from !
    WipeTower::ToolChangeResult construct_tcr(WipeTowerWriter2& writer,
                                   bool priming,
                                   size_t old_tool,
								   bool is_finish,
                                   bool is_contact = false) const;

    // Whether this print cuts wall openings ("skip points") at the toolchange entries.
    // Shared with the entry routing in GCode.cpp so the router and the tower agree.
    static bool use_gap_wall(const PrintConfig& config);

    // Whether the blocking toolchange temperature wait moves onto the wipe tower.
    // Shared with the defer flag in GCode.cpp append_tcr2 so the deferral and the
    // tower's tagged M109 can never disagree.
    static bool wait_for_temp_enabled(const PrintConfig& config);

    // The depth one tool change reserves on the tower (set_toolchange()), from the geometry alone,
    // so the pre-slice footprint estimate (WipeTowerEstimate) reserves what the tower will print.
    struct ToolChangeGeometry
    {
        float tower_width                      = 0.f; // the box width
        float widest_line_width                = 0.f; // the wall line, the widest tool's
        float layer_height                     = 0.f;
        float old_line_width                   = 0.f; // the ramming tool's line
        float ramming_line_width_multiplicator = 1.f;
        float ramming_step_multiplicator       = 1.f;
        float ramming_volume                   = 0.f;
        bool  ramming                          = false; // whether the unload rams at all
        bool  boundary_wipe_start              = false; // the wipe restarts on a fresh row below the ram band
        float new_line_width                   = 0.f;  // the purging tool's line and row pitch
        float wipe_volume                      = 0.f;
        float extra_flow                       = 1.f;
        float extra_spacing_wipe               = 1.f; // row pitch factor of the purge (extra_flow on the first layer)
        float extra_spacing_ramming            = 1.f;
    };
    struct ToolChangeDepth
    {
        float ramming_depth   = 0.f;
        float first_wipe_line = 0.f;
        float wiping_depth    = 0.f; // whole rows of the purging tool
        bool  narrow          = false; // at most one purge line beside the ramming lines: rows of one line
        float total() const { return ramming_depth + wiping_depth; }
    };
    static ToolChangeDepth toolchange_depth(const ToolChangeGeometry &geometry);

	// x			-- x coordinates of wipe tower in mm ( left bottom corner )
	// y			-- y coordinates of wipe tower in mm ( left bottom corner )
	// width		-- width of wipe tower in mm ( default 60 mm - leave as it is )
	// wipe_area	-- space available for one toolchange in mm
    WipeTower2(const PrintConfig& config,
	          const PrintRegionConfig& default_region_config,
			  int plate_idx, Vec3d plate_origin,
			  const std::vector<std::vector<float>>& wiping_matrix,
			  size_t initial_tool);

	// Set the extruder properties.
    void set_extruder(size_t idx, const PrintConfig& config);
    // Snapmaker Orca: per filament, the slot of the process table its travel, first layer, infill
    // and perimeter speeds are read at (Print::process_slot_of_filament); set before set_extruder().
    // Without it set_extruder() reads the filament's tool head.
    void set_filament_slots(const std::vector<size_t> &slots) { m_filament_slot = slots; }

	// Appends into internal structure m_plan containing info about the future wipe tower
	// to be used before building begins. The entries must be added ordered in z.
    void plan_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume = 0.f);
    void plan_local_z_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume = 0.f);
    void plan_local_z_reserve(float z_par, float layer_height_par, size_t reserve_slot_count, float wipe_volume = 0.f);

	// Iterates through prepared m_plan, generates ToolChangeResults and appends them to "result"
	void generate(std::vector<std::vector<WipeTower::ToolChangeResult>> &result,
                  std::vector<std::vector<WipeTower::ToolChangeResult>> &local_z_result);

    float get_depth() const { return m_wipe_tower_depth; }
	std::vector<std::pair<float, float>> get_z_and_depth_pairs() const;
    std::vector<std::vector<WipeTower::box_coordinates>> get_local_z_reserve_boxes() const;
    float get_brim_width() const { return m_wipe_tower_brim_width_real; }
	float get_wipe_tower_height() const { return m_wipe_tower_height; }
    // ORCA: Match WipeTower API used by Print skirt/brim planning.
    // Returned bounding box is in WIPE-TOWER-LOCAL coordinates (before placement on the bed).
    // Computed from the actual first-layer polygon (including brim), like WipeTower::get_bbx().
    BoundingBoxf get_bbx() const {
        if (m_first_layer_bbx.defined)
            return m_first_layer_bbx;
        // Fallback: nominal rectangle (used if generate() hasn't run yet)
        const float brim = m_wipe_tower_brim_width_real;
        return BoundingBoxf(Vec2d(-brim, -brim), Vec2d(double(m_wipe_tower_width) + brim, double(m_wipe_tower_depth) + brim));
    }
    // Tower-local shift that puts the rib wall's first-layer min corner at the configured
    // tower position, like WipeTower::get_rib_offset(). Zero unless the rib wall is used.
    Vec2f get_rib_offset() const { return m_rib_offset; }
    float get_rib_width() const { return m_rib_width; }
    float get_rib_length() const { return m_rib_length; }

	// Switch to a next layer.
	void set_layer(
		// Print height of this layer.
		float print_z,
		// Layer height, used to calculate extrusion the rate.
		float layer_height,
		// Maximum number of tool changes on this layer or the layers below.
		size_t max_tool_changes,
		// Is this the first layer of the print? In that case print the brim first. (OBSOLETE)
		bool /*is_first_layer*/,
		// Is this the last layer of the waste tower?
		bool is_last_layer)
	{
		m_z_pos 				= print_z;
		m_layer_height			= layer_height;
		m_depth_traversed  = 0.f;
        m_current_layer_finished = false;
        m_prev_layer_had_interface = m_current_layer_has_interface;

		
        // Advance m_layer_info iterator, making sure we got it right
		while (!m_plan.empty() && m_layer_info->z < print_z - WT_EPSILON && m_layer_info+1 != m_plan.end())
			++m_layer_info;
        m_current_layer_has_interface = (m_layer_info != m_plan.end()) && (m_layer_info->toolchanges_depth() > WT_EPSILON);

		//m_current_shape = (! this->is_first_layer() && m_current_shape == SHAPE_NORMAL) ? SHAPE_REVERSED : SHAPE_NORMAL;
        m_current_shape = SHAPE_NORMAL;
		if (this->is_first_layer()) {
            m_num_layer_changes = 0;
            m_num_tool_changes 	= 0;
        } else
            ++ m_num_layer_changes;
		
		// Calculate extrusion flow from desired line width, nozzle diameter, filament diameter and layer_height:
		m_extrusion_flow = extrusion_flow(layer_height);

        // Orca: with volumetric speeds, a speed is its flow divided by this layer's line cross section.
        for (size_t tool = 0; tool < m_filpar.size(); ++tool) {
            FilamentParameters &filpar     = m_filpar[tool];
            const float         mm3_per_mm = layer_height * (tool_perimeter_width(tool) - layer_height * (1.f - float(M_PI) / 4.f));
            if (filpar.infill_volumetric_flow > 0.f)
                filpar.infill_speed = filpar.infill_volumetric_flow / mm3_per_mm;
            if (filpar.perimeter_volumetric_flow > 0.f)
                filpar.perimeter_speed = filpar.perimeter_volumetric_flow / mm3_per_mm;
            if (filpar.first_layer_volumetric_flow > 0.f)
                filpar.first_layer_speed = filpar.first_layer_volumetric_flow / mm3_per_mm;
        }
	}

	// Return the wipe tower position.
	const Vec2f& 		 position() const { return m_wipe_tower_pos; }
	// Return the wipe tower width.
	float     		 width()    const { return m_wipe_tower_width; }
	// The wipe tower is finished, there should be no more tool changes or wipe tower prints.
	bool 	  		 finished() const { return m_max_color_changes == 0; }

	// Returns gcode to prime the nozzles at the front edge of the print bed.
	std::vector<WipeTower::ToolChangeResult> prime(
		// print_z of the first layer.
		float 						first_layer_height, 
		// Extruder indices, in the order to be primed. The last extruder will later print the wipe tower brim, print brim and the object.
		const std::vector<unsigned int> &tools,
		// If true, the last priming are will be the same as the other priming areas, and the rest of the wipe will be performed inside the wipe tower.
		// If false, the last priming are will be large enough to wipe the last extruder sufficiently.
		bool 						last_wipe_inside_wipe_tower);

	// Returns gcode for a toolchange and a final print head position.
	// On the first layer, extrude a brim around the future wipe tower first.
    WipeTower::ToolChangeResult tool_change(size_t new_tool);
    WipeTower::ToolChangeResult local_z_tool_change(size_t new_tool, const WipeTower::box_coordinates& cleaning_box, float wipe_volume);
    void set_current_tool(size_t tool) { m_current_tool = tool; }

	// Fill the unfilled space with a sparse infill.
	// Call this method only if layer_finished() is false.
	WipeTower::ToolChangeResult finish_layer();

	// Is the current layer finished?
	bool 			 layer_finished() const {
        return m_current_layer_finished;
	}

    std::vector<float> get_used_filament() const { return m_used_filament_length; }
    std::vector<std::pair<float, std::vector<float>>> get_used_filament_until_layer() const { return m_used_filament_length_until_layer; }
    int get_number_of_toolchanges() const { return m_num_tool_changes; }

    struct FilamentParameters {
        std::string 	    material = "PLA";
        bool                is_soluble = false;
        bool                is_support = false;
        int  			    temperature = 0;
        int  			    first_layer_temperature = 0;
        int                 interface_print_temperature = 0;
        float               loading_speed = 0.f;
        float               loading_speed_start = 0.f;
        float               unloading_speed = 0.f;
        float               unloading_speed_start = 0.f;
        float               delay = 0.f ;

		float               filament_stamping_loading_speed = 0.f;
		float               filament_stamping_distance = 0.f;

        int                 cooling_moves = 0;
        float               cooling_initial_speed = 0.f;
        float               cooling_final_speed = 0.f;
        float               ramming_line_width_multiplicator = 1.f;
        float               ramming_step_multiplicator = 1.f;
        float               max_e_speed = std::numeric_limits<float>::max();
        std::vector<float>  ramming_speed;
        float               nozzle_diameter;
        // ORCA: tower line width this tool extrudes (nozzle_diameter * Width_To_Nozzle_Ratio).
        float               perimeter_width = 0.f;
        float               filament_area;
		bool			    multitool_ramming;
		float               multitool_ramming_time = 0.f;
		float               multitool_ramming_volume = 0.f;
		float               filament_minimal_purge_on_wipe_tower = 0.f;
        // Pressure advance the slicer sets for this filament (enable_pressure_advance), restored
        // after the ramming override; negative when the firmware manages the value.
        float               pressure_advance = -1.f;
        float               retract_length;
        float               retract_speed;
        float               tower_interface_pre_extrusion_dist = 0.f;
        float               tower_interface_pre_extrusion_length = 0.f;
        float               tower_ironing_area = 4.f;
        float               tower_interface_purge_length = 0.f;
        // Snapmaker Orca: the speeds the tower prints this filament with, read in the slot of the
        // tool head that holds it (set_extruder): travel and first layer from the print config,
        // sparse infill and inner wall from the region config the constructor keeps per head.
        float               travel_speed = 0.f;
        float               infill_speed = 0.f;
        float               perimeter_speed = 0.f;
        float               first_layer_speed = 0.f;
        // Volumetric flows (mm³/s) set_layer() derives the speeds above from, 0 without volumetric speeds.
        float               infill_volumetric_flow = 0.f;
        float               perimeter_volumetric_flow = 0.f;
        float               first_layer_volumetric_flow = 0.f;
        // Tallest layer this filament's nozzle can lay down; caps the sparse layer combination.
        float               max_layer_height = 0.f;
    };

    const std::map<float, Polylines>& get_outer_wall() const { return m_outer_wall; }

private:
    struct WipeTowerInfo;

	enum wipe_shape // A fill-in direction
	{
		SHAPE_NORMAL = 1,
		SHAPE_REVERSED = -1
	};

    const float Width_To_Nozzle_Ratio = 1.25f; // desired line width (oval) in multiples of nozzle diameter - may not be actually neccessary to adjust
    const float WT_EPSILON            = 1e-3f;
    float filament_area() const {
        return m_filpar[0].filament_area; // all extruders are assumed to have the same filament diameter at this point
    }
    // Line width the given tool extrudes on the tower; m_perimeter_width (widest nozzle) keeps the geometric layout: line spacing, box sizes, depth planning.
    float tool_perimeter_width(size_t tool) const {
        return tool < m_filpar.size() && m_filpar[tool].perimeter_width > 0.f ? m_filpar[tool].perimeter_width : m_perimeter_width;
    }

	bool   m_change_pressure         = true;
    float  m_change_pressure_value   = 0.0;
    float  m_ramming_width_ratio     = 2.0;
	bool   m_semm               = true; // Are we using a single extruder multimaterial printer?
	bool   m_enable_filament_ramming = true;
	bool   m_is_mk4mmu3         = false;
	std::string m_printer_model;    // Printer model name (e.g., "Snapmaker U1")
    int    m_wipe_tower_filament = 0;   // 1-based config value, 0 means auto
    Vec2f  m_wipe_tower_pos; 			// Left front corner of the wipe tower in mm.
	float  m_wipe_tower_width; 			// Width of the wipe tower.
	float  m_wipe_tower_depth 	= 0.f; 	// Depth of the wipe tower
	float  m_wipe_tower_height  = 0.f;
	float  m_wipe_tower_cone_angle = 0.f;
    float  m_wipe_tower_brim_width      = 0.f; 	// Width of brim (mm) from config
    float  m_wipe_tower_brim_width_real = 0.f; 	// Width of brim (mm) after generation
    bool   m_prime_tower_brim_chamfer          = true;   // Enable/disable brim chamfer
    float  m_prime_tower_brim_chamfer_max_width = 4.f;   // Max chamfer width (mm)
    BoundingBoxf m_first_layer_bbx;              // Actual first-layer bounding box (incl. brim/ribs)
	float  m_wipe_tower_rotation_angle = 0.f; // Wipe tower rotation angle in degrees (with respect to x axis)
    float  m_internal_rotation  = 0.f;
	float  m_y_shift			= 0.f;  // y shift passed to writer
	float  m_z_pos 				= 0.f;  // Current Z position.
	float  m_layer_height 		= 0.f; 	// Current layer height.
	size_t m_max_color_changes 	= 0; 	// Maximum number of color changes per layer.
    int    m_old_temperature    = -1;   // To keep track of what was the last temp that we set (so we don't issue the command when not neccessary)
    // Snapmaker Orca: the region config's sparse infill and inner wall speeds and volumetric flows,
    // one slot per tool head, read per filament by set_extruder(). The speeds themselves live in
    // m_filpar and are read through the accessors below for the tool the tower prints with at that point.
    std::vector<double> m_head_infill_speed;
    std::vector<double> m_head_perimeter_speed;
    std::vector<FloatOrPercent> m_head_infill_volumetric_flow;
    std::vector<FloatOrPercent> m_head_perimeter_volumetric_flow;
    std::vector<size_t> m_filament_slot;
    float  m_wipe_tower_max_purge_speed   = 90.f;
    float  travel_speed() const      { return m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].travel_speed : 0.f; }
    float  infill_speed() const      { return m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].infill_speed : 80.f; }
    float  perimeter_speed() const   { return m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].perimeter_speed : 80.f; }
    float  first_layer_speed() const { return m_current_tool < m_filpar.size() ? m_filpar[m_current_tool].first_layer_speed : 30.f; }
    size_t m_first_layer_idx    = size_t(-1);
    bool   m_enable_tower_interface_features = false;
    bool   m_enable_tower_interface_cooldown_during_tower = false;
    bool   m_wait_for_temp_on_wipe_tower = false;
    bool   m_prev_layer_had_interface = false;
    bool   m_current_layer_has_interface = false;

	int m_wall_type;
    bool   m_used_fillet                  = true;
    float  m_rib_width                    = 10;
    float  m_extra_rib_length             = 0;
    float  m_rib_length                   = 0;
    Vec2f  m_rib_offset                   = Vec2f::Zero();
    bool   m_use_gap_wall                 = false;
    // Per plan layer, each toolchange's entry position (tower-local, un-shifted frame):
    // where the wall is cut open so the entry travel does not cross the printed wall.
    // Filled by compute_wall_skip_points() once the plan is final.
    std::vector<std::vector<Vec2f>> m_wall_skip_points;

    bool   m_enable_arc_fitting           = false;
    std::map<float, Polylines> m_outer_wall; // for wipe tower out wall and brim

	// G-code generator parameters.
    float           m_cooling_tube_retraction   = 0.f;
    float           m_cooling_tube_length       = 0.f;
    float           m_parking_pos_retraction    = 0.f;
    float           m_extra_loading_move        = 0.f;
    float           m_bridging                  = 0.f;
    bool            m_sparse_layers_skipped     = false;
    bool            m_sparse_layers_combined    = false;
    bool            m_set_extruder_trimpot      = false;
    bool            m_adhesion                  = true;
    GCodeFlavor     m_gcode_flavor;

    // Bed properties
    enum {
        RectangularBed,
        CircularBed,
        CustomBed
    } m_bed_shape;
    float m_bed_width; // width of the bed bounding box
    Vec2f m_bed_bottom_left; // bottom-left corner coordinates (for rectangular beds)
    Polygon m_bed_polygon; // printable_area contour (scaled)

	float m_perimeter_width = 0.4f * Width_To_Nozzle_Ratio; // Width of an extrusion line, also a perimeter spacing for 100% infill.
	float m_extrusion_flow = 0.038f; //0.029f;// Extrusion flow is derived from m_perimeter_width, layer height and filament diameter.

	// Extruder specific parameters.
    std::vector<FilamentParameters> m_filpar;

	// State of the wipe tower generator.
	unsigned int m_num_layer_changes = 0; // Layer change counter for the output statistics.
	unsigned int m_num_tool_changes  = 0; // Tool change change counter for the output statistics.

	// A fill-in direction (positive Y, negative Y) alternates with each layer.
	wipe_shape   	m_current_shape = SHAPE_NORMAL;
    size_t 	m_current_tool  = 0;
    const std::vector<std::vector<float>> wipe_volumes;

	float           m_depth_traversed = 0.f; // Current y position at the wipe tower.
    bool            m_current_layer_finished = false;
	bool 			m_left_to_right   = true;
	float			m_extra_flow      = 1.f;
	float			m_extra_spacing_wipe    = 1.f;
	float			m_extra_spacing_ramming = 1.f;
    float           m_local_z_wipe_tower_purge_lines = 3.f;

    bool is_first_layer() const { return size_t(m_layer_info - m_plan.begin()) == m_first_layer_idx; }

    // Purge row lattice of toolchange_Wipe() for the purging tool: row pitch and extrusion width. Both
    // follow the tool's own line width, so a thin head's purge stays dense and the tower is sized for it.
    float wipe_row_spacing(size_t tool, bool first_layer) const { return (first_layer ? m_extra_flow : m_extra_spacing_wipe) * tool_perimeter_width(tool); }
    float wipe_line_width(size_t tool) const { return tool_perimeter_width(tool) * m_extra_flow; }

    // Whether toolchange_Unload() rams this (old) tool out.
    bool tool_ramming_enabled(size_t tool) const { return (m_semm && m_enable_filament_ramming) || m_filpar[tool].multitool_ramming; }
    // Whether the wipe restarts at the box boundary on a fresh row below the quantized
    // ram band after ramming this (old) tool out (multi-tool gap wall; SEMM keeps the
    // stock continue-from-ram-end behavior).
    bool boundary_wipe_start_enabled(size_t tool) const { return tool_ramming_enabled(tool) && !m_semm && m_use_gap_wall; }

    // With a boundary wipe start the wipe begins on a fresh row below the quantized ram
    // band. Y offset from the box start to that first wipe row of the new (purging) tool.
    float wipe_start_offset_after_ram(float ramming_depth, size_t new_tool, bool first_layer) const
    {
        return ramming_depth + wipe_row_spacing(new_tool, first_layer) - (m_perimeter_width + wipe_line_width(new_tool)) / 2.f;
    }

    // Tower-local entry position of a toolchange whose box starts depth_traversed into
    // the layer: the box corner, moved down to the first wipe row when the plan gives
    // it a boundary wipe start (ramming_depth > 0 iff the unload rams). tool_change()
    // enters here and compute_wall_skip_points() cuts the wall gap here, so the routed
    // entry, the gap and the wipe scrub all share one opening.
    Vec2f toolchange_entry_pos(float depth_traversed, float ramming_depth, size_t new_tool, bool first_layer) const
    {
        Vec2f pos(m_perimeter_width / 2.f, m_perimeter_width / 2.f + depth_traversed);
        if (!m_semm && m_use_gap_wall && ramming_depth > 0.f)
            pos.y() += wipe_start_offset_after_ram(ramming_depth, new_tool, first_layer);
        return pos;
    }

	// Calculates extrusion flow needed to produce required line width for given layer height.
	// ORCA: uses the current tool's own line width, matching its nozzle.
	float extrusion_flow(float layer_height = -1.f) const	// negative layer_height - return current m_extrusion_flow
	{
		if ( layer_height < 0 )
			return m_extrusion_flow;
		return layer_height * ( tool_perimeter_width(m_current_tool) - layer_height * (1.f-float(M_PI)/4.f)) / filament_area();
	}


	// Calculates depth for all layers and propagates them downwards
	void plan_tower();

    // Goes through m_plan, calculates border and finish_layer extrusions and subtracts them from last wipe
    void save_on_last_wipe();

    // to store information about tool changes for a given layer
	struct WipeTowerInfo{
		struct ToolChange {
            size_t old_tool;
            size_t new_tool;
			float required_depth;
            float ramming_depth;
            float first_wipe_line;
            float wipe_volume;
			float wipe_volume_total;
            ToolChange(size_t old, size_t newtool, float depth=0.f, float ramming_depth=0.f, float fwl=0.f, float wv=0.f)
            : old_tool{old}, new_tool{newtool}, required_depth{depth}, ramming_depth{ramming_depth}, first_wipe_line{fwl}, wipe_volume{wv}, wipe_volume_total{wv} {}
		};
		float z;		// z position of the layer
		float height;	// layer height
		float depth;	// depth of the layer based on all layers above
		// Folded into a later, thicker layer, so this one prints nothing at all.
		bool  combined_away{false};
        float normal_toolchanges_depth() const { float sum = 0.f; for (const auto &a : tool_changes) sum += a.required_depth; return sum; }
        float local_z_toolchanges_depth() const { float sum = 0.f; for (const auto &a : local_z_tool_changes) sum += a.required_depth; return sum; }
		float toolchanges_depth() const { return normal_toolchanges_depth() + local_z_toolchanges_depth(); }
        float local_z_reserve_slot_depth { 0.f };
        size_t local_z_reserve_slot_count { 0 };
        float local_z_reserve_depth() const { return local_z_reserve_slot_depth * float(local_z_reserve_slot_count); }
        float planned_depth() const { return toolchanges_depth() + local_z_reserve_depth(); }

		std::vector<ToolChange> tool_changes;
        std::vector<ToolChange> local_z_tool_changes;
        // Tool loaded when this layer starts (-1 = unknown). Toolchanges may happen off
        // the tower between layers (fractional support layers), so the tower cannot infer
        // it from its own toolchange chain.
        int start_tool = -1;

		WipeTowerInfo(float z_par, float layer_height_par)
			: z{z_par}, height{layer_height_par}, depth{0} {}
	};

	std::vector<WipeTowerInfo> m_plan; 	// Stores information about all layers and toolchanges for the future wipe tower (filled by plan_toolchange(...))
	std::vector<WipeTowerInfo>::iterator m_layer_info = m_plan.end();
    const WipeTowerInfo::ToolChange     *m_active_tool_change = nullptr;

	// This sums height of all extruded layers, not counting the layers which
	// will be later removed when the "no_sparse_layers" is used.
	float m_current_height = 0.f;

    // Stores information about used filament length per extruder:
    std::vector<float> m_used_filament_length;
	std::vector<std::pair<float, std::vector<float>>> m_used_filament_length_until_layer;

    // Return the index of the toolchange whose new filament should print the layer's
    // finish extrusions (sparse infill + wall + brim), or -1 to print them with the
    // layer's incoming filament before any toolchange happens.
    int first_toolchange_to_nonsoluble_nonsupport(
            const std::vector<WipeTowerInfo::ToolChange>& tool_changes) const;
    bool layer_has_soluble_toolchange(const WipeTowerInfo &layer) const;
    float cumulative_toolchange_depth_before(const WipeTowerInfo::ToolChange *tool_change) const;
    WipeTower::ToolChangeResult emit_planned_tool_change(const WipeTowerInfo::ToolChange *tool_change);

	// new_tool: the tool that purges after this unload (the current tool for the final purge); its
	// row lattice decides where the wipe starts below the ram band.
	void toolchange_Unload(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box,
		const std::string&	 	current_material,
		const int 				old_temperature,
		const int 				new_temperature,
		size_t                  new_tool);

	void toolchange_Change(
		WipeTowerWriter2 &writer,
        const size_t		new_tool,
		const std::string& 		new_material,
		const int 				wait_for_temp,
		const bool 				wait_beside_tower);

	void toolchange_Load(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box);

	void toolchange_Wipe(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box,
		float wipe_volume,
        bool interface_layer,
        bool priming = false,
        bool fill_box = false);

    Polygon generate_support_rib_wall(WipeTowerWriter2&                 writer,
                                      const WipeTower::box_coordinates& wt_box,
                                      double                 feedrate,
                                      bool                   first_layer,
                                      bool                   rib_wall,
                                      bool                   extrude_perimeter,
                                      const std::vector<Vec2f>&         skip_points);

    // Retrieve pre-computed gap points for a specific layer. Returns empty if layer_id out of bounds.
    std::vector<Vec2f> get_wall_skip_points(size_t layer_id);

    Polygon generate_support_cone_wall(
        WipeTowerWriter2& writer, 
		const WipeTower::box_coordinates& wt_box, 
		double feedrate, 
		bool infill_cone, 
		float spacing,
		const std::vector<Vec2f>& skip_points = {});

    Polygon generate_rib_polygon(const WipeTower::box_coordinates& wt_box);

    void compute_wall_skip_points();

    // Computes the depth reserved for a toolchange (shared by plan_toolchange() and the
    // rib-wall square-tower replanning in generate()).
    WipeTowerInfo::ToolChange set_toolchange(size_t old_tool, size_t new_tool, float layer_height, float wipe_volume, bool first_layer_plan);
};




} // namespace Slic3r

#endif // slic3r_GCode_WipeTower_hpp_ 
