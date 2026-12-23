#include "Canvas.h"
#include "SvgPath.h"

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

namespace bl
{

using notation_internal::Bounds;
using notation_internal::ellipsePath;
using notation_internal::pathBounds;

namespace
{

constexpr double kPtPerMm = 72.0 / 25.4;

std::string formatNum (double value, int decimals)
{
    if (! std::isfinite (value))
        return "0";

    const double scale = std::pow (10.0, decimals);
    const double rounded = std::round (value * scale) / scale;
    if (std::abs (rounded) < 0.5 / scale)
        return "0";

    char buf[64];
    std::snprintf (buf, sizeof (buf), "%.*f", decimals, rounded);
    std::string out (buf);
    if (out.find ('.') != std::string::npos)
    {
        while (! out.empty() && out.back() == '0')
            out.pop_back();
        if (! out.empty() && out.back() == '.')
            out.pop_back();
    }
    if (out == "-0")
        return "0";
    return out;
}

std::string hexColor (std::uint32_t argb)
{
    char buf[8];
    std::snprintf (buf, sizeof (buf), "#%06X", static_cast<unsigned int> (argb & 0xFFFFFFu));
    return buf;
}

std::uint8_t alphaByte (std::uint32_t argb)
{
    return static_cast<std::uint8_t> ((argb >> 24) & 0xFFu);
}

std::string zlibCompress (const std::string& raw)
{
    juce::MemoryOutputStream out;
    {
        // windowBits = 0 selects the standard zlib wrapper (header + Adler-32 trailer) required by PDF FlateDecode.
        juce::GZIPCompressorOutputStream gz (out, 6, 0);
        gz.write (raw.data(), raw.size());
        gz.flush();
    }
    return { static_cast<const char*> (out.getData()), out.getDataSize() };
}

std::vector<char32_t> decodeUtf8 (const std::string& utf8)
{
    std::vector<char32_t> out;
    out.reserve (utf8.size());
    std::size_t i = 0;
    while (i < utf8.size())
    {
        const auto b0 = static_cast<std::uint8_t> (utf8[i]);
        char32_t cp = 0xFFFD;
        if (b0 < 0x80)
        {
            cp = b0;
            ++i;
        }
        else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size())
        {
            cp = ((b0 & 0x1Fu) << 6) | (static_cast<std::uint8_t> (utf8[i + 1]) & 0x3Fu);
            i += 2;
        }
        else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size())
        {
            cp = ((b0 & 0x0Fu) << 12)
               | ((static_cast<std::uint8_t> (utf8[i + 1]) & 0x3Fu) << 6)
               | (static_cast<std::uint8_t> (utf8[i + 2]) & 0x3Fu);
            i += 3;
        }
        else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size())
        {
            cp = ((b0 & 0x07u) << 18)
               | ((static_cast<std::uint8_t> (utf8[i + 1]) & 0x3Fu) << 12)
               | ((static_cast<std::uint8_t> (utf8[i + 2]) & 0x3Fu) << 6)
               | (static_cast<std::uint8_t> (utf8[i + 3]) & 0x3Fu);
            i += 4;
        }
        else
        {
            ++i;
        }
        out.push_back (cp);
    }
    return out;
}

std::string utf16BeHex (const std::string& utf8)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "<FEFF";
    auto emit16 = [&] (std::uint16_t u)
    {
        out.push_back (kHex[(u >> 12) & 0xF]);
        out.push_back (kHex[(u >> 8) & 0xF]);
        out.push_back (kHex[(u >> 4) & 0xF]);
        out.push_back (kHex[u & 0xF]);
    };

    for (char32_t cp : decodeUtf8 (utf8))
    {
        if (cp <= 0xFFFF)
        {
            emit16 (static_cast<std::uint16_t> (cp));
        }
        else if (cp <= 0x10FFFF)
        {
            const char32_t v = cp - 0x10000;
            emit16 (static_cast<std::uint16_t> (0xD800 + (v >> 10)));
            emit16 (static_cast<std::uint16_t> (0xDC00 + (v & 0x3FF)));
        }
    }
    out.push_back ('>');
    return out;
}

std::string utf8FromCodepoint (char32_t cp)
{
    std::string s;
    if (cp < 0x80)
    {
        s.push_back (static_cast<char> (cp));
    }
    else if (cp < 0x800)
    {
        s.push_back (static_cast<char> (0xC0u | (cp >> 6)));
        s.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
    }
    else if (cp < 0x10000)
    {
        s.push_back (static_cast<char> (0xE0u | (cp >> 12)));
        s.push_back (static_cast<char> (0x80u | ((cp >> 6) & 0x3Fu)));
        s.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
    }
    else
    {
        s.push_back (static_cast<char> (0xF0u | (cp >> 18)));
        s.push_back (static_cast<char> (0x80u | ((cp >> 12) & 0x3Fu)));
        s.push_back (static_cast<char> (0x80u | ((cp >> 6) & 0x3Fu)));
        s.push_back (static_cast<char> (0x80u | (cp & 0x3Fu)));
    }
    return s;
}

