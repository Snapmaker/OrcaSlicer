#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Arachne/WallToolPaths.hpp"
#include "libslic3r/Arachne/BeadingStrategy/BeadingStrategy.hpp"
#include "libslic3r/Arachne/BeadingStrategy/DistributedBeadingStrategy.hpp"
#include "libslic3r/Arachne/BeadingStrategy/WideningBeadingStrategy.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Flow.hpp"

#include <algorithm>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

using namespace Slic3r::Arachne;

// Nominal bead width: 0.4 mm in scaled coordinates (SCALING_FACTOR = 1e-6).
// Use a plain integer constant rather than `scaled<coord_t>(0.4)` so every golden
// value below is derived with exact integer arithmetic — the beading math operates
// on coord_t integers, and off-by-one truncation from `scaled(0.4)` would only
// obscure the boundary cases being tested.
constexpr coord_t W = 400000;

// Pure-math beading strategy under test. transition length / angle do not affect
// compute()/getOptimalBeadCount(), so any values are fine for those.
BeadingStrategyPtr make_distributed(coord_t width = W)
{
    return std::make_unique<DistributedBeadingStrategy>(width, W, pi_div(3.0), 0.5, 0.5, 2);
}

// WideningBeadingStrategy wrapping a distributed strategy. min_input_width
// (min_feature_size) is BELOW the parent's 0-wall threshold (0.5W), and
// min_output_width (min_bead_width) is 0.5W — mirroring production, where
// min_feature_size < min_bead_width. This makes the "force to 1" branch of
// getOptimalBeadCount reachable: for thickness in [0.25W, 0.5W) the parent returns
// 0 and widening forces 1.
BeadingStrategyPtr make_widening()
{
    auto parent = make_distributed(W);
    return std::make_unique<WideningBeadingStrategy>(std::move(parent), W / 4, W / 2);
}

// Invariant shared by every DistributedBeadingStrategy::compute(): the sum of all
// bead widths plus left_over must reproduce the input thickness exactly (integer
// arithmetic). NOTE: WideningBeadingStrategy intentionally violates this for thin
// features (it over-extrudes up to min_output_width), so do not apply it there.
coord_t total_coverage(const BeadingStrategy::Beading &b)
{
    coord_t sum = b.left_over;
    for (coord_t width : b.bead_widths)
        sum += width;
    return sum;
}

} // namespace

TEST_CASE("Arachne: concentric infill keeps a short open line in a narrow island", "[Arachne][infill]")
{
    // A narrow solid fill island, translated near the origin. Match the 0.4 mm nozzle
    // parameters supplied by FillConcentricInternal, which has no perimeter settings.
    const Polygons      outline{Polygon{Point(216536, 116066), Point(-152895, 398691), Point(-159472, 394321), Point(-146224, 354685),
                                   Point(-95780, 173064), Point(-92527, 159673), Point(80943, 75008), Point(161368, 23729)}};
    WallToolPathsParams params{};
    params.min_bead_width                   = 0.34f;
    params.min_feature_size                 = 0.1f;
    params.wall_transition_length           = 0.4f;
    params.wall_transition_angle            = 10.f;
    params.wall_transition_filter_deviation = 0.1f;
    params.wall_distribution_count          = 1;

    const auto open_lines = [&]() {
        constexpr coord_t spacing = 392452;
        WallToolPaths     paths(outline, spacing, spacing, 1, 0, 0.12836368, params);
        size_t            count = 0;
        for (const auto& inset : paths.getToolPaths())
            for (const auto& line : inset)
                if (line.is_odd && !line.is_closed && !line.empty())
                    ++count;
        return count;
    };

    CHECK(params.min_length_factor == 0.5f);
    CHECK_FALSE(params.is_top_or_bottom_layer);
    CHECK(open_lines() == 1);

    params.min_length_factor = 2.f;
    CHECK(open_lines() == 0);
    params.is_top_or_bottom_layer = true;
    CHECK(open_lines() == 1);
}

