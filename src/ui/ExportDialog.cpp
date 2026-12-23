#include "ExportDialog.h"
#include "app/Services.h"
#include "Theme.h"
#include "UiHelpers.h"
#include "core/Paths.h"
#include "core/TimeMap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bl::ui
{

namespace
{

std::filesystem::path defaultExportPath (const AppContext& ctx, const std::string& ext)
{
    std::string base = "Barline_Export";
    if (const auto p = ctx.shown(); p && ! p->title.empty())
        base = p->title;
    else if (! ctx.currentFile.empty())
        base = toUtf8 (ctx.currentFile.stem());

    const auto legal = juce::File::createLegalFileName (utf8 (base)).toStdString();
    const juce::File docs = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
    if (! ctx.currentFile.empty() && ! ctx.currentFile.parent_path().empty())
        return ctx.currentFile.parent_path() / fromUtf8 (legal + ext);
    return fromUtf8 (docs.getFullPathName().toStdString()) / fromUtf8 (legal + ext);
}

std::string replaceExt (const std::string& pathUtf8, const std::string& newExt)
{
    auto p = fromUtf8 (pathUtf8);
    if (p.empty())
        return pathUtf8;
    p.replace_extension (fromUtf8 (newExt));
    return toUtf8 (p);
}

double round1 (double v)
{
    return std::round (v * 10.0) / 10.0;
}

} // namespace

// ---------------------------------------------------------------- ExportAudioDialog
ExportAudioDialog::ExportAudioDialog (AppContext& ctx) : ctx_ (ctx)
{
    setVisible (false);
    setWantsKeyboardFocus (true);
    setTitle (utf8 ("导出音频"));

    pathEdit_ = std::make_unique<juce::TextEditor>();
    pathEdit_->onTextChange = [this] { forgetOverwrite(); };
    pathEdit_->setFont (theme::ui (12.0f));
    addAndMakeVisible (*pathEdit_);

    browseBtn_ = std::make_unique<FlatButton> (utf8 ("浏览…"), IconKind::None, ButtonStyle::Solid);
    browseBtn_->onClickAction = [this] { choosePath(); };
    addAndMakeVisible (*browseBtn_);

    formatBox_ = std::make_unique<juce::ComboBox>();
    formatBox_->addItem (utf8 ("WAV（24 位）"), 1);
    formatBox_->addItem (utf8 ("WAV（32 位浮点）"), 2);
    formatBox_->addItem (utf8 ("FLAC（24 位无损）"), 3);
    formatBox_->addItem (utf8 ("MP3（320 kbps）"), 4);
    formatBox_->setSelectedId (1, juce::dontSendNotification);
    formatBox_->onChange = [this] { syncExtension(); };
    addAndMakeVisible (*formatBox_);

    rateBox_ = std::make_unique<juce::ComboBox>();
    rateBox_->addItem ("44100 Hz", 1);
    rateBox_->addItem ("48000 Hz", 2);
    rateBox_->addItem ("96000 Hz", 3);
    rateBox_->setSelectedId (2, juce::dontSendNotification);
    addAndMakeVisible (*rateBox_);

    rangeToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("指定小节范围"));
    rangeToggle_->onClick = [this]
    {
        const bool on = rangeToggle_->getToggleState();
        fromBarEdit_->setEnabled (on);
        toBarEdit_->setEnabled (on);
    };
    addAndMakeVisible (*rangeToggle_);

    fromBarEdit_ = std::make_unique<juce::TextEditor>();
    fromBarEdit_->setFont (theme::digits (12.0f));
    fromBarEdit_->setJustification (juce::Justification::centred);
    fromBarEdit_->setInputRestrictions (5, "0123456789");
    fromBarEdit_->setText ("1", false);
    fromBarEdit_->setEnabled (false);
    addAndMakeVisible (*fromBarEdit_);

    toBarEdit_ = std::make_unique<juce::TextEditor>();
    toBarEdit_->setFont (theme::digits (12.0f));
    toBarEdit_->setJustification (juce::Justification::centred);
    toBarEdit_->setInputRestrictions (5, "0123456789");
    toBarEdit_->setText ("16", false);
    toBarEdit_->setEnabled (false);
    addAndMakeVisible (*toBarEdit_);

    stemsToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("同时导出分轨（每轨一个文件）"));
    stemsToggle_->onClick = [this] { forgetOverwrite(); };
    addAndMakeVisible (*stemsToggle_);

    normToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("响度归一（真峰值 dBTP）"));
    normToggle_->onClick = [this] { normDbEdit_->setEnabled (normToggle_->getToggleState()); };
    addAndMakeVisible (*normToggle_);

    normDbEdit_ = std::make_unique<juce::TextEditor>();
    normDbEdit_->setFont (theme::digits (12.0f));
    normDbEdit_->setJustification (juce::Justification::centred);
    normDbEdit_->setText ("-1.0", false);
    normDbEdit_->setEnabled (false);
    addAndMakeVisible (*normDbEdit_);

    openFolderBtn_ = std::make_unique<FlatButton> (utf8 ("打开所在文件夹"), IconKind::Folder, ButtonStyle::Solid);
    openFolderBtn_->onClickAction = [this]
    {
        if (! lastOutput_.empty())
            openPathInExplorer (lastOutput_);
    };
    addChildComponent (*openFolderBtn_);

    actionBtn_ = std::make_unique<FlatButton> (utf8 ("开始导出"), IconKind::None, ButtonStyle::Accent);
    actionBtn_->onClickAction = [this]
    {
        if (state_ == State::Running)
            cancelExport();
        else
            startExport();
    };
    addAndMakeVisible (*actionBtn_);

    closeBtn_ = std::make_unique<FlatButton> (utf8 ("关闭"), IconKind::None, ButtonStyle::Solid);
    closeBtn_->onClickAction = [this] { dismiss(); };
    addAndMakeVisible (*closeBtn_);
}

