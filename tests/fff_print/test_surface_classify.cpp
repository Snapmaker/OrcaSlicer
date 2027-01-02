#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Print.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_data.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

// Surface classification (SurfaceType on fill_surfaces) tests.
//
// Gotcha: only the topmost layer is stTop; the layers below are solid shells
// (stInternalSolid / stInternalBridge), with a mixed transition layer between
// the shell and the sparse infill.
//
// cube_config pins top/bottom_shell_thickness = 0 so *_shell_layers alone decides
// the count; the default 0.6mm would otherwise mask top_shell_layers.

namespace {

// Number of layers of the first print object.
size_t layer_count(const Slic3r::Print &print)
{
    return print.objects().front()->layers().size();
}

// Layer index counting from the top: offset 0 = topmost, 1 = second from top, ...
// The top shell structure (top / solid / bridge / transition) is anchored to the
// top and its extent is fixed by top_shell_layers, so top-relative indices stay
// correct when the total layer count changes (e.g. a different layer height).
size_t layer_from_top(const Slic3r::Print &print, size_t offset)
{
    REQUIRE(offset < layer_count(print));   // offset must address a real layer from the top
    return layer_count(print) - 1 - offset;
}

// Asserts every fill_surface at layer_id has exactly `type`, and the layer is
// non-empty. `saw_any` guards against an empty layer passing the "all of nothing"
// check vacuously. Only valid for uniform (single-type) layers.
void require_uniform_surface_type(const Slic3r::Print &print, size_t layer_id, Slic3r::SurfaceType type)
{
    REQUIRE(layer_id < layer_count(print));   // guard against an out-of-bounds / underflowed index
    const Slic3r::Layer &layer = *print.objects().front()->get_layer(static_cast<int>(layer_id));
    bool saw_any = false;
    for (const Slic3r::LayerRegion *region : layer.regions()) {
        for (const Slic3r::Surface &surface : region->fill_surfaces.surfaces) {
            saw_any = true;
            CHECK(surface.surface_type == type);
        }
    }
    REQUIRE(saw_any);
}

// Asserts the layer is composed of exactly the two types a/b (the transition-layer
// shape): every surface is one of {a, b}, and both appear at least once.
void require_mixed_two_types(const Slic3r::Print &print, size_t layer_id, Slic3r::SurfaceType a, Slic3r::SurfaceType b)
{
    REQUIRE(layer_id < layer_count(print));   // guard against an out-of-bounds / underflowed index
    const Slic3r::Layer &layer = *print.objects().front()->get_layer(static_cast<int>(layer_id));
    bool saw_any = false, has_a = false, has_b = false, only_ab = true;
    for (const Slic3r::LayerRegion *region : layer.regions()) {
        for (const Slic3r::Surface &surface : region->fill_surfaces.surfaces) {
            saw_any = true;
            if (surface.surface_type == a)      has_a = true;
            else if (surface.surface_type == b) has_b = true;
            else                                only_ab = false;
        }
    }
    REQUIRE(saw_any);
    CHECK(has_a);
    CHECK(has_b);
    CHECK(only_ab);
}

// Per-layer sorted list of surface_type ints, used to compare a re-slice against a
// fresh slice. Sorting within a layer removes surface-ordering differences.
std::vector<std::vector<int>> surface_signature(const Slic3r::Print &print)
{
    std::vector<std::vector<int>> sig;
    sig.reserve(print.objects().front()->layers().size());
    for (size_t lid = 0; lid < print.objects().front()->layers().size(); ++lid) {
        const Slic3r::Layer &layer = *print.objects().front()->get_layer(static_cast<int>(lid));
        std::vector<int> types;
        for (const Slic3r::LayerRegion *region : layer.regions())
            for (const Slic3r::Surface &surface : region->fill_surfaces.surfaces)
                types.push_back(static_cast<int>(surface.surface_type));
        std::sort(types.begin(), types.end());
        sig.emplace_back(std::move(types));
    }
    return sig;
}

// Base config: 20mm cube at 0.25mm -> 80 layers.
// layer_height == initial_layer_print_height keeps the first layer from shifting
// the count; top/bottom_shell_thickness are pinned to 0.
DynamicPrintConfig cube_config(int top_shell_layers, int bottom_shell_layers, int sparse_infill_density)
{
    DynamicPrintConfig config = Slic3r::Test::default_print_config();
    config.set_deserialize_strict({
        { "layer_height",               0.25 },
        { "initial_layer_print_height", 0.25 },
        { "top_shell_layers",           top_shell_layers },
        { "bottom_shell_layers",        bottom_shell_layers },
        { "top_shell_thickness",        0.0 }, // pin: exclude the default 0.6mm from the layer count
        { "bottom_shell_thickness",     0.0 },
        { "sparse_infill_density",      sparse_infill_density }
    });
    return config;
}

} // namespace

