#include "MixerPanel.h"
#include "Theme.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

namespace
{

void updateChannelPeak (float raw, float& level, float& peak, double& holdUntil, bool& clip, double now, double holdSec)
{
    const float clamped = std::clamp (raw, 0.0f, 1.4f);
    if (clamped > 1.0f)
        clip = true;

    level = clamped >= level ? clamped : (level * 0.84f);
    if (level < 0.002f)
        level = 0.0f;

    if (clamped >= peak)
    {
        peak = clamped;
        holdUntil = now + holdSec;
    }
    else if (now >= holdUntil)
    {
        peak = std::max (clamped, peak * 0.90f);
        if (peak < 0.003f)
            peak = 0.0f;
    }
}

float meterNorm (float linearPeak)
{
    if (linearPeak <= 0.0005f)
        return 0.0f;
    const float db = 20.0f * std::log10 (std::max (1e-4f, linearPeak));
    return std::clamp ((db + 60.0f) / 66.0f, 0.0f, 1.0f); // -60 dB .. +6 dB
}

} // namespace

// ---------------------------------------------------------------- static helpers
float MixerPanel::gainDbToNorm (float db)
{
    const float clamped = std::clamp (db, kGainMinDb, kGainMaxDb);
    if (clamped <= 0.0f)
        return 0.80f * std::pow ((clamped - kGainMinDb) / (-kGainMinDb), 2.0f);
    return 0.80f + 0.20f * (clamped / kGainMaxDb);
}

float MixerPanel::normToGainDb (float norm)
{
    const float n = std::clamp (norm, 0.0f, 1.0f);
    if (n <= 0.80f)
        return kGainMinDb + std::sqrt (n / 0.80f) * (-kGainMinDb);
    return (n - 0.80f) / 0.20f * kGainMaxDb;
}

float MixerPanel::snapGainToZero (float db, bool bypassSnap)
{
    const float clamped = std::clamp (db, kGainMinDb, kGainMaxDb);
    if (! bypassSnap && std::abs (clamped) <= kZeroSnapThresholdDb)
        return 0.0f;
    return clamped;
}

juce::String MixerPanel::formatGainDb (float db)
{
    if (db <= kGainMinDb + 0.05f)
        return juce::String::fromUTF8 ("-∞");
    char buf[32] {};
    if (std::abs (db) < 0.05f)
        return "0.0";
    std::snprintf (buf, sizeof (buf), db > 0.0f ? "+%.1f" : "%.1f", static_cast<double> (db));
    return juce::String (buf);
}

juce::String MixerPanel::formatPan (float pan)
{
    const int pct = static_cast<int> (std::llround (std::clamp (pan, -1.0f, 1.0f) * 100.0f));
    if (pct == 0)
        return "C";
    return pct < 0 ? ("L" + juce::String (-pct)) : ("R" + juce::String (pct));
}

// ---------------------------------------------------------------- ctor / dtor
MixerPanel::MixerPanel (AppContext& ctx)
    : ctx_ (ctx)
{
    setTitle (juce::String::fromUTF8 ("混音台"));
    setOpaque (true);

    widthBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("宽通道"), IconKind::None, ButtonStyle::Solid);
    widthBtn_->setCornerRadius (3.0f);
    widthBtn_->setFontHeight (11.5f);
    widthBtn_->setTooltip (juce::String::fromUTF8 ("切换窄 / 宽通道宽度"));
    widthBtn_->onClickAction = [this] { setWideMode (! wideMode_); };
    addAndMakeVisible (*widthBtn_);

    hScroll_.setAutoHide (false);
    hScroll_.addListener (this);
    addAndMakeVisible (hScroll_);

    ctx_.addChangeListener (this);
}

MixerPanel::~MixerPanel()
{
    ctx_.removeChangeListener (this);
    hScroll_.removeListener (this);
}

// ---------------------------------------------------------------- state
void MixerPanel::setWideMode (bool wide)
{
    wideMode_ = wide;
    widthBtn_->setButtonText (juce::String::fromUTF8 (wideMode_ ? "宽通道" : "窄通道"));
    updateScrollBar();
    repaint();
}

void MixerPanel::setScrollX (int x)
{
    const auto p = ctx_.shown();
    const int total = p ? static_cast<int> (p->tracks.size()) * stripWidth() : 0;
    const int maxScroll = std::max (0, total - tracksViewport_.getWidth());
    const int clamped = std::clamp (x, 0, maxScroll);
    if (clamped != scrollX_)
    {
        scrollX_ = clamped;
        hScroll_.setCurrentRange (scrollX_, std::max (1, tracksViewport_.getWidth()), juce::dontSendNotification);
        repaint();
    }
}

void MixerPanel::ensureTrackVisible (Id trackId)
{
    const auto p = ctx_.shown();
    if (! p || trackId == 0)
        return;
    const int idx = p->trackIndex (trackId);
    if (idx < 0)
        return;
    const int sw = stripWidth();
    const int x0 = idx * sw;
    const int x1 = x0 + sw;
    if (x0 < scrollX_)
        setScrollX (x0);
    else if (x1 > scrollX_ + tracksViewport_.getWidth())
        setScrollX (x1 - tracksViewport_.getWidth());
}

void MixerPanel::onSessionChanged (const Change& ch)
{
    if (ch.what == Change::What::Replaced)
    {
        meters_.clear();
        masterMeter_ = {};
        soundNameCache_.clear();
        scrollX_ = 0;
        dbEditor_.reset();
    }
    else if (ch.what == Change::What::Document)
    {
        for (Id id : ch.tracks)
            soundNameCache_.erase (id);
    }
    updateScrollBar();
    repaint();
}

void MixerPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    if (ctx_.view.focusTrack != lastSyncedFocus_)
    {
        lastSyncedFocus_ = ctx_.view.focusTrack;
        ensureTrackVisible (lastSyncedFocus_);
    }
    repaint();
}