ExportAudioDialog::~ExportAudioDialog()
{
    stopTimer();
    alive_->store (false);
    if (cancelFlag_)
        cancelFlag_->store (true);
    worker_.removeAllJobs (true, 10000);
}

void ExportAudioDialog::open()
{
    state_ = State::Ready;
    progress_.store (0.0);
    summaryText_.clear();
    warningsText_.clear();
    errorText_.clear();
    lastOutput_.clear();
    openFolderBtn_->setVisible (false);
    actionBtn_->setButtonText (utf8 ("开始导出"));
    actionBtn_->setStyle (ButtonStyle::Accent);
    actionBtn_->setEnabled (ctx_.app != nullptr);

    if (const auto p = ctx_.shown())
    {
        const TimeMap tm (*p);
        const int lastBar = std::max (1, tm.barAt (std::max<Tick> (0, p->endTick() - 1)));
        toBarEdit_->setText (juce::String (lastBar), false);
    }

    const std::string ext = formatBox_->getSelectedId() == 3 ? ".flac"
        : (formatBox_->getSelectedId() == 4 ? ".mp3" : ".wav");
    pathEdit_->setText (utf8 (toUtf8 (defaultExportPath (ctx_, ext))), false);

    open_ = true;
    setVisible (true);
    toFront (true);
    layoutCard();
    repaint();
}

void ExportAudioDialog::dismiss()
{
    forgetOverwrite();
    if (state_ == State::Running)
        cancelExport();
    stopTimer();
    open_ = false;
    chooser_.reset();
    setVisible (false);
}

void ExportAudioDialog::syncExtension()
{
    forgetOverwrite();
    const std::string ext = formatBox_->getSelectedId() == 3 ? ".flac"
        : (formatBox_->getSelectedId() == 4 ? ".mp3" : ".wav");
    const auto cur = pathEdit_->getText().trim().toStdString();
    if (! cur.empty())
        pathEdit_->setText (utf8 (replaceExt (cur, ext)), false);
}

void ExportAudioDialog::choosePath()
{
    const std::string ext = formatBox_->getSelectedId() == 3 ? "*.flac"
        : (formatBox_->getSelectedId() == 4 ? "*.mp3" : "*.wav");
    chooser_ = std::make_unique<juce::FileChooser> (
        utf8 ("选择导出音频位置"), juce::File (pathEdit_->getText().trim()), utf8 (ext));
    chooser_->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                           [this] (const juce::FileChooser& fc)
                           {
                               const auto f = fc.getResult();
                               if (f != juce::File())
                               {
                                   pathEdit_->setText (f.getFullPathName(), false);
                                   syncExtension();
                               }
                           });
}

void ExportAudioDialog::cancelExport()
{
    if (cancelFlag_)
        cancelFlag_->store (true);
    actionBtn_->setEnabled (false);
    errorText_ = utf8 ("正在取消…");
    repaint();
}

void ExportAudioDialog::timerCallback()
{
    if (state_ == State::Running)
        repaint();
}

// Existing files are replaced only after a second click that says so.
bool ExportAudioDialog::confirmOverwrite (const Project& project, const std::filesystem::path& target, bool extras)
{
    const auto existing = existingOutputs (project, target, extras);
    if (existing.empty() || overwriteAgreed_ == target)
    {
        forgetOverwrite();
        return true;
    }
    forgetOverwrite();
    overwriteAgreed_ = target;
    errorText_ = existing.size() == 1 ? utf8 ("已有同名文件：") + utf8 (toUtf8 (existing.front().filename()))
                                      : utf8 ("已有 ") + juce::String (static_cast<int> (existing.size())) + utf8 (" 个同名文件");
    summaryText_.clear();
    state_ = State::Failed;
    actionBtn_->setButtonText (utf8 ("覆盖并导出"));
    actionBtn_->setStyle (ButtonStyle::Danger);
    repaint();
    return false;
}

void ExportAudioDialog::forgetOverwrite()
{
    if (overwriteAgreed_.empty())
        return;
    overwriteAgreed_.clear();
    errorText_.clear();
    state_ = State::Ready;
    actionBtn_->setButtonText (utf8 ("开始导出"));
    actionBtn_->setStyle (ButtonStyle::Accent);
    repaint();
}

