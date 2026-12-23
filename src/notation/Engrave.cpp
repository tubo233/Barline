#include "Engrave.h"
#include "SvgPath.h"
#include "core/Paths.h"
#include "core/ProjectEditor.h"

#include <nlohmann/json.hpp>

#pragma warning(push, 0)
#include "devicecontext.h"
#include "doc.h"
#include "glyph.h"
#include "object.h"
#include "page.h"
#include "pghead.h"
#include "pugixml.hpp"
#include "resources.h"
#include "toolkit.h"
#include "vrv.h"
#pragma warning(pop)

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <numbers>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Verovio 6.5.0 vendors HarfBuzz 14.2.1 while JUCE 8 embeds HarfBuzz 10.1.0 in bl_juce.lib with unprefixed
// symbols. The only entry point Verovio imports that JUCE 10.1.0 lacks is hb_font_draw_glyph_or_fail (added
// in HarfBuzz 11.2.0). Forwarding it to hb_font_draw_glyph avoids pulling verovio-harfbuzz.cc.obj out of
// verovio.lib and eliminates duplicate-symbol linker errors without editing CMake or third-party deps.
extern "C"
{
    struct hb_font_t;
    struct hb_face_t;
    struct hb_draw_funcs_t;
    hb_face_t* hb_font_get_face (hb_font_t*);
    unsigned int hb_face_get_glyph_count (const hb_face_t*);
    void hb_font_draw_glyph (hb_font_t*, unsigned int glyph, hb_draw_funcs_t*, void* draw_data);

    int hb_font_draw_glyph_or_fail (hb_font_t* font, unsigned int glyph, hb_draw_funcs_t* dfuncs, void* draw_data)
    {
        if (font == nullptr || dfuncs == nullptr)
            return 0;
        const hb_face_t* face = hb_font_get_face (font);
        if (face == nullptr || glyph >= hb_face_get_glyph_count (face))
            return 0;
        hb_font_draw_glyph (font, glyph, dfuncs, draw_data);
        return 1;
    }
}

namespace bl
{

using notation_internal::Bounds;
using notation_internal::dashPath;
using notation_internal::ellipsePath;
using notation_internal::ellipticArcPath;
using notation_internal::parseSvgPath;
using notation_internal::roundedRectPath;

namespace
{

constexpr double kPi = std::numbers::pi;
constexpr double kVrvUnitMm = 0.875; // 8 MEI units * 0.875 mm = 7.0 mm staff height at scale 1.0
constexpr double kVrvUnitsPerMm = 10.0; // Verovio pageWidth/pageHeight options are in 0.1 mm units
constexpr double kDcUnitsPerMmAt100 = 100.0; // 10 (0.1 mm) * DEFINITION_FACTOR (10)
constexpr int kMinVrvPageSize = 100;
constexpr int kMaxVrvPageWidth = 100000;
constexpr int kMaxVrvPageHeight = 60000;

std::mutex& verovioMutex()
{
    static std::mutex m;
    return m;
}

std::string utf8FromU32 (const std::u32string& s)
{
    return vrv::UTF32to8 (s);
}

int parseCssColor (const std::string& s)
{
    if (s.empty())
        return COLOR_NONE;
    if (s[0] == '#')
    {
        if (s.size() == 4)
        {
            auto hex = [] (char c) -> int
            {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return 0;
            };
            const int r = hex (s[1]) * 17;
            const int g = hex (s[2]) * 17;
            const int b = hex (s[3]) * 17;
            return (r << 16) | (g << 8) | b;
        }
        if (s.size() >= 7)
        {
            char* end = nullptr;
            const unsigned long v = std::strtoul (s.c_str() + 1, &end, 16);
            if (end == s.c_str() + 7)
                return static_cast<int> (v & 0xFFFFFFu);
        }
    }
    if (s == "black") return 0x000000;
    if (s == "white") return 0xFFFFFF;
    if (s == "red") return 0xFF0000;
    if (s == "green") return 0x008000;
    if (s == "blue") return 0x0000FF;
    if (s == "silver") return 0xC0C0C0;
    if (s == "gray" || s == "grey") return 0x808080;
    return COLOR_NONE;
}

std::uint32_t toArgb (int color, float opacity, int inheritedColor)
{
    const float op = (opacity < 0.0f) ? 1.0f : std::clamp (opacity, 0.0f, 1.0f);
    const auto a = static_cast<std::uint32_t> (std::lround (op * 255.0f));
    int resolved = color;
    if (resolved == COLOR_NONE)
        resolved = inheritedColor;
    if (resolved == COLOR_NONE)
        resolved = COLOR_BLACK;
    return (a << 24) | (static_cast<std::uint32_t> (resolved) & 0xFFFFFFu);
}

Affine compose (const Affine& outer, const Affine& inner)
{
    return {
        outer.a * inner.a + outer.c * inner.b,
        outer.b * inner.a + outer.d * inner.b,
        outer.a * inner.c + outer.c * inner.d,
        outer.b * inner.c + outer.d * inner.d,
        outer.a * inner.tx + outer.c * inner.ty + outer.tx,
        outer.b * inner.tx + outer.d * inner.ty + outer.ty,
    };
}

Affine rotationAround (double ox, double oy, double angleDeg)
{
    const double rad = angleDeg * (kPi / 180.0);
    const double c = std::cos (rad);
    const double s = std::sin (rad);
    return { c, s, -s, c, ox - c * ox + s * oy, oy - s * ox - c * oy };
}

TextStyle textStyleForFont (const vrv::FontInfo& font)
{
    if (font.GetWeight() == vrv::FONTWEIGHT_bold)
        return TextStyle::Bold;
    if (font.GetStyle() == vrv::FONTSTYLE_italic || font.GetStyle() == vrv::FONTSTYLE_oblique)
        return TextStyle::Italic;
    return TextStyle::Regular;
}

std::string verovioResourcePath()
{
    return toUtf8 (resourceDir() / "verovio");
}

void initToolkitResources (vrv::Toolkit& toolkit)
{
    vrv::EnableLog (vrv::LOG_WARNING);
    vrv::EnableLogToBuffer (true);
    const std::string resPath = verovioResourcePath();
    if (! toolkit.SetResourcePath (resPath))
        throw EditError ("无法加载 Verovio 乐谱资源：" + resPath + "\n" + toolkit.GetLog());
}

void loadMusicXmlOrThrow (vrv::Toolkit& toolkit, const std::string& xml)
{
    if (! toolkit.LoadData (xml) || toolkit.GetPageCount() <= 0)
        throw EditError ("无法解析 MusicXML：\n" + toolkit.GetLog());
}

class VerovioDeviceContext final : public vrv::DeviceContext
{
public:
    VerovioDeviceContext (Canvas& canvas, double pageWidthMm, double pageHeightMm,
                          double offsetXMm, double offsetYMm, double mmPerDcUnit,
                          bool showBarNumbers, const XmlNoteIds& noteIds,
                          std::map<std::pair<std::uint64_t, int>, GlyphPtr>& glyphCache,
                          int pageIndex = 0, int pageCount = 1,
                          std::function<void (int, int, Canvas&)> drawChrome = {})
        : vrv::DeviceContext (vrv::CUSTOM_DEVICE_CONTEXT),
          canvas_ (canvas),
          pageWidthMm_ (pageWidthMm),
          pageHeightMm_ (pageHeightMm),
          offsetXMm_ (offsetXMm),
          offsetYMm_ (offsetYMm),
          mmPerDcUnit_ (mmPerDcUnit),
          showBarNumbers_ (showBarNumbers),
          noteIds_ (noteIds),
          glyphCache_ (glyphCache),
          pageIndex_ (pageIndex),
          pageCount_ (pageCount),
          drawChrome_ (std::move (drawChrome))
    {
        stack_.push_back ({});
    }

