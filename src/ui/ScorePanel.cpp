#include "ScorePanel.h"
#include "Theme.h"
#include "UiHelpers.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace bl::ui
{

namespace
{

constexpr double kPxPerMm = 96.0 / 25.4;
constexpr double kPageGapPx = 18.0;
constexpr double kPagePadPx = 16.0;
constexpr double kMinZoom = 0.35;
constexpr double kMaxZoom = 3.5;

juce::Path vpathToJuce (const VPath& vp)
{
    juce::Path jp;
    std::size_t pi = 0;
    for (const auto op : vp.ops)
    {
        switch (op)
        {
            case VPath::Op::Move:
                jp.startNewSubPath (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y));
                ++pi;
                break;
            case VPath::Op::Line:
                jp.lineTo (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y));
                ++pi;
                break;
            case VPath::Op::Cubic:
                jp.cubicTo (static_cast<float> (vp.pts[pi].x), static_cast<float> (vp.pts[pi].y),
                            static_cast<float> (vp.pts[pi + 1].x), static_cast<float> (vp.pts[pi + 1].y),
                            static_cast<float> (vp.pts[pi + 2].x), static_cast<float> (vp.pts[pi + 2].y));
                pi += 3;
                break;
            case VPath::Op::Close:
                jp.closeSubPath();
                break;
        }
    }
    return jp;
}

ScorePanel::RenderResult defaultEngrave (const ScorePanel::RenderJob& job, const std::atomic<bool>& cancel)
{
    ScorePanel::RenderResult out;
    out.generation = job.generation;
    if (! job.project || job.project->tracks.empty())
        return out;
    if (cancel.load())
        return out;

    try
    {
        const Score score = buildScore (*job.project, job.score);
        if (cancel.load())
            return out;
        if (score.parts.empty())
        {
            out.error = utf8 ("没有可排版的轨道");
            return out;
        }

        auto pages = (job.kind == NotationKind::Jianpu)
            ? engraveJianpu (score, job.page, job.jianpu)
            : engraveStaff (score, job.page);
        if (cancel.load())
            return out;

        RecordingCanvas rec;
        if (pages)
        {
            const int n = pages->count();
            for (int i = 0; i < n; ++i)
            {
                if (cancel.load())
                    return out;
                pages->draw (i, rec);
            }
        }
        out.pages = std::move (rec.pages);

        for (const auto& tr : job.project->tracks)
        {
            for (const auto& n : tr->notes)
                out.timings[n.id] = { tr->id, n.start, n.end() };
        }
    }
    catch (const std::exception& e)
    {
        out.error = utf8 (e.what());
    }
    return out;
}

std::vector<Id> hitTestPage (const std::vector<RecordedPage::NoteBox>& notes, double xMm, double yMm)
{
    constexpr double kPadMm = 1.6;
    std::size_t bestIdx = std::numeric_limits<std::size_t>::max();
    double bestArea = std::numeric_limits<double>::max();

    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        const auto& b = notes[i];
        if (b.ids.empty() || b.x1 < b.x0 || b.y1 < b.y0)
            continue;
        const bool inside = (xMm >= b.x0 - kPadMm && xMm <= b.x1 + kPadMm
                             && yMm >= b.y0 - kPadMm && yMm <= b.y1 + kPadMm);
        if (! inside)
            continue;
        const double area = (b.x1 - b.x0 + 2.0 * kPadMm) * (b.y1 - b.y0 + 2.0 * kPadMm);
        if (area < bestArea)
        {
            bestArea = area;
            bestIdx = i;
        }
    }

    std::vector<Id> result;
    if (bestIdx != std::numeric_limits<std::size_t>::max())
    {
        for (std::uint32_t id : notes[bestIdx].ids)
            result.push_back (static_cast<Id> (id));
    }
    return result;
}

} // namespace

struct ScorePanel::ResultSlot
{
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<RenderResult> completed;
    std::uint64_t completedGen = 0;
};

// ---------------------------------------------------------------- Compiled page data
struct ScorePanel::CompiledItem
{
    RecordedPage::Item::Kind kind = RecordedPage::Item::Kind::Fill;
    juce::Path path;
    juce::AffineTransform transform;
    float width = 0.0f;
    LineCap cap = LineCap::Butt;
    juce::Colour colour;
};

struct ScorePanel::CompiledPage
{
    double widthMm = 210.0;
    double heightMm = 297.0;
    std::vector<CompiledItem> items;
    std::vector<RecordedPage::NoteBox> notes;
    juce::Rectangle<int> boundsPx;
    // Cached rasterized page bitmap (graphics context is always destroyed before reading/drawing).
    juce::Image cache;
    double cacheScale = 0.0;
    double cacheZoom = 0.0;
};

// ---------------------------------------------------------------- ScoreCanvasView
class ScorePanel::ScoreCanvasView final : public juce::Component
{
public:
    explicit ScoreCanvasView (ScorePanel& owner) : owner_ (owner)
    {
        setOpaque (true);
    }