void ExportAudioDialog::startExport()
{
    if (ctx_.app == nullptr)
    {
        errorText_ = utf8 ("当前环境未加载音色库，无法渲染音频");
        repaint();
        return;
    }

    const auto proj = ctx_.shown();
    if (! proj || proj->tracks.empty())
    {
        errorText_ = utf8 ("当前工程没有可导出的轨道");
        repaint();
        return;
    }

    const auto pathStr = pathEdit_->getText().trim().toStdString();
    if (pathStr.empty())
    {
        errorText_ = utf8 ("请先指定导出文件路径");
        repaint();
        return;
    }

    const int fmtId = formatBox_->getSelectedId();
    const AudioFormat fmt = fmtId == 2 ? AudioFormat::Wav32Float
        : (fmtId == 3 ? AudioFormat::Flac24 : (fmtId == 4 ? AudioFormat::Mp3_320 : AudioFormat::Wav24));
    const std::string ext = fmtId == 3 ? ".flac" : (fmtId == 4 ? ".mp3" : ".wav");
    auto outPath = fromUtf8 (pathStr);
    if (outPath.extension().empty())
        outPath += fromUtf8 (ext);

    if (! confirmOverwrite (*proj, outPath, stemsToggle_->getToggleState()))
        return;

    RenderOptions opt;
    const int rateId = rateBox_->getSelectedId();
    opt.sampleRate = rateId == 1 ? 44100.0 : (rateId == 3 ? 96000.0 : 48000.0);
    opt.stems = stemsToggle_->getToggleState();

    if (rangeToggle_->getToggleState())
    {
        const TimeMap tm (*proj);
        const int fb = std::max (1, fromBarEdit_->getText().getIntValue());
        const int tb = std::max (fb, toBarEdit_->getText().getIntValue());
        opt.from = tm.barStart (fb);
        opt.to = tm.barStart (tb + 1);
    }

    double normalizeDb = std::nan ("");
    if (normToggle_->getToggleState())
        normalizeDb = std::clamp (normDbEdit_->getText().getDoubleValue(), -24.0, 0.0);

    state_ = State::Running;
    progress_.store (0.0);
    summaryText_.clear();
    warningsText_.clear();
    errorText_.clear();
    openFolderBtn_->setVisible (false);
    actionBtn_->setButtonText (utf8 ("取消"));
    actionBtn_->setStyle (ButtonStyle::Danger);
    actionBtn_->setEnabled (true);
    closeBtn_->setEnabled (false);
    startTimer (80);
    repaint();

    cancelFlag_ = std::make_shared<std::atomic<bool>> (false);
    auto cancel = cancelFlag_;
    auto alive = alive_;
    auto* services = ctx_.app;
    const juce::Component::SafePointer<ExportAudioDialog> safe (this);

    worker_.addJob ([safe, alive, cancel, services, proj, opt, outPath, fmt, ext, normalizeDb]
    {
        State finalState = State::Done;
        juce::String summary;
        juce::String warnings;
        juce::String error;
        int writtenCount = 0;

        try
        {
            std::error_code ec;
            if (! outPath.parent_path().empty())
                std::filesystem::create_directories (outPath.parent_path(), ec);

            const auto res = renderProject (*proj, services->bank(), opt, [safe, cancel] (double p)
            {
                if (cancel->load())
                    return false;
                if (safe != nullptr)
                    safe->progress_.store (std::clamp (p * 0.90, 0.0, 0.90));
                return true;
            });
            if (cancel->load())
            {
                finalState = State::Cancelled;
            }
            else
            {
                writeAudio (res.mix, outPath, fmt, normalizeDb);
                ++writtenCount;
                for (const auto& [id, audio] : res.stems)
                {
                    if (cancel->load())
                    {
                        finalState = State::Cancelled;
                        break;
                    }
                    if (const auto tr = proj->findTrack (id))
                    {
                        writeAudio (audio, stemPath (*proj, tr->id, outPath), fmt, std::nan (""));
                        ++writtenCount;
                    }
                }

                if (finalState == State::Done)
                {
                    const auto loud = measureLoudness (res.mix);
                    const double secs = res.mix.sampleRate > 0.0
                        ? static_cast<double> (res.mix.left.size()) / res.mix.sampleRate : 0.0;
                    summary = utf8 ("已完成（") + juce::String (writtenCount) + utf8 (" 个文件）\n")
                        + utf8 ("时长：") + juce::String (round1 (secs), 1) + utf8 (" 秒  ·  响度：")
                        + juce::String (round1 (loud.integratedLufs), 1) + utf8 (" LUFS  ·  真峰值：")
                        + juce::String (round1 (loud.truePeakDb), 1) + utf8 (" dBTP");

                    std::vector<std::string> wlist = res.warnings;
                    if (loud.truePeakDb > -0.1 && std::isnan (normalizeDb))
                        wlist.push_back ("真峰值超过 -0.1 dBTP，可能存在削波。");
                    for (std::size_t i = 0; i < wlist.size(); ++i)
                    {
                        if (i > 0)
                            warnings += "\n";
                        warnings += utf8 ("警告：") + utf8 (wlist[i]);
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            if (cancel->load())
                finalState = State::Cancelled;
            else
            {
                finalState = State::Failed;
                error = utf8 (e.what());
            }
        }

        if (! alive->load())
            return;

        juce::MessageManager::callAsync ([safe, finalState, outPath, summary, warnings, error]
        {
            if (safe == nullptr)
                return;
            safe->stopTimer();
            safe->state_ = finalState;
            safe->progress_.store (finalState == State::Done ? 1.0 : 0.0);
            safe->lastOutput_ = outPath;
            safe->summaryText_ = summary;
            safe->warningsText_ = warnings;
            safe->errorText_ = (finalState == State::Cancelled) ? utf8 ("已取消导出") : error;
            safe->actionBtn_->setButtonText (utf8 ("开始导出"));
            safe->actionBtn_->setStyle (ButtonStyle::Accent);
            safe->actionBtn_->setEnabled (true);
            safe->closeBtn_->setEnabled (true);
            safe->openFolderBtn_->setVisible (finalState == State::Done);
            safe->repaint();
            if (finalState == State::Done && safe->onNotify)
                safe->onNotify (utf8 ("音频导出完成"), false);
        });
    });
}

void ExportAudioDialog::layoutCard()
{
    const int cw = std::clamp (getWidth() - 80, 480, 560);
    const int ch = 430;
    cardBounds_ = { (getWidth() - cw) / 2, (getHeight() - ch) / 2, cw, ch };

    const int x = cardBounds_.getX() + 20;
    const int w = cardBounds_.getWidth() - 40;
    int y = cardBounds_.getY() + 70;

    pathEdit_->setBounds (x, y, w - 76, 26);
    browseBtn_->setBounds (x + w - 68, y, 68, 26);
    y += 50;

    const int halfW = (w - 14) / 2;
    formatBox_->setBounds (x, y, halfW, 26);
    rateBox_->setBounds (x + halfW + 14, y, w - halfW - 14, 26);
    y += 38;

    rangeToggle_->setBounds (x, y, 126, 24);
    fromBarEdit_->setBounds (x + 132, y, 52, 24);
    toBarEdit_->setBounds (x + 202, y, 52, 24);
    y += 32;

    stemsToggle_->setBounds (x, y, w, 24);
    y += 30;

    normToggle_->setBounds (x, y, 174, 24);
    normDbEdit_->setBounds (x + 178, y, 64, 24);

    const int btnY = cardBounds_.getBottom() - 44;
    openFolderBtn_->setBounds (x, btnY, 126, 30);
    closeBtn_->setBounds (cardBounds_.getRight() - 20 - 76, btnY, 76, 30);
    actionBtn_->setBounds (closeBtn_->getX() - 98, btnY, 90, 30);
}

void ExportAudioDialog::resized()
{
    if (open_)
        layoutCard();
}

void ExportAudioDialog::paint (juce::Graphics& g)
{
    if (! open_)
        return;
    g.fillAll (theme::col::overlay);
    const auto card = cardBounds_.toFloat();
    g.setColour (theme::col::shadow);
    g.fillRoundedRectangle (card.translated (0.0f, 4.0f), 8.0f);
    g.setColour (theme::col::panel);
    g.fillRoundedRectangle (card, 8.0f);
    g.setColour (theme::col::line);
    g.drawRoundedRectangle (card, 8.0f, 1.0f);

    const int x = cardBounds_.getX() + 20;
    const int w = cardBounds_.getWidth() - 40;
    g.setColour (theme::col::text);
    g.setFont (theme::ui (15.0f, true));
    g.drawText (utf8 ("导出音频"), x, cardBounds_.getY() + 14, w, 26, juce::Justification::centredLeft, false);

    g.setColour (theme::col::textMid);
    g.setFont (theme::ui (11.5f));
    g.drawText (utf8 ("输出文件"), x, pathEdit_->getY() - 18, w, 16, juce::Justification::centredLeft, false);
    g.drawText (utf8 ("格式"), formatBox_->getX(), formatBox_->getY() - 18, formatBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("采样率"), rateBox_->getX(), rateBox_->getY() - 18, rateBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("–"), fromBarEdit_->getRight(), fromBarEdit_->getY(), 18, 24, juce::Justification::centred, false);

    const int statusY = normToggle_->getBottom() + 18;
    if (state_ == State::Running)
    {
        const double p = progress_.load();
        paintThemedProgress (g, { static_cast<float> (x), static_cast<float> (statusY), static_cast<float> (w), 14.0f },
                             p, theme::col::accent);
        g.setColour (theme::col::textMid);
        g.setFont (theme::ui (11.5f));
        g.drawText (utf8 ("正在渲染并写入文件… ") + juce::String (static_cast<int> (std::llround (p * 100.0))) + "%",
                    x, statusY + 20, w, 20, juce::Justification::centredLeft, false);
    }
    else if (state_ == State::Done)
    {
        const juce::Rectangle<int> box (x, statusY, w, warningsText_.isEmpty() ? 48 : 82);
        g.setColour (theme::col::okBg);
        g.fillRoundedRectangle (box.toFloat(), 4.0f);
        g.setColour (theme::col::okBorder);
        g.drawRoundedRectangle (box.toFloat().reduced (0.5f), 4.0f, 1.0f);
        g.setColour (theme::col::play);
        g.setFont (theme::ui (11.5f));
        g.drawFittedText (summaryText_, box.reduced (10, 6), juce::Justification::topLeft, 3);
        if (warningsText_.isNotEmpty())
        {
            g.setColour (theme::col::warning);
            g.setFont (theme::ui (10.5f));
            g.drawFittedText (warningsText_, box.reduced (10, 6).withTrimmedTop (36), juce::Justification::topLeft, 3);
        }
    }
    else if (errorText_.isNotEmpty())
    {
        g.setColour (state_ == State::Cancelled ? theme::col::warning : theme::col::danger);
        g.setFont (theme::ui (11.5f));
        g.drawFittedText (errorText_, x, statusY, w, 56, juce::Justification::topLeft, 3);
    }
}

void ExportAudioDialog::mouseDown (const juce::MouseEvent&)
{
}

bool ExportAudioDialog::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey && state_ != State::Running)
    {
        dismiss();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- ExportScoreDialog
ExportScoreDialog::ExportScoreDialog (AppContext& ctx) : ctx_ (ctx)
{
    setVisible (false);
    setWantsKeyboardFocus (true);
    setTitle (utf8 ("导出乐谱"));

    pathEdit_ = std::make_unique<juce::TextEditor>();
    pathEdit_->onTextChange = [this] { forgetOverwrite(); };
    pathEdit_->setFont (theme::ui (12.0f));
    addAndMakeVisible (*pathEdit_);

    browseBtn_ = std::make_unique<FlatButton> (utf8 ("浏览…"), IconKind::None, ButtonStyle::Solid);
    browseBtn_->onClickAction = [this] { choosePath(); };
    addAndMakeVisible (*browseBtn_);

    notationBox_ = std::make_unique<juce::ComboBox>();
    notationBox_->addItem (utf8 ("五线谱"), 1);
    notationBox_->addItem (utf8 ("简谱"), 2);
    notationBox_->setSelectedId (1, juce::dontSendNotification);
    notationBox_->onChange = [this]
    {
        syncFormatOptions();
        syncExtension();
    };
    addAndMakeVisible (*notationBox_);

    formatBox_ = std::make_unique<juce::ComboBox>();
    formatBox_->onChange = [this] { syncExtension(); };
    addAndMakeVisible (*formatBox_);

    scopeBox_ = std::make_unique<juce::ComboBox>();
    addAndMakeVisible (*scopeBox_);

    partsToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("同时导出分谱（每条轨单独文件）"));
    partsToggle_->onClick = [this] { forgetOverwrite(); };
    addAndMakeVisible (*partsToggle_);

    rangeToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("指定小节范围"));
    rangeToggle_->onClick = [this]
    {
        const bool on = rangeToggle_->getToggleState();
        fromBarEdit_->setEnabled (on);
        toBarEdit_->setEnabled (on);
    };
    addAndMakeVisible (*rangeToggle_);

    fromBarEdit_ = std::make_unique<juce::TextEditor>();
    fromBarEdit_->setFont (theme::digits (12.0f));
    fromBarEdit_->setJustification (juce::Justification::centred);
    fromBarEdit_->setInputRestrictions (5, "0123456789");
    fromBarEdit_->setText ("1", false);
    fromBarEdit_->setEnabled (false);
    addAndMakeVisible (*fromBarEdit_);

    toBarEdit_ = std::make_unique<juce::TextEditor>();
    toBarEdit_->setFont (theme::digits (12.0f));
    toBarEdit_->setJustification (juce::Justification::centred);
    toBarEdit_->setInputRestrictions (5, "0123456789");
    toBarEdit_->setText ("16", false);
    toBarEdit_->setEnabled (false);
    addAndMakeVisible (*toBarEdit_);

    paperBox_ = std::make_unique<juce::ComboBox>();
    for (int i = 0; i < 5; ++i)
        paperBox_->addItem (paperSizeLabel (i), i + 1);
    paperBox_->setSelectedId (1, juce::dontSendNotification);
    addAndMakeVisible (*paperBox_);

    fixedDoToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("简谱固定调（1 永远为 C）"));
    addAndMakeVisible (*fixedDoToggle_);

    hideEmptyToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("隐藏空行"));
    addAndMakeVisible (*hideEmptyToggle_);

    chordsToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("标注和弦标记"));
    addAndMakeVisible (*chordsToggle_);

    openFolderBtn_ = std::make_unique<FlatButton> (utf8 ("打开所在文件夹"), IconKind::Folder, ButtonStyle::Solid);
    openFolderBtn_->onClickAction = [this]
    {
        if (! lastOutput_.empty())
            openPathInExplorer (lastOutput_);
    };
    addChildComponent (*openFolderBtn_);

    exportBtn_ = std::make_unique<FlatButton> (utf8 ("导出"), IconKind::None, ButtonStyle::Accent);
    exportBtn_->onClickAction = [this] { startExport(); };
    addAndMakeVisible (*exportBtn_);

    closeBtn_ = std::make_unique<FlatButton> (utf8 ("关闭"), IconKind::None, ButtonStyle::Solid);
    closeBtn_->onClickAction = [this] { dismiss(); };
    addAndMakeVisible (*closeBtn_);

    syncFormatOptions();
}

