#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Support/TreeSupportLandingCache.hpp"

using namespace Slic3r;

namespace {
ExPolygons square_at(double x)
{ return {ExPolygon{Point::new_scale(x, 0), Point::new_scale(x + 6, 0), Point::new_scale(x + 6, 6), Point::new_scale(x, 6)}}; }
} // namespace

TEST_CASE("Landing contours reuse the exact shrink distance within a layer", "[TreeSupport][LandingCache]")
{
    const ExPolygons        collision = square_at(0);
    TreeSupportLandingCache layer(collision);
    const float             small  = static_cast<float>(scale_(0.50));
    const float             large  = static_cast<float>(scale_(0.51));
    const auto&             first  = layer.shrunk(small);
    const auto&             second = layer.shrunk(large);

    REQUIRE(first == shrink_ex(collision, small));
    REQUIRE(second == shrink_ex(collision, large));
    REQUIRE(first != second);
    CHECK(&layer.shrunk(small) == &first);
    CHECK(layer.collision() == collision);
}

TEST_CASE("Landing contours keep empty results and isolate layers", "[TreeSupport][LandingCache]")
{
    TreeSupportLandingCache lower(square_at(0));
    TreeSupportLandingCache upper(square_at(10));
    const float             delta     = static_cast<float>(scale_(1.0));
    const float             oversized = static_cast<float>(scale_(4.0));
    const auto&             empty     = lower.shrunk(oversized);
    REQUIRE(empty.empty());
    CHECK(lower.shrunk(delta) == shrink_ex(square_at(0), delta));
    CHECK(upper.shrunk(delta) == shrink_ex(square_at(10), delta));
    CHECK(lower.shrunk(delta) != upper.shrunk(delta));
    CHECK(&lower.shrunk(oversized) == &empty);
}
