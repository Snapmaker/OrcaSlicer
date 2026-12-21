#include <catch2/catch_test_macros.hpp>

#include "libslic3r/GCode/Thumbnails.hpp"

#include <vector>

using namespace Slic3r;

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
