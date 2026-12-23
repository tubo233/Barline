#include "SvgPath.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <numbers>

namespace bl::notation_internal
{

namespace
{
constexpr double kKappa = 0.5522847498307936; // 4 * (sqrt(2) - 1) / 3
constexpr double kPi = std::numbers::pi;

void includeCubicAxis (double p0, double p1, double p2, double p3, double& lo, double& hi)
{
    lo = std::min ({ lo, p0, p3 });
    hi = std::max ({ hi, p0, p3 });

    // Derivative B'(t) = 3 * (a*t^2 + 2*b*t + c)
    const double a = -p0 + 3.0 * p1 - 3.0 * p2 + p3;
    const double b = 2.0 * (p0 - 2.0 * p1 + p2);
    const double c = p1 - p0;

    auto eval = [&] (double t)
    {
        if (t <= 0.0 || t >= 1.0)
            return;
        const double u = 1.0 - t;
        const double v = u * u * u * p0 + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 + t * t * t * p3;
        lo = std::min (lo, v);
        hi = std::max (hi, v);
    };

    if (std::abs (a) < 1e-12)
    {
        if (std::abs (b) > 1e-12)
            eval (-c / b);
        return;
    }
    const double disc = b * b - 4.0 * a * c;
    if (disc < 0.0)
        return;
    const double s = std::sqrt (disc);
    eval ((-b + s) / (2.0 * a));
    eval ((-b - s) / (2.0 * a));
}

void appendQuadAsCubic (VPath& out, Pt p0, Pt q, Pt p1)
{
    const Pt c1 { p0.x + (2.0 / 3.0) * (q.x - p0.x), p0.y + (2.0 / 3.0) * (q.y - p0.y) };
    const Pt c2 { p1.x + (2.0 / 3.0) * (q.x - p1.x), p1.y + (2.0 / 3.0) * (q.y - p1.y) };
    out.cubicTo (c1, c2, p1);
}

void appendArcSegment (VPath& out, double cx, double cy, double rx, double ry,
                       double cosPhi, double sinPhi, double theta1, double delta)
{
    const double alpha = std::sin (delta) * (std::sqrt (4.0 + 3.0 * std::pow (std::tan (delta * 0.5), 2.0)) - 1.0) / 3.0;
    const double c1 = std::cos (theta1), s1 = std::sin (theta1);
    const double theta2 = theta1 + delta;
    const double c2 = std::cos (theta2), s2 = std::sin (theta2);

    auto mapPt = [&] (double ux, double uy) -> Pt
    {
        return { cx + cosPhi * rx * ux - sinPhi * ry * uy, cy + sinPhi * rx * ux + cosPhi * ry * uy };
    };

    const Pt p1 = mapPt (c1, s1);
    const Pt p2 = mapPt (c2, s2);
    const Pt d1 { -s1, c1 };
    const Pt d2 { -s2, c2 };
    const Pt cp1 = mapPt (c1 + alpha * d1.x, s1 + alpha * d1.y);
    const Pt cp2 = mapPt (c2 - alpha * d2.x, s2 - alpha * d2.y);
    (void) p1;
    out.cubicTo (cp1, cp2, p2);
}

// W3C SVG 1.1 Appendix F.6 endpoint-to-center arc conversion into cubic Beziers.
void appendSvgArc (VPath& out, Pt p1, double rx, double ry, double xAxisRotDeg,
                   bool largeArc, bool sweep, Pt p2)
{
    if (std::abs (p1.x - p2.x) < 1e-12 && std::abs (p1.y - p2.y) < 1e-12)
        return;
    rx = std::abs (rx);
    ry = std::abs (ry);
    if (rx < 1e-12 || ry < 1e-12)
    {
        out.lineTo (p2.x, p2.y);
        return;
    }

    const double phi = xAxisRotDeg * (kPi / 180.0);
    const double cosPhi = std::cos (phi), sinPhi = std::sin (phi);
    const double dx = (p1.x - p2.x) * 0.5;
    const double dy = (p1.y - p2.y) * 0.5;
    const double x1p = cosPhi * dx + sinPhi * dy;
    const double y1p = -sinPhi * dx + cosPhi * dy;

    const double lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1.0)
    {
        const double s = std::sqrt (lambda);
        rx *= s;
        ry *= s;
    }

