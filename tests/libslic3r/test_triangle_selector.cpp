#include <tbb/task_arena.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/CutUtils.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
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

    const int painted_state = GENERATE(120, 255, 256, 272, int(MAXIMUM_FILAMENT_NUMBER));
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

TEST_CASE("Compact strict painting meshes retain triangle coordinates and T-joints", "[TriangleSelector][PaintPreparation]")
{
    indexed_triangle_set input;
    input.vertices = {Vec3f(0, 0, 0), Vec3f(2, 0, 0), Vec3f(0, 2, 0), Vec3f(2, 2, 0), Vec3f(10, 0, 0), Vec3f(12, 0, 0), Vec3f(10, 2, 0)};
    input.indices  = {Vec3i32(0, 1, 2), Vec3i32(1, 3, 2), Vec3i32(4, 5, 6)};
    TriangleMesh     mesh(input);
    TriangleSelector selector(mesh);
    selector.set_facet(2, EnforcerBlockerType::Extruder3);
    const auto transform = Transform3d::Identity();
    selector.select_patch(0,
                          TriangleSelector::SinglePointCursor::cursor_factory(Vec3f(0.8f, 0.8f, 0.f), Vec3f(0.f, 0.f, 10.f), 0.4f,
                                                                              TriangleSelector::SPHERE, transform,
                                                                              TriangleSelector::ClippingPlane()),
                          EnforcerBlockerType::Extruder1, transform, true);
    const auto       annotation = selector.serialize();
    TriangleSelector restored(mesh);
    restored.deserialize(annotation, false);
    for (int state : {0, 1, 2, 3, 120}) {
        const auto reference = restored.get_facets_strict(EnforcerBlockerType(state));
        const auto compact   = restored.get_facets_strict_compact(EnforcerBlockerType(state));
        REQUIRE(compact.indices.size() == reference.indices.size());
        std::vector<bool> used(compact.vertices.size(), false);
        for (size_t i = 0; i < compact.indices.size(); ++i)
            for (int j = 0; j < 3; ++j) {
                REQUIRE(compact.indices[i](j) >= 0);
                REQUIRE(size_t(compact.indices[i](j)) < compact.vertices.size());
                CHECK(compact.vertices[compact.indices[i](j)] == reference.vertices[reference.indices[i](j)]);
                used[compact.indices[i](j)] = true;
            }
        CHECK(std::all_of(used.begin(), used.end(), [](bool value) { return value; }));
        if (state == 3)
            CHECK(compact.vertices.size() == 3);
        if (state == 2 || state == 120)
            CHECK(compact.vertices.empty());
    }
    CHECK(restored.serialize() == annotation);
}

TEST_CASE("Compact strict meshes preserve serial painted slab projections", "[TriangleSelector][PaintPreparation]")
{
    indexed_triangle_set patch;
    // Keep another live state before this patch, so compaction must renumber
    // the painted vertices as well as discard unrelated storage.
    patch.vertices = {Vec3f(50.f, 0.f, 0.f), Vec3f(51.f, 0.f, 0.f), Vec3f(50.f, 1.f, 1.f)};
    patch.indices.emplace_back(0, 1, 2);
    constexpr int side = 24;
    for (int y = 0; y <= side; ++y)
        for (int x = 0; x <= side; ++x)
            patch.vertices.emplace_back(float(x), float(y), float((x % 4) + 2 * (y % 3)) * 0.125f);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            if ((x + y) % 3 == 0)
                continue; // Open painted patches with holes and touching vertices.
            const int a = 3 + y * (side + 1) + x;
            patch.indices.emplace_back(a, a + 1, a + side + 1);
            patch.indices.emplace_back(a + 1, a + side + 2, a + side + 1);
        }
    TriangleMesh     mesh(patch);
    TriangleSelector selector(mesh);
    for (size_t i = 1; i < patch.indices.size(); ++i)
        selector.set_facet(int(i), EnforcerBlockerType::Extruder1);
    const auto full    = selector.get_facets_strict(EnforcerBlockerType::Extruder1);
    const auto compact = selector.get_facets_strict_compact(EnforcerBlockerType::Extruder1);
    REQUIRE(compact.vertices.size() < full.vertices.size());
    const std::vector<float> heights{0.f, 0.125f, 0.25f, 0.5f, 0.75f, 1.f};
    for (bool mirror : {false, true}) {
        Transform3d transform = Transform3d::Identity();
        if (mirror)
            transform.scale(Vec3d(-1., 1., -1.));
        auto project = [&](const indexed_triangle_set& triangles) {
            std::pair<std::vector<Polygons>, std::vector<Polygons>> out;
            slice_mesh_slabs(triangles, heights, transform, &out.first, &out.second, nullptr, [] {});
            return out;
        };
        // Isolate compaction from the existing scheduler-dependent ordering of
        // slab projection. Do not introduce a new production paint precedence.
        tbb::task_arena serial(1);
        const auto      expected = serial.execute([&] { return project(full); });
        CHECK(serial.execute([&] { return project(compact); }) == expected);
    }
}

