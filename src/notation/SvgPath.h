// Internal vector path utilities: SVG path parsing, affine transform, bounds, dashing, and basic shapes.
#pragma once

#include "Canvas.h"

#include <string>

namespace bl::notation_internal
{

struct Bounds
{
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    bool valid = false;

    void include (double x, double y);
    void include (const Bounds& other);
};

// Parses an SVG path data string (M/m, L/l, H/h, V/v, C/c, S/s, Q/q, T/t, A/a, Z/z).
// Scales all coordinates by `scale` and optionally negates y (converting font y-up coordinates to y-down).
VPath parseSvgPath (const std::string& d, double scale = 1.0, bool flipY = false);

Pt applyAffine (const Affine& m, Pt p);
VPath transformPath (const VPath& path, const Affine& m);

// Exact bounding box of a path after applying `m` (includes exact cubic Bezier extrema).
Bounds pathBounds (const VPath& path, const Affine& m = {});

// Splits open or closed polylines/curves into dash segments.
VPath dashPath (const VPath& path, double dashLen, double gapLen);

VPath roundedRectPath (double x, double y, double w, double h, double radius);
VPath ellipsePath (double cx, double cy, double rx, double ry);

// Angles in degrees, 0 at +x, counter-clockwise in standard math orientation (y-down screen space).
VPath ellipticArcPath (double cx, double cy, double rx, double ry, double startDeg, double endDeg);

} // namespace bl::notation_internal
