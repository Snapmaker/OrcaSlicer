#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <sstream>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Fill/Fill.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/SVG.hpp"
#include "libslic3r/libslic3r.h"

#include "test_data.hpp"

using namespace Slic3r;

bool test_if_solid_surface_filled(const ExPolygon& expolygon, double flow_spacing, double angle = 0, double density = 1.0);

namespace {

ExPolygon make_square(double size = 100.0)
{
    Points pts = { Point::new_scale(0, 0), Point::new_scale(size, 0), Point::new_scale(size, size), Point::new_scale(0, size) };
    return ExPolygon(pts);
}

ExPolygon make_square_with_hole()
{
    Points sq = { Point::new_scale(0, 0), Point::new_scale(100, 0), Point::new_scale(100, 100), Point::new_scale(0, 100) };
    Points hl = { Point::new_scale(30, 30), Point::new_scale(70, 30), Point::new_scale(70, 70), Point::new_scale(30, 70) };
    return ExPolygon(sq, hl);
}

double paths_length(const Polylines &paths)
{
    double len = 0;
    for (const Polyline &p : paths)
        len += p.length();
    return len;
}

double paths_length_mm(const Polylines &paths) { return paths_length(paths) * SCALING_FACTOR; }
double area_mm2(const ExPolygon &e) { return area(e) * SCALING_FACTOR * SCALING_FACTOR; }

Polylines fill(const ExPolygon &e, const char *pattern, double spacing, double angle = 0.0, double density = 1.0, bool dont_adjust = true, int layer_id = 0)
{
    std::unique_ptr<Fill> filler(Fill::new_from_type(pattern));
    REQUIRE(filler != nullptr);
    filler->bounding_box = get_extents(e.contour);
    filler->spacing      = spacing;
    filler->angle        = float(angle);
    filler->layer_id     = layer_id;
    filler->z            = 0.2;
    FillParams fp;
    fp.density     = float(density);
    fp.dont_adjust = dont_adjust;
    Surface surface(stTop, e);
    return filler->fill_surface(&surface, fp);
}

double coverage_fraction(const ExPolygon &e, double spacing, const char *pattern)
{
    Polylines paths = fill(e, pattern, spacing, 0.0, 1.0, /*dont_adjust=*/false);
    Polygons grown;
    float line_offset = float(scale_(spacing / 2.0 + EPSILON));
    for (const Polyline &p : paths)
        polygons_append(grown, offset(p, line_offset));
    ExPolygons uncovered = diff_ex(offset(e, -float(0.2 * scale_(spacing))), grown, ApplySafetyOffset::Yes);
    const double scaled_flow_spacing = std::pow(scale_(spacing), 2);
    uncovered.erase(std::remove_if(uncovered.begin(), uncovered.end(),
                                   [scaled_flow_spacing](const ExPolygon &poly) { return poly.area() < scaled_flow_spacing; }),
                    uncovered.end());
    double uncovered_area = 0;
    for (const ExPolygon &p : uncovered)
        uncovered_area += p.area();
    const double region_area = area(offset(e, -float(0.2 * scale_(spacing))));
    return region_area > 0 ? 1.0 - uncovered_area / region_area : 1.0;
}

// Direction (in [0, PI)) of the longest segment across all paths. For line-based
// patterns the fill lines dominate, so this is the fill direction; a pattern whose
// longest segment is a connecting/linking move would mislead this heuristic.
double dominant_line_angle(const Polylines &paths)
{
    double best_len = -1, best_angle = 0;
    for (const Polyline &p : paths)
        for (size_t i = 1; i < p.points.size(); ++i) {
            Vec2d v = (p.points[i] - p.points[i - 1]).cast<double>();
            double len = v.norm();
            if (len > best_len) {
                best_len   = len;
                best_angle = std::fmod(std::abs(atan2(v.y(), v.x())), PI);
            }
        }
    return best_angle;
}

// Max distance (mm) between the end of one polyline and the start of the next —
// a monotonic (ordered) fill keeps consecutive lines adjacent, so this stays small.
double max_adjacent_jump(const Polylines &paths)
{
    double maxjump = 0;
    for (size_t i = 1; i < paths.size(); ++i)
        maxjump = std::max(maxjump, (paths[i].first_point() - paths[i - 1].last_point()).cast<double>().norm());
    return maxjump * SCALING_FACTOR; // scaled -> mm
}

} // namespace

