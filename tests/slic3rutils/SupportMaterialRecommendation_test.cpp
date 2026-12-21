#include <catch2/catch_test_macros.hpp>
#include <boost/filesystem.hpp>

#include "libslic3r/Format/bbs_3mf.hpp"

#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/SupportMaterialRecommendation.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {
ModelObject* add_model(Model& model, int filament)
{
    auto* object = model.add_object();
    object->add_volume(make_cube(10, 10, 10));
    object->config.set_key_value("extruder", new ConfigOptionInt(filament));
    return object;
}
}

TEST_CASE("PLA/PETG automatic recommendations require a safe scope", "[support_recommendation]")
{
    Model model;
    const std::vector<std::string> materials{"PLA", "PETG"};
    DynamicPrintConfig process;
    process.set_key_value("support_interface_bottom_layers", new ConfigOptionInt(2));
    using Scope = SupportRecommendationScope;
    auto assess = [&](int interface_filament, const ModelObjectPtrs& objects, Scope scope = Scope::Global) {
        return assess_pla_petg_support(interface_filament, objects, process, materials, materials.size(), scope);
    };
    auto* pla = add_model(model, 1);
    REQUIRE(assess(2, model.objects) == SupportRecommendation::Automatic);
    REQUIRE(assess(1, model.objects) == SupportRecommendation::NoMatch);
    REQUIRE(assess(0, model.objects) == SupportRecommendation::NoMatch);
    REQUIRE(assess(2, {}) == SupportRecommendation::NoMatch);

    auto* petg = add_model(model, 2);
    REQUIRE(assess(2, model.objects) == SupportRecommendation::Advice);
    REQUIRE(assess(1, model.objects) == SupportRecommendation::Advice);
    REQUIRE(assess(1, {petg}) == SupportRecommendation::Automatic);
    REQUIRE(assess(2, {petg}) == SupportRecommendation::NoMatch);
    REQUIRE(assess(2, {pla}, Scope::AdviceOnly) == SupportRecommendation::Advice);

    auto* another_pla = add_model(model, 1);
    REQUIRE(assess(2, {pla, another_pla}, Scope::SingleObject) == SupportRecommendation::Advice);
    another_pla->config.set_key_value("support_interface_filament", new ConfigOptionInt(0));
    REQUIRE(assess(2, {pla, another_pla}) == SupportRecommendation::Advice);
    another_pla->config.set_key_value("support_interface_filament", new ConfigOptionInt(1));
    REQUIRE(assess(2, {pla, another_pla}) == SupportRecommendation::Advice);
    another_pla->config.set_key_value("support_interface_filament", new ConfigOptionInt(2));
    REQUIRE(assess(2, {pla, another_pla}) == SupportRecommendation::Automatic);
    another_pla->config.set_key_value("support_top_z_distance", new ConfigOptionFloat(0.2));
    // A local Z distance constrains which global settings can be applied, not the material pairing.
    REQUIRE(assess(2, {pla, another_pla}) == SupportRecommendation::Automatic);
    REQUIRE(assess(2, {another_pla}, Scope::SingleObject) == SupportRecommendation::Automatic);
}

