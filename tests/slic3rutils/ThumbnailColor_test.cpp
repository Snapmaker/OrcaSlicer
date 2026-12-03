#include <catch2/catch_test_macros.hpp>

#include "libslic3r/GCode/Thumbnails.hpp"
#include "slic3r/GUI/3DScene.hpp"

#include <string>
#include <vector>

using namespace Slic3r;

TEST_CASE("Thumbnail black floor: default keeps 0.2, G-code thumbnail lifts to 0.4", "[Thumbnails]")
{
    const ColorRGBA black{0.f, 0.f, 0.f, 1.f};

    // Default path (plate/no-light thumbnails, record_edge_pixels_data) is unchanged.
    CHECK(adjust_color_for_rendering(black) == ColorRGBA(FULL_BLACK_THRESHOLD, FULL_BLACK_THRESHOLD, FULL_BLACK_THRESHOLD, 1.f));
    CHECK(FULL_BLACK_THRESHOLD == 0.2f);

    // G-code thumbnail floor: 0.4 * 255 = 102, the grey the printer screen can show.
    const ColorRGBA lifted = adjust_color_for_rendering(black, GCODE_THUMBNAIL_BLACK_FLOOR);
    CHECK(lifted == ColorRGBA(0.4f, 0.4f, 0.4f, 1.f));
    CHECK(static_cast<int>(lifted.r() * 255.f + 0.5f) == 102);

    // Dark grey under the floor is lifted too (documented side effect); colours above it are untouched.
    CHECK(adjust_color_for_rendering(ColorRGBA(0.3f, 0.3f, 0.3f, 1.f), GCODE_THUMBNAIL_BLACK_FLOOR) == lifted);
    const ColorRGBA red{0.8f, 0.1f, 0.1f, 1.f};
    CHECK(adjust_color_for_rendering(red, GCODE_THUMBNAIL_BLACK_FLOOR) == red);

    // Transparent material keeps its own rule on both paths.
    CHECK(adjust_color_for_rendering(ColorRGBA(0.f, 0.f, 0.f, 0.f), GCODE_THUMBNAIL_BLACK_FLOOR) ==
          adjust_color_for_rendering(ColorRGBA(0.f, 0.f, 0.f, 0.f)));
}

TEST_CASE("Only the G-code export asks for the G-code thumbnail", "[Thumbnails]")
{
    ThumbnailsParams plain{{Vec2d(300, 300)}, true, true, true, true, 0};
    CHECK_FALSE(plain.gcode_thumbnail);

    std::vector<ThumbnailsParams> seen;
    ThumbnailsGeneratorCallback cb = [&seen](const ThumbnailsParams &p) {
        seen.push_back(p);
        return ThumbnailsList{};
    };
    const GCodeThumbnails::GCodeThumbnailDefinitionsList list{{GCodeThumbnailsFormat::PNG, Vec2d(300, 300)},
                                             {GCodeThumbnailsFormat::PNG, Vec2d(96, 96)}};
    GCodeThumbnails::export_thumbnails_to_file(cb, 2, list, [](const char *) {}, [] {});

    REQUIRE(seen.size() == 2);
    for (const ThumbnailsParams &p : seen) {
        CHECK(p.gcode_thumbnail);
        CHECK(p.plate_id == 2);
    }
}