#if 0
TEST_CASE("Fill: adjusted solid distance") {
    int surface_width = 250;
    int distance = Slic3r::Flow::solid_spacing(surface_width, 47);
    REQUIRE_THAT(distance, WithinRel(50, 0.001));
    REQUIRE(surface_width % distance == 0);
}
#endif

TEST_CASE("Fill: rectilinear continuity across shapes", "[Fill]") {
    std::unique_ptr<Slic3r::Fill> filler(Slic3r::Fill::new_from_type("rectilinear"));
    filler->angle = float(-(PI)/2.0);
	FillParams fill_params;
	filler->spacing = 5;
	fill_params.dont_adjust = true;
	//fill_params.endpoints_overlap = false;
	fill_params.density = float(filler->spacing / 50.0);

    auto test = [&filler, &fill_params] (const ExPolygon& poly) -> Slic3r::Polylines {
        Slic3r::Surface surface(stTop, poly);
        return filler->fill_surface(&surface, fill_params);
    };

    SECTION("Square") {
        Slic3r::Points test_set;
        test_set.reserve(4);
        std::vector<Vec2d> points {Vec2d(0,0), Vec2d(100,0), Vec2d(100,100), Vec2d(0,100)};
        for (size_t i = 0; i < 4; ++i) {
            std::transform(points.cbegin()+i, points.cend(),   std::back_inserter(test_set), [] (const Vec2d& a) -> Point { return Point::new_scale(a.x(), a.y()); } ); 
            std::transform(points.cbegin(), points.cbegin()+i, std::back_inserter(test_set), [] (const Vec2d& a) -> Point { return Point::new_scale(a.x(), a.y()); } );
            Slic3r::Polylines paths = test(Slic3r::ExPolygon(test_set));
            REQUIRE(paths.size() == 1); // one continuous path

            // This spacing/density setup (5 / 0.1) yields a single fill pass spanning the
            // full 100mm square (measured 99.5mm — one pass inset from the boundary).
            REQUIRE_THAT(unscale<double>(paths[0].length()), WithinRel(99.5, 1e-2));

            test_set.clear();
        }
    }
    SECTION("Diamond with endpoints on grid") {
        std::vector<Vec2d> points {Vec2d(0,0), Vec2d(100,0), Vec2d(150,50), Vec2d(100,100), Vec2d(0,100), Vec2d(-50,50)};
        Slic3r::Points test_set;
        test_set.reserve(6);
        std::transform(points.cbegin(), points.cend(),   std::back_inserter(test_set), [] (const Vec2d& a) -> Point { return Point::new_scale(a.x(), a.y()); } );
        Slic3r::Polylines paths = test(Slic3r::ExPolygon(test_set));
        REQUIRE(paths.size() == 1); // one continuous path
    }

    SECTION("Square with hole") {
        std::vector<Vec2d> square {Vec2d(0,0), Vec2d(100,0), Vec2d(100,100), Vec2d(0,100)};
        std::vector<Vec2d> hole {Vec2d(25,25), Vec2d(75,25), Vec2d(75,75), Vec2d(25,75) };
        std::reverse(hole.begin(), hole.end());

        Slic3r::Points test_hole;
        Slic3r::Points test_square;

        std::transform(square.cbegin(), square.cend(), std::back_inserter(test_square), [] (const Vec2d& a) -> Point { return Point::new_scale(a.x(), a.y()); } );
        std::transform(hole.cbegin(), hole.cend(), std::back_inserter(test_hole), [] (const Vec2d& a) -> Point { return Point::new_scale(a.x(), a.y()); } );

        for (double angle : {-(PI/2.0), -(PI/4.0), -(PI), PI/2.0, PI}) {
            for (double spacing : {25.0, 5.0, 7.5, 8.5}) {
				fill_params.density = float(filler->spacing / spacing);
                filler->angle = float(angle);
                ExPolygon e(test_square, test_hole);
                Slic3r::Polylines paths = test(e);
#if 0
				{
					BoundingBox bbox = get_extents(e);
					SVG svg("c:\\data\\temp\\square_with_holes.svg", bbox);
					svg.draw(e);
					svg.draw(paths);
					svg.Close();
				}
#endif
                REQUIRE((paths.size() >= 1 && paths.size() <= 3));
                // paths don't cross hole
                REQUIRE(diff_pl(paths, offset(e, float(SCALED_EPSILON*10))).size() == 0);
            }
        }
    }
    SECTION("Regression: Missing infill segments in some rare circumstances") {
        filler->angle = float(PI/4.0);
		fill_params.dont_adjust = false;
        filler->spacing = 0.654498;
        //filler->endpoints_overlap = unscale(359974);
		fill_params.density = 1;
        filler->layer_id = 66;
        filler->z = 20.15;

        Slic3r::Points points {Point(25771516,14142125),Point(14142138,25771515),Point(2512749,14142131),Point(14142125,2512749)};
        Slic3r::Polylines paths = test(Slic3r::ExPolygon(points));
        REQUIRE(paths.size() == 1); // one continuous path
    }

    SECTION("Rotated Square") {
        Slic3r::Points square { Point::new_scale(0,0), Point::new_scale(50,0), Point::new_scale(50,50), Point::new_scale(0,50)};
        Slic3r::ExPolygon expolygon(square);
        std::unique_ptr<Slic3r::Fill> filler(Slic3r::Fill::new_from_type("rectilinear"));
		filler->bounding_box = get_extents(expolygon.contour);
        filler->angle = 0;
        
        Surface surface(stTop, expolygon);
        auto flow = Slic3r::Flow(0.69f, 0.4f, 0.50f);

		FillParams fill_params;
		fill_params.density = 1.0;
		filler->spacing = flow.spacing();

        for (auto angle : { 0.0, 45.0}) {
            surface.expolygon.rotate(angle, Point(0,0));
            Polylines paths = filler->fill_surface(&surface, fill_params);
            REQUIRE(paths.size() == 1);
        }
    }

    #if 0   // Disabled temporarily due to precission issues on the Mac VM
    SECTION("Solid surface fill") {
        Slic3r::Points points {
            Point::new_scale(6883102, 9598327.01296997),
            Point::new_scale(6883102, 20327272.01297),
            Point::new_scale(3116896, 20327272.01297),
            Point::new_scale(3116896, 9598327.01296997) 
        };
        Slic3r::ExPolygon expolygon(points);
         
        REQUIRE(test_if_solid_surface_filled(expolygon, 0.55) == true);
        for (size_t i = 0; i <= 20; ++i)
        {
            expolygon.scale(1.05);
            REQUIRE(test_if_solid_surface_filled(expolygon, 0.55) == true);
        }
    }
    #endif

    SECTION("Solid surface fill") {
        Slic3r::Points points {
                Slic3r::Point(59515297,5422499),Slic3r::Point(59531249,5578697),Slic3r::Point(59695801,6123186),
                Slic3r::Point(59965713,6630228),Slic3r::Point(60328214,7070685),Slic3r::Point(60773285,7434379),
                Slic3r::Point(61274561,7702115),Slic3r::Point(61819378,7866770),Slic3r::Point(62390306,7924789),
                Slic3r::Point(62958700,7866744),Slic3r::Point(63503012,7702244),Slic3r::Point(64007365,7434357),
                Slic3r::Point(64449960,7070398),Slic3r::Point(64809327,6634999),Slic3r::Point(65082143,6123325),
                Slic3r::Point(65245005,5584454),Slic3r::Point(65266967,5422499),Slic3r::Point(66267307,5422499),
                Slic3r::Point(66269190,8310081),Slic3r::Point(66275379,17810072),Slic3r::Point(66277259,20697500),
                Slic3r::Point(65267237,20697500),Slic3r::Point(65245004,20533538),Slic3r::Point(65082082,19994444),
                Slic3r::Point(64811462,19488579),Slic3r::Point(64450624,19048208),Slic3r::Point(64012101,18686514),
                Slic3r::Point(63503122,18415781),Slic3r::Point(62959151,18251378),Slic3r::Point(62453416,18198442),
                Slic3r::Point(62390147,18197355),Slic3r::Point(62200087,18200576),Slic3r::Point(61813519,18252990),
                Slic3r::Point(61274433,18415918),Slic3r::Point(60768598,18686517),Slic3r::Point(60327567,19047892),
                Slic3r::Point(59963609,19493297),Slic3r::Point(59695865,19994587),Slic3r::Point(59531222,20539379),
                Slic3r::Point(59515153,20697500),Slic3r::Point(58502480,20697500),Slic3r::Point(58502480,5422499)
        };
        Slic3r::ExPolygon expolygon(points);
         
        REQUIRE(test_if_solid_surface_filled(expolygon, 0.55) == true);
        REQUIRE(test_if_solid_surface_filled(expolygon, 0.55, PI/2.0) == true);
    }
    SECTION("Solid surface fill") {
        Slic3r::Points points {
            Point::new_scale(0,0),Point::new_scale(98,0),Point::new_scale(98,10), Point::new_scale(0,10)
        };
        Slic3r::ExPolygon expolygon(points);
         
        REQUIRE(test_if_solid_surface_filled(expolygon, 0.5, 45.0, 0.99) == true);
    }
}

