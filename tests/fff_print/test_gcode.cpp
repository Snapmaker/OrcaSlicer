#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/ExtrusionProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "test_data.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/cstdio.hpp>

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;

TEST_CASE("Config block writes one flow-variant value per filament", "[GCode]") {
	DynamicPrintConfig config = Test::default_print_config();
	config.set_num_filaments(4);
	config.option<ConfigOptionInts>("nozzle_temperature", true)->values = { 220, 230, 220, 220 };
	config.option<ConfigOptionInts>("filament_flow_step_size", true)->values = { 1 };

	const auto config_block = [](DynamicPrintConfig full_config) {
		Model model;
		Print print;
		print.apply(model, std::move(full_config));
		std::string block;
		GCode::append_full_config(print, block);
		return block;
	};

	SECTION("filament_volume_type holds a single entry") {
		config.option<ConfigOptionEnumsGeneric>("filament_volume_type", true)->values = { fvtStandard };
		REQUIRE_THAT(config_block(config), ContainsSubstring("; nozzle_temperature = 220,230,220,220\n"));
	}
	SECTION("filament_volume_type holds more entries than there are filaments") {
		config.option<ConfigOptionFloats>("filament_diameter", true)->values = { 1.75, 1.75 };
		config.option<ConfigOptionEnumsGeneric>("filament_volume_type", true)->values = { fvtStandard, fvtStandard, fvtStandard, fvtStandard };
		REQUIRE_THAT(config_block(config), ContainsSubstring("; nozzle_temperature = 220,230\n"));
	}
}

