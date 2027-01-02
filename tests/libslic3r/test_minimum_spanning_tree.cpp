#include <catch2/catch_test_macros.hpp>

#include "libslic3r/MinimumSpanningTree.hpp"

#include <algorithm>
#include <vector>

using namespace Slic3r;

TEST_CASE("Tree support resolves equal Prim distances by coordinates", "[MinimumSpanningTree][TreeSupport]")
{
    // A square has two equally short ways to attach its far corner.
    // Keep the root fixed and vary both the candidate order and the plate position.
    for (const Point& root : {Point(0, 0), Point::new_scale(5, 3)}) {
        const Point north  = root + Point::new_scale(0, 3);
        const Point east   = root + Point::new_scale(3, 0);
        const Point corner = root + Point::new_scale(3, 3);
        std::vector<Point> points{root, north, east, corner};
        do {
            const MinimumSpanningTree tree(points);
            CHECK(tree.adjacent_nodes(root) == std::vector<Point>{north, east});
            CHECK(tree.adjacent_nodes(corner) == std::vector<Point>{north});
        } while (std::next_permutation(points.begin() + 1, points.end()));
    }
}

TEST_CASE("Prim prefers a shorter distance over coordinate order", "[MinimumSpanningTree]")
{
    const Point root(0, 0);
    const Point farther = Point::new_scale(0, 3);
    const Point closer  = Point::new_scale(1, 1);
    const MinimumSpanningTree tree({root, farther, closer});
    CHECK(tree.adjacent_nodes(root) == std::vector<Point>{closer});
    CHECK(tree.adjacent_nodes(farther) == std::vector<Point>{closer});
}

TEST_CASE("Prim handles groups with fewer than two points", "[MinimumSpanningTree]")
{
    const MinimumSpanningTree empty(std::vector<Point>{});
    CHECK(empty.vertices().empty());
    CHECK(empty.leaves().empty());

    const Point               point = Point::new_scale(-1, 2);
    const MinimumSpanningTree single({point});
    CHECK(single.vertices() == std::vector<Point>{point});
    CHECK(single.leaves() == std::vector<Point>{point});
    CHECK(single.adjacent_nodes(point).empty());
}

TEST_CASE("Prim preserves edge order while removing candidates", "[MinimumSpanningTree][TreeSupport]")
{
    // Four equidistant branches surround the root. The far point must switch parents
    // when the right branch joins, even if candidate removal has moved it to another slot.
    const Point        root(0, 0);
    const Point        left  = Point::new_scale(-1, 0);
    const Point        down  = Point::new_scale(0, -1);
    const Point        up    = Point::new_scale(0, 1);
    const Point        right = Point::new_scale(1, 0);
    const Point        far   = Point::new_scale(2, 0);
    std::vector<Point> points{root, left, down, up, right, far};
    do {
        const MinimumSpanningTree tree(points);
        REQUIRE(tree.adjacent_nodes(root) == std::vector<Point>{left, down, up, right});
        REQUIRE(tree.adjacent_nodes(right) == std::vector<Point>{root, far});
        REQUIRE(tree.adjacent_nodes(far) == std::vector<Point>{right});
    } while (std::next_permutation(points.begin() + 1, points.end()));
}