    void setPages (const std::vector<RecordedPage>& pages)
    {
        pages_.clear();
        std::map<std::string, juce::Path> glyphCache;

        pages_.reserve (pages.size());
        for (const auto& src : pages)
        {
            CompiledPage cp;
            cp.widthMm = src.width;
            cp.heightMm = src.height;
            cp.notes = src.notes;
            cp.items.reserve (src.items.size());

            for (const auto& it : src.items)
            {
                CompiledItem ci;
                ci.kind = it.kind;
                ci.colour = juce::Colour (it.argb);
                ci.width = static_cast<float> (it.width);
                ci.cap = it.cap;

                if (it.kind == RecordedPage::Item::Kind::Glyph && it.glyph != nullptr)
                {
                    auto git = glyphCache.find (it.glyph->key);
                    if (git == glyphCache.end())
                        git = glyphCache.emplace (it.glyph->key, vpathToJuce (it.glyph->path)).first;
                    ci.path = git->second;
                    ci.transform = juce::AffineTransform (
                        static_cast<float> (it.transform.a),
                        static_cast<float> (it.transform.c),
                        static_cast<float> (it.transform.tx),
                        static_cast<float> (it.transform.b),
                        static_cast<float> (it.transform.d),
                        static_cast<float> (it.transform.ty));
                }
                else
                {
                    ci.path = vpathToJuce (it.path);
                }
                cp.items.push_back (std::move (ci));
            }
            pages_.push_back (std::move (cp));
        }
        relayout (owner_.viewport_->getWidth());
    }

    void relayout (int viewportWidth)
    {
        const double pxPerMm = kPxPerMm * owner_.zoom_;
        double maxPageW = 0.0;
        for (const auto& p : pages_)
            maxPageW = std::max (maxPageW, p.widthMm * pxPerMm);

        const int contentW = std::max (std::max (200, viewportWidth - 10),
                                       static_cast<int> (std::ceil (maxPageW + kPagePadPx * 2.0)));
        int y = static_cast<int> (kPagePadPx);
        for (auto& p : pages_)
        {
            const int pw = std::max (1, static_cast<int> (std::llround (p.widthMm * pxPerMm)));
            const int ph = std::max (1, static_cast<int> (std::llround (p.heightMm * pxPerMm)));
            const int px = std::max (static_cast<int> (kPagePadPx), (contentW - pw) / 2);
            p.boundsPx = { px, y, pw, ph };
            y += ph + static_cast<int> (kPageGapPx);
        }

        const int contentH = std::max (std::max (120, owner_.viewport_->getHeight()),
                                       pages_.empty() ? 160 : y);
        setSize (contentW, contentH);
        repaint();
    }

    std::optional<juce::Rectangle<int>> boundsForNote (Id noteId) const
    {
        const double pxPerMm = kPxPerMm * owner_.zoom_;
        for (const auto& p : pages_)
        {
            for (const auto& nb : p.notes)
            {
                if (nb.x1 < nb.x0 || nb.y1 < nb.y0)
                    continue;
                for (std::uint32_t rawId : nb.ids)
                {
                    if (static_cast<Id> (rawId) == noteId)
                    {
                        const int x0 = p.boundsPx.getX() + static_cast<int> (std::floor (nb.x0 * pxPerMm));
                        const int y0 = p.boundsPx.getY() + static_cast<int> (std::floor (nb.y0 * pxPerMm));
                        const int w = std::max (6, static_cast<int> (std::ceil ((nb.x1 - nb.x0) * pxPerMm)));
                        const int h = std::max (6, static_cast<int> (std::ceil ((nb.y1 - nb.y0) * pxPerMm)));
                        return juce::Rectangle<int> (x0, y0, w, h);
                    }
                }
            }
        }
        return std::nullopt;
    }

    int pageIndexForNote (Id noteId) const
    {
        for (std::size_t i = 0; i < pages_.size(); ++i)
            for (const auto& nb : pages_[i].notes)
                for (std::uint32_t rawId : nb.ids)
                    if (static_cast<Id> (rawId) == noteId)
                        return static_cast<int> (i);
        return -1;
    }

    juce::Rectangle<int> pageBounds (int idx) const
    {
        if (idx < 0 || idx >= static_cast<int> (pages_.size()))
            return {};
        return pages_[static_cast<std::size_t> (idx)].boundsPx;
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::col::scoreDesk);