VPath jucePathToVPath (const juce::Path& jp)
{
    VPath out;
    Pt cur {};
    juce::Path::Iterator it (jp);
    while (it.next())
    {
        switch (it.elementType)
        {
            case juce::Path::Iterator::startNewSubPath:
                out.moveTo (it.x1, it.y1);
                cur = { it.x1, it.y1 };
                break;
            case juce::Path::Iterator::lineTo:
                out.lineTo (it.x1, it.y1);
                cur = { it.x1, it.y1 };
                break;
            case juce::Path::Iterator::quadraticTo:
            {
                const Pt q { it.x1, it.y1 };
                const Pt end { it.x2, it.y2 };
                const Pt c1 { cur.x + (2.0 / 3.0) * (q.x - cur.x), cur.y + (2.0 / 3.0) * (q.y - cur.y) };
                const Pt c2 { end.x + (2.0 / 3.0) * (q.x - end.x), end.y + (2.0 / 3.0) * (q.y - end.y) };
                out.cubicTo (c1, c2, end);
                cur = end;
                break;
            }
            case juce::Path::Iterator::cubicTo:
                out.cubicTo ({ it.x1, it.y1 }, { it.x2, it.y2 }, { it.x3, it.y3 });
                cur = { it.x3, it.y3 };
                break;
            case juce::Path::Iterator::closePath:
                out.close();
                break;
        }
    }
    return out;
}

struct FontCache
{
    std::mutex mutex;
    bool familiesLoaded = false;
    juce::StringArray families;
    std::map<std::pair<std::string, std::string>, juce::Typeface::Ptr> typefaces;
    std::map<std::string, GlyphPtr> glyphs;
};

FontCache& fontCache()
{
    static FontCache cache;
    return cache;
}

const char* styleNameFor (TextStyle style)
{
    switch (style)
    {
        case TextStyle::Bold: return "Bold";
        case TextStyle::Italic: return "Italic";
        case TextStyle::Regular:
        case TextStyle::Numerals:
        default: return "Regular";
    }
}

juce::Typeface::Ptr loadTypefaceLocked (FontCache& cache, const std::string& family, const std::string& desiredStyle)
{
    const auto key = std::make_pair (family, desiredStyle);
    if (const auto it = cache.typefaces.find (key); it != cache.typefaces.end())
        return it->second;

    if (! cache.familiesLoaded)
    {
        cache.families = juce::Font::findAllTypefaceNames();
        cache.familiesLoaded = true;
    }

    const juce::String jFamily = juce::String::fromUTF8 (family.c_str());
    if (! cache.families.contains (jFamily))
    {
        cache.typefaces.emplace (key, nullptr);
        return nullptr;
    }

    const juce::StringArray styles = juce::Font::findAllTypefaceStyles (jFamily);
    juce::String chosenStyle = juce::String::fromUTF8 (desiredStyle.c_str());
    int flags = juce::Font::plain;
    if (desiredStyle == "Bold")
        flags = juce::Font::bold;
    else if (desiredStyle == "Italic")
        flags = juce::Font::italic;

    juce::FontOptions opts (jFamily, 12.0f, flags);
    for (const auto& s : styles)
    {
        if (s.equalsIgnoreCase (chosenStyle))
        {
            opts = juce::FontOptions (jFamily, s, 12.0f);
            break;
        }
    }
    const juce::Font f (opts);
    juce::Typeface::Ptr tf = juce::Typeface::createSystemTypefaceFor (f);
    cache.typefaces.emplace (key, tf);
    return tf;
}

std::vector<juce::Typeface::Ptr> candidateTypefacesLocked (FontCache& cache, TextStyle style)
{
    const std::string styleName = styleNameFor (style);
    std::vector<std::string> names;
    if (style == TextStyle::Numerals)
        names = { "Times New Roman", "Cambria", "Georgia", "Arial", "Microsoft YaHei", "SimSun" };
    else
        // Times New Roman matches Verovio's Tinos metrics; CJK falls back to Microsoft YaHei then SimSun.
        names = { "Times New Roman", "Cambria", "Microsoft YaHei", "SimSun", "Microsoft YaHei UI", "NSimSun", "Arial" };

    std::vector<juce::Typeface::Ptr> out;
    out.reserve (names.size());
    for (const auto& name : names)
    {
        if (auto tf = loadTypefaceLocked (cache, name, styleName))
            out.push_back (tf);
    }
    if (out.empty())
    {
        if (auto sys = juce::Typeface::findSystemTypeface())
            out.push_back (sys);
    }
    return out;
}

bool typefaceHasCodepoint (const juce::Typeface::Ptr& tf, char32_t cp)
{
    if (tf == nullptr)
        return false;
    const auto g = tf->getNominalGlyphForCodepoint (static_cast<juce::juce_wchar> (cp));
    return g.has_value() && *g != 0;
}