TEST_CASE("PLA/PETG recommendations account for model material overrides", "[support_recommendation]")
{
    Model model;
    auto* object = add_model(model, 1);
    DynamicPrintConfig process;
    process.set_key_value("support_interface_bottom_layers", new ConfigOptionInt(2));
    std::vector<std::string> materials{"PLA", "PETG"};
    auto assess = [&] { return assess_pla_petg_support(2, model.objects, process, materials, materials.size(), SupportRecommendationScope::Global); };

    SECTION("A feature uses another material")
    {
        process.set_key_value("wall_filament", new ConfigOptionInt(2));
        REQUIRE(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("wall_filament", new ConfigOptionInt(1));
        REQUIRE(assess() == SupportRecommendation::Automatic);
    }
    SECTION("A second part uses the interface material")
    {
        auto* part = object->add_volume(make_cube(5, 5, 5));
        part->config.set_key_value("extruder", new ConfigOptionInt(2));
        REQUIRE(assess() == SupportRecommendation::Advice);
    }
    SECTION("A feature uses a virtual filament")
    {
        process.set_key_value("wall_filament", new ConfigOptionInt(3));
        REQUIRE(assess_pla_petg_support(2, model.objects, process, materials, 3,
                    SupportRecommendationScope::Global) == SupportRecommendation::Advice);
    }
    SECTION("Flushing into the model can change the actual material")
    {
        object->config.set_key_value("flush_into_objects", new ConfigOptionBool(true));
        REQUIRE(assess() == SupportRecommendation::Advice);
    }
    SECTION("A disabled bottom interface does not invalidate the material pairing")
    {
        object->config.set_key_value("support_interface_bottom_layers", new ConfigOptionInt(0));
        REQUIRE(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("support_on_build_plate_only", new ConfigOptionBool(true));
        REQUIRE(assess() == SupportRecommendation::Automatic);
    }
    SECTION("A model uses a missing material")
    {
        object->config.set_key_value("extruder", new ConfigOptionInt(3));
        REQUIRE(assess() == SupportRecommendation::Advice);
    }
}

TEST_CASE("PLA/PETG recommendations use effective material settings", "[support_recommendation]")
{
    Model model;
    auto* object = add_model(model, 1);
    DynamicPrintConfig process;
    process.set_key_value("support_interface_bottom_layers", new ConfigOptionInt(2));
    std::vector<std::string> materials{"PLA", "PETG"};
    SupportRecommendationPlates affected_plates;
    auto assess = [&] {
        return assess_pla_petg_support(2, model.objects, process, materials, materials.size(),
            SupportRecommendationScope::SingleObject, affected_plates);
    };

    SECTION("A layer-height range alone does not introduce a material change")
    {
        auto& range = object->layer_config_ranges[{0.0, 2.0}];
        range.set_key_value("layer_height", new ConfigOptionFloat(0.12));
        range.set_key_value("extruder", new ConfigOptionInt(0));
        materials.front() = "PETG";
        CHECK(assess() == SupportRecommendation::NoMatch);
        materials.front() = "PLA";
        CHECK(assess() == SupportRecommendation::Automatic);
        range.set_key_value("extruder", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
        materials.front() = "PETG";
        CHECK(assess() == SupportRecommendation::NoMatch);
    }
    SECTION("An explicit object setting overrides process flushing")
    {
        for (const char* key : {"flush_into_objects", "flush_into_infill"}) {
            process.set_key_value(key, new ConfigOptionBool(true));
            CHECK(assess() == SupportRecommendation::Advice);
            object->config.set_key_value(key, new ConfigOptionBool(false));
            CHECK(assess() == SupportRecommendation::Automatic);
        }
    }
    SECTION("Only plates with an affected instance contribute overrides or tool changes")
    {
        DynamicPrintConfig clean_plate, other_plate;
        model.plates_custom_gcodes[1] = {CustomGCode::MultiAsSingle, {{0.4, CustomGCode::ToolChange, 2, {}, {}}}};
        affected_plates.emplace(0, &clean_plate);
        CHECK(assess() == SupportRecommendation::Automatic);
        affected_plates.emplace(1, &other_plate);
        CHECK(assess() == SupportRecommendation::Advice);
        model.plates_custom_gcodes.clear();
        other_plate.set_key_value("flush_into_objects", new ConfigOptionBool(true));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("flush_into_objects", new ConfigOptionBool(false));
        CHECK(assess() == SupportRecommendation::Automatic);
    }
    SECTION("New plate overrides are conservative until classified in the configuration definition")
    {
        DynamicPrintConfig plate;
        affected_plates.emplace(0, &plate);
        plate.set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(btDefault));
        plate.set_key_value("bridge_speed", new ConfigOptionFloats{35.});
        CHECK(assess() == SupportRecommendation::Automatic);
        plate.set_key_value("support_filament", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
        plate.erase("support_filament");
        plate.set_key_value("extruder", new ConfigOptionInt(0));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("A sparse infill filament only counts when sparse infill is enabled")
    {
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        CHECK(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(15));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("A speed-only modifier does not change the material pairing")
    {
        object->config.set_key_value("extruder", new ConfigOptionInt(2));
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        modifier->config.set_key_value("outer_wall_speed", new ConfigOptionFloats{40.});
        modifier->config.set_key_value("bridge_speed", new ConfigOptionFloats{35.});
        modifier->config.set_key_value("extruder", new ConfigOptionInt(0));
        CHECK(assess() == SupportRecommendation::NoMatch);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Advice);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(0));
        object->config.set_key_value("extruder", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Automatic);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Automatic);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(0));
        modifier->config.set_key_value("wall_loops", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Automatic);
        std::swap(materials[0], materials[1]);
        CHECK(assess() == SupportRecommendation::Automatic);
    }
    SECTION("Modifier walls activate dormant gap fill only for classic walls")
    {
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        modifier->config.set_key_value("wall_loops", new ConfigOptionInt(2));
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        object->config.set_key_value("wall_loops", new ConfigOptionInt(1));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{30.});
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Arachne));
        CHECK(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(15));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Classic));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{0.});
        CHECK(assess() == SupportRecommendation::Automatic);
    }
    SECTION("Modifier slots follow default inheritance and explicit part assignments")
    {
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(1));
        object->config.set_key_value("extruder", new ConfigOptionInt(0));
        CHECK(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("extruder", new ConfigOptionInt(2));
        object->volumes.front()->config.set_key_value("extruder", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Automatic);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("Parts and modifiers may use different slots of the same material")
    {
        materials.emplace_back("PLA");
        auto* part = object->add_volume(make_cube(6, 6, 6));
        part->config.set_key_value("extruder", new ConfigOptionInt(3));
        auto* first = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        first->config.set_key_value("extruder", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Automatic);
        auto* second = object->add_volume(make_cube(4, 4, 4), ModelVolumeType::PARAMETER_MODIFIER);
        second->config.set_key_value("extruder", new ConfigOptionInt(3));
        CHECK(assess() == SupportRecommendation::Automatic);
        materials = {"PETG", "PLA", "PETG"};
        CHECK(assess() == SupportRecommendation::Automatic);
        part->config.set_key_value("extruder", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
        part->config.set_key_value("extruder", new ConfigOptionInt(1));
        second->config.set_key_value("extruder", new ConfigOptionInt(4));
        // Slot 4 exists as a virtual filament and may change material between layers.
        CHECK(assess_pla_petg_support(2, model.objects, process, materials, 4,
                  SupportRecommendationScope::SingleObject, affected_plates) == SupportRecommendation::Advice);
        for (int slot : {2, 4, 3}) {
            if (slot == 3)
                materials[2].clear();
            second->config.set_key_value("extruder", new ConfigOptionInt(slot));
            CHECK(assess() == SupportRecommendation::Advice);
        }
    }
    SECTION("Modifier density can activate sparse and solid infill")
    {
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Arachne));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        modifier->config.set_key_value("extruder", new ConfigOptionInt(1));
        modifier->config.set_key_value("wall_loops", new ConfigOptionInt(4));
        for (double density : {50., 80., 100.}) {
            modifier->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(density));
            CHECK(assess() == SupportRecommendation::Automatic);
            process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
            CHECK(assess() == SupportRecommendation::Advice);
            process.erase("sparse_infill_filament");
            process.set_key_value("solid_infill_filament", new ConfigOptionInt(2));
            CHECK(assess() == SupportRecommendation::Advice);
            process.erase("solid_infill_filament");
        }
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        modifier->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        CHECK(assess() == SupportRecommendation::Automatic);
    }
    SECTION("Sparse density and filament overrides stay paired across modifiers")
    {
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Arachne));
        object->config.set_key_value("gap_fill_target", new ConfigOptionEnum<GapFillTarget>(gftNowhere));
        auto* first = object->add_volume(make_cube(6, 6, 6), ModelVolumeType::PARAMETER_MODIFIER);
        auto check_scopes = [&](SupportRecommendation expected) {
            CHECK(assess() == expected);
            CHECK(assess_pla_petg_support(2, model.objects, process, materials, materials.size(),
                      SupportRecommendationScope::Global, affected_plates) == expected);
        };

        process.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        first->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50));
        first->config.set_key_value("sparse_infill_filament", new ConfigOptionInt(1));
        check_scopes(SupportRecommendation::Automatic);
        first->config.set_key_value("sparse_infill_filament", new ConfigOptionInt(0));
        check_scopes(SupportRecommendation::Advice);

        process.set_key_value("sparse_infill_density", new ConfigOptionPercent(20));
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(1));
        first->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        first->config.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        check_scopes(SupportRecommendation::Automatic);

        // A later density-only modifier can inherit PETG in the overlap.
        auto* second = object->add_volume(make_cube(4, 4, 4), ModelVolumeType::PARAMETER_MODIFIER);
        second->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(80));
        check_scopes(SupportRecommendation::Advice);
        second->config.set_key_value("sparse_infill_filament", new ConfigOptionInt(1));
        check_scopes(SupportRecommendation::Automatic);
    }
    SECTION("Shell modifiers check the solid infill material they activate")
    {
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        for (const char* key : {"top_shell_layers", "bottom_shell_layers"}) {
            modifier->config.set_key_value(key, new ConfigOptionInt(3));
            CHECK(assess() == SupportRecommendation::Automatic);
            process.set_key_value("solid_infill_filament", new ConfigOptionInt(2));
            CHECK(assess() == SupportRecommendation::Advice);
            modifier->config.set_key_value(key, new ConfigOptionInt(0));
            CHECK(assess() == SupportRecommendation::Automatic);
            process.erase("solid_infill_filament");
        }
    }
    SECTION("Gap fill and wall modifiers can activate infill together")
    {
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Classic));
        object->config.set_key_value("wall_loops", new ConfigOptionInt(1));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{0.});
        auto* walls = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        walls->config.set_key_value("wall_loops", new ConfigOptionInt(2));
        auto* gap = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        gap->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{30.});
        CHECK(assess() == SupportRecommendation::Automatic);
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
        gap->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{0.});
        CHECK(assess() == SupportRecommendation::Automatic);
    }
    SECTION("Extra walls and infill density modifiers can activate walls together")
    {
        object->config.set_key_value("wall_loops", new ConfigOptionInt(0));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        auto* walls = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        walls->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(true));
        auto* fill = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        fill->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50));
        CHECK(assess() == SupportRecommendation::Automatic);
        process.set_key_value("wall_filament", new ConfigOptionInt(2));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("Feature filament overrides check active materials and reject virtual slots")
    {
        materials.emplace_back("PLA");
        object->config.set_key_value("wall_loops", new ConfigOptionInt(3));
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(3));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50));
        auto* modifier = object->add_volume(make_cube(5, 5, 5), ModelVolumeType::PARAMETER_MODIFIER);
        for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament"}) {
            modifier->config.set_key_value(key, new ConfigOptionInt(3));
            CHECK(assess() == SupportRecommendation::Automatic);
            modifier->config.set_key_value(key, new ConfigOptionInt(2));
            CHECK(assess() == SupportRecommendation::Advice);
            modifier->config.set_key_value(key, new ConfigOptionInt(4));
            CHECK(assess_pla_petg_support(2, model.objects, process, materials, 4,
                SupportRecommendationScope::SingleObject, affected_plates) == SupportRecommendation::Advice);
            modifier->config.set_key_value(key, new ConfigOptionInt(0));
            CHECK(assess() == SupportRecommendation::Automatic);
        }
    }
    SECTION("Solid infill is dormant when shells and sparse infill are disabled")
    {
        process.set_key_value("solid_infill_filament", new ConfigOptionInt(2));
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        CHECK(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("extra_solid_infills", new ConfigOptionString("1"));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.erase("extra_solid_infills");
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(15));
        object->config.set_key_value("minimum_sparse_infill_area", new ConfigOptionFloat(10.));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("A wall filament can be used by a brim even when walls are disabled")
    {
        process.set_key_value("wall_filament", new ConfigOptionInt(2));
        object->config.set_key_value("wall_loops", new ConfigOptionInt(0));
        object->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
        CHECK(assess() == SupportRecommendation::Automatic);
        object->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btAutoBrim));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim));
        object->config.set_key_value("only_one_wall_first_layer", new ConfigOptionBool(true));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.erase("only_one_wall_first_layer");
        object->config.set_key_value("alternate_extra_wall", new ConfigOptionBool(true));
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.erase("alternate_extra_wall");
        object->config.set_key_value("wall_loops", new ConfigOptionInt(1));
        CHECK(assess() == SupportRecommendation::Advice);
    }
    SECTION("Classic wall gap fill can use the sparse slot at zero density")
    {
        process.set_key_value("sparse_infill_filament", new ConfigOptionInt(2));
        process.set_key_value("solid_infill_filament", new ConfigOptionInt(2));
        object->config.set_key_value("top_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
        object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0));
        object->config.set_key_value("wall_loops", new ConfigOptionInt(2));
        object->config.set_key_value("wall_generator", new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Classic));
        object->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{30.});
        CHECK(assess() == SupportRecommendation::Advice);
        object->config.set_key_value("gap_infill_speed", new ConfigOptionFloats{0.});
        CHECK(assess() == SupportRecommendation::Automatic);
    }
}

