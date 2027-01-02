#include <catch2/catch_test_macros.hpp>
#include "libslic3r/GCode/SeamPlacer.hpp"
#include "libslic3r/Layer.hpp"
#include "test_data.hpp"
#include <cstring>
#include <set>

using namespace Slic3r;

static void compare_canonical_seams(const Print&                        print,
                                    const std::set<const PrintObject*>& owners,
                                    const SeamPlacer&                   reference,
                                    const SeamPlacer&                   actual)
{
    auto same_float = [](float a, float b) { return std::memcmp(&a, &b, sizeof(float)) == 0; };
    // Exercise the public lookup for every object, including aliases whose
    // map entries were removed, using early/middle/last layers and two starts.
    auto first_loop = [](const auto& self, const ExtrusionEntity* entity) -> const ExtrusionLoop* {
        if (const auto* loop = dynamic_cast<const ExtrusionLoop*>(entity))
            return loop;
        if (const auto* collection = dynamic_cast<const ExtrusionEntityCollection*>(entity))
            for (const ExtrusionEntity* child : collection->entities)
                if (const ExtrusionLoop* loop = self(self, child))
                    return loop;
        return nullptr;
    };
    size_t placements = 0;
    for (const PrintObject* object : print.objects()) {
        for (size_t layer_idx : {size_t(0), object->layer_count() / 2, object->layer_count() - 1}) {
            const Layer*         layer    = object->get_layer(layer_idx);
            const ExtrusionLoop* original = nullptr;
            for (const LayerRegion* region : layer->regions()) {
                original = first_loop(first_loop, &region->perimeters);
                if (original != nullptr)
                    break;
            }
            REQUIRE(original != nullptr);
            for (const Point& start : {Point(0, 0), Point(scale_(3.), scale_(5.))}) {
                ExtrusionLoop expected_loop(*original), actual_loop(*original);
                float         expected_overhang = 0, actual_overhang = 0;
                reference.place_seam(layer, expected_loop, start, expected_overhang);
                actual.place_seam(layer, actual_loop, start, actual_overhang);
                // Legacy layer-zero unsupported_dist is uninitialized.
                if (layer_idx > 0)
                    REQUIRE(same_float(expected_overhang, actual_overhang));
                REQUIRE(expected_loop.paths.size() == actual_loop.paths.size());
                for (size_t i = 0; i < expected_loop.paths.size(); ++i) {
                    const auto& a = expected_loop.paths[i];
                    const auto& b = actual_loop.paths[i];
                    REQUIRE(a.polyline.points == b.polyline.points);
                    REQUIRE(a.role() == b.role());
                    REQUIRE(a.mm3_per_mm == b.mm3_per_mm);
                    REQUIRE(same_float(a.width, b.width));
                    REQUIRE(same_float(a.height, b.height));
                }
                ++placements;
            }
        }
    }
    REQUIRE(placements == print.objects().size() * 6);

    for (const PrintObject* owner : owners) {
        const auto& expected_layers = reference.m_seam_per_object.at(owner).layers;
        const auto& actual_layers   = actual.m_seam_per_object.at(owner).layers;
        REQUIRE(actual_layers.size() == expected_layers.size());
        for (size_t layer_idx = 0; layer_idx < expected_layers.size(); ++layer_idx) {
            const auto& expected = expected_layers[layer_idx];
            const auto& got      = actual_layers[layer_idx];
            REQUIRE(got.perimeters.size() == expected.perimeters.size());
            REQUIRE(got.points.size() == expected.points.size());
            REQUIRE(bool(got.points_tree) == bool(expected.points_tree));
            for (size_t i = 0; i < expected.perimeters.size(); ++i) {
                const auto& a = expected.perimeters[i];
                const auto& b = got.perimeters[i];
                REQUIRE(a.start_index == b.start_index);
                REQUIRE(a.end_index == b.end_index);
                REQUIRE(a.seam_index == b.seam_index);
                REQUIRE(same_float(a.flow_width, b.flow_width));
                REQUIRE(a.finalized == b.finalized);
                for (int axis = 0; axis < 3; ++axis)
                    REQUIRE(same_float(a.final_seam_position[axis], b.final_seam_position[axis]));
            }
            for (size_t i = 0; i < expected.points.size(); ++i) {
                const auto& a = expected.points[i];
                const auto& b = got.points[i];
                for (int axis = 0; axis < 3; ++axis)
                    REQUIRE(same_float(a.position[axis], b.position[axis]));
                REQUIRE(same_float(a.visibility, b.visibility));
                REQUIRE(same_float(a.overhang, b.overhang));
                // Legacy unsupported_dist is not initialized on layer zero.
                if (layer_idx > 0)
                    REQUIRE(same_float(a.unsupported_dist, b.unsupported_dist));
                REQUIRE(same_float(a.embedded_distance, b.embedded_distance));
                REQUIRE(same_float(a.local_ccw_angle, b.local_ccw_angle));
                REQUIRE(a.type == b.type);
                REQUIRE(a.central_enforcer == b.central_enforcer);
                REQUIRE(a.perimeter.start_index == b.perimeter.start_index);
            }
        }
    }
}

