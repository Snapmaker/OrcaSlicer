#include <tbb/task_arena.h>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/CutUtils.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Geometry.hpp"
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

TEST_CASE("Boolean snapshots include base filament without changing painted subdivisions", "[TriangleSelector][BooleanUnionPaint]")
{
    Model model;
    auto* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(3));
    auto* volume = object->add_volume(make_cube(32., 32., 32.), false);
    CHECK_FALSE(volume->save_painting());
    REQUIRE(volume->save_painting(true));
    volume->mmu_segmentation_facets.set_data(corner_painting());
    const auto original_data = volume->mmu_segmentation_facets.get_data();
    const auto snapshot = volume->save_painting(true);
    REQUIRE(snapshot);
    TriangleSelector original(volume->mesh()), restored(volume->mesh());
    original.deserialize(original_data);
    restored.deserialize(snapshot->mmu);
    for (auto state : {EnforcerBlockerType::ENFORCER, EnforcerBlockerType::BLOCKER}) {
        const auto before = original.get_facets(state);
        const auto after = restored.get_facets(state);
        CHECK(before.indices == after.indices);
        CHECK(before.vertices == after.vertices);
    }
    CHECK(snapshot->base_filament == 3);
    CHECK(snapshot->mmu == original_data);
    CHECK(restored.get_facets(EnforcerBlockerType::Extruder3).indices.empty());
    CHECK(volume->mmu_segmentation_facets.get_data() == original_data);
}

TEST_CASE("Boolean union keeps both operands base colors after recentering", "[MeshBoolean][BooleanUnionPaint]")
{
    for (int mirror_axis : {-1, 0, 1, 2}) {
        DYNAMIC_SECTION("Mirror axis " << mirror_axis)
        {
            Model model;
            auto* object = model.add_object();
            auto* a = object->add_volume(make_cube(32., 32., 32.), false);
            auto* b = object->add_volume(make_cube(32., 32., 32.), false);
            a->config.set_key_value("extruder", new ConfigOptionInt(2));
            b->config.set_key_value("extruder", new ConfigOptionInt(3));
            Transform3d ta = Transform3d::Identity(), tb = Transform3d::Identity();
            ta.translation() = Vec3d(80., 68., 12.);
            tb.translation() = Vec3d(96., 76., 20.);
            if (mirror_axis >= 0) {
                tb.linear()(mirror_axis, mirror_axis) = -1.;
                tb.translation()[mirror_axis] += 32.;
            }
            auto sa = a->save_painting(true), sb = b->save_painting(true);
            REQUIRE(sa);
            REQUIRE(sb);
            sa->transform(ta);
            sb->transform(tb);
            TriangleMesh ma = a->mesh(), mb = b->mesh();
            ma.transform(ta, true);
            mb.transform(tb, true);
            std::vector<TriangleMesh> results;
            MeshBoolean::mcut::make_boolean(ma, mb, results, "UNION");
            REQUIRE(results.size() == 1);
            auto* result = object->add_volume(std::move(results.front()));
            result->restore_boolean_painting({sa, sb});
            TriangleSelector paint(result->mesh());
            paint.deserialize(result->mmu_segmentation_facets.get_data());
            paint.fill_unpainted(static_cast<EnforcerBlockerType>(result->extruder_id()));
            for (auto state : {EnforcerBlockerType::Extruder2, EnforcerBlockerType::Extruder3}) {
                const auto facets = paint.get_facets(state);
                REQUIRE_FALSE(facets.indices.empty());
                TriangleMesh placed(facets);
                placed.transform(result->get_matrix());
                const auto stats = paint_region_stats(placed.its);
                CHECK_THAT(stats.area, Catch::Matchers::WithinAbs(4800., 5.));
                const bool first = state == EnforcerBlockerType::Extruder2;
                const Vec3d original_center = first ? Vec3d(96., 84., 28.) : Vec3d(112., 92., 36.);
                const Vec3d removed_moment = first ?
                    (576. * Vec3d(112., 88., 32.) + 384. * Vec3d(104., 100., 32.) + 384. * Vec3d(104., 88., 44.)) :
                    (576. * Vec3d(96., 88., 32.) + 384. * Vec3d(104., 76., 32.) + 384. * Vec3d(104., 88., 20.));
                const Vec3d expected_center = (6144. * original_center - removed_moment) / 4800.;
                CHECK_THAT((stats.centroid - expected_center).norm(), Catch::Matchers::WithinAbs(0., 0.1));
            }
        }
    }
}


