#include <catch2/catch_test_macros.hpp>

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectSchemaVersion.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/LocalesUtils.hpp"

#include <algorithm>
#include <map>
#include <sstream>

#include <cereal/types/polymorphic.hpp>
#include <cereal/types/string.hpp> 
#include <cereal/types/vector.hpp> 
#include <cereal/archives/binary.hpp>

using namespace Slic3r;

TEST_CASE("Project schema registry handles versions", "[Config][FlowVariant]")
{
    const auto& schema = ProjectSchemaRegistry::definition();
    REQUIRE(schema.config_key == std::string("project_schema_version"));
    REQUIRE(schema.current_version == 1);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.erase(schema.config_key);
    REQUIRE(ProjectSchemaRegistry::version_from(config) == schema.legacy_version);
    REQUIRE_FALSE(ProjectSchemaRegistry::is_newer(config));

    config.set_key_value(schema.config_key, new ConfigOptionInt(schema.current_version));
    REQUIRE_FALSE(ProjectSchemaRegistry::is_newer(config));

    config.set_key_value(schema.config_key, new ConfigOptionInt(schema.current_version + 1));
    REQUIRE(ProjectSchemaRegistry::is_newer(config));
}

static DynamicPrintConfig load_project_settings(const std::string& json)
{
    DynamicPrintConfig                 config;
    ConfigSubstitutionContext          substitutions(ForwardCompatibilitySubstitutionRule::Disable);
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    std::istringstream                 input(json);
    REQUIRE(config.load_from_json(input, "project_settings.config", substitutions, true, key_values, reason) == 0);
    REQUIRE(reason.empty());
    return config;
}

TEST_CASE("Projects with one value per filament keep each filament's own value", "[Config][FlowVariant]")
{
    const std::string four_filaments = R"("filament_diameter": ["1.75", "1.75", "1.75", "1.75"],
        "filament_volume_type": ["standard", "standard", "high_flow", "standard"],)";
    const std::string two_variants = four_filaments + R"("filament_flow_step_size": ["2", "2", "2", "2"],
        "filament_flow_support": ["standard", "high_flow", "standard", "high_flow", "standard", "high_flow", "standard", "high_flow"],)";

    SECTION("one value per filament is repeated for each flow variant")
    {
        // The layout Snapmaker Orca 2.4.x saved: the temperature per flow variant, the other three per filament.
        DynamicPrintConfig config = load_project_settings("{" + two_variants + R"(
            "nozzle_temperature": ["210", "211", "220", "221", "230", "231", "240", "241"],
            "slow_down_layer_time": ["11", "12", "13", "14"],
            "fan_cooling_layer_time": ["21", "22", "23", "24"],
            "filament_z_hop": ["nil", "0.2", "nil", "0.4"]})");
        // The app window normalizes the project next, which must not change the lists again.
        Preset::normalize(config);

        CHECK(config.opt_serialize("nozzle_temperature") == "210,211,220,221,230,231,240,241");
        CHECK(config.opt_serialize("slow_down_layer_time") == "11,11,12,12,13,13,14,14");
        CHECK(config.opt_serialize("fan_cooling_layer_time") == "21,21,22,22,23,23,24,24");
        CHECK(config.opt_serialize("filament_z_hop") == "nil,nil,0.2,0.2,nil,nil,0.4,0.4");

        const auto& layer_times = *config.option<ConfigOptionFloats>("slow_down_layer_time");
        for (unsigned int filament = 0; filament < 4; ++filament)
            CHECK(get_value_at(config, layer_times, ConfigFlowDomain::Filament, filament) == 11. + filament);
    }

    SECTION("each filament's preset gets its own values when the project is opened")
    {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.apply(load_project_settings("{" + two_variants + R"(
            "filament_colour": ["#FF0000", "#00FF00", "#0000FF", "#FFFFFF"],
            "filament_settings_id": ["One", "Two", "Three", "Four"],
            "slow_down_layer_time": ["11", "12", "13", "14"]})"));
        Preset::normalize(config);

        PresetBundle bundle;
        bundle.load_config_model("project.3mf", std::move(config));
        REQUIRE(bundle.filament_presets.size() == 4);
        for (size_t filament = 0; filament < 4; ++filament) {
            const Preset* preset = bundle.filaments.find_preset(bundle.filament_presets[filament]);
            REQUIRE(preset != nullptr);
            const double own_value = 11. + filament;
            CHECK(preset->config.option<ConfigOptionFloats>("slow_down_layer_time")->values == std::vector<double>{own_value, own_value});
        }
    }

    SECTION("filaments can have different numbers of flow variants")
    {
        const DynamicPrintConfig config = load_project_settings("{" + four_filaments + R"(
            "filament_flow_step_size": ["1", "2", "1", "2"],
            "filament_flow_support": ["standard", "standard", "high_flow", "standard", "standard", "high_flow"],
            "slow_down_layer_time": ["11", "12", "13", "14"]})");
        CHECK(config.opt_serialize("slow_down_layer_time") == "11,12,12,13,14,14");
    }

    SECTION("a list with any other number of values stays as it is")
    {
        const DynamicPrintConfig config = load_project_settings("{" + two_variants + R"(
            "slow_down_layer_time": ["11", "15", "12", "16", "13", "17", "14", "18"],
            "fan_cooling_layer_time": ["21"]})");
        CHECK(config.opt_serialize("slow_down_layer_time") == "11,15,12,16,13,17,14,18");
        CHECK(config.opt_serialize("fan_cooling_layer_time") == "21");
    }

    SECTION("step sizes that contradict the declared flow variants are ignored")
    {
        const DynamicPrintConfig config = load_project_settings("{" + four_filaments + R"(
            "filament_flow_step_size": ["2", "2", "2", "2000000000"],
            "filament_flow_support": ["standard", "high_flow", "standard", "high_flow", "standard", "high_flow", "standard", "high_flow"],
            "slow_down_layer_time": ["11", "12", "13", "14"]})");
        CHECK(config.opt_serialize("slow_down_layer_time") == "11,12,13,14");
    }
}