    bool hidePageHeader = false; // set when the header only reserves space for the caller's title block
    int pageHeaderUnits = 0;     // height of the page header drawn last, in Verovio units

    void SetBackground (int, int) override {}
    void SetBackgroundImage (void*, double) override {}
    void SetBackgroundMode (int) override {}
    void SetTextForeground (int color) override { m_brushStack.top().SetColor (color); }
    void SetTextBackground (int) override {}

    void SetLogicalOrigin (int x, int y) override
    {
        originX_ = -x;
        originY_ = -y;
    }

    vrv::Point GetLogicalOrigin() override { return vrv::Point (originX_, originY_); }

    void StartPage() override
    {
        canvas_.beginPage (pageWidthMm_, pageHeightMm_);
    }

    void EndPage() override
    {
        flushText();
        while (stack_.size() > 1)
            popGraphic();
        if (drawChrome_)
            drawChrome_ (pageIndex_, pageCount_, canvas_);
        flushPendingLabels();
        canvas_.endPage();
    }

    void StartGraphic (vrv::Object* object, const std::string&, const std::string& gId,
                       vrv::GraphicID graphicID, bool) override
    {
        GraphicState st = stack_.back();
        st.isNote = false;
        st.noteEmitted = false;
        st.noteIds.clear();

        if (object != nullptr)
        {
            if (! showBarNumbers_ && object->Is (vrv::MNUM))
                st.suppressed = true;
            if (object->Is (vrv::VERSE) || object->Is (vrv::SYL))
                st.suppressNoteTag = true;
            if (object->Is (vrv::PGHEAD))
            {
                st.inPgHead = true;
                st.suppressed = hidePageHeader;
                const auto* header = vrv_cast<const vrv::PgHead*> (object);
                const auto* page = header->GetDrawingPage(); // the header itself hangs below the score, not the document
                const auto* doc = page != nullptr ? vrv_cast<const vrv::Doc*> (page->GetFirstAncestor (vrv::DOC)) : nullptr;
                pageHeaderUnits = doc != nullptr ? header->GetTotalHeight (doc) : 0;
            }
            if (object->Is (vrv::LABEL) || object->Is (vrv::LABELABBR))
            {
                const auto* parent = object->GetParent();
                st.labelKind = (parent != nullptr && parent->Is (vrv::STAFFGRP))
                    ? LabelKind::Group
                    : LabelKind::Part;
            }
            if (object->Is (vrv::NOTE) && graphicID == vrv::PRIMARY && ! noteIds_.empty())
            {
                auto it = noteIds_.find (gId);
                if (it == noteIds_.end() && ! object->GetID().empty())
                    it = noteIds_.find (object->GetID());
                if (it != noteIds_.end() && ! it->second.empty())
                {
                    st.isNote = true;
                    st.noteIds = it->second;
                }
            }
        }
        stack_.push_back (std::move (st));
    }

    void EndGraphic (vrv::Object*, vrv::View*) override { popGraphic(); }

    void StartCustomGraphic (const std::string&, std::string, std::string) override
    {
        GraphicState st = stack_.back();
        st.isNote = false;
        st.noteEmitted = false;
        st.noteIds.clear();
        stack_.push_back (std::move (st));
    }

    void EndCustomGraphic() override { popGraphic(); }

    void SetCustomGraphicColor (const std::string& color) override
    {
        const int c = parseCssColor (color);
        if (c != COLOR_NONE)
            stack_.back().inheritedColor = c;
    }

    void ResumeGraphic (vrv::Object*, std::string) override
    {
        GraphicState st = stack_.back();
        st.isNote = false;
        st.noteEmitted = false;
        st.noteIds.clear();
        stack_.push_back (std::move (st));
    }

    void EndResumedGraphic (vrv::Object*, vrv::View*) override { popGraphic(); }

    void StartTextGraphic (vrv::Object* object, const std::string& gClass, const std::string& gId) override
    {
        StartGraphic (object, gClass, gId, vrv::PRIMARY, false);
    }

    void EndTextGraphic (vrv::Object* object, vrv::View* view) override { EndGraphic (object, view); }

    void RotateGraphic (vrv::Point const& orig, double angle) override
    {
        if (std::abs (angle) < 1e-6)
            return;
        stack_.back().transform = compose (stack_.back().transform, rotationAround (orig.x, orig.y, angle));
    }

    void DrawQuadBezierPath (vrv::Point bezier[3]) override
    {
        VPath p;
        const Pt p0 = dcToMm (bezier[0].x, bezier[0].y);
        const Pt q = dcToMm (bezier[1].x, bezier[1].y);
        const Pt p1 = dcToMm (bezier[2].x, bezier[2].y);
        p.moveTo (p0.x, p0.y);
        p.cubicTo ({ p0.x + (2.0 / 3.0) * (q.x - p0.x), p0.y + (2.0 / 3.0) * (q.y - p0.y) },
                   { p1.x + (2.0 / 3.0) * (q.x - p1.x), p1.y + (2.0 / 3.0) * (q.y - p1.y) },
                   p1);
        strokeWithPen (p, LineCap::Round);
    }

    void DrawCubicBezierPath (vrv::Point bezier[4]) override
    {
        VPath p;
        const Pt p0 = dcToMm (bezier[0].x, bezier[0].y);
        const Pt c1 = dcToMm (bezier[1].x, bezier[1].y);
        const Pt c2 = dcToMm (bezier[2].x, bezier[2].y);
        const Pt p1 = dcToMm (bezier[3].x, bezier[3].y);
        p.moveTo (p0.x, p0.y);
        p.cubicTo (c1, c2, p1);
        strokeWithPen (p, LineCap::Round);
    }

    void DrawCubicBezierPathFilled (vrv::Point bezier1[4], vrv::Point bezier2[4]) override
    {
        VPath p;
        const Pt a0 = dcToMm (bezier1[0].x, bezier1[0].y);
        const Pt a1 = dcToMm (bezier1[1].x, bezier1[1].y);
        const Pt a2 = dcToMm (bezier1[2].x, bezier1[2].y);
        const Pt a3 = dcToMm (bezier1[3].x, bezier1[3].y);
        const Pt b2 = dcToMm (bezier2[2].x, bezier2[2].y);
        const Pt b1 = dcToMm (bezier2[1].x, bezier2[1].y);
        const Pt b0 = dcToMm (bezier2[0].x, bezier2[0].y);
        p.moveTo (a0.x, a0.y);
        p.cubicTo (a1, a2, a3);
        p.cubicTo (b2, b1, b0);
        p.close();
        fillWithBrush (p);
        strokeWithPen (p, LineCap::Round);
    }

    void DrawBentParallelogramFilled (vrv::Point side[4], int height) override
    {
        VPath p;
        const Pt t0 = dcToMm (side[0].x, side[0].y);
        const Pt t1 = dcToMm (side[1].x, side[1].y);
        const Pt t2 = dcToMm (side[2].x, side[2].y);
        const Pt t3 = dcToMm (side[3].x, side[3].y);
        const Pt b3 = dcToMm (side[3].x, side[3].y + height);
        const Pt b2 = dcToMm (side[2].x, side[2].y + height);
        const Pt b1 = dcToMm (side[1].x, side[1].y + height);
        const Pt b0 = dcToMm (side[0].x, side[0].y + height);
        p.moveTo (t0.x, t0.y);
        p.cubicTo (t1, t2, t3);
        p.lineTo (b3.x, b3.y);
        p.cubicTo (b2, b1, b0);
        p.close();
        fillWithBrush (p);
        strokeWithPen (p, LineCap::Round);
    }

