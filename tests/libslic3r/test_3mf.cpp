#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Format/3mf.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/STL.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Zipper.hpp"

#include <boost/filesystem/operations.hpp>
#include <sstream>
#include <string_view>
#include <type_traits>

#ifdef SLIC3R_GUI
#include "libslic3r/Format/U1EntryConversion.hpp"
#include "u1c/error.hpp"
#endif

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

#ifdef SLIC3R_GUI
TEST_CASE("U1 entry errors retain their code and diagnostic as values", "[3mf]")
{
    using u1c::ErrorCode;
    static_assert(!std::is_base_of_v<std::exception, U1EntryConversionError>);
    const U1EntryConversionError internal_error("same diagnostic", ErrorCode::RequiredAssetMissing);
    const U1EntryConversionError wrapped("U1 conversion failed for 3D/part.model: same diagnostic", ErrorCode::InvalidGeometry, "1.2.3");

    CHECK(wrapped.code() == ErrorCode::InvalidGeometry);
    CHECK(wrapped.user_message() == "The model contains invalid geometry.");
    CHECK(internal_error.user_message() == "Internal error.");

    const auto details = wrapped.diagnostic();
    CHECK(details.find("category=File") != std::string::npos);
    CHECK(details.find("code=InvalidGeometry, kind=Parse") != std::string::npos);
    CHECK(details.find("3D/part.model: same diagnostic") != std::string::npos);
    CHECK(details.find("kernel_version=1.2.3") != std::string::npos);

    const U1EntryConversionError unknown("unknown diagnostic", static_cast<ErrorCode>(9999));
    CHECK(unknown.user_message() == "Internal error.");
    CHECK(unknown.diagnostic().find("code=UnknownErrorCode(9999), kind=Internal") != std::string::npos);
}

TEST_CASE("U1 import remaps native references without remapping converted object settings twice", "[3mf]")
{
    Model model;
    auto* object = model.add_object();
    auto* volume = object->add_volume(make_cube(10., 10., 10.));
    object->config.set("extruder", 0);
    volume->config.set("extruder", 3);
    TriangleSelector selector(volume->mesh());
    selector.set_facet(0, EnforcerBlockerType(3));
    selector.set_facet(1, EnforcerBlockerType(4));
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
    auto& range = object->layer_config_ranges[{0., 1.}];
    range.set("extruder", 4);
    range.set("wall_filament", 3);
    range.set("support_filament", 4);
    auto& commands = model.plates_custom_gcodes[0].gcodes;
    commands.push_back({1., CustomGCode::ToolChange, 3, "", ""});
    commands.push_back({2., CustomGCode::ToolChange, 4, "", ""});
    U1EntryConversion::remap_model_references(model, {});
    REQUIRE(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType(4)));
    REQUIRE(commands.size() == 2);

    U1EntryConversion::remap_model_references(model, {0, 1, 2, 0, 3});
    CHECK(object->config.extruder() == 0);
    CHECK(volume->config.extruder() == 3);
    CHECK(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType(3)));
    CHECK_FALSE(volume->mmu_segmentation_facets.has_facets(*volume, EnforcerBlockerType(4)));
    const auto removed_paint = volume->mmu_segmentation_facets.get_triangle_as_string(0);
    CHECK((removed_paint.empty() || removed_paint == "0"));
    CHECK(range.extruder() == 3);
    CHECK_FALSE(range.has("wall_filament"));
    CHECK(range.opt_int("support_filament") == 3);
    REQUIRE(commands.size() == 1);
    CHECK(commands.front().print_z == 2.);
    CHECK(commands.front().extruder == 3);
}

TEST_CASE("U1 sequential imports reset errors even for the same path", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    ScopeGuard cleanup([&] { conversion.reset(); });
    conversion.begin_import("first.3mf");
    conversion.record_error(U1EntryConversionError("first", u1c::ErrorCode::InvalidGeometry));
    conversion.record_error(U1EntryConversionError("later", u1c::ErrorCode::MalformedInput));
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);

    for (const auto* path : {"first.3mf", "second.3mf"}) {
        conversion.begin_import(path);
        CHECK(conversion.is_bound_to(path));
        CHECK_FALSE(conversion.error());
        CHECK_FALSE(conversion.active());
        CHECK_FALSE(conversion.completed_report());
        CHECK_FALSE(conversion.applied_report());
        conversion.record_error(U1EntryConversionError("file failure", u1c::ErrorCode::MalformedInput));
    }
}