GlyphPtr cachedTextGlyphLocked (FontCache& cache, const juce::Typeface::Ptr& tf, int glyphIndex)
{
    const std::string key = "t:" + tf->getName().toStdString() + ":" + tf->getStyle().toStdString()
                          + ":" + std::to_string (glyphIndex);
    if (const auto it = cache.glyphs.find (key); it != cache.glyphs.end())
        return it->second;

    juce::Path jp;
    tf->getOutlineForGlyph (glyphIndex, jp);
    auto g = std::make_shared<Glyph>();
    g->key = key;
    g->path = jucePathToVPath (jp);
    cache.glyphs.emplace (key, g);
    return g;
}

void writeSvgPathData (std::string& out, const VPath& path)
{
    std::size_t pi = 0;
    for (std::size_t i = 0; i < path.ops.size(); ++i)
    {
        if (i > 0)
            out.push_back (' ');
        switch (path.ops[i])
        {
            case VPath::Op::Move:
                out.push_back ('M');
                out += formatNum (path.pts[pi].x, 3);
                out.push_back (' ');
                out += formatNum (path.pts[pi].y, 3);
                ++pi;
                break;
            case VPath::Op::Line:
                out.push_back ('L');
                out += formatNum (path.pts[pi].x, 3);
                out.push_back (' ');
                out += formatNum (path.pts[pi].y, 3);
                ++pi;
                break;
            case VPath::Op::Cubic:
                out.push_back ('C');
                for (int k = 0; k < 3; ++k)
                {
                    if (k > 0)
                        out.push_back (' ');
                    out += formatNum (path.pts[pi].x, 3);
                    out.push_back (' ');
                    out += formatNum (path.pts[pi].y, 3);
                    ++pi;
                }
                break;
            case VPath::Op::Close:
                out.push_back ('Z');
                break;
        }
    }
}

void writePdfPathData (std::string& out, const VPath& path, double pageHeightPt, bool flipForGlyph)
{
    std::size_t pi = 0;
    auto fmtPt = [&] (Pt p)
    {
        const double x = flipForGlyph ? p.x : p.x * kPtPerMm;
        const double y = flipForGlyph ? -p.y : pageHeightPt - p.y * kPtPerMm;
        out += formatNum (x, 3);
        out.push_back (' ');
        out += formatNum (y, 3);
    };

    for (const auto op : path.ops)
    {
        switch (op)
        {
            case VPath::Op::Move:
                fmtPt (path.pts[pi++]);
                out += " m\n";
                break;
            case VPath::Op::Line:
                fmtPt (path.pts[pi++]);
                out += " l\n";
                break;
            case VPath::Op::Cubic:
                fmtPt (path.pts[pi++]);
                out.push_back (' ');
                fmtPt (path.pts[pi++]);
                out.push_back (' ');
                fmtPt (path.pts[pi++]);
                out += " c\n";
                break;
            case VPath::Op::Close:
                out += "h\n";
                break;
        }
    }
}

void appendRgb (std::string& out, std::uint32_t argb, const char* op)
{
    const double r = static_cast<double> ((argb >> 16) & 0xFFu) / 255.0;
    const double g = static_cast<double> ((argb >> 8) & 0xFFu) / 255.0;
    const double b = static_cast<double> (argb & 0xFFu) / 255.0;
    out += formatNum (r, 3);
    out.push_back (' ');
    out += formatNum (g, 3);
    out.push_back (' ');
    out += formatNum (b, 3);
    out.push_back (' ');
    out += op;
    out.push_back ('\n');
}

} // namespace

// ---------------------------------------------------------------- VPath

VPath VPath::rect (double x, double y, double w, double h)
{
    VPath p;
    p.moveTo (x, y);
    p.lineTo (x + w, y);
    p.lineTo (x + w, y + h);
    p.lineTo (x, y + h);
    p.close();
    return p;
}

VPath VPath::circle (double cx, double cy, double r)
{
    return ellipsePath (cx, cy, r, r);
}

// ---------------------------------------------------------------- TextLayout