    void DrawCircle (int x, int y, int radius) override
    {
        DrawEllipse (x - radius, y - radius, 2 * radius, 2 * radius);
    }

    void DrawEllipse (int x, int y, int width, int height) override
    {
        const double rw = static_cast<double> (width) * 0.5;
        const double rh = static_cast<double> (height) * 0.5;
        const VPath p = notation_internal::transformPath (ellipsePath (x + rw, y + rh, std::abs (rw), std::abs (rh)), dcToMmAffine());
        fillAndStroke (p, LineCap::Butt);
    }

    void DrawEllipticArc (int x, int y, int width, int height, double start, double end) override
    {
        const double rw = static_cast<double> (width) * 0.5;
        const double rh = static_cast<double> (height) * 0.5;
        const VPath p = notation_internal::transformPath (
            ellipticArcPath (x + rw, y + rh, std::abs (rw), std::abs (rh), start, end), dcToMmAffine());
        fillAndStroke (p, LineCap::Round);
    }

    void DrawLine (int x1, int y1, int x2, int y2) override
    {
        VPath p;
        const Pt a = dcToMm (x1, y1);
        const Pt b = dcToMm (x2, y2);
        p.moveTo (a.x, a.y);
        p.lineTo (b.x, b.y);
        strokeWithPen (p, LineCap::Butt);
    }

    void DrawPolyline (int n, vrv::Point points[], bool close) override
    {
        if (n <= 0)
            return;
        VPath p;
        const Pt first = dcToMm (points[0].x, points[0].y);
        p.moveTo (first.x, first.y);
        for (int i = 1; i < n; ++i)
        {
            const Pt q = dcToMm (points[i].x, points[i].y);
            p.lineTo (q.x, q.y);
        }
        if (close)
            p.close();
        strokeWithPen (p, LineCap::Round);
    }

    void DrawPolygon (int n, vrv::Point points[]) override
    {
        if (n <= 0)
            return;
        VPath p;
        const Pt first = dcToMm (points[0].x, points[0].y);
        p.moveTo (first.x, first.y);
        for (int i = 1; i < n; ++i)
        {
            const Pt q = dcToMm (points[i].x, points[i].y);
            p.lineTo (q.x, q.y);
        }
        p.close();
        fillAndStroke (p, LineCap::Butt);
    }

    void DrawRectangle (int x, int y, int width, int height) override
    {
        DrawRoundedRectangle (x, y, width, height, 0);
    }

    void DrawRoundedRectangle (int x, int y, int width, int height, int radius) override
    {
        const VPath p = notation_internal::transformPath (
            roundedRectPath (x, y, width, height, radius), dcToMmAffine());
        fillAndStroke (p, LineCap::Butt);
    }

    void StartText (int x, int y, vrv::data_HORIZONTALALIGNMENT alignment) override
    {
        flushText();
        textActive_ = true;
        textX_ = x;
        textY_ = y;
        textAlign_ = alignment;
        textRuns_.clear();
    }

    void MoveTextTo (int x, int y, vrv::data_HORIZONTALALIGNMENT alignment) override
    {
        flushText();
        textX_ = x;
        textY_ = y;
        if (alignment != vrv::HORIZONTALALIGNMENT_NONE)
            textAlign_ = alignment;
    }

    void MoveTextVerticallyTo (int y) override
    {
        textY_ = y;
    }

    void EndText() override
    {
        flushText();
        textActive_ = false;
    }

    void DrawText (const std::string& text, const std::u32string& wtext, int x, int y, int, int) override
    {
        if (stack_.back().suppressed || m_fontStack.empty())
            return;
        if (x != VRV_UNSET && y != VRV_UNSET)
        {
            flushText();
            textX_ = x;
            textY_ = y;
        }

        const vrv::FontInfo& font = *m_fontStack.top();
        const auto& brush = m_brushStack.top();
        const std::uint32_t argb = toArgb (brush.GetColor(), brush.GetOpacity(), stack_.back().inheritedColor);

        TextRun run;
        run.font = font;
        run.yDc = textY_;
        run.argb = argb;
        run.isSmufl = (font.GetSmuflFont() != vrv::SMUFL_NONE);
        if (run.isSmufl)
        {
            run.wtext = ! wtext.empty() ? wtext : vrv::UTF8to32 (text);
            run.widthMm = measureMusicTextDc (run.wtext, run.font) * mmPerDcUnit_;
        }
        else
        {
            run.utf8 = ! wtext.empty() ? utf8FromU32 (wtext) : text;
            run.layout = TextLayout::layout (run.utf8, font.GetPointSize() * mmPerDcUnit_, textStyleForFont (font));
            run.widthMm = run.layout.width;
        }

        if (! textActive_)
        {
            textRuns_.push_back (std::move (run));
            flushText();
            return;
        }
        textRuns_.push_back (std::move (run));
    }

    void DrawRotatedText (const std::string& text, int x, int y, double angle) override
    {
        if (stack_.back().suppressed || m_fontStack.empty() || text.empty())
            return;
        if (! beginDrawingIfVisible())
            return;

        const vrv::FontInfo& font = *m_fontStack.top();
        const auto& brush = m_brushStack.top();
        const std::uint32_t argb = toArgb (brush.GetColor(), brush.GetOpacity(), stack_.back().inheritedColor);
        const double sizeMm = font.GetPointSize() * mmPerDcUnit_;
        const auto line = TextLayout::layout (text, sizeMm, textStyleForFont (font));
        const Affine base = compose (dcToMmAffine(), rotationAround (x, y, angle));

        for (const auto& pg : line.glyphs)
        {
            const double gxDc = x + pg.x / mmPerDcUnit_;
            const double sDc = pg.scale / mmPerDcUnit_;
            const Affine m = compose (base, Affine { sDc, 0.0, 0.0, sDc, gxDc, static_cast<double> (y) });
            canvas_.glyph (pg.glyph, m, argb);
        }
    }

    void DrawMusicText (const std::u32string& text, int x, int y, bool) override
    {
        if (stack_.back().suppressed || m_fontStack.empty() || text.empty())
            return;
        if (! beginDrawingIfVisible())
            return;

        const vrv::FontInfo& font = *m_fontStack.top();
        const auto& brush = m_brushStack.top();
        const std::uint32_t argb = toArgb (brush.GetColor(), brush.GetOpacity(), stack_.back().inheritedColor);
        emitMusicTextAt (text, static_cast<double> (x), static_cast<double> (y), font, argb);
    }

    void DrawSpline (int, vrv::Point[]) override {}
    void DrawGraphicUri (int, int, int, int, const std::string&) override {}
    void DrawBackgroundImage (int, int) override {}

    void DrawSvgShape (int x, int y, int, int, double scale, pugi::xml_node svg) override
    {
        if (stack_.back().suppressed || ! svg)
            return;
        const Affine local { scale * DEFINITION_FACTOR, 0.0, 0.0, scale * DEFINITION_FACTOR,
                             static_cast<double> (x), static_cast<double> (y) };
        const Affine xf = compose (dcToMmAffine(), local);
        for (pugi::xml_node child : svg.children())
            drawSvgNode (child, xf);
    }

private:
    enum class LabelKind : std::uint8_t { None, Part, Group };

    struct GraphicState
    {
        Affine transform;
        int inheritedColor = COLOR_NONE;
        bool suppressed = false;
        bool suppressNoteTag = false;
        bool inPgHead = false;
        LabelKind labelKind = LabelKind::None;
        bool isNote = false;
        bool noteEmitted = false;
        std::vector<std::uint32_t> noteIds;
    };

    struct PendingGlyph
    {
        GlyphPtr glyph;
        Affine transform;
        std::uint32_t argb = 0xFF000000;
    };

