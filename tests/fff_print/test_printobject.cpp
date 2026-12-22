#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <utility>
#include <vector>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_data.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

SCENARIO("PrintObject: object layer heights", "[PrintObject]") {
    GIVEN("20mm cube and default initial config, initial layer height of 2mm") {
        WHEN("generate_object_layers() is called for 2mm layer heights and nozzle diameter of 3mm") {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
                { "initial_layer_print_height", 2 },
				{ "layer_height", 		2 },
	            { "nozzle_diameter", 	3 }
	        });
            ConstLayerPtrsAdaptor layers = print.objects().front()->layers();
            THEN("The output vector has 10 entries") {
                REQUIRE(layers.size() == 10);
            }
            AND_THEN("Each layer is approximately 2mm above the previous Z") {
                coordf_t last = 0.0;
                for (size_t i = 0; i < layers.size(); ++ i) {
                    REQUIRE_THAT((layers[i]->print_z - last), WithinRel(2.0, 0.001));
                    last = layers[i]->print_z;
                }
            }
        }
        WHEN("generate_object_layers() is called for 10mm layer heights and nozzle diameter of 11mm") {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
                { "initial_layer_print_height", 2 },
				{ "layer_height", 		10 },
	            { "nozzle_diameter", 	11 }
	        });
            ConstLayerPtrsAdaptor layers = print.objects().front()->layers();
			THEN("The output vector has 3 entries") {
                REQUIRE(layers.size() == 3);
            }
            AND_THEN("Layer 0 is at 2mm") {
                REQUIRE_THAT(layers.front()->print_z, WithinRel(2.0, 0.001));
            }
            AND_THEN("Layer 1 is at 12mm") {
                REQUIRE_THAT(layers[1]->print_z, WithinRel(12.0, 0.001));
            }
        }
        WHEN("generate_object_layers() is called for 15mm layer heights and nozzle diameter of 16mm") {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
                { "initial_layer_print_height", 2 },
				{ "layer_height", 		15 },
	            { "nozzle_diameter", 	16 }
	        });
            ConstLayerPtrsAdaptor layers = print.objects().front()->layers();
			THEN("The output vector has 2 entries") {
                REQUIRE(layers.size() == 2);
            }
            AND_THEN("Layer 0 is at 2mm") {
                REQUIRE_THAT(layers[0]->print_z, WithinRel(2.0, 0.001));
            }
            AND_THEN("Layer 1 is at 17mm") {
                REQUIRE_THAT(layers[1]->print_z, WithinRel(17.0, 0.001));
            }
        }
#if 0
        WHEN("generate_object_layers() is called for 15mm layer heights and nozzle diameter of 5mm") {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
                { "initial_layer_print_height", 2 },
				{ "layer_height", 		15 },
	            { "nozzle_diameter", 	5 }
	        });
			const std::vector<Slic3r::Layer*> &layers = print.objects().front()->layers();
			THEN("The layer height is limited to 5mm.") {
                CHECK(layers.size() == 5);
                coordf_t last = 2.0;
                for (size_t i = 1; i < layers.size(); i++) {
                    REQUIRE_THAT((layers[i]->print_z - last), WithinRel(5.0, 0.001));
                    last = layers[i]->print_z;
                }
            }
        }
#endif
    }
}

SCENARIO("PrintObject: disjoint volumes are attributed to separate regions", "[PrintObject]") {
    GIVEN("a model with two disjoint cubes on different extruders") {
        // 2 filaments -> 2 extruders -> 2 print regions. num_extruders comes from
        // filament_diameter.size(); the default has a single entry, which would
        // clamp every extruder to 1.
        DynamicPrintConfig config = default_print_config();
        config.option<ConfigOptionFloats>("filament_diameter")->values = {1.75, 1.75};
        config.option<ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#00FF00"};
        config.option<ConfigOptionFloats>("nozzle_diameter")->values = {0.4, 0.4};

        Slic3r::Model model;
        ModelObject *object = model.add_object();
        ModelVolume *v0 = object->add_volume(make_cube(20, 20, 20)); // 400 mm^2
        TriangleMesh v1_mesh = make_cube(10, 10, 20);                // 100 mm^2
        v1_mesh.translate(30.0, 0.0, 0.0);                           // move apart from v0
        ModelVolume *v1 = object->add_volume(std::move(v1_mesh));
        v0->config.set("extruder", 1);
        v1->config.set("extruder", 2);
        object->add_instance();

        Slic3r::Print print;
        print.set_status_silent();
        print.apply(model, config);

        WHEN("sliced through the public slice()") {
            print.get_object(0)->slice();

            THEN("each volume lands in its own region") {
                REQUIRE_FALSE(print.get_object(0)->layers().empty());   // guard against empty layers
                const Layer *layer = print.get_object(0)->layers()[print.get_object(0)->layers().size() / 2];
                REQUIRE(layer->region_count() == 2);

                auto region_area_mm2 = [](const LayerRegion *region) {
                    double a = 0;
                    for (const Surface &s : region->slices.surfaces)
                        a += s.expolygon.area();
                    return a * SCALING_FACTOR * SCALING_FACTOR;
                };
                // Region ids follow the volume list order: v0 (20x20) -> region 0,
                // v1 (10x10) -> region 1.
                REQUIRE(layer->get_region(0)->slices.surfaces.size() == 1);
                REQUIRE(layer->get_region(1)->slices.surfaces.size() == 1);
                REQUIRE_THAT(region_area_mm2(layer->get_region(0)), WithinRel(400.0, 1e-6));
                REQUIRE_THAT(region_area_mm2(layer->get_region(1)), WithinRel(100.0, 1e-6));
            }
        }
    }
}
