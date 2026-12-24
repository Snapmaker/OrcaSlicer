#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Surface.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

using namespace Slic3r;

namespace {

ExPolygon make_rect(coord_t min_x, coord_t min_y, coord_t max_x, coord_t max_y)
{
    return ExPolygon{Point(min_x, min_y), Point(max_x, min_y), Point(max_x, max_y), Point(min_x, max_y)};
}

ExPolygon rectangle(coord_t width, coord_t height) { return make_rect(0, 0, width, height); }

Polylines run_fill(InfillPattern      pattern,
                   const ExPolygon&   expoly,
                   const BoundingBox& object_bbox,
                   double             spacing,
                   double             overlap,
                   float              angle,
                   size_t             layer_id,
                   float              density,
                   float              anchor_length,
                   float              anchor_length_max,
                   int                multiline = 1,
                   coordf_t           z         = 0.8,
                   ExtrusionRole      role      = erInternalInfill)
{
    std::unique_ptr<Fill> filler(Fill::new_from_type(pattern));
    filler->spacing  = spacing;
    filler->overlap  = overlap;
    filler->angle    = angle;
    filler->layer_id = layer_id;
    filler->z        = z;
    filler->set_bounding_box(object_bbox);

    Surface    surface(stInternal, expoly);
    FillParams params;
    params.pattern                 = pattern;
    params.density                 = density;
    params.multiline               = multiline;
    params.anchor_length           = anchor_length;
    params.anchor_length_max       = anchor_length_max;
    params.extrusion_role          = role;
    params.lateral_lattice_angle_1 = -45.;
    params.lateral_lattice_angle_2 = 45.;
    if (pattern == ipGrid)
        params.can_reverse = false;

    return filler->fill_surface(&surface, params);
}

size_t grid_path_count(coord_t width, coord_t height, const Point& center, float angle, float density, float anchor_max = 20.f)
{
    const Point       extent(100000000, 100000000);
    const BoundingBox bbox(center - extent, center + extent);
    return run_fill(ipGrid, rectangle(width, height), bbox, 0.4, 0.1, angle, 0, density, 1.f, anchor_max).size();
}

bool contains_segment(const Points& pts, const Point& a, const Point& b)
{
    for (size_t i = 1; i < pts.size(); ++i)
        if ((pts[i - 1] == a && pts[i] == b) || (pts[i - 1] == b && pts[i] == a))
            return true;
    return false;
}

} // namespace

TEST_CASE("Prioritize a full infill connection over partial anchors", "[Fill][ConnectInfill][Regression]")
{
    // The middle line has a shorter arc on one side and a longer arc on the other.
    // Exercise both the old 0.01 mm band and a difference smaller than the projection tolerance.
    for (coord_t delta : {3000, 10}) {
        CAPTURE(delta);
        const coord_t middle = 3000000 + delta;
        Polylines     lines;
        for (coord_t x : std::array<coord_t, 3>{1000000, middle, 5000000})
            lines.emplace_back(Point(x, 0), Point(x, 10000000));

        FillParams params;
        params.extrusion_role    = erInternalInfill;
        params.pattern           = ipGrid;
        params.can_reverse       = false;
        params.anchor_length     = 1.f;
        params.anchor_length_max = 2.f;
        Polylines result;
        Fill::connect_infill(std::move(lines), rectangle(10000000, 10000000), result, 0.4, params);
        REQUIRE(result.size() == 2);
        CHECK(std::any_of(result.begin(), result.end(), [middle](const Polyline& pl) {
            return contains_segment(pl.points, Point(middle, 0), Point(5000000, 0)) ||
                   contains_segment(pl.points, Point(middle, 10000000), Point(5000000, 10000000));
        }));
    }
}