TEST_CASE("Accepted PLA/PETG settings replace old object overrides with explicit zero", "[support_recommendation]")
{
    Model model;
    auto* object = add_model(model, 1);
    auto* other = add_model(model, 1);
    for (auto* target : {object, other}) {
        target->config.set_key_value("support_bottom_z_distance", new ConfigOptionFloat(0.2));
        target->config.set_key_value("support_bottom_interface_spacing", new ConfigOptionFloat(0.5));
    }
    DynamicPrintConfig process;
    process.set_key_value("support_bottom_z_distance", new ConfigOptionFloat(0));
    process.set_key_value("support_bottom_interface_spacing", new ConfigOptionFloat(0));
    process.set("support_top_z_distance", 0., true);
    process.set("support_interface_bottom_layers", 2, true);
    const auto changes = pla_petg_object_support_changes(process, *object);
    REQUIRE(changes.keys() == t_config_option_keys{"support_bottom_interface_spacing", "support_bottom_z_distance"});

    REQUIRE(object->config.opt_float("support_bottom_z_distance") == 0.2);
    apply_pla_petg_support_object_settings({{object, changes}});
    REQUIRE(object->config.has("support_bottom_z_distance"));
    REQUIRE(object->config.has("support_bottom_interface_spacing"));
    REQUIRE(other->config.opt_float("support_bottom_z_distance") == 0.2);
    REQUIRE(other->config.opt_float("support_bottom_interface_spacing") == 0.5);

    model.add_default_instances();
    object->name = "accepted";
    other->name = "untouched";
    DynamicPrintConfig saved_process;
    saved_process.set_key_value("filament_colour", new ConfigOptionStrings{"#FFFFFF", "#000000"});
    saved_process.set_key_value("filament_diameter", new ConfigOptionFloats{1.75, 1.75});
    saved_process.set_key_value("support_top_z_distance", new ConfigOptionFloat(0));
    saved_process.set_key_value("support_bottom_z_distance", new ConfigOptionFloat(0.3));
    saved_process.set_key_value("support_bottom_interface_spacing", new ConfigOptionFloat(0.6));
    const auto scratch = boost::filesystem::temp_directory_path() /
        boost::filesystem::unique_path("support-recommendation-%%%%%%%%");
    REQUIRE(boost::filesystem::create_directory(scratch));
    const ScopeGuard cleanup([&] { boost::system::error_code ec; boost::filesystem::remove_all(scratch, ec); });
    const auto filename = (scratch / "roundtrip.3mf").string();
    model.set_backup_path((scratch / "model").string());
    std::set<std::pair<int, int>> instances{{0, 0}, {1, 0}};
    PlateData plate(0, instances, false);
    StoreParams store;
    store.path = filename.c_str();
    store.model = &model;
    store.config = &saved_process;
    store.plate_data_list = {&plate};
    store.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence;
    REQUIRE(store_bbs_3mf(store));

    Model restored;
    restored.set_backup_path((scratch / "restored").string());
    DynamicPrintConfig restored_config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Disable};
    PlateDataPtrs restored_plates;
    const ScopeGuard release_plates([&] { release_PlateData_list(restored_plates); });
    std::vector<Preset*> presets;
    bool is_bbs = false;
    Semver version;
    REQUIRE(load_bbs_3mf(filename.c_str(), &restored_config, &substitutions, &restored, &restored_plates,
        &presets, &is_bbs, &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig));
    Print print;
    print.set_status_silent();
    auto slicing_config = DynamicPrintConfig::full_print_config();
    slicing_config.apply(restored_config);
    print.apply(restored, slicing_config);
    REQUIRE(print.objects().size() == 2);
    std::set<std::string> sliced_names;
    for (const auto* sliced : print.objects()) {
        const auto& name = sliced->model_object()->name;
        sliced_names.insert(name);
        const bool accepted = name == "accepted";
        REQUIRE(sliced->config().support_bottom_z_distance.value == (accepted ? 0 : 0.2));
        REQUIRE(sliced->config().support_bottom_interface_spacing.value == (accepted ? 0 : 0.5));
    }
    REQUIRE(sliced_names == std::set<std::string>{"accepted", "untouched"});

    REQUIRE(pla_petg_object_support_changes(process, *object).empty());
}

