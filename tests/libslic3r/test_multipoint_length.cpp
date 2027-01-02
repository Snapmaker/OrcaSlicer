#include <catch2/catch_test_macros.hpp>
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Polygon.hpp"
#include <cstdint>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace Slic3r;

namespace {
uint64_t length_bits(double value)
{
    static_assert(sizeof(value) == sizeof(uint64_t));
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

double legacy_virtual_length(const MultiPoint& value)
{
    const Lines& lines  = value.lines();
    double       result = 0;
    for (auto it = lines.cbegin(); it != lines.cend(); ++it)
        result += it->length();
    return result;
}

void check_length(const MultiPoint& value) { REQUIRE(length_bits(value.length()) == length_bits(legacy_virtual_length(value))); }

class CustomPolyline final : public Polyline
{
public:
    using Polyline::Polyline;
    Lines lines() const override { return {Line(points[1], points[3]), Line(points[0], points[2]), Line(points[3], points[0])}; }
};
} // namespace

TEST_CASE("Polyline length preserves legacy ordered Line arithmetic bit for bit", "[MultiPoint][PolylineLength]")
{
    for (const Points& points : std::vector<Points>{{},
                                                    {Point(0, 0)},
                                                    {Point(0, 0), Point(0, 0)},
                                                    {Point(0, 0), Point(3, 4)},
                                                    {Point(0, 0), Point(3, 4), Point(0, 0)},
                                                    {Point(0, 0), Point(1, 1), Point(1, 1), Point(4, 5)}})
        check_length(Polyline(points));

    const coord_t high = std::numeric_limits<coord_t>::max();
    const coord_t low  = std::numeric_limits<coord_t>::min();
    // Near both coordinate limits, with all signed integer differences valid.
    check_length(Polyline{Point(high - 10, high - 10), Point(high - 4, high - 3), Point(high, high)});
    check_length(Polyline{Point(low, low), Point(low + 1, low + 2), Point(low + 4, low + 9)});
    const coord_t scale = std::numeric_limits<coord_t>::max() / 4;
    check_length(Polyline{Point(-scale, -scale), Point(scale, scale), Point(scale - 1, scale - 1), Point(-scale, scale)});

    std::mt19937_64 random(47519);
    for (size_t iteration = 0; iteration < 3000; ++iteration) {
        Points points;
        for (size_t i = 0, count = random() % 96; i < count; ++i) {
            const coord_t x = coord_t(random() % 2000000001ULL) - 1000000000;
            const coord_t y = coord_t(random() % 2000000001ULL) - 1000000000;
            points.emplace_back(x, y);
        }
        check_length(Polyline(std::move(points)));
    }
}

TEST_CASE("MultiPoint length retains polygon closure and custom virtual lines", "[MultiPoint][PolylineLength]")
{
    Polygon polygon{Point(0, 0), Point(3, 0), Point(3, 4)};
    REQUIRE(polygon.length() == 12.);
    check_length(polygon);

    CustomPolyline custom{Point(0, 0), Point(1, 1), Point(900000000, 0), Point(900000000, 3)};
    check_length(custom);
    const MultiPoint& as_base = custom;
    check_length(as_base);

    ThickPolyline thick;
    thick.points = {Point(0, 0), Point(3, 4), Point(4, 5)};
    check_length(thick); // not the exact Polyline dynamic type; retain virtual fallback
}
