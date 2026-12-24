// Orca: WipeTower2 for all non bbl printers, support all MMU device and toolchanger

#ifndef WipeTower2_
#define WipeTower2_

#include <cmath>
#include <string>
#include <sstream>
#include <utility>
#include <algorithm>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "WipeTower.hpp"
namespace Slic3r
{

class WipeTowerWriter2;
class PrintRegionConfig;

class WipeTower2
{
public:
    friend class WipeTowerWriter2;
    static const std::string never_skip_tag() { return "_GCODE_WIPE_TOWER_NEVER_SKIP_TAG"; }
    static const std::string ramming_travel_tag() { return "; CP RAMMING TRAVEL START"; }
	static std::pair<double, double> get_wipe_tower_cone_base(double width, double height, double depth, double angle_deg);
	static std::vector<std::vector<float>> extract_wipe_volumes(const PrintConfig& config);

    
    // Construct ToolChangeResult from current state of WipeTower2 and WipeTowerWriter2.
    // WipeTowerWriter2 is moved from !
    WipeTower::ToolChangeResult construct_tcr(WipeTowerWriter2& writer,bool priming,
        size_t old_tool, bool is_finish) const;

    WipeTower::ToolChangeResult construct_tcr_new(WipeTowerWriter2& writer, bool priming,
        size_t old_tool, bool is_finish, bool is_tool_change, float purge_volume, bool is_contact) const;

    WipeTower::ToolChangeResult construct_block_tcr(WipeTowerWriter2& writer,
        bool priming, size_t filament_id, bool is_finish, float purge_volume) const;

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

	// Appends into internal structure m_plan containing info about the future wipe tower
	// to be used before building begins. The entries must be added ordered in z.
    void plan_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume = 0.f);
    void plan_local_z_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume = 0.f);
    void plan_local_z_reserve(float z_par, float layer_height_par, size_t reserve_slot_count, float wipe_volume = 0.f);

    void generate_new(std::vector<std::vector<WipeTower::ToolChangeResult>>& result,
        std::vector<std::vector<WipeTower::ToolChangeResult>>& local_z_result);

    float get_depth() const { return m_wipe_tower_depth; }
	std::vector<std::pair<float, float>> get_z_and_depth_pairs() const;
    std::vector<std::vector<WipeTower::box_coordinates>> get_local_z_reserve_boxes() const;
    float get_brim_width() const { return m_wipe_tower_brim_width_real; }
    BoundingBoxf get_bbx() const {
        if (m_outer_wall.empty()) return BoundingBoxf({Vec2d(0,0)});
        BoundingBox  box = get_extents(m_outer_wall.begin()->second);
        return BoundingBoxf(unscale(box.min), unscale(box.max));
    }
	float get_wipe_tower_height() const { return m_wipe_tower_height; }
    Vec2f get_rib_offset() const { return m_rib_offset; }

    bool get_floating_area(float& start_pos_y, float& end_pos_y) const;
    bool need_thick_bridge_flow(float pos_y) const;
    float get_extrusion_flow() const { return m_extrusion_flow; }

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

		
        // Advance m_layer_info iterator, making sure we got it right
		while (!m_plan.empty() && m_layer_info->z < print_z - WT_EPSILON && m_layer_info+1 != m_plan.end())
			++m_layer_info;

		//m_current_shape = (! this->is_first_layer() && m_current_shape == SHAPE_NORMAL) ? SHAPE_REVERSED : SHAPE_NORMAL;
        m_current_shape = SHAPE_NORMAL;
		if (this->is_first_layer()) {
            m_num_layer_changes = 0;
            m_num_tool_changes 	= 0;
        } else
            ++ m_num_layer_changes;
		
		// Calculate extrusion flow from desired line width, nozzle diameter, filament diameter and layer_height:
		m_extrusion_flow = extrusion_flow(layer_height);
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

    WipeTower::ToolChangeResult finish_layer_new(bool extrude_perimeter = true, 
        bool extrude_fill = true, bool extrude_fill_wall = true);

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
        int  			    temperature = 0;
        int  			    first_layer_temperature = 0;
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
        float               filament_area;
		bool			    multitool_ramming;
		float               multitool_ramming_time = 0.f;
		float               multitool_ramming_volume = 0.f;
        float ramming_travel_time = 0.f;
        int precool_target_temp = 0;
		float               filament_minimal_purge_on_wipe_tower = 0.f;
        float               retract_length;
        float               retract_speed;
        float               flat_iron_area;
        float filament_tower_interface_pre_extrusion_dist = 0.f;
        float filament_tower_interface_pre_extrusion_length = 0.f;
        int filament_tower_interface_print_temp = -1;
        int category = 0;
        float wipe_dist = 0.f;
    };

    const std::map<float, Polylines>& get_outer_wall() const { return m_outer_wall; }

    // Material isolation: each adhesiveness category owns a walled section of the tower.
    struct Section { int category; float y_start; float y_end; }; // tower-local Y range of the interior
    std::vector<Section> get_sections() const;
    float get_layer_height() const { return m_layer_height; }
    float get_rib_length() const { return m_rib_length; }
    float get_rib_width() const { return m_rib_width; }
    bool get_is_rib_wall() const{ return m_use_rib_wall; }

    enum class WipeTowerLayerType : unsigned char
    {
        Normal,
        Contact,
        Solid,
        Contact_UP
    }; // Contact layer should be solid and reduce feed

    struct WipeTowerBlock
    {
        int block_id{ 0 };
        int filament_adhesiveness_category{ 0 };
        std::vector<float> layer_depths; // depth of each layer
        std::vector<float> finish_depth{ 0 }; // finish start position of each layer
        std::vector<WipeTowerLayerType> layers_type; // type of each layer
        float depth{ 0 }; // total depth
        float start_depth{ 0 }; // Y start position in the wipe tower
        float cur_depth{ 0 }; // current printing Y position
        int last_filament_change_id{ -1 };
        int last_nozzle_change_id{ -1 };
    };

    struct BlockDepthInfo
    {
        int category{ -1 };
        float depth{ 0 };
        float ramming_depth{ 0 };
    };

    void set_filament_categories(const std::vector<int>& filament_categories) { m_filament_categories = filament_categories; }

