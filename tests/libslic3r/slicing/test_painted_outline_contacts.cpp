#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Slicing/PaintedOutlineContacts.hpp"
#include "libslic3r/format.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

Polygon rectangle(coord_t x0, coord_t y0, coord_t x1, coord_t y1) { return Polygon{Points{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}}; }

Polygon hole(coord_t x0, coord_t y0, coord_t x1, coord_t y1)
{
    Polygon out = rectangle(x0, y0, x1, y1);
    out.reverse();
    return out;
}

// Pairs of holes as the outline preparation produced them on two layers of a painted model.
// A vertex of the first hole lies less than half a scaled unit beyond an edge of the second one,
// so the two rings cross each other twice within a few nanometres.
struct CrossingHoles
{
    Points first, second;
};

const CrossingHoles crossing_holes[] = {{{{-5745662, 25549547},
                                          {-5755237, 25570958},
                                          {-5803601, 25558222},
                                          {-5810573, 25666241},
                                          {-5796592, 25728358},
                                          {-5665796, 25734715},
                                          {-5653664, 25658555},
                                          {-5669051, 25551562},
                                          {-5683665, 25549519}},
                                         {{-6127981, 25549721},
                                          {-6143694, 25626434},
                                          {-6109128, 25627753},
                                          {-6103208, 25688958},
                                          {-5866673, 25722545},
                                          {-5863439, 25713194},
                                          {-5808063, 25725025},
                                          {-5815553, 25549579}}},
                                        {{{6560084, 23050983},
                                          {6503351, 23092652},
                                          {6502709, 23100722},
                                          {6431421, 23099703},
                                          {6417484, 23285982},
                                          {6429964, 23354870},
                                          {6495206, 23341966},
                                          {6518479, 23320878},
                                          {6556844, 23278932},
                                          {6556118, 23229675},
                                          {6629424, 23221401},
                                          {6629514, 23208950},
                                          {6635338, 23240623},
                                          {6779717, 23226755},
                                          {6775124, 23101755},
                                          {6735916, 23104548},
                                          {6731591, 23075869},
                                          {6670239, 23087797},
                                          {6640640, 23009015}},
                                         {{6231941, 23291240},
                                          {6328905, 23281125},
                                          {6417446, 23290935},
                                          {6418750, 23122758},
                                          {6347918, 23116376},
                                          {6347619, 23108853},
                                          {6219512, 23094085}}}};

// A plate reaching 2 mm beyond the holes on every side.
ExPolygon plate_with(const CrossingHoles& holes)
{
    BoundingBox bbox(holes.first);
    bbox.merge(BoundingBox(holes.second));
    bbox.offset(scale_(2.));
    ExPolygon plate(rectangle(bbox.min.x(), bbox.min.y(), bbox.max.x(), bbox.max.y()));
    plate.holes = {Polygon(holes.first), Polygon(holes.second)};
    return plate;
}

bool has_point(const Polygon& polygon, const Point& point)
{
    return std::find(polygon.points.begin(), polygon.points.end(), point) != polygon.points.end();
}

} // namespace

TEST_CASE("Outlines without close contacts are left untouched", "[PaintPreparation][PaintOutlineContacts]")
{
    ExPolygon plate(rectangle(0, 0, 10000000, 10000000));
    // The second hole stays five units away from the first one and from the border of the plate.
    plate.holes = {hole(1000000, 1000000, 2000000, 2000000), hole(2000005, 1000000, 3000000, 2000000), hole(5, 5000000, 1000000, 6000000)};
    ExPolygons before = {plate, ExPolygon(rectangle(10000005, 0, 12000000, 10000000))};
    ExPolygons after  = before;

    REQUIRE_FALSE(has_inexact_outline_contacts(before));
    const OutlineContactStats stats = make_outline_contacts_exact(after);
    CHECK(stats.exact);
    CHECK_FALSE(stats.modified());
    CHECK(after == before);
}