    struct PendingLabel
    {
        LabelKind kind = LabelKind::Part;
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
        std::vector<PendingGlyph> glyphs;
    };

    struct PgHeadLine
    {
        double x0 = 0.0, x1 = 0.0, y0 = 0.0, y1 = 0.0, baseline = 0.0;
    };

    struct TextRun
    {
        vrv::FontInfo font;
        bool isSmufl = false;
        std::string utf8;
        std::u32string wtext;
        TextLayout::Line layout;
        int yDc = 0;
        std::uint32_t argb = 0xFF000000;
        double widthMm = 0.0;
    };

    Affine dcToMmAffine() const
    {
        const Affine origin { 1.0, 0.0, 0.0, 1.0, static_cast<double> (originX_), static_cast<double> (originY_) };
        const Affine scaleOff { mmPerDcUnit_, 0.0, 0.0, mmPerDcUnit_, offsetXMm_, offsetYMm_ };
        return compose (scaleOff, compose (origin, stack_.back().transform));
    }

    Pt dcToMm (double x, double y) const
    {
        return notation_internal::applyAffine (dcToMmAffine(), { x, y });
    }

    bool beginDrawingIfVisible()
    {
        auto& st = stack_.back();
        if (st.suppressed)
            return false;
        if (st.suppressNoteTag || activeNoteDepth_ > 0)
            return true;

        for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        {
            if (it->isNote)
            {
                if (! it->noteEmitted)
                {
                    canvas_.beginNote (it->noteIds);
                    it->noteEmitted = true;
                    activeNoteDepth_ = 1;
                }
                break;
            }
        }
        return true;
    }

    void popGraphic()
    {
        if (stack_.size() <= 1)
            return;
        if (stack_.back().noteEmitted)
        {
            flushText();
            canvas_.endNote();
            activeNoteDepth_ = 0;
        }
        stack_.pop_back();
    }

    void fillWithBrush (const VPath& p)
    {
        const auto& brush = m_brushStack.top();
        if (brush.HasOpacity() && brush.GetOpacity() <= 0.0f)
            return;
        const std::uint32_t argb = toArgb (brush.GetColor(), brush.GetOpacity(), stack_.back().inheritedColor);
        if ((argb >> 24) == 0 || ! beginDrawingIfVisible())
            return;
        canvas_.fill (p, argb);
    }

    void strokeWithPen (const VPath& p, LineCap defaultCap)
    {
        const auto& pen = m_penStack.top();
        if (pen.GetWidth() <= 0)
            return;
        if (pen.HasOpacity() && pen.GetOpacity() <= 0.0f)
            return;
        const std::uint32_t argb = toArgb (pen.GetColor(), pen.GetOpacity(), stack_.back().inheritedColor);
        if ((argb >> 24) == 0 || ! beginDrawingIfVisible())
            return;

        LineCap cap = defaultCap;
        if (pen.GetLineCap() == vrv::LINECAP_ROUND)
            cap = LineCap::Round;
        else if (pen.GetLineCap() == vrv::LINECAP_BUTT)
            cap = LineCap::Butt;

        const double widthMm = pen.GetWidth() * mmPerDcUnit_;
        if (pen.GetDashLength() > 0)
        {
            const double dashMm = pen.GetDashLength() * mmPerDcUnit_;
            const double gapMm = (pen.GetGapLength() > 0 ? pen.GetGapLength() : pen.GetDashLength()) * mmPerDcUnit_;
            canvas_.stroke (dashPath (p, dashMm, gapMm), widthMm, argb, cap);
        }
        else
        {
            canvas_.stroke (p, widthMm, argb, cap);
        }
    }

    void fillAndStroke (const VPath& p, LineCap defaultCap)
    {
        fillWithBrush (p);
        strokeWithPen (p, defaultCap);
    }

    GlyphPtr getMusicGlyphOutline (const vrv::Glyph* g)
    {
        if (g == nullptr)
            return nullptr;
        const auto key = std::make_pair (g->GetFaceIdentity(), g->GetGlyphId());
        if (const auto it = glyphCache_.find (key); it != glyphCache_.end())
            return it->second;

        const auto* resources = GetResources();
        if (resources == nullptr)
            return nullptr;
        const auto outline = resources->GetFontStore().GetGlyphOutline (
            vrv::FontStore::FaceIdentity { g->GetFaceIdentity() }, g->GetGlyphId());
        if (! outline || outline->empty())
        {
            glyphCache_.emplace (key, nullptr);
            return nullptr;
        }

        // Verovio Glyph stores 10x the font's raw unitsPerEm, while FontStore outlines are in raw font units (y up).
        const double rawUpem = static_cast<double> (g->GetUnitsPerEm()) / static_cast<double> (DEFINITION_FACTOR);
        if (rawUpem <= 0.0)
            return nullptr;

        auto ptr = std::make_shared<Glyph>();
        ptr->key = "m:" + std::to_string (g->GetFaceIdentity()) + ":" + std::to_string (g->GetGlyphId());
        ptr->path = parseSvgPath (*outline, 1.0 / rawUpem, true);
        glyphCache_.emplace (key, ptr);
        return ptr;
    }

    const vrv::Glyph* lookupMusicGlyph (char32_t code, const vrv::FontInfo& font) const
    {
        const auto* resources = GetResources();
        if (resources == nullptr)
            return nullptr;
        std::string face = font.GetFaceName();
        if (font.GetSmuflFont() == vrv::SMUFL_FONT_FALLBACK)
            face = resources->GetFallbackFont();
        else if (face.empty())
            face = resources->GetCurrentFont();
        return resources->GetGlyph (code, face);
    }

    double measureMusicTextDc (const std::u32string& text, const vrv::FontInfo& font) const
    {
        double advance = 0.0;
        const double ptSize = static_cast<double> (font.GetPointSize());
        const double ratioX = static_cast<double> (font.GetWidthToHeightRatio());
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const auto* g = lookupMusicGlyph (text[i], font);
            if (g == nullptr)
                continue;
            if (i > 0 && font.GetLetterSpacing() != 0)
                advance += font.GetLetterSpacing();
            if (g->GetHorizAdvX() > 0)
            {
                advance += (static_cast<double> (g->GetHorizAdvX()) * ptSize / g->GetUnitsPerEm()) * ratioX;
            }
            else
            {
                int gx = 0, gy = 0, gw = 0, gh = 0;
                g->GetBoundingBox (gx, gy, gw, gh);
                advance += (static_cast<double> (gw) * ptSize / g->GetUnitsPerEm()) * ratioX;
            }
        }
        return advance;
    }

    void emitMusicTextAt (const std::u32string& text, double xDc, double yDc,
                          const vrv::FontInfo& font, std::uint32_t argb)
    {
        const double ptSize = static_cast<double> (font.GetPointSize());
        const double ratioX = static_cast<double> (font.GetWidthToHeightRatio());
        const Affine base = dcToMmAffine();

        double curX = xDc;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const auto* vg = lookupMusicGlyph (text[i], font);
            if (vg == nullptr)
                continue;
            if (i > 0 && font.GetLetterSpacing() != 0)
                curX += font.GetLetterSpacing();

            if (const auto gp = getMusicGlyphOutline (vg); gp != nullptr && ! gp->path.empty())
            {
                const Affine local { ptSize * ratioX, 0.0, 0.0, ptSize, curX, yDc };
                canvas_.glyph (gp, compose (base, local), argb);
            }

            if (vg->GetHorizAdvX() > 0)
            {
                curX += (static_cast<double> (vg->GetHorizAdvX()) * ptSize / vg->GetUnitsPerEm()) * ratioX;
            }
            else
            {
                int gx = 0, gy = 0, gw = 0, gh = 0;
                vg->GetBoundingBox (gx, gy, gw, gh);
                curX += (static_cast<double> (gw) * ptSize / vg->GetUnitsPerEm()) * ratioX;
            }
        }
    }

