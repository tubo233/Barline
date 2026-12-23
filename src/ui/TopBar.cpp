#include "TopBar.h"
#include "Theme.h"
#include "core/Analysis.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

TopBar::TopBar (AppContext& ctx, TimelineView& timeline)
    : ctx_ (ctx), timeline_ (timeline)
{
    setTitle (juce::String::fromUTF8 ("顶栏"));
    setOpaque (true);

    stopBtn_ = std::make_unique<FlatButton> ("", IconKind::Stop, ButtonStyle::Transport);
    stopBtn_->setTitle (juce::String::fromUTF8 ("停止"));
    stopBtn_->setTooltip (juce::String::fromUTF8 ("停止并保持位置（Home 回到开头）"));
    stopBtn_->setActiveColour (theme::col::textMid);
    stopBtn_->onClickAction = [this] { if (onStop) onStop(); };
    addAndMakeVisible (*stopBtn_);

    playBtn_ = std::make_unique<FlatButton> ("", IconKind::Play, ButtonStyle::Transport);
    playBtn_->setTitle (juce::String::fromUTF8 ("播放 / 停止"));
    playBtn_->setTooltip (juce::String::fromUTF8 ("播放 / 停止（空格）"));
    playBtn_->setActiveColour (theme::col::play, true);
    playBtn_->onClickAction = [this] { if (onTogglePlay) onTogglePlay(); };
    addAndMakeVisible (*playBtn_);

    loopBtn_ = std::make_unique<FlatButton> ("", IconKind::Loop, ButtonStyle::Transport);
    loopBtn_->setTitle (juce::String::fromUTF8 ("循环"));
    loopBtn_->setTooltip (juce::String::fromUTF8 ("循环开关（L）"));
    loopBtn_->setActiveColour (theme::col::accent);
    loopBtn_->onClickAction = [this] { if (onToggleLoop) onToggleLoop(); };
    addAndMakeVisible (*loopBtn_);

    metronomeBtn_ = std::make_unique<FlatButton> ("", IconKind::Metronome, ButtonStyle::Transport);
    metronomeBtn_->setTitle (juce::String::fromUTF8 ("节拍器"));
    metronomeBtn_->setTooltip (juce::String::fromUTF8 ("节拍器开关（K）"));
    metronomeBtn_->setActiveColour (theme::col::accent);
    metronomeBtn_->onClickAction = [this] { if (onToggleMetronome) onToggleMetronome(); };
    addAndMakeVisible (*metronomeBtn_);

    scoreBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("乐谱"), IconKind::Score, ButtonStyle::Subtle);
    scoreBtn_->setTooltip (juce::String::fromUTF8 ("打开 / 收起乐谱面板"));
    scoreBtn_->onClickAction = [this] { if (onToggleScore) onToggleScore(); };
    addAndMakeVisible (*scoreBtn_);

    soundBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("音色"), IconKind::Sound, ButtonStyle::Subtle);
    soundBtn_->setTooltip (juce::String::fromUTF8 ("打开 / 收起音色面板"));
    soundBtn_->onClickAction = [this] { if (onToggleSound) onToggleSound(); };
    addAndMakeVisible (*soundBtn_);

    agentBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("Agent"), IconKind::Agent, ButtonStyle::Agent);
    agentBtn_->setTooltip (juce::String::fromUTF8 ("打开 / 收起 Agent 面板"));
    agentBtn_->onClickAction = [this] { if (onToggleAgent) onToggleAgent(); };
    addAndMakeVisible (*agentBtn_);

    refreshProjectMeta();
}

void TopBar::setPanelStates (bool scoreOpen, bool soundOpen, bool agentOpen)
{
    scoreBtn_->setToggleState (scoreOpen, juce::dontSendNotification);
    soundBtn_->setToggleState (soundOpen, juce::dontSendNotification);
    agentBtn_->setToggleState (agentOpen, juce::dontSendNotification);
}