TEST_CASE("The anchor limit is exclusive even in the fallback pass", "[Fill][ConnectInfill][Regression]")
{
    FillParams params;
    params.extrusion_role    = erInternalInfill;
    params.anchor_length_max = 2.f;
    for (bool dont_sort : {false, true})
        for (float anchor : {0.f, 1.f})
            for (coord_t gap : {1999999, 2000000, 2000001}) {
                CAPTURE(dont_sort, anchor, gap);
                params.dont_sort     = dont_sort;
                params.anchor_length = anchor;
                Polylines lines;
                for (coord_t x : std::array<coord_t, 2>{1000000, 1000000 + gap})
                    lines.emplace_back(Point(x, 0), Point(x, 10000000));
                Polylines out;
                Fill::connect_infill(std::move(lines), rectangle(10000000, 10000000), out, 0.4, params);
                CHECK(out.size() == (gap < 2000000 ? 1 : 2));
            }
}

TEST_CASE("Coincident infill endpoints do not extrude a complete contour", "[Fill][ConnectInfill][Regression]")
{
    const Point a(2000000, 10000000), b(5000000, 0), c(8000000, 10000000);
    FillParams  params;
    params.extrusion_role    = erInternalInfill;
    params.anchor_length     = 0.f;
    params.anchor_length_max = 2.f;
    for (bool dont_sort : {false, true}) {
        CAPTURE(dont_sort);
        params.dont_sort = dont_sort;
        Polylines lines{Polyline(a, b), Polyline(b, c)}, out;
        Fill::connect_infill(std::move(lines), rectangle(10000000, 10000000), out, 0.4, params);
        REQUIRE(out.size() == 1);
        CHECK(out.front().size() == 3);
        CHECK(contains_segment(out.front().points, a, b));
        CHECK(contains_segment(out.front().points, b, c));
    }
}

TEST_CASE("Equal fallback gaps try both directions without closing a loop", "[Fill][ConnectInfill][Regression]")
{
    // At x = 3 the previous vertex belongs to the same polyline. Only x = 5 can be joined.
    Polylines  lines{Polyline{Point(3000000, 0), Point(3000000, 5000000), Point(1000000, 5000000), Point(1000000, 0)},
                    Polyline{Point(5000000, 0), Point(5000000, 10000000)}};
    FillParams params;
    params.extrusion_role    = erInternalInfill;
    params.dont_sort         = true;
    params.anchor_length     = 1.f;
    params.anchor_length_max = 2.5f;
    Polylines out;
    Fill::connect_infill(std::move(lines), rectangle(10000000, 10000000), out, 0.4, params);
    REQUIRE(out.size() == 1);
    CHECK(contains_segment(out.front().points, Point(3000000, 0), Point(5000000, 0)));
}

TEST_CASE("Disabled infill connection appends the original lines in order", "[Fill][ConnectInfill][Regression]")
{
    const Polyline first{Point(3000000, 0), Point(3000000, 10000000)};
    const Polyline second{Point(3020000, 0), Point(3020000, 10000000)};
    const Polyline existing{Point(0, 0), Point(0, 10000000)};
    for (float limit : {0.f, 0.04f}) {
        CAPTURE(limit);
        FillParams params;
        params.pattern           = ipTpmsFK;
        params.extrusion_role    = erInternalInfill;
        params.anchor_length     = 0.f;
        params.anchor_length_max = limit;
        Polylines out{existing};
        Fill::connect_infill(Polylines{first, second}, rectangle(10000000, 10000000), out, 0.4, params);
        REQUIRE(out.size() == 3);
        CHECK(out[0].points == existing.points);
        CHECK(out[1].points == first.points);
        CHECK(out[2].points == second.points);
    }
}

TEST_CASE("Only reorder near-equal arcs when their full span fits the tolerance", "[Fill][ConnectInfill][Regression]")
{
    // Six gaps are 2 mm + {0,1,2,3,4,5} * step. In exact order, bottom 01 and top 23
    // block both middle links. Sweep order links bottom 01, bottom 23 and top 12.
    for (coord_t step : {10, 60}) {
        CAPTURE(step);
        Polylines lines;
        lines.emplace_back(Point(1000000, 0), Point(1000000, 10000000));
        lines.emplace_back(Point(3000000, 0), Point(3000000 + 2 * step, 10000000));
        lines.emplace_back(Point(5000000 + 4 * step, 0), Point(5000000 + 7 * step, 10000000));
        lines.emplace_back(Point(7000000 + 7 * step, 0), Point(7000000 + 8 * step, 10000000));
        for (ExtrusionRole role : {erInternalInfill, erSupportMaterial, erTopSolidInfill, erBridgeInfill}) {
            CAPTURE(int(role));
            FillParams params;
            params.extrusion_role    = role;
            params.density           = 0.15f;
            params.anchor_length     = 1.f;
            params.anchor_length_max = 10.f;
            Polylines result;
            Fill::connect_infill(Polylines(lines), rectangle(10000000, 10000000), result, 0.4, params);
            CHECK(result.size() == (role == erInternalInfill && step == 10 ? 1 : 2));
        }
    }
}