SCENARIO("Print: Cube surface classification is deterministic (golden)", "[SurfaceClassify]") {
    GIVEN("a 20mm cube at 0.25mm layers, 3 top / 1 bottom solid layers, 15% sparse infill") {
        Slic3r::DynamicPrintConfig config = cube_config(3, 1, 15);
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print, model, config);

        print.process();

        THEN("the first layer is entirely bottom") {
            require_uniform_surface_type(print, 0, stBottom);
        }
        THEN("the topmost layer is top, the two solid shells below are solid infill / bridge") {
            // Observed (from top): stTop, stInternalSolid, stInternalBridge.
            // The solid shells come from discover_vertical_shells() (the default
            // ensure_vertical_shell_thickness=evstAll makes discover_horizontal_shells()
            // skip); bridge_over_infill() turns the shell just above the sparse infill
            // into stInternalBridge.
            require_uniform_surface_type(print, layer_from_top(print, 0), stTop);
            require_uniform_surface_type(print, layer_from_top(print, 1), stInternalSolid);
            require_uniform_surface_type(print, layer_from_top(print, 2), stInternalBridge);
        }
        THEN("deep middle layers are entirely internal (avoiding the transition layer)") {
            // Avoid the mixed transition layer just below the shell.
            require_uniform_surface_type(print, 1, stInternal);
            require_uniform_surface_type(print, layer_count(print) / 2, stInternal);
        }
        THEN("the transition layer is mixed (internal + internal-solid)") {
            // Observed: the layer just below the bridge holds stInternal (center) +
            // stInternalSolid (perimeter ring). bridge_over_infill()'s additional-ensuring
            // reinforces the near-perimeter area of the layer below the bridge; the center stays sparse.
            require_mixed_two_types(print, layer_from_top(print, 3), stInternal, stInternalSolid);
        }
    }
}

SCENARIO("Print: 100% infill turns internal into solid (golden)", "[SurfaceClassify]") {
    GIVEN("a cube with sparse_infill_density = 100") {
        // density==100 makes prepare_fill_surfaces() upgrade stInternal to stInternalSolid.
        // No stInternalBridge: without sparse infill, bridge_over_infill()'s trigger
        // (stInternal below a solid layer) never fires.
        Slic3r::DynamicPrintConfig config = cube_config(3, 1, 100);
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print, model, config);
        print.process();

        THEN("the middle layer is internal-solid") {
            require_uniform_surface_type(print, layer_count(print) / 2, stInternalSolid);
        }
        THEN("the whole interior is solid, and there is no bridge over infill") {
            // At 100% density the shell layers below the top are also stInternalSolid.
            require_uniform_surface_type(print, layer_from_top(print, 1), stInternalSolid);
            require_uniform_surface_type(print, layer_from_top(print, 2), stInternalSolid);
        }
        THEN("bottom/top layers keep their external type") {
            require_uniform_surface_type(print, 0, stBottom);
            require_uniform_surface_type(print, layer_from_top(print, 0), stTop);
        }
    }
}