        if (pages_.empty())
        {
            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (13.0f));
            const juce::String msg = owner_.errorText_.isNotEmpty()
                ? owner_.errorText_
                : (owner_.engraving_ ? utf8 ("正在排版…") : utf8 ("当前工程没有可显示的乐谱"));
            g.drawText (msg, 0, 0, getWidth(), std::min (getHeight(), 220), juce::Justification::centred, true);
            return;
        }

        const auto clip = g.getClipBounds();
        const double dpr = g.getInternalContext().getPhysicalPixelScaleFactor();
        const double pxPerMm = kPxPerMm * owner_.zoom_;

        for (std::size_t pi = 0; pi < pages_.size(); ++pi)
        {
            auto& p = pages_[pi];
            if (! p.boundsPx.intersects (clip))
                continue;

            // Drop shadow and white paper backing.
            g.setColour (theme::col::shadow);
            g.fillRect (p.boundsPx.translated (0, 3).expanded (1, 1));
            g.setColour (theme::col::scorePaper);
            g.fillRect (p.boundsPx);

            // Rasterize page into backing image at current zoom * DPI (capped to avoid excessive memory at huge zooms).
            const int targetW = std::max (1, static_cast<int> (std::ceil (p.boundsPx.getWidth() * dpr)));
            const int targetH = std::max (1, static_cast<int> (std::ceil (p.boundsPx.getHeight() * dpr)));
            const bool canCache = (static_cast<std::int64_t> (targetW) * targetH <= 16000000LL);

            if (canCache)
            {
                const bool stale = ! p.cache.isValid()
                    || p.cache.getWidth() != targetW || p.cache.getHeight() != targetH
                    || std::abs (p.cacheScale - dpr) > 0.01
                    || std::abs (p.cacheZoom - owner_.zoom_) > 0.001;
                if (stale)
                {
                    p.cache = juce::Image (juce::Image::RGB, targetW, targetH, false);
                    p.cacheScale = dpr;
                    p.cacheZoom = owner_.zoom_;
                    // Destroy Graphics before drawing the cached image on Windows.
                    {
                        juce::Graphics pg (p.cache);
                        pg.fillAll (theme::col::scorePaper);
                        pg.addTransform (juce::AffineTransform::scale (static_cast<float> (pxPerMm * dpr)));
                        drawPageItems (pg, p);
                    }
                }
                g.drawImage (p.cache, p.boundsPx.toFloat(), juce::RectanglePlacement::stretchToFit);
            }
            else
            {
                juce::Graphics::ScopedSaveState ss (g);
                g.addTransform (juce::AffineTransform::scale (static_cast<float> (pxPerMm))
                                    .translated (static_cast<float> (p.boundsPx.getX()),
                                                 static_cast<float> (p.boundsPx.getY())));
                drawPageItems (g, p);
            }

            // Selection & playback note highlights overlaid directly so page cache stays static.
            for (const auto& nb : p.notes)
            {
                if (nb.x1 < nb.x0 || nb.y1 < nb.y0 || nb.ids.empty())
                    continue;
                bool isActive = false;
                bool isSelected = false;
                for (std::uint32_t rawId : nb.ids)
                {
                    const Id id = static_cast<Id> (rawId);
                    if (owner_.activeNoteIds_.contains (id))
                        isActive = true;
                    if (std::find (owner_.selectedNoteIds_.begin(), owner_.selectedNoteIds_.end(), id)
                        != owner_.selectedNoteIds_.end())
                        isSelected = true;
                }
                if (! isActive && ! isSelected)
                    continue;

                const juce::Rectangle<float> box (
                    static_cast<float> (p.boundsPx.getX() + (nb.x0 - 0.8) * pxPerMm),
                    static_cast<float> (p.boundsPx.getY() + (nb.y0 - 0.8) * pxPerMm),
                    static_cast<float> (std::max (4.0, (nb.x1 - nb.x0 + 1.6) * pxPerMm)),
                    static_cast<float> (std::max (4.0, (nb.y1 - nb.y0 + 1.6) * pxPerMm)));

                if (isSelected)
                {
                    g.setColour (theme::col::scoreSelection);
                    g.fillRoundedRectangle (box, 2.0f);
                    g.setColour (theme::col::scoreSelectionBorder);
                    g.drawRoundedRectangle (box, 2.0f, 1.4f);
                }
                if (isActive)
                {
                    g.setColour (theme::col::scoreHighlight);
                    g.fillRoundedRectangle (box, 2.0f);
                    g.setColour (theme::col::scoreHighlightBorder);
                    g.drawRoundedRectangle (box, 2.0f, 1.6f);
                }
            }

            // Crisp page border & subtle page number badge in the desk margin.
            g.setColour (theme::col::line);
            g.drawRect (p.boundsPx, 1);
            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (10.5f));
            g.drawText (juce::String (static_cast<int> (pi) + 1) + " / " + juce::String (static_cast<int> (pages_.size())),
                        p.boundsPx.getRight() - 56, p.boundsPx.getBottom() + 2, 56, 14,
                        juce::Justification::centredRight, false);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const double pxPerMm = kPxPerMm * owner_.zoom_;
        if (pxPerMm <= 0.0)
            return;
        for (const auto& p : pages_)
        {
            if (p.boundsPx.contains (e.getPosition()))
            {
                const double xMm = (e.x - p.boundsPx.getX()) / pxPerMm;
                const double yMm = (e.y - p.boundsPx.getY()) / pxPerMm;
                const auto hit = hitTestPage (p.notes, xMm, yMm);
                if (! hit.empty())
                {
                    std::vector<std::uint32_t> raw;
                    raw.reserve (hit.size());
                    for (Id id : hit)
                        raw.push_back (static_cast<std::uint32_t> (id));
                    owner_.handleNoteBoxClicked (raw);
                }
                return;
            }
        }
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
        {
            if (std::abs (wheel.deltaY) > 1e-4f)
            {
                const double factor = wheel.deltaY > 0.0f ? 1.12 : (1.0 / 1.12);
                const auto viewPos = owner_.viewport_->getViewPosition();
                const double relY = static_cast<double> (e.y) / std::max (1, getHeight());
                owner_.setZoom (owner_.zoom_ * factor);
                const int newY = static_cast<int> (std::llround (relY * getHeight())) - (e.y - viewPos.y);
                owner_.viewport_->setViewPosition (viewPos.x, std::max (0, newY));
            }
            return;
        }
        juce::Component::mouseWheelMove (e, wheel);
    }

