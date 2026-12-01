#include <catch2/catch_test_macros.hpp>

#include "libslic3r/CutUtils.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MeshBoolean.hpp"

using namespace Slic3r;

TEST_CASE("Triangle selector round-trips painted states above sixteen", "[TriangleSelector][MMUPaint]")
{
    indexed_triangle_set its;
    its.vertices = {
        Vec3f(0.f, 0.f, 0.f),
        Vec3f(1.f, 0.f, 0.f),
        Vec3f(0.f, 1.f, 0.f),
    };
    its.indices = {
        stl_triangle_vertex_indices(0, 1, 2),
    };

    TriangleMesh     mesh(its);
    TriangleSelector selector(mesh);

    constexpr int painted_state = 120;
    selector.set_facet(0, static_cast<EnforcerBlockerType>(painted_state));

    auto data = selector.serialize();
    REQUIRE_FALSE(data.triangles_to_split.empty());
    REQUIRE(data.used_states.size() > painted_state);
    CHECK(data.used_states[painted_state]);

    data.reset_used_states();
    data.update_used_states(size_t(data.triangles_to_split.front().bitstream_start_idx));
    CHECK(data.used_states[painted_state]);
    CHECK(TriangleSelector::has_facets(data, static_cast<EnforcerBlockerType>(painted_state)));

    TriangleSelector restored(mesh);
    restored.deserialize(data, true, static_cast<EnforcerBlockerType>(painted_state));
    CHECK(restored.has_facets(static_cast<EnforcerBlockerType>(painted_state)));
}

namespace {

struct PaintRegionStats
{
    double area     = 0.;
    Vec3d  centroid = Vec3d::Zero();
};

PaintRegionStats paint_region_stats(const indexed_triangle_set& mesh)
{
    PaintRegionStats result;
    for (const auto& face : mesh.indices) {
        const Vec3d  a    = mesh.vertices[face[0]].cast<double>();
        const Vec3d  b    = mesh.vertices[face[1]].cast<double>();
        const Vec3d  c    = mesh.vertices[face[2]].cast<double>();
        const double area = (b - a).cross(c - a).norm() * 0.5;
        result.area += area;
        result.centroid += area * (a + b + c) / 3.;
    }
    if (result.area > 0.)
        result.centroid /= result.area;
    return result;
}

TriangleSelector::TriangleSplittingData corner_painting()
{
    TriangleSelector::TriangleSplittingData data;
    data.triangles_to_split.emplace_back(0, 0);
    // Four children, serialized in reverse order: center, C, B, A.
    for (unsigned code : {3u, 0u, 8u, 4u, 0u})
        for (unsigned bit = 0; bit < 4; ++bit)
            data.bitstream.push_back((code & (1u << bit)) != 0);
    return data;
}

} // namespace

TEST_CASE("Boolean paint snapshots preserve subdivided regions after one mirror", "[TriangleSelector][MirrorPaint]")
{
    indexed_triangle_set its;
    its.vertices = {Vec3f(0.f, 0.f, 0.f), Vec3f(32.f, 0.f, 0.f), Vec3f(0.f, 32.f, 0.f)};
    its.indices  = {stl_triangle_vertex_indices(0, 1, 2)};
    TriangleMesh     mesh(its);
    const auto       painting = corner_painting();
    TriangleSelector original(mesh);
    original.deserialize(painting);

    for (int axis : {-1, 0, 1, 2}) {
        DYNAMIC_SECTION("Mirror axis " << axis)
        {
            Transform3d mirror = Transform3d::Identity();
            if (axis >= 0)
                mirror.linear()(axis, axis) = -1.;
            TriangleSelector::SavedPainting saved;
            saved.mesh      = mesh;
            saved.supported = saved.seam = saved.mmu = saved.fuzzy = painting;
            saved.transform(mirror);
            TriangleMesh target_mesh = mesh;
            target_mesh.transform(mirror, true);
            Model        model;
            ModelVolume* target = model.add_object()->add_volume(target_mesh, false);
            target->restore_painting(saved);
            for (const FacetsAnnotation* facets :
                 {&target->supported_facets, &target->seam_facets, &target->mmu_segmentation_facets, &target->fuzzy_skin_facets}) {
                TriangleSelector restored(target->mesh());
                restored.deserialize(facets->get_data());
                for (auto state : {EnforcerBlockerType::ENFORCER, EnforcerBlockerType::BLOCKER}) {
                    INFO("State " << int(state));
                    {
                        TriangleMesh expected_mesh(original.get_facets(state));
                        expected_mesh.transform(mirror);
                        const auto expected = paint_region_stats(expected_mesh.its);
                        const auto actual   = paint_region_stats(restored.get_facets(state));
                        REQUIRE(expected.area > 0.);
                        CHECK(std::abs(actual.area - expected.area) < expected.area * 0.05);
                        CHECK((actual.centroid - expected.centroid).norm() < 0.3);
                    }
                }
            }
        }
    }
}