TEST_CASE("Grid keeps nearby endpoints when a single path would move both ends away", "[Fill][ConnectInfill][Regression]")
{
    // Already offset U1 boundaries. These dimensions expose long travels at entry and exit.
    const double spacing = 0.407079637050629;
    auto         check   = [&](coord_t x, coord_t y, float limit) {
        const BoundingBox bbox(Point(-x, -y), Point(x, y));
        const ExPolygon   poly{Point(x, y), Point(-x, y), Point(-x, -y), Point(x, -y)};
        for (size_t layer : {0, 1}) {
            CAPTURE(x, y, limit, layer);
            const Polylines out = run_fill(ipGrid, poly, bbox, spacing, 0.5 * spacing, float(M_PI / 4.), layer, 0.15f, float(4 * spacing),
                                                     limit);
            CHECK(out.size() == 2);
        }
    };
    check(14049657, 63049657, 20.f);
    check(53732762, 109381515, 3.84f);
}

TEST_CASE("Fixed direction connections must account for travel between distinct paths", "[Fill][ConnectInfill][Regression]")
{
    // Three paths can be traversed with 12 mm of travel. Merging two forces a 20 mm move.
    const coord_t bottom[] = {1000000, 7000005, 9000012, 15000016, 21000024};
    const coord_t top[]    = {1000000, 3000006, 5000007, 11000009, 13000012};
    Polylines     lines, out;
    for (size_t i = 0; i < std::size(bottom); ++i)
        lines.emplace_back(Point(bottom[i], 0), Point(top[i], 50000000));
    FillParams params;
    params.pattern           = ipGrid;
    params.extrusion_role    = erInternalInfill;
    params.can_reverse       = false;
    params.anchor_length     = 0.f;
    params.anchor_length_max = 5.f;
    Fill::connect_infill(std::move(lines), rectangle(25000000, 50000000), out, 0.4, params);
    CHECK(out.size() == 3);
}

TEST_CASE("U1 15 percent Grid with 3.84 mm anchor limit avoids regression", "[Fill][ConnectInfill][Regression]")
{
    // The 3.84 mm reproduction is 151.585 mm wide. The 150 mm model from
    // the original issue does not straddle this limit. Use the offset boundary.
    constexpr coord_t side = 74842157;
    const BoundingBox bbox(Point(-75792500, -75792500), Point(75792500, 75792500));
    const ExPolygon   poly{Point(side, side), Point(-side, side), Point(-side, -side), Point(side, -side)};
    const double      spacing = 0.407079637050629;
    const Polylines   out = run_fill(ipGrid, poly, bbox, spacing, spacing * 0.5, float(M_PI / 4.), 3, 0.15f, float(4. * spacing), 3.84f);
    REQUIRE_FALSE(out.empty());
    CHECK(out.size() <= 21);
    // Compare with the unconnected fill. Even a short boundary hook may have
    // small changes in both coordinates after rotating back into model space.
    const Polylines original = run_fill(ipGrid, poly, bbox, spacing, spacing * 0.5, float(M_PI / 4.), 3, 0.15f, 0.f, 0.f);
    REQUIRE(original.size() == 78);
    for (const Polyline& line : original) {
        REQUIRE(line.size() == 2);
        CHECK(std::any_of(out.begin(), out.end(), [&line](const Polyline& path) {
            return contains_segment(path.points, line.points.front(), line.points.back());
        }));
    }
}

