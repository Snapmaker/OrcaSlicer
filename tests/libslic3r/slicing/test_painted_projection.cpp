#include <algorithm>
#include <cstdint>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Slicing/PaintedProjection.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"

using namespace Slic3r;

namespace {
Polygon rectangle(coord_t x, coord_t y, coord_t width, coord_t height)
{
    return Polygon{Points{{x, y}, {x + width, y}, {x + width, y + height}, {x, y + height}}};
}

Polygon dense_comb(int teeth, coord_t spacing, coord_t bottom, coord_t shoulder, coord_t depth)
{
    Polygon comb{Points{{0, bottom}, {teeth * spacing, bottom}}};
    for (int i = teeth; i > 0; --i) {
        const coord_t x = i * spacing;
        const coord_t y = shoulder + i;
        comb.points.emplace_back(x, y + depth);
        comb.points.emplace_back(x - spacing / 2, y + depth);
        comb.points.emplace_back(x - spacing / 2, y);
        comb.points.emplace_back(x - spacing, y);
    }
    return comb;
}

constexpr float opening_radius = 100000.f;
} // namespace

TEST_CASE("Painted opening preserves a gap between dense thin strips", "[PaintPreparation][PaintedProjection]")
{
    constexpr size_t dense_strip_vertices = 3000;
    Polygon left{Points{{-150000, 0}, {25, 0}}};
    for (size_t i = 1; i <= dense_strip_vertices - 4; ++i)
        left.points.emplace_back(i % 2 == 0 ? -30 : -25, coord_t(i) * 3200);
    left.points.emplace_back(25, 10000000);
    left.points.emplace_back(-150000, 10000000);
    Polygons projection{std::move(left), rectangle(0, 1000000, 150000, 8000000)};
    const ExPolygons merged = union_ex(projection);
    REQUIRE(merged.size() == 2);
    REQUIRE(std::max(merged[0].contour.points.size(), merged[1].contour.points.size()) == dense_strip_vertices);
    CHECK_FALSE(painted_projection_uses_x_scan(merged));
    REQUIRE(open_painted_projection(projection, opening_radius).empty());
}

TEST_CASE("A distant dense contour does not remove paint near the opening width", "[PaintPreparation][PaintedProjection]")
{
    const int distant_vertices = GENERATE(2999, 3000);
    CAPTURE(distant_vertices);
    Polygon strip{Points{{0, 0}, {10000000, 0}, {10000000, 199960},
                         {9000000, 200040}, {1000000, 200040}, {0, 199960}}};
    constexpr coord_t left_x = 20000000;
    constexpr coord_t right_x = 28189000;
    const int edge_vertices = distant_vertices - 2;
    Polygon distant;
    // Vary only the sampling of the distant contour's lower edge.
    for (int i = 0; i < edge_vertices; ++i) {
        const coord_t x = left_x + coord_t(std::int64_t(right_x - left_x) * i / (edge_vertices - 1));
        distant.points.emplace_back(x, i % 2 ? 20 : 0);
    }
    distant.points.emplace_back(right_x, 2000000);
    distant.points.emplace_back(left_x, 2000000);

    const Polygons projection{std::move(strip), std::move(distant)};
    const ExPolygons merged = union_ex(projection);
    REQUIRE(merged.size() == 2);
    REQUIRE(std::max(merged[0].contour.points.size(), merged[1].contour.points.size()) == size_t(distant_vertices));
    CHECK_FALSE(painted_projection_uses_x_scan(merged));
    const ExPolygons reference = opening_ex(merged, opening_radius);
    REQUIRE(reference.size() == 2);
    const ExPolygons actual = open_painted_projection(projection, opening_radius);
    REQUIRE(actual.size() == reference.size());
    CHECK(xor_ex(reference, actual).empty());
}

TEST_CASE("Dense sawtooth with a cheap Y scan keeps that scan direction", "[PaintPreparation][PaintedProjection]")
{
    Polygon saw;
    saw.points.emplace_back(-10000000, 0);
    for (int i = 0; i < 65536; ++i)
        saw.points.emplace_back(i % 2 ? 200 : -200, i * 200);
    saw.points.emplace_back(-10000000, 65535 * 200);
    const ExPolygons merged = union_ex(Polygons{std::move(saw)});
    REQUIRE(merged.size() == 1);
    CHECK_FALSE(painted_projection_uses_x_scan(merged));
}

TEST_CASE("Painted opening starts considering a different scan axis at 3000 outer vertices", "[PaintPreparation][PaintedProjection]")
{
    const size_t vertex_count = GENERATE(2999, 3000);
    CAPTURE(vertex_count);

    // The 2,998-vertex comb has a favorable X sweep. Bend its base to reach the exact cutoff.
    Polygon comb = dense_comb(749, 600000, 0, 800000, 700000);
    comb.points.insert(comb.points.begin() + 1, Point(150000000, -2000));
    if (vertex_count == 3000)
        comb.points.insert(comb.points.begin() + 2, Point(300000000, -3000));

    const ExPolygons merged = union_ex(Polygons{std::move(comb)});
    REQUIRE(merged.size() == 1);
    REQUIRE(merged.front().contour.points.size() == vertex_count);
    CHECK(painted_projection_uses_x_scan(merged) == (vertex_count == 3000));
}