TEST_CASE("U1 reports survive resource cleanup until the next file", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    ScopeGuard cleanup([&] { conversion.reset(); });
    conversion.begin_import("project.3mf");
    conversion.mark_config_applied("project.3mf");
    CHECK_FALSE(conversion.applied_report());
    conversion.mark_project_converted("project.3mf");
    REQUIRE(conversion.completed_report());
    CHECK_FALSE(conversion.applied_report());
    conversion.mark_config_applied("other.3mf");
    CHECK_FALSE(conversion.applied_report());
    conversion.release_reader("project.3mf");
    conversion.mark_config_applied("project.3mf");
    REQUIRE(conversion.applied_report());
    conversion.release_reader("project.3mf");
    CHECK_FALSE(conversion.active());
    CHECK(conversion.applied_report());

    conversion.begin_import("next.3mf");
    CHECK_FALSE(conversion.completed_report());
    CHECK_FALSE(conversion.applied_report());
    conversion.mark_project_converted("project.3mf");
    conversion.mark_config_applied("project.3mf");
    CHECK_FALSE(conversion.completed_report());
    CHECK_FALSE(conversion.applied_report());
    conversion.mark_project_converted("next.3mf");
    conversion.mark_config_applied("next.3mf");
    REQUIRE(conversion.applied_report());
    conversion.record_error(U1EntryConversionError("late failure", u1c::ErrorCode::MalformedInput));
    CHECK_FALSE(conversion.applied_report());
}

TEST_CASE("U1 failed imports retain errors after cleanup without affecting the next file", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    ScopeGuard cleanup([&] { conversion.reset(); });
    conversion.begin_import("failed.3mf");
    conversion.record_error(U1EntryConversionError("failed plan", u1c::ErrorCode::MalformedInput));
    // A stored failure must stop preparation before any ZIP or kernel access.
    mz_zip_archive archive{};
    REQUIRE_FALSE(conversion.prepare_reader(archive, "3D/3dmodel.model", "failed.3mf"));
    conversion.release_reader("failed.3mf");
    REQUIRE(conversion.error());
    mz_zip_archive_file_stat stat{};
    const auto entry = conversion.read_entry(archive, stat);
    CHECK(entry.failed);
    CHECK_FALSE(entry.bytes);

    conversion.begin_import("next.3mf");
    const auto next = conversion.read_entry(archive, stat);
    CHECK_FALSE(next.failed);
    CHECK_FALSE(next.bytes);
}

TEST_CASE("G-code stream imports ignore another file's U1 conversion state", "[3mf]")
{
    auto&      conversion = U1EntryConversion::instance();
    ScopeGuard cleanup([&] { conversion.reset(); });
    conversion.begin_import("other-project.3mf");
    conversion.record_error(U1EntryConversionError("other project failed", u1c::ErrorCode::InvalidGeometry));

    mz_zip_archive archive{};
    REQUIRE(mz_zip_writer_init_heap(&archive, 0, 0));
    ScopeGuard archive_cleanup([&] { mz_zip_writer_end(&archive); });
    const auto add_entry = [&](const char* name, std::string_view bytes) {
        REQUIRE(mz_zip_writer_add_mem(&archive, name, bytes.data(), bytes.size(), MZ_DEFAULT_COMPRESSION));
    };
    add_entry(
        "_rels/.rels",
        R"(<Relationships><Relationship Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" Target="/3D/3dmodel.model"/></Relationships>)");
    add_entry("3D/3dmodel.model", "<model><resources/><build/></model>");
    add_entry("Metadata/project_settings.config", R"({"layer_height":"0.24"})");
    void*  bytes = nullptr;
    size_t size  = 0;
    REQUIRE(mz_zip_writer_finalize_heap_archive(&archive, &bytes, &size));
    ScopeGuard         bytes_cleanup([&] { mz_free(bytes); });
    std::istringstream input(std::string(static_cast<const char*>(bytes), size));

    DynamicPrintConfig config;
    Model              model;
    PlateDataPtrs      plates;
    ScopeGuard         plates_cleanup([&] { release_PlateData_list(plates); });
    Semver             version;
    REQUIRE(load_gcode_3mf_from_stream(input, &config, &model, &plates, &version));
    REQUIRE(config.has("layer_height"));
    CHECK(config.opt_float("layer_height") == 0.24);
    CHECK(conversion.is_bound_to("other-project.3mf"));
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);
}

TEST_CASE("Resetting U1 conversion clears a completed or abandoned file", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    ScopeGuard cleanup([&] { conversion.reset(); });
    conversion.begin_import("project.3mf");
    conversion.mark_project_converted("project.3mf");
    conversion.mark_config_applied("project.3mf");
    REQUIRE(conversion.applied_report());
    conversion.reset();
    CHECK_FALSE(conversion.applied_report());

    conversion.begin_import("abandoned.3mf");
    conversion.record_error(U1EntryConversionError("abandoned", u1c::ErrorCode::InvalidGeometry));
    conversion.reset();
    CHECK_FALSE(conversion.is_bound_to("abandoned.3mf"));
    CHECK_FALSE(conversion.active());
    CHECK_FALSE(conversion.failed());
    CHECK_FALSE(conversion.completed_report());
    mz_zip_archive archive{};
    mz_zip_archive_file_stat stat{};
    const auto entry = conversion.read_entry(archive, stat);
    CHECK_FALSE(entry.bytes);
    CHECK_FALSE(entry.failed);
}