ExportScoreDialog::~ExportScoreDialog()
{
    alive_->store (false);
    worker_.removeAllJobs (true, 10000);
}

void ExportScoreDialog::open (const ScoreExport& initialOptions)
{
    state_ = State::Ready;
    summaryText_.clear();
    errorText_.clear();
    lastOutput_.clear();
    openFolderBtn_->setVisible (false);
    exportBtn_->setEnabled (true);

    notationBox_->setSelectedId (initialOptions.kind == NotationKind::Jianpu ? 2 : 1, juce::dontSendNotification);
    syncFormatOptions();
    if (initialOptions.format == ScoreFormat::Svg)
        formatBox_->setSelectedId (2, juce::dontSendNotification);
    else if (initialOptions.format == ScoreFormat::MusicXml && initialOptions.kind == NotationKind::Staff)
        formatBox_->setSelectedId (3, juce::dontSendNotification);
    else
        formatBox_->setSelectedId (1, juce::dontSendNotification);

    partTrackIds_.clear();
    scopeBox_->clear (juce::dontSendNotification);
    scopeBox_->addItem (utf8 ("总谱（全部轨）"), 1);
    int selId = 1;
    if (const auto p = ctx_.shown())
    {
        for (const auto& tr : p->tracks)
        {
            partTrackIds_.push_back (tr->id);
            const int id = static_cast<int> (partTrackIds_.size()) + 1;
            scopeBox_->addItem (utf8 ("仅 ") + utf8 (tr->name), id);
            if (initialOptions.score.tracks.size() == 1 && initialOptions.score.tracks.front() == tr->id)
                selId = id;
        }
    }
    scopeBox_->setSelectedId (selId, juce::dontSendNotification);

    partsToggle_->setToggleState (initialOptions.parts, juce::dontSendNotification);
    fixedDoToggle_->setToggleState (initialOptions.jianpu.fixedDo, juce::dontSendNotification);
    hideEmptyToggle_->setToggleState (initialOptions.page.hideEmptyStaves, juce::dontSendNotification);
    chordsToggle_->setToggleState (initialOptions.score.chordSymbols, juce::dontSendNotification);

    const bool hasRange = initialOptions.score.toBar > 0 || initialOptions.score.fromBar > 1;
    rangeToggle_->setToggleState (hasRange, juce::dontSendNotification);
    fromBarEdit_->setEnabled (hasRange);
    toBarEdit_->setEnabled (hasRange);
    fromBarEdit_->setText (juce::String (std::max (1, initialOptions.score.fromBar)), false);
    if (initialOptions.score.toBar > 0)
        toBarEdit_->setText (juce::String (initialOptions.score.toBar), false);
    else if (const auto p = ctx_.shown())
    {
        const TimeMap tm (*p);
        toBarEdit_->setText (juce::String (std::max (1, tm.barAt (std::max<Tick> (0, p->endTick() - 1)))), false);
    }

    // Match paper size preset.
    int pIdx = 0;
    if (std::abs (initialOptions.page.width - 297.0) < 1.0 && std::abs (initialOptions.page.height - 210.0) < 1.0) pIdx = 1;
    else if (std::abs (initialOptions.page.width - 297.0) < 1.0 && std::abs (initialOptions.page.height - 420.0) < 1.0) pIdx = 2;
    else if (std::abs (initialOptions.page.width - 420.0) < 1.0 && std::abs (initialOptions.page.height - 297.0) < 1.0) pIdx = 3;
    else if (std::abs (initialOptions.page.width - 176.0) < 1.0 && std::abs (initialOptions.page.height - 250.0) < 1.0) pIdx = 4;
    paperBox_->setSelectedId (pIdx + 1, juce::dontSendNotification);

    const std::string ext = formatBox_->getSelectedId() == 2 ? ".svg"
        : (formatBox_->getSelectedId() == 3 ? ".musicxml" : ".pdf");
    pathEdit_->setText (utf8 (toUtf8 (defaultExportPath (ctx_, ext))), false);

    open_ = true;
    setVisible (true);
    toFront (true);
    layoutCard();
    repaint();
}

