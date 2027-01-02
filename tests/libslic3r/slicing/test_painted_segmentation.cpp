#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/EdgeGrid.hpp"
#include "libslic3r/Slicing/PaintedOutlineContacts.hpp"

using namespace Slic3r;

TEST_CASE("Paint projection keeps nearly touching holes from crossing", "[PaintSegmentation][Voronoi]")
{
    const Polygon outline{{-1000000, -1000000}, {1000000, -1000000}, {1000000, 1000000}, {-1000000, 1000000}};
    // The tip of the first hole crosses the second hole by less than one coordinate unit.
    const Polygon first{{-34843, 156413}, {0, 0}, {-13193, -62389}};
    Polygon       second{{373, -3394}, {-16477, 149926}, {173863, 145156}};
    const bool    separated = GENERATE(false, true);
    if (separated)
        second.translate(10000, 0);

    ExPolygons outlines{ExPolygon(outline)};
    outlines.front().holes          = {first, second};
    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    CHECK(stats.exact);
    // Only the crossing pair needs a change, holes that stay apart are returned as they came.
    CHECK(stats.modified() != separated);
    REQUIRE_FALSE(has_inexact_outline_contacts(outlines));
    EdgeGrid::Grid grid;
    grid.set_bbox(get_extents(outlines));
    grid.create(outlines, scaled<coord_t>(10.));
    REQUIRE_FALSE(grid.has_intersecting_edges());
    REQUIRE(outlines.size() == 1);
    CHECK(outlines.front().contains(Point(-500000, -500000)));
    CHECK_FALSE(outlines.front().contains(Point(-16000, 30000)));
    CHECK_FALSE(outlines.front().contains(Point(70000, 100000)));
    if (separated)
        CHECK((outlines.front().holes == Polygons{first, second}));
}