void MixerPanel::scrollBarMoved (juce::ScrollBar*, double newRangeStart)
{
    setScrollX (static_cast<int> (std::llround (newRangeStart)));
}

void MixerPanel::updateScrollBar()
{
    const auto p = ctx_.shown();
    const int total = p ? static_cast<int> (p->tracks.size()) * stripWidth() : 0;
    const int viewW = std::max (1, tracksViewport_.getWidth());
    scrollX_ = std::clamp (scrollX_, 0, std::max (0, total - viewW));
    hScroll_.setRangeLimits (0.0, std::max (viewW, total), juce::dontSendNotification);
    hScroll_.setCurrentRange (scrollX_, viewW, juce::dontSendNotification);
}

void MixerPanel::updateMeters (double nowSeconds)
{
    lastNow_ = nowSeconds;
    const auto p = ctx_.shown();
    bool anyVisibleChange = false;

    if (p)
    {
        for (const auto& t : p->tracks)
        {
            const auto lvl = ctx_.playback.readLevels (t->id);
            auto& m = meters_[t->id];
            const float prevL = m.levelL;
            const float prevR = m.levelR;
            const float prevPL = m.peakL;
            const float prevPR = m.peakR;
            const bool prevClipL = m.clipL;
            const bool prevClipR = m.clipR;
            const bool prevSound = m.sounding;

            updateChannelPeak (lvl.left, m.levelL, m.peakL, m.holdUntilL, m.clipL, nowSeconds, kPeakHoldSeconds);
            updateChannelPeak (lvl.right, m.levelR, m.peakR, m.holdUntilR, m.clipR, nowSeconds, kPeakHoldSeconds);
            m.sounding = lvl.sounding;

            if (std::abs (m.levelL - prevL) > 0.004f || std::abs (m.levelR - prevR) > 0.004f
                || std::abs (m.peakL - prevPL) > 0.004f || std::abs (m.peakR - prevPR) > 0.004f
                || m.clipL != prevClipL || m.clipR != prevClipR || m.sounding != prevSound)
            {
                anyVisibleChange = true;
            }
        }
    }

    const auto mlvl = ctx_.playback.readMaster();
    const float mpL = masterMeter_.levelL;
    const float mpR = masterMeter_.levelR;
    const float mpkL = masterMeter_.peakL;
    const float mpkR = masterMeter_.peakR;
    const bool mcL = masterMeter_.clipL;
    const bool mcR = masterMeter_.clipR;
    updateChannelPeak (mlvl.left, masterMeter_.levelL, masterMeter_.peakL, masterMeter_.holdUntilL, masterMeter_.clipL, nowSeconds, kPeakHoldSeconds);
    updateChannelPeak (mlvl.right, masterMeter_.levelR, masterMeter_.peakR, masterMeter_.holdUntilR, masterMeter_.clipR, nowSeconds, kPeakHoldSeconds);
    if (std::abs (masterMeter_.levelL - mpL) > 0.004f || std::abs (masterMeter_.levelR - mpR) > 0.004f
        || std::abs (masterMeter_.peakL - mpkL) > 0.004f || std::abs (masterMeter_.peakR - mpkR) > 0.004f
        || masterMeter_.clipL != mcL || masterMeter_.clipR != mcR)
    {
        anyVisibleChange = true;
    }

    if (anyVisibleChange && isVisible())
        repaint();
}

void MixerPanel::clearClip (Id trackId, bool master)
{
    if (master)
    {
        masterMeter_.clipL = false;
        masterMeter_.clipR = false;
    }
    else if (const auto it = meters_.find (trackId); it != meters_.end())
    {
        it->second.clipL = false;
        it->second.clipR = false;
    }
    repaint();
}

bool MixerPanel::isClipped (Id trackId, bool master) const
{
    if (master)
        return masterMeter_.clipL || masterMeter_.clipR;
    if (const auto it = meters_.find (trackId); it != meters_.end())
        return it->second.clipL || it->second.clipR;
    return false;
}

float MixerPanel::peakHoldLeft (Id trackId, bool master) const
{
    if (master)
        return masterMeter_.peakL;
    if (const auto it = meters_.find (trackId); it != meters_.end())
        return it->second.peakL;
    return 0.0f;
}

float MixerPanel::peakHoldRight (Id trackId, bool master) const
{
    if (master)
        return masterMeter_.peakR;
    if (const auto it = meters_.find (trackId); it != meters_.end())
        return it->second.peakR;
    return 0.0f;
}

// ---------------------------------------------------------------- commit helpers
void MixerPanel::commitTrackGain (Id trackId, float db)
{
    ctx_.run ("set_mix", { { "track", trackId }, { "gain_db", static_cast<double> (std::clamp (db, kGainMinDb, kGainMaxDb)) } });
}

void MixerPanel::commitTrackPan (Id trackId, float pan)
{
    ctx_.run ("set_mix", { { "track", trackId }, { "pan", static_cast<double> (std::clamp (pan, -1.0f, 1.0f)) } });
}

void MixerPanel::commitTrackReverb (Id trackId, float reverb)
{
    ctx_.run ("set_mix", { { "track", trackId }, { "reverb", static_cast<double> (std::clamp (reverb, 0.0f, 1.0f)) } });
}

void MixerPanel::commitMasterGain (float db)
{
    ctx_.run ("set_master", { { "gain_db", static_cast<double> (std::clamp (db, kGainMinDb, kGainMaxDb)) } });
}

float MixerPanel::displayedGainDb (const Track& t) const
{
    if (dragTarget_ == DragTarget::TrackFader && dragTrackId_ == t.id)
        return dragCurrentVal_;
    return t.mix.gainDb;
}

float MixerPanel::displayedPan (const Track& t) const
{
    if (dragTarget_ == DragTarget::TrackPan && dragTrackId_ == t.id)
        return dragCurrentVal_;
    return t.mix.pan;
}

float MixerPanel::displayedReverb (const Track& t) const
{
    if (dragTarget_ == DragTarget::TrackReverb && dragTrackId_ == t.id)
        return dragCurrentVal_;
    return t.mix.reverb;
}