TextLayout::Line TextLayout::layout (const std::string& utf8, double sizeMm, TextStyle style)
{
    Line line;
    if (utf8.empty() || sizeMm <= 0.0)
        return line;

    const auto cps = decodeUtf8 (utf8);
    if (cps.empty())
        return line;

    auto& cache = fontCache();
    std::lock_guard<std::mutex> lock (cache.mutex);

    const auto candidates = candidateTypefacesLocked (cache, style);
    if (candidates.empty())
        return line;

    const auto primary = candidates.front();
    auto resolveTypeface = [&] (char32_t cp) -> juce::Typeface::Ptr
    {
        if (cp == U' ' || cp == U'\t' || cp == U'\u00A0')
            return primary;
        for (const auto& tf : candidates)
            if (typefaceHasCodepoint (tf, cp))
                return tf;
        // Ask DirectWrite for a system fallback font when none of the preferred families covers this codepoint.
        const auto s = utf8FromCodepoint (cp);
        if (auto fb = primary->createSystemFallback (juce::String::fromUTF8 (s.c_str()), "zh-CN"))
            return fb;
        return primary;
    };

    double cursorX = 0.0;
    std::size_t i = 0;
    while (i < cps.size())
    {
        const auto tf = resolveTypeface (cps[i]);
        std::size_t j = i + 1;
        while (j < cps.size() && resolveTypeface (cps[j]) == tf)
            ++j;

        std::string runUtf8;
        for (std::size_t k = i; k < j; ++k)
            runUtf8 += utf8FromCodepoint (cps[k]);

        juce::Font font (juce::FontOptions (tf).withPointHeight (static_cast<float> (sizeMm)));
        font.setFallbackEnabled (false);

        line.ascent = std::max (line.ascent, static_cast<double> (font.getAscent()));
        line.descent = std::max (line.descent, static_cast<double> (font.getDescent()));

        juce::GlyphArrangement arrangement;
        const juce::String jRun = juce::String::fromUTF8 (runUtf8.c_str());
        arrangement.addLineOfText (font, jRun, 0.0f, 0.0f);

        double runWidth = 0.0;
        const int numGlyphs = arrangement.getNumGlyphs();
        for (int g = 0; g < numGlyphs; ++g)
        {
            const auto& pg = arrangement.getGlyph (g);
            runWidth = std::max (runWidth, static_cast<double> (pg.getRight()));
            if (pg.isWhitespace())
                continue;
            const auto glyph = cachedTextGlyphLocked (cache, tf, pg.getGlyphIndex());
            if (glyph != nullptr && ! glyph->path.empty())
                line.glyphs.push_back ({ glyph, cursorX + static_cast<double> (pg.getLeft()), sizeMm });
        }
        if (runWidth <= 0.0 && ! jRun.isEmpty())
            runWidth = static_cast<double> (arrangement.getBoundingBox (0, -1, true).getRight());

        cursorX += runWidth;
        i = j;
    }

    line.width = cursorX;
    return line;
}

void TextLayout::draw (Canvas& canvas, const std::string& utf8, double x, double y,
                       double sizeMm, TextStyle style, double align, std::uint32_t argb)
{
    const auto line = layout (utf8, sizeMm, style);
    const double x0 = x - line.width * align;
    for (const auto& p : line.glyphs)
        canvas.glyph (p.glyph, Affine { p.scale, 0.0, 0.0, p.scale, x0 + p.x, y }, argb);
}

// ---------------------------------------------------------------- PdfCanvas

struct PdfCanvas::Impl
{
    struct GlyphInfo
    {
        int objId = 0;
        std::string name;
        GlyphPtr glyph;
    };

    struct PageData
    {
        double widthMm = 0.0;
        double heightMm = 0.0;
        std::string stream;
        std::vector<int> usedGlyphs;
        std::vector<std::uint8_t> usedAlphas;
        bool hasFillColor = false;
        std::uint32_t fillRgb = 0;
        bool hasStrokeColor = false;
        std::uint32_t strokeRgb = 0;
        bool hasLineWidth = false;
        double lineWidthPt = 0.0;
        bool hasLineCap = false;
        int lineCap = -1;
        bool hasAlpha = false;
        std::uint8_t alpha = 255;
    };

    std::string title;
    std::string author;
    std::vector<PageData> pages;
    std::map<std::string, int> glyphIndexByKey;
    std::vector<GlyphInfo> glyphs;
    std::map<std::uint8_t, int> gsObjByAlpha;
    bool inPage = false;
    bool finished = false;

    void ensureAlpha (PageData& page, std::uint8_t a)
    {
        if (page.hasAlpha && page.alpha == a)
            return;
        if (std::find (page.usedAlphas.begin(), page.usedAlphas.end(), a) == page.usedAlphas.end())
            page.usedAlphas.push_back (a);
        page.stream += "/GS";
        page.stream += std::to_string (a);
        page.stream += " gs\n";
        page.hasAlpha = true;
        page.alpha = a;
    }

    void ensureFillColor (PageData& page, std::uint32_t argb)
    {
        const std::uint8_t a = alphaByte (argb);
        if (a < 255 || (page.hasAlpha && page.alpha != 255))
            ensureAlpha (page, a);
        const std::uint32_t rgb = argb & 0xFFFFFFu;
        if (! page.hasFillColor || page.fillRgb != rgb)
        {
            appendRgb (page.stream, argb, "rg");
            page.hasFillColor = true;
            page.fillRgb = rgb;
        }
    }