TEST_CASE("Reversible triangles keep long connections after a small boundary shift", "[Fill][ConnectInfill][Regression]")
{
    const double      spacing = 0.407079637050629;
    const BoundingBox bbox(Point(-75000000, -75000000), Point(75000000, 75000000));
    for (coord_t shift : {0, 5}) {
        CAPTURE(shift);
        const ExPolygon poly{Point(74253196, 74253196), Point(-74253196 + shift, 74253196), Point(-74253196 + shift, -74253196 + shift),
                             Point(74253196, -74253196 + shift)};
        const Polylines out = run_fill(ipTriangles, poly, bbox, spacing, 0., float(M_PI / 6.), 3, 0.15f, float(4. * spacing), 20.f);
        REQUIRE(out.size() == 2);
    }
}

TEST_CASE("Keep Grid regression rectangles connected", "[Fill][ConnectInfill][Regression]")
{
    SECTION("2 by 3 grid across 1-unit boundary shift")
    {
        for (coord_t width : {6589999, 6590000}) {
            CAPTURE(width);
            CHECK(grid_path_count(width, 9790000, Point(1695000, 4895000), -float(M_PI / 2.), 0.25f) == 1);
        }
    }

    SECTION("45 degree grid on 30 by 20 mm rectangle")
    {
        CHECK(grid_path_count(30000000, 20000000, Point(15000000, 10000000), float(M_PI / 4.), 0.2f) == 1);
    }

    SECTION("150 by 150 mm 15 percent grid with 20 mm anchor limit")
    {
        const BoundingBox bbox(Point(-75000000, -75000000), Point(75000000, 75000000));
        const ExPolygon   poly    = make_rect(-74253196, -74253196, 74253196, 74253196);
        const double      spacing = 0.407079637050629;
        const Polylines   out     = run_fill(ipGrid, poly, bbox, spacing, 0.0, float(M_PI / 4.), 3, 0.15f, float(4. * spacing), 20.f);
        CHECK(out.size() == 1);
    }
}