TEST_CASE("The outline sweep includes the tolerance boundary along either axis", "[PaintPreparation][PaintOutlineContacts]")
{
    const bool    horizontal = GENERATE(false, true);
    const coord_t gap        = GENERATE(PaintedOutlineContactTolerance, PaintedOutlineContactTolerance + 1);
    CAPTURE(horizontal, gap);

    // The boxes of the long edges have identical starts along one axis and are separated along the sweep axis.
    auto strip = [horizontal](coord_t start) {
        return ExPolygon(horizontal ? rectangle(-5000000, start, 5000000, start + 100000) :
                                      rectangle(start, -5000000, start + 100000, 5000000));
    };
    ExPolygons       outlines{strip(100000 + gap), strip(-200000), strip(0)};
    const ExPolygons before       = outlines;
    const bool       should_merge = gap == PaintedOutlineContactTolerance;
    CHECK(has_inexact_outline_contacts(outlines) == should_merge);
    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    REQUIRE(stats.exact);
    CHECK(stats.modified() == should_merge);
    CHECK(outlines.size() == (should_merge ? 2 : 3));
    if (!should_merge)
        CHECK(outlines == before);
    CHECK_FALSE(has_inexact_outline_contacts(outlines));
    CHECK_FALSE(make_outline_contacts_exact(outlines).modified());
}

TEST_CASE("A vertex poking through an edge by less than a unit becomes a shared vertex", "[PaintPreparation][PaintOutlineContacts]")
{
    const CrossingHoles& holes       = GENERATE(from_range(std::begin(crossing_holes), std::end(crossing_holes)));
    ExPolygons           outlines    = {plate_with(holes)};
    const double         area_before = area(outlines);
    REQUIRE(has_inexact_outline_contacts(outlines));

    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    CHECK(stats.exact);
    CHECK(stats.split_segments == 1);
    CHECK(stats.merged_vertices == 0);
    CHECK(stats.rebuilds == 0);
    CHECK_FALSE(has_inexact_outline_contacts(outlines));

    REQUIRE(outlines.size() == 1);
    REQUIRE(outlines.front().holes.size() == 2);
    const Polygon &first = outlines.front().holes[0], &second = outlines.front().holes[1];
    // One hole is unchanged, the other one gained the vertex they now share.
    CHECK(first.size() + second.size() == holes.first.size() + holes.second.size() + 1);
    size_t shared = 0;
    for (const Point& point : first.points)
        shared += has_point(second, point);
    CHECK(shared == 1);
    // An edge moved by less than a unit.
    CHECK_THAT(area(outlines), WithinAbs(area_before, 1e6));
}

TEST_CASE("Vertices closer than the tolerance are merged", "[PaintPreparation][PaintOutlineContacts]")
{
    ExPolygon plate(rectangle(0, 0, 10000000, 10000000));
    // The corner of the second hole ends three units away from a corner of the first one,
    // and the first hole has an edge only two units long.
    Polygon first = hole(1000000, 1000000, 2000000, 2000000);
    first.points.insert(first.points.begin() + 1, first.points.front() + Point(2, 0));
    plate.holes         = {first, hole(2000003, 2000000, 3000000, 3000000)};
    ExPolygons outlines = {plate};
    REQUIRE(has_inexact_outline_contacts(outlines));

    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    CHECK(stats.exact);
    CHECK(stats.merged_vertices == 2);
    CHECK(stats.rebuilds == 0);
    CHECK_FALSE(has_inexact_outline_contacts(outlines));
    REQUIRE(outlines.size() == 1);
    REQUIRE(outlines.front().holes.size() == 2);
    CHECK(outlines.front().holes[0].size() == 4);
    CHECK(outlines.front().holes[1].size() == 4);
    CHECK(has_point(outlines.front().holes[1], Point(2000000, 2000000)));
}

TEST_CASE("A chain of nearby vertices merges at the smallest point", "[PaintPreparation][PaintOutlineContacts]")
{
    // The outer tips are eight units apart. Only the middle tip is within tolerance of both.
    ExPolygons outlines{ExPolygon(Polygon{{8, 0}, {108, -50}, {108, 50}}), ExPolygon(Polygon{{4, 0}, {54, 100}, {-46, 100}}),
                        ExPolygon(Polygon{{0, 0}, {-100, 50}, {-100, -50}})};
    const auto stats = make_outline_contacts_exact(outlines);
    REQUIRE(stats.exact);
    CHECK(stats.merged_vertices == 2);
    REQUIRE(outlines.size() == 3);
    for (const auto& outline : outlines)
        CHECK(has_point(outline.contour, Point(0, 0)));
    CHECK_FALSE(make_outline_contacts_exact(outlines).modified());
}