namespace {

TriangleSelector::TriangleSplittingData make_raw_splitting_data(int triangle_id, const std::vector<unsigned> &nibbles)
{
    TriangleSelector::TriangleSplittingData data;
    data.triangles_to_split.emplace_back(triangle_id, 0);
    for (unsigned code : nibbles)
        for (unsigned bit = 0; bit < 4; ++bit)
            data.bitstream.push_back((code & (1u << bit)) != 0);
    return data;
}

} // namespace

TEST_CASE("Malformed paint_color bitstreams do not crash deserialization or queries", "[TriangleSelector][MalformedPaint]")
{
    const TriangleMesh cube = make_cube(20., 20., 20.);
    REQUIRE(cube.its.vertices.size() == 8);
    REQUIRE(cube.its.indices.size() == 12);

    SECTION("deserialize and has_facets skip invalid special_side and truncated trees while keeping valid faces")
    {
        // Reproduces the crash dump: root splits 3 sides (0x3), then first child has code 0xF (split=3, special_side=3).
        const std::vector<std::vector<unsigned>> malformed_nibbles = {
            {0x3u, 0xFu, 0x0u, 0x0u, 0x0u, 0x0u, 0x0u, 0x0u, 0x0u}, // nested special_side=3 on 3-side split
            {0xFu, 0x0u, 0x0u, 0x0u, 0x0u},                         // root split=3, special_side=3
            {0xDu, 0x0u, 0x0u},                                     // root split=1, special_side=3
            {0xEu, 0x0u, 0x0u, 0x0u},                               // root split=2, special_side=3
            {0x7u, 0x0u, 0x0u, 0x0u, 0x0u},                         // root split=3, special_side=1
            {0xBu, 0x0u, 0x0u, 0x0u, 0x0u},                         // root split=3, special_side=2
            {0x3u},                                                 // truncated split tree (0 children)
            {0x3u, 0x4u, 0x8u},                                     // truncated split tree (2 of 4 children)
            {0xCu},                                                 // truncated extension state
            {0xCu, 0xFu},                                           // unterminated extension state
            {0xCu, 0xFu, 0xFu, 0xFu},                               // unterminated extension chain
        };

        for (const auto &bad_stream : malformed_nibbles) {
            TriangleSelector::TriangleSplittingData data = make_raw_splitting_data(0, bad_stream);
            // Append a valid painted face on triangle 1 (Extruder 1 -> 0x4) after the malformed entry.
            const int valid_start = int(data.bitstream.size());
            data.triangles_to_split.emplace_back(1, valid_start);
            for (unsigned bit = 0; bit < 4; ++bit)
                data.bitstream.push_back((0x4u & (1u << bit)) != 0);

            data.reset_used_states();
            data.update_used_states(0);

            CHECK(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder1));

            TriangleSelector selector(cube);
            selector.deserialize(data);
            CHECK(selector.num_facets(EnforcerBlockerType::Extruder1) == 1);
            CHECK(selector.get_facets(EnforcerBlockerType::Extruder1).indices.size() == 1);
        }
    }

    SECTION("deserialize handles negative ids, duplicate splits, excessive depth, and huge extension chains")
    {
        // Negative triangle_id
        {
            auto             data = make_raw_splitting_data(-1, {0x4u});
            TriangleSelector selector(cube);
            selector.deserialize(data);
            CHECK(selector.num_facets(EnforcerBlockerType::Extruder1) == 0);
        }

        // Negative bitstream start index
        {
            TriangleSelector::TriangleSplittingData data;
            data.triangles_to_split.emplace_back(0, -4);
            TriangleSelector selector(cube);
            selector.deserialize(data);
            CHECK_FALSE(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder1));
            CHECK(selector.num_facets(EnforcerBlockerType::Extruder1) == 0);
        }

        // Excessive split depth (> 64)
        {
            std::vector<unsigned> deep_nibbles(80, 0x1u); // 80 nested 1-side splits
            deep_nibbles.insert(deep_nibbles.end(), 81, 0x4u);
            auto             data = make_raw_splitting_data(0, deep_nibbles);
            TriangleSelector selector(cube);
            selector.deserialize(data);
            CHECK_FALSE(TriangleSelector::has_facets(data, EnforcerBlockerType::Extruder1));
            CHECK(selector.num_facets(EnforcerBlockerType::Extruder1) == 0);
        }

        // Extension chain large enough to overflow int16_t if uncapped
        {
            std::vector<unsigned> huge_ext;
            huge_ext.push_back(0xCu);
            huge_ext.insert(huge_ext.end(), 2200, 0xFu);
            huge_ext.push_back(0x0u);
            auto             data = make_raw_splitting_data(0, huge_ext);
            data.update_used_states(0);
            TriangleSelector selector(cube);
            selector.deserialize(data);
            CHECK(selector.num_facets(EnforcerBlockerType::NONE) == 12);
        }
    }

    SECTION("FacetsAnnotation with malformed paint_color strings deserializes safely while preserving valid faces")
    {
        // Reproduces paint_color_bad_side3.3mf ("88D" + "0C").
        {
            Model        model;
            ModelObject *obj = model.add_object();
            ModelVolume *vol = obj->add_volume(cube);

            vol->mmu_segmentation_facets.set_triangle_from_string(0, "88D");
            vol->mmu_segmentation_facets.set_triangle_from_string(1, "0C");

            std::vector<indexed_triangle_set> facets_per_type;
            vol->mmu_segmentation_facets.get_facets(*vol, facets_per_type);
            REQUIRE(facets_per_type.size() == 4); // NONE, Extruder1, Extruder2, Extruder3
            CHECK(facets_per_type[0].indices.size() == 11);
            CHECK(facets_per_type[1].indices.empty());
            CHECK(facets_per_type[2].indices.empty());
            CHECK(facets_per_type[3].indices.size() == 1);
        }

        // Reproduces paint_color_truncated.3mf ("FFFFFFFFFFFFFFFF3" + "0C").
        {
            Model        model;
            ModelObject *obj = model.add_object();
            ModelVolume *vol = obj->add_volume(cube);

            vol->mmu_segmentation_facets.set_triangle_from_string(0, "FFFFFFFFFFFFFFFF3");
            vol->mmu_segmentation_facets.set_triangle_from_string(1, "0C");

            std::vector<indexed_triangle_set> facets_per_type;
            vol->mmu_segmentation_facets.get_facets(*vol, facets_per_type);
            REQUIRE(facets_per_type.size() == 4); // NONE, Extruder1, Extruder2, Extruder3
            CHECK(facets_per_type[0].indices.size() == 11);
            CHECK(facets_per_type[1].indices.empty());
            CHECK(facets_per_type[2].indices.empty());
            CHECK(facets_per_type[3].indices.size() == 1);
        }

        // Mixed malformed and valid split/whole-face entries on one volume.
        {
            Model        model;
            ModelObject *obj = model.add_object();
            ModelVolume *vol = obj->add_volume(cube);

            vol->mmu_segmentation_facets.set_triangle_from_string(0, "FFFFFFFFFFFFFFFF3"); // bad special_side + truncated
            vol->mmu_segmentation_facets.set_triangle_from_string(1, "8");                 // valid Extruder 2
            vol->mmu_segmentation_facets.set_triangle_from_string(2, "3");                 // truncated split
            vol->mmu_segmentation_facets.set_triangle_from_string(3, "04803");             // valid 3-side split (0, 8, 4, 0)
            vol->mmu_segmentation_facets.set_triangle_from_string(4, "FC");                // unterminated extension

            std::vector<indexed_triangle_set> facets_per_type;
            vol->mmu_segmentation_facets.get_facets(*vol, facets_per_type);
            REQUIRE(facets_per_type.size() == 3); // NONE, Extruder1, Extruder2
            CHECK(facets_per_type[1].indices.size() == 1);
            CHECK(facets_per_type[2].indices.size() == 2);
        }
    }
}