namespace {
std::vector<TriangleMesh> boolean_result(const TriangleSelector::SavedPainting&  a,
                                         const TriangleSelector::SavedPainting&  b,
                                         const char*                             operation,
                                         MeshBoolean::mcut::IntersectionOffsets* offsets = nullptr)
{
    TriangleMesh ma = a.mesh, mb = b.mesh;
    ma.transform(a.mesh_transform, true);
    mb.transform(b.mesh_transform, true);
    std::vector<TriangleMesh> results;
    MeshBoolean::mcut::make_boolean(ma, mb, results, operation, offsets);
    return results;
}
}

TEST_CASE("Boolean intersection keeps both base filaments and explicit paint", "[MeshBoolean][BooleanIntersectionPaint]")
{
    const bool reverse = GENERATE(false, true);
    const bool painted = GENERATE(false, true);
    const double edge    = GENERATE(20., 120., 180.);
    const double side    = edge / 2.;
    CAPTURE(reverse, painted, edge);
    Model model;
    auto* object = model.add_object();
    auto* a      = object->add_volume(make_cube(edge, edge, edge), false);
    auto* b      = object->add_volume(make_cube(edge, edge, edge), false);
    a->config.set_key_value("extruder", new ConfigOptionInt(1));
    b->config.set_key_value("extruder", new ConfigOptionInt(2));
    if (painted) {
        TriangleSelector top(a->mesh()), bottom(b->mesh());
        for (int face : {2, 3})
            top.set_facet(face, EnforcerBlockerType::Extruder3);
        for (int face : {0, 1})
            bottom.set_facet(face, EnforcerBlockerType::Extruder4);
        a->mmu_segmentation_facets.set_data(top.serialize());
        b->mmu_segmentation_facets.set_data(bottom.serialize());
    }
    auto sa = a->save_painting(true), sb = b->save_painting(true);
    REQUIRE(sa);
    REQUIRE(sb);
    sb->transform(Geometry::translation_transform(Vec3d(side, side, side)));
    if (reverse)
        std::swap(sa, sb);
    MeshBoolean::mcut::IntersectionOffsets offsets;
    auto                                   results = boolean_result(*sa, *sb, "INTERSECTION", &offsets);
    REQUIRE(results.size() == 1);
    auto* result = object->add_volume(std::move(results.front()));
    result->config.apply((reverse ? b : a)->config);
    result->restore_boolean_painting({sa, sb}, {Transform3d::Identity()}, &offsets);
    CHECK(result->extruder_id() == (reverse ? 2 : 1));

    TriangleSelector colors(result->mesh());
    colors.deserialize(result->mmu_segmentation_facets.get_data());
    colors.fill_unpainted(static_cast<EnforcerBlockerType>(result->extruder_id()));
    // Each cube supplies three faces. Allow for MCUT perturbations, which scale with the tool.
    auto check_region = [&](EnforcerBlockerType state, double area, const Vec3d& center) {
        TriangleMesh region(colors.get_facets(state));
        region.transform(result->get_matrix());
        const auto stats = paint_region_stats(region.its);
        CHECK_THAT(stats.area, Catch::Matchers::WithinRel(area, 0.002));
        CHECK((stats.centroid - center).norm() < edge * 0.0005);
    };
    const double face_area = side * side;
    const double base_area = (painted ? 2. : 3.) * face_area;
    const double offset    = painted ? side / 4. : side / 6.;
    const Vec3d  center    = Vec3d::Constant(1.5 * side);
    const Vec3d  delta(offset, offset, painted ? 0. : offset);
    check_region(EnforcerBlockerType::Extruder1, base_area, center + delta);
    check_region(EnforcerBlockerType::Extruder2, base_area, center - delta);
    if (painted) {
        check_region(EnforcerBlockerType::Extruder3, face_area, Vec3d(center.x(), center.y(), edge));
        check_region(EnforcerBlockerType::Extruder4, face_area, Vec3d(center.x(), center.y(), side));
    }
}