void ExportScoreDialog::dismiss()
{
    forgetOverwrite();
    open_ = false;
    chooser_.reset();
    setVisible (false);
}

void ExportScoreDialog::syncFormatOptions()
{
    const bool isJianpu = (notationBox_->getSelectedId() == 2);
    const int prev = formatBox_->getSelectedId();
    formatBox_->clear (juce::dontSendNotification);
    formatBox_->addItem ("PDF", 1);
    formatBox_->addItem ("SVG", 2);
    if (! isJianpu)
        formatBox_->addItem ("MusicXML", 3);
    formatBox_->setSelectedId ((! isJianpu && prev == 3) ? 3 : (prev == 2 ? 2 : 1), juce::dontSendNotification);
    fixedDoToggle_->setEnabled (isJianpu);
}

void ExportScoreDialog::syncExtension()
{
    forgetOverwrite();
    const int f = formatBox_->getSelectedId();
    const std::string ext = f == 2 ? ".svg" : (f == 3 ? ".musicxml" : ".pdf");
    const auto cur = pathEdit_->getText().trim().toStdString();
    if (! cur.empty())
        pathEdit_->setText (utf8 (replaceExt (cur, ext)), false);
}

void ExportScoreDialog::choosePath()
{
    const int f = formatBox_->getSelectedId();
    const std::string pat = f == 2 ? "*.svg" : (f == 3 ? "*.musicxml" : "*.pdf");
    chooser_ = std::make_unique<juce::FileChooser> (
        utf8 ("选择导出乐谱位置"), juce::File (pathEdit_->getText().trim()), utf8 (pat));
    chooser_->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                           [this] (const juce::FileChooser& fc)
                           {
                               const auto file = fc.getResult();
                               if (file != juce::File())
                               {
                                   pathEdit_->setText (file.getFullPathName(), false);
                                   syncExtension();
                               }
                           });
}