SCENARIO("Arachne: WallToolPaths constructs and generates without Print", "[Arachne]")
{
    GIVEN("a 10x10mm square outline and a hand-filled WallToolPathsParams (bypassing make_paths_params)")
    {
        const coord_t S = scaled<coord_t>(10.0);
        Polygon square{ Point(0, 0), Point(S, 0), Point(S, S), Point(0, S) };
        Polygons outline{ square };

        WallToolPathsParams params;
        params.min_bead_width                 = 0.2f;  // mm
        params.min_feature_size               = 0.2f;
        params.min_length_factor              = 0.5f;
        params.wall_transition_length         = 0.4f;
        params.wall_transition_angle          = 25.0f;
        params.wall_transition_filter_deviation = 0.025f;
        params.wall_distribution_count        = 2;
        params.is_top_or_bottom_layer         = false;

        WHEN("constructing WallToolPaths from these params and calling generate() (no Print / PrintObject involved)")
        {
            WallToolPaths wtp(outline, W, W, /*inset_count=*/3, /*wall_0_inset=*/0, /*layer_height=*/0.2, params);
            const auto &toolpaths = wtp.generate();

            THEN("it generates 3 inset walls, covers only the boundary, and pins widths exactly")
            {
                // 10x10mm square, bead_width_0 == bead_width_x == W, no thinning: every
                // wall has constant width W. The derived quantities are all integer
                // (coord_t), so they are pinned exactly — no tolerance needed.
                REQUIRE(toolpaths.size() == 3); // inset count == inset_count

                for (size_t i = 0; i < toolpaths.size(); ++i) {
                    CAPTURE(i);
                    REQUIRE_FALSE(toolpaths[i].empty()); // every inset (incl. inner, inset_idx > 0) exists
                    for (const auto &line : toolpaths[i]) {
                        CHECK(line.inset_idx == i);        // numbered outer-to-inner 0/1/2
                        CHECK(line.junctions.size() >= 4); // a square has at least 4 corners
                        for (const auto &j : line.junctions) {
                            // j.w comes from the double-precision skeleton (Voronoi/medial
                            // axis) converted to coord_t, so it may be off by one
                            // cross-platform; assert the W ± 1 neighborhood instead of ==.
                            CHECK(j.w >= W - 1);
                            CHECK(j.w <= W + 1);
                        }
                    }
                }

                // Coverage: the walls only fill the boundary, so an inner contour
                // (where infill goes) must remain for a 10x10mm region.
                REQUIRE_FALSE(wtp.getInnerContour().empty());
            }
        }
    }
}

SCENARIO("Arachne: DistributedBeadingStrategy wall-count table (0.5x-4x line width)", "[Arachne]")
{
    GIVEN("optimal_width = W and split/add thresholds both 0.5")
    {
        auto strat = make_distributed(W);

        WHEN("region width sweeps from 0 to 4x line width")
        {
            THEN("the optimal wall-count table is {0:0, just-below-0.5x:0, 0.5x:1, 1x:1, 1.5x:2, 2x:2, 2.5x:3, 3x:3, 4x:4}")
            {
                // naive_count = thickness / W; a bead is added once the remainder
                // reaches half a line width.
                REQUIRE(strat->getOptimalBeadCount(0) == 0);            // thickness == 0
                REQUIRE(strat->getOptimalBeadCount(W / 2 - 1) == 0);    // just below the 0.5W threshold: rem < add(0.5W)
                REQUIRE(strat->getOptimalBeadCount(W / 2) == 1);        // 0.5x: naive=0, rem=0.5W >= add(0.5W)
                REQUIRE(strat->getOptimalBeadCount(W) == 1);            // 1x:   naive=1, rem=0   <  split(0.5W)
                REQUIRE(strat->getOptimalBeadCount(3 * W / 2) == 2);    // 1.5x: naive=1, rem=0.5W >= split(0.5W)
                REQUIRE(strat->getOptimalBeadCount(2 * W) == 2);        // 2x:   naive=2, rem=0   <  add(0.5W)
                REQUIRE(strat->getOptimalBeadCount(5 * W / 2) == 3);    // 2.5x: naive=2, rem=0.5W >= add(0.5W)
                REQUIRE(strat->getOptimalBeadCount(3 * W) == 3);        // 3x:   naive=3, rem=0   <  split(0.5W)
                REQUIRE(strat->getOptimalBeadCount(4 * W) == 4);        // 4x:   naive=4, rem=0   <  add(0.5W)
            }
        }
    }
}