SCENARIO("Generic config validation performs as expected.", "[Config]") {
    GIVEN("A config generated from default options") {
        Slic3r::DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();
        WHEN( "line_width is set to 250%, a valid value") {
            config.set_deserialize_strict("line_width", "250%");
            THEN( "The config is read as valid.") {
                REQUIRE(config.validate().empty());
            }
        }
        WHEN( "line_width is set to -10, an invalid value") {
            config.set("line_width", -10);
            THEN( "Validate returns error") {
                REQUIRE(! config.validate().empty());
            }
        }

        WHEN( "wall_loops is set to -10, an invalid value") {
            config.set("wall_loops", -10);
            THEN( "Validate returns error") {
                REQUIRE(! config.validate().empty());
            }
        }
    }
}

SCENARIO("Config accessor functions perform as expected.", "[Config]") {
    GIVEN("A config generated from default options") {
        Slic3r::DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();
        WHEN("A boolean option is set to a boolean value") {
            REQUIRE_NOTHROW(config.set("gcode_comments", true));
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == true);
            }
        }
        WHEN("A boolean option is set to a string value representing a 0 or 1") {
            CHECK_NOTHROW(config.set_deserialize_strict("gcode_comments", "1"));
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == true);
            }
        }
        WHEN("A boolean option is set to a string value representing something other than 0 or 1") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("gcode_comments", "Z"), BadOptionTypeException);
            }
            AND_THEN("Value is unchanged.") {
                REQUIRE(config.opt<ConfigOptionBool>("gcode_comments")->getBool() == false);
            }
        }
        WHEN("A boolean option is set to an int value") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("gcode_comments", 1), BadOptionTypeException);
            }
        }
        WHEN("A numeric option is set from serialized string") {
            config.set_deserialize_strict("nozzle_diameter", "0.6");
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionFloats>("nozzle_diameter")->get_at(0) == 0.6);
            }
        }
#if 0
		//FIXME better design accessors for vector elements.
		WHEN("An integer-based option is set through the integer interface") {
            config.set("bed_temperature", 100);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionInts>("bed_temperature")->get_at(0) == 100);
            }
        }
