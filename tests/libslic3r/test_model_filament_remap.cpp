#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/ModelFilamentRemap.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <cmath>
#include <map>
#include <set>

using namespace Slic3r;

namespace {

constexpr int   SOURCE_FILAMENTS = 6;
constexpr int   TARGET_FILAMENTS = 4;
constexpr float FACET_SPACING    = 10.f;

// SOURCE_FILAMENTS disjoint triangles; facet k starts at x = k * FACET_SPACING,
// so a facet can be identified from any of its vertices.
TriangleMesh make_strip()
{
    indexed_triangle_set its;
    for (int k = 0; k < SOURCE_FILAMENTS; ++k) {
        const float x  = float(k) * FACET_SPACING;
        const int   v0 = int(its.vertices.size());
        its.vertices.emplace_back(x, 0.f, 0.f);
        its.vertices.emplace_back(x + 1.f, 0.f, 0.f);
        its.vertices.emplace_back(x, 1.f, 0.f);
        its.indices.emplace_back(v0, v0 + 1, v0 + 2);
    }
    return TriangleMesh(its);
}

// Source facet indices painted with `filament` on `vol`.
std::set<int> facets_painted_with(const ModelVolume& vol, int filament)
{
    const indexed_triangle_set its = vol.mmu_segmentation_facets.get_facets_strict(vol, EnforcerBlockerType(filament));
    std::set<int> facets;
    for (const auto& tri : its.indices)
        facets.insert(int(std::lround(its.vertices[tri[0]].x() / FACET_SPACING)));
    return facets;
}

} // namespace

TEST_CASE("Filament remap moves painted facets to their new slots", "[Model][MMUPaint][FilamentRemap]")
{
    Model        model;
    ModelObject* obj = model.add_object();
    ModelVolume* vol = obj->add_volume(make_strip(), false);

    // Facet k is painted with filament k + 1, so the source uses filaments 1..6.
    {
        TriangleSelector selector(vol->mesh());
        for (int k = 0; k < SOURCE_FILAMENTS; ++k)
            selector.set_facet(k, EnforcerBlockerType(k + 1));
        vol->mmu_segmentation_facets.set(selector);
    }
    for (int f = 1; f <= SOURCE_FILAMENTS; ++f)
        REQUIRE(facets_painted_with(*vol, f) == std::set<int>{f - 1});

    obj->config.set("extruder", 3);
    vol->config.set("extruder", 6);
    vol->config.set("wall_filament", 5);
    ModelConfig& range_cfg = obj->layer_config_ranges[{0., 1.}];
    range_cfg.set("extruder", 4);
    range_cfg.set("support_filament", 0);

    // Four of six filaments kept, as the U1 export dialog would map them;
    // filaments 1 and 4 are excluded and fall back to slot 1.
    const std::map<int, int> remap = {{2, 1}, {3, 2}, {5, 3}, {6, 4}};
    remap_model_filament_ids(model, remap, TARGET_FILAMENTS);

    SECTION("painted facets")
    {
        CHECK(facets_painted_with(*vol, 1) == std::set<int>{0, 1, 3});
        CHECK(facets_painted_with(*vol, 2) == std::set<int>{2});
        CHECK(facets_painted_with(*vol, 3) == std::set<int>{4});
        CHECK(facets_painted_with(*vol, 4) == std::set<int>{5});
        for (int f = TARGET_FILAMENTS + 1; f <= SOURCE_FILAMENTS; ++f)
            CHECK(facets_painted_with(*vol, f).empty());
    }

    SECTION("object, volume and layer range assignments")
    {
        CHECK(obj->config.opt_int("extruder") == 2);
        CHECK(vol->config.opt_int("extruder") == 4);
        CHECK(vol->config.opt_int("wall_filament") == 3);
        CHECK(range_cfg.opt_int("extruder") == 1);
        CHECK(range_cfg.opt_int("support_filament") == 0); // 0 = inherit, kept
    }
}

TEST_CASE("Filament remap keeps ids that are already in place", "[Model][FilamentRemap]")
{
    const std::map<int, int> remap = {{1, 1}, {2, 3}};
    CHECK(remap_filament_id(remap, 0) == 0);
    CHECK(remap_filament_id(remap, 1) == 1);
    CHECK(remap_filament_id(remap, 2) == 3);
    CHECK(remap_filament_id(remap, 7) == 1); // excluded -> slot 1
}
