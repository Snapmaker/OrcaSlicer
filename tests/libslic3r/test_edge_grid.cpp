#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/EdgeGrid.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"

#include <cmath>
#include <vector>

using namespace Slic3r;

namespace {

// 10x10mm closed square, (0,0)->(10,0)->(10,10)->(0,10).
// With this CCW ordering the interior lies on the left of every directed edge, so
// cross(v_seg, v_pt) is positive for interior points; the signed distance is
// d_seg = -cross(v_seg, v_pt), i.e. negative inside, positive outside.
Polygon make_square()
{
    const coord_t S = scaled<coord_t>(10.0);
    return Polygon{ Point(0, 0), Point(S, 0), Point(S, S), Point(0, S) };
}

Point mm(double x, double y) { return Point::new_scale(x, y); }

// L-shape: a 10x10 square with the top-right 6x6 corner removed. The traversal is
// CCW (interior on the left), so the interior reads negative; the reflex vertex is
// at (4,4), where the two inward edges meet at a 270-degree interior angle.
Polygon make_l_shape()
{
    const coord_t S = scaled<coord_t>(10.0);
    const coord_t M = scaled<coord_t>(4.0);
    return Polygon{ Point(0, 0), Point(S, 0), Point(S, M), Point(M, M), Point(M, S), Point(0, S) };
}

// A 10x10 outer square (CCW, interior negative) with a 4x4 hole from (3,3) to (7,7).
// The hole is CW so its interior (the empty hole) reads positive = outside material.
Polygons make_holed_square()
{
    const coord_t S = scaled<coord_t>(10.0);
    const coord_t a = scaled<coord_t>(3.0), b = scaled<coord_t>(7.0);
    Polygon outer{ Point(0, 0), Point(S, 0), Point(S, S), Point(0, S) };
    Polygon hole{ Point(a, a), Point(a, b), Point(b, b), Point(b, a) }; // CW
    return Polygons{ outer, hole };
}

// Snap a point to the centre of the SDF cell that contains it. The Danielsson SDF
// is sampled on grid corners at bbox.min() + (c, r) * resolution, so a query point
// landing exactly on a corner would make signed_distance_bilinear() read a single
// grid value (the four bilinear weights collapse to ~(1, 0, 0, 0)) and the test
// would never exercise interpolation. Centring the sample forces all four weights
// to ~0.25.
Point cell_center_of(const EdgeGrid::Grid &grid, const Point &pt)
{
    const BoundingBox &bbox = grid.bbox();
    const coord_t res = grid.resolution();
    const coord_t c = (pt.x() - bbox.min.x()) / res;
    const coord_t r = (pt.y() - bbox.min.y()) / res;
    return Point(bbox.min.x() + c * res + res / 2,
                 bbox.min.y() + r * res + res / 2);
}

} // namespace

SCENARIO("EdgeGrid: signed distance is negative inside and positive outside a closed contour", "[EdgeGrid]") {
    GIVEN("a 10x10mm square with the SDF computed") {
        Polygon square = make_square();
        Polygons outline{ square }; // must outlive `grid` (Contour references its points)
        EdgeGrid::Grid grid;
        grid.create(outline, scaled<coord_t>(1.0));
        grid.calculate_sdf();

        const coord_t radius = scaled<coord_t>(8.0);

        WHEN("querying points inside, just outside, and far outside") {
            coordf_t d_center, d_above, d_right, d_far;
            const bool ok_center = grid.signed_distance(mm(5.0, 5.0), radius, d_center);
            const bool ok_above  = grid.signed_distance(mm(5.0, -5.0), radius, d_above);
            const bool ok_right  = grid.signed_distance(mm(15.0, 5.0), radius, d_right);
            const bool ok_far    = grid.signed_distance(mm(-50.0, 5.0), radius, d_far);

            THEN("center is negative, outside points positive, with the expected magnitudes") {
                REQUIRE(ok_center);
                REQUIRE(ok_above);
                REQUIRE(ok_right);
                REQUIRE(ok_far);

                // Center is 5mm from every edge -> -5mm (scaled units, negative inside).
                CHECK(d_center < 0.0);
                CHECK_THAT(d_center, WithinRel(-scaled<double>(5.0), 1e-6));

                // Just outside (5mm from an edge) -> +5mm.
                CHECK(d_above > 0.0);
                CHECK_THAT(d_above, WithinRel(scaled<double>(5.0), 1e-6));
                CHECK(d_right > 0.0);
                CHECK_THAT(d_right, WithinRel(scaled<double>(5.0), 1e-6));

                // Far outside falls back to bilinear extrapolation -> still positive.
                CHECK(d_far > 0.0);
            }
        }
    }
}