TEST_CASE("Shared layers retain exact canonical seam preprocessing", "[SeamPlacer][shared_layers]")
{
    Model        model;
    ModelObject* source = model.add_object();
    source->add_volume(make_cube(4, 6, 2));
    source->add_instance();
    for (int i = 1; i < 4; ++i) {
        ModelObject* copy = model.add_object(*source);
        copy->instances.front()->set_offset(Vec3d(i * 12., 0., 0.));
        if (i == 3)
            copy->instances.front()->set_rotation(Vec3d(0., 0., 0.5 * PI));
    }
    DynamicPrintConfig config = Test::default_print_config();
    config.set_key_value("seam_position", new ConfigOptionEnum<SeamPosition>(spAligned));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    config.set_key_value("wall_loops", new ConfigOptionInt(1));
    config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0.));
    Print print;
    for (ModelObject* object : model.objects) {
        object->ensure_on_bed();
        print.auto_assign_extruders(object);
    }
    print.set_status_silent();
    print.apply(model, config);
    print.process();

    std::vector<std::pair<PrintObject*, PrintObject*>> aliases;
    std::set<const PrintObject*>                       owners;
    for (const PrintObject* object : print.objects()) {
        REQUIRE(object->layer_count() > 0);
        for (const Layer* layer : object->layers())
            owners.insert(layer->object());
        if (PrintObject* shared = object->get_shared_object()) {
            REQUIRE(object->layer_count() == shared->layer_count());
            for (size_t layer_idx = 0; layer_idx < object->layer_count(); ++layer_idx) {
                REQUIRE(object->get_layer(layer_idx) == shared->get_layer(layer_idx));
                REQUIRE(object->get_layer(layer_idx)->object() == shared);
            }
            aliases.emplace_back(const_cast<PrintObject*>(object), shared);
        }
    }
    REQUIRE(aliases.size() >= 1);
    REQUIRE(owners.size() >= 2);
    REQUIRE(owners.size() < print.objects().size());

    // Disable only the guard predicate. The SAME Print/Layer objects and all
    // geometry/configuration remain in place, reproducing legacy init work.
    struct RestoreSharing
    {
        std::vector<std::pair<PrintObject*, PrintObject*>>& aliases;
        ~RestoreSharing()
        {
            for (const auto& alias : aliases)
                alias.first->set_shared_object(alias.second);
        }
    } restore{aliases};
    for (const auto& alias : aliases)
        alias.first->set_shared_object(nullptr);
    SeamPlacer reference;
    reference.init(print, [] {});
    REQUIRE(reference.m_seam_per_object.size() == print.objects().size());
    for (const auto& alias : aliases)
        alias.first->set_shared_object(alias.second);
    SeamPlacer actual;
    actual.init(print, [] {});
    REQUIRE(actual.m_seam_per_object.size() == owners.size());
    for (const auto& alias : aliases)
        REQUIRE(actual.m_seam_per_object.count(alias.first) == 0);

    compare_canonical_seams(print, owners, reference, actual);
}

TEST_CASE("Occlusion source cache preserves mesh, volume type and transform distinctions", "[SeamPlacer][occlusion_cache]")
{
    Model        model;
    ModelObject* source = model.add_object();
    source->add_volume(make_cube(4, 6, 2));
    source->add_instance();
    ModelVolume* negative = source->add_volume(make_cube(2, 2, 1));
    negative->set_type(ModelVolumeType::NEGATIVE_VOLUME);
    negative->set_offset(Vec3d(1., 1., 0.5));
    for (int i = 1; i < 7; ++i) {
        ModelObject* copy = model.add_object(*source);
        copy->instances.front()->set_offset(Vec3d(i * 12., 0., 0.));
        copy->instances.front()->set_rotation(Vec3d(0., 0., i * 0.1));
        if (i == 2)
            copy->volumes[1]->set_type(ModelVolumeType::MODEL_PART);
        if (i == 3)
            copy->volumes[1]->set_offset(Vec3d(1.5, 1., 0.5));
        if (i == 4)
            copy->volumes[0]->set_mesh(make_cube(5, 6, 2));
        if (i == 5)
            copy->delete_volume(1);
    }
    DynamicPrintConfig config = Test::default_print_config();
    config.set_key_value("seam_position", new ConfigOptionEnum<SeamPosition>(spAligned));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    config.set_key_value("wall_loops", new ConfigOptionInt(1));
    config.set_key_value("sparse_infill_density", new ConfigOptionPercent(0.));
    Print print;
    for (ModelObject* object : model.objects) {
        object->ensure_on_bed();
        print.auto_assign_extruders(object);
    }
    print.set_status_silent();
    print.apply(model, config);
    print.process();

    std::set<const PrintObject*> owners;
    std::set<const ModelObject*> model_objects;
    for (const PrintObject* object : print.objects()) {
        REQUIRE(object->layer_count() > 0);
        REQUIRE(object->get_shared_object() == nullptr);
        owners.insert(object);
        model_objects.insert(object->model_object());
    }
    REQUIRE(owners.size() == 7);
    REQUIRE(model_objects.size() == owners.size());

    // Give every distinct source a unique mesh identity without changing a
    // single geometry byte. Thus reference.init takes the original miss path
    // for every object; all Print/Layer objects remain the same throughout.
    struct RestoreMeshes
    {
        std::vector<std::pair<ModelVolume*, std::shared_ptr<const TriangleMesh>>> meshes;
        void                                                                      restore()
        {
            for (auto& mesh : meshes)
                mesh.first->set_mesh(mesh.second);
        }
        ~RestoreMeshes() { restore(); }
    } restore;
    for (const PrintObject* object : print.objects()) {
        for (ModelVolume* volume : object->model_object()->volumes) {
            restore.meshes.emplace_back(volume, volume->mesh_ptr());
            volume->set_mesh(TriangleMesh(volume->mesh()));
        }
    }
    SeamPlacer reference;
    reference.init(print, [] {});
    restore.restore();
    SeamPlacer actual;
    actual.init(print, [] {});
    REQUIRE(reference.m_seam_per_object.size() == owners.size());
    REQUIRE(actual.m_seam_per_object.size() == owners.size());
    compare_canonical_seams(print, owners, reference, actual);
}