SCENARIO("Print: zero solid layers downgrade top/bottom to internal (golden)", "[SurfaceClassify]") {
    GIVEN("a cube with top_shell_layers = 0 and bottom_shell_layers = 0") {
        // shell_layers==0 makes prepare_fill_surfaces() downgrade stTop/stBottom to
        // stInternal. The first layer is downgraded too (not forced solid).
        Slic3r::DynamicPrintConfig config = cube_config(0, 0, 15);
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print, model, config);
        print.process();

        THEN("the top layer is internal") {
            require_uniform_surface_type(print, layer_from_top(print, 0), stInternal);
        }
        THEN("the first layer is internal (not forced solid)") {
            require_uniform_surface_type(print, 0, stInternal);
        }
    }
}

SCENARIO("Print: a single-layer slab is entirely bottom (bottom wins over top)", "[SurfaceClassify]") {
    GIVEN("a 20x20x0.25 slab that slices to a single layer") {
        // Where top and bottom overlap, bottom wins (crack handling removes the top).
        // A 0.25mm slab (= layer_height) slices to exactly one layer, entirely stBottom.
        Slic3r::DynamicPrintConfig config = cube_config(3, 1, 15);
        Slic3r::Print print;
        Slic3r::Model model;
        TriangleMesh thin_slab = Slic3r::make_cube(20, 20, 0.25);
        Slic3r::Test::init_print({ thin_slab }, print, model, config);
        print.process();

        THEN("exactly one layer exists") {
            REQUIRE(layer_count(print) == 1);
        }
        THEN("the single layer is entirely bottom") {
            require_uniform_surface_type(print, 0, stBottom);
        }
    }
}

SCENARIO("Print: re-slicing after changing top_shell_layers reclassifies surfaces (golden)", "[SurfaceClassify]") {
    GIVEN("a cube sliced with 2 top / 1 bottom solid layers") {
        Slic3r::DynamicPrintConfig config = cube_config(2, 1, 15);
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print, model, config);

        print.process();

        // Precondition (top_shell_layers=2): top=stTop, next=stInternalBridge, bottom=stBottom.
        THEN("precondition: one top solid shell (bridge) and bottom") {
            require_uniform_surface_type(print, 0, stBottom);
            require_uniform_surface_type(print, layer_from_top(print, 0), stTop);
            require_uniform_surface_type(print, layer_from_top(print, 1), stInternalBridge);
        }

        WHEN("re-sliced with top_shell_layers == 3") {
            // top_shell_layers maps to posSlice in the object-level invalidation
            // whitelist, so slice() re-runs and clears the layers (m_typed_slices is
            // reset to false); the surfaces are re-classified from scratch rather than
            // through the typed-slice restore path.
            config.set_deserialize_strict("top_shell_layers", "3");
            print.apply(model, config);
            print.process();

            THEN("the solid shell grows down by one layer") {
                // Observed: the shell shifts down one layer:
                //   second-from-top stInternalBridge -> stInternalSolid
                //   third-from-top (was mixed/internal) -> stInternalBridge
                require_uniform_surface_type(print, layer_from_top(print, 0), stTop);
                require_uniform_surface_type(print, layer_from_top(print, 1), stInternalSolid);
                require_uniform_surface_type(print, layer_from_top(print, 2), stInternalBridge);
            }
            AND_THEN("bottom and deep middle are unchanged") {
                require_uniform_surface_type(print, 0, stBottom);
                require_uniform_surface_type(print, layer_count(print) / 2, stInternal);
            }
        }
    }
}