void TopBar::DigitAtlas::build (float fontHeight, juce::Colour fgCol, juce::Colour bgCol, double pixelScale)
{
    scale = pixelScale;
    height = fontHeight;
    fg = fgCol;
    bg = bgCol;

    const juce::Font font = theme::digits (fontHeight);
    const char chars[13] = { '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', '.', ',' };

    float maxDigitW = 0.0f;
    float maxPunctW = 0.0f;
    for (int i = 0; i < 13; ++i)
    {
        const juce::String s = juce::String::charToString (chars[i]);
        juce::GlyphArrangement ga;
        ga.addLineOfText (font, s, 0.0f, 0.0f);
        const float w = ga.getBoundingBox (0, -1, true).getWidth();
        if (i < 10)
            maxDigitW = std::max (maxDigitW, w);
        else
            maxPunctW = std::max (maxPunctW, w);
    }

    cellW = std::max (6, static_cast<int> (std::ceil (maxDigitW)) + 2);
    punctW = std::max (4, static_cast<int> (std::ceil (maxPunctW)) + 2);
    cellH = std::max (12, static_cast<int> (std::ceil (fontHeight)) + 4);

    for (int i = 0; i < 13; ++i)
    {
        const int lw = i < 10 ? cellW : punctW;
        const int pw = std::max (1, static_cast<int> (std::ceil (lw * pixelScale)));
        const int ph = std::max (1, static_cast<int> (std::ceil (cellH * pixelScale)));
        glyphs[i] = juce::Image (juce::Image::RGB, pw, ph, false);
        juce::Graphics cg (glyphs[i]);
        cg.addTransform (juce::AffineTransform::scale (static_cast<float> (pixelScale)));
        cg.fillAll (bgCol);
        cg.setColour (fgCol);
        cg.setFont (font);
        cg.drawText (juce::String::charToString (chars[i]), 0, 0, lw, cellH, juce::Justification::centred, false);
    }
}

int TopBar::DigitAtlas::measureString (const juce::String& s) const
{
    int w = 0;
    for (int i = 0; i < s.length(); ++i)
    {
        const juce::juce_wchar ch = s[i];
        if (ch >= '0' && ch <= '9')
            w += cellW;
        else if (ch == ':' || ch == '.' || ch == ',')
            w += punctW;
    }
    return w;
}

int TopBar::DigitAtlas::drawString (juce::Graphics& g, const juce::String& s, int x, int y, bool rightAlign, int boxW) const
{
    const int totalW = measureString (s);
    int cx = rightAlign ? (x + boxW - totalW) : x;
    for (int i = 0; i < s.length(); ++i)
    {
        const juce::juce_wchar ch = s[i];
        int idx = -1;
        if (ch >= '0' && ch <= '9') idx = static_cast<int> (ch - '0');
        else if (ch == ':') idx = 10;
        else if (ch == '.') idx = 11;
        else if (ch == ',') idx = 12;
        if (idx < 0 || ! glyphs[idx].isValid())
            continue;
        const int lw = idx < 10 ? cellW : punctW;
        if (std::abs (scale - 1.0) < 0.01)
            g.drawImageAt (glyphs[idx], cx, y);
        else
            g.drawImage (glyphs[idx], cx, y, lw, cellH, 0, 0, glyphs[idx].getWidth(), glyphs[idx].getHeight());
        cx += lw;
    }
    return totalW;
}

void TopBar::setFallbackTitle (const juce::String& title)
{
    fallbackTitle_ = title;
}

void TopBar::refreshProjectMeta()
{
    const auto p = ctx_.shown();
    if (! p)
    {
        titleText_ = fallbackTitle_.isNotEmpty() ? fallbackTitle_ : juce::String::fromUTF8 ("未命名工程");
        authorText_.clear();
        keyText_.clear();
        totalTracks_ = 0;
        totalNotes_ = 0;
        totalNotesStr_ = "0";
        lastPosTick_ = -1;
        repaint();
        return;
    }

    titleText_ = p->title.empty()
        ? (fallbackTitle_.isNotEmpty() ? fallbackTitle_ : juce::String::fromUTF8 ("未命名工程"))
        : juce::String::fromUTF8 (p->title.c_str());

    if (! p->arranger.empty())
        authorText_ = juce::String::fromUTF8 ("编曲 · ") + juce::String::fromUTF8 (p->arranger.c_str());
    else if (! p->composer.empty())
        authorText_ = juce::String::fromUTF8 ("作曲 · ") + juce::String::fromUTF8 (p->composer.c_str());
    else if (! p->subtitle.empty())
        authorText_ = juce::String::fromUTF8 (p->subtitle.c_str());
    else
        authorText_.clear();

    if (! p->keySigs.empty())
    {
        const auto& k = p->keySigs.front();
        keyText_ = juce::String::fromUTF8 (keyName (k.fifths, k.minor).c_str())
            .replace (" minor", juce::String::fromUTF8 (" 小调"))
            .replace (" major", juce::String::fromUTF8 (" 大调"));
    }
    else if (! p->tracks.empty() && p->endTick() > 0)
    {
        const auto est = estimateKey (*p, 0, std::min<Tick> (p->endTick(), static_cast<Tick> (p->ppq) * 64));
        if (est.confidence > 0.01)
            keyText_ = juce::String::fromUTF8 (keyName (est.fifths, est.minor).c_str())
                .replace (" minor", juce::String::fromUTF8 (" 小调"))
                .replace (" major", juce::String::fromUTF8 (" 大调"));
        else
            keyText_.clear();
    }
    else
    {
        keyText_.clear();
    }

    totalTracks_ = static_cast<int> (p->tracks.size());
    totalNotes_ = p->noteCount();
    totalNotesStr_ = theme::formatCount (totalNotes_);
    lastPosTick_ = -1;
    staticDirty_ = true;
    updateFrame (ctx_.playback.positionTicks(), true);
}