    void ensureStrokeState (PageData& page, double widthMm, std::uint32_t argb, LineCap cap)
    {
        const std::uint8_t a = alphaByte (argb);
        if (a < 255 || (page.hasAlpha && page.alpha != 255))
            ensureAlpha (page, a);
        const std::uint32_t rgb = argb & 0xFFFFFFu;
        if (! page.hasStrokeColor || page.strokeRgb != rgb)
        {
            appendRgb (page.stream, argb, "RG");
            page.hasStrokeColor = true;
            page.strokeRgb = rgb;
        }
        const double widthPt = widthMm * kPtPerMm;
        if (! page.hasLineWidth || std::abs (page.lineWidthPt - widthPt) > 1e-6)
        {
            page.stream += formatNum (widthPt, 3);
            page.stream += " w\n";
            page.hasLineWidth = true;
            page.lineWidthPt = widthPt;
        }
        const int capVal = cap == LineCap::Round ? 1 : 0;
        if (! page.hasLineCap || page.lineCap != capVal)
        {
            page.stream += std::to_string (capVal);
            page.stream += " J\n";
            page.hasLineCap = true;
            page.lineCap = capVal;
        }
    }
};

PdfCanvas::PdfCanvas (std::string title, std::string author)
    : impl_ (std::make_unique<Impl>())
{
    impl_->title = std::move (title);
    impl_->author = std::move (author);
}

PdfCanvas::~PdfCanvas() = default;

void PdfCanvas::beginPage (double widthMm, double heightMm)
{
    if (impl_->finished)
        return;
    impl_->pages.push_back ({ widthMm, heightMm, {}, {}, {}, false, 0, false, 0, false, 0.0, false, -1, false, 255 });
    impl_->inPage = true;
}

void PdfCanvas::endPage()
{
    impl_->inPage = false;
}

void PdfCanvas::fill (const VPath& path, std::uint32_t argb)
{
    if (! impl_->inPage || path.empty() || alphaByte (argb) == 0)
        return;
    auto& page = impl_->pages.back();
    impl_->ensureFillColor (page, argb);
    writePdfPathData (page.stream, path, page.heightMm * kPtPerMm, false);
    page.stream += "f\n";
}

void PdfCanvas::stroke (const VPath& path, double widthMm, std::uint32_t argb, LineCap cap)
{
    if (! impl_->inPage || path.empty() || widthMm <= 0.0 || alphaByte (argb) == 0)
        return;
    auto& page = impl_->pages.back();
    impl_->ensureStrokeState (page, widthMm, argb, cap);
    writePdfPathData (page.stream, path, page.heightMm * kPtPerMm, false);
    page.stream += "S\n";
}

void PdfCanvas::glyph (const GlyphPtr& g, const Affine& m, std::uint32_t argb)
{
    if (! impl_->inPage || g == nullptr || g->path.empty() || alphaByte (argb) == 0)
        return;
    auto& page = impl_->pages.back();

    int idx = -1;
    if (const auto it = impl_->glyphIndexByKey.find (g->key); it != impl_->glyphIndexByKey.end())
    {
        idx = it->second;
    }
    else
    {
        idx = static_cast<int> (impl_->glyphs.size());
        impl_->glyphIndexByKey.emplace (g->key, idx);
        impl_->glyphs.push_back ({ 0, "G" + std::to_string (idx), g });
    }
    if (std::find (page.usedGlyphs.begin(), page.usedGlyphs.end(), idx) == page.usedGlyphs.end())
        page.usedGlyphs.push_back (idx);

    impl_->ensureFillColor (page, argb);

    const double hPt = page.heightMm * kPtPerMm;
    // Glyph XObjects flip y once (y_g = -gy), so the matrix cancels that flip while converting mm to pt.
    page.stream += "q ";
    page.stream += formatNum (m.a * kPtPerMm, 4);
    page.stream.push_back (' ');
    page.stream += formatNum (-m.b * kPtPerMm, 4);
    page.stream.push_back (' ');
    page.stream += formatNum (-m.c * kPtPerMm, 4);
    page.stream.push_back (' ');
    page.stream += formatNum (m.d * kPtPerMm, 4);
    page.stream.push_back (' ');
    page.stream += formatNum (m.tx * kPtPerMm, 3);
    page.stream.push_back (' ');
    page.stream += formatNum (hPt - m.ty * kPtPerMm, 3);
    page.stream += " cm /";
    page.stream += impl_->glyphs[static_cast<std::size_t> (idx)].name;
    page.stream += " Do Q\n";
}