TEST_CASE("Fill patterns: no bleed outside the region or into a hole", "[Fill]")
{
    const char *patterns[] = { "gyroid", "honeycomb", "3dhoneycomb", "tpmsd", "tpmsfk", "concentric", "crosshatch", "monotonicline", "hilbertcurve", "archimedeanchords", "octagramspiral" };
    const double spacing = 0.5;

    for (const char *pattern : patterns) {
        DYNAMIC_SECTION(pattern)
        {
            // Plain square: the paths must not bleed outside.
            ExPolygon e = make_square();
            Polylines paths = fill(e, pattern, spacing, 0.0, 1.0);
            REQUIRE_FALSE(paths.empty());
            CHECK(diff_pl(paths, offset(e, float(SCALED_EPSILON * 10))).empty());

            // Square with a hole: the paths must not pierce into the hole.
            ExPolygon holed = make_square_with_hole();
            Polylines hole_paths = fill(holed, pattern, spacing, 0.0, 1.0);
            REQUIRE_FALSE(hole_paths.empty());
            CHECK(diff_pl(hole_paths, offset(holed, float(SCALED_EPSILON * 10))).empty());
        }
    }
}

TEST_CASE("Fill patterns: coverage at full density", "[Fill]")
{
    const char *patterns[] = { "gyroid", "honeycomb", "3dhoneycomb", "tpmsd", "tpmsfk", "concentric", "crosshatch", "monotonicline", "hilbertcurve", "archimedeanchords", "octagramspiral" };
    const double spacing = 0.5;

    for (const char *pattern : patterns) {
        DYNAMIC_SECTION(pattern)
        {
            ExPolygon e = make_square();
            double frac = coverage_fraction(e, spacing, pattern);
            // Full-density fill should cover most of the region. Measured on a 100mm
            // square: line/loop patterns ~0.995..1.0, TPMS (3D porous) ~0.93..0.95.
            CHECK(frac > 0.9);
        }
    }
}