TEST_CASE("Global PLA/PETG recommendations only list effective changes", "[support_recommendation]")
{
    Model model;
    DynamicPrintConfig process;
    process.set("support_top_z_distance", 0.2, true);
    process.set("support_bottom_z_distance", 0.2, true);
    process.set("support_interface_spacing", 0.5, true);
    process.set("support_bottom_interface_spacing", 0.5, true);
    process.set_key_value("support_base_pattern", new ConfigOptionEnum<SupportMaterialPattern>(smpHoneycomb));
    process.set_key_value("support_interface_pattern", new ConfigOptionEnum<SupportMaterialInterfacePattern>(smipGrid));
    process.set("support_interface_top_layers", 2, true);
    process.set("support_interface_bottom_layers", 2, true);
    auto* first = add_model(model, 1);
    auto* second = add_model(model, 1);
    const auto all_changes = pla_petg_global_support_changes(process, model.objects);
    REQUIRE(all_changes.keys().size() == 7);
    for (const auto& key : all_changes.keys()) {
        first->config.set_key_value(key, process.option(key)->clone());
        const auto changes = pla_petg_global_support_changes(process, model.objects);
        CAPTURE(key);
        CHECK_FALSE(changes.has(key));
        if (key == "support_top_z_distance")
            CHECK_FALSE(changes.has("support_bottom_z_distance"));
        first->config.erase(key);
    }
    first->config.apply(all_changes);
    CHECK(pla_petg_global_support_changes(process, model.objects) == all_changes);
    second->config.apply(all_changes);
    CHECK(pla_petg_global_support_changes(process, model.objects).empty());

    first->config.set("support_interface_top_layers", 1);
    second->config.erase("support_interface_top_layers");
    second->config.erase("support_top_z_distance");
    process.set("support_interface_top_layers", 0);
    CHECK(pla_petg_global_support_changes(process, model.objects).empty());
}