void TopBar::updateFrame (double playheadTick, bool forceRepaint)
{
    const auto p = ctx_.shown();
    bool dirty = forceRepaint;

    const bool playing = ctx_.playback.playing();
    const bool looping = ctx_.playback.loop().has_value();
    const bool metro = ctx_.playback.metronome();
    if (playing != lastPlaying_ || looping != lastLoop_ || metro != lastMetro_)
    {
        lastPlaying_ = playing;
        lastLoop_ = looping;
        lastMetro_ = metro;
        playBtn_->setToggleState (playing, juce::dontSendNotification);
        loopBtn_->setToggleState (looping, juce::dontSendNotification);
        metronomeBtn_->setToggleState (metro, juce::dontSendNotification);
        dirty = true;
    }

    if (p)
    {
        const Tick posTick = std::max<Tick> (0, std::llround (playheadTick)); // the engine counts samples: 58.9999 is bar 59
        if (forceRepaint || posTick != lastPosTick_)
        {
            lastPosTick_ = posTick;
            const TimeMap& tm = timeline_.timeMapFor (*p);
            const double sec = tm.tickToSeconds (std::max (0.0, playheadTick));
            const auto newTime = theme::formatTime (sec);
            if (newTime != timeText_)
            {
                timeText_ = newTime;
                dirty = true;
            }

            const auto bb = tm.toBarBeat (posTick);
            const int beatInt = static_cast<int> (std::floor (bb.beat));
            const double beatFrac = bb.beat - static_cast<double> (beatInt);
            const int sixteenth = std::clamp (static_cast<int> (std::floor (beatFrac * 4.0)) + 1, 1, 4);
            const auto newBar = theme::formatBarBeat (bb.bar, beatInt, sixteenth);
            if (newBar != barText_)
            {
                barText_ = newBar;
                dirty = true;
            }

            char bpmBuf[32] {};
            std::snprintf (bpmBuf, sizeof (bpmBuf), "%d BPM", static_cast<int> (std::llround (tm.bpmAt (posTick))));
            const juce::String newBpm (bpmBuf);
            if (newBpm != bpmText_)
            {
                bpmText_ = newBpm;
                staticDirty_ = true;
                dirty = true;
            }

            const auto sig = tm.timeSigAt (posTick);
            const auto newSig = juce::String (sig.num) + "/" + juce::String (sig.den);
            if (newSig != sigText_)
            {
                sigText_ = newSig;
                staticDirty_ = true;
                dirty = true;
            }

            const std::size_t played = timeline_.playedNotesCount (*p, posTick);
            if (played != playedNotes_ || forceRepaint)
            {
                playedNotes_ = played;
                playedNotesStr_ = theme::formatCount (playedNotes_);
                dirty = true;
            }

            int sounding = 0;
            if (playing)
            {
                bool anySolo = false;
                for (const auto& t : p->tracks)
                    if (t->mix.solo)
                        anySolo = true;
                for (const auto& t : p->tracks)
                {
                    if (t->mix.mute || (anySolo && ! t->mix.solo))
                        continue;
                    if (timeline_.noteIndexFor (*p, t).isSoundingAt (posTick))
                        ++sounding;
                }
            }
            if (sounding != soundingTracks_)
            {
                soundingTracks_ = sounding;
                dirty = true;
            }
        }
    }

    const auto master = ctx_.playback.readMaster();
    const float targetL = std::clamp (master.left, 0.0f, 1.25f);
    const float targetR = std::clamp (master.right, 0.0f, 1.25f);
    const float nextL = targetL >= masterL_ ? targetL : (masterL_ * 0.84f);
    const float nextR = targetR >= masterR_ ? targetR : (masterR_ * 0.84f);
    const float nextPeakL = targetL >= masterPeakL_ ? targetL : std::max (0.0f, masterPeakL_ - 0.015f);
    const float nextPeakR = targetR >= masterPeakR_ ? targetR : std::max (0.0f, masterPeakR_ - 0.015f);
    if (std::abs (nextL - masterL_) > 0.004f || std::abs (nextR - masterR_) > 0.004f
        || std::abs (nextPeakL - masterPeakL_) > 0.006f || std::abs (nextPeakR - masterPeakR_) > 0.006f)
    {
        masterL_ = nextL < 0.004f ? 0.0f : nextL;
        masterR_ = nextR < 0.004f ? 0.0f : nextR;
        masterPeakL_ = nextPeakL < 0.006f ? 0.0f : nextPeakL;
        masterPeakR_ = nextPeakR < 0.006f ? 0.0f : nextPeakR;
        dirty = true;
    }

    if (dirty)
        repaint();
}