TEST_CASE("Fill patterns: extrusion length grows with density", "[Fill]")
{
    const char *patterns[] = { "gyroid", "honeycomb", "3dhoneycomb", "tpmsd", "tpmsfk", "concentric", "crosshatch", "monotonicline", "hilbertcurve", "archimedeanchords", "octagramspiral" };
    const double spacing = 0.5;

    for (const char *pattern : patterns) {
        DYNAMIC_SECTION(pattern)
        {
            ExPolygon e = make_square();
            double l02 = paths_length_mm(fill(e, pattern, spacing, 0.0, 0.2));
            double l10 = paths_length_mm(fill(e, pattern, spacing, 0.0, 1.0));
            REQUIRE(l02 > 0);
            REQUIRE(l10 > 0);
            CHECK(l10 > l02); // denser fill -> more extrusion length
        }
    }
}

TEST_CASE("Fill patterns: straight-line patterns follow area * density / spacing", "[Fill]")
{
    // Only straight-line patterns obey length ~ area * density / spacing cleanly.
    // honeycomb (hexagonal walls) and crosshatch (crossing diagonals) have extra
    // length whose spacing semantics differ, so they are covered by the monotonic
    // "length grows with density" test instead.
    const char *patterns[] = { "rectilinear", "monotonicline" };
    const double spacing = 0.5;

    for (const char *pattern : patterns) {
        DYNAMIC_SECTION(pattern)
        {
            ExPolygon e = make_square();
            const double a = area_mm2(e);
            for (double density : { 0.2, 0.5, 1.0 }) {
                Polylines paths = fill(e, pattern, spacing, 0.0, density, true);
                const double expected = a * density / spacing;
                const double actual   = paths_length_mm(paths);
                CAPTURE(density);
                CHECK_THAT(actual, WithinRel(expected, 0.05));
            }
        }
    }
}