TEST_CASE("A batch writes only the changes planned for each PLA/PETG object", "[support_recommendation]")
{
    Model model;
    auto* first = add_model(model, 1);
    auto* second = add_model(model, 1);
    auto* unselected = add_model(model, 1);
    DynamicPrintConfig process;
    process.set("support_top_z_distance", 0., true);
    process.set("support_bottom_z_distance", 0., true);
    process.set("support_bottom_interface_spacing", 0., true);
    process.set("support_interface_bottom_layers", 2, true);
    first->config.set("support_bottom_z_distance", 0.2);
    second->config.set("support_bottom_interface_spacing", 0.5);
    unselected->config.set("support_bottom_z_distance", 0.3);

    auto first_patch = pla_petg_object_support_changes(process, *first);
    auto second_patch = pla_petg_object_support_changes(process, *second);
    REQUIRE(first_patch.keys() == t_config_option_keys{"support_bottom_z_distance"});
    REQUIRE(second_patch.keys() == t_config_option_keys{"support_bottom_interface_spacing"});
    apply_pla_petg_support_object_settings({{first, first_patch}, {second, second_patch}});
    CHECK(first->config.opt_float("support_bottom_z_distance") == 0.);
    CHECK_FALSE(first->config.has("support_bottom_interface_spacing"));
    CHECK(second->config.opt_float("support_bottom_interface_spacing") == 0.);
    CHECK_FALSE(second->config.has("support_bottom_z_distance"));
    CHECK(unselected->config.opt_float("support_bottom_z_distance") == 0.3);
    CHECK(pla_petg_object_support_changes(process, *first).empty());
    CHECK(pla_petg_object_support_changes(process, *second).empty());
}