    const double rx2 = rx * rx, ry2 = ry * ry;
    const double x1p2 = x1p * x1p, y1p2 = y1p * y1p;
    const double denom = rx2 * y1p2 + ry2 * x1p2;
    const double num = std::max (0.0, rx2 * ry2 - denom);
    const double sign = (largeArc == sweep) ? -1.0 : 1.0;
    const double factor = denom > 0.0 ? sign * std::sqrt (num / denom) : 0.0;
    const double cxp = factor * (rx * y1p / ry);
    const double cyp = factor * (-ry * x1p / rx);

    const double cx = cosPhi * cxp - sinPhi * cyp + (p1.x + p2.x) * 0.5;
    const double cy = sinPhi * cxp + cosPhi * cyp + (p1.y + p2.y) * 0.5;

    auto angle = [] (double ux, double uy, double vx, double vy) -> double
    {
        const double dot = ux * vx + uy * vy;
        const double len = std::sqrt ((ux * ux + uy * uy) * (vx * vx + vy * vy));
        if (len < 1e-12)
            return 0.0;
        const double a = std::acos (std::clamp (dot / len, -1.0, 1.0));
        return (ux * vy - uy * vx) < 0.0 ? -a : a;
    };

    const double ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry;
    const double vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
    const double theta1 = angle (1.0, 0.0, ux, uy);
    double dTheta = angle (ux, uy, vx, vy);
    if (! sweep && dTheta > 0.0)
        dTheta -= 2.0 * kPi;
    else if (sweep && dTheta < 0.0)
        dTheta += 2.0 * kPi;

    const int segs = std::max (1, static_cast<int> (std::ceil (std::abs (dTheta) / (kPi * 0.5))));
    const double step = dTheta / segs;
    for (int i = 0; i < segs; ++i)
        appendArcSegment (out, cx, cy, rx, ry, cosPhi, sinPhi, theta1 + i * step, step);
}

class PathReader
{
public:
    explicit PathReader (const std::string& d) : s_ (d) {}

    void skipSeparators()
    {
        while (pos_ < s_.size() && (std::isspace (static_cast<unsigned char> (s_[pos_])) || s_[pos_] == ','))
            ++pos_;
    }

    bool eof()
    {
        skipSeparators();
        return pos_ >= s_.size();
    }

    bool nextCommand (char& cmd)
    {
        skipSeparators();
        if (pos_ >= s_.size())
            return false;
        const char ch = s_[pos_];
        if (std::isalpha (static_cast<unsigned char> (ch)))
        {
            cmd = ch;
            ++pos_;
            return true;
        }
        return false;
    }

    bool readNumber (double& out)
    {
        skipSeparators();
        if (pos_ >= s_.size())
            return false;
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        out = std::strtod (start, &end);
        if (end == start)
            return false;
        pos_ = static_cast<std::size_t> (end - s_.c_str());
        return true;
    }

    // Arc flags in compact SVG paths can be glued together (e.g. "01" means largeArc=0, sweep=1).
    bool readFlag (bool& out)
    {
        skipSeparators();
        if (pos_ >= s_.size())
            return false;
        if (s_[pos_] == '0' || s_[pos_] == '1')
        {
            out = (s_[pos_] == '1');
            ++pos_;
            return true;
        }
        return false;
    }