TEST_CASE("Holes separated by a wall thinner than the tolerance are united", "[PaintPreparation][PaintOutlineContacts]")
{
    ExPolygon plate(rectangle(0, 0, 10000000, 10000000));
    // Two units of wall along a whole edge.
    plate.holes         = {hole(1000000, 1000000, 2000000, 2000000), hole(2000002, 1000000, 3000000, 2000000)};
    ExPolygons outlines = {plate};
    REQUIRE(has_inexact_outline_contacts(outlines));

    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    CHECK(stats.exact);
    CHECK(stats.rebuilds == 1);
    CHECK_FALSE(has_inexact_outline_contacts(outlines));
    REQUIRE(outlines.size() == 1);
    REQUIRE(outlines.front().holes.size() == 1);
    CHECK_THAT(outlines.front().holes.front().area(), WithinAbs(-2000000. * 1000000., 1.));
}

TEST_CASE("Rings that really overlap are united", "[PaintPreparation][PaintOutlineContacts]")
{
    ExPolygon plate(rectangle(0, 0, 10000000, 10000000));
    // The second hole reaches a micron into the first one, and half a millimetre beyond the plate.
    plate.holes         = {hole(1000000, 1000000, 2000000, 2000000), hole(1999000, 1500000, 3000000, 2500000),
                           hole(9500000, 4000000, 10500000, 5000000)};
    ExPolygons outlines = {plate};
    REQUIRE(has_inexact_outline_contacts(outlines));

    const OutlineContactStats stats = make_outline_contacts_exact(outlines);
    CHECK(stats.exact);
    CHECK(stats.rebuilds == 1);
    CHECK_FALSE(has_inexact_outline_contacts(outlines));
    REQUIRE(outlines.size() == 1);
    // The overlapping holes became one, the hole across the border became a notch of the contour.
    CHECK(outlines.front().holes.size() == 1);
    // Plate, minus both overlapping holes counted once, minus the half of the third hole inside the plate.
    const double expected = 1e14 - (1e12 + 1.001e12 - 1000. * 500000.) - 500000. * 1000000.;
    CHECK_THAT(area(outlines), WithinAbs(expected, 1.));
}

static std::vector<ColoredLines> paint_plate(const ExPolygon& plate)
{
    // The left half of the border of the plate is painted with one color, the right half with another one.
    const BoundingBox         bbox   = get_extents(plate.contour);
    const coord_t             middle = bbox.center().x();
    std::vector<ColoredLines> contours;
    for (const Polygon& ring : to_polygons(plate)) {
        const bool   border = contours.empty();
        ColoredLines contour;
        Points       points = ring.points;
        if (border) {
            // Split the bottom and the top edge of the plate where the color changes.
            REQUIRE(points.size() == 4);
            points = {points[0], Point(middle, points[0].y()), points[1], points[2], Point(middle, points[2].y()), points[3]};
        }
        for (size_t i = 0; i < points.size(); ++i) {
            const Line line(points[i], points[(i + 1) % points.size()]);
            const int  color = !border ? 0 : (line.a.x() + line.b.x()) / 2 < middle ? 1 : 2;
            contour.push_back({line, color, int(contours.size()), int(i)});
        }
        contours.emplace_back(std::move(contour));
    }
    return contours;
}

TEST_CASE("Paint segmentation rejects a Voronoi diagram that rotation could not repair", "[PaintSegmentation][Voronoi]")
{
    // Deliberately bypass outline preparation. These two pairs previously produced overlapping and unpainted regions.
    const CrossingHoles& holes    = GENERATE(from_range(std::begin(crossing_holes), std::end(crossing_holes)));
    const auto           contours = paint_plate(plate_with(holes));
    CHECK_THROWS_AS(segment_painted_contours(contours, 3), SlicingError);
}

TEST_CASE("Paint segmentation errors identify the failing object and include raft layers", "[PaintSegmentation][Voronoi]")
{
    const int raft_layers = GENERATE(0, 3);
    Model     model;
    for (int i = 0; i < 2; ++i) {
        ModelObject* object = model.add_object();
        object->add_volume(make_cube(10., 10., 2.));
        object->add_instance()->set_offset(Vec3d(20. * i, 0., 0.));
        object->ensure_on_bed();
    }
    auto config = DynamicPrintConfig::full_print_config();
    config.set("raft_layers", raft_layers);
    Print print;
    print.set_status_silent();
    print.apply(model, config);
    REQUIRE(print.objects().size() == 2);
    PrintObject* target = print.get_object(1);
    target->slice();
    REQUIRE(target->layer_count() > 0);
    const Layer* layer = target->get_layer(0);

    try {
        segment_painted_contours(paint_plate(plate_with(crossing_holes[0])), 3, layer);
        FAIL("Expected an invalid Voronoi diagram");
    } catch (const SlicingError& error) {
        // Match the lookup used by the slicing error notification's Jump to action.
        CHECK(print.get_object(ObjectID(error.objectId())) == target);
        const std::string message = error.what();
        CHECK(message.find(format("Layer %1% (Z = %2% mm)", raft_layers + 1, layer->print_z)) != std::string::npos);
    }
}

