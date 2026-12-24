#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Slicing.hpp"
#include "libslic3r/SlicingAdaptive.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <algorithm>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

// Hand-built slicing parameters. object_shrinkage_compensation_z must be 1.0
// (its struct default is 0, which would scale every z to zero).
SlicingParameters make_params(double object_height)
{
    SlicingParameters sp;
    sp.layer_height                 = 0.2;
    sp.min_layer_height             = 0.1;
    sp.max_layer_height             = 0.4;
    sp.first_print_layer_height     = 0.2;
    sp.first_object_layer_height    = 0.2;
    sp.object_print_z_min           = 0.0;
    sp.object_print_z_max           = object_height;
    sp.object_print_z_uncompensated_max = object_height;
    sp.object_shrinkage_compensation_z = 1.0;
    sp.base_raft_layers             = 0;
    sp.interface_raft_layers        = 0;
    sp.valid                        = true;
    return sp;
}

// A Model owning one ModelObject with a given mesh, plus one instance (both are
// required by SlicingAdaptive::prepare, which uses raw_mesh() and instances.front()).
struct MeshFixture {
    Model        model;
    ModelObject *object;

    explicit MeshFixture(TriangleMesh mesh)
    {
        object = model.add_object();
        object->add_volume(std::move(mesh), ModelVolumeType::MODEL_PART, false); // keep our z positioning
        object->add_instance();
    }
};

// A sphere of radius 10 sitting on z=0..20.
TriangleMesh make_sphere_mesh()
{
    TriangleMesh sphere = make_sphere(10.0, PI / 90.0);
    sphere.translate(0.0f, 0.0f, 10.0f);
    return sphere;
}

// A truncated pyramid (frustum): base half-side 10 at z=0, top half-side 4 at z=10.
// The flat top is the horizontal "cliff" the adaptive slicer must avoid.
TriangleMesh make_frustum_mesh()
{
    indexed_triangle_set its;
    its.vertices = {
        { -10.0f, -10.0f,  0.0f }, { 10.0f, -10.0f,  0.0f }, { 10.0f, 10.0f,  0.0f }, { -10.0f, 10.0f,  0.0f },
        {  -4.0f,  -4.0f, 10.0f }, {  4.0f,  -4.0f, 10.0f }, {  4.0f,  4.0f, 10.0f }, {  -4.0f,  4.0f, 10.0f },
    };
    its.indices = {
        { 0, 1, 5 }, { 0, 5, 4 }, // side 0
        { 1, 2, 6 }, { 1, 6, 5 }, // side 1
        { 2, 3, 7 }, { 2, 7, 6 }, // side 2
        { 3, 0, 4 }, { 3, 4, 7 }, // side 3
        { 4, 5, 6 }, { 4, 6, 7 }, // top (horizontal)
        { 0, 2, 1 }, { 0, 3, 2 }, // bottom (horizontal)
    };
    return TriangleMesh(its);
}

} // namespace

SCENARIO("Slicing: generate_object_layers produces a monotonic clamped z-list", "[Slicing]") {
    GIVEN("a fixed 0.2mm layer height profile over a 10mm object") {
        SlicingParameters sp = make_params(10.0);
        // [z, height, z, height, ...] — a constant 0.2mm profile.
        std::vector<coordf_t> profile = { 0.0, 0.2, 10.0, 0.2 };

        WHEN("generating object layers") {
            std::vector<coordf_t> layers = generate_object_layers(sp, profile, false);

            THEN("the z-list is monotonic, starts at 0, and keeps every layer within [min,max]") {
                REQUIRE(layers.size() % 2 == 0);
                REQUIRE_FALSE(layers.empty());
                REQUIRE(layers.front() == 0.0);

                for (size_t i = 0; i + 1 < layers.size(); i += 2) {
                    const coordf_t lo = layers[i], hi = layers[i + 1];
                    CAPTURE(i);
                    CHECK(hi > lo);                            // positive layer thickness
                    if (i + 2 < layers.size())
                        CHECK(layers[i + 2] == hi);            // layers are contiguous
                    const coordf_t h = hi - lo;
                    CHECK(h >= sp.min_layer_height - EPSILON); // min clamp
                    CHECK(h <= sp.max_layer_height + EPSILON); // max clamp
                    CHECK_THAT(h, WithinRel(sp.layer_height, 1e-6)); // constant 0.2mm profile -> every layer == 0.2
                }

                THEN("the first layer uses the fixed first-layer height") {
                    CHECK_THAT(layers[1] - layers[0], WithinRel(sp.first_object_layer_height, 1e-6));
                }

                THEN("the top reaches the object height") {
                    CHECK_THAT(layers.back(), WithinRel(sp.object_print_z_height(), 1e-6));
                }
            }
        }
    }

    GIVEN("a valid stepped profile touching min and max layer height") {
        SlicingParameters sp = make_params(10.0);
        // Steps of 0.1 (min), 0.4 (max) and 0.2 — all within
        // [min_layer_height, max_layer_height].
        std::vector<coordf_t> profile = { 0.0, 0.2, 3.0, 0.2, 3.0, 0.1, 6.0, 0.1, 6.0, 0.4, 9.0, 0.4, 9.0, 0.2, 10.0, 0.2 };

        WHEN("generating") {
            std::vector<coordf_t> layers = generate_object_layers(sp, profile, false);
            THEN("every layer height stays within [min_layer_height, max_layer_height]") {
                REQUIRE_FALSE(layers.empty());
                for (size_t i = 0; i + 1 < layers.size(); i += 2) {
                    const coordf_t h = layers[i + 1] - layers[i];
                    CHECK(h >= sp.min_layer_height - EPSILON);
                    CHECK(h <= sp.max_layer_height + EPSILON);
                }
            }
        }
    }
}

