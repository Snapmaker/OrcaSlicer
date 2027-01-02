#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Model.hpp"

#include <limits>

using namespace Slic3r;

TEST_CASE("Assembly transforms preserve usable poses", "[Model][Assembly]")
{
    Transform3d transform = Transform3d::Identity();
    REQUIRE(assemble_transform_is_sane(transform));
    transform.translate(Vec3d(100.0, -200.0, 50.0));
    transform.rotate(Eigen::AngleAxisd(0.7, Vec3d::UnitZ()));
    transform.scale(Vec3d(-2.0, 0.5, 3.0));
    REQUIRE(assemble_transform_is_sane(transform));

    transform = Transform3d::Identity();
    transform.scale(1e-3);
    REQUIRE(assemble_transform_is_sane(transform));
}

TEST_CASE("Assembly transforms reject corrupted poses", "[Model][Assembly]")
{
    Transform3d transform = Transform3d::Identity();
    SECTION("Collapsed axis") { transform.linear()(2, 2) = 0.0; }
    SECTION("Linearly dependent nonzero columns") { transform.linear().col(1) = transform.linear().col(0); }
    SECTION("Nearly collapsed axis") { transform.linear()(2, 2) = 1e-9; }
    SECTION("Excessive scaling") { transform.scale(1e7); }
    SECTION("Excessive translation") { transform.translation().x() = 1e15; }
    SECTION("Nonfinite translation") { transform.translation().x() = std::numeric_limits<double>::infinity(); }
    SECTION("Nonfinite linear part") { transform.linear()(0, 0) = std::numeric_limits<double>::quiet_NaN(); }
    REQUIRE_FALSE(assemble_transform_is_sane(transform));
}

TEST_CASE("Deleting volumes down to one folds remaining transform into assemble transformation", "[Model][Assembly]")
{
    auto make_two_volume_object = []() {
        Model model;
        ModelObject* obj = model.add_object();
        obj->add_volume(make_cube(10., 10., 10.));
        ModelVolume* v1 = obj->add_volume(make_cube(10., 20., 30.));
        v1->set_offset(Vec3d(10.0, 20.0, 30.0));
        v1->set_rotation(Vec3d(0.0, 0.0, M_PI / 2.0));
        ModelInstance* inst = obj->add_instance();
        inst->set_offset(Vec3d(100.0, 0.0, 0.0));
        return model;
    };

    SECTION("Initialized assemble transform preserves full world pose")
    {
        Model model = make_two_volume_object();
        ModelObject*   obj  = model.objects.front();
        ModelVolume*   v1   = obj->volumes[1];
        ModelInstance* inst = obj->instances.front();

        Geometry::Transformation assemble_trafo;
        assemble_trafo.set_offset(Vec3d(40.0, 50.0, 10.0));
        assemble_trafo.set_rotation(Vec3d(M_PI / 2.0, 0.0, 0.0));
        inst->set_assemble_transformation(assemble_trafo);

        const Transform3d expected_plate_world    = inst->get_matrix() * v1->get_matrix();
        const Transform3d expected_assemble_world = inst->get_assemble_transformation().get_matrix() * v1->get_matrix();

        obj->delete_volume(0);

        REQUIRE(obj->volumes.size() == 1);
        const ModelVolume* remaining = obj->volumes.front();
        CHECK(remaining->get_matrix().isApprox(Transform3d::Identity(), 1e-6));
        REQUIRE(inst->is_assemble_initialized());

        const Transform3d actual_plate_world    = inst->get_matrix() * remaining->get_matrix();
        const Transform3d actual_assemble_world = inst->get_assemble_transformation().get_matrix() * remaining->get_matrix();
        CHECK(actual_plate_world.isApprox(expected_plate_world, 1e-6));
        CHECK(actual_assemble_world.isApprox(expected_assemble_world, 1e-6));
        CHECK_FALSE(actual_assemble_world.isApprox(actual_plate_world, 1e-3));
    }

    SECTION("Uninitialized assemble state remains uninitialized")
    {
        Model model = make_two_volume_object();
        ModelObject*   obj  = model.objects.front();
        ModelVolume*   v1   = obj->volumes[1];
        ModelInstance* inst = obj->instances.front();
        REQUIRE_FALSE(inst->is_assemble_initialized());

        const Transform3d expected_plate_world = inst->get_matrix() * v1->get_matrix();
        obj->delete_volume(0);

        REQUIRE(obj->volumes.size() == 1);
        const ModelVolume* remaining = obj->volumes.front();
        CHECK(remaining->get_matrix().isApprox(Transform3d::Identity(), 1e-6));
        CHECK_FALSE(inst->is_assemble_initialized());
        CHECK((inst->get_matrix() * remaining->get_matrix()).isApprox(expected_plate_world, 1e-6));
    }

    SECTION("Folded assemble transform exceeding sanity limit falls back to plate transform")
    {
        Model model = make_two_volume_object();
        ModelObject*   obj  = model.objects.front();
        ModelVolume*   v1   = obj->volumes[1];
        ModelInstance* inst = obj->instances.front();

        v1->set_offset(Vec3d(0.0, 0.0, 200.0));
        v1->set_rotation(Vec3d::Zero());
        Geometry::Transformation assemble_trafo;
        assemble_trafo.set_offset(Vec3d(0.0, 0.0, 999900.0));
        inst->set_assemble_transformation(assemble_trafo);
        inst->set_offset_to_assembly(Vec3d(1.0, 2.0, 3.0));

        const Transform3d expected_plate_world = inst->get_matrix() * v1->get_matrix();
        obj->delete_volume(0);

        REQUIRE(obj->volumes.size() == 1);
        const ModelVolume* remaining = obj->volumes.front();
        CHECK(assemble_transform_is_sane(inst->get_assemble_transformation().get_matrix()));
        CHECK(inst->get_offset_to_assembly().isApprox(Vec3d::Zero(), 1e-6));
        CHECK((inst->get_assemble_transformation().get_matrix() * remaining->get_matrix()).isApprox(expected_plate_world, 1e-6));
    }
}