SCENARIO("EdgeGrid: exact query only finds edges strictly within search_radius", "[EdgeGrid]") {
    GIVEN("a 10x10mm square with the SDF, center point 5mm from every edge") {
        Polygon square = make_square();
        Polygons outline{ square };
        EdgeGrid::Grid grid;
        grid.create(outline, scaled<coord_t>(1.0));
        grid.calculate_sdf();

        const Point center = mm(5.0, 5.0);

        WHEN("search_radius is larger, equal, or smaller than 5mm") {
            THEN("radius 6mm finds the edge (5 < 6)") {
                coordf_t dist;
                REQUIRE(grid.signed_distance_edges(center, scaled<coord_t>(6.0), dist));
                CHECK_THAT(dist, WithinRel(-scaled<double>(5.0), 1e-6));
            }

            THEN("radius 5mm does NOT find it (5 == 5, strict < in the implementation)") {
                coordf_t dist;
                REQUIRE_FALSE(grid.signed_distance_edges(center, scaled<coord_t>(5.0), dist));
                REQUIRE_FALSE(grid.closest_point_signed_distance(center, scaled<coord_t>(5.0)).valid());
            }

            THEN("radius 4mm does not find it, but signed_distance falls back to bilinear") {
                coordf_t dist;
                REQUIRE_FALSE(grid.signed_distance_edges(center, scaled<coord_t>(4.0), dist));
                REQUIRE_FALSE(grid.closest_point_signed_distance(center, scaled<coord_t>(4.0)).valid());
                // signed_distance() falls back to the bilinear field, still ~ -5mm.
                REQUIRE(grid.signed_distance(center, scaled<coord_t>(4.0), dist));
                CHECK(dist < 0.0);
            }
        }
    }
}

SCENARIO("EdgeGrid: bilinear SDF matches the exact closest-point distance", "[EdgeGrid]") {
    GIVEN("a 10x10mm square with a finer 0.5mm SDF") {
        Polygon square = make_square();
        Polygons outline{ square };
        EdgeGrid::Grid grid;
        grid.create(outline, scaled<coord_t>(0.5));
        grid.calculate_sdf();

        const coord_t radius = scaled<coord_t>(10.0);

        // Sample away from corners (where the SDF is smooth) and snap each point to
        // its cell centre so all four bilinear weights are ~0.25, genuinely
        // exercising the interpolation path rather than reading one grid corner.
        const std::vector<Point> desired = {
            mm(5.0, 2.0),  // 2mm below the top edge
            mm(5.0, 8.0),  // 2mm above the bottom edge
            mm(2.0, 5.0),  // 2mm right of the left edge
            mm(8.0, 5.0),  // 2mm left of the right edge
            mm(6.0, 3.0),  // deeper interior, 3mm below the top edge
        };

        WHEN("comparing signed_distance_bilinear to the exact closest point") {
            THEN("they agree within the SDF interpolation error") {
                for (const Point &d : desired) {
                    const Point pt = cell_center_of(grid, d);
                    auto exact = grid.closest_point_signed_distance(pt, radius);
                    REQUIRE(exact.valid());
                    const double bilinear = grid.signed_distance_bilinear(pt);
                    CAPTURE(d, pt);
                    // Near a flat edge the SDF is exactly linear, so bilinear
                    // interpolation reproduces the exact Euclidean distance up to
                    // float rounding (a few units). 50 units (~50nm) is a tight
                    // guard: any corner-indexing / weighting bug in the
                    // interpolation would be off by ~half a cell (250k units), so
                    // it would still be caught, while the real deviation stays at 0.
                    CHECK_THAT(bilinear, WithinAbs(exact.distance, scaled<double>(0.00005)));
                }
            }
        }
    }
}

SCENARIO("EdgeGrid: a point on the contour has ~zero signed distance", "[EdgeGrid]") {
    GIVEN("a 10x10mm square with the SDF computed") {
        Polygon square = make_square();
        Polygons outline{ square };
        EdgeGrid::Grid grid;
        grid.create(outline, scaled<coord_t>(1.0));
        grid.calculate_sdf();

        WHEN("querying a point exactly on the top edge (5, 0)") {
            coordf_t dist;
            REQUIRE(grid.signed_distance(mm(5.0, 0.0), scaled<coord_t>(8.0), dist));

            THEN("the distance is ~0 (on the segment, d_seg == 0)") {
                CHECK_THAT(dist, WithinAbs(0.0, scaled<double>(1e-3)));
            }
        }
    }
}