private:
    static void drawPageItems (juce::Graphics& g, const CompiledPage& p)
    {
        for (const auto& it : p.items)
        {
            g.setColour (it.colour);
            switch (it.kind)
            {
                case RecordedPage::Item::Kind::Fill:
                    g.fillPath (it.path);
                    break;
                case RecordedPage::Item::Kind::Stroke:
                {
                    const auto endStyle = (it.cap == LineCap::Round)
                        ? juce::PathStrokeType::rounded
                        : juce::PathStrokeType::butt;
                    g.strokePath (it.path, juce::PathStrokeType (it.width, juce::PathStrokeType::mitered, endStyle));
                    break;
                }
                case RecordedPage::Item::Kind::Glyph:
                    g.fillPath (it.path, it.transform);
                    break;
            }
        }
    }

    ScorePanel& owner_;
    std::vector<CompiledPage> pages_;
};

// ---------------------------------------------------------------- ScorePanel
ScorePanel::ScorePanel (AppContext& ctx)
    : ctx_ (ctx), engraveFn_ (defaultEngrave), resultSlot_ (std::make_shared<ResultSlot>())
{
    setTitle (utf8 ("乐谱面板"));
    setOpaque (true);

    staffBtn_ = std::make_unique<FlatButton> (utf8 ("五线谱"), IconKind::None, ButtonStyle::Subtle);
    staffBtn_->setFontHeight (11.5f);
    staffBtn_->onClickAction = [this] { setNotation (NotationKind::Staff); };
    addAndMakeVisible (*staffBtn_);

    jianpuBtn_ = std::make_unique<FlatButton> (utf8 ("简谱"), IconKind::None, ButtonStyle::Subtle);
    jianpuBtn_->setFontHeight (11.5f);
    jianpuBtn_->onClickAction = [this] { setNotation (NotationKind::Jianpu); };
    addAndMakeVisible (*jianpuBtn_);

    movableDoBtn_ = std::make_unique<FlatButton> (utf8 ("首调"), IconKind::None, ButtonStyle::Subtle);
    movableDoBtn_->setFontHeight (11.0f);
    movableDoBtn_->onClickAction = [this] { setFixedDo (false); };
    addChildComponent (*movableDoBtn_);

    fixedDoBtn_ = std::make_unique<FlatButton> (utf8 ("固定调"), IconKind::None, ButtonStyle::Subtle);
    fixedDoBtn_->setFontHeight (11.0f);
    fixedDoBtn_->onClickAction = [this] { setFixedDo (true); };
    addChildComponent (*fixedDoBtn_);

    partBox_ = std::make_unique<juce::ComboBox>();
    partBox_->onChange = [this]
    {
        const int id = partBox_->getSelectedId();
        if (id <= 1)
            partTrackId_ = 0;
        else if (id - 2 < static_cast<int> (partTrackIds_.size()))
            partTrackId_ = partTrackIds_[static_cast<std::size_t> (id - 2)];
        scheduleEngrave (true);
    };
    addAndMakeVisible (*partBox_);

    fromBarEdit_ = std::make_unique<juce::TextEditor>();
    fromBarEdit_->setFont (theme::digits (12.0f));
    fromBarEdit_->setJustification (juce::Justification::centred);
    fromBarEdit_->setText ("1", false);
    fromBarEdit_->setInputRestrictions (5, "0123456789");
    fromBarEdit_->onReturnKey = [this]
    {
        fromBar_ = std::max (1, fromBarEdit_->getText().getIntValue());
        scheduleEngrave (true);
    };
    fromBarEdit_->onFocusLost = fromBarEdit_->onReturnKey;
    addAndMakeVisible (*fromBarEdit_);

    toBarEdit_ = std::make_unique<juce::TextEditor>();
    toBarEdit_->setFont (theme::digits (12.0f));
    toBarEdit_->setJustification (juce::Justification::centred);
    toBarEdit_->setTextToShowWhenEmpty (utf8 ("末尾"), theme::col::textDim);
    toBarEdit_->setInputRestrictions (5, "0123456789");
    toBarEdit_->onReturnKey = [this]
    {
        toBar_ = std::max (0, toBarEdit_->getText().getIntValue());
        scheduleEngrave (true);
    };
    toBarEdit_->onFocusLost = toBarEdit_->onReturnKey;
    addAndMakeVisible (*toBarEdit_);

    paperBox_ = std::make_unique<juce::ComboBox>();
    for (int i = 0; i < 5; ++i)
        paperBox_->addItem (paperSizeLabel (i), i + 1);
    paperBox_->setSelectedId (1, juce::dontSendNotification);
    paperBox_->onChange = [this]
    {
        paperIndex_ = std::clamp (paperBox_->getSelectedId() - 1, 0, 4);
        scheduleEngrave (true);
    };
    addAndMakeVisible (*paperBox_);

    zoomOutBtn_ = std::make_unique<FlatButton> ("-", IconKind::None, ButtonStyle::Solid);
    zoomOutBtn_->onClickAction = [this] { setZoom (zoom_ / 1.15); };
    addAndMakeVisible (*zoomOutBtn_);

    zoomLabelBtn_ = std::make_unique<FlatButton> ("100%", IconKind::None, ButtonStyle::Subtle);
    zoomLabelBtn_->setFontHeight (11.0f);
    zoomLabelBtn_->onClickAction = [this] { setZoom (1.0); };
    addAndMakeVisible (*zoomLabelBtn_);

    zoomInBtn_ = std::make_unique<FlatButton> ("+", IconKind::None, ButtonStyle::Solid);
    zoomInBtn_->onClickAction = [this] { setZoom (zoom_ * 1.15); };
    addAndMakeVisible (*zoomInBtn_);

    hideEmptyPill_ = std::make_unique<SwitchPill> (utf8 ("隐藏空行"), false);
    hideEmptyPill_->setActiveColours (theme::col::controlActive, theme::col::text);
    hideEmptyPill_->onChange = [this] (bool on) { setHideEmptyStaves (on); };
    addAndMakeVisible (*hideEmptyPill_);

    exportBtn_ = std::make_unique<FlatButton> (utf8 ("导出乐谱"), IconKind::None, ButtonStyle::Accent);
    exportBtn_->setFontHeight (11.5f);
    exportBtn_->onClickAction = [this]
    {
        if (onOpenExportScore)
            onOpenExportScore (currentExportOptions());
    };
    addAndMakeVisible (*exportBtn_);

    canvasView_ = std::make_unique<ScoreCanvasView> (*this);
    viewport_ = std::make_unique<juce::Viewport>();
    viewport_->setScrollBarsShown (true, true);
    viewport_->setViewedComponent (canvasView_.get(), false);
    addAndMakeVisible (*viewport_);

    updateToolbarVisibility();
    rebuildPartSelector();

    ctx_.addChangeListener (this);
    sessionToken_ = ctx_.session.addListener ([this] (const Change& ch) { onSessionChanged (ch); });

    scheduleEngrave (true);
    startTimer (33);
}