TEST_CASE("Disjoint intersections compensate each tool shift without moving the result", "[MeshBoolean][BooleanIntersectionPaint]")
{
    Model model;
    auto* object       = model.add_object();
    auto  paired_cubes = [](bool tool) {
        TriangleMesh big   = make_cube(180., 180., 180.);
        TriangleMesh small = make_cube(20., 20., 20.);
        small.translate(300.f, 0.f, 0.f);
        if (tool) {
            big.translate(90.f, 90.f, 90.f);
            small.translate(10.f, 10.f, 10.f);
        }
        big.merge(small);
        return big;
    };
    auto* a = object->add_volume(paired_cubes(false), false);
    auto* b = object->add_volume(paired_cubes(true), false);
    a->config.set_key_value("extruder", new ConfigOptionInt(1));
    b->config.set_key_value("extruder", new ConfigOptionInt(2));
    auto sa = a->save_painting(true), sb = b->save_painting(true);
    REQUIRE(sa);
    REQUIRE(sb);
    MeshBoolean::mcut::IntersectionOffsets offsets;
    auto                                   results = boolean_result(*sa, *sb, "INTERSECTION", &offsets);
    REQUIRE(results.size() == 1);
    auto* result = object->add_volume(std::move(results.front()));
    result->config.apply(a->config);
    const auto vertices = result->mesh().its.vertices;
    result->restore_boolean_painting({sa, sb}, {Transform3d::Identity()}, &offsets);
    CHECK(result->mesh().its.vertices == vertices);
    TriangleSelector colors(result->mesh());
    colors.deserialize(result->mmu_segmentation_facets.get_data());
    TriangleMesh tool_faces(colors.get_facets(EnforcerBlockerType::Extruder2));
    tool_faces.transform(result->get_matrix());
    double big_area = 0., small_area = 0.;
    for (const auto& face : tool_faces.its.indices) {
        const auto& v = tool_faces.its.vertices;
        const auto& p = v[face[0]];
        (p.x() < 250.f ? big_area : small_area) += 0.5 * (v[face[1]] - p).cross(v[face[2]] - p).norm();
    }
    CHECK_THAT(big_area, Catch::Matchers::WithinRel(3. * 90. * 90., 0.002));
    CHECK_THAT(small_area, Catch::Matchers::WithinRel(3. * 10. * 10., 0.002));
}

TEST_CASE("Boolean base colors cannot overwrite the exposed painted step after rotation", "[MeshBoolean][MR819]")
{
    for (bool reverse : {false, true})
        for (bool painted : {false, true}) {
            DYNAMIC_SECTION("Reverse " << reverse << ", painted " << painted)
            {
                Model model;
                auto* object = model.add_object();
                auto* a = object->add_volume(make_cube(20., 20., 20.), false);
                auto* b = object->add_volume(make_cube(40., 40., 28.), false);
                a->config.set_key_value("extruder", new ConfigOptionInt(1));
                b->config.set_key_value("extruder", new ConfigOptionInt(2));
                if (painted) {
                    TriangleSelector colors(a->mesh());
                    for (size_t i = 0; i < a->mesh().its.indices.size(); ++i) {
                        const auto& face = a->mesh().its.indices[i];
                        if (a->mesh().its.vertices[face[0]].z() == 20.f &&
                            a->mesh().its.vertices[face[1]].z() == 20.f &&
                            a->mesh().its.vertices[face[2]].z() == 20.f)
                            colors.set_facet(int(i), EnforcerBlockerType::Extruder3);
                    }
                    a->mmu_segmentation_facets.set_data(colors.serialize());
                }
                auto sa = a->save_painting(true), sb = b->save_painting(true);
                REQUIRE(sa);
                REQUIRE(sb);
                Transform3d rotation = Transform3d::Identity();
                rotation.linear() = Eigen::AngleAxisd(Geometry::deg2rad(45.), Vec3d::UnitX()).toRotationMatrix();
                Transform3d offset = Transform3d::Identity();
                offset.translation() = Vec3d(-8., -12., -10.);
                sa->transform(rotation);
                sb->transform(rotation * offset);
                auto results = boolean_result(*sa, *sb, "UNION");
                REQUIRE(results.size() == 1);
                auto* result = object->add_volume(std::move(results.front()));
                if (reverse)
                    result->restore_boolean_painting({sb, sa});
                else
                    result->restore_boolean_painting({sa, sb});
                TriangleSelector colors(result->mesh());
                colors.deserialize(result->mmu_segmentation_facets.get_data());
                colors.fill_unpainted(static_cast<EnforcerBlockerType>(std::max(1, result->extruder_id())));
                const auto state = painted ? EnforcerBlockerType::Extruder3 : EnforcerBlockerType::Extruder1;
                TriangleMesh region(colors.get_facets(state));
                region.transform(rotation.inverse() * result->get_matrix());
                // Inspect the original exposed top, not just total color area.
                indexed_triangle_set top;
                top.vertices = region.its.vertices;
                for (const auto& face : region.its.indices)
                    if (std::abs(top.vertices[face[0]].z() - 20.f) < 0.02f &&
                        std::abs(top.vertices[face[1]].z() - 20.f) < 0.02f &&
                        std::abs(top.vertices[face[2]].z() - 20.f) < 0.02f)
                        top.indices.push_back(face);
                const auto stats = paint_region_stats(top);
                CHECK_THAT(stats.area, Catch::Matchers::WithinAbs(400., 4.));
                CHECK_THAT((stats.centroid - Vec3d(10., 10., 20.)).norm(), Catch::Matchers::WithinAbs(0., 0.1));
            }
        }
}

