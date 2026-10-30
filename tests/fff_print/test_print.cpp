#include <catch2/catch_test_macros.hpp>

#include <cstdio>

#include "libslic3r/libslic3r.h"
#include "libslic3r/Print.hpp"
#include "libslic3r/Layer.hpp"

#include "test_data.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

SCENARIO("PrintObject: Perimeter generation", "[PrintObject]") {
    GIVEN("20mm cube and default config") {
        WHEN("make_perimeters() is called")  {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, { { "sparse_infill_density", 0 } });
			const PrintObject &object = *print.objects().front();
			THEN("100 layers exist in the model") {
                REQUIRE(object.layers().size() == 100);
            }
            THEN("Every layer in region 0 has 1 island of perimeters") {
                for (const Layer *layer : object.layers())
                    REQUIRE(layer->regions().front()->perimeters.entities.size() == 1);
            }
			THEN("Every layer in region 0 has 2 paths in its perimeters list.") {
                for (const Layer *layer : object.layers())
                    REQUIRE(layer->regions().front()->perimeters.items_count() == 2);
            }
        }
    }
}

SCENARIO("Print: Skirt generation", "[Print]") {
    GIVEN("20mm cube and default config") {
        WHEN("Skirts is set to 2 loops")  {
            Slic3r::Print print;
            Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
            	{ "skirt_height", 	1 },
        		{ "skirt_distance", 1 },
                { "skirt_loops",   2 }
            });
            THEN("Skirt Extrusion collection has 2 loops in it") {
                REQUIRE(print.skirt().items_count() == 2);
                REQUIRE(print.skirt().flatten().entities.size() == 2);
            }
        }
    }
}

SCENARIO("Print: Changing number of solid surfaces does not cause all surfaces to become internal.", "[Print]") {
    GIVEN("sliced 20mm cube and config with top_solid_surfaces = 2 and bottom_solid_surfaces = 1") {
        Slic3r::DynamicPrintConfig config = Slic3r::Test::default_print_config();
		config.set_deserialize_strict({
			{ "top_shell_layers",		2 },
			{ "bottom_shell_layers",	1 },
			{ "layer_height",			0.25 }, // get a known number of layers
			{ "initial_layer_print_height", 0.25 }
			});
        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({TestMesh::cube_20x20x20}, print, model, config);
        // Precondition: Ensure that the model has 2 solid top layers (39, 38)
        // and one solid bottom layer (0).
		auto test_is_solid_infill = [&print](size_t obj_id, size_t layer_id) {
		    const Layer &layer = *(print.objects().at(obj_id)->get_layer((int)layer_id));
		    // iterate over all of the regions in the layer
		    for (const LayerRegion *region : layer.regions()) {
		        // for each region, iterate over the fill surfaces
		        for (const Surface &surface : region->fill_surfaces.surfaces)
		            CHECK(surface.is_solid());
		    }
		};
        print.process();
        test_is_solid_infill(0,  0); // should be solid
        test_is_solid_infill(0, 79); // should be solid
        test_is_solid_infill(0, 78); // should be solid
        WHEN("Model is re-sliced with top_solid_layers == 3") {
			config.set_deserialize_strict("top_shell_layers", "3");
			print.apply(model, config);
            print.process();
            THEN("Print object does not have 0 solid bottom layers.") {
                test_is_solid_infill(0, 0);
            }
            AND_THEN("Print object has 3 top solid layers") {
                test_is_solid_infill(0, 79);
                test_is_solid_infill(0, 78);
                test_is_solid_infill(0, 77);
            }
        }
    }
}

SCENARIO("Print: Brim generation", "[Print]") {
    GIVEN("20mm cube and default config, 1mm first layer width") {
        WHEN("Brim is set to 3mm")  {
	        Slic3r::Print print;
	        Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
	        	{ "initial_layer_line_width", 	1 },
                { "brim_type",                     "outer_only" },
	        	{ "brim_width", 					3 }
	        });
            THEN("Brim Extrusion collection has 2 loops in it") {
                size_t total_items = 0;
                for (const auto& pair : print.get_brimMap()) {
                    total_items += pair.second.items_count();
                }
                REQUIRE(total_items == 2);
            }
        }
        WHEN("Brim is set to 6mm")  {
	        Slic3r::Print print;
	        Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
	        	{ "initial_layer_line_width", 	1 },
                { "brim_type",                     "outer_only" },
	        	{ "brim_width", 					6 }
	        });
            THEN("Brim Extrusion collection has 6 loops in it") {
                size_t total_items = 0;
                for (const auto& pair : print.get_brimMap()) {
                    total_items += pair.second.items_count();
                }
                REQUIRE(total_items == 6);
            }
        }
        WHEN("Brim is set to 6mm, extrusion width 0.5mm")  {
	        Slic3r::Print print;
	        Slic3r::Test::init_and_process_print({TestMesh::cube_20x20x20}, print, {
	        	{ "initial_layer_line_width", 	1 },
                { "brim_type",                     "outer_only" },
	        	{ "brim_width", 					6 },
	        	{ "initial_layer_line_width", 	0.5 }
	        });
			print.process();
            THEN("Brim Extrusion collection has 12 loops in it") {
                size_t total_items = 0;
                for (const auto& pair : print.get_brimMap()) {
                    total_items += pair.second.items_count();
                }
                REQUIRE(total_items == 12);
            }
        }
    }
}