#endif

TEST_CASE("Prusa and unknown archives without project settings bypass U1 conversion", "[3mf]")
{
    namespace fs        = boost::filesystem;
    const fs::path path = fs::temp_directory_path() / fs::unique_path("orca-%%%%-%%%%-%%%%.3mf");
    ScopeGuard     cleanup([&] {
        boost::system::error_code ec;
        fs::remove(path, ec);
    });
    std::string    application;
    En3mfType      expected_type = En3mfType::From_Other;
    SECTION("Prusa producer")
    {
        application   = "PrusaSlicer-2.9.0";
        expected_type = En3mfType::From_Prusa;
    }
    SECTION("Unknown producer")
    {
        application   = "UnknownSlicer-1.0";
        expected_type = En3mfType::From_Other;
    }
    {
        Zipper zip(path.string());
        zip.add_entry("_rels/.rels");
        zip << R"(<Relationships><Relationship Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" Target="/3D/3dmodel.model"/></Relationships>)";
        zip.add_entry("3D/3dmodel.model");
        zip << R"(<model unit="millimeter"><metadata name="Application">)" << application
            << R"(</metadata><resources><object id="1" type="model"><mesh><vertices>)"
               R"(<vertex x="0" y="0" z="0"/><vertex x="10" y="0" z="0"/>)"
               R"(<vertex x="0" y="10" z="0"/><vertex x="0" y="0" z="10"/>)"
               R"(</vertices><triangles><triangle v1="0" v2="2" v3="1"/><triangle v1="0" v2="1" v3="3"/>)"
               R"(<triangle v1="0" v2="3" v3="2"/><triangle v1="1" v2="2" v3="3"/></triangles></mesh>)"
               R"(</object></resources><build><item objectid="1"/></build></model>)";
        zip.finalize();
    }
#ifdef SLIC3R_GUI
    auto&      conversion = U1EntryConversion::instance();
    ScopeGuard conversion_cleanup([&] { conversion.reset(); });
    conversion.begin_import("previous.3mf");
    conversion.record_error(U1EntryConversionError("previous failure", u1c::ErrorCode::MalformedInput));
#endif
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Disable};
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    Semver                    version;
    En3mfType                 file_type = En3mfType::From_BBS;
    Model                     model     = Model::read_from_archive(path.string(), &config, &substitutions, file_type,
                                                                   LoadStrategy::LoadModel | LoadStrategy::LoadConfig, &plates, &presets, &version);
    CHECK(file_type == expected_type);
    REQUIRE(model.objects.size() == 1);
    REQUIRE(model.objects.front()->volumes.size() == 1);
    CHECK(model.objects.front()->volumes.front()->mesh().facets_count() == 4);
#ifdef SLIC3R_GUI
    CHECK_FALSE(conversion.active());
    CHECK_FALSE(conversion.failed());
    CHECK_FALSE(conversion.completed_report());
#endif
}

TEST_CASE("BBS importer reports invalid model entries", "[3mf]")
{
    namespace fs = boost::filesystem;
    const fs::path path = fs::temp_directory_path() / fs::unique_path("orca-%%%%-%%%%-%%%%.3mf");
    ScopeGuard cleanup([&] { boost::system::error_code ec; fs::remove(path, ec); });
    const auto relationship = [](const std::string& target) {
        return "<Relationships><Relationship Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\" Target=\"" +
               target + "\"/></Relationships>";
    };
    std::string item = "<item objectid=\"1\"/>";
    bool split = false;
    SECTION("Root build item is missing its object ID") { item = "<item/>"; }
    SECTION("Referenced object model contains incomplete XML") { split = true; }

    {
        Zipper zip(path.string());
        zip.add_entry("_rels/.rels");
        zip << relationship("/3D/3dmodel.model");
        zip.add_entry("3D/3dmodel.model");
        zip << R"(<model><resources><object id="1" type="model"><mesh><vertices>)"
               R"(<vertex x="0" y="0" z="0"/><vertex x="1" y="0" z="0"/><vertex x="0" y="1" z="0"/>)"
               R"(</vertices><triangles><triangle v1="0" v2="1" v3="2"/></triangles></mesh></object></resources><build>)"
            << item << "</build></model>";
        if (split) {
            zip.add_entry("3D/_rels/3dmodel.model.rels");
            zip << relationship("/3D/Objects/part.model");
            zip.add_entry("3D/Objects/part.model");
            zip << "<model><resources>";
        }
        zip.finalize();
    }

    Model model;
    DynamicPrintConfig config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Disable};
    PlateDataPtrs plates;
    std::vector<Preset*> presets;
    bool is_bbl = false;
    Semver version;
    REQUIRE_FALSE(load_bbs_3mf(path.string().c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl,
                               &version, nullptr, LoadStrategy::LoadModel | LoadStrategy::LoadConfig));

    En3mfType file_type = En3mfType::From_BBS;
    CHECK_THROWS(Model::read_from_archive(path.string(), &config, &substitutions, file_type,
                                          LoadStrategy::LoadModel | LoadStrategy::LoadConfig, &plates, &presets, &version));