TEST_CASE("Fill patterns: monotonicline lines are ordered without long jumps", "[Fill]")
{
    // monotonicline keeps each fill line as its own polyline; consecutive lines must
    // be adjacent (no long backtracking). Note: (a) ipMonotonic ("monotonic") connects
    // the lines into one path and is degenerate on a convex square (identical to
    // rectilinear), so it is not asserted here; (b) a holed/multi-region fill has
    // inevitable long jumps across the hole, so this max-jump criterion only applies
    // to a single convex region — a holed case would need a gap-skipping or median
    // criterion instead.
    for (double angle : { 0.0, PI / 2.0 }) {
        DYNAMIC_SECTION("angle " << angle)
        {
            ExPolygon e = make_square();
            Polylines paths = fill(e, "monotonicline", 0.5, angle, 1.0);
            REQUIRE(paths.size() > 10);

            // Measured jump == spacing (0.5mm); a scrambled ordering would jump ~100mm.
            CHECK(max_adjacent_jump(paths) < 5.0 * 0.5);
        }
    }
}

TEST_CASE("Fill patterns: fill direction rotates 90 degrees across layers", "[Fill]")
{
    const char *patterns[] = { "rectilinear", "monotonicline" };
    for (const char *pattern : patterns) {
        DYNAMIC_SECTION(pattern)
        {
            ExPolygon e = make_square();
            double d0 = dominant_line_angle(fill(e, pattern, 0.5, 0.0, 1.0, true, 0));
            double d1 = dominant_line_angle(fill(e, pattern, 0.5, 0.0, 1.0, true, 1));
            double diff = std::abs(d0 - d1);
            if (diff > PI / 2) diff = PI - diff;
            CHECK_THAT(diff, WithinAbs(PI / 2.0, 0.1));
        }
    }
}