void TopBar::layoutControls()
{
    const int w = getWidth();
    const int h = getHeight();
    showStats_ = w >= 1220;
    showAuthor_ = w >= 940;

    // Right-aligned panel toggles.
    int rightX = w - 12;
    const int btnH = 26;
    const int btnY = (h - btnH) / 2;

    agentBtn_->setBounds (rightX - 72, btnY, 72, btnH);
    rightX -= 78;
    soundBtn_->setBounds (rightX - 66, btnY, 66, btnH);
    rightX -= 72;
    scoreBtn_->setBounds (rightX - 66, btnY, 66, btnH);
    rightX -= 82;

    // Master meter sits left of the panel toggles when space permits.
    if (w >= 860)
    {
        const int mw = std::min (190, std::max (110, rightX - 680));
        meterBounds_ = juce::Rectangle<int> (rightX - mw, 0, mw, h);
        rightX -= mw + 22;
    }
    else
    {
        meterBounds_ = {};
    }

    // Left-aligned song title.
    const int titleW = w >= 1360 ? 226 : (w >= 1120 ? 180 : 140);
    titleBounds_ = juce::Rectangle<int> (16, 0, titleW, h);
    int x = titleBounds_.getRight() + 14;

    // Transport buttons.
    const int tBtn = 28;
    const int tY = (h - tBtn) / 2;
    stopBtn_->setBounds (x, tY, tBtn, tBtn);
    x += tBtn + 4;
    playBtn_->setBounds (x, tY, tBtn, tBtn);
    x += tBtn + 4;
    loopBtn_->setBounds (x, tY, tBtn, tBtn);
    x += tBtn + 4;
    metronomeBtn_->setBounds (x, tY, tBtn, tBtn);
    x += tBtn + 14;

    // Sunken time / bar display well.
    const int wellW = w >= 1100 ? 278 : 226;
    const int wellH = 40;
    displayBounds_ = juce::Rectangle<int> (x, (h - wellH) / 2, wellW, wellH);
    x += wellW + 20;

    // Tempo / time signature / key.
    tempoBounds_ = juce::Rectangle<int> (x, 0, 126, h);
    x += 136;

    // Stats (hidden first on narrow windows).
    if (showStats_ && x + 290 <= rightX)
    {
        statsTracksBounds_ = juce::Rectangle<int> (x, 0, 118, h);
        x += 134;
        statsNotesBounds_ = juce::Rectangle<int> (x, 0, 178, h);
    }
    else
    {
        showStats_ = false;
        statsTracksBounds_ = {};
        statsNotesBounds_ = {};
    }
}

void TopBar::resized()
{
    layoutControls();
    staticDirty_ = true;
}