TEST_CASE("Connect the 78 grid lines captured from issue 7211768137", "[Fill][ConnectInfill][Regression]")
{
    constexpr coord_t side           = 74049657;
    const coord_t     endpoints[][4] = {
        {74049657, -71793708, 71793707, -74049657},   {74049657, -64117741, 64117741, -74049657},
        {74049656, -56441775, 56441774, -74049657},   {74049656, -48765808, 48765808, -74049657},
        {74049656, -41089842, 41089841, -74049657},   {74049657, -33413874, 33413875, -74049657},
        {74049657, -25737908, 25737909, -74049657},   {74049657, -18061941, 18061942, -74049657},
        {74049657, -10385975, 10385976, -74049657},   {74049657, -2710008, 2710009, -74049657},
        {74049657, 4965958, -4965957, -74049657},     {74049657, 12641925, -12641924, -74049657},
        {74049657, 20317891, -20317891, -74049657},   {74049657, 27993858, -27993857, -74049657},
        {74049657, 35669825, -35669824, -74049657},   {74049657, 43345792, -43345789, -74049656},
        {74049657, 51021758, -51021756, -74049656},   {74049657, 58697725, -58697723, -74049656},
        {74049657, 66373691, -66373689, -74049657},   {74049656, 74049657, -74049656, -74049657},
        {66373689, 74049657, -74049657, -66373691},   {58697723, 74049656, -74049657, -58697725},
        {51021756, 74049656, -74049657, -51021758},   {43345789, 74049656, -74049657, -43345792},
        {35669824, 74049657, -74049657, -35669825},   {27993857, 74049657, -74049657, -27993858},
        {20317891, 74049657, -74049657, -20317891},   {12641924, 74049657, -74049657, -12641925},
        {4965957, 74049657, -74049657, -4965958},     {-2710009, 74049657, -74049657, 2710008},
        {-10385976, 74049657, -74049657, 10385975},   {-18061942, 74049657, -74049657, 18061941},
        {-25737909, 74049657, -74049657, 25737908},   {-33413875, 74049657, -74049657, 33413874},
        {-41089841, 74049657, -74049656, 41089842},   {-48765808, 74049657, -74049656, 48765808},
        {-56441774, 74049657, -74049656, 56441775},   {-64117741, 74049657, -74049657, 64117741},
        {-71793707, 74049657, -74049657, 71793708},   {71793707, 74049657, 74049657, 71793708},
        {64117740, 74049656, 74049657, 64117742},     {56441772, 74049656, 74049657, 56441777},
        {48765804, 74049657, 74049657, 48765812},     {41089836, 74049657, 74049657, 41089847},
        {33413868, 74049657, 74049657, 33413882},     {25737900, 74049657, 74049657, 25737917},
        {18061932, 74049657, 74049657, 18061951},     {10385965, 74049656, 74049657, 10385986},
        {2709997, 74049657, 74049657, 2710020},       {-4965971, 74049657, 74049657, -4965945},
        {-12641939, 74049657, 74049657, -12641910},   {-20317907, 74049657, 74049657, -20317875},
        {-27993875, 74049657, 74049657, -27993840},   {-35669843, 74049657, 74049657, -35669805},
        {-43345811, 74049657, 74049656, -43345770},   {-51021778, 74049657, 74049657, -51021736},
        {-58697746, 74049657, 74049657, -58697701},   {-66373714, 74049657, 74049657, -66373666},
        {-74049657, 74049632, 74049657, -74049632},   {-74049657, 66373666, 66373714, -74049657},
        {-74049657, 58697701, 58697746, -74049657},   {-74049657, 51021736, 51021778, -74049657},
        {-74049656, 43345770, 43345811, -74049657},   {-74049657, 35669805, 35669843, -74049657},
        {-74049657, 27993840, 27993875, -74049657},   {-74049657, 20317875, 20317907, -74049657},
        {-74049657, 12641910, 12641939, -74049657},   {-74049657, 4965945, 4965971, -74049657},
        {-74049657, -2710020, -2709997, -74049657},   {-74049657, -10385986, -10385965, -74049656},
        {-74049657, -18061951, -18061932, -74049657}, {-74049657, -25737917, -25737900, -74049657},
        {-74049657, -33413882, -33413868, -74049657}, {-74049657, -41089847, -41089836, -74049657},
        {-74049657, -48765812, -48765804, -74049657}, {-74049657, -56441777, -56441772, -74049656},
        {-74049657, -64117742, -64117740, -74049656}, {-74049657, -71793708, -71793707, -74049657},
    };
    Points     corners{Point(side, side), Point(-side, side), Point(-side, -side), Point(side, -side)};
    FillParams params;
    params.extrusion_role    = erInternalInfill;
    params.pattern           = ipGrid;
    params.can_reverse       = false;
    params.density           = 0.075f;
    params.anchor_length     = 1.6283185482f;
    params.anchor_length_max = 20.f;
    for (int i = 0; i < 4; ++i) {
        CAPTURE(i);
        Polylines lines;
        for (const auto& e : endpoints)
            lines.emplace_back(Point(e[0], e[1]), Point(e[2], e[3]));
        Polylines out;
        Fill::connect_infill(std::move(lines), ExPolygon(corners), out, 0.407079637051, params);
        REQUIRE(out.size() == 1);
        size_t        covered = 0;
        const Points& pts     = out.front().points;
        for (const auto& e : endpoints)
            if (contains_segment(pts, Point(e[0], e[1]), Point(e[2], e[3])))
                ++covered;
        CHECK(covered == 78);
        std::rotate(corners.begin(), corners.begin() + 1, corners.end());
    }
}