    bool hasNumberAhead()
    {
        skipSeparators();
        if (pos_ >= s_.size())
            return false;
        const char ch = s_[pos_];
        return std::isdigit (static_cast<unsigned char> (ch)) || ch == '+' || ch == '-' || ch == '.';
    }

private:
    const std::string& s_;
    std::size_t pos_ = 0;
};

Pt evalCubic (Pt p0, Pt p1, Pt p2, Pt p3, double t)
{
    const double u = 1.0 - t;
    const double b0 = u * u * u;
    const double b1 = 3.0 * u * u * t;
    const double b2 = 3.0 * u * t * t;
    const double b3 = t * t * t;
    return { b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
             b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y };
}

void emitDashedSegment (VPath& out, Pt a, Pt b, double dashLen, double gapLen,
                        bool& drawing, double& remaining, bool& needMove)
{
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double segLen = std::hypot (dx, dy);
    if (segLen < 1e-12)
        return;

    double pos = 0.0;
    while (pos < segLen - 1e-12)
    {
        const double step = std::min (remaining, segLen - pos);
        const double t0 = pos / segLen;
        const double t1 = (pos + step) / segLen;
        const Pt p0 { a.x + dx * t0, a.y + dy * t0 };
        const Pt p1 { a.x + dx * t1, a.y + dy * t1 };

        if (drawing)
        {
            if (needMove)
            {
                out.moveTo (p0.x, p0.y);
                needMove = false;
            }
            out.lineTo (p1.x, p1.y);
        }

        pos += step;
        remaining -= step;
        if (remaining <= 1e-12)
        {
            drawing = ! drawing;
            remaining = drawing ? dashLen : gapLen;
            needMove = true;
        }
    }
}
} // namespace

void Bounds::include (double x, double y)
{
    if (! valid)
    {
        x0 = x1 = x;
        y0 = y1 = y;
        valid = true;
        return;
    }
    x0 = std::min (x0, x);
    y0 = std::min (y0, y);
    x1 = std::max (x1, x);
    y1 = std::max (y1, y);
}

void Bounds::include (const Bounds& other)
{
    if (! other.valid)
        return;
    include (other.x0, other.y0);
    include (other.x1, other.y1);
}

Pt applyAffine (const Affine& m, Pt p)
{
    return { m.a * p.x + m.c * p.y + m.tx, m.b * p.x + m.d * p.y + m.ty };
}

VPath transformPath (const VPath& path, const Affine& m)
{
    VPath out;
    out.ops = path.ops;
    out.pts.reserve (path.pts.size());
    for (const auto& p : path.pts)
        out.pts.push_back (applyAffine (m, p));
    return out;
}

Bounds pathBounds (const VPath& path, const Affine& m)
{
    Bounds b;
    Pt cur {};
    std::size_t pi = 0;
    for (const auto op : path.ops)
    {
        switch (op)
        {
            case VPath::Op::Move:
            case VPath::Op::Line:
                cur = applyAffine (m, path.pts[pi++]);
                b.include (cur.x, cur.y);
                break;
            case VPath::Op::Cubic:
            {
                const Pt c1 = applyAffine (m, path.pts[pi++]);
                const Pt c2 = applyAffine (m, path.pts[pi++]);
                const Pt end = applyAffine (m, path.pts[pi++]);
                double x0 = cur.x, x1 = cur.x, y0 = cur.y, y1 = cur.y;
                includeCubicAxis (cur.x, c1.x, c2.x, end.x, x0, x1);
                includeCubicAxis (cur.y, c1.y, c2.y, end.y, y0, y1);
                b.include (x0, y0);
                b.include (x1, y1);
                cur = end;
                break;
            }
            case VPath::Op::Close:
                break;
        }
    }
    return b;
}