// Existing files are replaced only after a second click that says so.
bool ExportScoreDialog::confirmOverwrite (const Project& project, const std::filesystem::path& target, bool extras)
{
    const auto existing = existingOutputs (project, target, extras);
    if (existing.empty() || overwriteAgreed_ == target)
    {
        forgetOverwrite();
        return true;
    }
    forgetOverwrite();
    overwriteAgreed_ = target;
    errorText_ = existing.size() == 1 ? utf8 ("已有同名文件：") + utf8 (toUtf8 (existing.front().filename()))
                                      : utf8 ("已有 ") + juce::String (static_cast<int> (existing.size())) + utf8 (" 个同名文件");
    summaryText_.clear();
    state_ = State::Failed;
    exportBtn_->setButtonText (utf8 ("覆盖并导出"));
    exportBtn_->setStyle (ButtonStyle::Danger);
    repaint();
    return false;
}

void ExportScoreDialog::forgetOverwrite()
{
    if (overwriteAgreed_.empty())
        return;
    overwriteAgreed_.clear();
    errorText_.clear();
    state_ = State::Ready;
    exportBtn_->setButtonText (utf8 ("导出"));
    exportBtn_->setStyle (ButtonStyle::Accent);
    repaint();
}

void ExportScoreDialog::startExport()
{
    const auto proj = ctx_.shown();
    if (! proj || proj->tracks.empty())
    {
        errorText_ = utf8 ("当前工程没有可导出的轨道");
        repaint();
        return;
    }

    const auto pathStr = pathEdit_->getText().trim().toStdString();
    if (pathStr.empty())
    {
        errorText_ = utf8 ("请先指定导出文件路径");
        repaint();
        return;
    }

    ScoreExport opt;
    opt.kind = notationBox_->getSelectedId() == 2 ? NotationKind::Jianpu : NotationKind::Staff;
    const int f = formatBox_->getSelectedId();
    opt.format = f == 2 ? ScoreFormat::Svg : (f == 3 ? ScoreFormat::MusicXml : ScoreFormat::Pdf);
    opt.parts = partsToggle_->getToggleState();
    opt.jianpu.fixedDo = fixedDoToggle_->getToggleState();
    opt.page.hideEmptyStaves = hideEmptyToggle_->getToggleState();
    opt.score.chordSymbols = chordsToggle_->getToggleState();
    applyPaperSize (std::clamp (paperBox_->getSelectedId() - 1, 0, 4), opt.page.width, opt.page.height);

    const int scopeId = scopeBox_->getSelectedId();
    if (scopeId > 1 && scopeId - 2 < static_cast<int> (partTrackIds_.size()))
        opt.score.tracks = { partTrackIds_[static_cast<std::size_t> (scopeId - 2)] };

    if (rangeToggle_->getToggleState())
    {
        opt.score.fromBar = std::max (1, fromBarEdit_->getText().getIntValue());
        opt.score.toBar = std::max (opt.score.fromBar, toBarEdit_->getText().getIntValue());
    }

    const std::string ext = f == 2 ? ".svg" : (f == 3 ? ".musicxml" : ".pdf");
    auto outPath = fromUtf8 (pathStr);
    if (outPath.extension().empty())
        outPath += fromUtf8 (ext);
    if (! confirmOverwrite (*proj, outPath, opt.parts || opt.format == ScoreFormat::Svg))
        return;

    state_ = State::Running;
    summaryText_.clear();
    errorText_.clear();
    openFolderBtn_->setVisible (false);
    exportBtn_->setEnabled (false);
    closeBtn_->setEnabled (false);
    repaint();

    auto alive = alive_;
    const juce::Component::SafePointer<ExportScoreDialog> safe (this);

    worker_.addJob ([safe, alive, proj, opt, outPath]
    {
        State st = State::Done;
        juce::String summary;
        juce::String err;
        std::filesystem::path revealPath = outPath;
        try
        {
            const auto files = exportScore (*proj, opt, outPath);
            if (! files.empty())
                revealPath = files.front();
            summary = utf8 ("已完成，共写出 ") + juce::String (static_cast<int> (files.size())) + utf8 (" 个文件");
            if (! files.empty())
                summary += utf8 ("\n") + utf8 (toUtf8 (files.front().filename()));
        }
        catch (const std::exception& e)
        {
            st = State::Failed;
            err = utf8 (e.what());
        }

        if (! alive->load())
            return;

        juce::MessageManager::callAsync ([safe, st, revealPath, summary, err]
        {
            if (safe == nullptr)
                return;
            safe->state_ = st;
            safe->lastOutput_ = revealPath;
            safe->summaryText_ = summary;
            safe->errorText_ = err;
            safe->exportBtn_->setEnabled (true);
            safe->closeBtn_->setEnabled (true);
            safe->openFolderBtn_->setVisible (st == State::Done);
            safe->repaint();
            if (st == State::Done && safe->onNotify)
                safe->onNotify (utf8 ("乐谱导出完成"), false);
        });
    });
}