TEST_CASE("PLA/PETG recommendations preserve the bottom clearance of same-material support", "[support_recommendation]")
{
    Model model;
    auto* first = add_model(model, 1);
    auto* second = add_model(model, 1);
    DynamicPrintConfig process;
    process.set("support_top_z_distance", 0.2, true);
    process.set("support_bottom_z_distance", 0., true);
    process.set("support_interface_spacing", 0.5, true);
    process.set("support_bottom_interface_spacing", 0.5, true);
    process.set("support_interface_top_layers", 2, true);
    process.set("support_interface_bottom_layers", 0, true);
    process.set("support_interface_filament", 2, true);
    process.set("support_filament", 1, true);
    process.set("support_on_build_plate_only", false, true);
    process.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stNormalAuto));

    SECTION("A same-material bottom contact inherits the top clearance") {}
    SECTION("A bed-only object with support enforcers can still have bottom contacts")
    {
        process.set("support_on_build_plate_only", true);
        first->add_volume(make_cube(1, 1, 1), ModelVolumeType::SUPPORT_ENFORCER);
        second->add_volume(make_cube(1, 1, 1), ModelVolumeType::SUPPORT_ENFORCER);
    }
    for (const auto& patch : {pla_petg_global_support_changes(process, model.objects), pla_petg_object_support_changes(process, *first)}) {
        CHECK(patch.has("support_interface_spacing"));
        CHECK(patch.has("support_interface_top_layers"));
        CHECK_FALSE(patch.has("support_top_z_distance"));
        CHECK_FALSE(patch.has("support_bottom_interface_spacing"));
        CHECK_FALSE(patch.has("support_bottom_z_distance"));
    }

    first->config.set("support_bottom_z_distance", 0.3);
    const auto fixed_gap = pla_petg_object_support_changes(process, *first);
    CHECK(fixed_gap.has("support_top_z_distance"));
    CHECK_FALSE(fixed_gap.has("support_bottom_z_distance"));
    CHECK_FALSE(pla_petg_global_support_changes(process, model.objects).has("support_top_z_distance"));

    for (int layers : {-1, 2}) {
        first->config.set("support_interface_bottom_layers", layers);
        const auto with_bottom = pla_petg_object_support_changes(process, *first);
        CHECK(with_bottom.has("support_top_z_distance"));
        CHECK(with_bottom.has("support_bottom_z_distance"));
        CHECK(with_bottom.has("support_bottom_interface_spacing"));
    }

    auto* bed_only = add_model(model, 1);
    bed_only->config.set("support_on_build_plate_only", true);
    bed_only->config.set("raft_layers", 3);
    bed_only->config.set("raft_contact_distance", 0.2);
    bed_only->config.set("support_ironing", true);
    const auto raft_patch = pla_petg_object_support_changes(process, *bed_only);
    REQUIRE(raft_patch.has("support_top_z_distance"));
    CHECK_FALSE(raft_patch.has("support_interface_spacing"));
    PrintObjectConfig raft_config;
    raft_config.apply(process, true);
    raft_config.apply(bed_only->config.get(), true);
    const auto raft_slicing = [&] {
        return SlicingParameters::create_from_config(PrintConfig::defaults(), raft_config, 10., {0}, Vec3d::Ones());
    };
    CHECK(raft_slicing().gap_raft_object > 0.);
    raft_config.apply(raft_patch, true);
    CHECK(raft_slicing().gap_raft_object == 0.);

    second->config.set("support_filament", 2);
    CHECK(pla_petg_object_support_changes(process, *second).has("support_top_z_distance"));
}