SCENARIO("Arachne: even/odd wall-count branches use different split/add thresholds", "[Arachne]")
{
    GIVEN("a DistributedBeadingStrategy with split=0.3, add=0.5 (unequal thresholds)")
    {
        auto strat = std::make_unique<DistributedBeadingStrategy>(W, W, pi_div(3.0), 0.3, 0.5, 2);

        WHEN("naive_count is odd (1) and the remainder lies in the open interval (0.3W, 0.5W)")
        {
            const coord_t rem = 2 * W / 5; // 0.4W, strictly between split=0.3W and add=0.5W
            THEN("the odd branch uses wall_split_middle_threshold(0.3) -> 0.4W >= 0.3W, adding one wall")
            {
                // If add=0.5 were (wrongly) used, 0.4W < 0.5W would give 1 wall; so == 2
                // pins the odd branch to the split threshold.
                REQUIRE(strat->getOptimalBeadCount(W + rem) == 2);
            }
        }

        WHEN("naive_count is even (2) and the remainder lies in the same open interval (0.3W, 0.5W)")
        {
            const coord_t rem = 2 * W / 5; // 0.4W
            THEN("the even branch uses wall_add_middle_threshold(0.5) -> 0.4W < 0.5W, not adding a wall")
            {
                // If split=0.3 were (wrongly) used, 0.4W >= 0.3W would give 3 walls; so == 2
                // pins the even branch to the add threshold.
                REQUIRE(strat->getOptimalBeadCount(2 * W + rem) == 2);
            }
        }
    }
}

SCENARIO("Arachne: DistributedBeadingStrategy compute pure math table", "[Arachne]")
{
    GIVEN("optimal_width = W, with no Print / geometry dependency")
    {
        auto strat = make_distributed(W);

        WHEN("bead_count == 0")
        {
            auto b = strat->compute(W, 0);
            THEN("it produces no beads and leaves the whole thickness as left_over")
            {
                REQUIRE(b.bead_widths.empty());
                REQUIRE(b.toolpath_locations.empty());
                REQUIRE(b.left_over == W);
                REQUIRE(b.total_thickness == W);
            }
        }

        WHEN("bead_count == 1")
        {
            auto b = strat->compute(W, 1);
            THEN("a single bead spans the whole thickness, centered")
            {
                REQUIRE(b.bead_widths == std::vector<coord_t>{ W });
                REQUIRE(b.toolpath_locations == std::vector<coord_t>{ W / 2 });
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == W);
            }
        }

        WHEN("bead_count == 2 and thickness == 2W")
        {
            auto b = strat->compute(2 * W, 2);
            THEN("two equal beads of width W at W/2 and 3W/2")
            {
                REQUIRE(b.bead_widths == (std::vector<coord_t>{ W, W }));
                REQUIRE(b.toolpath_locations == (std::vector<coord_t>{ W / 2, 3 * W / 2 }));
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == 2 * W);
            }
        }

        WHEN("bead_count == 3 and thickness == 3W")
        {
            auto b = strat->compute(3 * W, 3);
            THEN("three equal beads of width W, symmetric and centered, no leftover")
            {
                REQUIRE(b.bead_widths == (std::vector<coord_t>{ W, W, W }));
                REQUIRE(b.toolpath_locations == (std::vector<coord_t>{ W / 2, 3 * W / 2, 5 * W / 2 }));
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == 3 * W);
            }
        }

        WHEN("thickness is 3.2W (to_be_divided = 0.2W > 0), bead_count == 3")
        {
            const coord_t thickness = 3 * W + W / 5;
            auto          b         = strat->compute(thickness, 3);

            THEN("the distributed weighting path runs: middle bead absorbs the extra, ends stay symmetric")
            {
                // distribution_radius = 2 -> weights [0, 1, 0]; the middle bead takes
                // the whole 0.2W surplus, so [W, W + W/5, W].
                REQUIRE(b.bead_widths == (std::vector<coord_t>{ W, W + W / 5, W }));
                REQUIRE(b.bead_widths[1] > b.bead_widths[0]); // middle wider than the outer beads
                REQUIRE(b.bead_widths[0] == b.bead_widths[2]); // symmetric outer beads
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == thickness);
            }
        }