    void flushPendingLabels()
    {
        // Verovio lays out group labels using Tinos metrics, which underestimate CJK part-label widths.
        // Push any colliding STAFFGRP label left of the vertically overlapping STAFFDEF labels.
        for (auto& grp : pendingLabels_)
        {
            if (grp.kind != LabelKind::Group)
                continue;
            double minPartX0 = 1e30;
            for (const auto& part : pendingLabels_)
            {
                if (part.kind != LabelKind::Part)
                    continue;
                if (part.y1 > grp.y0 - 0.3 && part.y0 < grp.y1 + 0.3)
                    minPartX0 = std::min (minPartX0, part.x0);
            }
            const double gapMm = 1.5;
            if (minPartX0 < 1e29 && grp.x1 > minPartX0 - gapMm)
            {
                const double shift = (minPartX0 - gapMm) - grp.x1;
                grp.x0 += shift;
                grp.x1 += shift;
                for (auto& g : grp.glyphs)
                    g.transform.tx += shift;
            }
        }
        for (const auto& lbl : pendingLabels_)
            for (const auto& g : lbl.glyphs)
                canvas_.glyph (g.glyph, g.transform, g.argb);
        pendingLabels_.clear();
        pgHeadLines_.clear();
    }

    void flushText()
    {
        if (textRuns_.empty())
            return;

        double totalWidthMm = 0.0;
        for (const auto& run : textRuns_)
            totalWidthMm += run.widthMm;

        double cursorDcX = static_cast<double> (textX_);
        const double totalDcW = mmPerDcUnit_ > 0.0 ? totalWidthMm / mmPerDcUnit_ : 0.0;
        if (textAlign_ == vrv::HORIZONTALALIGNMENT_center)
            cursorDcX -= totalDcW * 0.5;
        else if (textAlign_ == vrv::HORIZONTALALIGNMENT_right)
            cursorDcX -= totalDcW;

        if (! beginDrawingIfVisible())
        {
            textRuns_.clear();
            return;
        }

        const Affine base = dcToMmAffine();
        const auto& st = stack_.back();

        // Guard stacked CJK header lines (title/subtitle) whose em-box height exceeds Verovio's Tinos line height.
        double yShiftMm = 0.0;
        if (st.inPgHead && activeNoteDepth_ == 0)
        {
            const Pt startMm = notation_internal::applyAffine (base, { cursorDcX, static_cast<double> (textY_) });
            double x0 = startMm.x;
            double x1 = startMm.x + totalWidthMm;
            double ascentMm = 0.0, descentMm = 0.0;
            for (const auto& run : textRuns_)
            {
                if (! run.isSmufl)
                {
                    ascentMm = std::max (ascentMm, run.layout.ascent);
                    descentMm = std::max (descentMm, run.layout.descent);
                }
            }
            if (ascentMm > 0.0)
            {
                double topY = startMm.y - ascentMm;
                double botY = startMm.y + descentMm;
                const double minGapMm = 0.9;
                for (const auto& prev : pgHeadLines_)
                {
                    const bool sameLine = std::abs (startMm.y - prev.baseline) <= 1.0;
                    const bool xOverlap = (x1 > prev.x0 && x0 < prev.x1);
                    if (! sameLine && xOverlap && prev.baseline < startMm.y && topY < prev.y1 + minGapMm)
                    {
                        const double needed = (prev.y1 + minGapMm) - topY;
                        yShiftMm = std::max (yShiftMm, needed);
                    }
                }
                topY += yShiftMm;
                botY += yShiftMm;
                pgHeadLines_.push_back ({ x0, x1, topY, botY, startMm.y + yShiftMm });
            }
        }

        const bool bufferLabel = (st.labelKind != LabelKind::None && activeNoteDepth_ == 0);
        PendingLabel lbl;
        lbl.kind = st.labelKind;
        lbl.x0 = 1e30;
        lbl.y0 = 1e30;
        lbl.x1 = -1e30;
        lbl.y1 = -1e30;

        for (const auto& run : textRuns_)
        {
            if (run.isSmufl)
            {
                emitMusicTextAt (run.wtext, cursorDcX, static_cast<double> (run.yDc), run.font, run.argb);
            }
            else
            {
                for (const auto& pg : run.layout.glyphs)
                {
                    const double gxDc = cursorDcX + pg.x / mmPerDcUnit_;
                    const double sDc = pg.scale / mmPerDcUnit_;
                    const Affine local { sDc, 0.0, 0.0, sDc, gxDc, static_cast<double> (run.yDc) };
                    Affine xf = compose (base, local);
                    xf.ty += yShiftMm;
                    if (bufferLabel)
                    {
                        const Bounds b = notation_internal::pathBounds (pg.glyph->path, xf);
                        if (b.valid)
                        {
                            lbl.x0 = std::min (lbl.x0, b.x0);
                            lbl.y0 = std::min (lbl.y0, b.y0);
                            lbl.x1 = std::max (lbl.x1, b.x1);
                            lbl.y1 = std::max (lbl.y1, b.y1);
                        }
                        lbl.glyphs.push_back ({ pg.glyph, xf, run.argb });
                    }
                    else
                    {
                        canvas_.glyph (pg.glyph, xf, run.argb);
                    }
                }
            }
            cursorDcX += mmPerDcUnit_ > 0.0 ? run.widthMm / mmPerDcUnit_ : 0.0;
        }

        if (bufferLabel && ! lbl.glyphs.empty())
            pendingLabels_.push_back (std::move (lbl));

        textRuns_.clear();
    }

    void drawSvgNode (pugi::xml_node node, const Affine& xf)
    {
        const std::string name = node.name();
        if (name == "g")
        {
            for (pugi::xml_node child : node.children())
                drawSvgNode (child, xf);
            return;
        }

        VPath path;
        if (name == "path")
        {
            path = notation_internal::transformPath (parseSvgPath (node.attribute ("d").as_string()), xf);
        }
        else if (name == "rect")
        {
            path = notation_internal::transformPath (
                roundedRectPath (node.attribute ("x").as_double(), node.attribute ("y").as_double(),
                                 node.attribute ("width").as_double(), node.attribute ("height").as_double(),
                                 node.attribute ("rx").as_double()),
                xf);
        }
        else if (name == "circle")
        {
            const double r = node.attribute ("r").as_double();
            path = notation_internal::transformPath (
                ellipsePath (node.attribute ("cx").as_double(), node.attribute ("cy").as_double(), r, r), xf);
        }
        else if (name == "ellipse")
        {
            path = notation_internal::transformPath (
                ellipsePath (node.attribute ("cx").as_double(), node.attribute ("cy").as_double(),
                             node.attribute ("rx").as_double(), node.attribute ("ry").as_double()),
                xf);
        }
        else if (name == "line")
        {
            const Pt a = notation_internal::applyAffine (xf, { node.attribute ("x1").as_double(), node.attribute ("y1").as_double() });
            const Pt b = notation_internal::applyAffine (xf, { node.attribute ("x2").as_double(), node.attribute ("y2").as_double() });
            path.moveTo (a.x, a.y);
            path.lineTo (b.x, b.y);
        }
        if (path.empty() || ! beginDrawingIfVisible())
            return;

        const std::string fillStr = node.attribute ("fill").as_string();
        const std::string strokeStr = node.attribute ("stroke").as_string();
        if (fillStr != "none")
            canvas_.fill (path, toArgb (parseCssColor (fillStr), 1.0f, stack_.back().inheritedColor));
        if (! strokeStr.empty() && strokeStr != "none")
        {
            const double sw = node.attribute ("stroke-width").as_double (1.0) * std::hypot (xf.a, xf.b);
            if (sw > 0.0)
                canvas_.stroke (path, sw, toArgb (parseCssColor (strokeStr), 1.0f, stack_.back().inheritedColor), LineCap::Round);
        }
    }