ScorePanel::~ScorePanel()
{
    stopTimer();
    alive_->store (false);
    if (activeCancel_)
        activeCancel_->store (true);
    worker_.removeAllJobs (true, 10000);
    ctx_.session.removeListener (sessionToken_);
    ctx_.removeChangeListener (this);
}

ScoreExport ScorePanel::currentExportOptions() const
{
    ScoreExport e;
    e.kind = notation_;
    e.format = ScoreFormat::Pdf;
    e.parts = false;
    e.jianpu.fixedDo = fixedDo_;
    e.score.fromBar = std::max (1, fromBar_);
    e.score.toBar = toBar_ > 0 ? toBar_ : -1;
    if (partTrackId_ != 0)
        e.score.tracks = { partTrackId_ };
    applyPaperSize (paperIndex_, e.page.width, e.page.height);
    e.page.hideEmptyStaves = hideEmpty_;
    return e;
}

void ScorePanel::setNotation (NotationKind kind)
{
    if (notation_ == kind)
        return;
    notation_ = kind;
    updateToolbarVisibility();
    resized();
    scheduleEngrave (true);
}

void ScorePanel::setFixedDo (bool fixed)
{
    if (fixedDo_ == fixed)
        return;
    fixedDo_ = fixed;
    updateToolbarVisibility();
    if (notation_ == NotationKind::Jianpu)
        scheduleEngrave (true);
}

void ScorePanel::setPartTrack (Id trackId)
{
    partTrackId_ = trackId;
    rebuildPartSelector();
    scheduleEngrave (true);
}

void ScorePanel::setBarRange (int fromBar, int toBar)
{
    fromBar_ = std::max (1, fromBar);
    toBar_ = std::max (0, toBar);
    fromBarEdit_->setText (juce::String (fromBar_), false);
    toBarEdit_->setText (toBar_ > 0 ? juce::String (toBar_) : juce::String(), false);
    scheduleEngrave (true);
}

void ScorePanel::setPaperSize (int index)
{
    paperIndex_ = std::clamp (index, 0, 4);
    paperBox_->setSelectedId (paperIndex_ + 1, juce::dontSendNotification);
    scheduleEngrave (true);
}

void ScorePanel::setZoom (double z)
{
    zoom_ = std::clamp (z, kMinZoom, kMaxZoom);
    zoomLabelBtn_->setButtonText (juce::String (static_cast<int> (std::llround (zoom_ * 100.0))) + "%");
    syncPaperZoomToViewport();
}