SCENARIO("Print: no-sparse-layers prime tower / model clearance at G-code export", "[Print][NoSparse]") {
    GIVEN("A two-extruder print with a prime tower and no-sparse layers enabled") {
        // 两个物理耗材：每耗材数组必须显式设定长度，否则 Print::apply 会把它们
        // 收缩回单耗材（同样的配方见 mixed-filament 测试）。
        // Two physical filaments: the per-extruder arrays must be sized explicitly,
        // otherwise Print::apply clamps them back to a single extruder (see the
        // mixed-filament tests for the same recipe).
        auto make_config = [](double tower_x, double tower_y) {
            Slic3r::DynamicPrintConfig config = Slic3r::Test::default_print_config();
            config.set_num_extruders(2);
            config.set_num_filaments(2);
            config.option<Slic3r::ConfigOptionFloats>("filament_diameter")->values = {1.75, 1.75};
            config.option<Slic3r::ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#00FF00"};
            config.set_deserialize_strict({
                { "enable_prime_tower", true },
                { "wipe_tower_no_sparse_layers", true },
                { "sparse_infill_density", 0 },
                { "wipe_tower_x", tower_x },
                { "wipe_tower_y", tower_y },
            });
            return config;
        };

        Slic3r::Print print;
        Slic3r::Model model;
        Slic3r::Test::init_print({TestMesh::cube_20x20x20, TestMesh::cube_20x20x20}, print, model, make_config(200, 200));
        // 每个物体一个耗材，使每层都有换料、擦料塔确实被打印。region 级耗材选择用
        // wall/solid_infill_filament 选项（本分支没有旧版单一的 "extruder" region 选项）。
        // One filament per object so that every layer switches tools and the tower is
        // printed. The per-region filament choice is the wall/solid-infill filament
        // options (this fork has no single legacy "extruder" region option).
        model.objects[1]->volumes[0]->config.set_key_value("wall_filament", new Slic3r::ConfigOptionInt(2));
        model.objects[1]->volumes[0]->config.set_key_value("solid_infill_filament", new Slic3r::ConfigOptionInt(2));
        // 预热 apply：normalize_fdm_2 在只有单耗材在用时会强制关闭擦料塔，且只会关不会开。
        // 多 apply 一次让 region 带上第二个耗材，之后的 apply 就能保持塔开启。
        // Prime the print regions with the per-volume filament assignment: normalize_fdm_2
        // force-disables the prime tower while only one filament is in use, and it only
        // ever turns the tower off. One extra apply makes the regions carry the second
        // filament so the following applies keep the tower enabled.
        print.apply(model, make_config(200, 200));

        const Slic3r::BoundingBoxf3 obj_bbx = model.objects[0]->instance_bounding_box(0);

        // 按给定世界坐标放置擦料塔后重新 apply 配置并切片。
        // Re-apply the config with the tower placed at the given world position and slice.
        auto slice_with_tower_at = [&model, &print, &make_config](double tower_x, double tower_y) {
            print.apply(model, make_config(tower_x, tower_y));
            print.process();
        };

        WHEN("The tower is placed onto the model") {
            // 切片本身会成功——布局在 G-code 导出时才会被拒绝。
            // Slicing itself succeeds - the layout is rejected at G-code export.
            REQUIRE_NOTHROW(slice_with_tower_at(obj_bbx.min.x(), obj_bbx.min.y()));
            // 碰撞检测只在塔已生成的前提下生效。
            // The tower must have been generated for the clearance check to apply.
            REQUIRE(print.has_wipe_tower());
            REQUIRE(!print.wipe_tower_data().tool_changes.empty());
            THEN("G-code export is rejected with a RuntimeError") {
                REQUIRE_THROWS_AS(print.export_gcode("./no_sparse_collision_test.gcode", nullptr, nullptr), Slic3r::RuntimeError);
            }
        }
        WHEN("The tower overlaps the model in X with only a 10 mm Y gap") {
            REQUIRE_NOTHROW(slice_with_tower_at(obj_bbx.min.x(), obj_bbx.max.y() + 10.0));
            THEN("G-code export is rejected with a RuntimeError") {
                REQUIRE_THROWS_AS(print.export_gcode("./no_sparse_collision_test.gcode", nullptr, nullptr), Slic3r::RuntimeError);
            }
        }
        WHEN("The tower sits behind the model with a 100 mm Y gap") {
            // 完整导出路径需要裸测试 Print 不具备的 GUI/CLI 上下文，因此这里只断言切片：
            // 碰撞检测通过、切片完整跑完、布局未被拒绝。
            // The full export path needs GUI/CLI context that a bare test Print does
            // not have, so only the slice is asserted here: the clearance check passes
            // and slicing runs to completion without the layout being rejected.
            THEN("Slicing succeeds and the layout is not rejected") {
                REQUIRE_NOTHROW(slice_with_tower_at(obj_bbx.min.x(), obj_bbx.max.y() + 100.0));
                REQUIRE(!print.wipe_tower_data().tool_changes.empty());
            }
        }
    }
}

