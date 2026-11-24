#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Format/3mf.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/STL.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Zipper.hpp"

#include <boost/filesystem/operations.hpp>
#include <future>
#include <type_traits>

#ifdef SLIC3R_GUI
#include "libslic3r/Format/U1EntryConversion.hpp"
#include "u1c/error.hpp"
#endif

using namespace Slic3r;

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

TEST_CASE("U1 conversion sessions isolate failures and restore enclosing imports", "[3mf]")
{
    using u1c::ErrorCode;
    auto& conversion = U1EntryConversion::instance();
    REQUIRE_FALSE(conversion.error());
    {
        auto outer = conversion.begin_import("outer.3mf");
        conversion.record_error(U1EntryConversionError("first", ErrorCode::InvalidGeometry));
        conversion.record_error(U1EntryConversionError("later", ErrorCode::MalformedInput));
        REQUIRE(conversion.error());
        CHECK(conversion.error()->code() == ErrorCode::InvalidGeometry);
        {
            auto bound = conversion.bind_import("outer.3mf");
            REQUIRE(conversion.error());
            CHECK(conversion.error()->code() == ErrorCode::InvalidGeometry);
        }
        {
            auto nested = conversion.begin_import("outer.3mf");
            CHECK_FALSE(conversion.error());
            conversion.record_error(U1EntryConversionError("nested", ErrorCode::MalformedInput));
            conversion.mark_project_converted("outer.3mf");
            CHECK_FALSE(conversion.completed_report());
        }
        CHECK(conversion.is_bound_to("outer.3mf"));
        REQUIRE(conversion.error());
        CHECK(conversion.error()->code() == ErrorCode::InvalidGeometry);

        auto worker = std::async(std::launch::async, [] {
            auto&      shared          = U1EntryConversion::instance();
            const bool initially_empty = !shared.error() && !shared.is_bound_to("outer.3mf");
            auto       session         = shared.begin_import("worker.3mf");
            shared.record_error(U1EntryConversionError("worker", ErrorCode::MalformedInput));
            return initially_empty && shared.error()->code() == ErrorCode::MalformedInput;
        });
        CHECK(worker.get());
        CHECK(conversion.error()->code() == ErrorCode::InvalidGeometry);
    }
    CHECK_FALSE(conversion.error());
    CHECK_FALSE(conversion.is_bound_to("outer.3mf"));
    auto next = conversion.begin_import("outer.3mf");
    CHECK_FALSE(conversion.error());
    CHECK_FALSE(conversion.completed_report());
}

TEST_CASE("U1 project reports survive inner scopes and require applied configuration", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    auto  project    = conversion.begin_import("project.3mf");
    {
        auto files   = conversion.bind_file_load("project.3mf");
        auto archive = conversion.bind_import("project.3mf");
        conversion.mark_config_applied("project.3mf");
        CHECK_FALSE(conversion.applied_report());
        conversion.mark_project_converted("project.3mf");
        REQUIRE(conversion.completed_report());
        CHECK_FALSE(conversion.applied_report());
        conversion.mark_config_applied("other.3mf");
        CHECK_FALSE(conversion.applied_report());
        conversion.mark_config_applied("project.3mf");
    }
    REQUIRE(conversion.applied_report());
    conversion.release_reader("project.3mf");
    conversion.release_reader("project.3mf");
    CHECK_FALSE(conversion.active());
    CHECK(conversion.applied_report());
    {
        auto nested = conversion.begin_import("project.3mf");
        CHECK_FALSE(conversion.applied_report());
        conversion.record_error(U1EntryConversionError("nested failure", u1c::ErrorCode::MalformedInput));
    }
    CHECK(conversion.applied_report());
    conversion.record_error(U1EntryConversionError("late failure", u1c::ErrorCode::MalformedInput));
    CHECK_FALSE(conversion.applied_report());
}

TEST_CASE("Nested U1 file loads isolate identical paths and batch archives", "[3mf]")
{
    auto&      conversion = U1EntryConversion::instance();
    auto       project    = conversion.begin_import("project.3mf");
    auto       files      = conversion.bind_file_load("project.3mf");
    const auto parent     = conversion.capture_session();
    {
        auto nested = conversion.bind_file_load("project.3mf");
        CHECK(conversion.capture_session() != parent);
        conversion.record_error(U1EntryConversionError("nested failure", u1c::ErrorCode::MalformedInput));
    }
    CHECK(conversion.capture_session() == parent);
    CHECK_FALSE(conversion.error());
    {
        auto batch = conversion.bind_file_load("");
        {
            auto first = conversion.bind_import("first.3mf");
            conversion.record_error(U1EntryConversionError("first failure", u1c::ErrorCode::MalformedInput));
        }
        auto second = conversion.bind_import("second.3mf");
        CHECK_FALSE(conversion.error());
        CHECK_FALSE(conversion.applied_report());
    }
    CHECK(conversion.capture_session() == parent);
}