SCENARIO("Print: re-slicing after changing bottom_shell_layers reclassifies surfaces (golden)", "[SurfaceClassify]") {
    GIVEN("a cube sliced with 1 bottom solid layer") {
        Slic3r::DynamicPrintConfig config = cube_config(3, 1, 15);
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print, model, config);

        print.process();

        // Precondition (bottom_shell_layers=1): layer 0=stBottom, layer 1=stInternal.
        THEN("precondition: one bottom layer, next is internal") {
            require_uniform_surface_type(print, 0, stBottom);
            require_uniform_surface_type(print, 1, stInternal);
        }

        WHEN("re-sliced with bottom_shell_layers == 2") {
            config.set_deserialize_strict("bottom_shell_layers", "2");
            print.apply(model, config);
            print.process();

            THEN("a second bottom solid layer is added") {
                // Observed: layer 1 stInternal -> stInternalSolid.
                require_uniform_surface_type(print, 0, stBottom);
                require_uniform_surface_type(print, 1, stInternalSolid);
            }
            AND_THEN("top and deep middle are unchanged") {
                require_uniform_surface_type(print, layer_from_top(print, 0), stTop);
                require_uniform_surface_type(print, layer_count(print) / 2, stInternal);
            }
        }
    }
}

SCENARIO("Print: re-slice equals a fresh slice (golden)", "[SurfaceClassify]") {
    GIVEN("a cube re-sliced 2 -> 3 top solid layers versus a fresh slice with 3") {
        // Print A: re-slice path (config 2 -> apply 3 -> process).
        Slic3r::DynamicPrintConfig config_a = cube_config(2, 1, 15);
        Slic3r::Print print_a; Slic3r::Model model_a;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print_a, model_a, config_a);
        print_a.process();
        config_a.set_deserialize_strict("top_shell_layers", "3");
        print_a.apply(model_a, config_a);
        print_a.process();

        // Print B: fresh slice with config 3 directly.
        Slic3r::DynamicPrintConfig config_b = cube_config(3, 1, 15);
        Slic3r::Print print_b; Slic3r::Model model_b;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print_b, model_b, config_b);
        print_b.process();

        THEN("per-layer surface-type signatures are identical") {
            // Re-slicing must reproduce the same classification as slicing the new
            // config from scratch; any stale state would make the two signatures
            // diverge and be caught by ==.
            REQUIRE(surface_signature(print_a) == surface_signature(print_b));
        }
    }
}

SCENARIO("Print: re-slicing via extra_solid_infills exercises the typed-slice restore path (golden)", "[SurfaceClassify]") {
    GIVEN("a cube re-sliced with extra_solid_infills adding a solid layer") {
        // extra_solid_infills invalidates posPrepareInfill only (not posSlice/posPerimeters),
        // so slice() does not re-run and prepare_infill() enters the m_typed_slices restore
        // branch (GH #7442). It also changes the classification, making the re-run observable.

        // Print A: slice with the default config, then re-slice after setting extra_solid_infills.
        Slic3r::DynamicPrintConfig config_a = cube_config(3, 1, 15);
        Slic3r::Print print_a; Slic3r::Model model_a;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print_a, model_a, config_a);
        print_a.process();   // slices are now typed (m_typed_slices = true)

        // Pattern layer ids are 1-based (+1 from the 0-based middle layer).
        size_t mid = print_a.objects().front()->layers().size() / 2;
        std::string pattern = std::to_string(mid + 1);
        config_a.set_deserialize_strict("extra_solid_infills", pattern);
        print_a.apply(model_a, config_a);   // invalidates posPrepareInfill only
        print_a.process();                  // re-runs prepare_infill, entering the restore branch

        // Print B: fresh slice with the same extra_solid_infills.
        Slic3r::DynamicPrintConfig config_b = cube_config(3, 1, 15);
        config_b.set_deserialize_strict("extra_solid_infills", pattern);
        Slic3r::Print print_b; Slic3r::Model model_b;
        Slic3r::Test::init_print({ TestMesh::cube_20x20x20 }, print_b, model_b, config_b);
        print_b.process();

        THEN("the middle layer turns from sparse into a bridge (the re-run happened)") {
            // extra_solid_infills marks it stInternalSolid; bridge_over_infill then turns the
            // solid-over-sparse layer into stInternalBridge.
            require_uniform_surface_type(print_a, mid, stInternalBridge);
        }
        THEN("the re-slice classification matches a fresh slice (the restore branch is correct)") {
            // A broken restore would misclassify and make the signatures diverge.
            REQUIRE(surface_signature(print_a) == surface_signature(print_b));
        }
    }
}