void ScorePanel::setHideEmptyStaves (bool hide)
{
    hideEmpty_ = hide;
    hideEmptyPill_->setState (hide, false);
    scheduleEngrave (true);
}

void ScorePanel::setEngraveFnForTest (EngraveFn fn)
{
    engraveFn_ = fn ? std::move (fn) : EngraveFn (defaultEngrave);
}

void ScorePanel::updateToolbarVisibility()
{
    const bool isStaff = (notation_ == NotationKind::Staff);
    staffBtn_->setToggleState (isStaff, juce::dontSendNotification);
    jianpuBtn_->setToggleState (! isStaff, juce::dontSendNotification);
    movableDoBtn_->setVisible (! isStaff);
    fixedDoBtn_->setVisible (! isStaff);
    movableDoBtn_->setToggleState (! fixedDo_, juce::dontSendNotification);
    fixedDoBtn_->setToggleState (fixedDo_, juce::dontSendNotification);
    hideEmptyPill_->setState (hideEmpty_, false);
}

void ScorePanel::rebuildPartSelector()
{
    partTrackIds_.clear();
    partBox_->clear (juce::dontSendNotification);
    partBox_->addItem (utf8 ("总谱"), 1);

    int selectId = 1;
    if (const auto p = ctx_.shown())
    {
        for (const auto& tr : p->tracks)
        {
            partTrackIds_.push_back (tr->id);
            const int id = static_cast<int> (partTrackIds_.size()) + 1;
            partBox_->addItem (utf8 ("分谱：") + utf8 (tr->name), id);
            if (tr->id == partTrackId_)
                selectId = id;
        }
    }
    if (selectId == 1)
        partTrackId_ = 0;
    partBox_->setSelectedId (selectId, juce::dontSendNotification);
}

void ScorePanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    repaint();
}

void ScorePanel::onSessionChanged (const Change& ch)
{
    if (ch.what == Change::What::Settings)
        return;
    rebuildPartSelector();
    if (ch.what == Change::What::Replaced)
    {
        selectedNoteIds_.clear();
        activeNoteIds_.clear();
        lastActivePage_ = -1;
    }
    if (ctx_.shown() == engravedProject_)
        return; // an agent's draft, while the main document is on the screen
    // Wait 0.6 s after edits before re-engraving in the background; keep old pages visible meanwhile.
    scheduleEngrave (false);
}

bool ScorePanel::isActuallyVisible() const
{
    for (const juce::Component* c = this; c != nullptr; c = c->getParentComponent())
        if (! c->isVisible())
            return false;
    return true;
}

void ScorePanel::checkPendingWhenShown()
{
    if (staleWhileHidden_ && isActuallyVisible())
    {
        staleWhileHidden_ = false;
        scheduleEngrave (true);
    }
}

void ScorePanel::visibilityChanged()
{
    checkPendingWhenShown();
}

void ScorePanel::parentHierarchyChanged()
{
    checkPendingWhenShown();
}

void ScorePanel::scheduleEngrave (bool immediate)
{
    ++requestedGen_;
    if (! isActuallyVisible())
    {
        debouncePending_ = false;
        staleWhileHidden_ = true;
        return;
    }
    staleWhileHidden_ = false;
    if (immediate || debounceMs_ <= 0)
    {
        debouncePending_ = false;
        launchEngraveWorker();
        return;
    }
    debouncePending_ = true;
    debounceDeadlineMs_ = juce::Time::getMillisecondCounterHiRes() + static_cast<double> (debounceMs_);
    updateStatusText();
    repaint();
}

void ScorePanel::forceEngraveNow()
{
    debouncePending_ = false;
    staleWhileHidden_ = false;
    ++requestedGen_;
    launchEngraveWorker();
}

bool ScorePanel::waitForEngraving (int timeoutMs)
{
    std::optional<RenderResult> ready;
    {
        std::unique_lock<std::mutex> lock (resultSlot_->mutex);
        const auto wantGen = submittedGen_;
        const bool done = resultSlot_->cv.wait_for (lock, std::chrono::milliseconds (std::max (0, timeoutMs)), [&]
        {
            return ! engraving_ || resultSlot_->completedGen >= wantGen;
        });
        if (! done)
            return false;
        if (resultSlot_->completed && resultSlot_->completed->generation >= wantGen)
            ready = std::move (resultSlot_->completed);
        resultSlot_->completed.reset();
    }
    if (ready)
        applyRenderResult (std::move (*ready));
    return ! engraving_;
}