#ifdef NDEBUG
        // This case only runs under NDEBUG (Release): DistributedBeadingStrategy::compute()
        // ends with `assert(total_bead_width + left_over == thickness)`, which fires for the
        // odd thickness 2W+1 and would abort the whole test binary (not just this case) in a
        // Debug/ASAN build. In Release the assert is compiled out, so the quirk is observable.
        WHEN("bead_count == 2 and thickness is odd (2W + 1)")
        {
            const coord_t thickness = 2 * W + 1;
            auto          b         = strat->compute(thickness, 2);

            THEN("integer truncation drops the odd unit (known quirk, pinned not fixed)")
            {
                // outer_width = thickness / 2 is computed twice; 2*(800001/2) == 800000,
                // so one unit is left uncovered. Reachable from the skeleton's
                // double->coord_t conversion.
                REQUIRE(b.bead_widths == (std::vector<coord_t>{ W, W }));
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == thickness - 1); // == 2W, not 2W + 1
            }
        }
#endif
    }
}

SCENARIO("Arachne: WideningBeadingStrategy single centered wall", "[Arachne]")
{
    GIVEN("a Widening wrapping Distributed, min_input_width = 0.25W < min_output_width = 0.5W")
    {
        auto strat = make_widening();

        WHEN("thickness is below min_input_width")
        {
            THEN("the optimal bead count is 0 (too thin to print)")
            {
                REQUIRE(strat->getOptimalBeadCount(W / 8) == 0);       // 0.125W < 0.25W
                REQUIRE(strat->getOptimalBeadCount(W / 4 - 1) == 0);   // just below min_input boundary
            }
        }

        WHEN("thickness is in [min_input_width, 0.5W) where the parent returns 0")
        {
            const coord_t thickness = 3 * W / 10; // 0.3W: parent's add threshold (0.5W) rejects it
            THEN("getOptimalBeadCount forces 1 wall (widening's own branch, not the parent's)")
            {
                // Parent Distributed returns 0 here (rem=0.3W < add 0.5W); widening's
                // "ret < 1 -> 1" branch is what turns it into 1.
                REQUIRE(strat->getOptimalBeadCount(W / 4) == 1); // exactly at min_input
                REQUIRE(strat->getOptimalBeadCount(thickness) == 1);
            }

            AND_WHEN("compute is called")
            {
                auto b = strat->compute(thickness, 1);
                THEN("a single centered wall is over-extruded up to min_output_width (0.5W)")
                {
                    REQUIRE(b.bead_widths == std::vector<coord_t>{ W / 2 });          // max(0.3W, 0.5W)
                    REQUIRE(b.toolpath_locations == std::vector<coord_t>{ thickness / 2 }); // centered
                    REQUIRE(b.left_over == 0);
                    // NOTE: no total_coverage == thickness here — widening intentionally
                    // over-extrudes (bead width 0.5W > feature thickness 0.3W).
                }
            }
        }

        WHEN("thickness >= optimal_width (1W)")
        {
            THEN("widening delegates to the parent strategy")
            {
                REQUIRE(strat->getOptimalBeadCount(W) == 1); // parent: naive=1, rem=0 -> 1

                auto b = strat->compute(W, 1);
                REQUIRE(b.bead_widths == std::vector<coord_t>{ W });
                REQUIRE(b.toolpath_locations == std::vector<coord_t>{ W / 2 });
                REQUIRE(b.left_over == 0);
                REQUIRE(total_coverage(b) == W);
            }
        }
    }
}