SCENARIO("Slicing: layer_height_profile_adaptive on a sphere produces a valid varied profile", "[Slicing]") {
    GIVEN("a sphere of radius 10 on z=0..20") {
        SlicingParameters sp = make_params(20.0);
        MeshFixture fixture(make_sphere_mesh());

        WHEN("computing the adaptive profile at quality 0.5") {
            std::vector<double> profile = layer_height_profile_adaptive(sp, *fixture.object, 0.5f);

            THEN("it starts at the first layer, ends at the object height, and every height is in [min,max]") {
                REQUIRE_FALSE(profile.empty());
                REQUIRE(profile.size() % 2 == 0);

                CHECK(profile.front() == 0.0);
                // profile is [z,h,z,h,...]; the top z is the 2nd-to-last element.
                CHECK_THAT(profile[profile.size() - 2], WithinRel(sp.object_print_z_height(), 1e-6));

                double min_h = 1e9, max_h = 0.0;
                for (size_t i = 1; i < profile.size(); i += 2) {
                    CHECK(profile[i] >= sp.min_layer_height - EPSILON);
                    CHECK(profile[i] <= sp.max_layer_height + EPSILON);
                    min_h = std::min(min_h, profile[i]);
                    max_h = std::max(max_h, profile[i]);
                }
                // Golden: the sphere's equator (vertical surface) clamps to max_layer_height,
                // and its poles (horizontal surface) clamp to min_layer_height.
                CHECK_THAT(max_h, WithinRel(sp.max_layer_height, 1e-6));
                CHECK_THAT(min_h, WithinRel(sp.min_layer_height, 1e-6));
                // The varying slope must produce varying layer heights in between.
                CHECK(max_h > min_h);
            }
        }
    }
}

SCENARIO("Slicing: SlicingAdaptive::next_layer_height is monotonic in quality", "[Slicing]") {
    GIVEN("a sphere, at a fixed height in the sloped region") {
        SlicingParameters sp = make_params(20.0);
        MeshFixture fixture(make_sphere_mesh());

        SlicingAdaptive as;
        as.set_slicing_parameters(sp);
        as.prepare(*fixture.object);

        WHEN("computing next_layer_height for quality 0, 0.5, 1") {
            const float z = 15.0f; // sloped region between equator and top pole
            float h[3];
            size_t facet = 0;
            h[0] = as.next_layer_height(z, 0.0f, facet);
            facet = 0;
            h[1] = as.next_layer_height(z, 0.5f, facet);
            facet = 0;
            h[2] = as.next_layer_height(z, 1.0f, facet);

            THEN("a larger quality factor (closer to 1) yields a higher layer height") {
                // quality_factor: 0 = highest print quality (lowest layer height),
                // 1 = lowest print quality (highest layer height).
                CHECK(h[0] <= h[1] + 1e-6f);
                CHECK(h[1] <= h[2] + 1e-6f);
                // And the factor actually has an effect at this sloped height (not clamped).
                CHECK(h[0] < h[2]);
            }
        }
    }
}

SCENARIO("Slicing: next_layer_height avoids the horizontal cliff (frustum top)", "[Slicing]") {
    GIVEN("a frustum with a flat horizontal top at z=10") {
        SlicingParameters sp = make_params(10.0);
        MeshFixture fixture(make_frustum_mesh());

        SlicingAdaptive as;
        as.set_slicing_parameters(sp);
        as.prepare(*fixture.object);

        WHEN("computing next_layer_height just below the top vs mid-height") {
            size_t facet = 0;
            float h_mid  = as.next_layer_height(5.0f, 0.5f, facet);
            facet = 0;
            // 0.2mm below the flat top: the layer would overshoot the horizontal face,
            // so the height is cut to the remaining distance.
            float h_top  = as.next_layer_height(9.8f, 0.5f, facet);

            THEN("the height drops near the horizontal top") {
                CHECK(h_top < h_mid);
            }
        }
    }
}