namespace Slic3r {
struct GCodeRegionConfigTestAccess
{
    static void             apply(GCode& generator, const PrintRegionConfig& source) { generator.apply_region_config(source); }
    static FullPrintConfig& destination(GCode& generator) { return generator.m_config; }
    static size_t           plans(const GCode& generator) { return generator.m_region_config_bindings.size(); }
    static bool             contains(const GCode& generator, const PrintRegionConfig* source)
    {
        return generator.m_region_config_bindings.count(source) != 0;
    }
    static void use_fallback_for_speed(GCode& generator, const PrintRegionConfig& source)
    {
        for (auto& binding : generator.m_region_config_bindings.at(&source))
            if (*binding.key == "outer_wall_speed")
                binding.destination = nullptr;
    }
    static void fail_after_speed(GCode& generator, const PrintRegionConfig& source, const std::string& unknown_key)
    {
        auto&      bindings = generator.m_region_config_bindings.at(&source);
        const auto speed    = std::find_if(bindings.begin(), bindings.end(),
                                           [](const auto& binding) { return *binding.key == "outer_wall_speed"; });
        REQUIRE(speed != bindings.end());
        const auto first = *speed;
        bindings         = {first, {nullptr, nullptr, &unknown_key}};
    }
    static const void* check_overhang_query(GCode& generator, Print& print, float start, float end, bool cacheable = true)
    {
        generator.m_curr_print = &print;
        GCode::OverhangQueryData expected, scratch;
        expected.object_order = print.layers_sorted_for_object(start, end, expected.layers, expected.object_bounds,
                                                               expected.instance_shifts);
        const auto& actual    = generator.overhang_query(start, end, scratch);
        REQUIRE(actual.object_order == expected.object_order);
        REQUIRE(actual.layers.size() == expected.layers.size());
        REQUIRE(actual.object_bounds.size() == expected.object_bounds.size());
        REQUIRE(actual.instance_shifts == expected.instance_shifts);
        for (size_t i = 0; i < actual.layers.size(); ++i) {
            if (actual.layers_sorted[i])
                std::sort(expected.layers[i].begin(), expected.layers[i].end(),
                          [](const Layer* a, const Layer* b) { return a->loverhangs_bbox.area() > b->loverhangs_bbox.area(); });
            REQUIRE(actual.layers[i] == expected.layers[i]);
            REQUIRE(actual.object_bounds[i].min == expected.object_bounds[i].min);
            REQUIRE(actual.object_bounds[i].max == expected.object_bounds[i].max);
            REQUIRE(actual.object_bounds[i].defined == expected.object_bounds[i].defined);
        }
        REQUIRE(generator.m_overhang_query_cache.valid == cacheable);
        if (cacheable) {
            std::uint32_t start_bits, end_bits;
            std::memcpy(&start_bits, &start, sizeof(start));
            std::memcpy(&end_bits, &end, sizeof(end));
            REQUIRE(generator.m_overhang_query_cache.start_bits == start_bits);
            REQUIRE(generator.m_overhang_query_cache.end_bits == end_bits);
            REQUIRE(generator.m_overhang_query_cache.print == &print);
            const Vec3d origin = print.get_plate_origin();
            for (size_t axis = 0; axis < 3; ++axis) {
                const double  value = origin[axis];
                std::uint64_t bits;
                std::memcpy(&bits, &value, sizeof(value));
                REQUIRE(generator.m_overhang_query_cache.plate_bits[axis] == bits);
            }
            return actual.layers.data();
        }
        return nullptr;
    }
    static void         clear_overhang(GCode& generator) { generator.m_overhang_query_cache = {}; }
    static bool         overhang_valid(const GCode& generator) { return generator.m_overhang_query_cache.valid; }
    static const Print* overhang_owner(const GCode& generator) { return generator.m_overhang_query_cache.print; }
    static void         check_overhang_budget(GCode& generator)
    {
        GCode::OverhangQueryData oversized;
        oversized.layers.resize(1);
        oversized.layers.front().reserve(8 * 1024 * 1024 / sizeof(Layer*) + 1);
        const size_t capacity = oversized.layers.front().capacity();
        REQUIRE_FALSE(GCode::overhang_query_fits(oversized));
        REQUIRE_FALSE(generator.retain_overhang_query(oversized, 0, 0, {}, true));
        REQUIRE_FALSE(generator.m_overhang_query_cache.valid);
        REQUIRE(oversized.layers.front().capacity() == capacity); // Local fallback data was not consumed.
        oversized = {};
        oversized.layers_sorted.reserve(8 * 1024 * 1024 * 8 + 1);
        REQUIRE_FALSE(GCode::overhang_query_fits(oversized));
    }
    static bool needs_retraction(GCode& generator, Print& print, Layer* layer, const Polyline& travel, LiftType& lift)
    {
        PrintObject& fixture_object               = *const_cast<PrintObject*>(print.objects().front());
        generator.m_curr_print                    = &print;
        generator.m_layer                         = layer;
        generator.m_origin                        = unscaled(fixture_object.get_instances_shift_without_plate_offset().front());
        generator.m_last_processor_extrusion_role = erExternalPerimeter;
        return generator.needs_retraction(travel, erPerimeter, lift);
    }
    static bool has_sorted_layers(const GCode& generator)
    {
        const auto& flags = generator.m_overhang_query_cache.data.layers_sorted;
        return std::any_of(flags.begin(), flags.end(), [](bool value) { return value; });
    }
};
} // namespace Slic3r

SCENARIO("Origin manipulation", "[GCode]") {
	Slic3r::GCode gcodegen;
	WHEN("set_origin to (10,0)") {
    	gcodegen.set_origin(Vec2d(10,0));
    	REQUIRE(gcodegen.origin() == Vec2d(10, 0));
    }
	WHEN("set_origin to (10,0) and translate by (5, 5)") {
		gcodegen.set_origin(Vec2d(10,0));
		gcodegen.set_origin(gcodegen.origin() + Vec2d(5, 5));
		THEN("origin returns reference to point") {
    		REQUIRE(gcodegen.origin() == Vec2d(15,5));
    	}
    }
}

