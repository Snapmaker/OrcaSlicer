#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "libslic3r/Model.hpp"
#include "libslic3r/Format/3mf.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Format/STL.hpp"

#include <boost/filesystem/operations.hpp>

using namespace Slic3r;

SCENARIO("Reading 3mf file", "[3mf]") {
    GIVEN("umlauts in the path of the file") {
        Model model;
        WHEN("3mf model is read") {
        	std::string path = std::string(TEST_DATA_DIR) + "/test_3mf/Geräte/Büchse.3mf";
        	DynamicPrintConfig config;
            ConfigSubstitutionContext ctxt{ ForwardCompatibilitySubstitutionRule::Disable };
            bool ret = load_3mf(path.c_str(), config, ctxt, &model, false);
            THEN("load should succeed") {
                REQUIRE(ret);
            }
        }
    }
}

SCENARIO("Export+Import geometry to/from 3mf file cycle", "[3mf]") {
    GIVEN("world vertices coordinates before save") {
        // load a model from stl file
        Model src_model;
        std::string src_file = std::string(TEST_DATA_DIR) + "/test_3mf/Prusa.stl";
        load_stl(src_file.c_str(), &src_model);
        src_model.add_default_instances();

        ModelObject* src_object = src_model.objects.front();

        // apply generic transformation to the 1st volume
        Geometry::Transformation src_volume_transform;
        src_volume_transform.set_offset({ 10.0, 20.0, 0.0 });
        src_volume_transform.set_rotation({ Geometry::deg2rad(25.0), Geometry::deg2rad(35.0), Geometry::deg2rad(45.0) });
        src_volume_transform.set_scaling_factor({ 1.1, 1.2, 1.3 });
        src_volume_transform.set_mirror({ -1.0, 1.0, -1.0 });
        src_object->volumes.front()->set_transformation(src_volume_transform);

        // apply generic transformation to the 1st instance
        Geometry::Transformation src_instance_transform;
        src_instance_transform.set_offset({ 5.0, 10.0, 0.0 });
        src_instance_transform.set_rotation({ Geometry::deg2rad(12.0), Geometry::deg2rad(13.0), Geometry::deg2rad(14.0) });
        src_instance_transform.set_scaling_factor({ 0.9, 0.8, 0.7 });
        src_instance_transform.set_mirror({ 1.0, -1.0, -1.0 });
        src_object->instances.front()->set_transformation(src_instance_transform);

        WHEN("model is saved+loaded to/from 3mf file") {
            // save the model to 3mf file
            std::string test_file = std::string(TEST_DATA_DIR) + "/test_3mf/prusa.3mf";
            store_3mf(test_file.c_str(), &src_model, nullptr, false);

            // load back the model from the 3mf file
            Model dst_model;
            DynamicPrintConfig dst_config;
            {
                ConfigSubstitutionContext ctxt{ ForwardCompatibilitySubstitutionRule::Disable };
                load_3mf(test_file.c_str(), dst_config, ctxt, &dst_model, false);
            }
            boost::filesystem::remove(test_file);

            // compare meshes
            TriangleMesh src_mesh = src_model.mesh();
            TriangleMesh dst_mesh = dst_model.mesh();

            bool res = src_mesh.its.vertices.size() == dst_mesh.its.vertices.size();
            if (res) {
                for (size_t i = 0; i < dst_mesh.its.vertices.size(); ++i) {
                    res &= dst_mesh.its.vertices[i].isApprox(src_mesh.its.vertices[i]);
                }
            }
            THEN("world vertices coordinates after load match") {
                REQUIRE(res);
            }
        }
    }
}

SCENARIO("2D convex hull of sinking object", "[3mf]") {
    GIVEN("model") {
        // load a model
        Model model;
        std::string src_file = std::string(TEST_DATA_DIR) + "/test_3mf/Prusa.stl";
        load_stl(src_file.c_str(), &model);
        model.add_default_instances();

        WHEN("model is rotated, scaled and set as sinking") {
            ModelObject* object = model.objects.front();
            object->center_around_origin(false);

            // set instance's attitude so that it is rotated, scaled and sinking
            ModelInstance* instance = object->instances.front();
            instance->set_rotation(X, -M_PI / 4.0);
            instance->set_offset(Vec3d::Zero());
            instance->set_scaling_factor({ 2.0, 2.0, 2.0 });

            // calculate 2D convex hull
            Polygon hull_2d = object->convex_hull_2d(instance->get_transformation().get_matrix());

            // verify result
            Points result = {
                { -91501495, -15914144 },
                { 91501495, -15914144 },
                { 91501495, 13792823 },
                { 34846496, 14717717 },
                { -85501495, 13917981 },
                { -91501495, 13792823 }
            };

            // Allow 1um error due to floating point rounding.
            bool res = hull_2d.points.size() == result.size();
            if (res)
                for (size_t i = 0; i < result.size(); ++ i) {
                    const Point &p1 = result[i];
                    const Point &p2 = hull_2d.points[i];
                    if (std::abs(p1.x() - p2.x()) > 1 || std::abs(p1.y() - p2.y()) > 1) {
                        res = false;
                        break;
                    }
                }
            THEN("2D convex hull should match with reference") {
                REQUIRE(res);
            }
        }
    }
}