SCENARIO("EdgeGrid: vertex wedge signs (concave vs convex) and the on_segment flag", "[EdgeGrid]") {
    GIVEN("an L-shape (reflex vertex at (4,4)) and a square (convex corners)") {
        Polygon l = make_l_shape();
        Polygons l_outline{ l };
        EdgeGrid::Grid grid_l;
        grid_l.create(l_outline, scaled<coord_t>(1.0));
        grid_l.calculate_sdf();

        Polygon square = make_square();
        Polygons sq_outline{ square };
        EdgeGrid::Grid grid_sq;
        grid_sq.create(sq_outline, scaled<coord_t>(1.0));
        grid_sq.calculate_sdf();

        const coord_t radius = scaled<coord_t>(8.0);

        WHEN("the closest feature is a reflex vertex, a convex vertex, or a segment interior") {
            THEN("the reflex vertex wedge (det < 0) reads negative inside, hit on a vertex") {
                // (3,3) is closest to the reflex vertex (4,4) at sqrt(2) mm; the wedge
                // branch uses det = cross(v_seg_prev, v_seg) < 0 -> negative.
                coordf_t d_in;
                bool on_seg = true;
                REQUIRE(grid_l.signed_distance_edges(mm(3.0, 3.0), radius, d_in, &on_seg));
                CHECK(d_in < 0.0);
                CHECK_THAT(d_in, WithinRel(-scaled<double>(std::sqrt(2.0)), 1e-6));
                CHECK_FALSE(on_seg);
            }

            THEN("the removed corner reads positive") {
                // (5,5) is 1mm from the x=4 / y=4 material edges -> positive.
                coordf_t d_out;
                REQUIRE(grid_l.signed_distance(mm(5.0, 5.0), radius, d_out));
                CHECK(d_out > 0.0);
                CHECK_THAT(d_out, WithinRel(scaled<double>(1.0), 1e-6));
            }

            THEN("a convex vertex wedge (det > 0) reads positive outside, hit on a vertex") {
                // (-1,-1)/(11,11) are closest to the convex corners (0,0)/(10,10):
                // cross(v_seg_prev, v_seg) = 100 > 0 -> positive.
                coordf_t d_bl, d_tr;
                bool on_seg_bl = true, on_seg_tr = true;
                REQUIRE(grid_sq.signed_distance_edges(mm(-1.0, -1.0), radius, d_bl, &on_seg_bl));
                REQUIRE(grid_sq.signed_distance_edges(mm(11.0, 11.0), radius, d_tr, &on_seg_tr));
                CHECK(d_bl > 0.0);
                CHECK_THAT(d_bl, WithinRel(scaled<double>(std::sqrt(2.0)), 1e-6));
                CHECK(d_tr > 0.0);
                CHECK_THAT(d_tr, WithinRel(scaled<double>(std::sqrt(2.0)), 1e-6));
                CHECK_FALSE(on_seg_bl);
                CHECK_FALSE(on_seg_tr);
            }

            THEN("a segment interior reports on_segment true") {
                // (5,2) is 2mm below the top edge, closest to the segment interior.
                coordf_t d;
                bool on_seg = false;
                REQUIRE(grid_sq.signed_distance_edges(mm(5.0, 2.0), radius, d, &on_seg));
                CHECK(on_seg);
            }
        }
    }
}

SCENARIO("EdgeGrid: a hole flips the sign and selects its own contour index", "[EdgeGrid]") {
    GIVEN("a square with a square hole") {
        Polygons shape = make_holed_square();
        EdgeGrid::Grid grid;
        grid.create(shape, scaled<coord_t>(1.0));
        grid.calculate_sdf();

        WHEN("querying a material point and a hole point") {
            coordf_t d_mat, d_hole;
            REQUIRE(grid.signed_distance(mm(1.0, 1.0), scaled<coord_t>(6.0), d_mat));
            REQUIRE(grid.signed_distance(mm(5.0, 5.0), scaled<coord_t>(6.0), d_hole));

            THEN("material is negative, hole is positive, and contour indices differ") {
                CHECK(d_mat < 0.0);
                CHECK(d_hole > 0.0);

                auto r_mat  = grid.closest_point_signed_distance(mm(1.0, 1.0), scaled<coord_t>(6.0));
                auto r_hole = grid.closest_point_signed_distance(mm(5.0, 5.0), scaled<coord_t>(6.0));
                REQUIRE(r_mat.valid());
                REQUIRE(r_hole.valid());
                CHECK(r_mat.contour_idx == 0);  // outer square
                CHECK(r_hole.contour_idx == 1); // hole
            }
        }
    }
}

SCENARIO("EdgeGrid: missing SDF and zero search radius are handled", "[EdgeGrid]") {
    GIVEN("a square grid created without calculate_sdf") {
        Polygon square = make_square();
        Polygons outline{ square };
        EdgeGrid::Grid grid;
        grid.create(outline, scaled<coord_t>(1.0)); // no calculate_sdf()

        WHEN("querying the center 5mm from every edge") {
            coordf_t d;
            THEN("signed_distance returns false: no edge within radius and no SDF field") {
                REQUIRE_FALSE(grid.signed_distance(mm(5.0, 5.0), scaled<coord_t>(1.0), d));
            }
            THEN("signed_distance_edges with radius 0 finds nothing off the contour") {
                REQUIRE_FALSE(grid.signed_distance_edges(mm(5.0, 5.0), 0, d));
            }
        }
    }
}