private:
    std::vector<std::vector<BlockDepthInfo>> m_all_layers_depth;
    std::vector<WipeTowerBlock> m_wipe_tower_blocks;
    int m_last_block_id;
    WipeTowerBlock* m_cur_block{ nullptr };
    std::vector<int> m_filament_categories; // adhesiveness categories
    bool m_tower_framework = false; // internal support rib
    bool  m_isolate_materials = false; // each category gets its own walled section
    float m_min_section_depth = 0.f;   // minimum interior depth of a section (mm)
    // Isolation only changes the tower when there is more than one section; with a single
    // category the tower is printed exactly as without isolation.
    bool isolation_active() const { return m_isolate_materials && m_wipe_tower_blocks.size() > 1; }
    // Isolation: Y distance between two neighbouring section interiors: their two wall lines plus
    // one line of air, or plus one brim line of each section when the tower has a brim
    // (WipeTowerIsolation.cpp). Depends on m_perimeter_width, which set_extruder() sets.
    float section_spacing() const { return isolation_active() ? (m_wipe_tower_brim_width > 0.f ? 4.f : 3.f) * m_perimeter_width : 0.f; }
    bool m_enable_tower_interface_features = false;
    bool m_enable_tower_interface_cooldown_during_tower = false;
    size_t m_cur_layer_id;
    bool m_use_rib_wall;
    Vec2f m_rib_offset{0.f,0.f};
    int m_wall_filament;
    WipeTower::NozzleChangeResult m_nozzle_change_result;
    Polygons m_shared_print_bed;
    float m_contact_speed = 20 * 60.f;
    int m_first_contact_layer_id = -1;

    WipeTowerBlock* get_block_by_category(int filament_adhesiveness_category, bool create);
    void add_depth_to_block(int filament_id, int filament_adhesiveness_category, float depth, bool is_nozzle_change = false);
    int get_filament_category(int filament_id);
    void reset_block_status();
    float get_block_gap_width(int tool, bool is_ramming);
    void generate_wipe_tower_blocks(bool add_solid_flag);
    void update_all_layer_depth(float wipe_tower_depth);
    WipeTower::box_coordinates align_perimeter(const WipeTower::box_coordinates& perimeter_box);
    Vec2f get_next_pos(const WipeTower::box_coordinates& cleaning_box, float wipe_length, bool solid_toolchange = false);
    int get_wall_filament_for_all_layer();
    int get_max_used_category_for_all_layer();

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

    float  m_ramming_width_ratio     = 2.0;
	bool   m_semm               = true; // Are we using a single extruder multimaterial printer?
	bool   m_enable_filament_ramming = true;
	bool   m_is_mk4mmu3         = false;
	std::string m_printer_model;    // Printer model name (e.g., "Snapmaker U1")
    Vec2f  m_wipe_tower_pos; 			// Left front corner of the wipe tower in mm.
	float  m_wipe_tower_width; 			// Width of the wipe tower.
	float  m_wipe_tower_depth 	= 0.f; 	// Depth of the wipe tower
	float  m_wipe_tower_height  = 0.f;
	float  m_wipe_tower_cone_angle = 0.f;
    float  m_wipe_tower_brim_width      = 0.f; 	// Width of brim (mm) from config
    float  m_wipe_tower_brim_width_real = 0.f; 	// Width of brim (mm) after generation
    bool   m_prime_tower_brim_chamfer          = true;   // Enable/disable brim chamfer
    float  m_prime_tower_brim_chamfer_max_width = 4.f;   // Max chamfer width (mm)
	float  m_wipe_tower_rotation_angle = 0.f; // Wipe tower rotation angle in degrees (with respect to x axis)
    float  m_internal_rotation  = 0.f;
	float  m_y_shift			= 0.f;  // y shift passed to writer
	float  m_z_pos 				= 0.f;  // Current Z position.
	float  m_layer_height 		= 0.f; 	// Current layer height.
	size_t m_max_color_changes 	= 0; 	// Maximum number of color changes per layer.
    int    m_old_temperature    = -1;   // To keep track of what was the last temp that we set (so we don't issue the command when not neccessary)
    float  m_travel_speed       = 0.f;
	float  m_infill_speed       = 0.f;
    float  m_wipe_tower_max_purge_speed   = 90.f;
	float  m_perimeter_speed    = 0.f;
    float  m_first_layer_speed  = 0.f;
    size_t m_first_layer_idx    = size_t(-1);

	int m_wall_type;
    bool   m_used_fillet                  = true;
    bool   m_use_gap_wall                 = true;
    float  m_rib_width                    = 10;
    float  m_extra_rib_length             = 0;
    std::vector<std::vector<Vec2f>> m_wall_skip_points;
    float  m_rib_length                   = 0;

    bool   m_enable_arc_fitting           = false;
    std::map<float, Polylines> m_outer_wall; // for wipe tower out wall and brim

	// G-code generator parameters.
    float           m_cooling_tube_retraction   = 0.f;
    float           m_cooling_tube_length       = 0.f;
    float           m_parking_pos_retraction    = 0.f;
    float           m_extra_loading_move        = 0.f;
    float           m_bridging                  = 0.f;
    bool            m_no_sparse_layers          = false;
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

	// Calculates extrusion flow needed to produce required line width for given layer height
	float extrusion_flow(float layer_height = -1.f) const	// negative layer_height - return current m_extrusion_flow
	{
		if ( layer_height < 0 )
			return m_extrusion_flow;
		return layer_height * ( m_perimeter_width - layer_height * (1.f-float(M_PI)/4.f)) / filament_area();
	}

    // Calculates depth for all layers and propagates them downwards
    void plan_tower_new();

    // Goes through m_plan, calculates border and finish_layer extrusions and subtracts them from last wipe
    void save_on_last_wipe();

    // to store information about tool changes for a given layer
	struct WipeTowerInfo{
		struct ToolChange {
            size_t old_tool;
            size_t new_tool;
			float required_depth;
            float ramming_depth;
            float ramming_length;
            float first_wipe_line;
            float wipe_volume;
            float wipe_length;
			float wipe_volume_total;
            ToolChange(size_t old, size_t newtool, float depth=0.f, float ramming_depth=0.f, float fwl=0.f, float wv=0.f, float wl = 0.f)
            : old_tool{old}, new_tool{newtool}, required_depth{depth}, 
              ramming_depth{ramming_depth}, first_wipe_line{fwl},
              wipe_volume{ wv }, wipe_volume_total{ wv }, wipe_length{wl} {}
		};
		float z;		// z position of the layer
		float height;	// layer height
		float depth;	// depth of the layer based on all layers above
        bool  extruder_fill{ true };
        float normal_toolchanges_depth() const { float sum = 0.f; for (const auto &a : tool_changes) sum += a.required_depth; return sum; }
        float local_z_toolchanges_depth() const { float sum = 0.f; for (const auto &a : local_z_tool_changes) sum += a.required_depth; return sum; }
		float toolchanges_depth() const { return normal_toolchanges_depth() + local_z_toolchanges_depth(); }
        float local_z_reserve_slot_depth { 0.f };
        size_t local_z_reserve_slot_count { 0 };
        float local_z_reserve_depth() const { return local_z_reserve_slot_depth * float(local_z_reserve_slot_count); }
        float planned_depth() const { return toolchanges_depth() + local_z_reserve_depth(); }

		std::vector<ToolChange> tool_changes;
        std::vector<ToolChange> local_z_tool_changes;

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

    int get_wall_filament_for_layer(const WipeTowerInfo& layer, int max_used_category);

    // Return index of first toolchange that switches to non-soluble extruder
    // ot -1 if there is no such toolchange.
    int first_toolchange_to_nonsoluble(
            const std::vector<WipeTowerInfo::ToolChange>& tool_changes) const;
    bool layer_has_soluble_toolchange(const WipeTowerInfo &layer) const;
    float cumulative_toolchange_depth_before(const WipeTowerInfo::ToolChange *tool_change) const;
    WipeTower::ToolChangeResult emit_planned_tool_change(const WipeTowerInfo::ToolChange *tool_change);
    WipeTower::ToolChangeResult tool_change_new(const WipeTowerInfo::ToolChange& tool_change, 
        bool solid_change = false, bool solid_nozzlechange = false);

	void toolchange_Unload(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box,
		const std::string&	 	current_material,
		const int 				old_temperature,
		const int 				new_temperature);

    WipeTower::NozzleChangeResult toolchange_unload_new(const WipeTowerInfo::ToolChange& tool_change,
        bool solid_infill = false, bool extruder_change = true);

    void toolchange_Change(WipeTowerWriter2 &writer, const size_t new_tool, 
        const std::string& new_material);

	void toolchange_Load(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box);

	void toolchange_Wipe(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box,
		float wipe_volume);

    void toolchange_wipe_new(WipeTowerWriter2& writer,
        const WipeTower::box_coordinates& cleaning_box, float wipe_length, bool solid_toolchange = false);
    
    Polygon generate_support_rib_wall(WipeTowerWriter2&                 writer,
                                      const WipeTower::box_coordinates& wt_box,
                                      double                 feedrate,
                                      bool                   first_layer,
                                      bool                   rib_wall,
                                      bool                   extrude_perimeter,
                                      const std::vector<Vec2f>&         skip_points);

    void get_all_wall_skip_points();
    void get_wall_skip_points(const WipeTowerInfo& layer, int layer_id);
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

    WipeTowerInfo::ToolChange set_toolchange(int old_tool, int new_tool, float layer_height, float wipe_volume);

    Polygon generate_support_wall_new(WipeTowerWriter2& writer, const WipeTower::box_coordinates& wt_box,
        double feedrate, bool first_layer, bool rib_wall, bool extrude_perimeter, bool skip_points);

    WipeTower::ToolChangeResult finish_block(const WipeTowerBlock& block, int filament_id, bool extrude_fill);

    WipeTower::ToolChangeResult finish_block_solid(const WipeTowerBlock& block, int filament_id, bool extrude_fill, WipeTowerLayerType layer_type);

    // Material isolation (WipeTowerIsolation.cpp).
    void isolation_plan_wall_type();
    float isolation_extra_depth() const;
    void isolation_layout_blocks();
    void isolation_set_rib_offset(const Polygon& outer_wall);
    std::vector<WipeTower::ToolChangeResult> isolation_finish_sparse_sections(bool extrude_fill);
    int isolation_finish_filament(const WipeTowerBlock& block, const WipeTowerInfo& layer, int candidate, int fallback);
    Polylines isolation_section_wall(const WipeTowerBlock& block, WipeTower::box_coordinates& wall_box, Polylines& brim_paths);
    void isolation_section_brim(const WipeTowerBlock& block, const Polygon& outline, Polylines& paths);

};




} // namespace Slic3r

#endif // slic3r_GCode_WipeTower_hpp_ 