#ifdef SLIC3R_GUI
    auto& conversion = U1EntryConversion::instance();
    ScopeGuard conversion_cleanup([&] { conversion.reset(); });
    // A failure from a previous attempt must not suppress this file's normal import error.
    conversion.begin_import(path.string());
    conversion.record_error(U1EntryConversionError("previous failure", u1c::ErrorCode::InvalidGeometry));
    CHECK_THROWS(Model::read_from_archive(path.string(), &config, &substitutions, file_type,
                                          LoadStrategy::LoadModel | LoadStrategy::LoadConfig, &plates, &presets, &version));
    CHECK_FALSE(conversion.failed());

    // Errors recorded during the current import still reach the caller as values.
    auto fail_conversion = [&](int, int, int, bool&) {
        conversion.record_error(U1EntryConversionError("conversion failed", u1c::ErrorCode::InvalidGeometry));
    };
    Model failed_model;
    REQUIRE_NOTHROW(failed_model = Model::read_from_archive(path.string(), &config, &substitutions, file_type,
                                                            LoadStrategy::LoadModel | LoadStrategy::LoadConfig, &plates, &presets,
                                                            &version, fail_conversion));
    CHECK(failed_model.objects.empty());
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);

    Model geometry_model;
    REQUIRE_FALSE(load_bbs_3mf(path.string().c_str(), &config, &substitutions, &geometry_model, &plates, &presets, &is_bbl,
                               &version, nullptr, LoadStrategy::LoadModel));
    CHECK_FALSE(conversion.is_bound_to(path.string()));
    CHECK_FALSE(conversion.failed());
    CHECK_FALSE(conversion.applied_report());
#endif
}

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