/*
{
    my $collection = Slic3r::Polyline::Collection->new(
            Slic3r::Polyline->new([0,15], [0,18], [0,20]),
            Slic3r::Polyline->new([0,10], [0,8], [0,5]),
            );
    is_deeply
        [ map $_->[Y], map @$_, @{$collection->chained_path_from(Slic3r::Point->new(0,30), 0)} ],
        [20, 18, 15, 10, 8, 5],
        'chained path';
}

{
    my $collection = Slic3r::Polyline::Collection->new(
            Slic3r::Polyline->new([4,0], [10,0], [15,0]),
            Slic3r::Polyline->new([10,5], [15,5], [20,5]),
            );
    is_deeply
        [ map $_->[X], map @$_, @{$collection->chained_path_from(Slic3r::Point->new(30,0), 0)} ],
        [reverse 4, 10, 15, 10, 15, 20],
        'chained path';
}

{
    my $collection = Slic3r::ExtrusionPath::Collection->new(
            map Slic3r::ExtrusionPath->new(polyline => $_, role => 0, mm3_per_mm => 1),
            Slic3r::Polyline->new([0,15], [0,18], [0,20]),
            Slic3r::Polyline->new([0,10], [0,8], [0,5]),
            );
    is_deeply
        [ map $_->[Y], map @{$_->polyline}, @{$collection->chained_path_from(Slic3r::Point->new(0,30), 0)} ],
        [20, 18, 15, 10, 8, 5],
        'chained path';
}

{
    my $collection = Slic3r::ExtrusionPath::Collection->new(
            map Slic3r::ExtrusionPath->new(polyline => $_, role => 0, mm3_per_mm => 1),
            Slic3r::Polyline->new([15,0], [10,0], [4,0]),
            Slic3r::Polyline->new([10,5], [15,5], [20,5]),
            );
    is_deeply
        [ map $_->[X], map @{$_->polyline}, @{$collection->chained_path_from(Slic3r::Point->new(30,0), 0)} ],
        [reverse 4, 10, 15, 10, 15, 20],
        'chained path';
}

for my $pattern (qw(rectilinear honeycomb hilbertcurve concentric)) {
    my $config = Slic3r::Config->new_from_defaults;
    $config->set('fill_pattern', $pattern);
    $config->set('external_fill_pattern', $pattern);
    $config->set('perimeters', 1);
    $config->set('skirts', 0);
    $config->set('fill_density', 20);
    $config->set('layer_height', 0.05);
    $config->set('perimeter_extruder', 1);
    $config->set('infill_extruder', 2);
    my $print = Slic3r::Test::init_print('20mm_cube', config => $config, scale => 2);
    ok my $gcode = Slic3r::Test::gcode($print), "successful $pattern infill generation";
    my $tool = undef;
    my @perimeter_points = my @infill_points = ();
    Slic3r::GCode::Reader->new->parse($gcode, sub {
            my ($self, $cmd, $args, $info) = @_;

            if ($cmd =~ /^T(\d+)/) {
            $tool = $1;
            } elsif ($cmd eq 'G1' && $info->{extruding} && $info->{dist_XY} > 0) {
            if ($tool == $config->perimeter_extruder-1) {
            push @perimeter_points, Slic3r::Point->new_scale($args->{X}, $args->{Y});
            } elsif ($tool == $config->infill_extruder-1) {
            push @infill_points, Slic3r::Point->new_scale($args->{X}, $args->{Y});
            }
            }
            });
    my $convex_hull = convex_hull(\@perimeter_points);
    ok !(defined first { !$convex_hull->contains_point($_) } @infill_points), "infill does not exceed perimeters ($pattern)";
}

{
    my $config = Slic3r::Config->new_from_defaults;
    $config->set('infill_only_where_needed', 1);
    $config->set('bottom_solid_layers', 0);
    $config->set('infill_extruder', 2);
    $config->set('infill_extrusion_width', 0.5);
    $config->set('fill_density', 40);
    $config->set('cooling', 0);                 # for preventing speeds from being altered
        $config->set('first_layer_speed', '100%');  # for preventing speeds from being altered

        my $test = sub {
            my $print = Slic3r::Test::init_print('pyramid', config => $config);

            my $tool = undef;
            my @infill_extrusions = ();  # array of polylines
                Slic3r::GCode::Reader->new->parse(Slic3r::Test::gcode($print), sub {
                        my ($self, $cmd, $args, $info) = @_;

                        if ($cmd =~ /^T(\d+)/) {
                        $tool = $1;
                        } elsif ($cmd eq 'G1' && $info->{extruding} && $info->{dist_XY} > 0) {
                        if ($tool == $config->infill_extruder-1) {
                        push @infill_extrusions, Slic3r::Line->new_scale(
                                [ $self->X, $self->Y ],
                                [ $info->{new_X}, $info->{new_Y} ],
                                );
                        }
                        }
                        });
            return 0 if !@infill_extrusions;  # prevent calling convex_hull() with no points

                my $convex_hull = convex_hull([ map $_->pp, map @$_, @infill_extrusions ]);
            return unscale unscale sum(map $_->area, @{offset([$convex_hull], scale(+$config->infill_extrusion_width/2))});
        };

    my $tolerance = 5;  # mm^2

        $config->set('solid_infill_below_area', 0);
    ok $test->() < $tolerance,
       'no infill is generated when using infill_only_where_needed on a pyramid';

    $config->set('solid_infill_below_area', 70);
    ok abs($test->() - $config->solid_infill_below_area) < $tolerance,
       'infill is only generated under the forced solid shells';
}

{
    my $config = Slic3r::Config->new_from_defaults;
    $config->set('skirts', 0);
    $config->set('perimeters', 1);
    $config->set('fill_density', 0);
    $config->set('top_solid_layers', 0);
    $config->set('bottom_solid_layers', 0);
    $config->set('solid_infill_below_area', 20000000);
    $config->set('solid_infill_every_layers', 2);
    $config->set('perimeter_speed', 99);
    $config->set('external_perimeter_speed', 99);
    $config->set('cooling', 0);
    $config->set('first_layer_speed', '100%');

    my $print = Slic3r::Test::init_print('20mm_cube', config => $config);
    my %layers_with_extrusion = ();
    Slic3r::GCode::Reader->new->parse(Slic3r::Test::gcode($print), sub {
            my ($self, $cmd, $args, $info) = @_;

            if ($cmd eq 'G1' && $info->{dist_XY} > 0 && $info->{extruding}) {
            if (($args->{F} // $self->F) != $config->perimeter_speed*60) {
            $layers_with_extrusion{$self->Z} = ($args->{F} // $self->F);
            }
            }
            });

    ok !%layers_with_extrusion,
       "solid_infill_below_area and solid_infill_every_layers are ignored when fill_density is 0";
}

{
    my $config = Slic3r::Config->new_from_defaults;
    $config->set('skirts', 0);
    $config->set('perimeters', 3);
    $config->set('fill_density', 0);
    $config->set('layer_height', 0.2);
    $config->set('first_layer_height', 0.2);
    $config->set('nozzle_diameter', [0.35]);
    $config->set('infill_extruder', 2);
    $config->set('solid_infill_extruder', 2);
    $config->set('infill_extrusion_width', 0.52);
    $config->set('solid_infill_extrusion_width', 0.52);
    $config->set('initial_layer_line_width', 0);

    my $print = Slic3r::Test::init_print('A', config => $config);
    my %infill = ();  # Z => [ Line, Line ... ]
        my $tool = undef;
    Slic3r::GCode::Reader->new->parse(Slic3r::Test::gcode($print), sub {
            my ($self, $cmd, $args, $info) = @_;

            if ($cmd =~ /^T(\d+)/) {
            $tool = $1;
            } elsif ($cmd eq 'G1' && $info->{extruding} && $info->{dist_XY} > 0) {
            if ($tool == $config->infill_extruder-1) {
            my $z = 1 * $self->Z;
            $infill{$z} ||= [];
            push @{$infill{$z}}, Slic3r::Line->new_scale(
                    [ $self->X, $self->Y ],
                    [ $info->{new_X}, $info->{new_Y} ],
                    );
            }
            }
            });
    my $grow_d = scale($config->infill_extrusion_width)/2;
    my $layer0_infill = union([ map @{$_->grow($grow_d)}, @{ $infill{0.2} } ]);
    my $layer1_infill = union([ map @{$_->grow($grow_d)}, @{ $infill{0.4} } ]);
    my $diff = diff($layer0_infill, $layer1_infill);
    $diff = offset2_ex($diff, -$grow_d, +$grow_d);
    $diff = [ grep { $_->area > 2*(($grow_d*2)**2) } @$diff ];
    is scalar(@$diff), 0, 'no missing parts in solid shell when fill_density is 0';
}

{
    # GH: #2697
    my $config = Slic3r::Config->new_from_defaults;
    $config->set('perimeter_extrusion_width', 0.72);
    $config->set('top_infill_extrusion_width', 0.1);
    $config->set('infill_extruder', 2);         # in order to distinguish infill
        $config->set('solid_infill_extruder', 2);   # in order to distinguish infill

        my $print = Slic3r::Test::init_print('20mm_cube', config => $config);
    my %infill = ();  # Z => [ Line, Line ... ]
        my %other  = ();  # Z => [ Line, Line ... ]
        my $tool = undef;
    Slic3r::GCode::Reader->new->parse(Slic3r::Test::gcode($print), sub {
            my ($self, $cmd, $args, $info) = @_;

            if ($cmd =~ /^T(\d+)/) {
            $tool = $1;
            } elsif ($cmd eq 'G1' && $info->{extruding} && $info->{dist_XY} > 0) {
            my $z = 1 * $self->Z;
            my $line = Slic3r::Line->new_scale(
                    [ $self->X, $self->Y ],
                    [ $info->{new_X}, $info->{new_Y} ],
                    );
            if ($tool == $config->infill_extruder-1) {
            $infill{$z} //= [];
            push @{$infill{$z}}, $line;
            } else {
            $other{$z} //= [];
            push @{$other{$z}}, $line;
            }
            }
            });
    my $top_z = max(keys %infill);
    my $top_infill_grow_d = scale($config->top_infill_extrusion_width)/2;
    my $top_infill = union([ map @{$_->grow($top_infill_grow_d)}, @{ $infill{$top_z} } ]);
    my $perimeters_grow_d = scale($config->perimeter_extrusion_width)/2;
    my $perimeters = union([ map @{$_->grow($perimeters_grow_d)}, @{ $other{$top_z} } ]);
    my $covered = union_ex([ @$top_infill, @$perimeters ]);
    my @holes = map @{$_->holes}, @$covered;
    ok sum(map unscale unscale $_->area*-1, @holes) < 1, 'no gaps between top solid infill and perimeters';
}
*/