TEST_CASE("Holes crossing by a fraction of a nanometre keep the painted colors apart", "[PaintSegmentation][PaintOutlineContacts][Voronoi]")
{
    const CrossingHoles& holes    = GENERATE(from_range(std::begin(crossing_holes), std::end(crossing_holes)));
    ExPolygons           outlines = {plate_with(holes)};
    REQUIRE(make_outline_contacts_exact(outlines).exact);
    REQUIRE(outlines.size() == 1);

    const std::vector<ExPolygons> regions = segment_painted_contours(paint_plate(outlines.front()), 3);
    REQUIRE(regions.size() == 3);

    ExPolygons combined;
    for (const ExPolygons& region : regions)
        append(combined, region);
    const double area_tolerance = sqr(double(scale_(0.001)));
    const double total          = area(outlines);
    CHECK(area(diff_ex(outlines, union_ex(combined))) <= area_tolerance);
    CHECK_THAT(area(regions[0]) + area(regions[1]) + area(regions[2]), WithinAbs(total, area_tolerance));
    CHECK(area(intersection_ex(regions[1], regions[2])) <= area_tolerance);
    CHECK(area(intersection_ex(regions[0], regions[1])) <= area_tolerance);
    CHECK(area(intersection_ex(regions[0], regions[2])) <= area_tolerance);
    // The plate is symmetric apart from the holes, each painted half gets a bit over a third of it.
    CHECK(area(regions[1]) > 0.33 * total);
    CHECK(area(regions[2]) > 0.33 * total);
    CHECK_THAT(area(regions[1]), WithinAbs(area(regions[2]), 0.02 * total));
}

// A 50 mm square with collinear color transitions captured at Z = 81.45 mm.
TEST_CASE("Paint segmentation preserves dense colors on a square", "[PaintSegmentation][Voronoi]")
{
    const int    scale_x    = GENERATE(1, 2);
    const int    sites[][3] = {{25000000, 25000000, 2},   {22951561, 25000000, 4},   {20996094, 25000000, 2},   {18947655, 25000000, 3},
                               {16992188, 25000000, 2},   {10939842, 25000000, 4},   {8984375, 25000000, 2},    {6935936, 25000000, 3},
                               {4980469, 25000000, 2},    {-1071877, 25000000, 4},   {-2932030, 25000000, 2},   {-4980469, 25000000, 3},
                               {-6982422, 25000000, 2},   {-12988281, 25000000, 4},  {-14990234, 25000000, 2},  {-16992188, 25000000, 3},
                               {-18994141, 25000000, 2},  {-25000000, 25000000, 2},  {-25000000, 22998047, 4},  {-25000000, 20996094, 2},
                               {-25000000, 18994141, 3},  {-25000000, 16992188, 2},  {-25000000, 10986328, 4},  {-25000000, 8984375, 2},
                               {-25000000, 6982422, 3},   {-25000000, 4980469, 2},   {-25000000, -1071877, 4},  {-25000000, -2932030, 2},
                               {-25000000, -4980469, 3},  {-25000000, -6935935, 2},  {-25000000, -12988281, 4}, {-25000000, -14943748, 2},
                               {-25000000, -16992188, 3}, {-25000000, -18947655, 2}, {-25000000, -25000000, 2}, {-19011198, -25000000, 3},
                               {-16992188, -25000000, 2}, {-14991405, -25000000, 4}, {-12988281, -25000000, 2}, {-6983593, -25000000, 3},
                               {-4980469, -25000000, 2},  {-2979687, -25000000, 4},  {-1024220, -25000000, 2},  {4980469, -25000000, 3},
                               {6983593, -25000000, 2},   {8984375, -25000000, 4},   {10987499, -25000000, 2},  {16992188, -25000000, 3},
                               {18995312, -25000000, 2},  {20996094, -25000000, 4},  {22996876, -25000000, 2},  {25000000, -25000000, 2},
                               {25000000, -18995312, 3},  {25000000, -16992188, 2},  {25000000, -14991405, 4},  {25000000, -12988281, 2},
                               {25000000, -6983593, 3},   {25000000, -4980469, 2},   {25000000, -2979687, 4},   {25000000, -1024220, 2},
                               {25000000, 4980469, 3},    {25000000, 6983593, 2},    {25000000, 8984375, 4},    {25000000, 10987499, 2},
                               {25000000, 16992188, 3},   {25000000, 18995312, 2},   {25000000, 20996094, 4},   {25000000, 22996876, 2}};
    ColoredLines ring;
    for (size_t i = 0; i < std::size(sites); ++i) {
        const auto &a = sites[i], &b = sites[(i + 1) % std::size(sites)];
        ring.push_back({Line(Point(a[0] * scale_x, a[1]), Point(b[0] * scale_x, b[1])), a[2], 0, int(i)});
    }
    const auto regions = segment_painted_contours({ring}, 5);
    REQUIRE(regions.size() == 5);
    const ExPolygons expected{ExPolygon(rectangle(-25000000 * scale_x, -25000000, 25000000 * scale_x, 25000000))};
    ExPolygons       covered;
    for (const auto& region : regions) {
        CHECK(intersection_ex(covered, region).empty());
        append(covered, region);
    }
    CHECK(diff_ex(expected, covered).empty());
    CHECK(diff_ex(covered, expected).empty());
    for (const auto& line : ring) {
        const Point sample = (line.line.midpoint().cast<double>() * 0.999).cast<coord_t>();
        CHECK(std::any_of(regions[line.color].begin(), regions[line.color].end(), [&](const ExPolygon& p) { return p.contains(sample); }));
    }
}