TEST_CASE("Static G-code config application can borrow its key list", "[GCode][Config]")
{
    const auto check_application = [](const auto& source) {
        FullPrintConfig original = FullPrintConfig::defaults();
        FullPrintConfig borrowed = original;
        original.apply(source);
        borrowed.apply_only(source, source.keys_ref());
        REQUIRE(original.equals(borrowed));
        REQUIRE(borrowed.equals(original));
    };

    PrintRegionConfig region = PrintRegionConfig::defaults();
    region.outer_wall_speed.values = {80.0, 120.0};
    check_application(region);
    check_application(PrintObjectConfig::defaults());
    check_application(PrintConfig::defaults());

    // Partial config stores preserve apply's behavior for unsupported keys.
    GCodeConfig original = GCodeConfig::defaults();
    GCodeConfig borrowed = original;
    const auto& object = PrintObjectConfig::defaults();
    REQUIRE_THROWS_AS(original.apply(object), UnknownOptionException);
    REQUIRE_THROWS_AS(borrowed.apply_only(object, object.keys_ref()), UnknownOptionException);
    original.apply(object, true);
    borrowed.apply_only(object, object.keys_ref(), true);
    REQUIRE(original.equals(borrowed));
    REQUIRE(borrowed.equals(original));
}

TEST_CASE("G-code flow indices retain vector fallback and percent values", "[GCode][Config]")
{
    FullPrintConfig config = FullPrintConfig::defaults();
    config.filament_volume_type.values = {fvtStandard, fvtHighFlow};
    config.process_flow_support.values = {FLOW_MODE_STANDARD, FLOW_MODE_HIGH_FLOW};
    config.outer_wall_speed.values = {60.0, 120.0};
    config.enable_overhang_speed.values = {true};
    config.bridge_acceleration.values = {FloatOrPercent{75.0, true}, FloatOrPercent{2500.0, false}};

    for (unsigned int filament_id : {0u, 1u, 20u}) {
        const size_t index = get_config_idx(config, ConfigFlowDomain::Process, filament_id);
        REQUIRE(config.outer_wall_speed.get_at(index) ==
                get_value_at(config, config.outer_wall_speed, ConfigFlowDomain::Process, filament_id));
        REQUIRE(config.enable_overhang_speed.get_at(index) ==
                get_value_at(config, config.enable_overhang_speed, ConfigFlowDomain::Process, filament_id));
        const auto& actual = config.bridge_acceleration.get_at(index);
        const auto& expected = get_value_at(config, config.bridge_acceleration, ConfigFlowDomain::Process, filament_id);
        REQUIRE(actual.value == expected.value);
        REQUIRE(actual.percent == expected.percent);
    }
    // A subsequent operation must resolve the changed flow declaration afresh.
    config.process_flow_support.values = {FLOW_MODE_STANDARD};
    REQUIRE(get_config_idx(config, ConfigFlowDomain::Process, 1) == 0);
    REQUIRE(get_value_at(config, config.outer_wall_speed, ConfigFlowDomain::Process, 1) == 60.0);
}

TEST_CASE("G-code quality can request distances without changing refined paths", "[GCode][ExtrusionQuality]")
{
    const Polygon boundary{{Point::new_scale(0, 0), Point::new_scale(20, 0),
                            Point::new_scale(20, 20), Point::new_scale(0, 20)}};
    const ExPolygons slices{ExPolygon(boundary)};
    const AABBTreeLines::LinesDistancer<Linef> boundaries(to_unscaled_linesf(slices));
    const std::vector<Points> paths{
        {Point::new_scale(-3, 0.1), Point::new_scale(5, 0.1), Point::new_scale(21, 1), Point::new_scale(19, 25)},
        {Point::new_scale(0.1, 0.1), Point::new_scale(19.9, 0.1), Point::new_scale(19.9, 19.9),
         Point::new_scale(0.1, 19.9), Point::new_scale(0.1, 0.1)}};

    for (const Points& path : paths) {
        for (float width : {0.3f, 0.6f}) {
            for (float min_distance : {-1.0f, 0.1f}) {
                // Existing four-boolean support callers retain curvature by default.
                const auto full = estimate_points_properties<true, true, true, true>(path, boundaries, width, 2.0f, min_distance);
                const auto distances = estimate_points_properties<true, true, true, true, false>(path, boundaries, width, 2.0f,
                                                                                               min_distance);
                REQUIRE(full.size() == distances.size());
                bool has_curvature = false;
                for (size_t i = 0; i < full.size(); ++i) {
                    REQUIRE(full[i].position.x() == distances[i].position.x());
                    REQUIRE(full[i].position.y() == distances[i].position.y());
                    REQUIRE(full[i].distance == distances[i].distance);
                    REQUIRE(distances[i].curvature == 0.0f);
                    has_curvature |= full[i].curvature != 0.0f;
                }
                REQUIRE(has_curvature);
            }
        }
    }
}