TEST_CASE("Sparse connection does not fragment infill across patterns and boundary shifts", "[Fill][ConnectInfill]")
{
    struct PatternSpec
    {
        const char*   name;
        InfillPattern pattern;
        int           multiline;
        float         angle_deg;
        size_t        layer_id;
    };

    const std::array<PatternSpec, 18> patterns{{
        {"grid", ipGrid, 1, 45.f, 3},
        {"triangles", ipTriangles, 1, 0.f, 3},
        {"stars", ipStars, 1, 0.f, 3},
        {"cubic", ipCubic, 1, 45.f, 23},
        {"quartercubic", ipQuarterCubic, 1, 45.f, 3},
        {"honeycomb", ipHoneycomb, 1, 75.f, 3},
        {"3dhoneycomb", ip3DHoneycomb, 1, 45.f, 4},
        {"lateral_honeycomb", ipLateralHoneycomb, 1, 45.f, 11},
        {"lateral_lattice", ipLateralLattice, 1, 45.f, 4},
        {"crosshatch", ipCrossHatch, 1, 45.f, 12},
        {"gyroid", ipGyroid, 1, 15.f, 6},
        {"tpmsd", ipTpmsD, 1, 45.f, 6},
        {"tpmsfk", ipTpmsFK, 1, 45.f, 3},
        {"hilbertcurve", ipHilbertCurve, 1, 30.f, 3},
        {"archimedeanchords", ipArchimedeanChords, 1, 45.f, 3},
        {"octagramspiral", ipOctagramSpiral, 1, 45.f, 3},
        {"rectilinear_x2", ipRectilinear, 2, 15.f, 3},
        {"alignedrectilinear_x2", ipAlignedRectilinear, 2, 60.f, 3},
    }};

    const double      spacing    = 0.407079637050629;
    const float       anchor_len = float(4. * spacing);
    const BoundingBox bbox150(Point(-75000000, -75000000), Point(75000000, 75000000));
    const ExPolygon   poly150_c1 = make_rect(-74253191, -74253191, 74253196, 74253196);
    const ExPolygon   poly150_c2 = make_rect(-74253196, -74253196, 74253196, 74253196);
    const BoundingBox bbox80(Point(-40000000, -40000000), Point(40000000, 40000000));
    const ExPolygon   poly80 = make_rect(-39253196, -39253196, 39253196, 39253196);
    const BoundingBox bbox150x20(Point(-75000000, -10000000), Point(75000000, 10000000));
    const ExPolygon   poly150x20 = make_rect(-74253196, -9253196, 74253196, 9253196);

    for (const PatternSpec& spec : patterns) {
        CAPTURE(spec.name);
        const float    angle_rad = float(spec.angle_deg * M_PI / 180.);
        const coordf_t z         = 0.25 + 0.2 * double(spec.layer_id);
        for (float anchor_max : {3.84f, 20.f}) {
            CAPTURE(anchor_max);
            auto check = [&](const ExPolygon& poly, const BoundingBox& bbox) {
                CAPTURE(poly.contour.points.front().x(), poly.contour.points.front().y());
                auto fill = [&](ExtrusionRole role) {
                    return run_fill(spec.pattern, poly, bbox, spacing, 0.0, angle_rad, spec.layer_id, 0.15f, anchor_len, anchor_max,
                                    spec.multiline, z, role);
                };
                // The same generator with no sparse extrusion role keeps exact arc-length order.
                const Polylines exact = fill(erNone);
                const Polylines out   = fill(erInternalInfill);
                REQUIRE_FALSE(out.empty());
                CHECK(out.size() <= exact.size());
                for (const Polyline& pl : out) {
                    CHECK(pl.size() >= 2);
                    CHECK(pl.length() > 0.);
                }
            };
            check(poly150_c1, bbox150);
            check(poly150_c2, bbox150);
            check(poly80, bbox80);
            check(poly150x20, bbox150x20);
        }
    }
}

TEST_CASE("Lateral lattice straddling anchor_length_max preserves baseline path count", "[Fill][ConnectInfill][Regression]")
{
    const BoundingBox bbox(Point(-75000000, -75000000), Point(75000000, 75000000));
    const ExPolygon   poly    = make_rect(-74253196, -74253196, 74253196, 74253196);
    const double      spacing = 0.407079637050629;
    const Polylines   out = run_fill(ipLateralLattice, poly, bbox, spacing, 0.0, float(30. * M_PI / 180.), 5, 0.1627f, float(4. * spacing),
                                     2.89f, 1, 1.25);
    REQUIRE(!out.empty());
    // MR !877 27a3320b34 regressed this case from 41 paths to 55 paths.
    CHECK(out.size() <= 41);
}