    Canvas& canvas_;
    double pageWidthMm_ = 0.0;
    double pageHeightMm_ = 0.0;
    double offsetXMm_ = 0.0;
    double offsetYMm_ = 0.0;
    double mmPerDcUnit_ = 0.01;
    bool showBarNumbers_ = true;
    const XmlNoteIds& noteIds_;
    std::map<std::pair<std::uint64_t, int>, GlyphPtr>& glyphCache_;
    int pageIndex_ = 0;
    int pageCount_ = 1;
    std::function<void (int, int, Canvas&)> drawChrome_;

    int originX_ = 0;
    int originY_ = 0;
    std::vector<GraphicState> stack_;
    int activeNoteDepth_ = 0;

    bool textActive_ = false;
    int textX_ = 0;
    int textY_ = 0;
    vrv::data_HORIZONTALALIGNMENT textAlign_ = vrv::HORIZONTALALIGNMENT_left;
    std::vector<TextRun> textRuns_;
    std::vector<PendingLabel> pendingLabels_;
    std::vector<PgHeadLine> pgHeadLines_;
};

class MeasureCanvas final : public Canvas
{
public:
    void beginPage (double widthMm, double heightMm) override
    {
        pageWidth = widthMm;
        pageHeight = heightMm;
        bounds = {};
    }

    void endPage() override {}

    void fill (const VPath& p, std::uint32_t argb) override
    {
        if ((argb >> 24) == 0)
            return;
        bounds.include (notation_internal::pathBounds (p));
    }

    void stroke (const VPath& p, double widthMm, std::uint32_t argb, LineCap) override
    {
        if ((argb >> 24) == 0 || widthMm <= 0.0)
            return;
        Bounds b = notation_internal::pathBounds (p);
        if (b.valid)
        {
            const double pad = widthMm * 0.5;
            b.x0 -= pad;
            b.y0 -= pad;
            b.x1 += pad;
            b.y1 += pad;
            bounds.include (b);
        }
    }

    void glyph (const GlyphPtr& g, const Affine& m, std::uint32_t argb) override
    {
        if (g == nullptr || (argb >> 24) == 0)
            return;
        bounds.include (notation_internal::pathBounds (g->path, m));
    }

    double pageWidth = 0.0;
    double pageHeight = 0.0;
    Bounds bounds;
};

int countXmlStaves (const std::string& xml)
{
    pugi::xml_document doc;
    if (! doc.load_buffer (xml.data(), xml.size()))
        return 1;
    int total = 0;
    for (pugi::xml_node part : doc.child ("score-partwise").children ("part"))
    {
        int staves = 1;
        for (const pugi::xpath_node& s : part.select_nodes (".//attributes/staves"))
            staves = std::max (staves, s.node().text().as_int (1));
        total += staves;
    }
    return std::max (1, total);
}

// The caller's title block needs room on the first page only, but Verovio has one height for all pages. It does give the
// first page room for a page header, so the difference is reserved there with a header of invisible lines.
struct TitleSpace
{
    int lines = 0;             // 0: no header, every page keeps the title's height free
    double bottomMargin = 0.0; // rest of the height, in Verovio's staff units

    bool operator== (const TitleSpace&) const = default;
};

double pageTopMm (const EngraveChrome& chrome, const TitleSpace& title, bool firstPage)
{
    if (! chrome.enabled)
        return 0.0;
    return firstPage || title.lines == 0 ? std::max (chrome.firstPageTopMm, chrome.otherPageTopMm) : chrome.otherPageTopMm;
}

void configureToolkit (vrv::Toolkit& toolkit, const PageSetup& setup, double effectiveScale, double extraLeftMm,
                       const EngraveChrome& chrome, const TitleSpace& title)
{
    const double topReserve = pageTopMm (chrome, title, false);
    const double bottomReserve = chrome.enabled ? chrome.footerMm : 0.0;
    const double availW = std::max (10.0, setup.width - 2.0 * setup.margin - extraLeftMm);
    const double availH = std::max (10.0, setup.height - 2.0 * setup.margin - topReserve - bottomReserve);
    const int vrvW = std::clamp (static_cast<int> (std::round (availW * kVrvUnitsPerMm / effectiveScale)),
                                 kMinVrvPageSize, kMaxVrvPageWidth);
    const int vrvH = std::clamp (static_cast<int> (std::round (availH * kVrvUnitsPerMm / effectiveScale)),
                                 kMinVrvPageSize, kMaxVrvPageHeight);

    nlohmann::json opts;
    opts["inputFrom"] = "musicxml";
    opts["breaks"] = "auto";
    opts["header"] = ! chrome.enabled ? "auto" : title.lines > 0 ? "encoded" : "none";
    if (title.lines > 0)
        opts["bottomMarginHeader"] = title.bottomMargin;
    opts["footer"] = "none";
    opts["adjustPageHeight"] = false;
    opts["adjustPageWidth"] = false;
    opts["scaleToPageSize"] = false;
    opts["mmOutput"] = false;
    opts["font"] = "Leipzig";
    opts["fontFallback"] = "Bravura";
    opts["unit"] = kVrvUnitMm * 10.0; // 8.75 -> 7.0 mm staff height at scale 1.0
    opts["scale"] = 100;
    opts["pageWidth"] = vrvW;
    opts["pageHeight"] = vrvH;
    opts["pageMarginLeft"] = 0;
    opts["pageMarginRight"] = 0;
    opts["pageMarginTop"] = 0;
    opts["pageMarginBottom"] = 0;
    opts["mnumInterval"] = 0;
    opts["condense"] = setup.hideEmptyStaves ? "auto" : "none";
    opts["condenseFirstPage"] = false;

    if (! toolkit.SetOptions (opts.dump()))
        throw EditError ("无法设置 Verovio 排版参数：\n" + toolkit.GetLog());
}

// Where Verovio's page begins on the paper. With a reserved header the first page starts as high as the others.
double pageOffsetYMm (const PageSetup& setup, const EngraveChrome& chrome, const TitleSpace& title, int page)
{
    if (! chrome.enabled)
        return setup.margin;
    return setup.margin + (page == 0 && title.lines == 0 ? chrome.firstPageTopMm : chrome.otherPageTopMm);
}

std::string withTitleSpace (const std::string& xml, const TitleSpace& title)
{
    if (title.lines == 0)
        return xml;
    pugi::xml_document doc;
    if (! doc.load_buffer (xml.data(), xml.size(), pugi::parse_default | pugi::parse_doctype | pugi::parse_declaration))
        return xml; // loading reports the error
    auto root = doc.child ("score-partwise");
    while (root.remove_child ("credit")) {}
    for (int i = 0; i < title.lines; ++i)
    {
        auto credit = root.insert_child_before ("credit", root.child ("part-list"));
        credit.append_attribute ("page") = 1;
        auto words = credit.append_child ("credit-words");
        words.append_attribute ("default-y") = 100000; // far from the bottom margin, where it would become a footer
        words.append_attribute ("justify") = "center";
        words.append_attribute ("valign") = "top";
        words.text() = "-";
    }
    std::ostringstream out;
    doc.save (out, "", pugi::format_raw);
    return out.str();
}