TEST_CASE("Same-color unpainted union remains inherited after an object filament change", "[MeshBoolean][MR819]")
{
    Model model;
    auto* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    auto* a = object->add_volume(make_cube(32., 32., 32.), false);
    auto* b = object->add_volume(make_cube(32., 32., 32.), false);
    auto sa = a->save_painting(true), sb = b->save_painting(true);
    REQUIRE(sa);
    REQUIRE(sb);
    Transform3d offset = Transform3d::Identity();
    offset.translation() = Vec3d(16., 8., 8.);
    sb->transform(offset);
    auto results = boolean_result(*sa, *sb, "UNION");
    REQUIRE(results.size() == 1);
    auto* result = object->add_volume(std::move(results.front()));
    result->restore_boolean_painting({sa, sb});
    CHECK_FALSE(result->is_mm_painted());
    CHECK(result->mmu_segmentation_facets.empty());
    object->config.set_key_value("extruder", new ConfigOptionInt(2));
    result->config.erase("extruder"); // Same behavior as changing the object filament in the UI.
    CHECK(result->get_extruders() == std::vector<int>{2});
}

TEST_CASE("Single positive operand supplies the color of newly cut hole walls", "[MeshBoolean][MR819]")
{
    Model model;
    auto* object = model.add_object();
    object->config.set_key_value("extruder", new ConfigOptionInt(1));
    auto* positive = object->add_volume(make_cube(20., 20., 20.), false);
    positive->config.set_key_value("extruder", new ConfigOptionInt(2));
    auto saved = positive->save_painting(true);
    REQUIRE(saved);
    TriangleSelector::SavedPainting negative;
    negative.mesh = make_cube(8., 8., 30.);
    negative.mesh_transform.translation() = Vec3d(6., 6., -5.);
    auto results = boolean_result(*saved, negative, "A_NOT_B");
    REQUIRE(results.size() == 1);
    auto* result = object->add_volume(std::move(results.front()));
    result->restore_boolean_painting({saved});
    CHECK(result->extruder_id() == 2);
    CHECK_FALSE(result->is_mm_painted());
    CHECK(result->get_extruders() == std::vector<int>{2});
    indexed_triangle_set hole;
    TriangleMesh placed(result->mesh());
    placed.transform(result->get_matrix());
    hole.vertices = placed.its.vertices;
    for (const auto& face : placed.its.indices) {
        const Vec3f center = (hole.vertices[face[0]] + hole.vertices[face[1]] + hole.vertices[face[2]]) / 3.f;
        if (center.x() > 5.99f && center.x() < 14.01f && center.y() > 5.99f && center.y() < 14.01f &&
            center.z() > 0.01f && center.z() < 19.99f)
            hole.indices.push_back(face);
    }
    CHECK_THAT(paint_region_stats(hole).area, Catch::Matchers::WithinAbs(640., 4.));
}

TEST_CASE("Boolean surface matching rejects a parallel tilted surface", "[TriangleSelector][MR819]")
{
    indexed_triangle_set its;
    its.vertices = {Vec3f(0.f, 0.f, 0.f), Vec3f(20.f, 0.f, 0.f), Vec3f(0.f, 20.f, 0.f)};
    its.indices = {stl_triangle_vertex_indices(0, 1, 2)};
    TriangleMesh source(its);
    TriangleSelector colors(source);
    colors.set_facet(0, EnforcerBlockerType::Extruder3);
    const auto data = colors.serialize();
    Transform3d rotation = Transform3d::Identity();
    rotation.linear() = Eigen::AngleAxisd(Geometry::deg2rad(45.), Vec3d::UnitX()).toRotationMatrix();
    TriangleMesh target = source;
    target.translate(0.f, 0.f, 2.f);
    target.transform(rotation);
    TriangleSelector existing(target);
    existing.set_facet(0, EnforcerBlockerType::Extruder2);
    const auto before = existing.serialize();
    const auto mapped = TriangleSelector::remap_painting(
        source.its, data, target.its, Transform3d::Identity(), std::cref(before), rotation, true);
    TriangleSelector restored(target);
    restored.deserialize(mapped);
    CHECK(restored.get_facets(EnforcerBlockerType::Extruder3).indices.empty());
    CHECK_THAT(paint_region_stats(restored.get_facets(EnforcerBlockerType::Extruder2)).area,
               Catch::Matchers::WithinAbs(200., 0.01));

    target = source;
    target.transform(rotation);
    const auto coincident = TriangleSelector::remap_painting(
        source.its, data, target.its, Transform3d::Identity(), {}, rotation, true);
    TriangleSelector on_surface(target);
    on_surface.deserialize(coincident);
    CHECK_THAT(paint_region_stats(on_surface.get_facets(EnforcerBlockerType::Extruder3)).area,
               Catch::Matchers::WithinAbs(200., 0.01));
}
