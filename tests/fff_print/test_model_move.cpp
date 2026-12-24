#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/ModelMove.hpp"

#include <utility>
#include <vector>

using namespace Slic3r;

TEST_CASE("Moving a model leaves unrelated plate slices valid", "[ModelMove]")
{
    // The untouched plate in the original project retained this offset after import.
    constexpr double imported_z_residual = -3.7939450692192622e-8;
    Model model;
    ModelObject& untouched_object = *model.add_object();
    untouched_object.add_volume(make_cube(10, 10, 10));
    ModelInstance& untouched = *untouched_object.add_instance();
    untouched.set_offset(Vec3d(20, 20, imported_z_residual));

    ModelObject& moved_object = *model.add_object();
    moved_object.add_volume(make_cube(10, 10, 10));
    ModelInstance& moved = *moved_object.add_instance();
    moved.set_offset(Vec3d(320, 20, 0.0));

    REQUIRE(untouched_object.get_instance_min_z(0) == imported_z_residual);

    GUI::ModelMove move(model);
    move.set_instance_transform(0, 0, untouched.get_transformation());
    using Instance = std::pair<int, int>;
    std::vector<Instance> updates;
    const auto on_update = [&updates](int object_idx, int instance_idx, double) {
        updates.emplace_back(object_idx, instance_idx);
    };

    SECTION("Horizontally moving the second plate notifies only the moved instance")
    {
        Geometry::Transformation transform = moved.get_transformation();
        transform.set_offset(Vec3d(321, 20, 0.0));
        move.set_instance_transform(1, 0, transform);

        CHECK(move.commit(ptFFF, on_update));
        CHECK(moved.get_offset().x() == 321.0);
        CHECK(updates == std::vector<Instance>{{1, 0}});
    }

    SECTION("Submitting a move with unchanged transforms does not notify any plate")
    {
        move.set_instance_transform(1, 0, moved.get_transformation());

        CHECK_FALSE(move.commit(ptFFF, on_update));
        CHECK(updates.empty());
    }

    CHECK(untouched_object.get_instance_min_z(0) == imported_z_residual);
}
