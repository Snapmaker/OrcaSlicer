#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/BridgeDetector.hpp"

using namespace Slic3r;

namespace {

Point mkpt(double x, double y) { return Point::new_scale(x, y); }

// 10x10mm square bridge region.
ExPolygon make_square(double size = 10.0)
{
    return ExPolygon{ mkpt(0.0, 0.0), mkpt(size, 0.0), mkpt(size, size), mkpt(0.0, size) };
}

// A 10x10 box with a 4x4 hole in the middle.
ExPolygon make_box_with_hole()
{
    return ExPolygon{
        { mkpt(0, 0), mkpt(10, 0), mkpt(10, 10), mkpt(0, 10) },
        { mkpt(3, 3), mkpt(3, 7), mkpt(7, 7), mkpt(7, 3) }, // CW hole
    };
}

// Two horizontal anchor strips overlapping the top and bottom edges of the square:
// the bridge is supported below (y < 4) and above (y > 6), unsupported in the middle.
ExPolygons top_bottom_anchors()
{
    return {
        ExPolygon{ mkpt(0, -2), mkpt(10, -2), mkpt(10, 4), mkpt(0, 4) },
        ExPolygon{ mkpt(0, 6), mkpt(10, 6), mkpt(10, 12), mkpt(0, 12) },
    };
}

// A single anchor strip overlapping the bottom edge only. NOTE: this scenario is
// fragile — growing the strip taller (e.g. up to y < 6) flips the detected angle
// from 0 to PI/2, so the horizontal result is pinned for this exact geometry only.
ExPolygons bottom_only_anchor()
{
    return { ExPolygon{ mkpt(0, -2), mkpt(10, -2), mkpt(10, 4), mkpt(0, 4) } };
}

// A single anchor strip overlapping the left edge only (the symmetric free-edge case).
// Like bottom_only_anchor(), the margin between the vertical and horizontal coverage
// is thin; the vertical (PI/2) result is pinned for this exact geometry.
ExPolygons left_only_anchor()
{
    return { ExPolygon{ mkpt(-2, 0), mkpt(4, 0), mkpt(4, 10), mkpt(-2, 10) } };
}

// A lower slice LARGER than the bridge, with a hole in the middle: the frame
// (everything outside the hole) is supported, the hole region is unsupported below.
ExPolygons frame_lower()
{
    return { ExPolygon{
        { mkpt(-2, -2), mkpt(12, -2), mkpt(12, 12), mkpt(-2, 12) },
        { mkpt(3, 3), mkpt(3, 7), mkpt(7, 7), mkpt(7, 3) }, // CW hole
    } };
}

} // namespace

SCENARIO("BridgeDetector: anchored rectangle bridges across the anchors", "[BridgeDetector]") {
    GIVEN("a 10x10 square with top+bottom anchor strips") {
        ExPolygon bridge = make_square();
        ExPolygons anchors = top_bottom_anchors();
        BridgeDetector bd(bridge, anchors, scaled<coord_t>(0.4));

        WHEN("detecting the angle") {
            bool ok = bd.detect_angle();

            THEN("it picks a vertical direction (perpendicular to the anchored sides) and covers area") {
                REQUIRE(ok);
                // The anchors are top/bottom, so bridges span vertically: angle ~ PI/2.
                CHECK_THAT(bd.angle, WithinAbs(PI / 2.0, PI / 36.0)); // +-5 degrees = the search resolution
                CHECK_FALSE(bd.coverage().empty());
            }
        }
    }
}

SCENARIO("BridgeDetector: a partially-supported bridge spans the anchor edge", "[BridgeDetector]") {
    GIVEN("a square anchored only at the bottom (free top/left/right edges)") {
        ExPolygon bridge = make_square();
        ExPolygons anchors = bottom_only_anchor();
        BridgeDetector bd(bridge, anchors, scaled<coord_t>(0.4));

        WHEN("detecting the angle") {
            bool ok = bd.detect_angle();

            THEN("it spans the anchor's full width (horizontal, angle ~ 0)") {
                REQUIRE(ok);
                CHECK_THAT(bd.angle, WithinAbs(0.0, PI / 36.0));
            }
        }
    }
}