void ExportScoreDialog::layoutCard()
{
    const int cw = std::clamp (getWidth() - 80, 480, 560);
    const int ch = 458;
    cardBounds_ = { (getWidth() - cw) / 2, (getHeight() - ch) / 2, cw, ch };

    const int x = cardBounds_.getX() + 20;
    const int w = cardBounds_.getWidth() - 40;
    int y = cardBounds_.getY() + 70;

    pathEdit_->setBounds (x, y, w - 76, 26);
    browseBtn_->setBounds (x + w - 68, y, 68, 26);
    y += 50;

    const int halfW = (w - 14) / 2;
    notationBox_->setBounds (x, y, halfW, 26);
    formatBox_->setBounds (x + halfW + 14, y, w - halfW - 14, 26);
    y += 46;

    scopeBox_->setBounds (x, y, halfW, 26);
    paperBox_->setBounds (x + halfW + 14, y, w - halfW - 14, 26);
    y += 38;

    partsToggle_->setBounds (x, y, w, 24);
    y += 28;

    rangeToggle_->setBounds (x, y, 126, 24);
    fromBarEdit_->setBounds (x + 132, y, 52, 24);
    toBarEdit_->setBounds (x + 202, y, 52, 24);
    y += 28;

    fixedDoToggle_->setBounds (x, y, w, 24);
    y += 26;
    hideEmptyToggle_->setBounds (x, y, halfW, 24);
    chordsToggle_->setBounds (x + halfW + 14, y, w - halfW - 14, 24);

    const int btnY = cardBounds_.getBottom() - 44;
    openFolderBtn_->setBounds (x, btnY, 126, 30);
    closeBtn_->setBounds (cardBounds_.getRight() - 20 - 76, btnY, 76, 30);
    exportBtn_->setBounds (closeBtn_->getX() - 88, btnY, 80, 30);
}

