#ifndef slic3r_PaintedProjection_hpp_
#define slic3r_PaintedProjection_hpp_

#include "libslic3r/ExPolygon.hpp"

namespace Slic3r {

bool painted_projection_uses_x_scan(const ExPolygons &merged);
ExPolygons open_painted_projection(const Polygons &projection, float radius);

} // namespace Slic3r

#endif