bool test_if_solid_surface_filled(const ExPolygon& expolygon, double flow_spacing, double angle, double density)
{
    std::unique_ptr<Slic3r::Fill> filler(Slic3r::Fill::new_from_type("rectilinear"));
	filler->bounding_box = get_extents(expolygon.contour);
    filler->angle = float(angle);

	Flow flow(float(flow_spacing), 0.4f, float(flow_spacing));
	filler->spacing = flow.spacing();

	FillParams fill_params;
	fill_params.density = float(density);
	fill_params.dont_adjust = false;

	Surface surface(stBottom, expolygon);
	Slic3r::Polylines paths = filler->fill_surface(&surface, fill_params);

    // check whether any part was left uncovered
    Polygons grown_paths;
    grown_paths.reserve(paths.size());

    // figure out what is actually going on here re: data types
    float line_offset = float(scale_(filler->spacing / 2.0 + EPSILON));
    std::for_each(paths.begin(), paths.end(), [line_offset, &grown_paths] (const Slic3r::Polyline& p) {
        polygons_append(grown_paths, offset(p, line_offset));
    });

	// Shrink the initial expolygon a bit, this simulates the infill / perimeter overlap that we usually apply.
    ExPolygons uncovered = diff_ex(offset(expolygon, - float(0.2 * scale_(flow_spacing))), grown_paths, ApplySafetyOffset::Yes);

    // ignore very small dots
    const double scaled_flow_spacing = std::pow(scale_(flow_spacing), 2);
    uncovered.erase(std::remove_if(uncovered.begin(), uncovered.end(), [scaled_flow_spacing](const ExPolygon& poly) { return poly.area() < scaled_flow_spacing; }), uncovered.end());

#if 0
	if (! uncovered.empty()) {
		BoundingBox bbox = get_extents(expolygon.contour);
		bbox.merge(get_extents(uncovered));
		bbox.merge(get_extents(grown_paths));
		SVG svg("c:\\data\\temp\\test_if_solid_surface_filled.svg", bbox);
		svg.draw(expolygon);
		svg.draw(uncovered, "red");
		svg.Close();
	}
#endif

    return uncovered.empty(); // solid surface is fully filled
}