TEST_CASE("PLA/PETG bottom recommendations use the final support style", "[support_recommendation]")
{
    Model model;
    auto* object = add_model(model, 1);
    DynamicPrintConfig process;
    process.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTreeAuto));
    process.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsTreeOrganic));
    process.set("support_top_z_distance", 0.2, true);
    process.set("support_bottom_z_distance", 0.3, true);
    process.set("support_bottom_interface_spacing", 0.5, true);
    process.set("support_interface_top_layers", 3, true);
    process.set("support_interface_bottom_layers", -1, true);

    for (const auto& patch : {pla_petg_object_support_changes(process, *object), pla_petg_global_support_changes(process, model.objects)}) {
        CHECK(patch.has("support_top_z_distance"));
        CHECK_FALSE(patch.has("support_bottom_z_distance"));
        CHECK_FALSE(patch.has("support_bottom_interface_spacing"));
    }

    object->config.set("support_bottom_z_distance", 0.);
    CHECK_FALSE(pla_petg_object_support_changes(process, *object).has("support_top_z_distance"));
    object->config.erase("support_bottom_z_distance");

    process.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsDefault));
    const auto hybrid = pla_petg_global_support_changes(process, model.objects);
    CHECK(hybrid.has("support_top_z_distance"));
    CHECK(hybrid.has("support_bottom_z_distance"));
    CHECK(hybrid.has("support_bottom_interface_spacing"));

    // A local top gap can prevent the global change that would select Hybrid.
    object->config.set("support_top_z_distance", 0.2);
    auto* other = add_model(model, 1);
    other->config.set("support_top_z_distance", 0.);
    const auto still_organic = pla_petg_global_support_changes(process, model.objects);
    CHECK_FALSE(still_organic.has("support_top_z_distance"));
    CHECK_FALSE(still_organic.has("support_bottom_interface_spacing"));
}

TEST_CASE("Dedicated support recommendations omit the bottom settings", "[support_recommendation]")
{
    DynamicPrintConfig current;
    current.set_key_value("support_top_z_distance", new ConfigOptionFloat(0.2));
    current.set_key_value("support_bottom_z_distance", new ConfigOptionFloat(0.2));
    current.set_key_value("support_bottom_interface_spacing", new ConfigOptionFloat(0.5));
    REQUIRE(support_recommendation_changes(true, current).keys() == t_config_option_keys{"support_top_z_distance"});
}

TEST_CASE("Support recommendations show small nonzero distances", "[support_recommendation]")
{
    const wxString zero = format_support_recommendation_distance(0);
    REQUIRE(zero == "0");
    REQUIRE(format_support_recommendation_distance(0.004) != zero);
    REQUIRE(format_support_recommendation_distance(0.000001) != zero);
}