SCENARIO("Print: wall-gap-off toolchange travels to the tower before lowering Z", "[Print][WipeTower]") {
    GIVEN("A two-extruder print with a prime tower") {
        // 复用上方无稀疏层场景的双耗材配方；塔远离物体，避免碰撞检测拒绝该布局。
        // Same two-filament recipe as the no-sparse scenario above; the tower is kept
        // away from the objects so the clearance check does not reject the layout.
        auto make_config = [](bool wall_gap) {
            Slic3r::DynamicPrintConfig config = Slic3r::Test::default_print_config();
            config.set_num_extruders(2);
            config.set_num_filaments(2);
            config.option<Slic3r::ConfigOptionFloats>("filament_diameter")->values = {1.75, 1.75};
            config.option<Slic3r::ConfigOptionStrings>("filament_colour")->values = {"#FF0000", "#00FF00"};
            config.set_deserialize_strict({
                { "enable_prime_tower", true },
                { "wipe_tower_wall_gap", wall_gap },
                { "sparse_infill_density", 0 },
                { "wipe_tower_x", 200.0 },
                { "wipe_tower_y", 200.0 },
                { "gcode_comments", true },
                { "machine_start_gcode", "" },
            });
            return config;
        };

        Slic3r::Print print;
        // 该标志只由 GUI/CLI 赋值；此处按非 BBL 厂商机器设默认值，使换料 TCR 走
        // append_tcr2（包含关闭缺口时"先移动后降高"的修复）。
        // The flag is only assigned by the GUI/CLI; default it like a non-BBL vendor
        // machine so the toolchange TCRs go through append_tcr2, which carries the
        // gap-off travel-before-lowering fix.
        print.is_BBL_printer() = false;
        Slic3r::Model model;
        Slic3r::Test::init_print({TestMesh::cube_20x20x20, TestMesh::cube_20x20x20}, print, model, make_config(false));
        model.objects[1]->volumes[0]->config.set_key_value("wall_filament", new Slic3r::ConfigOptionInt(2));
        model.objects[1]->volumes[0]->config.set_key_value("solid_infill_filament", new Slic3r::ConfigOptionInt(2));
        // 预热 apply：normalize_fdm_2 在只有单耗材在用时会强制关闭擦料塔，而 region 重建
        // 发生在这条检查之后——第一次 apply 让 region 带上第二个耗材，第二次 apply
        // 才能从配置差异中把塔重新启用。
        // Priming applies: normalize_fdm_2 force-disables the prime tower while only
        // one filament is in use, and the region rebuild happens after that check, so
        // the first apply rebuilds the regions with the second filament and the second
        // apply re-enables the tower from the config diff.
        print.apply(model, make_config(false));
        print.apply(model, make_config(false));
        REQUIRE(print.has_wipe_tower());

        WHEN("G-code is generated with the wall gap off") {
            std::string gcode = Slic3r::Test::gcode(print);
            THEN("The nozzle travels to the tower before restoring the layer Z") {
                const size_t toolchange_pos = gcode.find("CP TOOLCHANGE START");
                const size_t travel_pos     = gcode.find("Travel to wipe tower");
                const size_t restore_pos    = gcode.find("Force restore layer Z");
                const size_t wipe_pos       = gcode.find("CP TOOLCHANGE WIPE");
                REQUIRE(toolchange_pos != std::string::npos);
                REQUIRE(travel_pos != std::string::npos);
                REQUIRE(restore_pos != std::string::npos);
                REQUIRE(wipe_pos != std::string::npos);
                // The direct travel to the tower must happen after the head change
                // begins and before Z is lowered back to the layer height.
                REQUIRE(toolchange_pos < travel_pos);
                REQUIRE(travel_pos < restore_pos);
                REQUIRE(restore_pos < wipe_pos);
            }
        }
        WHEN("G-code is generated with the wall gap on") {
            print.apply(model, make_config(true));
            std::string gcode = Slic3r::Test::gcode(print);
            THEN("The direct travel is not emitted (the detour path owns the moves)") {
                REQUIRE(gcode.find("Travel to wipe tower") == std::string::npos);
            }
        }
    }
}