TEST_CASE("Flow selection reads current static and dynamic configuration values", "[GCode][Config]")
{
    FullPrintConfig config = FullPrintConfig::defaults();
    config.filament_volume_type.values = {fvtStandard, fvtHighFlow, fvtStandard, fvtHighFlow};
    config.process_flow_support.values = {FLOW_MODE_STANDARD, FLOW_MODE_HIGH_FLOW};
    config.printer_flow_support.values = {FLOW_MODE_HIGH_FLOW, FLOW_MODE_STANDARD};
    config.filament_flow_step_size.values = {1, 2, 1, 1};
    config.filament_flow_support.values = {FLOW_MODE_STANDARD, FLOW_MODE_STANDARD, FLOW_MODE_HIGH_FLOW,
                                         FLOW_MODE_STANDARD, FLOW_MODE_HIGH_FLOW};
    const auto check = [](const ConfigBase& source) {
        const size_t filament_indices[] = {0, 2, 3, 4};
        for (unsigned int tool = 0; tool < 4; ++tool) {
            REQUIRE(get_config_idx(source, ConfigFlowDomain::Process, tool) == tool % 2);
            REQUIRE(get_config_idx(source, ConfigFlowDomain::Printer, tool) == 1 - tool % 2);
            REQUIRE(get_config_idx(source, ConfigFlowDomain::Filament, tool) == filament_indices[tool]);
            REQUIRE(get_config_idx(source, static_cast<ConfigFlowDomain>(99), tool) == 0);
        }
    };
    check(config);
    DynamicPrintConfig dynamic;
    dynamic.apply(config);
    check(dynamic);

    dynamic.option<ConfigOptionStrings>("process_flow_support")->values = {FLOW_MODE_HIGH_FLOW, FLOW_MODE_STANDARD};
    dynamic.option<ConfigOptionEnumsGeneric>("filament_volume_type")->values[0] = fvtHighFlow;
    REQUIRE(get_config_idx(dynamic, ConfigFlowDomain::Process, 0) == 0);
    REQUIRE(get_config_idx(dynamic, ConfigFlowDomain::Printer, 0) == 0);
    dynamic.option<ConfigOptionStrings>("filament_flow_support")->values[0] = FLOW_MODE_HIGH_FLOW;
    REQUIRE(get_config_idx(dynamic, ConfigFlowDomain::Filament, 0) == 0);

    DynamicPrintConfig missing;
    REQUIRE(get_config_idx(missing, ConfigFlowDomain::Process, 3) == 0);
    REQUIRE(get_config_idx(missing, ConfigFlowDomain::Printer, 3) == 0);
    REQUIRE(get_config_idx(missing, ConfigFlowDomain::Filament, 3) == 3);
    missing.set_key_value("filament_volume_type", new ConfigOptionString("wrong type"));
    missing.set_key_value("process_flow_support", new ConfigOptionInt(5));
    missing.set_key_value("filament_flow_step_size", new ConfigOptionString("wrong type"));
    REQUIRE(get_config_idx(missing, ConfigFlowDomain::Process, 3) == 0);
    REQUIRE(get_config_idx(missing, ConfigFlowDomain::Filament, 3) == 3);
}