// OpenSCAD (lazy union, "color" 3MF material type) writes one m:colorgroup holding every color,
// leaves the object pindex at 0 ("Default") and sets the real color per triangle with p1.
TEST_CASE("OpenSCAD colorgroup colors map to filaments on import", "[3mf]") {
    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    bool                      is_bbl = false;
    Semver                    version;
    const std::string         path = std::string(TEST_DATA_DIR) + "/test_3mf/openscad_colorgroup.3mf";
    REQUIRE(load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl, &version, nullptr,
                         LoadStrategy::LoadModel | LoadStrategy::AddDefaultInstances));
    release_PlateData_list(plates);
    for (Preset* preset : presets)
        delete preset;

    REQUIRE(model.objects.size() == 3);
    std::map<std::string, int> extruder_by_name;
    for (const ModelObject* obj : model.objects) {
        const ConfigOption* opt = obj->config.get().option("extruder");
        extruder_by_name[obj->name] = opt ? opt->getInt() : 0;
    }
    // red, blue, red; the unused "Default" color does not take filament 1
    CHECK(extruder_by_name["OpenSCAD Model 1"] == 1);
    CHECK(extruder_by_name["OpenSCAD Model 2"] == 2);
    CHECK(extruder_by_name["OpenSCAD Model 3"] == 1);
}

// Triangles that mix p1 and no p1 must not depend on their order: both objects fall back to pindex (blue).
TEST_CASE("Mixed per-triangle p1 paints the p1 triangles over the pindex color on import", "[3mf]") {
    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    bool                      is_bbl = false;
    Semver                    version;
    const std::string         path = std::string(TEST_DATA_DIR) + "/test_3mf/openscad_mixed_p1.3mf";
    REQUIRE(load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl, &version, nullptr,
                         LoadStrategy::LoadModel | LoadStrategy::AddDefaultInstances));
    release_PlateData_list(plates);
    for (Preset* preset : presets)
        delete preset;

    REQUIRE(model.objects.size() == 2);
    std::map<std::string, int>         extruder_by_name;
    std::map<std::string, std::string> painted_by_name;
    for (const ModelObject* obj : model.objects) {
        const ConfigOption* opt = obj->config.get().option("extruder");
        extruder_by_name[obj->name] = opt ? opt->getInt() : 0;
        REQUIRE(obj->volumes.size() == 1);
        const ModelVolume* v = obj->volumes.front();
        for (int i = 0; i < int(v->mesh().its.indices.size()); ++i)
            if (std::string s = v->mmu_segmentation_facets.get_triangle_as_string(i); !s.empty())
                painted_by_name[obj->name] += std::to_string(i) + ":" + s + " ";
    }
    // Each object is blue (pindex 2) with one red triangle (p1 1), in either triangle order. Red comes first in the
    // colorgroup, so red is filament 1 and blue filament 2: the objects take 2 and the red triangle is painted 1 ("4").
    // Checking the value, not just equality, also fails when neither object gets an extruder (both 0).
    CHECK(extruder_by_name["p1 first"] == 2);
    CHECK(extruder_by_name["p1 last"] == 2);
    CHECK(painted_by_name["p1 first"] == "0:4 ");
    CHECK(painted_by_name["p1 last"].size() > 0);
    CHECK(painted_by_name["p1 last"].find(":4 ") != std::string::npos);
    CHECK(std::count(painted_by_name["p1 last"].begin(), painted_by_name["p1 last"].end(), ':') == 1);
}

// Filaments past 17 need TriangleSelector's continuation nibbles (18 = "0FC"); they used to be dropped silently.
// openscad_p1_20_colors.3mf: one prism on color 0, side j (1..19) has its first triangle (index 2j) in color j.
TEST_CASE("Per-triangle p1 past filament 17 paints with continuation nibbles on 3mf import", "[3mf]") {
    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    bool                      is_bbl = false;
    Semver                    version;
    const std::string         path = std::string(TEST_DATA_DIR) + "/test_3mf/openscad_p1_20_colors.3mf";
    REQUIRE(load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl, &version, nullptr,
                         LoadStrategy::LoadModel | LoadStrategy::AddDefaultInstances));
    release_PlateData_list(plates);
    for (Preset* preset : presets)
        delete preset;

    REQUIRE(model.objects.size() == 1);
    const ModelObject* obj = model.objects.front();
    const ConfigOption* opt = obj->config.get().option("extruder");
    CHECK((opt ? opt->getInt() : 0) == 1);
    REQUIRE(obj->volumes.size() == 1);
    const FacetsAnnotation& paint = obj->volumes.front()->mmu_segmentation_facets;
    const std::map<int, std::string> expected{{2, "8"},    {4, "0C"},   {6, "1C"},   {30, "DC"},  {32, "EC"},
                                              {34, "0FC"}, {36, "1FC"}, {38, "2FC"}};
    for (const auto& [idx, s] : expected)
        CHECK(paint.get_triangle_as_string(idx) == s);
    int painted = 0;
    for (int i = 0; i < 80; ++i)
        painted += !paint.get_triangle_as_string(i).empty();
    CHECK(painted == 19);
}