std::string PdfCanvas::finish()
{
    if (impl_->finished)
        return {};
    impl_->finished = true;
    impl_->inPage = false;

    // Assign object IDs: 1 = Catalog, 2 = Info, 3 = Pages, then XObjects, ExtGStates, and Page+Contents pairs.
    int nextId = 4;
    for (auto& gi : impl_->glyphs)
        gi.objId = nextId++;

    std::vector<std::uint8_t> allAlphas;
    for (const auto& page : impl_->pages)
    {
        for (std::uint8_t a : page.usedAlphas)
        {
            if (impl_->gsObjByAlpha.find (a) == impl_->gsObjByAlpha.end())
            {
                impl_->gsObjByAlpha.emplace (a, nextId++);
                allAlphas.push_back (a);
            }
        }
    }

    std::vector<int> pageObjIds, contentObjIds;
    pageObjIds.reserve (impl_->pages.size());
    contentObjIds.reserve (impl_->pages.size());
    for (std::size_t i = 0; i < impl_->pages.size(); ++i)
    {
        pageObjIds.push_back (nextId++);
        contentObjIds.push_back (nextId++);
    }

    std::string pdf;
    pdf.reserve (65536);
    pdf += "%PDF-1.5\n%\xE2\xE3\xCF\xD3\n";

    std::vector<std::size_t> offsets (static_cast<std::size_t> (nextId), 0);
    auto beginObj = [&] (int id)
    {
        offsets[static_cast<std::size_t> (id)] = pdf.size();
        pdf += std::to_string (id);
        pdf += " 0 obj\n";
    };
    auto endObj = [&] { pdf += "endobj\n"; };

    // Obj 1: Catalog
    beginObj (1);
    pdf += "<< /Type /Catalog /Pages 3 0 R >>\n";
    endObj();

    // Obj 2: Info (UTF-16BE metadata)
    beginObj (2);
    pdf += "<< /Title ";
    pdf += utf16BeHex (impl_->title);
    pdf += " /Author ";
    pdf += utf16BeHex (impl_->author);
    pdf += " /Producer ";
    pdf += utf16BeHex ("Barline");
    pdf += " >>\n";
    endObj();

    // Obj 3: Pages
    beginObj (3);
    pdf += "<< /Type /Pages /Kids [";
    for (int pid : pageObjIds)
    {
        pdf.push_back (' ');
        pdf += std::to_string (pid);
        pdf += " 0 R";
    }
    pdf += " ] /Count ";
    pdf += std::to_string (pageObjIds.size());
    pdf += " >>\n";
    endObj();

    // Shared glyph Form XObjects
    for (const auto& gi : impl_->glyphs)
    {
        const Bounds b = pathBounds (gi.glyph->path, Affine { 1.0, 0.0, 0.0, -1.0, 0.0, 0.0 });
        std::string raw;
        writePdfPathData (raw, gi.glyph->path, 0.0, true);
        raw += "f\n";
        const std::string comp = zlibCompress (raw);

        beginObj (gi.objId);
        pdf += "<< /Type /XObject /Subtype /Form /FormType 1 /BBox [";
        pdf += formatNum (b.valid ? b.x0 - 0.01 : 0.0, 3);
        pdf.push_back (' ');
        pdf += formatNum (b.valid ? b.y0 - 0.01 : 0.0, 3);
        pdf.push_back (' ');
        pdf += formatNum (b.valid ? b.x1 + 0.01 : 0.0, 3);
        pdf.push_back (' ');
        pdf += formatNum (b.valid ? b.y1 + 0.01 : 0.0, 3);
        pdf += "] /Filter /FlateDecode /Length ";
        pdf += std::to_string (comp.size());
        pdf += " >>\nstream\n";
        pdf.append (comp);
        pdf += "\nendstream\n";
        endObj();
    }

    // Shared ExtGStates for opacity
    for (std::uint8_t a : allAlphas)
    {
        const std::string alphaStr = formatNum (static_cast<double> (a) / 255.0, 3);
        beginObj (impl_->gsObjByAlpha.at (a));
        pdf += "<< /Type /ExtGState /ca ";
        pdf += alphaStr;
        pdf += " /CA ";
        pdf += alphaStr;
        pdf += " >>\n";
        endObj();
    }

    // Pages and their compressed content streams
    for (std::size_t i = 0; i < impl_->pages.size(); ++i)
    {
        const auto& page = impl_->pages[i];
        beginObj (pageObjIds[i]);
        pdf += "<< /Type /Page /Parent 3 0 R /MediaBox [0 0 ";
        pdf += formatNum (page.widthMm * kPtPerMm, 3);
        pdf.push_back (' ');
        pdf += formatNum (page.heightMm * kPtPerMm, 3);
        pdf += "] /Resources <<";
        if (! page.usedGlyphs.empty())
        {
            pdf += " /XObject <<";
            for (int gi : page.usedGlyphs)
            {
                pdf.push_back (' ');
                pdf.push_back ('/');
                pdf += impl_->glyphs[static_cast<std::size_t> (gi)].name;
                pdf.push_back (' ');
                pdf += std::to_string (impl_->glyphs[static_cast<std::size_t> (gi)].objId);
                pdf += " 0 R";
            }
            pdf += " >>";
        }
        if (! page.usedAlphas.empty())
        {
            pdf += " /ExtGState <<";
            for (std::uint8_t a : page.usedAlphas)
            {
                pdf += " /GS";
                pdf += std::to_string (a);
                pdf.push_back (' ');
                pdf += std::to_string (impl_->gsObjByAlpha.at (a));
                pdf += " 0 R";
            }
            pdf += " >>";
        }
        pdf += " >> /Contents ";
        pdf += std::to_string (contentObjIds[i]);
        pdf += " 0 R >>\n";
        endObj();

        const std::string comp = zlibCompress (page.stream);
        beginObj (contentObjIds[i]);
        pdf += "<< /Filter /FlateDecode /Length ";
        pdf += std::to_string (comp.size());
        pdf += " >>\nstream\n";
        pdf.append (comp);
        pdf += "\nendstream\n";
        endObj();
    }

    const std::size_t xrefOffset = pdf.size();
    pdf += "xref\n0 ";
    pdf += std::to_string (nextId);
    pdf += "\n0000000000 65535 f \n";
    for (int id = 1; id < nextId; ++id)
    {
        char line[32];
        std::snprintf (line, sizeof (line), "%010zu 00000 n \n", offsets[static_cast<std::size_t> (id)]);
        pdf += line;
    }

    pdf += "trailer\n<< /Size ";
    pdf += std::to_string (nextId);
    pdf += " /Root 1 0 R /Info 2 0 R >>\nstartxref\n";
    pdf += std::to_string (xrefOffset);
    pdf += "\n%%EOF\n";

    return pdf;
}