// Works out how a header of a given height is made up, by laying out a score of one bar.
class TitleSpaceCalculator
{
public:
    TitleSpaceCalculator (vrv::Toolkit& toolkit, const PageSetup& setup, const EngraveChrome& chrome)
        : reserveMm_ (chrome.enabled ? chrome.firstPageTopMm - chrome.otherPageTopMm : 0.0)
    {
        if (reserveMm_ <= 0.0)
            return;
        const double oneLine = headerUnits (toolkit, setup, chrome, { 1, 0.0 });
        firstLine_ = oneLine;
        nextLine_ = headerUnits (toolkit, setup, chrome, { 2, 0.0 }) - oneLine;
        marginUnit_ = headerUnits (toolkit, setup, chrome, { 1, 1.0 }) - oneLine;
    }

    TitleSpace at (double effectiveScale) const
    {
        constexpr double kMaxMargin = 24.0; // Verovio's limit
        const double units = reserveMm_ * kDcUnitsPerMmAt100 / effectiveScale;
        if (firstLine_ <= 0.0 || nextLine_ <= 0.0 || marginUnit_ <= 0.0 || units < firstLine_)
            return {};
        TitleSpace title;
        title.lines = 1 + static_cast<int> ((units - firstLine_) / nextLine_);
        title.bottomMargin = std::min (kMaxMargin, (units - firstLine_ - (title.lines - 1) * nextLine_) / marginUnit_);
        return title;
    }

private:
    static double headerUnits (vrv::Toolkit& toolkit, const PageSetup& setup, const EngraveChrome& chrome, const TitleSpace& title)
    {
        static const std::string kOneBar =
            "<score-partwise version=\"4.0\"><part-list><score-part id=\"P1\"><part-name/></score-part></part-list>"
            "<part id=\"P1\"><measure number=\"1\"><attributes><divisions>1</divisions></attributes>"
            "<note><rest measure=\"yes\"/><duration>4</duration></note></measure></part></score-partwise>";
        configureToolkit (toolkit, setup, 1.0, 0.0, chrome, title);
        loadMusicXmlOrThrow (toolkit, withTitleSpace (kOneBar, title));
        MeasureCanvas canvas;
        const XmlNoteIds noIds;
        std::map<std::pair<std::uint64_t, int>, GlyphPtr> glyphs;
        VerovioDeviceContext dc (canvas, setup.width, setup.height, 0.0, 0.0, 1.0 / kDcUnitsPerMmAt100, true, noIds, glyphs);
        return toolkit.RenderToDeviceContext (1, &dc) ? dc.pageHeaderUnits : 0.0;
    }

    double reserveMm_ = 0.0;
    double firstLine_ = 0.0;
    double nextLine_ = 0.0;
    double marginUnit_ = 0.0;
};

class VerovioScorePages final : public ScorePages
{
public:
    VerovioScorePages (std::unique_ptr<vrv::Toolkit> toolkit, int pageCount, PageSetup setup,
                       double effectiveScale, double extraLeftMm, XmlNoteIds noteIds, EngraveChrome chrome, TitleSpace title)
        : toolkit_ (std::move (toolkit)),
          pageCount_ (pageCount),
          setup_ (setup),
          effectiveScale_ (effectiveScale),
          extraLeftMm_ (extraLeftMm),
          noteIds_ (std::move (noteIds)),
          chrome_ (std::move (chrome)),
          title_ (title)
    {}

    ~VerovioScorePages() override
    {
        std::lock_guard<std::mutex> lock (verovioMutex());
        toolkit_.reset();
    }

    int count() const override { return pageCount_; }

    void draw (int page, Canvas& canvas) const override
    {
        if (page < 0 || page >= pageCount_)
            throw EditError ("页码超出范围：" + std::to_string (page + 1) + " / " + std::to_string (pageCount_));

        std::lock_guard<std::mutex> lock (verovioMutex());
        const double mmPerDcUnit = effectiveScale_ / kDcUnitsPerMmAt100;
        VerovioDeviceContext dc (canvas, setup_.width, setup_.height,
                                 setup_.margin + extraLeftMm_, pageOffsetYMm (setup_, chrome_, title_, page), mmPerDcUnit,
                                 setup_.barNumbers, noteIds_, glyphCache_,
                                 page, pageCount_, chrome_.enabled ? chrome_.draw : std::function<void (int, int, Canvas&)> {});
        dc.hidePageHeader = title_.lines > 0;
        if (! toolkit_->RenderToDeviceContext (page + 1, &dc))
            throw EditError ("Verovio 渲染第 " + std::to_string (page + 1) + " 页失败：\n" + toolkit_->GetLog());
    }

private:
    std::unique_ptr<vrv::Toolkit> toolkit_;
    int pageCount_ = 0;
    PageSetup setup_;
    double effectiveScale_ = 1.0;
    double extraLeftMm_ = 0.0;
    XmlNoteIds noteIds_;
    EngraveChrome chrome_;
    TitleSpace title_;
    mutable std::map<std::pair<std::uint64_t, int>, GlyphPtr> glyphCache_;
};

double fractionToDouble (const nlohmann::json& frac)
{
    if (! frac.is_array() || frac.size() != 2)
        return 0.0;
    const double den = frac[1].get<double>();
    return den != 0.0 ? frac[0].get<double>() / den : 0.0;
}

} // namespace

std::unique_ptr<ScorePages> engraveMusicXml (const std::string& xml, const PageSetup& setup,
                                             const XmlNoteIds& noteIds, const EngraveChrome& chrome)
{
    if (xml.empty())
        throw EditError ("MusicXML 内容为空。");
    if (setup.width <= 0.0 || setup.height <= 0.0 || setup.margin < 0.0
        || 2.0 * setup.margin >= setup.width || 2.0 * setup.margin >= setup.height)
        throw EditError ("页面尺寸或页边距无效。");
    if (setup.scale <= 0.0)
        throw EditError ("缩放比例必须大于 0。");

    std::lock_guard<std::mutex> lock (verovioMutex());
    auto toolkit = std::make_unique<vrv::Toolkit> (false);
    initToolkitResources (*toolkit);

    const TitleSpaceCalculator titleSpace (*toolkit, setup, chrome);
    TitleSpace title;
    const double bottomReserve = chrome.enabled ? chrome.footerMm : 0.0;
    const double availW = setup.width - 2.0 * setup.margin;
    auto availHeight = [&] (int page)
    {
        return std::max (10.0, setup.height - 2.0 * setup.margin - pageTopMm (chrome, title, page == 0) - bottomReserve);
    };
    double effectiveScale = setup.scale;
    double extraLeftMm = 0.0;

    if (setup.autoScale)
    {
        const int staves = countXmlStaves (xml);
        if (staves > 4)
        {
            // Rough initial bound avoids extra full-score relayouts (each staff needs ~17.5 mm at scale 1.0).
            const double estScale = availHeight (0) / (static_cast<double> (staves) * 19.0);
            effectiveScale = std::min (effectiveScale, std::clamp (estScale, 0.08, setup.scale));
        }
    }

    auto layOut = [&]
    {
        title = titleSpace.at (effectiveScale);
        configureToolkit (*toolkit, setup, effectiveScale, extraLeftMm, chrome, title);
        loadMusicXmlOrThrow (*toolkit, withTitleSpace (xml, title));
    };
    layOut();

    // Measure actual page bounds so wide CJK part labels and tall orchestral systems fit inside the margins.
    std::map<std::pair<std::uint64_t, int>, GlyphPtr> measureGlyphCache;
    for (int iter = 0; iter < 6; ++iter)
    {
        const int pages = toolkit->GetPageCount();
        double minX = 1e30, maxX = -1e30, fitH = 1e30; // fitH: available / used height of the fullest page
        bool topOverflow = false;
        bool bottomOverflow = false;
        const double mmPerDcUnit = effectiveScale / kDcUnitsPerMmAt100;

        for (int p = 0; p < pages; ++p)
        {
            MeasureCanvas mc;
            const double topY = setup.margin + (! chrome.enabled ? 0.0 : p == 0 ? chrome.firstPageTopMm : chrome.otherPageTopMm);
            VerovioDeviceContext dc (mc, setup.width, setup.height,
                                     setup.margin + extraLeftMm, pageOffsetYMm (setup, chrome, title, p), mmPerDcUnit,
                                     setup.barNumbers, noteIds, measureGlyphCache);
            dc.hidePageHeader = title.lines > 0;
            if (! toolkit->RenderToDeviceContext (p + 1, &dc))
                break;
            if (mc.bounds.valid)
            {
                minX = std::min (minX, mc.bounds.x0);
                maxX = std::max (maxX, mc.bounds.x1);
                if (mc.bounds.y1 > mc.bounds.y0)
                    fitH = std::min (fitH, availHeight (p) / (mc.bounds.y1 - mc.bounds.y0));
                if (mc.bounds.y0 < topY - 0.5)
                    topOverflow = true;
                if (mc.bounds.y1 > setup.height - setup.margin - bottomReserve + 0.5)
                    bottomOverflow = true;
            }
        }

        if (minX > maxX)
            break;

        bool needRelayout = false;
        const double eps = 0.5;

        if (minX < setup.margin - eps)
        {
            const double deficit = setup.margin - minX + 1.0;
            if (extraLeftMm + deficit < availW * 0.45)
            {
                extraLeftMm += deficit;
                needRelayout = true;
            }
        }

        if (setup.autoScale)
        {
            const double usedW = maxX - minX;
            double shrink = 1.0;
            if (topOverflow || bottomOverflow)
                shrink = std::min (shrink, fitH * 0.96);
            if (! needRelayout && (maxX > setup.width - setup.margin + eps || minX < setup.margin - eps))
            {
                if (usedW > 0.0)
                    shrink = std::min (shrink, (availW / usedW) * 0.96);
            }
            if (shrink < 0.995 && effectiveScale > 0.08)
            {
                effectiveScale = std::max (0.08, effectiveScale * shrink);
                needRelayout = true;
            }
        }

        if (! needRelayout)
            break;

        layOut();
    }

    const int pageCount = toolkit->GetPageCount();
    return std::make_unique<VerovioScorePages> (std::move (toolkit), pageCount, setup,
                                                effectiveScale, extraLeftMm, noteIds, chrome, title);
}