#endif
        WHEN("An floating-point option is set through the integer interface") {
            config.set("bridge_flow", 10);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionFloat>("bridge_flow")->getFloat() == 10.0);
            }
        }
        WHEN("A floating-point option is set through the double interface") {
            config.set("bridge_flow", 5.5);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionFloat>("bridge_flow")->getFloat() == 5.5);
            }
        }
        WHEN("An integer-based option is set through the double interface") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("wall_loops", 5.5), BadOptionTypeException);
            }
        }
        WHEN("A numeric option is set to a non-numeric value.") {
            THEN("A BadOptionTypeException exception is thown.") {
                REQUIRE_THROWS_AS(config.set_deserialize_strict("bridge_flow", "zzzz"), BadOptionValueException);
            }
            THEN("The value does not change.") {
                REQUIRE(config.opt<ConfigOptionFloat>("bridge_flow")->getFloat() == 1.0);
            }
        }
        WHEN("A string option is set through the string interface") {
            config.set("machine_end_gcode", "100");
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == "100");
            }
        }
        WHEN("A string option is set through the integer interface") {
            config.set("machine_end_gcode", 100);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == "100");
            }
        }
        WHEN("A string option is set through the double interface") {
            config.set("machine_end_gcode", 100.5);
            THEN("The underlying value is set correctly.") {
                REQUIRE(config.opt<ConfigOptionString>("machine_end_gcode")->value == float_to_string_decimal_point(100.5));
            }
        }
        WHEN("A float or percent is set as a percent through the string interface.") {
            config.set_deserialize_strict("initial_layer_line_width", "100%");
            THEN("Value and percent flag are 100/true") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == true);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the string interface.") {
            config.set_deserialize_strict("initial_layer_line_width", "100");
            THEN("Value and percent flag are 100/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the int interface.") {
            config.set("initial_layer_line_width", 100);
            THEN("Value and percent flag are 100/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100);
            }
        }
        WHEN("A float or percent is set as a float through the double interface.") {
            config.set("initial_layer_line_width", 100.5);
            THEN("Value and percent flag are 100.5/false") {
                auto tmp = config.opt<ConfigOptionFloatOrPercent>("initial_layer_line_width");
                REQUIRE(tmp->percent == false);
                REQUIRE(tmp->value == 100.5);
            }
        }
        WHEN("An invalid option is requested during set.") {
            THEN("A BadOptionTypeException exception is thrown.") {
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", 1), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", 1.0), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", "1"), UnknownOptionException);
                REQUIRE_THROWS_AS(config.set("deadbeef_invalid_option", true), UnknownOptionException);
            }
        }

        WHEN("An invalid option is requested during get.") {
            THEN("A UnknownOptionException exception is thrown.") {
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionString>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionFloat>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionInt>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionBool>("deadbeef_invalid_option", false), UnknownOptionException);
            }
        }
        WHEN("An invalid option is requested during opt.") {
            THEN("A UnknownOptionException exception is thrown.") {
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionString>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionFloat>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionInt>("deadbeef_invalid_option", false), UnknownOptionException);
                REQUIRE_THROWS_AS(config.option_throw<ConfigOptionBool>("deadbeef_invalid_option", false), UnknownOptionException);
            }
        }

        WHEN("getX called on an unset option.") {
            THEN("The default is returned.") {
                REQUIRE(config.opt_float("layer_height") == 0.2);
                REQUIRE(config.opt_int("raft_layers") == 0);
                REQUIRE(config.opt_bool("enable_support") == false);
            }
        }

        WHEN("getFloat called on an option that has been set.") {
            config.set("layer_height", 0.5);
            THEN("The set value is returned.") {
                REQUIRE(config.opt_float("layer_height") == 0.5);
            }
        }
    }
}

SCENARIO("Config ini load/save interface", "[Config]") {
    WHEN("new_from_ini is called") {
		Slic3r::DynamicPrintConfig config;
		std::string path = std::string(TEST_DATA_DIR) + "/test_config/new_from_ini.ini";
		config.load_from_ini(path, ForwardCompatibilitySubstitutionRule::Disable);
        THEN("Config object contains ini file options.") {
			REQUIRE(config.option_throw<ConfigOptionStrings>("filament_colour", false)->values.size() == 1);
			REQUIRE(config.option_throw<ConfigOptionStrings>("filament_colour", false)->values.front() == "#ABCD");
        }
    }
}

SCENARIO("DynamicPrintConfig serialization", "[Config]") {
    WHEN("DynamicPrintConfig is serialized and deserialized") {
        FullPrintConfig full_print_config;
        DynamicPrintConfig cfg;
        cfg.apply(full_print_config, false);

        std::string serialized;
        try {
            std::ostringstream ss;
            cereal::BinaryOutputArchive oarchive(ss);
            oarchive(cfg);
            serialized = ss.str();
        } catch (const std::runtime_error & /* e */) {
            // e.what();
        }

        THEN("Config object contains ini file options.") {
            DynamicPrintConfig cfg2;
            try {
                std::stringstream ss(serialized);
                cereal::BinaryInputArchive iarchive(ss);
                iarchive(cfg2);
            } catch (const std::runtime_error & /* e */) {
                // e.what();
            }
            REQUIRE(cfg == cfg2);
        }
    }
}

TEST_CASE("DynamicPrintConfig normalizes support filament types from filament_ids", "[Config]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionStrings>("filament_type", true)->values      = { "PLA", "PA" };
    config.option<ConfigOptionStrings>("filament_ids", true)->values       = { "GFS00", "GFS01" };
    config.option<ConfigOptionBools>("filament_is_support", true)->values  = { true, true };

    std::string display_type;
    CHECK(config.get_filament_type(display_type, 0) == "PLA-S");
    CHECK(display_type == "Sup.PLA");

    CHECK(config.get_filament_type(display_type, 1) == "PA-S");
    CHECK(display_type == "Sup.PA");
}

TEST_CASE("DynamicPrintConfig keeps ordinary filament types unchanged", "[Config]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.option<ConfigOptionStrings>("filament_type", true)->values      = { "PLA" };
    config.option<ConfigOptionStrings>("filament_ids", true)->values       = { "GFSL99" };
    config.option<ConfigOptionBools>("filament_is_support", true)->values  = { false };

    std::string display_type;
    CHECK(config.get_filament_type(display_type, 0) == "PLA");
    CHECK(display_type == "PLA");
}