// ---------------------------------------------------------------- SvgCanvas

struct SvgCanvas::Impl
{
    std::vector<std::string> finishedPages;
    double widthMm = 0.0;
    double heightMm = 0.0;
    std::string body;
    std::map<std::string, std::string> glyphIdByKey;
    std::vector<std::pair<std::string, GlyphPtr>> defs;
    int noteDepth = 0;
    bool inPage = false;
};

SvgCanvas::SvgCanvas() : impl_ (std::make_unique<Impl>()) {}
SvgCanvas::~SvgCanvas() = default;

void SvgCanvas::beginPage (double widthMm, double heightMm)
{
    impl_->widthMm = widthMm;
    impl_->heightMm = heightMm;
    impl_->body.clear();
    impl_->glyphIdByKey.clear();
    impl_->defs.clear();
    impl_->noteDepth = 0;
    impl_->inPage = true;
}

void SvgCanvas::endPage()
{
    if (! impl_->inPage)
        return;
    while (impl_->noteDepth > 0)
    {
        impl_->body += "</g>\n";
        --impl_->noteDepth;
    }

    std::string svg;
    svg.reserve (impl_->body.size() + impl_->defs.size() * 128 + 256);
    svg += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    svg += "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"";
    svg += formatNum (impl_->widthMm, 3);
    svg += "mm\" height=\"";
    svg += formatNum (impl_->heightMm, 3);
    svg += "mm\" viewBox=\"0 0 ";
    svg += formatNum (impl_->widthMm, 3);
    svg.push_back (' ');
    svg += formatNum (impl_->heightMm, 3);
    svg += "\">\n";

    if (! impl_->defs.empty())
    {
        svg += "<defs>\n";
        for (const auto& [id, g] : impl_->defs)
        {
            svg += "<path id=\"";
            svg += id;
            svg += "\" d=\"";
            writeSvgPathData (svg, g->path);
            svg += "\"/>\n";
        }
        svg += "</defs>\n";
    }

    svg += impl_->body;
    svg += "</svg>\n";
    impl_->finishedPages.push_back (std::move (svg));
    impl_->inPage = false;
}

void SvgCanvas::fill (const VPath& path, std::uint32_t argb)
{
    if (! impl_->inPage || path.empty() || alphaByte (argb) == 0)
        return;
    impl_->body += "<path d=\"";
    writeSvgPathData (impl_->body, path);
    impl_->body += "\" fill=\"";
    impl_->body += hexColor (argb);
    impl_->body.push_back ('"');
    const std::uint8_t a = alphaByte (argb);
    if (a < 255)
    {
        impl_->body += " fill-opacity=\"";
        impl_->body += formatNum (static_cast<double> (a) / 255.0, 3);
        impl_->body.push_back ('"');
    }
    impl_->body += "/>\n";
}

void SvgCanvas::stroke (const VPath& path, double widthMm, std::uint32_t argb, LineCap cap)
{
    if (! impl_->inPage || path.empty() || widthMm <= 0.0 || alphaByte (argb) == 0)
        return;
    impl_->body += "<path d=\"";
    writeSvgPathData (impl_->body, path);
    impl_->body += "\" fill=\"none\" stroke=\"";
    impl_->body += hexColor (argb);
    impl_->body += "\" stroke-width=\"";
    impl_->body += formatNum (widthMm, 3);
    impl_->body.push_back ('"');
    if (cap == LineCap::Round)
        impl_->body += " stroke-linecap=\"round\" stroke-linejoin=\"round\"";
    const std::uint8_t a = alphaByte (argb);
    if (a < 255)
    {
        impl_->body += " stroke-opacity=\"";
        impl_->body += formatNum (static_cast<double> (a) / 255.0, 3);
        impl_->body.push_back ('"');
    }
    impl_->body += "/>\n";
}