float MixerPanel::displayedMasterGainDb (const Project& p) const
{
    if (dragTarget_ == DragTarget::MasterFader)
        return dragCurrentVal_;
    return p.masterGainDb;
}

juce::String MixerPanel::displaySoundName (const TrackPtr& t) const
{
    if (! t || t->arts.empty() || t->arts.front().sound.empty())
        return juce::String::fromUTF8 ("未分配音色");
    const auto it = soundNameCache_.find (t->id);
    if (it != soundNameCache_.end() && it->second.first == t)
        return it->second.second;

    const auto& ref = t->arts.front().sound;
    std::string raw = ctx_.soundName (ref);
    juce::String name = juce::String::fromUTF8 (raw.c_str()).trim();
    if (name.isEmpty() || name == ref.preset.c_str())
        name = theme::fallbackGmName (juce::String::fromUTF8 (ref.library.c_str()),
                                      juce::String::fromUTF8 (ref.preset.c_str()));
    soundNameCache_[t->id] = { t, name };
    return name;
}

// ---------------------------------------------------------------- layout
void MixerPanel::resized()
{
    const int w = getWidth();
    const int h = getHeight();
    widthBtn_->setBounds (w - 72, 4, 62, kHeaderHeight - 8);

    const int bodyY = kHeaderHeight;
    const int bodyH = std::max (0, h - bodyY);
    const int masterW = std::min (kMasterStripWidth, std::max (80, w / 3));
    tracksViewport_ = { 0, bodyY, std::max (0, w - masterW - 2), std::max (0, bodyH - kScrollBarHeight) };
    masterBounds_ = { w - masterW, bodyY, masterW, bodyH };
    hScroll_.setBounds (0, h - kScrollBarHeight, tracksViewport_.getWidth(), kScrollBarHeight);
    updateScrollBar();
}

juce::Rectangle<int> MixerPanel::stripBoundsForTrack (Id trackId) const
{
    const auto p = ctx_.shown();
    if (! p)
        return {};
    const int idx = p->trackIndex (trackId);
    if (idx < 0)
        return {};
    const int sw = stripWidth();
    return { tracksViewport_.getX() + idx * sw - scrollX_, tracksViewport_.getY(), sw, tracksViewport_.getHeight() };
}

MixerPanel::StripParts MixerPanel::computeStripParts (juce::Rectangle<int> strip, bool isMaster) const
{
    StripParts sp;
    sp.strip = strip;
    const int pad = 5;
    int x = strip.getX() + pad;
    int w = std::max (16, strip.getWidth() - pad * 2);
    int y = strip.getY();

    const bool compact = strip.getHeight() < 240;
    sp.colorBar = { strip.getX(), y, strip.getWidth(), 4 };
    y += compact ? 5 : 7;

    sp.nameRect = { x, y, w, compact ? 15 : 18 };
    y += compact ? 15 : 18;

    sp.soundRect = { x, y, w, compact ? 12 : 14 };
    y += compact ? 13 : 16;

    if (! isMaster)
    {
        if (wideMode_ && ! compact)
        {
            const int knobW = (w - 4) / 2;
            const int knobH = 44;
            sp.reverbKnob = { x, y, knobW, knobH };
            sp.panKnob = { x + knobW + 4, y, knobW, knobH };
            y += knobH + 4;
        }
        else if (wideMode_)
        {
            const int knobW = (w - 4) / 2;
            const int knobH = 28;
            sp.reverbKnob = { x, y, knobW, knobH };
            sp.panKnob = { x + knobW + 4, y, knobW, knobH };
            y += knobH + 2;
        }
        else
        {
            const int knobH = compact ? 22 : 32;
            sp.reverbKnob = { x, y, w, knobH };
            y += knobH + 2;
            sp.panKnob = { x, y, w, knobH };
            y += knobH + 3;
        }

        const int msH = compact ? 16 : 19;
        const int half = (w - 4) / 2;
        sp.muteBtn = { x, y, half, msH };
        sp.soloBtn = { x + half + 4, y, w - half - 4, msH };
        y += msH + (compact ? 3 : 6);
    }
    else
    {
        // Align master fader region cleanly with channel strips.
        y += compact ? 2 : 10;
    }

    const int dbBoxH = compact ? 18 : 20;
    sp.dbBox = { x + 2, strip.getBottom() - dbBoxH - (compact ? 3 : 6), w - 4, dbBoxH };

    const int faderTop = y + 4;
    const int faderBot = sp.dbBox.getY() - 6;
    const int faderH = std::max (40, faderBot - faderTop);

    const int meterW = wideMode_ || isMaster ? 18 : 14;
    sp.clipLed = { x + w - meterW - 1, faderTop, meterW, 7 };
    sp.meterArea = { x + w - meterW - 1, faderTop + 9, meterW, std::max (20, faderH - 9) };

    const int faderLeft = x + ((wideMode_ || isMaster) ? 18 : 4);
    const int faderW = std::max (18, sp.meterArea.getX() - 4 - faderLeft);
    sp.faderArea = { faderLeft, faderTop + 9, faderW, std::max (20, faderH - 9) };
    sp.faderSlot = { sp.faderArea.getCentreX() - 2, sp.faderArea.getY() + 4, 4, std::max (12, sp.faderArea.getHeight() - 8) };
    return sp;
}

void MixerPanel::ensureMeterGradient (int height)
{
    const int h = std::max (8, height);
    if (meterStrip_.isValid() && meterStripH_ == h)
        return;
    meterStripH_ = h;
    meterStrip_ = juce::Image (juce::Image::RGB, 8, h, false);
    {
        juce::Graphics mg (meterStrip_);
        juce::ColourGradient grad (theme::col::meterClip, 0.0f, 0.0f,
                                   theme::col::meterLow, 0.0f, static_cast<float> (h), false);
        grad.addColour (0.09, theme::col::meterClip);
        grad.addColour (0.24, theme::col::meterHigh);
        grad.addColour (0.55, theme::col::meterLow);
        mg.setGradientFill (grad);
        mg.fillAll();
    }
}