void ScorePanel::launchEngraveWorker()
{
    const auto proj = ctx_.shown();
    engravedProject_ = proj;
    if (! proj || proj->tracks.empty())
    {
        if (activeCancel_)
            activeCancel_->store (true);
        engraving_ = false;
        currentPages_.clear();
        noteTimings_.clear();
        errorText_.clear();
        appliedGen_ = requestedGen_;
        canvasView_->setPages (currentPages_);
        updateStatusText();
        repaint();
        return;
    }

    if (activeCancel_)
        activeCancel_->store (true);
    activeCancel_ = std::make_shared<std::atomic<bool>> (false);

    RenderJob job;
    job.generation = requestedGen_;
    job.project = proj;
    job.kind = notation_;
    job.jianpu.fixedDo = fixedDo_;
    job.score.fromBar = std::max (1, fromBar_);
    job.score.toBar = toBar_ > 0 ? toBar_ : -1;
    if (partTrackId_ != 0)
        job.score.tracks = { partTrackId_ };
    applyPaperSize (paperIndex_, job.page.width, job.page.height);
    job.page.hideEmptyStaves = hideEmpty_;

    submittedGen_ = job.generation;
    engraving_ = true;
    updateStatusText();
    repaint();

    auto fn = engraveFn_;
    auto cancel = activeCancel_;
    auto alive = alive_;
    auto slot = resultSlot_;
    const juce::Component::SafePointer<ScorePanel> safe (this);

    worker_.removeAllJobs (false, 0);
    worker_.addJob ([safe, alive, cancel, slot, fn, job = std::move (job)]
    {
        if (! alive->load() || cancel->load())
            return;
        auto result = fn (job, *cancel);
        if (! alive->load() || cancel->load())
            return;
        {
            std::lock_guard<std::mutex> lock (slot->mutex);
            if (result.generation >= slot->completedGen)
            {
                slot->completedGen = result.generation;
                slot->completed = result;
            }
        }
        slot->cv.notify_all();
        juce::MessageManager::callAsync ([safe, result = std::move (result)]() mutable
        {
            if (safe != nullptr)
                safe->applyRenderResult (std::move (result));
        });
    });
}

void ScorePanel::applyCompletedResultForTest (RenderResult result)
{
    applyRenderResult (std::move (result));
}

void ScorePanel::applyRenderResult (RenderResult result)
{
    // Latest-wins: ignore stale background renders so the screen never flashes older revisions.
    if (result.generation != requestedGen_ && result.generation < appliedGen_)
        return;
    if (result.generation < requestedGen_)
        return;

    engraving_ = false;
    appliedGen_ = result.generation;
    errorText_ = result.error;
    if (result.error.isEmpty())
    {
        currentPages_ = std::move (result.pages);
        noteTimings_ = std::move (result.timings);
        canvasView_->setPages (currentPages_);
    }
    updateStatusText();
    repaint();
}

void ScorePanel::timerCallback()
{
    if (staleWhileHidden_ && isActuallyVisible())
    {
        staleWhileHidden_ = false;
        scheduleEngrave (true);
    }
    if (debouncePending_ && juce::Time::getMillisecondCounterHiRes() >= debounceDeadlineMs_)
    {
        debouncePending_ = false;
        launchEngraveWorker();
    }

    refreshPlayhead (ctx_.playback.positionTicks(), true); // also after a jump while stopped
}

void ScorePanel::refreshPlayhead (double playheadTick, bool allowAutoPageTurn)
{
    const Tick t = std::max<Tick> (0, std::llround (playheadTick));
    if (t == lastPlayTick_)
        return;
    lastPlayTick_ = t;

    std::unordered_set<Id> nextActive;
    if (! noteTimings_.empty())
    {
        for (const auto& [id, timing] : noteTimings_)
        {
            if (t >= timing.start && t < timing.end)
                nextActive.insert (id);
        }
    }

    if (nextActive != activeNoteIds_)
    {
        activeNoteIds_ = std::move (nextActive);
        if (allowAutoPageTurn && ! activeNoteIds_.empty())
            autoTurnToActiveNote();
        canvasView_->repaint();
    }
}

void ScorePanel::autoTurnToActiveNote()
{
    Id firstId = 0;
    Tick earliest = std::numeric_limits<Tick>::max();
    for (Id id : activeNoteIds_)
    {
        const auto it = noteTimings_.find (id);
        if (it != noteTimings_.end() && it->second.start < earliest)
        {
            earliest = it->second.start;
            firstId = id;
        }
    }
    if (firstId == 0)
        return;

    const int pageIdx = canvasView_->pageIndexForNote (firstId);
    if (pageIdx < 0 || pageIdx == lastActivePage_)
        return;
    lastActivePage_ = pageIdx;

    const auto pb = canvasView_->pageBounds (pageIdx);
    const auto noteRect = canvasView_->boundsForNote (firstId);
    if (noteRect)
    {
        const int viewH = viewport_->getHeight();
        const int targetY = std::max (0, noteRect->getY() - viewH / 4);
        viewport_->setViewPosition (viewport_->getViewPositionX(), targetY);
    }
    else if (! pb.isEmpty())
    {
        viewport_->setViewPosition (viewport_->getViewPositionX(), std::max (0, pb.getY() - 8));
    }
}

std::vector<Id> ScorePanel::hitTestNoteAtPageMm (int pageIndex, double xMm, double yMm) const
{
    if (pageIndex < 0 || pageIndex >= static_cast<int> (currentPages_.size()))
        return {};
    return hitTestPage (currentPages_[static_cast<std::size_t> (pageIndex)].notes, xMm, yMm);
}