TEST_CASE("Region option bindings read live values and repeat every assignment", "[GCode][ConfigBindings]")
{
    GCode generator;
    auto& destination = GCodeRegionConfigTestAccess::destination(generator);
    destination = FullPrintConfig::defaults();
    PrintRegionConfig first = PrintRegionConfig::defaults();
    PrintRegionConfig second = first;
    first.outer_wall_speed.values = {40.0, 60.0};
    second.outer_wall_speed.values = {80.0};
    GCodeRegionConfigTestAccess::apply(generator, first);
    REQUIRE(destination.outer_wall_speed.values == first.outer_wall_speed.values);
    first.outer_wall_speed.values = {45.0, 65.0, 85.0};
    destination.outer_wall_speed.values = {5.0}; // A calibration override must be reset by the next region apply.
    GCodeRegionConfigTestAccess::apply(generator, first);
    REQUIRE(destination.outer_wall_speed.values == first.outer_wall_speed.values);
    GCodeRegionConfigTestAccess::apply(generator, second);
    REQUIRE(destination.outer_wall_speed.values == second.outer_wall_speed.values);
    GCodeRegionConfigTestAccess::apply(generator, first);
    REQUIRE(destination.outer_wall_speed.values == first.outer_wall_speed.values);
    REQUIRE(GCodeRegionConfigTestAccess::plans(generator) == 2);

    GCodeRegionConfigTestAccess::use_fallback_for_speed(generator, first);
    first.outer_wall_speed.values = {55.0};
    GCodeRegionConfigTestAccess::apply(generator, first);
    REQUIRE(destination.outer_wall_speed.values == first.outer_wall_speed.values);
    const std::string unknown_key = "unknown_region_binding_key";
    GCodeRegionConfigTestAccess::fail_after_speed(generator, first, unknown_key);
    first.outer_wall_speed.values = {75.0};
    REQUIRE_THROWS_AS(GCodeRegionConfigTestAccess::apply(generator, first), UnknownOptionException);
    REQUIRE(destination.outer_wall_speed.values == first.outer_wall_speed.values);
}

TEST_CASE("Region binding metadata is bounded and uncached sources still apply", "[GCode][ConfigBindings]")
{
    GCode generator;
    std::vector<PrintRegionConfig> sources(65, PrintRegionConfig::defaults());
    for (size_t i = 0; i < sources.size(); ++i) {
        sources[i].outer_wall_speed.values = {double(i + 1)};
        GCodeRegionConfigTestAccess::apply(generator, sources[i]);
        REQUIRE(generator.config().outer_wall_speed.values == sources[i].outer_wall_speed.values);
    }
    REQUIRE(GCodeRegionConfigTestAccess::plans(generator) == 64);
    REQUIRE_FALSE(GCodeRegionConfigTestAccess::contains(generator, &sources.back()));
    sources.back().outer_wall_speed.values = {100.0, 120.0};
    GCodeRegionConfigTestAccess::apply(generator, sources.back());
    REQUIRE(generator.config().outer_wall_speed.values == sources.back().outer_wall_speed.values);
    REQUIRE(GCodeRegionConfigTestAccess::plans(generator) == 64);
}

TEST_CASE("Starting an export discards previous region binding lifetimes", "[GCode][ConfigBindings]")
{
    GCode generator;
    {
        PrintRegionConfig previous_source = PrintRegionConfig::defaults();
        GCodeRegionConfigTestAccess::apply(generator, previous_source);
        REQUIRE(GCodeRegionConfigTestAccess::plans(generator) == 1);
    }
    {
        auto previous_print = std::make_unique<Print>();
        GCodeRegionConfigTestAccess::check_overhang_query(generator, *previous_print, 0.0f, 0.2f);
        REQUIRE(GCodeRegionConfigTestAccess::overhang_valid(generator));
    }
    // The previous source has been destroyed; no binding may survive into a new export.
    Print print;
    Model model;
    Test::init_print({make_cube(2, 2, 0.4)}, print, model,
                     {{"layer_height", 0.2},
                      {"initial_layer_print_height", 0.2},
                      {"wall_loops", 1},
                      {"sparse_infill_density", 0},
                      {"skirt_loops", 0}});
    print.set_status_silent();
    print.process();
    const auto        path   = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path();
    const std::string output = path.string();
    generator.do_export(&print, output.c_str());
    REQUIRE(GCodeRegionConfigTestAccess::plans(generator) > 0);
    REQUIRE(GCodeRegionConfigTestAccess::plans(generator) <= print.num_print_regions());
    REQUIRE((!GCodeRegionConfigTestAccess::overhang_valid(generator) || GCodeRegionConfigTestAccess::overhang_owner(generator) == &print));
    boost::nowide::remove(output.c_str());
}