// ---------------------------------------------------------------- painting
void MixerPanel::paintKnob (juce::Graphics& g, juce::Rectangle<int> bounds, float norm, bool bipolar,
                            const juce::String& label, bool active, juce::Colour accentCol)
{
    const int labelH = 12;
    const int availH = std::max (12, bounds.getHeight() - labelH);
    const float diam = std::min (static_cast<float> (bounds.getWidth()) - 6.0f, static_cast<float> (availH));
    const float r = std::max (6.0f, diam * 0.5f - 2.0f);
    const float cx = static_cast<float> (bounds.getCentreX());
    const float cy = static_cast<float> (bounds.getY()) + availH * 0.5f;

    const float startAngle = -juce::MathConstants<float>::pi * 0.75f;
    const float endAngle = juce::MathConstants<float>::pi * 0.75f;
    const float angle = startAngle + std::clamp (norm, 0.0f, 1.0f) * (endAngle - startAngle);

    juce::Path bgArc;
    bgArc.addCentredArc (cx, cy, r + 1.5f, r + 1.5f, 0.0f, startAngle, endAngle, true);
    g.setColour (theme::col::knobTrack);
    g.strokePath (bgArc, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    juce::Path valArc;
    const float anchor = bipolar ? 0.0f : startAngle;
    const float a0 = std::min (anchor, angle);
    const float a1 = std::max (anchor, angle);
    if (a1 - a0 > 0.02f)
    {
        valArc.addCentredArc (cx, cy, r + 1.5f, r + 1.5f, 0.0f, a0, a1, true);
        g.setColour (active ? accentCol : accentCol.withAlpha (0.82f));
        g.strokePath (valArc, juce::PathStrokeType (2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    g.setColour (active ? theme::col::controlHover : theme::col::knobBody);
    g.fillEllipse (cx - r + 1.5f, cy - r + 1.5f, (r - 1.5f) * 2.0f, (r - 1.5f) * 2.0f);
    g.setColour (theme::col::line);
    g.drawEllipse (cx - r + 1.5f, cy - r + 1.5f, (r - 1.5f) * 2.0f, (r - 1.5f) * 2.0f, 1.0f);

    const float px = cx + std::sin (angle) * (r - 3.0f);
    const float py = cy - std::cos (angle) * (r - 3.0f);
    g.setColour (active ? theme::col::white : theme::col::text);
    g.drawLine (cx, cy, px, py, 1.5f);

    g.setColour (active ? theme::col::text : theme::col::textDim);
    g.setFont (theme::ui (9.5f));
    g.drawText (label, bounds.getX(), bounds.getBottom() - labelH, bounds.getWidth(), labelH,
                juce::Justification::centred, true);
}

void MixerPanel::paintStrip (juce::Graphics& g, const Project& p, const TrackPtr& track, int trackIdx,
                             const StripParts& sp, bool isMaster, bool anySolo, double scale)
{
    const float px = theme::pixelThickness (scale);
    const Id id = track ? track->id : 0;
    const bool selected = ! isMaster && std::find (ctx_.view.selectedTracks.begin(), ctx_.view.selectedTracks.end(), id) != ctx_.view.selectedTracks.end();
    const bool mutedBySolo = ! isMaster && track && anySolo && ! track->mix.solo;
    const bool dimmed = ! isMaster && track && (track->mix.mute || mutedBySolo);
    const MeterState meter = isMaster ? masterMeter_ : (meters_.count (id) ? meters_.at (id) : MeterState {});

    const juce::Colour trackCol = isMaster ? theme::col::accent : theme::track (trackColor (p, trackIdx));
    juce::Colour bg = isMaster ? theme::col::bar : theme::col::panel;
    if (selected)
        bg = bg.interpolatedWith (trackCol, 0.08f);
    else if (meter.sounding && ! dimmed)
        bg = bg.interpolatedWith (trackCol, 0.14f);
    g.setColour (bg);
    g.fillRect (sp.strip);

    // Subtle channel border.
    g.setColour (selected ? theme::col::accent.withAlpha (0.55f) : theme::col::lineSoft);
    g.fillRect (static_cast<float> (sp.strip.getRight()) - px, static_cast<float> (sp.strip.getY()), px, static_cast<float> (sp.strip.getHeight()));

    // Top color bar.
    g.setColour (dimmed ? trackCol.withAlpha (0.35f) : trackCol);
    g.fillRect (sp.colorBar);

    // Track name & sound name.
    const juce::String name = isMaster ? juce::String::fromUTF8 ("总输出") : juce::String::fromUTF8 (track->name.c_str());
    const juce::String sub = isMaster ? juce::String::fromUTF8 ("主总线") : displaySoundName (track);
    g.setColour (dimmed ? theme::col::textDim : (selected || meter.sounding || isMaster ? theme::col::text : theme::col::textMid));
    g.setFont (theme::ui (11.5f, selected || isMaster));
    g.drawText (name, sp.nameRect, juce::Justification::centred, true);

    g.setColour (theme::col::textDim.brighter (0.18f).withAlpha (dimmed ? 0.55f : 1.0f));
    g.setFont (theme::ui (9.5f));
    g.drawText (sub, sp.soundRect, juce::Justification::centred, true);

    // Knobs & M/S pills (channel strips only).
    if (! isMaster && track)
    {
        const float rev = displayedReverb (*track);
        const float pan = displayedPan (*track);
        const bool revActive = dragTarget_ == DragTarget::TrackReverb && dragTrackId_ == id;
        const bool panActive = dragTarget_ == DragTarget::TrackPan && dragTrackId_ == id;
        const juce::String revText = revActive ? (juce::String (static_cast<int> (std::llround (rev * 100.0f))) + "%")
                                               : juce::String::fromUTF8 ("混响");
        const juce::String panText = panActive ? formatPan (pan)
                                               : (std::abs (pan) > 0.01f ? formatPan (pan) : juce::String::fromUTF8 ("声像"));

        paintKnob (g, sp.reverbKnob, rev, false, revText, revActive, theme::col::agent);
        paintKnob (g, sp.panKnob, (pan + 1.0f) * 0.5f, true, panText, panActive, theme::col::accent);

        // Mute button.
        g.setColour (track->mix.mute ? theme::col::muteActive : theme::col::control);
        g.fillRoundedRectangle (sp.muteBtn.toFloat(), 3.0f);
        g.setColour (track->mix.mute ? theme::col::muteActive.brighter (0.25f) : theme::col::line);
        g.drawRoundedRectangle (sp.muteBtn.toFloat().reduced (0.5f), 3.0f, 1.0f);
        g.setColour (track->mix.mute ? theme::col::white : theme::col::textMid);
        g.setFont (theme::ui (10.5f, track->mix.mute));
        g.drawText ("M", sp.muteBtn, juce::Justification::centred, false);

        // Solo button.
        g.setColour (track->mix.solo ? theme::col::soloActive : theme::col::control);
        g.fillRoundedRectangle (sp.soloBtn.toFloat(), 3.0f);
        g.setColour (track->mix.solo ? theme::col::soloActive.brighter (0.25f) : theme::col::line);
        g.drawRoundedRectangle (sp.soloBtn.toFloat().reduced (0.5f), 3.0f, 1.0f);
        g.setColour (track->mix.solo ? theme::col::well : theme::col::textMid);
        g.setFont (theme::ui (10.5f, track->mix.solo));
        g.drawText ("S", sp.soloBtn, juce::Justification::centred, false);
    }

    // dB scale ticks (left of fader when wide or master).
    const float slotTop = static_cast<float> (sp.faderSlot.getY());
    const float slotBot = static_cast<float> (sp.faderSlot.getBottom());
    const float slotH = std::max (1.0f, slotBot - slotTop);
    const bool drawTicks = (wideMode_ || isMaster);
    static constexpr float kTicks[] = { 12.0f, 6.0f, 0.0f, -6.0f, -12.0f, -24.0f, -48.0f };
    for (float dbTick : kTicks)
    {
        const float norm = gainDbToNorm (dbTick);
        const float ty = slotBot - norm * slotH;
        const bool isZero = (dbTick == 0.0f);
        g.setColour (isZero ? theme::col::accent.withAlpha (0.85f) : theme::col::line);
        g.fillRect (static_cast<float> (sp.faderSlot.getX() - (isZero ? 8 : 5)), theme::snapEdge (ty, scale),
                    isZero ? 12.0f : 4.0f, isZero ? std::max (1.0f, px * 1.2f) : px);
        if (drawTicks && sp.faderSlot.getHeight() >= 84 && (isZero || dbTick == 12.0f || dbTick == -12.0f || dbTick == -24.0f))
        {
            g.setColour (isZero ? theme::col::accent : theme::col::textDim);
            g.setFont (theme::digits (8.5f));
            g.drawText (juce::String (static_cast<int> (dbTick)),
                        sp.strip.getX() + 2, static_cast<int> (ty) - 5, 22, 10,
                        juce::Justification::centredRight, false);
        }
    }

    // Fader slot.
    g.setColour (theme::col::faderTrack);
    g.fillRoundedRectangle (sp.faderSlot.toFloat(), 2.0f);
    g.setColour (theme::col::wellBorder);
    g.drawRoundedRectangle (sp.faderSlot.toFloat(), 2.0f, 1.0f);

    // Fader thumb.
    const float gainDb = isMaster ? displayedMasterGainDb (p) : displayedGainDb (*track);
    const float norm = gainDbToNorm (gainDb);
    const float thumbY = slotBot - norm * slotH;
    const float thumbW = static_cast<float> (std::min (26, sp.faderArea.getWidth()));
    const float thumbH = 12.0f;
    const juce::Rectangle<float> thumb (static_cast<float> (sp.faderSlot.getCentreX()) - thumbW * 0.5f,
                                        thumbY - thumbH * 0.5f, thumbW, thumbH);
    const bool draggingFader = (isMaster && dragTarget_ == DragTarget::MasterFader)
        || (! isMaster && dragTarget_ == DragTarget::TrackFader && dragTrackId_ == id);
    g.setColour (draggingFader ? theme::col::faderThumbHover : theme::col::faderThumb);
    g.fillRoundedRectangle (thumb, 2.5f);
    g.setColour (draggingFader ? theme::col::accent : theme::col::line.brighter (0.25f));
    g.drawRoundedRectangle (thumb, 2.5f, 1.0f);
    g.setColour (std::abs (gainDb) < 0.05f ? theme::col::accent : theme::col::white);
    g.fillRect (thumb.getX() + 3.0f, thumb.getCentreY() - 0.7f, thumb.getWidth() - 6.0f, 1.4f);

    // Clip LED indicator (click clears).
    const bool anyClip = meter.clipL || meter.clipR;
    g.setColour (anyClip ? theme::col::meterClip : theme::col::clipLedOff);
    g.fillRoundedRectangle (sp.clipLed.toFloat(), 1.5f);
    if (anyClip)
    {
        g.setColour (theme::col::white.withAlpha (0.85f));
        g.setFont (theme::digits (7.0f));
        g.drawText ("!", sp.clipLed, juce::Justification::centred, false);
    }

    // Stereo L / R meters with 1.5 s peak hold ticks.
    ensureMeterGradient (sp.meterArea.getHeight());
    const int barGap = 2;
    const int barW = std::max (3, (sp.meterArea.getWidth() - barGap) / 2);
    auto drawBar = [&] (int bx, float lvl, float pk)
    {
        const int by = sp.meterArea.getY();
        const int bh = sp.meterArea.getHeight();
        g.setColour (theme::col::meterBg);
        g.fillRect (bx, by, barW, bh);

        const float n = meterNorm (lvl);
        if (n > 0.005f)
        {
            const int fh = std::clamp (static_cast<int> (std::llround (bh * n)), 1, bh);
            const int srcY = std::clamp (meterStrip_.getHeight() - fh, 0, meterStrip_.getHeight() - 1);
            g.drawImage (meterStrip_, bx, by + bh - fh, barW, fh, 0, srcY, meterStrip_.getWidth(), fh);
        }

        const float pn = meterNorm (pk);
        if (pn > 0.01f)
        {
            const int py = by + bh - std::clamp (static_cast<int> (std::llround (bh * pn)), 1, bh);
            g.setColour (pk > 1.0f ? theme::col::meterClip : theme::col::white);
            g.fillRect (bx, py, barW, 1);
        }
    };
    drawBar (sp.meterArea.getX(), meter.levelL, meter.peakL);
    drawBar (sp.meterArea.getX() + barW + barGap, meter.levelR, meter.peakR);

    // Numeric dB readout box.
    const bool editingThis = dbEditor_ != nullptr && ((isMaster && editingMaster_) || (! isMaster && ! editingMaster_ && editingTrackId_ == id));
    if (! editingThis)
    {
        g.setColour (theme::col::well);
        g.fillRoundedRectangle (sp.dbBox.toFloat(), 2.5f);
        g.setColour (draggingFader ? theme::col::accent : theme::col::wellBorder);
        g.drawRoundedRectangle (sp.dbBox.toFloat().reduced (0.5f), 2.5f, 1.0f);
        g.setColour (std::abs (gainDb) < 0.05f ? theme::col::accent : theme::col::text);
        g.setFont (theme::digits (11.0f));
        g.drawText (formatGainDb (gainDb), sp.dbBox, juce::Justification::centred, false);
    }
}

void MixerPanel::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    g.fillAll (theme::col::window);

    // Header strip.
    g.setColour (theme::col::bar);
    g.fillRect (0, 0, getWidth(), kHeaderHeight);
    g.setColour (theme::col::line);
    g.fillRect (0, kHeaderHeight - 1, getWidth(), 1);

    const auto p = ctx_.shown();
    const juce::String meta = p
        ? (juce::String::fromUTF8 ("混音台 · ") + juce::String (static_cast<int> (p->tracks.size())) + juce::String::fromUTF8 (" 条轨"))
        : juce::String::fromUTF8 ("混音台");
    g.setColour (theme::col::textMid);
    g.setFont (theme::ui (11.5f, true));
    g.drawText (meta, 12, 0, 150, kHeaderHeight, juce::Justification::centredLeft, false);
    g.setColour (theme::col::lineSoft);
    g.fillRect (156, 7, 1, kHeaderHeight - 14);
    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (10.5f));
    g.drawText (juce::String::fromUTF8 ("双击推子归零 · 单击 dB 输入数值 · 点击过载灯清除"),
                168, 0, std::max (0, getWidth() - 256), kHeaderHeight, juce::Justification::centredLeft, true);

    if (! p)
        return;

    bool anySolo = false;
    for (const auto& t : p->tracks)
        if (t->mix.solo)
            anySolo = true;

    const int sw = stripWidth();
    g.saveState();
    g.reduceClipRegion (tracksViewport_);
    if (p->tracks.empty())
    {
        g.setColour (theme::col::textDim);
        g.setFont (theme::ui (12.5f));
        g.drawText (juce::String::fromUTF8 ("当前工程没有轨道"), tracksViewport_, juce::Justification::centred, false);
    }
    else
    {
        const int firstIdx = std::max (0, scrollX_ / sw);
        const int lastIdx = std::min (static_cast<int> (p->tracks.size()) - 1,
                                      (scrollX_ + tracksViewport_.getWidth()) / sw + 1);
        for (int i = firstIdx; i <= lastIdx; ++i)
        {
            const juce::Rectangle<int> sr (tracksViewport_.getX() + i * sw - scrollX_,
                                           tracksViewport_.getY(), sw, tracksViewport_.getHeight());
            paintStrip (g, *p, p->tracks[static_cast<std::size_t> (i)], i,
                        computeStripParts (sr, false), false, anySolo, scale);
        }
    }
    g.restoreState();

    // Subtle top border separating channel strips from the horizontal scrollbar trough.
    g.setColour (theme::col::lineSoft);
    g.fillRect (0, tracksViewport_.getBottom(), tracksViewport_.getWidth(), 1);

    // Pinned master separator + strip.
    g.setColour (theme::col::line);
    g.fillRect (masterBounds_.getX() - 2, masterBounds_.getY(), 2, masterBounds_.getHeight());
    paintStrip (g, *p, nullptr, -1, computeStripParts (masterBounds_, true), true, anySolo, scale);
}

// ---------------------------------------------------------------- interactions
void MixerPanel::selectTrackFromStrip (Id trackId, const juce::ModifierKeys& mods)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto ctrl = mods.isCommandDown() || mods.isCtrlDown();
    auto& sel = ctx_.view.selectedTracks;
    if (ctrl)
    {
        const auto it = std::find (sel.begin(), sel.end(), trackId);
        if (it != sel.end())
            sel.erase (it);
        else
            sel.push_back (trackId);
        ctx_.view.focusTrack = trackId;
    }
    else if (mods.isShiftDown() && ctx_.view.focusTrack != 0)
    {
        const int i0 = p->trackIndex (ctx_.view.focusTrack);
        const int i1 = p->trackIndex (trackId);
        if (i0 >= 0 && i1 >= 0)
        {
            sel.clear();
            for (int i = std::min (i0, i1); i <= std::max (i0, i1); ++i)
                sel.push_back (p->tracks[static_cast<std::size_t> (i)]->id);
        }
        ctx_.view.focusTrack = trackId;
    }
    else
    {
        sel = { trackId };
        ctx_.view.focusTrack = trackId;
    }
    lastSyncedFocus_ = ctx_.view.focusTrack;
    ctx_.sendChangeMessage();
    repaint();
}

void MixerPanel::beginInlineDbEdit (Id trackId, bool isMaster, juce::Rectangle<int> box, float initialDb)
{
    commitInlineDbEdit();
    editingTrackId_ = trackId;
    editingMaster_ = isMaster;
    dbEditor_ = std::make_unique<juce::TextEditor>();
    dbEditor_->setFont (theme::digits (11.0f));
    dbEditor_->setJustification (juce::Justification::centred);
    dbEditor_->setText (juce::String (static_cast<double> (initialDb), 1), false);
    dbEditor_->selectAll();
    dbEditor_->onReturnKey = [this] { commitInlineDbEdit(); };
    dbEditor_->onFocusLost = [this] { commitInlineDbEdit(); };
    dbEditor_->onEscapeKey = [this]
    {
        dbEditor_.reset();
        repaint();
    };
    addAndMakeVisible (*dbEditor_);
    dbEditor_->setBounds (box);
    dbEditor_->grabKeyboardFocus();
    repaint();
}

void MixerPanel::commitInlineDbEdit()
{
    if (! dbEditor_)
        return;
    const auto text = dbEditor_->getText().trim();
    const Id tid = editingTrackId_;
    const bool isMaster = editingMaster_;
    dbEditor_.reset();

    if (text.isNotEmpty())
    {
        const float val = std::clamp (static_cast<float> (text.getDoubleValue()), kGainMinDb, kGainMaxDb);
        if (isMaster)
            commitMasterGain (val);
        else
            commitTrackGain (tid, val);
    }
    repaint();
}

void MixerPanel::mouseMove (const juce::MouseEvent& e)
{
    const auto pos = e.getPosition();
    hoverTrackId_.reset();
    hoverMaster_ = masterBounds_.contains (pos);
    if (hoverMaster_)
    {
        const auto sp = computeStripParts (masterBounds_, true);
        if (sp.faderArea.contains (pos) || sp.reverbKnob.contains (pos))
            setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
        else if (sp.clipLed.contains (pos) || sp.dbBox.contains (pos))
            setMouseCursor (juce::MouseCursor::PointingHandCursor);
        else
            setMouseCursor (juce::MouseCursor::NormalCursor);
        return;
    }

    if (tracksViewport_.contains (pos))
    {
        if (const auto p = ctx_.shown())
        {
            const int idx = (pos.x - tracksViewport_.getX() + scrollX_) / stripWidth();
            if (idx >= 0 && idx < static_cast<int> (p->tracks.size()))
            {
                const auto& t = p->tracks[static_cast<std::size_t> (idx)];
                hoverTrackId_ = t->id;
                const auto sp = computeStripParts (stripBoundsForTrack (t->id), false);
                if (sp.faderArea.contains (pos) || sp.reverbKnob.contains (pos) || sp.panKnob.contains (pos))
                    setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
                else if (sp.muteBtn.contains (pos) || sp.soloBtn.contains (pos) || sp.clipLed.contains (pos) || sp.dbBox.contains (pos))
                    setMouseCursor (juce::MouseCursor::PointingHandCursor);
                else
                    setMouseCursor (juce::MouseCursor::NormalCursor);
                return;
            }
        }
    }
    setMouseCursor (juce::MouseCursor::NormalCursor);
}

void MixerPanel::mouseExit (const juce::MouseEvent&)
{
    hoverTrackId_.reset();
    hoverMaster_ = false;
}

void MixerPanel::mouseDown (const juce::MouseEvent& e)
{
    commitInlineDbEdit();
    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto pos = e.getPosition();
    dragTarget_ = DragTarget::None;
    dragMoved_ = false;
    dragStartY_ = pos.y;

    if (masterBounds_.contains (pos))
    {
        const auto sp = computeStripParts (masterBounds_, true);
        if (sp.clipLed.contains (pos))
        {
            clearClip (0, true);
            emitHint (juce::String::fromUTF8 ("已清除总线过载提示"));
            return;
        }
        if (sp.dbBox.contains (pos))
        {
            beginInlineDbEdit (0, true, sp.dbBox, p->masterGainDb);
            return;
        }
        if (sp.faderArea.contains (pos))
        {
            dragTarget_ = DragTarget::MasterFader;
            dragStartVal_ = p->masterGainDb;
            const float norm = std::clamp (static_cast<float> (sp.faderSlot.getBottom() - pos.y)
                                           / static_cast<float> (std::max (1, sp.faderSlot.getHeight())), 0.0f, 1.0f);
            dragCurrentVal_ = snapGainToZero (normToGainDb (norm), e.mods.isShiftDown());
            dragMoved_ = std::abs (dragCurrentVal_ - dragStartVal_) > 0.01f;
            repaint();
        }
        return;
    }

    if (! tracksViewport_.contains (pos))
        return;

    const int idx = (pos.x - tracksViewport_.getX() + scrollX_) / stripWidth();
    if (idx < 0 || idx >= static_cast<int> (p->tracks.size()))
        return;

    const auto& tr = p->tracks[static_cast<std::size_t> (idx)];
    const auto sp = computeStripParts (stripBoundsForTrack (tr->id), false);

    if (sp.clipLed.contains (pos))
    {
        clearClip (tr->id, false);
        emitHint (juce::String::fromUTF8 ("已清除过载提示"));
        return;
    }
    if (sp.muteBtn.contains (pos))
    {
        ctx_.run ("set_mix", { { "track", tr->id }, { "mute", ! tr->mix.mute } });
        return;
    }
    if (sp.soloBtn.contains (pos))
    {
        ctx_.run ("set_mix", { { "track", tr->id }, { "solo", ! tr->mix.solo } });
        return;
    }
    if (sp.dbBox.contains (pos))
    {
        beginInlineDbEdit (tr->id, false, sp.dbBox, tr->mix.gainDb);
        return;
    }
    if (sp.reverbKnob.contains (pos))
    {
        dragTarget_ = DragTarget::TrackReverb;
        dragTrackId_ = tr->id;
        dragStartVal_ = tr->mix.reverb;
        dragCurrentVal_ = tr->mix.reverb;
        repaint();
        return;
    }
    if (sp.panKnob.contains (pos))
    {
        dragTarget_ = DragTarget::TrackPan;
        dragTrackId_ = tr->id;
        dragStartVal_ = tr->mix.pan;
        dragCurrentVal_ = tr->mix.pan;
        repaint();
        return;
    }
    if (sp.faderArea.contains (pos))
    {
        dragTarget_ = DragTarget::TrackFader;
        dragTrackId_ = tr->id;
        dragStartVal_ = tr->mix.gainDb;
        const float norm = std::clamp (static_cast<float> (sp.faderSlot.getBottom() - pos.y)
                                       / static_cast<float> (std::max (1, sp.faderSlot.getHeight())), 0.0f, 1.0f);
        dragCurrentVal_ = snapGainToZero (normToGainDb (norm), e.mods.isShiftDown());
        dragMoved_ = std::abs (dragCurrentVal_ - dragStartVal_) > 0.01f;
        selectTrackFromStrip (tr->id, juce::ModifierKeys::noModifiers);
        return;
    }

    selectTrackFromStrip (tr->id, e.mods);
}

void MixerPanel::mouseDrag (const juce::MouseEvent& e)
{
    if (dragTarget_ == DragTarget::None)
        return;
    const auto p = ctx_.shown();
    if (! p)
        return;
    dragMoved_ = true;

    const float sens = e.mods.isShiftDown() ? 0.25f : 1.0f;
    switch (dragTarget_)
    {
        case DragTarget::MasterFader:
        {
            const auto sp = computeStripParts (masterBounds_, true);
            const float norm = std::clamp (static_cast<float> (sp.faderSlot.getBottom() - e.y)
                                           / static_cast<float> (std::max (1, sp.faderSlot.getHeight())), 0.0f, 1.0f);
            dragCurrentVal_ = snapGainToZero (normToGainDb (norm), e.mods.isShiftDown());
            repaint();
            break;
        }
        case DragTarget::TrackFader:
        {
            const auto sp = computeStripParts (stripBoundsForTrack (dragTrackId_), false);
            const float norm = std::clamp (static_cast<float> (sp.faderSlot.getBottom() - e.y)
                                           / static_cast<float> (std::max (1, sp.faderSlot.getHeight())), 0.0f, 1.0f);
            dragCurrentVal_ = snapGainToZero (normToGainDb (norm), e.mods.isShiftDown());
            repaint();
            break;
        }
        case DragTarget::TrackReverb:
        {
            const float delta = static_cast<float> (dragStartY_ - e.y) * 0.008f * sens;
            dragCurrentVal_ = std::clamp (dragStartVal_ + delta, 0.0f, 1.0f);
            repaint();
            break;
        }
        case DragTarget::TrackPan:
        {
            const float delta = static_cast<float> (dragStartY_ - e.y) * 0.012f * sens;
            float next = std::clamp (dragStartVal_ + delta, -1.0f, 1.0f);
            if (! e.mods.isShiftDown() && std::abs (next) < 0.04f)
                next = 0.0f;
            dragCurrentVal_ = next;
            repaint();
            break;
        }
        case DragTarget::None:
            break;
    }
}

void MixerPanel::mouseUp (const juce::MouseEvent&)
{
    const auto target = dragTarget_;
    const Id tid = dragTrackId_;
    const float startVal = dragStartVal_;
    const float curVal = dragCurrentVal_;
    const bool moved = dragMoved_;
    dragTarget_ = DragTarget::None;

    if (! moved)
    {
        repaint();
        return;
    }

    switch (target)
    {
        case DragTarget::TrackFader:
            if (std::abs (curVal - startVal) > 0.01f)
                commitTrackGain (tid, curVal);
            break;
        case DragTarget::TrackReverb:
            if (std::abs (curVal - startVal) > 0.002f)
                commitTrackReverb (tid, curVal);
            break;
        case DragTarget::TrackPan:
            if (std::abs (curVal - startVal) > 0.002f)
                commitTrackPan (tid, curVal);
            break;
        case DragTarget::MasterFader:
            if (std::abs (curVal - startVal) > 0.01f)
                commitMasterGain (curVal);
            break;
        case DragTarget::None:
            break;
    }
    repaint();
}

void MixerPanel::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto p = ctx_.shown();
    if (! p)
        return;
    const auto pos = e.getPosition();

    if (masterBounds_.contains (pos))
    {
        const auto sp = computeStripParts (masterBounds_, true);
        if (sp.faderArea.contains (pos))
            commitMasterGain (0.0f);
        else if (sp.dbBox.contains (pos))
            beginInlineDbEdit (0, true, sp.dbBox, p->masterGainDb);
        return;
    }

    if (! tracksViewport_.contains (pos))
        return;
    const int idx = (pos.x - tracksViewport_.getX() + scrollX_) / stripWidth();
    if (idx < 0 || idx >= static_cast<int> (p->tracks.size()))
        return;

    const auto& tr = p->tracks[static_cast<std::size_t> (idx)];
    const auto sp = computeStripParts (stripBoundsForTrack (tr->id), false);
    if (sp.faderArea.contains (pos))
        commitTrackGain (tr->id, 0.0f);
    else if (sp.panKnob.contains (pos))
        commitTrackPan (tr->id, 0.0f);
    else if (sp.reverbKnob.contains (pos))
        commitTrackReverb (tr->id, 0.12f);
    else if (sp.dbBox.contains (pos))
        beginInlineDbEdit (tr->id, false, sp.dbBox, tr->mix.gainDb);
}

void MixerPanel::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    const double delta = std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
    if (std::abs (delta) > 1e-6)
        setScrollX (scrollX_ - static_cast<int> (std::llround (delta * 180.0)));
    (void) e;
}

void MixerPanel::emitHint (const juce::String& text)
{
    if (onHint)
        onHint (text);
}

} // namespace bl::ui