TEST_CASE("U1 session handles preserve failures across worker bindings", "[3mf]")
{
    auto&                            conversion = U1EntryConversion::instance();
    U1EntryConversion::SessionHandle handle;
    {
        auto session = conversion.begin_import("failed.3mf");
        conversion.record_error(U1EntryConversionError("failed plan", u1c::ErrorCode::MalformedInput));
        // A stored failure must stop preparation before any ZIP or kernel access.
        mz_zip_archive archive{};
        REQUIRE_FALSE(conversion.prepare_reader(archive, "3D/3dmodel.model", "failed.3mf"));
        handle = conversion.capture_session();
        conversion.release_reader("failed.3mf");
        REQUIRE(conversion.error());
    }
    auto worker = std::async(std::launch::async, [handle] {
        auto& conversion      = U1EntryConversion::instance();
        auto  session         = conversion.begin_import("different.3mf");
        bool  correctly_bound = false;
        {
            auto                     binding = conversion.bind_session(handle);
            mz_zip_archive           archive{};
            mz_zip_archive_file_stat stat{};
            auto                     model    = conversion.read_entry(archive, stat);
            auto                     metadata = conversion.read_entry(archive, stat, U1EntryKind::Metadata);
            correctly_bound = conversion.is_bound_to("failed.3mf") && conversion.failed() && model.failed && !model.bytes &&
                              !model.removed && metadata.failed && !metadata.bytes && !metadata.removed;
        }
        return correctly_bound && conversion.is_bound_to("different.3mf") && !conversion.error();
    });
    CHECK(worker.get());
    CHECK_FALSE(conversion.error());
}

TEST_CASE("Suspending U1 conversion restores the enclosing failed import", "[3mf]")
{
    auto& conversion = U1EntryConversion::instance();
    auto  session    = conversion.begin_import("outer.3mf");
    // An unprepared session must request source bytes without accessing the archive.
    mz_zip_archive           archive{};
    mz_zip_archive_file_stat stat{};
    for (const auto kind : {U1EntryKind::ModelOrSettings, U1EntryKind::Metadata}) {
        const auto entry = conversion.read_entry(archive, stat, kind);
        CHECK_FALSE(entry.bytes);
        CHECK_FALSE(entry.failed);
        CHECK_FALSE(entry.removed);
    }
    conversion.record_error(U1EntryConversionError("outer failure", u1c::ErrorCode::InvalidGeometry));
    {
        auto                     suspended = conversion.bind_session({});
        mz_zip_archive           archive{};
        mz_zip_archive_file_stat stat{};
        CHECK_FALSE(conversion.capture_session());
        CHECK_FALSE(conversion.active());
        CHECK_FALSE(conversion.failed());
        auto entry = conversion.read_entry(archive, stat);
        CHECK_FALSE(entry.bytes);
        CHECK_FALSE(entry.failed);
        CHECK_FALSE(entry.removed);
    }
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);
    CHECK(conversion.is_bound_to("outer.3mf"));
}

TEST_CASE("Parallel U1 workers publish errors to the captured import", "[3mf]")
{
    auto&                          conversion = U1EntryConversion::instance();
    auto                           session    = conversion.begin_import("parallel.3mf");
    auto                           handle     = conversion.capture_session();
    std::vector<std::future<bool>> workers;
    for (int i = 0; i < 4; ++i) {
        workers.push_back(std::async(std::launch::async, [handle] {
            auto& conversion = U1EntryConversion::instance();
            {
                auto binding = conversion.bind_session(handle);
                conversion.record_error(U1EntryConversionError("worker failure", u1c::ErrorCode::InvalidGeometry));
                mz_zip_archive           archive{};
                mz_zip_archive_file_stat stat{};
                if (!conversion.read_entry(archive, stat).failed) {
                    return false;
                }
            }
            return !conversion.capture_session();
        }));
    }
    for (auto& worker : workers) {
        CHECK(worker.get());
    }
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);
    CHECK_FALSE(conversion.completed_report());
}

#endif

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
    auto  session    = conversion.begin_import(path.string());
    conversion.record_error(U1EntryConversionError("conversion failed", u1c::ErrorCode::InvalidGeometry));
    Model failed_model;
    REQUIRE_NOTHROW(failed_model = Model::read_from_archive(path.string(), &config, &substitutions, file_type,
                                                            LoadStrategy::LoadModel | LoadStrategy::LoadConfig, &plates, &presets,
                                                            &version));
    CHECK(failed_model.objects.empty());
    REQUIRE(conversion.error());
    CHECK(conversion.error()->code() == u1c::ErrorCode::InvalidGeometry);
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

