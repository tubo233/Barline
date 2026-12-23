// Vector drawing shared by the staff and jianpu renderers. Units are millimetres, origin top left, y down.
// Everything is reduced to filled or stroked paths (text and music glyphs become outlines), so the screen, PDF and SVG
// show exactly the same thing and exported files need no fonts.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bl
{

struct Pt { double x = 0, y = 0; };

struct VPath
{
    enum class Op : std::uint8_t { Move, Line, Cubic, Close };
    std::vector<Op> ops;
    std::vector<Pt> pts; // 1 per Move/Line, 3 per Cubic, 0 per Close

    void moveTo (double x, double y) { ops.push_back (Op::Move); pts.push_back ({ x, y }); }
    void lineTo (double x, double y) { ops.push_back (Op::Line); pts.push_back ({ x, y }); }
    void cubicTo (Pt a, Pt b, Pt c) { ops.push_back (Op::Cubic); pts.insert (pts.end(), { a, b, c }); }
    void close() { ops.push_back (Op::Close); }
    bool empty() const { return ops.empty(); }
    static VPath rect (double x, double y, double w, double h);
    static VPath circle (double cx, double cy, double r);
};

struct Affine { double a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0; }; // x' = a x + c y + tx, y' = b x + d y + ty

// An outline that is drawn many times (a digit, a note head). Output formats store it once and refer to it.
struct Glyph
{
    std::string key; // unique: font + code point
    VPath path; // in em units, y down, baseline at 0
};
using GlyphPtr = std::shared_ptr<const Glyph>;

enum class LineCap : std::uint8_t { Butt, Round };

class Canvas
{
public:
    virtual ~Canvas() = default;
    virtual void beginPage (double widthMm, double heightMm) = 0;
    virtual void endPage() = 0;
    virtual void fill (const VPath&, std::uint32_t argb = 0xFF000000) = 0;
    virtual void stroke (const VPath&, double widthMm, std::uint32_t argb = 0xFF000000, LineCap = LineCap::Butt) = 0;
    virtual void glyph (const GlyphPtr&, const Affine&, std::uint32_t argb = 0xFF000000) = 0;

    // Marks what belongs to a note so that the preview can highlight and hit-test it. `noteIds` are project note ids.
    virtual void beginNote (const std::vector<std::uint32_t>& noteIds) {}
    virtual void endNote() {}
};

// Text layout with system fonts through JUCE: finds a font that has the characters (Chinese included).
enum class TextStyle : std::uint8_t { Regular, Bold, Italic, Numerals }; // Numerals: upright digits for jianpu
class TextLayout
{
public:
    struct Placed { GlyphPtr glyph; double x; double scale; }; // x and scale in mm
    struct Line { std::vector<Placed> glyphs; double width = 0, ascent = 0, descent = 0; }; // mm
    static Line layout (const std::string& utf8, double sizeMm, TextStyle);
    // align: 0 left, 0.5 centre, 1 right; y is the baseline
    static void draw (Canvas&, const std::string& utf8, double x, double y, double sizeMm, TextStyle, double align = 0.0,
                      std::uint32_t argb = 0xFF000000);
};

// PDF 1.5, compressed streams, glyphs as form XObjects, document title/author metadata in UTF-16.
class PdfCanvas : public Canvas
{
public:
    PdfCanvas (std::string title, std::string author);
    ~PdfCanvas() override;
    void beginPage (double, double) override;
    void endPage() override;
    void fill (const VPath&, std::uint32_t) override;
    void stroke (const VPath&, double, std::uint32_t, LineCap) override;
    void glyph (const GlyphPtr&, const Affine&, std::uint32_t) override;
    std::string finish(); // the file's bytes
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One standalone SVG document per page.
class SvgCanvas : public Canvas
{
public:
    SvgCanvas();
    ~SvgCanvas() override;
    void beginPage (double, double) override;
    void endPage() override;
    void fill (const VPath&, std::uint32_t) override;
    void stroke (const VPath&, double, std::uint32_t, LineCap) override;
    void glyph (const GlyphPtr&, const Affine&, std::uint32_t) override;
    void beginNote (const std::vector<std::uint32_t>&) override; // <g data-notes="1 2 3">
    void endNote() override;
    const std::vector<std::string>& pages() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Records drawing commands for the screen: replayed at any zoom, with note rectangles for highlighting and clicks.
struct RecordedPage
{
    struct Item
    {
        enum class Kind : std::uint8_t { Fill, Stroke, Glyph } kind;
        VPath path;
        GlyphPtr glyph;
        Affine transform;
        double width = 0;
        LineCap cap = LineCap::Butt;
        std::uint32_t argb = 0xFF000000;
        int note = -1; // index into notes
    };
    struct NoteBox { std::vector<std::uint32_t> ids; double x0, y0, x1, y1; };
    double width = 0, height = 0; // mm
    std::vector<Item> items;
    std::vector<NoteBox> notes;
};

class RecordingCanvas : public Canvas
{
public:
    void beginPage (double, double) override;
    void endPage() override;
    void fill (const VPath&, std::uint32_t) override;
    void stroke (const VPath&, double, std::uint32_t, LineCap) override;
    void glyph (const GlyphPtr&, const Affine&, std::uint32_t) override;
    void beginNote (const std::vector<std::uint32_t>&) override;
    void endNote() override;
    std::vector<RecordedPage> pages;
private:
    int note_ = -1;
};

} // namespace bl