// The loader centers a mesh on its first use and shares it with every later component that uses it, so each of those
// volumes has to apply the same centering shift before its component transform.
TEST_CASE("Components sharing an off-center mesh keep their placement", "[3mf]") {
    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ ForwardCompatibilitySubstitutionRule::Disable };
    PlateDataPtrs             plates;
    std::vector<Preset*>      presets;
    bool                      is_bbl = false;
    Semver                    version;
    // One box mesh (x 10..12, y 0..4, z 0..1) used by four components: rotated 90 degrees about X (its first use),
    // rotated the same way and moved 20 mm along X, scaled 2x along X and moved 40 mm, moved 80 mm.
    const std::string path = std::string(TEST_DATA_DIR) + "/test_3mf/shared_mesh_components.3mf";
    REQUIRE(load_bbs_3mf(path.c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl, &version, nullptr, LoadStrategy::LoadModel));
    release_PlateData_list(plates);
    REQUIRE(model.objects.size() == 1);
    const ModelVolumePtrs &volumes = model.objects.front()->volumes;
    REQUIRE(volumes.size() == 4);

    // Where each component puts the box, in object coordinates.
    const std::vector<std::pair<Vec3d, Vec3d>> expected = {
        { { 10., -1., 0. }, { 12., 0., 4. } },
        { { 30., -1., 0. }, { 32., 0., 4. } },
        { { 60., 0., 0. }, { 64., 4., 1. } },
        { { 90., 0., 0. }, { 92., 4., 1. } },
    };
    for (size_t i = 0; i < volumes.size(); ++i) {
        INFO("volume " << i);
        REQUIRE(volumes[i]->mesh_ptr() == volumes.front()->mesh_ptr());
        const BoundingBoxf3 box = volumes[i]->mesh().transformed_bounding_box(volumes[i]->get_matrix());
        for (int axis = 0; axis < 3; ++axis) {
            INFO("axis " << axis);
            CHECK_THAT(box.min(axis), WithinAbs(expected[i].first(axis), 1e-6));
            CHECK_THAT(box.max(axis), WithinAbs(expected[i].second(axis), 1e-6));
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

TEST_CASE("BBS importer keeps assemble transform aligned when normalizing single-volume offset", "[3mf]")
{
    namespace fs = boost::filesystem;
    const auto make_archive = [](const fs::path& path, const std::string& build_transform, const std::string& assemble_xml) {
        Zipper zip(path.string());
        zip.add_entry("_rels/.rels");
        zip << R"(<Relationships><Relationship Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" Target="/3D/3dmodel.model"/></Relationships>)";
        zip.add_entry("3D/3dmodel.model");
        // Non-origin box: X=[10, 20], Y=[20, 30], Z=[150, 170] (center = (15, 25, 160)).
        zip << R"(<model unit="millimeter"><resources><object id="1" type="model"><mesh><vertices>)"
               R"(<vertex x="10" y="20" z="150"/><vertex x="20" y="20" z="150"/>)"
               R"(<vertex x="20" y="30" z="150"/><vertex x="10" y="30" z="150"/>)"
               R"(<vertex x="10" y="20" z="170"/><vertex x="20" y="20" z="170"/>)"
               R"(<vertex x="20" y="30" z="170"/><vertex x="10" y="30" z="170"/>)"
               R"(</vertices><triangles>)"
               R"(<triangle v1="0" v2="2" v3="1"/><triangle v1="0" v2="3" v3="2"/>)"
               R"(<triangle v1="4" v2="5" v3="6"/><triangle v1="4" v2="6" v3="7"/>)"
               R"(<triangle v1="0" v2="1" v3="5"/><triangle v1="0" v2="5" v3="4"/>)"
               R"(<triangle v1="1" v2="2" v3="6"/><triangle v1="1" v2="6" v3="5"/>)"
               R"(<triangle v1="2" v2="3" v3="7"/><triangle v1="2" v2="7" v3="6"/>)"
               R"(<triangle v1="3" v2="0" v3="4"/><triangle v1="3" v2="4" v3="7"/>)"
               R"(</triangles></mesh></object></resources><build><item objectid="1" transform=")"
            << build_transform << R"("/></build></model>)";
        if (!assemble_xml.empty()) {
            zip.add_entry("Metadata/model_settings.config");
            zip << R"(<config><assemble>)" << assemble_xml << R"(</assemble></config>)";
        }
        zip.finalize();
    };

    const auto load_archive = [](const fs::path& path, Model& model) {
        DynamicPrintConfig        config;
        ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Disable};
        PlateDataPtrs             plates;
        ScopeGuard                plates_cleanup([&] { release_PlateData_list(plates); });
        std::vector<Preset*>      presets;
        bool                      is_bbl = false;
        Semver                    version;
        REQUIRE(load_bbs_3mf(path.string().c_str(), &config, &substitutions, &model, &plates, &presets, &is_bbl,
                             &version, nullptr, LoadStrategy::LoadModel));
    };

    const auto compute_world_bbox = [](const ModelVolume& volume, const Transform3d& inst_matrix) {
        TriangleMesh mesh = volume.mesh();
        mesh.transform(inst_matrix * volume.get_matrix());
        return mesh.bounding_box();
    };

    const fs::path path = fs::temp_directory_path() / fs::unique_path("orca-assemble-%%%%-%%%%.3mf");
    ScopeGuard     cleanup([&] {
        boost::system::error_code ec;
        fs::remove(path, ec);
    });

    SECTION("Translation-only assemble item stays aligned with build world coordinates")
    {
        make_archive(path,
                     "1 0 0 0 1 0 0 0 1 -10 -20 -150",
                     R"(<assemble_item object_id="1" instance_id="0" transform="1 0 0 0 1 0 0 0 1 -10 -20 -150" offset="0 0 0"/>)");

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 1);
        const ModelObject*   obj  = model.objects.front();
        REQUIRE(obj->volumes.size() == 1);
        REQUIRE(obj->instances.size() == 1);
        const ModelVolume*   vol  = obj->volumes.front();
        const ModelInstance* inst = obj->instances.front();

        CHECK(vol->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        REQUIRE(const_cast<ModelInstance*>(inst)->is_assemble_initialized());

        const BoundingBoxf3 build_bbox    = compute_world_bbox(*vol, inst->get_matrix());
        const BoundingBoxf3 assemble_bbox = compute_world_bbox(*vol, inst->get_assemble_transformation().get_matrix());
        CHECK(build_bbox.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
        CHECK(assemble_bbox.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(assemble_bbox.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
    }

    SECTION("Rotated assemble item folds volume offset through assemble linear transform")
    {
        // 90 deg rotation around Z: (x, y, z) -> (-y + 40, x - 10, z - 150)
        // Maps [10,20]x[20,30]x[150,170] -> [10,20]x[0,10]x[0,20], distinct from build bbox [0,10]x[0,10]x[0,20].
        make_archive(path,
                     "1 0 0 0 1 0 0 0 1 -10 -20 -150",
                     R"(<assemble_item object_id="1" instance_id="0" transform="0 1 0 -1 0 0 0 0 1 40 -10 -150" offset="0 0 0"/>)");

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 1);
        const ModelObject*   obj  = model.objects.front();
        REQUIRE(obj->volumes.size() == 1);
        REQUIRE(obj->instances.size() == 1);
        const ModelVolume*   vol  = obj->volumes.front();
        const ModelInstance* inst = obj->instances.front();

        CHECK(vol->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        REQUIRE(const_cast<ModelInstance*>(inst)->is_assemble_initialized());

        const BoundingBoxf3 build_bbox    = compute_world_bbox(*vol, inst->get_matrix());
        const BoundingBoxf3 assemble_bbox = compute_world_bbox(*vol, inst->get_assemble_transformation().get_matrix());
        CHECK(build_bbox.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
        CHECK(assemble_bbox.min.isApprox(Vec3d(10.0, 0.0, 0.0), 1e-3));
        CHECK(assemble_bbox.max.isApprox(Vec3d(20.0, 10.0, 20.0), 1e-3));

        // Verify rotation is preserved (not overwritten by plate transform or lost).
        const Transform3d assemble_world = inst->get_assemble_transformation().get_matrix() * vol->get_matrix();
        CHECK((assemble_world.linear() * Vec3d(1.0, 0.0, 0.0)).isApprox(Vec3d(0.0, 1.0, 0.0), 1e-4));
        CHECK((assemble_world.linear() * Vec3d(0.0, 1.0, 0.0)).isApprox(Vec3d(-1.0, 0.0, 0.0), 1e-4));
        // Raw corner (10, 20, 150) has centered local coord (-5, -5, -10) -> (-20 + 40, 10 - 10, 150 - 150) = (20, 0, 0).
        CHECK((assemble_world * Vec3d(-5.0, -5.0, -10.0)).isApprox(Vec3d(20.0, 0.0, 0.0), 1e-3));
    }

    SECTION("Shared mesh reused by rotated component aligns both plate and assemble coordinates")
    {
        {
            Zipper zip(path.string());
            zip.add_entry("_rels/.rels");
            zip << R"(<Relationships><Relationship Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" Target="/3D/3dmodel.model"/></Relationships>)";
            zip.add_entry("3D/3dmodel.model");
            // Shared non-origin mesh id="1": [10,20]x[20,30]x[150,170] (center = (15, 25, 160)).
            // Object 2 uses identity rotation component; Object 3 rotates 90 deg around Z and centers mesh at origin:
            // (x, y, z) -> (-y + 25, x - 15, z - 160), mapping [10,20]x[20,30]x[150,170] -> [-5,5]x[-5,5]x[-10,10].
            zip << R"(<model unit="millimeter"><resources><object id="1" type="model"><mesh><vertices>)"
                   R"(<vertex x="10" y="20" z="150"/><vertex x="20" y="20" z="150"/>)"
                   R"(<vertex x="20" y="30" z="150"/><vertex x="10" y="30" z="150"/>)"
                   R"(<vertex x="10" y="20" z="170"/><vertex x="20" y="20" z="170"/>)"
                   R"(<vertex x="20" y="30" z="170"/><vertex x="10" y="30" z="170"/>)"
                   R"(</vertices><triangles>)"
                   R"(<triangle v1="0" v2="2" v3="1"/><triangle v1="0" v2="3" v3="2"/>)"
                   R"(<triangle v1="4" v2="5" v3="6"/><triangle v1="4" v2="6" v3="7"/>)"
                   R"(<triangle v1="0" v2="1" v3="5"/><triangle v1="0" v2="5" v3="4"/>)"
                   R"(<triangle v1="1" v2="2" v3="6"/><triangle v1="1" v2="6" v3="5"/>)"
                   R"(<triangle v1="2" v2="3" v3="7"/><triangle v1="2" v2="7" v3="6"/>)"
                   R"(<triangle v1="3" v2="0" v3="4"/><triangle v1="3" v2="4" v3="7"/>)"
                   R"(</triangles></mesh></object>)"
                   R"(<object id="2" type="model"><components><component objectid="1" transform="1 0 0 0 1 0 0 0 1 -10 -20 -150"/></components></object>)"
                   R"(<object id="3" type="model"><components><component objectid="1" transform="0 1 0 -1 0 0 0 0 1 25 -15 -160"/></components></object>)"
                   R"(</resources><build>)"
                   R"(<item objectid="2" transform="1 0 0 0 1 0 0 0 1 0 0 0"/>)"
                   R"(<item objectid="3" transform="1 0 0 0 1 0 0 0 1 20 30 10"/>)"
                   R"(</build></model>)";
            zip.add_entry("Metadata/model_settings.config");
            zip << R"(<config><assemble>)"
                   R"(<assemble_item object_id="2" instance_id="0" transform="1 0 0 0 1 0 0 0 1 0 0 0" offset="0 0 0"/>)"
                   R"(<assemble_item object_id="3" instance_id="0" transform="1 0 0 0 1 0 0 0 1 50 50 10" offset="0 0 0"/>)"
                   R"(</assemble></config>)";
            zip.finalize();
        }

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 2);
        const ModelObject*   obj2  = model.objects[0];
        const ModelObject*   obj3  = model.objects[1];
        REQUIRE(obj2->volumes.size() == 1);
        REQUIRE(obj2->instances.size() == 1);
        REQUIRE(obj3->volumes.size() == 1);
        REQUIRE(obj3->instances.size() == 1);

        const ModelVolume*   vol3  = obj3->volumes.front();
        const ModelInstance* inst3 = obj3->instances.front();
        CHECK(vol3->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        REQUIRE(const_cast<ModelInstance*>(inst3)->is_assemble_initialized());

        const BoundingBoxf3 build_bbox3    = compute_world_bbox(*vol3, inst3->get_matrix());
        const BoundingBoxf3 assemble_bbox3 = compute_world_bbox(*vol3, inst3->get_assemble_transformation().get_matrix());
        CHECK(build_bbox3.center().isApprox(Vec3d(20.0, 30.0, 10.0), 1e-3));
        CHECK(build_bbox3.min.isApprox(Vec3d(15.0, 25.0, 0.0), 1e-3));
        CHECK(build_bbox3.max.isApprox(Vec3d(25.0, 35.0, 20.0), 1e-3));
        CHECK(assemble_bbox3.center().isApprox(Vec3d(50.0, 50.0, 10.0), 1e-3));
        CHECK(assemble_bbox3.min.isApprox(Vec3d(45.0, 45.0, 0.0), 1e-3));
        CHECK(assemble_bbox3.max.isApprox(Vec3d(55.0, 55.0, 20.0), 1e-3));

        const Transform3d assemble_world3 = inst3->get_assemble_transformation().get_matrix() * vol3->get_matrix();
        CHECK((assemble_world3.linear() * Vec3d(1.0, 0.0, 0.0)).isApprox(Vec3d(0.0, 1.0, 0.0), 1e-4));
    }

    SECTION("Non-BBL multi-instance split preserves assemble transforms for all instances")
    {
        {
            Zipper zip(path.string());
            zip.add_entry("_rels/.rels");
            zip << R"(<Relationships><Relationship Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" Target="/3D/3dmodel.model"/></Relationships>)";
            zip.add_entry("3D/3dmodel.model");
            zip << R"(<model unit="millimeter"><resources><object id="1" type="model"><mesh><vertices>)"
                   R"(<vertex x="10" y="20" z="150"/><vertex x="20" y="20" z="150"/>)"
                   R"(<vertex x="20" y="30" z="150"/><vertex x="10" y="30" z="150"/>)"
                   R"(<vertex x="10" y="20" z="170"/><vertex x="20" y="20" z="170"/>)"
                   R"(<vertex x="20" y="30" z="170"/><vertex x="10" y="30" z="170"/>)"
                   R"(</vertices><triangles>)"
                   R"(<triangle v1="0" v2="2" v3="1"/><triangle v1="0" v2="3" v3="2"/>)"
                   R"(<triangle v1="4" v2="5" v3="6"/><triangle v1="4" v2="6" v3="7"/>)"
                   R"(<triangle v1="0" v2="1" v3="5"/><triangle v1="0" v2="5" v3="4"/>)"
                   R"(<triangle v1="1" v2="2" v3="6"/><triangle v1="1" v2="6" v3="5"/>)"
                   R"(<triangle v1="2" v2="3" v3="7"/><triangle v1="2" v2="7" v3="6"/>)"
                   R"(<triangle v1="3" v2="0" v3="4"/><triangle v1="3" v2="4" v3="7"/>)"
                   R"(</triangles></mesh></object></resources><build>)"
                   R"(<item objectid="1" transform="1 0 0 0 1 0 0 0 1 -10 -20 -150"/>)"
                   R"(<item objectid="1" transform="1 0 0 0 1 0 0 0 1 10 -20 -150"/>)"
                   R"(</build></model>)";
            zip.add_entry("Metadata/model_settings.config");
            zip << R"(<config><assemble>)"
                   R"(<assemble_item object_id="1" instance_id="0" transform="1 0 0 0 1 0 0 0 1 -10 -20 -150" offset="0 0 0"/>)"
                   R"(<assemble_item object_id="1" instance_id="1" transform="1 0 0 0 1 0 0 0 1 50 50 10" offset="0 0 0"/>)"
                   R"(</assemble></config>)";
            zip.finalize();
        }

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 2);
        const ModelObject* obj0 = model.objects[0];
        const ModelObject* obj1 = model.objects[1];
        REQUIRE(obj0->volumes.size() == 1);
        REQUIRE(obj0->instances.size() == 1);
        REQUIRE(obj1->volumes.size() == 1);
        REQUIRE(obj1->instances.size() == 1);

        const ModelVolume*   vol0  = obj0->volumes.front();
        const ModelInstance* inst0 = obj0->instances.front();
        const ModelVolume*   vol1  = obj1->volumes.front();
        const ModelInstance* inst1 = obj1->instances.front();

        CHECK(vol0->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        CHECK(vol1->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        REQUIRE(const_cast<ModelInstance*>(inst0)->is_assemble_initialized());
        REQUIRE(const_cast<ModelInstance*>(inst1)->is_assemble_initialized());

        const BoundingBoxf3 build_bbox0    = compute_world_bbox(*vol0, inst0->get_matrix());
        const BoundingBoxf3 assemble_bbox0 = compute_world_bbox(*vol0, inst0->get_assemble_transformation().get_matrix());
        CHECK(build_bbox0.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox0.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
        CHECK(assemble_bbox0.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(assemble_bbox0.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));

        const BoundingBoxf3 build_bbox1    = compute_world_bbox(*vol1, inst1->get_matrix());
        const BoundingBoxf3 assemble_bbox1 = compute_world_bbox(*vol1, inst1->get_assemble_transformation().get_matrix());
        CHECK(build_bbox1.min.isApprox(Vec3d(20.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox1.max.isApprox(Vec3d(30.0, 10.0, 20.0), 1e-3));
        // Raw box [10,20]x[20,30]x[150,170] + assemble translation (50, 50, 10) -> [60,70]x[70,80]x[160,180].
        CHECK(assemble_bbox1.min.isApprox(Vec3d(60.0, 70.0, 160.0), 1e-3));
        CHECK(assemble_bbox1.max.isApprox(Vec3d(70.0, 80.0, 180.0), 1e-3));
    }

    SECTION("Folded assemble translation exceeding sanity limit falls back to valid plate transform")
    {
        // Raw Z translation 999900 passes initial import check (<= 1e6),
        // but folding mesh center Z=160 produces 1000060 > ASSEMBLY_TRANSFORM_SANITY_LIMIT.
        make_archive(path,
                     "1 0 0 0 1 0 0 0 1 -10 -20 -150",
                     R"(<assemble_item object_id="1" instance_id="0" transform="1 0 0 0 1 0 0 0 1 0 0 999900" offset="1 2 3"/>)");

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 1);
        const ModelObject*   obj  = model.objects.front();
        REQUIRE(obj->volumes.size() == 1);
        REQUIRE(obj->instances.size() == 1);
        const ModelVolume*   vol  = obj->volumes.front();
        const ModelInstance* inst = obj->instances.front();

        CHECK(vol->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        CHECK(assemble_transform_is_sane(inst->get_assemble_transformation().get_matrix()));
        CHECK(inst->get_assemble_offset().cwiseAbs().maxCoeff() <= ASSEMBLY_TRANSFORM_SANITY_LIMIT);
        CHECK(inst->get_offset_to_assembly().isApprox(Vec3d::Zero(), 1e-4));

        const BoundingBoxf3 build_bbox    = compute_world_bbox(*vol, inst->get_matrix());
        const BoundingBoxf3 assemble_bbox = compute_world_bbox(*vol, inst->get_assemble_transformation().get_matrix());
        CHECK(build_bbox.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
        CHECK(assemble_bbox.min.isApprox(build_bbox.min, 1e-3));
        CHECK(assemble_bbox.max.isApprox(build_bbox.max, 1e-3));
    }

    SECTION("Archive without assemble section leaves assemble state uninitialized")
    {
        make_archive(path, "1 0 0 0 1 0 0 0 1 -10 -20 -150", "");

        Model model;
        load_archive(path, model);

        REQUIRE(model.objects.size() == 1);
        const ModelObject*   obj  = model.objects.front();
        REQUIRE(obj->volumes.size() == 1);
        REQUIRE(obj->instances.size() == 1);
        const ModelVolume*   vol  = obj->volumes.front();
        const ModelInstance* inst = obj->instances.front();

        CHECK(vol->get_offset().isApprox(Vec3d::Zero(), 1e-4));
        CHECK_FALSE(const_cast<ModelInstance*>(inst)->is_assemble_initialized());
        const BoundingBoxf3 build_bbox = compute_world_bbox(*vol, inst->get_matrix());
        CHECK(build_bbox.min.isApprox(Vec3d(0.0, 0.0, 0.0), 1e-3));
        CHECK(build_bbox.max.isApprox(Vec3d(10.0, 10.0, 20.0), 1e-3));
    }
}