TEST_CASE("Overhang metadata reuse preserves query values and lazy lift decisions", "[GCode][OverhangCache]")
{
    Print print;
    Model model;
    Test::init_print({make_cube(2, 2, 0.6)}, print, model,
                     {{"layer_height", 0.2}, {"initial_layer_print_height", 0.2}, {"wall_loops", 1}, {"skirt_loops", 0}});
    print.set_status_silent();
    print.process();
    REQUIRE(!print.objects().empty());
    // This mutable Print owns the fixture layers; its public object view is const.
    PrintObject& fixture_object = *const_cast<PrintObject*>(print.objects().front());
    REQUIRE(!fixture_object.layers().empty());
    const ExPolygon overhang(Polygon{{Point::new_scale(0, 0), Point::new_scale(2, 0), Point::new_scale(2, 2), Point::new_scale(0, 2)}});
    for (Layer* layer : fixture_object.layers()) {
        layer->loverhangs      = {overhang};
        layer->loverhangs_bbox = get_extents(overhang);
    }
    GCode      generator;
    const auto first = GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.0f, 0.2f);
    REQUIRE(first == GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.0f, 0.2f));
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, -0.0f, 0.2f);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.2f, 0.6f);
    print.set_plate_origin(Vec3d(10, 20, 0));
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.2f, 0.6f);
    print.set_plate_origin(Vec3d::Zero());
    Print other;
    GCodeRegionConfigTestAccess::check_overhang_query(generator, other, 0.2f, 0.6f);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, std::numeric_limits<float>::quiet_NaN(), 0.6f, false);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.0f, std::numeric_limits<float>::infinity(), false);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.0f, 0.6f);
    GCodeRegionConfigTestAccess::check_overhang_budget(generator);

    FullPrintConfig config                              = FullPrintConfig::defaults();
    config.retraction_minimum_travel.values             = {0.0};
    config.z_hop_types.values                           = {int(ZHopType::zhtAuto)};
    config.z_hop.values                                 = {0.4};
    GCodeRegionConfigTestAccess::destination(generator) = config;
    generator.writer().apply_print_config(static_cast<const PrintConfig&>(config));
    generator.writer().set_extruders({0});
    generator.writer().set_extruder(0);
    Layer*         layer = fixture_object.layers().back();
    const Polyline travel{Point::new_scale(0.5, 0.5), Point::new_scale(1.5, 1.5)};
    LiftType       first_lift = LiftType::NormalLift, next_lift = LiftType::NormalLift;
    const bool     first_retract = GCodeRegionConfigTestAccess::needs_retraction(generator, print, layer, travel, first_lift);
    REQUIRE(GCodeRegionConfigTestAccess::has_sorted_layers(generator));
    const bool next_retract = GCodeRegionConfigTestAccess::needs_retraction(generator, print, layer, travel, next_lift);
    REQUIRE(first_retract == next_retract);
    REQUIRE(first_lift == next_lift);
    const float end = float(layer->print_z);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, std::max(0.0f, end - 0.4f), end);

    // Model metadata can change between exports; clearing the epoch refreshes the same Print pointer/range.
    GCodeRegionConfigTestAccess::clear_overhang(generator);
    fixture_object.layers().front()->loverhangs_bbox.offset(1);
    GCodeRegionConfigTestAccess::check_overhang_query(generator, print, 0.0f, 0.6f);
}