TEST_CASE("Dense paint transitions on a square retain every side", "[PaintSegmentation][Voronoi]")
{
    // Captured 50 mm square. Each row follows one side, starting at the upper right.
    constexpr coord_t half          = 25000000;
    constexpr coord_t starts[4][25] = {
        {25000000,  22998047,  20996094,  18994141,  16992188,  14990234,  12988281, 10986328, 8984375,
         6982422,   4980469,   2978516,   1025391,   -1025390,  -2978515,  -4980469, -6982422, -8984375,
         -10986328, -12988281, -14990234, -16992188, -18994141, -20996094, -22998047},
        {25000000,  22998047,  20996094,  18994141,  16992188,  14990234,  12988281, 10986328, 8984375,
         6982422,   4980469,   2978516,   1025391,   -1025390,  -2978515,  -4980469, -6982422, -8984375,
         -10986328, -12988281, -14990234, -16992188, -18994141, -20996094, -22998047},
        {-25000000, -22998926, -20996094, -18995314, -16992188, -14991406, -12988281, -10987500, -8984375,
         -6983594,  -4980469,  -2979688,  -1000977,  1006252,   2952343,   4980469,   6956248,   8984375,
         10960155,  12988281,  14964062,  16992188,  18967968,  20996094,  22971874},
        {-25000000, -22971874, -20996094, -19013279, -16992188, -15009373, -12988281, -11005466, -8984375,
         -7001560,  -4980469,  -2997654,  -1051563,  1006252,   2952343,   4980469,   6956248,   8984375,
         10960155,  12988281,  14964062,  16992188,  18967968,  20996094,  22971874},
    };
    Points points;
    for (int side = 0; side < 4; ++side)
        for (coord_t pos : starts[side])
            points.emplace_back(side % 2 ? (side == 1 ? -half : half) : pos, side % 2 ? pos : (side == 0 ? half : -half));

    ColoredLines ring;
    for (size_t i = 0; i < points.size(); ++i)
        ring.push_back({Line(points[i], points[(i + 1) % points.size()]), int(i % 3), 0, int(i)});
    const auto regions = segment_painted_contours({ring}, 3);
    REQUIRE(regions.size() == 3);
    ExPolygons combined;
    for (const auto& region : regions) {
        CHECK(intersection_ex(combined, region).empty());
        append(combined, region);
    }
    const ExPolygons expected{ExPolygon(Polygon(points))};
    CHECK(diff_ex(expected, combined).empty());
    CHECK(diff_ex(combined, expected).empty());
    for (const auto& span : ring) {
        Point probe = span.line.midpoint();
        probe.x() -= probe.x() == half ? 1000 : probe.x() == -half ? -1000 : 0;
        probe.y() -= probe.y() == half ? 1000 : probe.y() == -half ? -1000 : 0;
        const auto& region = regions[span.color];
        CHECK(std::any_of(region.begin(), region.end(), [&](const ExPolygon& p) { return p.contains(probe); }));
    }
}