TEST_CASE("A dense single island can switch scan directions without losing its hole", "[PaintPreparation][PaintedProjection]")
{
    // 3,002 outer vertices exercise switching just above the dense contour cutoff.
    Polygon comb = dense_comb(750, 600000, 0, 800000, 700000);
    Polygon hole = rectangle(300000, 350000, 150000, 150000);
    hole.reverse();
    Polygons projection{std::move(comb), std::move(hole)};

    const ExPolygons merged = union_ex(projection);
    REQUIRE(merged.size() == 1);
    REQUIRE(merged.front().holes.size() == 1);
    REQUIRE(painted_projection_uses_x_scan(merged));
    const ExPolygons reference = opening_ex(merged, opening_radius);
    const ExPolygons actual = open_painted_projection(projection, opening_radius);
    REQUIRE(actual.size() == 1);
    REQUIRE(actual.front().holes.size() == 1);
    CHECK(xor_ex(reference, actual).empty());
}

TEST_CASE("Opening a dense painted mesh preserves a critical diagonal strip", "[PaintPreparation][PaintedProjection]")
{
    const int teeth = GENERATE(750, 2100);
    CAPTURE(teeth);
    Polygon comb = dense_comb(teeth, 25000, -2000000, 800000, 700000);
    comb.translate(Point(10000 - teeth * 25000, 0));
    // Measured from a near-0.2 mm strip whose inward-offset intersections round differently along X and Y.
    Polygon strip{Points{{0, -2}, {836086, -1872864}, {1672172, -3745724}, {2508258, -5618591},
                         {3344344, -7491454}, {4180430, -9364314}, {5016516, -11237178},
                         {5852602, -13110039}, {6688688, -14982906}, {6871316, -14901376},
                         {6035230, -13028513}, {5199144, -11155647}, {4363058, -9282787},
                         {3526972, -7409924}, {2690886, -5537062}, {1854800, -3664198},
                         {1018714, -1791334}, {182628, 81529}}};

    indexed_triangle_set mesh;
    its_merge(mesh, triangulate_expolygons_3d(union_ex(Polygons{std::move(comb), std::move(strip)}), 0, NORMALS_DOWN));
    its_merge_vertices(mesh);
    its_remove_degenerate_faces(mesh);
    std::vector<Polygons> bottom;
    slice_mesh_slabs(mesh, {0.1f, 0.3f}, Transform3d::Identity(), nullptr, &bottom, nullptr, [] {});
    remove_small(bottom.front(), sqr(scale_(0.1f)));

    const ExPolygons merged = union_ex(bottom.front());
    REQUIRE(merged.size() == 1);
    REQUIRE(painted_projection_uses_x_scan(merged));
    const ExPolygons reference = opening_ex(merged, opening_radius);
    REQUIRE_FALSE(reference.empty());
    const ExPolygons actual = open_painted_projection(bottom.front(), opening_radius);
    REQUIRE(actual.size() == reference.size());
    CHECK(xor_ex(reference, actual).empty());
}

TEST_CASE("A dense hole can veto switching the opening sweep axis", "[PaintPreparation][PaintedProjection]")
{
    const int teeth = GENERATE(760, 2060);
    CAPTURE(teeth);
    Polygon shell = dense_comb(teeth, 100000, 0, 70000000, 200000);
    REQUIRE(painted_projection_uses_x_scan(ExPolygons{ExPolygon(shell)}));
    // The hole has 32,770 vertices to stress the opposing sweep.
    constexpr int dense_hole_teeth = 8192;
    Polygon hole = dense_comb(dense_hole_teeth, 2400, 0, 2000000, 1500000);
    for (Point &point : hole.points)
        point = Point(50000 * teeth + point.y(), 1000000 + point.x());
    const Polygons projection{std::move(shell), std::move(hole)};
    const ExPolygons merged = union_ex(projection);
    REQUIRE(merged.size() == 1);
    REQUIRE(merged.front().holes.size() == 1);
    REQUIRE_FALSE(painted_projection_uses_x_scan(merged));
    CHECK(xor_ex(opening_ex(merged, opening_radius), open_painted_projection(projection, opening_radius)).empty());
}

TEST_CASE("Overlapping paint spans never double back after clipping", "[PaintSegmentation][PaintProjection]")
{
    const Line edge({0, 0}, {2000000, 0});
    // The second span is trimmed to [900000, 910000]. The next two start before the trimmed start.
    const std::vector<PaintedLine> spans{
        {0, 0, Line({0, 0}, {900000, 0}), 1},
        {0, 0, Line({100000, 0}, {910000, 0}), 2},
        {0, 0, Line({200000, 0}, {600000, 0}), 3},
        {0, 0, Line({300000, 0}, {2000000, 0}), 4},
    };
    const auto result = filter_painted_lines(edge, 0, spans.size() - 1, spans);
    REQUIRE(result.size() == 3);
    CHECK(result[1].projected_line.a == Point(900000, 0));
    CHECK(result[1].projected_line.b == Point(910000, 0));
    CHECK(result[2].projected_line.a == result[1].projected_line.b);
    CHECK(result[2].color == 4);
}

TEST_CASE("Clipped paint spans only advance along the contour", "[PaintSegmentation][PaintProjection]")
{
    const int  sign  = GENERATE(-1, 1);
    const auto point = [sign](int x) { return Point(sign * x * 1000000, 0); };
    const Line edge{point(0), point(10)};
    // The second span retains [6, 7]. A covered third span must not reopen [3, 6].
    const std::vector<PaintedLine> spans{{0, 0, {point(0), point(6)}, 1},
                                         {0, 0, {point(2), point(7)}, 2},
                                         {0, 0, {point(3), point(5)}, 3},
                                         {0, 0, {point(4), point(9)}, 3}};
    const auto                     result = filter_painted_lines(edge, 0, spans.size() - 1, spans);
    REQUIRE(result.size() == 3);
    CHECK(result[0].projected_line.b == point(6));
    CHECK(result[1].projected_line.a == point(6));
    CHECK(result[1].projected_line.b == point(7));
    CHECK(result[2].projected_line.a == point(7));
    CHECK(result[2].projected_line.b == point(9));
    CHECK(result[2].color == 3);
}