void ExportScoreDialog::resized()
{
    if (open_)
        layoutCard();
}

void ExportScoreDialog::paint (juce::Graphics& g)
{
    if (! open_)
        return;
    g.fillAll (theme::col::overlay);
    const auto card = cardBounds_.toFloat();
    g.setColour (theme::col::shadow);
    g.fillRoundedRectangle (card.translated (0.0f, 4.0f), 8.0f);
    g.setColour (theme::col::panel);
    g.fillRoundedRectangle (card, 8.0f);
    g.setColour (theme::col::line);
    g.drawRoundedRectangle (card, 8.0f, 1.0f);

    const int x = cardBounds_.getX() + 20;
    const int w = cardBounds_.getWidth() - 40;
    g.setColour (theme::col::text);
    g.setFont (theme::ui (15.0f, true));
    g.drawText (utf8 ("导出乐谱"), x, cardBounds_.getY() + 14, w, 26, juce::Justification::centredLeft, false);

    g.setColour (theme::col::textMid);
    g.setFont (theme::ui (11.5f));
    g.drawText (utf8 ("输出文件"), x, pathEdit_->getY() - 18, w, 16, juce::Justification::centredLeft, false);
    g.drawText (utf8 ("谱式"), notationBox_->getX(), notationBox_->getY() - 18, notationBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("格式"), formatBox_->getX(), formatBox_->getY() - 18, formatBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("范围"), scopeBox_->getX(), scopeBox_->getY() - 18, scopeBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("纸张"), paperBox_->getX(), paperBox_->getY() - 18, paperBox_->getWidth(), 16,
                juce::Justification::centredLeft, false);
    g.drawText (utf8 ("–"), fromBarEdit_->getRight(), fromBarEdit_->getY(), 18, 24, juce::Justification::centred, false);

    const int statusY = hideEmptyToggle_->getBottom() + 12;
    if (state_ == State::Running)
    {
        g.setColour (theme::col::agent);
        g.setFont (theme::ui (11.5f));
        g.drawText (utf8 ("正在排版并导出…"), x, statusY, w, 24, juce::Justification::centredLeft, false);
    }
    else if (state_ == State::Done)
    {
        g.setColour (theme::col::okBg);
        g.fillRoundedRectangle (static_cast<float> (x), static_cast<float> (statusY), static_cast<float> (w), 42.0f, 4.0f);
        g.setColour (theme::col::okBorder);
        g.drawRoundedRectangle (static_cast<float> (x) + 0.5f, static_cast<float> (statusY) + 0.5f,
                                static_cast<float> (w) - 1.0f, 41.0f, 4.0f, 1.0f);
        g.setColour (theme::col::play);
        g.setFont (theme::ui (11.0f));
        g.drawFittedText (summaryText_, x + 10, statusY + 4, w - 20, 34, juce::Justification::topLeft, 2);
    }
    else if (errorText_.isNotEmpty())
    {
        g.setColour (theme::col::danger);
        g.setFont (theme::ui (11.5f));
        g.drawFittedText (errorText_, x, statusY, w, 40, juce::Justification::topLeft, 2);
    }
}

void ExportScoreDialog::mouseDown (const juce::MouseEvent&)
{
}

bool ExportScoreDialog::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey && state_ != State::Running)
    {
        dismiss();
        return true;
    }
    return false;
}

} // namespace bl::ui