std::vector<EngravedNote> readBack (const std::string& xml)
{
    if (xml.empty())
        throw EditError ("MusicXML 内容为空。");

    std::lock_guard<std::mutex> lock (verovioMutex());
    vrv::Toolkit toolkit (false);
    initToolkitResources (toolkit);

    nlohmann::json opts;
    opts["inputFrom"] = "musicxml";
    opts["breaks"] = "none";
    opts["footer"] = "none";
    opts["header"] = "none";
    if (! toolkit.SetOptions (opts.dump()))
        throw EditError ("无法设置 Verovio 参数：\n" + toolkit.GetLog());

    loadMusicXmlOrThrow (toolkit, xml);

    const auto timemapJson = nlohmann::json::parse (toolkit.RenderToTimemap (R"({"useFractions":true})"), nullptr, false);
    if (! timemapJson.is_array())
        throw EditError ("无法解析 Verovio timemap 输出。");

    std::unordered_map<std::string, double> onById;
    std::unordered_map<std::string, double> offById;
    for (const auto& entry : timemapJson)
    {
        if (! entry.contains ("qfrac"))
            continue;
        const double q = fractionToDouble (entry["qfrac"]);
        if (entry.contains ("on") && entry["on"].is_array())
            for (const auto& idVal : entry["on"])
                if (idVal.is_string())
                    onById.try_emplace (idVal.get<std::string>(), q);
        if (entry.contains ("off") && entry["off"].is_array())
            for (const auto& idVal : entry["off"])
                if (idVal.is_string())
                    offById.try_emplace (idVal.get<std::string>(), q);
    }

    const auto midiJson = nlohmann::json::parse (toolkit.RenderToMIDIJson(), nullptr, false);
    if (! midiJson.is_object() || ! midiJson.contains ("header") || ! midiJson.contains ("tracks"))
        throw EditError ("无法解析 Verovio MIDI JSON 输出。");

    const double ppq = midiJson["header"].value ("ppq", 120.0);
    if (ppq <= 0.0)
        throw EditError ("Verovio MIDI JSON 的 ppq 无效。");

    // Verovio 6.5.0's Toolkit::GetTimesForElement reads m_doc instead of m_midiDoc, leaving score times
    // uninitialised for MusicXML input. Read <tie> links from GetMEI() so tied chains resolve to exact
    // rational offsets from the timemap (RenderToMIDIJson alone quantises to 120 TPQ and drops 1 tick).
    std::unordered_map<std::string, std::string> tieNext;
    const std::string mei = toolkit.GetMEI();
    if (! mei.empty())
    {
        pugi::xml_document meiDoc;
        if (meiDoc.load_buffer (mei.data(), mei.size()))
        {
            auto stripHash = [] (const char* s) -> std::string
            {
                if (s == nullptr)
                    return {};
                return (s[0] == '#') ? std::string (s + 1) : std::string (s);
            };
            auto walk = [&] (auto&& self, pugi::xml_node node) -> void
            {
                for (pugi::xml_node child : node.children())
                {
                    if (std::strcmp (child.name(), "tie") == 0)
                    {
                        const std::string a = stripHash (child.attribute ("startid").value());
                        const std::string b = stripHash (child.attribute ("endid").value());
                        if (! a.empty() && ! b.empty())
                            tieNext[a] = b;
                    }
                    else
                    {
                        self (self, child);
                    }
                }
            };
            walk (walk, meiDoc);
        }
    }

    std::vector<EngravedNote> out;
    std::unordered_set<std::string> seenIds;

    for (const auto& track : midiJson["tracks"])
    {
        // Unpitched percussion lives on GM channel 10 (0-based channel 9).
        if (track.value ("channel", 0) == 9)
            continue;
        if (! track.contains ("notes") || ! track["notes"].is_array())
            continue;

        for (const auto& note : track["notes"])
        {
            const std::string id = note.value ("id", std::string {});
            if (! id.empty() && ! seenIds.insert (id).second)
                continue; // Deduplicate notes expanded by Verovio (e.g. measured tremolos).

            const int midi = note.value ("midi", 60);
            const double midiOn = note.value ("ticks", 0.0) / ppq;
            const double midiDur = note.value ("durationTicks", 0.0) / ppq;

            double onset = midiOn;
            double duration = midiDur;

            const auto onIt = onById.find (id);
            const auto offIt = offById.find (id);
            if (onIt != onById.end() && offIt != offById.end())
            {
                onset = onIt->second;
                std::string endId = id;
                std::unordered_set<std::string> visited;
                visited.insert (endId);
                for (auto ti = tieNext.find (endId); ti != tieNext.end(); ti = tieNext.find (endId))
                {
                    if (! visited.insert (ti->second).second)
                        break;
                    endId = ti->second;
                }
                const auto finalOff = offById.find (endId);
                duration = (finalOff != offById.end() ? finalOff->second : offIt->second) - onset;
            }

            out.push_back ({ id, onset, duration, midi });
        }
    }

    std::sort (out.begin(), out.end(), [] (const EngravedNote& a, const EngravedNote& b)
    {
        if (std::abs (a.onset - b.onset) > 1e-6)
            return a.onset < b.onset;
        if (a.midi != b.midi)
            return a.midi < b.midi;
        return a.id < b.id;
    });
    return out;
}

} // namespace bl