TEST_CASE("Single-axis mirrored cube keeps subdivided painting through actual mesh booleans", "[MeshBoolean][MirrorPaint]")
{
    const TriangleMesh source = make_cube(32., 32., 32.);
    TriangleMesh       tool   = make_cube(12., 12., 12.);
    tool.translate(24., 24., 16.);
    const auto       painting = corner_painting(); // Bottom face stays outside the tool in both operations.
    TriangleSelector original(source);
    original.deserialize(painting);
    for (int axis : {0, 1, 2}) {
        DYNAMIC_SECTION("Mirror axis " << "XYZ"[axis])
        {
            Transform3d mirror          = Transform3d::Identity();
            mirror.linear()(axis, axis) = -1.;
            mirror.translation()(axis)  = 32.;
            TriangleSelector::SavedPainting saved;
            saved.mesh = source;
            saved.mmu  = painting;
            saved.transform(mirror);
            TriangleMesh source_input = source;
            source_input.transform(mirror, true);

            for (const std::string operation : {"UNION", "A_NOT_B"}) {
                DYNAMIC_SECTION(operation)
                {
                    std::vector<TriangleMesh> results;
                    MeshBoolean::mcut::make_boolean(source_input, tool, results, operation);
                    REQUIRE(results.size() == 1);
                    Model        model;
                    ModelVolume* target = model.add_object()->add_volume(std::move(results.front()), ModelVolumeType::MODEL_PART, false);
                    target->restore_painting(saved, true);
                    TriangleSelector restored(target->mesh());
                    restored.deserialize(target->mmu_segmentation_facets.get_data());
                    for (auto state : {EnforcerBlockerType::ENFORCER, EnforcerBlockerType::BLOCKER}) {
                        TriangleMesh expected_mesh(original.get_facets(state));
                        expected_mesh.transform(mirror);
                        const auto expected = paint_region_stats(expected_mesh.its);
                        const auto actual   = paint_region_stats(restored.get_facets(state));
                        REQUIRE(expected.area > 0.);
                        CHECK(std::abs(actual.area - expected.area) < expected.area * 0.05);
                        CHECK((actual.centroid - expected.centroid).norm() < 0.3);
                    }
                }
            }
        }
    }
}

TEST_CASE("Paint snapshot transforms compose without modifying serialized geometry", "[TriangleSelector][MirrorPaint]")
{
    TriangleSelector::SavedPainting saved;
    saved.mesh                    = make_cube(32., 32., 32.);
    saved.mmu                     = corner_painting();
    const auto  original_indices  = saved.mesh.its.indices;
    const auto  original_vertices = saved.mesh.its.vertices;
    const auto  original_painting = saved.mmu;
    Transform3d volume            = Transform3d::Identity();
    volume.linear()(1, 1)         = -1.;
    volume.translation()          = Vec3d(4., 8., 0.);
    Transform3d instance          = Transform3d::Identity();
    instance.linear()(0, 0)       = -1.;
    instance.translation()        = Vec3d(80., 100., 0.);
    saved.transform(volume);
    saved.transform(instance);
    CHECK(saved.mesh_transform.matrix().isApprox((instance * volume).matrix()));
    CHECK(saved.mesh.its.indices == original_indices);
    CHECK(saved.mesh.its.vertices == original_vertices);
    CHECK(saved.mmu == original_painting);
}