void SvgCanvas::glyph (const GlyphPtr& g, const Affine& m, std::uint32_t argb)
{
    if (! impl_->inPage || g == nullptr || g->path.empty() || alphaByte (argb) == 0)
        return;

    std::string id;
    if (const auto it = impl_->glyphIdByKey.find (g->key); it != impl_->glyphIdByKey.end())
    {
        id = it->second;
    }
    else
    {
        id = "g" + std::to_string (impl_->defs.size());
        impl_->glyphIdByKey.emplace (g->key, id);
        impl_->defs.emplace_back (id, g);
    }

    impl_->body += "<use href=\"#";
    impl_->body += id;
    impl_->body += "\" transform=\"matrix(";
    impl_->body += formatNum (m.a, 3);
    impl_->body.push_back (' ');
    impl_->body += formatNum (m.b, 3);
    impl_->body.push_back (' ');
    impl_->body += formatNum (m.c, 3);
    impl_->body.push_back (' ');
    impl_->body += formatNum (m.d, 3);
    impl_->body.push_back (' ');
    impl_->body += formatNum (m.tx, 3);
    impl_->body.push_back (' ');
    impl_->body += formatNum (m.ty, 3);
    impl_->body += ")\" fill=\"";
    impl_->body += hexColor (argb);
    impl_->body.push_back ('"');
    const std::uint8_t a = alphaByte (argb);
    if (a < 255)
    {
        impl_->body += " fill-opacity=\"";
        impl_->body += formatNum (static_cast<double> (a) / 255.0, 3);
        impl_->body.push_back ('"');
    }
    impl_->body += "/>\n";
}

void SvgCanvas::beginNote (const std::vector<std::uint32_t>& noteIds)
{
    if (! impl_->inPage)
        return;
    impl_->body += "<g data-notes=\"";
    for (std::size_t i = 0; i < noteIds.size(); ++i)
    {
        if (i > 0)
            impl_->body.push_back (' ');
        impl_->body += std::to_string (noteIds[i]);
    }
    impl_->body += "\">\n";
    ++impl_->noteDepth;
}

void SvgCanvas::endNote()
{
    if (! impl_->inPage || impl_->noteDepth <= 0)
        return;
    impl_->body += "</g>\n";
    --impl_->noteDepth;
}

const std::vector<std::string>& SvgCanvas::pages() const
{
    return impl_->finishedPages;
}

// ---------------------------------------------------------------- RecordingCanvas

namespace
{
void expandNoteBox (RecordedPage& page, int noteIdx, const Bounds& b, double pad = 0.0)
{
    if (noteIdx < 0 || noteIdx >= static_cast<int> (page.notes.size()) || ! b.valid)
        return;
    auto& box = page.notes[static_cast<std::size_t> (noteIdx)];
    box.x0 = std::min (box.x0, b.x0 - pad);
    box.y0 = std::min (box.y0, b.y0 - pad);
    box.x1 = std::max (box.x1, b.x1 + pad);
    box.y1 = std::max (box.y1, b.y1 + pad);
}
} // namespace

void RecordingCanvas::beginPage (double widthMm, double heightMm)
{
    pages.push_back ({ widthMm, heightMm, {}, {} });
    note_ = -1;
}

void RecordingCanvas::endPage()
{
    note_ = -1;
}

void RecordingCanvas::fill (const VPath& path, std::uint32_t argb)
{
    if (pages.empty() || path.empty() || alphaByte (argb) == 0)
        return;
    auto& page = pages.back();
    page.items.push_back ({ RecordedPage::Item::Kind::Fill, path, nullptr, {}, 0.0, LineCap::Butt, argb, note_ });
    if (note_ >= 0)
        expandNoteBox (page, note_, pathBounds (path));
}

void RecordingCanvas::stroke (const VPath& path, double widthMm, std::uint32_t argb, LineCap cap)
{
    if (pages.empty() || path.empty() || widthMm <= 0.0 || alphaByte (argb) == 0)
        return;
    auto& page = pages.back();
    page.items.push_back ({ RecordedPage::Item::Kind::Stroke, path, nullptr, {}, widthMm, cap, argb, note_ });
    if (note_ >= 0)
        expandNoteBox (page, note_, pathBounds (path), widthMm * 0.5);
}

void RecordingCanvas::glyph (const GlyphPtr& g, const Affine& m, std::uint32_t argb)
{
    if (pages.empty() || g == nullptr || g->path.empty() || alphaByte (argb) == 0)
        return;
    auto& page = pages.back();
    page.items.push_back ({ RecordedPage::Item::Kind::Glyph, {}, g, m, 0.0, LineCap::Butt, argb, note_ });
    if (note_ >= 0)
        expandNoteBox (page, note_, pathBounds (g->path, m));
}

void RecordingCanvas::beginNote (const std::vector<std::uint32_t>& noteIds)
{
    if (pages.empty())
        return;
    auto& page = pages.back();
    note_ = static_cast<int> (page.notes.size());
    constexpr double inf = 1e30;
    page.notes.push_back ({ noteIds, inf, inf, -inf, -inf });
}

void RecordingCanvas::endNote()
{
    note_ = -1;
}

} // namespace bl