SCENARIO("BridgeDetector: a left-side anchor spans vertically", "[BridgeDetector]") {
    GIVEN("a square anchored only on the left (free top/bottom/right edges)") {
        ExPolygon bridge = make_square();
        ExPolygons anchors = left_only_anchor();
        BridgeDetector bd(bridge, anchors, scaled<coord_t>(0.4));

        WHEN("detecting the angle") {
            bool ok = bd.detect_angle();

            THEN("it spans the anchor's full height (vertical, angle ~ PI/2)") {
                REQUIRE(ok);
                CHECK_THAT(bd.angle, WithinAbs(PI / 2.0, PI / 36.0));
            }
        }
    }
}

SCENARIO("BridgeDetector: a solid bridge over a frame lower slice bridges across the hole", "[BridgeDetector]") {
    GIVEN("a solid square bridge with a hole-shaped gap in the lower support") {
        // The bridge is solid (the hole area is also bridge material); the lower
        // slice is a frame (box with a hole), so the hole region is unsupported
        // below and must be bridged across.
        ExPolygon bridge = make_square();
        ExPolygons lower = frame_lower();
        BridgeDetector bd(bridge, lower, scaled<coord_t>(0.4));

        WHEN("detecting the angle and computing coverage") {
            bool ok = bd.detect_angle();
            Polygons cov = bd.coverage();

            THEN("it finds a direction and bridges the hole region") {
                REQUIRE(ok);
                CHECK_FALSE(cov.empty());
            }
        }
    }
}

SCENARIO("BridgeDetector: a box-with-hole bridge", "[BridgeDetector]") {
    GIVEN("a box-with-hole bridge region") {
        ExPolygon bridge = make_box_with_hole();

        WHEN("there are no lower slices") {
            ExPolygons empty;
            BridgeDetector bd(bridge, empty, scaled<coord_t>(0.4));

            THEN("no anchors are available, so it reports no direction") {
                REQUIRE_FALSE(bd.detect_angle());
            }
        }

        WHEN("there are top and bottom anchor strips") {
            ExPolygons anchors = top_bottom_anchors();
            BridgeDetector bd(bridge, anchors, scaled<coord_t>(0.4));

            THEN("it bridges the unsupported side bands vertically") {
                REQUIRE(bd.detect_angle());
                CHECK_FALSE(bd.coverage().empty());
                // Top/bottom anchors -> bridges span vertically (PI/2). The
                // left/right bands of the ring (x<3, x>7) are unsupported below
                // and are the regions actually bridged across the gap.
                CHECK_THAT(bd.angle, WithinAbs(PI / 2.0, PI / 180.0));
            }
        }
    }
}

SCENARIO("BridgeDetector: small perturbations leave the angle stable", "[BridgeDetector]") {
    GIVEN("a square and a slightly skewed square over the same anchors") {
        ExPolygon a = make_square();
        ExPolygon b = ExPolygon{ mkpt(0, 0), mkpt(10, 0), mkpt(9.9, 9.9), mkpt(0, 10) }; // one corner moved 0.1mm
        ExPolygons anchors = top_bottom_anchors();
        BridgeDetector bda(a, anchors, scaled<coord_t>(0.4));
        BridgeDetector bdb(b, anchors, scaled<coord_t>(0.4));

        WHEN("detecting both angles") {
            bool oka = bda.detect_angle();
            bool okb = bdb.detect_angle();

            THEN("the angles agree within 1 degree, below the 5-degree search resolution") {
                REQUIRE(oka);
                REQUIRE(okb);
                CHECK_THAT(bda.angle, WithinAbs(bdb.angle, PI / 180.0));
            }
        }
    }
}