bool ScorePanel::clickNoteIds (const std::vector<Id>& noteIds)
{
    if (noteIds.empty())
        return false;
    std::vector<std::uint32_t> raw;
    raw.reserve (noteIds.size());
    for (Id id : noteIds)
        raw.push_back (static_cast<std::uint32_t> (id));
    handleNoteBoxClicked (raw);
    return true;
}

void ScorePanel::handleNoteBoxClicked (const std::vector<std::uint32_t>& rawIds)
{
    if (rawIds.empty())
        return;

    std::vector<Id> ids;
    ids.reserve (rawIds.size());
    for (std::uint32_t r : rawIds)
        ids.push_back (static_cast<Id> (r));

    Id hitTrack = 0;
    Tick hitTick = 0;
    bool found = false;

    if (const auto p = ctx_.shown())
    {
        for (Id id : ids)
        {
            const auto tit = noteTimings_.find (id);
            if (tit != noteTimings_.end())
            {
                hitTrack = tit->second.trackId;
                hitTick = tit->second.start;
                found = true;
                break;
            }
            for (const auto& tr : p->tracks)
            {
                for (const auto& n : tr->notes)
                {
                    if (n.id == id)
                    {
                        hitTrack = tr->id;
                        hitTick = n.start;
                        found = true;
                        break;
                    }
                }
                if (found)
                    break;
            }
            if (found)
                break;
        }
    }

    selectedNoteIds_ = ids;
    if (found)
    {
        ctx_.playback.seek (hitTick);
        ctx_.view.focusTrack = hitTrack;
        ctx_.view.selectedTracks = { hitTrack };
        ctx_.sendChangeMessage();
        if (onNoteClicked)
            onNoteClicked (hitTrack, hitTick, ids);
    }
    canvasView_->repaint();
}

void ScorePanel::syncPaperZoomToViewport()
{
    canvasView_->relayout (viewport_->getWidth());
}

void ScorePanel::updateStatusText()
{
    if (errorText_.isNotEmpty())
        statusLabel_ = errorText_;
    else if (debouncePending_ || engraving_)
        statusLabel_ = utf8 ("正在排版…");
    else if (currentPages_.empty())
        statusLabel_ = utf8 ("无内容");
    else
        statusLabel_ = juce::String (static_cast<int> (currentPages_.size())) + utf8 (" 页");
}

void ScorePanel::resized()
{
    const int w = getWidth();
    const int h = getHeight();
    const int barH = 34;
    toolbarBounds_ = { 0, 0, w, barH };

    int x = 8;
    const int y = 5;
    const int ch = 24;

    staffBtn_->setBounds (x, y, 56, ch);
    x += 58;
    jianpuBtn_->setBounds (x, y, 48, ch);
    x += 54;

    if (notation_ == NotationKind::Jianpu)
    {
        movableDoBtn_->setBounds (x, y, 44, ch);
        x += 46;
        fixedDoBtn_->setBounds (x, y, 52, ch);
        x += 58;
    }

    partBox_->setBounds (x, y, std::min (150, std::max (90, w / 8)), ch);
    x += partBox_->getWidth() + 10;

    fromBarEdit_->setBounds (x, y, 44, ch);
    x += 58; // room for "–"
    toBarEdit_->setBounds (x, y, 48, ch);
    x += 56;

    paperBox_->setBounds (x, y, 86, ch);
    x += 92;

    zoomOutBtn_->setBounds (x, y, 24, ch);
    x += 25;
    zoomLabelBtn_->setBounds (x, y, 48, ch);
    x += 49;
    zoomInBtn_->setBounds (x, y, 24, ch);
    x += 30;

    hideEmptyPill_->setBounds (x, y, 68, ch);

    exportBtn_->setBounds (std::max (x + 76, w - 88), y, 80, ch);

    viewport_->setBounds (0, barH, w, std::max (40, h - barH));
    canvasView_->relayout (viewport_->getWidth());
}

void ScorePanel::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::panel);
    g.setColour (theme::col::bar);
    g.fillRect (toolbarBounds_);
    g.setColour (theme::col::line);
    g.fillRect (0, toolbarBounds_.getBottom() - 1, getWidth(), 1);

    // Draw tiny dash between fromBar and toBar editors.
    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (12.0f));
    g.drawText (utf8 ("–"), fromBarEdit_->getRight(), fromBarEdit_->getY(), 14, fromBarEdit_->getHeight(),
                juce::Justification::centred, false);

    // Status label left of export button.
    const int statusLeft = hideEmptyPill_->getRight() + 8;
    const int statusW = exportBtn_->getX() - statusLeft - 8;
    if (statusW > 42)
    {
        g.setColour (errorText_.isNotEmpty() ? theme::col::danger
                                             : ((engraving_ || debouncePending_) ? theme::col::agent : theme::col::textDim));
        g.setFont (theme::ui (11.0f));
        g.drawText (statusLabel_, statusLeft, 0, statusW, toolbarBounds_.getHeight(),
                    juce::Justification::centredRight, true);
    }
}

} // namespace bl::ui