TEST_CASE("Centered boolean intersection stays in the overlap and keeps paint from both inputs", "[MeshBoolean]")
{
    const TriangleMesh cube = make_cube(32., 32., 32.);
    for (int axis : {0, 1, 2}) {
        for (bool mirror_source : {false, true}) {
            DYNAMIC_SECTION("Mirror " << (mirror_source ? "source " : "tool ") << "XYZ"[axis])
            {
                Transform3d source_transform   = Transform3d::Identity();
                source_transform.translation() = Vec3d(80., 68., 0.);
                Transform3d tool_transform     = Transform3d::Identity();
                tool_transform.translation()   = Vec3d(88., 78., 12.);
                // Reflect one operand about its center, keeping the expected overlap fixed.
                Transform3d& mirrored         = mirror_source ? source_transform : tool_transform;
                mirrored.linear()(axis, axis) = -1.;
                mirrored.translation()(axis) += 32.;
                const bool flip_source_z = mirror_source && axis == 2;
                const bool flip_tool_z   = !mirror_source && axis == 2;

                TriangleSelector source_paint(cube), tool_paint(cube);
                for (int face : (flip_source_z ? std::array{0, 1} : std::array{2, 3}))
                    source_paint.set_facet(face, EnforcerBlockerType::ENFORCER);
                for (int face : (flip_tool_z ? std::array{2, 3} : std::array{0, 1}))
                    tool_paint.set_facet(face, EnforcerBlockerType::BLOCKER);

                TriangleSelector::SavedPainting source_saved, tool_saved;
                source_saved.mesh = tool_saved.mesh = cube;
                source_saved.mmu                    = source_paint.serialize();
                tool_saved.mmu                      = tool_paint.serialize();
                source_saved.transform(source_transform);
                tool_saved.transform(tool_transform);

                TriangleMesh source = cube, tool = cube;
                source.transform(source_transform, true);
                tool.transform(tool_transform, true);
                std::vector<TriangleMesh> results;
                MeshBoolean::mcut::make_boolean(source, tool, results, "INTERSECTION");
                REQUIRE(results.size() == 1);
                CHECK(std::abs(results.front().volume() - 24. * 22. * 20.) < 0.5);

                Model        model;
                ModelObject* object       = model.add_object();
                auto*        intersection = object->add_volume(std::move(results.front()));
                intersection->restore_painting(source_saved, true);
                intersection->restore_painting(tool_saved, true);

                const auto placed_bounds = intersection->mesh().transformed_bounding_box(intersection->get_matrix());
                CHECK((placed_bounds.min - Vec3d(88., 78., 12.)).norm() < 0.001);
                CHECK((placed_bounds.max - Vec3d(112., 100., 32.)).norm() < 0.001);

                TriangleSelector restored(intersection->mesh());
                restored.deserialize(intersection->mmu_segmentation_facets.get_data());
                for (auto state : {EnforcerBlockerType::ENFORCER, EnforcerBlockerType::BLOCKER}) {
                    TriangleMesh painted(restored.get_facets(state));
                    painted.transform(intersection->get_matrix());
                    const auto stats = paint_region_stats(painted.its);
                    CHECK(std::abs(stats.area - 24. * 22.) < 0.5);
                    CHECK((stats.centroid - Vec3d(100., 89., state == EnforcerBlockerType::ENFORCER ? 32. : 12.)).norm() < 0.01);
                }
            }
        }
    }
}

TEST_CASE("Plane cut preserves the painted face after a single mirror", "[TriangleSelector][CutMirrorPaint]")
{
    const TriangleMesh cube     = make_cube(32., 32., 32.);
    const auto         painting = corner_painting();
    TriangleSelector   original(cube);
    original.deserialize(painting);
    for (int axis : {-1, 0, 1, 2}) {
        DYNAMIC_SECTION("Mirror: " << (axis < 0 ? '-' : "XYZ"[axis]))
        {
            Model model;
            auto* object   = model.add_object();
            auto* volume   = object->add_volume(cube, false);
            auto* instance = object->add_instance();
            if (axis >= 0) {
                Vec3d mirror = Vec3d::Ones();
                mirror[axis] = -1.;
                instance->set_mirror(mirror);
            }
            const Transform3d source_transform = instance->get_transformation().get_matrix() * volume->get_matrix();
            volume->mmu_segmentation_facets.set_data(original.serialize());
            Transform3d plane       = Transform3d::Identity();
            plane.translation().z() = axis == 2 ? -19.13 : 19.13;
            Cut         cut(object, 0, plane,
                            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower | ModelObjectCutAttribute::KeepPaint);
            const auto& parts = cut.perform_with_plane();
            REQUIRE(parts.size() == 2);
            // The original painted face lies at z=0, also when the cube is reflected in Z.
            const auto painted_part = std::find_if(parts.begin(), parts.end(), [](const auto* part) {
                const auto bounds = part->instance_bounding_box(0);
                return bounds.min.z() <= 0.001 && bounds.max.z() >= -0.001;
            });
            REQUIRE(painted_part != parts.end());
            REQUIRE((*painted_part)->volumes.size() == 1);
            const auto*      result = (*painted_part)->volumes.front();
            TriangleSelector restored(result->mesh());
            restored.deserialize(result->mmu_segmentation_facets.get_data());
            for (auto state : {EnforcerBlockerType::ENFORCER, EnforcerBlockerType::BLOCKER}) {
                TriangleMesh expected_mesh(original.get_facets(state));
                expected_mesh.transform(source_transform);
                TriangleMesh actual_mesh(restored.get_facets(state));
                actual_mesh.transform((*painted_part)->instances.front()->get_matrix() * result->get_matrix());
                const auto expected = paint_region_stats(expected_mesh.its);
                const auto actual   = paint_region_stats(actual_mesh.its);
                CHECK(std::abs(actual.area - expected.area) < expected.area * 0.05);
                CHECK((actual.centroid - expected.centroid).norm() < 0.3);
            }
        }
    }
}