VPath parseSvgPath (const std::string& d, double scale, bool flipY)
{
    VPath out;
    PathReader r (d);
    const double sy = flipY ? -scale : scale;

    auto xf = [&] (Pt p) -> Pt { return { p.x * scale, p.y * sy }; };

    Pt cur {}, start {}, lastCubicCtrl {}, lastQuadCtrl {};
    char cmd = 0;
    char prevCmd = 0;

    while (! r.eof())
    {
        char next = 0;
        if (r.nextCommand (next))
        {
            cmd = next;
        }
        else if (cmd == 0)
        {
            break;
        }
        else if (cmd == 'M')
        {
            cmd = 'L';
        }
        else if (cmd == 'm')
        {
            cmd = 'l';
        }

        const bool rel = std::islower (static_cast<unsigned char> (cmd)) != 0;
        const char upper = static_cast<char> (std::toupper (static_cast<unsigned char> (cmd)));

        auto readPt = [&] (Pt& p) -> bool
        {
            double x = 0.0, y = 0.0;
            if (! r.readNumber (x) || ! r.readNumber (y))
                return false;
            p = rel ? Pt { cur.x + x, cur.y + y } : Pt { x, y };
            return true;
        };

        switch (upper)
        {
            case 'M':
            {
                Pt p {};
                if (! readPt (p))
                    return out;
                out.moveTo (xf (p).x, xf (p).y);
                cur = start = p;
                prevCmd = cmd;
                cmd = rel ? 'l' : 'L';
                while (r.hasNumberAhead())
                {
                    if (! readPt (p))
                        return out;
                    out.lineTo (xf (p).x, xf (p).y);
                    cur = p;
                    prevCmd = cmd;
                }
                break;
            }
            case 'L':
            {
                Pt p {};
                if (! readPt (p))
                    return out;
                out.lineTo (xf (p).x, xf (p).y);
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'H':
            {
                double x = 0.0;
                if (! r.readNumber (x))
                    return out;
                cur.x = rel ? cur.x + x : x;
                out.lineTo (xf (cur).x, xf (cur).y);
                prevCmd = cmd;
                break;
            }
            case 'V':
            {
                double y = 0.0;
                if (! r.readNumber (y))
                    return out;
                cur.y = rel ? cur.y + y : y;
                out.lineTo (xf (cur).x, xf (cur).y);
                prevCmd = cmd;
                break;
            }
            case 'C':
            {
                Pt c1 {}, c2 {}, p {};
                if (! readPt (c1) || ! readPt (c2) || ! readPt (p))
                    return out;
                out.cubicTo (xf (c1), xf (c2), xf (p));
                lastCubicCtrl = c2;
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'S':
            {
                const char prevUpper = static_cast<char> (std::toupper (static_cast<unsigned char> (prevCmd)));
                const Pt c1 = (prevUpper == 'C' || prevUpper == 'S')
                    ? Pt { 2.0 * cur.x - lastCubicCtrl.x, 2.0 * cur.y - lastCubicCtrl.y }
                    : cur;
                Pt c2 {}, p {};
                if (! readPt (c2) || ! readPt (p))
                    return out;
                out.cubicTo (xf (c1), xf (c2), xf (p));
                lastCubicCtrl = c2;
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'Q':
            {
                Pt q {}, p {};
                if (! readPt (q) || ! readPt (p))
                    return out;
                appendQuadAsCubic (out, xf (cur), xf (q), xf (p));
                lastQuadCtrl = q;
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'T':
            {
                const char prevUpper = static_cast<char> (std::toupper (static_cast<unsigned char> (prevCmd)));
                const Pt q = (prevUpper == 'Q' || prevUpper == 'T')
                    ? Pt { 2.0 * cur.x - lastQuadCtrl.x, 2.0 * cur.y - lastQuadCtrl.y }
                    : cur;
                Pt p {};
                if (! readPt (p))
                    return out;
                appendQuadAsCubic (out, xf (cur), xf (q), xf (p));
                lastQuadCtrl = q;
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'A':
            {
                double rx = 0.0, ry = 0.0, rot = 0.0;
                bool largeArc = false, sweep = false;
                Pt p {};
                if (! r.readNumber (rx) || ! r.readNumber (ry) || ! r.readNumber (rot)
                    || ! r.readFlag (largeArc) || ! r.readFlag (sweep) || ! readPt (p))
                    return out;
                // Transform into output space before arc conversion so flipY reverses sweep direction cleanly.
                const bool outSweep = flipY ? ! sweep : sweep;
                const double outRot = flipY ? -rot : rot;
                appendSvgArc (out, xf (cur), rx * scale, ry * scale, outRot, largeArc, outSweep, xf (p));
                cur = p;
                prevCmd = cmd;
                break;
            }
            case 'Z':
            {
                out.close();
                cur = start;
                prevCmd = cmd;
                cmd = 0;
                break;
            }
            default:
                return out;
        }
    }
    return out;
}

VPath dashPath (const VPath& path, double dashLen, double gapLen)
{
    if (dashLen <= 0.0 || gapLen <= 0.0)
        return path;

    VPath out;
    Pt cur {}, start {};
    bool drawing = true;
    double remaining = dashLen;
    bool needMove = true;
    std::size_t pi = 0;

    for (const auto op : path.ops)
    {
        switch (op)
        {
            case VPath::Op::Move:
                cur = start = path.pts[pi++];
                drawing = true;
                remaining = dashLen;
                needMove = true;
                break;
            case VPath::Op::Line:
            {
                const Pt end = path.pts[pi++];
                emitDashedSegment (out, cur, end, dashLen, gapLen, drawing, remaining, needMove);
                cur = end;
                break;
            }
            case VPath::Op::Cubic:
            {
                const Pt c1 = path.pts[pi++];
                const Pt c2 = path.pts[pi++];
                const Pt end = path.pts[pi++];
                constexpr int kSteps = 24;
                Pt prev = cur;
                for (int i = 1; i <= kSteps; ++i)
                {
                    const Pt next = evalCubic (cur, c1, c2, end, static_cast<double> (i) / kSteps);
                    emitDashedSegment (out, prev, next, dashLen, gapLen, drawing, remaining, needMove);
                    prev = next;
                }
                cur = end;
                break;
            }
            case VPath::Op::Close:
                emitDashedSegment (out, cur, start, dashLen, gapLen, drawing, remaining, needMove);
                cur = start;
                drawing = true;
                remaining = dashLen;
                needMove = true;
                break;
        }
    }
    return out;
}

VPath roundedRectPath (double x, double y, double w, double h, double radius)
{
    if (w < 0.0)
    {
        x += w;
        w = -w;
    }
    if (h < 0.0)
    {
        y += h;
        h = -h;
    }
    const double r = std::clamp (radius, 0.0, std::min (w, h) * 0.5);
    if (r <= 1e-9)
        return VPath::rect (x, y, w, h);

    const double k = r * kKappa;
    VPath p;
    p.moveTo (x + r, y);
    p.lineTo (x + w - r, y);
    p.cubicTo ({ x + w - r + k, y }, { x + w, y + r - k }, { x + w, y + r });
    p.lineTo (x + w, y + h - r);
    p.cubicTo ({ x + w, y + h - r + k }, { x + w - r + k, y + h }, { x + w - r, y + h });
    p.lineTo (x + r, y + h);
    p.cubicTo ({ x + r - k, y + h }, { x, y + h - r + k }, { x, y + h - r });
    p.lineTo (x, y + r);
    p.cubicTo ({ x, y + r - k }, { x + r - k, y }, { x + r, y });
    p.close();
    return p;
}

VPath ellipsePath (double cx, double cy, double rx, double ry)
{
    const double kx = rx * kKappa;
    const double ky = ry * kKappa;
    VPath p;
    p.moveTo (cx + rx, cy);
    p.cubicTo ({ cx + rx, cy + ky }, { cx + kx, cy + ry }, { cx, cy + ry });
    p.cubicTo ({ cx - kx, cy + ry }, { cx - rx, cy + ky }, { cx - rx, cy });
    p.cubicTo ({ cx - rx, cy - ky }, { cx - kx, cy - ry }, { cx, cy - ry });
    p.cubicTo ({ cx + kx, cy - ry }, { cx + rx, cy - ky }, { cx + rx, cy });
    p.close();
    return p;
}

VPath ellipticArcPath (double cx, double cy, double rx, double ry, double startDeg, double endDeg)
{
    VPath p;
    if (std::abs (rx) < 1e-12 || std::abs (ry) < 1e-12)
        return p;

    const double sRad = startDeg * (kPi / 180.0);
    const double eRad = endDeg * (kPi / 180.0);
    if (std::abs (eRad - sRad) < 1e-12)
        return ellipsePath (cx, cy, std::abs (rx), std::abs (ry));

    // Verovio follows wxWidgets conventions: angles grow counter-clockwise while y points down.
    const double t0 = -sRad;
    const double t1 = -eRad;
    const double total = t1 - t0;
    p.moveTo (cx + rx * std::cos (t0), cy + ry * std::sin (t0));
    const int segs = std::max (1, static_cast<int> (std::ceil (std::abs (total) / (kPi * 0.5))));
    const double step = total / segs;
    for (int i = 0; i < segs; ++i)
        appendArcSegment (p, cx, cy, rx, ry, 1.0, 0.0, t0 + i * step, step);
    return p;
}

} // namespace bl::notation_internal