SCENARIO("Arachne: generated line widths are conserved and within [bead_width ± ε]", "[Arachne]")
{
    GIVEN("a DistributedBeadingStrategy with optimal_width = W")
    {
        auto strat = make_distributed(W);

        WHEN("thickness is an integer multiple of the line width (1x/2x/3x/4x)")
        {
            THEN("every generated line width is exactly W (ε = 0, exact integers) and width is conserved")
            {
                for (coord_t n : { coord_t(1), coord_t(2), coord_t(3), coord_t(4) }) {
                    const coord_t thickness = n * W;
                    auto          b         = strat->compute(thickness, n);
                    CAPTURE(n);

                    REQUIRE(b.bead_widths.size() == static_cast<size_t>(n));
                    for (coord_t width : b.bead_widths)
                        CHECK(width == W); // within [W - 0, W + 0]; CHECK to see all independent widths
                    REQUIRE(b.left_over == 0);
                    REQUIRE(total_coverage(b) == thickness);
                }
            }
        }

        WHEN("thickness is not an integer multiple (5.5W)")
        {
            const coord_t thickness = 5 * W + W / 2; // 5.5W
            auto          b         = strat->compute(thickness, 5);

            THEN("widths deviate from W but stay bounded, and width is conserved")
            {
                REQUIRE(b.bead_widths.size() == 5);
                for (coord_t width : b.bead_widths) {
                    CHECK(width >= W);    // never shrinks below the nominal bead
                    CHECK(width < 2 * W); // surplus (< W) can at most double a bead
                }
                REQUIRE(total_coverage(b) == thickness); // conservation is the core ±ε invariant
            }
        }
    }
}

