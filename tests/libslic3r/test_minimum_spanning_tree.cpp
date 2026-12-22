#include <catch2/catch_test_macros.hpp>

#include "libslic3r/MinimumSpanningTree.hpp"

#include <algorithm>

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