void TopBar::drawMeterBar (juce::Graphics& g, juce::Rectangle<float> bounds, float level) const
{
    g.setColour (theme::col::meterBg);
    g.fillRect (bounds);

    const float norm = std::clamp (level / 1.05f, 0.0f, 1.0f);
    if (norm <= 0.002f)
        return;

    const int fillW = std::clamp (static_cast<int> (std::llround (bounds.getWidth() * norm)), 1, static_cast<int> (bounds.getWidth()));
    if (meterStrip_.isValid())
    {
        g.drawImage (meterStrip_, static_cast<int> (bounds.getX()), static_cast<int> (bounds.getY()),
                     fillW, static_cast<int> (bounds.getHeight()),
                     0, 0, std::min (fillW, meterStrip_.getWidth()), meterStrip_.getHeight());
    }

    if (level > 1.0f)
    {
        g.setColour (theme::col::meterClip);
        g.fillRect (bounds.getRight() - 4.0f, bounds.getY(), 4.0f, bounds.getHeight());
    }
}

void TopBar::paint (juce::Graphics& g)
{
    const double scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int pw = std::max (1, static_cast<int> (std::ceil (getWidth() * scale)));
    const int ph = std::max (1, static_cast<int> (std::ceil (getHeight() * scale)));

    if (staticDirty_ || ! staticCache_.isValid() || staticCache_.getWidth() != pw || staticCache_.getHeight() != ph
        || std::abs (cachedScale_ - scale) > 0.01)
    {
        if (staticCache_.getWidth() != pw || staticCache_.getHeight() != ph)
            staticCache_ = juce::Image (juce::Image::RGB, pw, ph, false);
        cachedScale_ = scale;
        staticDirty_ = false;

        juce::Graphics sg (staticCache_);
        sg.addTransform (juce::AffineTransform::scale (static_cast<float> (scale)));
        const float px = theme::pixelThickness (scale);
        sg.fillAll (theme::col::bar);
        sg.setColour (theme::col::line);
        sg.fillRect (0.0f, static_cast<float> (getHeight()) - px, static_cast<float> (getWidth()), px);

        sg.setColour (theme::col::text);
        sg.setFont (theme::ui (15.5f, true));
        if (showAuthor_ && authorText_.isNotEmpty())
        {
            sg.drawText (titleText_, titleBounds_.getX(), 11, titleBounds_.getWidth(), 22,
                         juce::Justification::centredLeft, true);
            sg.setColour (theme::col::textDim);
            sg.setFont (theme::ui (11.5f));
            sg.drawText (authorText_, titleBounds_.getX(), 33, titleBounds_.getWidth(), 16,
                         juce::Justification::centredLeft, true);
        }
        else
        {
            sg.drawText (titleText_, titleBounds_.getX(), 0, titleBounds_.getWidth(), getHeight(),
                         juce::Justification::centredLeft, true);
        }

        const auto well = displayBounds_.toFloat();
        sg.setColour (theme::col::well);
        sg.fillRoundedRectangle (well, 4.0f);
        sg.setColour (theme::col::wellBorder);
        sg.drawRoundedRectangle (well.reduced (0.5f), 4.0f, 1.0f);

        sg.setColour (theme::col::textMid);
        sg.setFont (theme::digits (15.5f));
        sg.drawText (bpmText_, tempoBounds_.getX(), 12, tempoBounds_.getWidth(), 20,
                     juce::Justification::centredLeft, false);
        sg.setColour (theme::col::textDim);
        sg.setFont (theme::ui (11.5f));
        const juce::String sub = keyText_.isNotEmpty()
            ? (sigText_ + juce::String::fromUTF8 (" · ") + keyText_)
            : sigText_;
        sg.drawText (sub, tempoBounds_.getX(), 33, tempoBounds_.getWidth(), 16,
                     juce::Justification::centredLeft, true);

        if (showStats_)
        {
            sg.setColour (theme::col::lineSoft);
            sg.fillRect (theme::snapEdge (statsTracksBounds_.getX() - 10, scale), 12.0f, px, 34.0f);
            sg.fillRect (theme::snapEdge (statsNotesBounds_.getX() - 10, scale), 12.0f, px, 34.0f);
            sg.setColour (theme::col::textDim);
            sg.setFont (theme::ui (10.5f));
            sg.drawText (juce::String::fromUTF8 ("发声音轨"), statsTracksBounds_.getX(), 9, 100, 14,
                         juce::Justification::centredLeft, false);
            sg.drawText (juce::String::fromUTF8 ("已奏音符"), statsNotesBounds_.getX(), 9, 100, 14,
                         juce::Justification::centredLeft, false);
        }

        if (! meterBounds_.isEmpty())
        {
            sg.setColour (theme::col::textDim);
            sg.setFont (theme::ui (10.5f));
            sg.drawText (juce::String::fromUTF8 ("总线电平"), meterBounds_.getX(), 10, meterBounds_.getWidth(), 14,
                         juce::Justification::centredLeft, false);

            const int mw = std::max (1, meterBounds_.getWidth());
            meterStrip_ = juce::Image (juce::Image::RGB, mw, 5, false);
            juce::Graphics mg (meterStrip_);
            juce::ColourGradient grad (theme::col::meterLow, 0.0f, 0.0f,
                                       theme::col::meterHigh, static_cast<float> (mw) * 0.85f, 0.0f, false);
            grad.addColour (0.92, theme::col::meterClip);
            mg.setGradientFill (grad);
            mg.fillAll();
        }

        // Pre-render Bahnschrift digit sprites so playback never invokes font shaping per frame.
        timeAtlas_.build (25.0f, theme::col::text, theme::col::well, scale);
        barAtlas_.build (18.5f, theme::col::accent, theme::col::well, scale);
        statAtlas_.build (22.0f, theme::col::text, theme::col::bar, scale);

        if (showStats_)
        {
            const int trackSlashX = statsTracksBounds_.getX() + statAtlas_.cellW * 2 + 6;
            sg.setColour (theme::col::textDim);
            sg.setFont (theme::digits (13.0f));
            sg.drawText ("/ " + juce::String (totalTracks_), trackSlashX, 22, 60, 23, juce::Justification::bottomLeft, false);
            const int fixedNotesW = statAtlas_.measureString (totalNotesStr_);
            const int slashX = statsNotesBounds_.getX() + fixedNotesW + 5;
            sg.drawText ("/ " + totalNotesStr_, slashX, 22, std::max (40, statsNotesBounds_.getRight() - slashX), 23,
                         juce::Justification::bottomLeft, false);
        }
    }

    g.drawImageAt (staticCache_, 0, 0);

    // Opaque tabular digit sprite blits (zero font shaping, zero horizontal jitter).
    const int timeY = displayBounds_.getY() + (displayBounds_.getHeight() - timeAtlas_.cellH) / 2;
    timeAtlas_.drawString (g, timeText_, displayBounds_.getX() + 12, timeY, false, 0);

    const int barY = displayBounds_.getY() + (displayBounds_.getHeight() - barAtlas_.cellH) / 2;
    barAtlas_.drawString (g, barText_, displayBounds_.getX(), barY, true, displayBounds_.getWidth() - 12);

    if (showStats_)
    {
        const int statY = 48 - statAtlas_.cellH;
        statAtlas_.drawString (g, juce::String (soundingTracks_), statsTracksBounds_.getX(), statY, true, statAtlas_.cellW * 2);
        const int fixedNotesW = statAtlas_.measureString (totalNotesStr_);
        statAtlas_.drawString (g, playedNotesStr_, statsNotesBounds_.getX(), statY, true, fixedNotesW);
    }

    if (! meterBounds_.isEmpty())
    {
        const auto mL = juce::Rectangle<float> (static_cast<float> (meterBounds_.getX()), 28.0f,
                                                static_cast<float> (meterBounds_.getWidth()), 5.0f);
        const auto mR = juce::Rectangle<float> (static_cast<float> (meterBounds_.getX()), 36.0f,
                                                static_cast<float> (meterBounds_.getWidth()), 5.0f);
        drawMeterBar (g, mL, masterL_);
        drawMeterBar (g, mR, masterR_);

        if (masterPeakL_ > 0.02f)
        {
            const float pxPos = mL.getX() + mL.getWidth() * std::clamp (masterPeakL_ / 1.05f, 0.0f, 1.0f);
            g.setColour (masterPeakL_ > 1.0f ? theme::col::meterClip : theme::col::text);
            g.fillRect (pxPos - 1.0f, mL.getY(), 1.5f, mL.getHeight());
        }
        if (masterPeakR_ > 0.02f)
        {
            const float pxPos = mR.getX() + mR.getWidth() * std::clamp (masterPeakR_ / 1.05f, 0.0f, 1.0f);
            g.setColour (masterPeakR_ > 1.0f ? theme::col::meterClip : theme::col::text);
            g.fillRect (pxPos - 1.0f, mR.getY(), 1.5f, mR.getHeight());
        }
    }
}

} // namespace bl::ui