// A long strip whose edge is almost straight, with shallow notches: the narrow internal solid infill
// outline of an OpenSCAD part, as FillConcentricInternal hands it to Arachne. Simplifying the edge meets
// nearly parallel lines whose intersection lies metres away; such a point must never replace a vertex.
TEST_CASE("Arachne toolpaths stay inside a nearly straight notched strip", "[Arachne][Regression]") {
    static const std::vector<std::pair<coord_t, coord_t>> coords = {
        {7087503, -23391709}, {7087132, -20561941}, {7086747, -20553248}, {7073628, -20405423},
        {7073626, -20392159}, {7086708, -20244320}, {7087091, -20235627}, {7086662, -16961945},
        {7086277, -16953252}, {7073158, -16805426}, {7073156, -16792162}, {7086238, -16644323},
        {7086621, -16635629}, {7086192, -13361943}, {7085807, -13353250}, {7072688, -13205426},
        {7072686, -13192162}, {7085768, -13044324}, {7086151, -13035631}, {7085722, -9761944},
        {7085337, -9753253}, {7072218, -9605425}, {7072216, -9592161}, {7085298, -9444322},
        {7085681, -9435629}, {7085253, -6161945}, {7084868, -6153252}, {7071749, -6005424},
        {7071747, -5992161}, {7084828, -5844323}, {7085211, -5835630}, {7084783, -2561944},
        {7084398, -2553251}, {7071279, -2405423}, {7071277, -2392160}, {7084358, -2244322},
        {7084741, -2235629}, {7084313, 1038057}, {7083928, 1046751}, {7070809, 1194575},
        {7070807, 1207839}, {7083888, 1355677}, {7084271, 1364370}, {7083843, 4638057},
        {7083458, 4646751}, {7070339, 4794575}, {7070337, 4807839}, {7083418, 4955677},
        {7083801, 4964370}, {7083372, 8238057}, {7082987, 8246750}, {7069868, 8394573},
        {7069866, 8407837}, {7082948, 8555676}, {7083331, 8564369}, {7082902, 11838056},
        {7082517, 11846749}, {7069398, 11994573}, {7069396, 12007837}, {7082478, 12155676},
        {7082861, 12164370}, {7082432, 15438057}, {7082047, 15446750}, {7068928, 15594573},
        {7068926, 15607837}, {7082008, 15755676}, {7082391, 15764369}, {7081962, 19038059},
        {7081577, 19046752}, {7068458, 19194574}, {7068456, 19207839}, {7081538, 19355678},
        {7081921, 19364372}, {7081495, 22594134}, {6593891, 22594071}, {6594318, 19358230},
        {6581172, 19201141}, {6594355, 19044073}, {6594788, 15758227}, {6581642, 15601139},
        {6594825, 15444071}, {6595258, 12158228}, {6582111, 12001139}, {6595295, 11844070},
        {6595728, 8558227}, {6582582, 8401139}, {6595765, 8244072}, {6596197, 4958229},
        {6583052, 4801135}, {6596236, 4644072}, {6596667, 1358228}, {6583522, 1201135},
        {6596706, 1044072}, {6597137, -2241771}, {6583992, -2398865}, {6597176, -2555929},
        {6597607, -5841771}, {6584462, -5998865}, {6597646, -6155929}, {6598078, -9441771},
        {6584931, -9598860}, {6598115, -9755930}, {6598548, -13041773}, {6585402, -13198861},
        {6598585, -13355929}, {6599018, -16641771}, {6585871, -16798860}, {6599055, -16955931},
        {6599488, -20241769}, {6586342, -20398858}, {6599525, -20555927}, {6599898, -23391773},
    };
    Polygon strip;
    for (const auto &[x, y] : coords)
        strip.points.emplace_back(x, y);
    // WallToolPaths keeps a reference to its outline, so the outline must outlive it.
    const Polygons outline{strip};

    // FillConcentricInternal's settings for a 0.4 mm nozzle, 0.4 mm lines at 0.2 mm layers.
    constexpr double nozzle_mm = 0.4, layer_height = 0.2;
    WallToolPathsParams params{};
    params.min_length_factor                = 0.5f;
    params.is_top_or_bottom_layer           = false;
    params.min_bead_width                   = static_cast<float>(0.85 * nozzle_mm);
    params.min_feature_size                 = static_cast<float>(0.25 * nozzle_mm);
    params.wall_transition_length           = 0.4f;
    params.wall_transition_angle            = 10.f;
    params.wall_transition_filter_deviation = static_cast<float>(0.25 * nozzle_mm);
    params.wall_distribution_count          = 1;

    const coord_t spacing     = scaled<coord_t>(Flow::rounded_rectangle_extrusion_spacing(0.4f, static_cast<float>(layer_height)));
    const Point   size        = strip.bounding_box().size();
    const size_t  inset_count = static_cast<size_t>(std::max(size.x(), size.y()) / spacing + 1);

    WallToolPaths wall_tool_paths(outline, spacing, spacing, inset_count, 0, layer_height, params);
    const std::vector<VariableWidthLines> &toolpaths = wall_tool_paths.getToolPaths();

    BoundingBox bounds = strip.bounding_box();
    bounds.offset(scaled<coord_t>(0.1));
    size_t junctions = 0;
    for (const VariableWidthLines &lines : toolpaths)
        for (const ExtrusionLine &line : lines)
            for (const ExtrusionJunction &junction : line) {
                ++junctions;
                CAPTURE(junction.p.x(), junction.p.y());
                REQUIRE(bounds.contains(junction.p));
            }
    CHECK(junctions > 0);
}
