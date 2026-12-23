#include "AddSoundDialog.h"
#include "Theme.h"
#include "UiHelpers.h"

#include <algorithm>
#include <set>

namespace bl::ui
{

namespace
{

bool isSupportedSoundPath (const std::filesystem::path& p)
{
    std::error_code ec;
    if (std::filesystem::is_directory (p, ec))
        return true;
    return hasAnyExtension (p, { ".sf2", ".sf3", ".sfz", ".wav", ".flac" });
}

juce::String guessDefaultName (const std::vector<std::filesystem::path>& paths)
{
    if (paths.empty())
        return {};
    if (paths.size() == 1)
    {
        const auto& p = paths.front();
        std::error_code ec;
        if (std::filesystem::is_directory (p, ec))
            return utf8 (toUtf8 (p.filename()));
        return utf8 (toUtf8 (p.stem()));
    }
    const auto parent = paths.front().parent_path();
    if (! parent.empty())
        return utf8 (toUtf8 (parent.filename()));
    return utf8 (toUtf8 (paths.front().stem()));
}

} // namespace

AddSoundDialog::AddSoundDialog (AppContext& ctx) : ctx_ (ctx)
{
    setVisible (false);
    setWantsKeyboardFocus (true);
    setTitle (utf8 ("添加我的音色"));

    pickFilesBtn_ = std::make_unique<FlatButton> (utf8 ("选择文件…"), IconKind::Folder, ButtonStyle::Solid);
    pickFilesBtn_->onClickAction = [this] { chooseFiles(); };
    addAndMakeVisible (*pickFilesBtn_);

    pickFolderBtn_ = std::make_unique<FlatButton> (utf8 ("选择文件夹…"), IconKind::Folder, ButtonStyle::Solid);
    pickFolderBtn_->onClickAction = [this] { chooseFolder(); };
    addAndMakeVisible (*pickFolderBtn_);

    nameEditor_ = std::make_unique<juce::TextEditor>();
    nameEditor_->setFont (theme::ui (12.5f));
    nameEditor_->setTextToShowWhenEmpty (utf8 ("输入音色名称"), theme::col::textDim);
    addAndMakeVisible (*nameEditor_);

    familyBox_ = std::make_unique<juce::ComboBox>();
    for (std::size_t i = 0; i < kAllFamilies.size(); ++i)
        familyBox_->addItem (familyLabelZh (kAllFamilies[i]), static_cast<int> (i) + 1);
    familyBox_->setSelectedId (static_cast<int> (kAllFamilies.size()), juce::dontSendNotification);
    addAndMakeVisible (*familyBox_);

    drumToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("标为打击乐（按 C2 起排列键位）"));
    drumToggle_->onClick = [this]
    {
        if (! paths_.empty() && ! isSoundFont_)
            startInspect();
    };
    addAndMakeVisible (*drumToggle_);

    previewList_ = std::make_unique<juce::ListBox> ("regions", this);
    previewList_->setRowHeight (24);
    previewList_->setColour (juce::ListBox::backgroundColourId, theme::col::well);
    previewList_->setColour (juce::ListBox::outlineColourId, theme::col::line);
    addAndMakeVisible (*previewList_);

    saveBtn_ = std::make_unique<FlatButton> (utf8 ("保存"), IconKind::None, ButtonStyle::Accent);
    saveBtn_->onClickAction = [this] { saveInstrument(); };
    addAndMakeVisible (*saveBtn_);

    cancelBtn_ = std::make_unique<FlatButton> (utf8 ("取消"), IconKind::None, ButtonStyle::Solid);
    cancelBtn_->onClickAction = [this] { dismiss(); };
    addAndMakeVisible (*cancelBtn_);
}

AddSoundDialog::~AddSoundDialog()
{
    alive_->store (false);
    worker_.removeAllJobs (true, 5000);
}

void AddSoundDialog::openWithPaths (const std::vector<std::filesystem::path>& initialPaths)
{
    paths_.clear();
    for (const auto& p : initialPaths)
        if (isSupportedSoundPath (p))
            paths_.push_back (p);

    rows_.clear();
    warnings_.clear();
    isSoundFont_ = false;
    inspecting_ = false;
    saving_ = false;
    errorText_.clear();
    statusText_ = paths_.empty()
        ? utf8 ("请选择或拖入 SF2、SF3、SFZ、WAV、FLAC 文件，或包含采样的文件夹")
        : utf8 ("正在识别…");

    nameEditor_->setText (guessDefaultName (paths_), false);
    drumToggle_->setToggleState (false, juce::dontSendNotification);
    drumToggle_->setEnabled (! paths_.empty());
    saveBtn_->setEnabled (false);
    previewList_->updateContent();

    open_ = true;
    setVisible (true);
    toFront (true);
    layoutCard();

    if (! paths_.empty())
        startInspect();
    repaint();
}

void AddSoundDialog::dismiss()
{
    ++inspectGen_;
    inspecting_ = false;
    saving_ = false;
    open_ = false;
    chooser_.reset();
    setVisible (false);
}

bool AddSoundDialog::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isSupportedSoundPath (fromUtf8 (f.toStdString())))
            return true;
    return false;
}

void AddSoundDialog::filesDropped (const juce::StringArray& files, int, int)
{
    std::vector<std::filesystem::path> next;
    for (const auto& f : files)
    {
        auto p = fromUtf8 (f.toStdString());
        if (isSupportedSoundPath (p))
            next.push_back (std::move (p));
    }
    if (! next.empty())
        openWithPaths (next);
}

void AddSoundDialog::chooseFiles()
{
    chooser_ = std::make_unique<juce::FileChooser> (
        utf8 ("选择音色文件"), juce::File(), "*.sf2;*.sf3;*.sfz;*.wav;*.flac");
    const auto flags = juce::FileBrowserComponent::openMode
        | juce::FileBrowserComponent::canSelectFiles
        | juce::FileBrowserComponent::canSelectMultipleItems;
    chooser_->launchAsync (flags, [this] (const juce::FileChooser& fc)
    {
        std::vector<std::filesystem::path> next;
        for (const auto& f : fc.getResults())
            if (f != juce::File())
                next.push_back (fromUtf8 (f.getFullPathName().toStdString()));
        if (! next.empty())
        {
            paths_ = std::move (next);
            nameEditor_->setText (guessDefaultName (paths_), false);
            startInspect();
        }
    });
}

void AddSoundDialog::chooseFolder()
{
    chooser_ = std::make_unique<juce::FileChooser> (utf8 ("选择采样文件夹"), juce::File());
    const auto flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
    chooser_->launchAsync (flags, [this] (const juce::FileChooser& fc)
    {
        const auto f = fc.getResult();
        if (f != juce::File())
        {
            paths_ = { fromUtf8 (f.getFullPathName().toStdString()) };
            nameEditor_->setText (guessDefaultName (paths_), false);
            startInspect();
        }
    });
}

void AddSoundDialog::startInspect()
{
    if (paths_.empty())
        return;

    const int gen = ++inspectGen_;
    inspecting_ = true;
    errorText_.clear();
    rows_.clear();
    warnings_.clear();
    statusText_ = utf8 ("正在识别音高和键位…");
    saveBtn_->setEnabled (false);
    previewList_->updateContent();
    repaint();

    const auto pathsCopy = paths_;
    const bool forceDrum = drumToggle_->getToggleState();
    const juce::Component::SafePointer<AddSoundDialog> safe (this);
    const auto alive = alive_;

    worker_.removeAllJobs (false, 0);
    worker_.addJob ([safe, alive, gen, pathsCopy, forceDrum]
    {
        InstrumentPtr def;
        bool isSf = false;
        juce::String summary;
        juce::String err;

        try
        {
            if (pathsCopy.size() == 1 && hasAnyExtension (pathsCopy.front(), { ".sf2", ".sf3" }))
            {
                isSf = true;
                std::error_code ec;
                const auto bytes = std::filesystem::is_regular_file (pathsCopy.front(), ec)
                    ? static_cast<std::int64_t> (std::filesystem::file_size (pathsCopy.front(), ec))
                    : 0;
                summary = utf8 ("SoundFont 音色库：") + utf8 (toUtf8 (pathsCopy.front().filename()))
                    + utf8 ("（") + formatBytes (bytes) + utf8 ("），保存后将加载其中的全部预设");
            }
            else if (pathsCopy.size() == 1 && hasAnyExtension (pathsCopy.front(), { ".sfz" }))
            {
                def = parseSfz (pathsCopy.front());
            }
            else
            {
                std::optional<bool> perc;
                if (forceDrum)
                    perc = true;
                def = instrumentFromFiles (pathsCopy, perc);
            }
        }
        catch (const std::exception& e)
        {
            err = utf8 (e.what());
        }

        if (! alive->load())
            return;

        juce::MessageManager::callAsync ([safe, gen, def = std::move (def), isSf, summary, err]
        {
            if (safe != nullptr)
                safe->applyInspectionResult (gen, def, isSf, summary, err);
        });
    });
}

void AddSoundDialog::applyInspectionResult (int gen, InstrumentPtr def, bool isSoundFont,
                                            const juce::String& summary, const juce::String& error)
{
    if (gen != inspectGen_)
        return;
    inspecting_ = false;
    isSoundFont_ = isSoundFont;
    rows_.clear();
    warnings_.clear();
    errorText_ = error;

    if (error.isNotEmpty())
    {
        statusText_ = utf8 ("识别失败");
        saveBtn_->setEnabled (false);
        drumToggle_->setEnabled (! isSoundFont_);
        previewList_->updateContent();
        repaint();
        return;
    }

    if (isSoundFont)
    {
        statusText_ = summary;
        drumToggle_->setEnabled (false);
        rows_.push_back ({ utf8 (toUtf8 (paths_.front().filename())), utf8 ("SoundFont 预设库"), utf8 ("全部力度") });
        saveBtn_->setEnabled (ctx_.app != nullptr);
        previewList_->updateContent();
        repaint();
        return;
    }

    if (def != nullptr)
    {
        drumToggle_->setEnabled (true);
        const bool isSfz = paths_.size() == 1 && hasAnyExtension (paths_.front(), { ".sfz" });
        if (isSfz)
            drumToggle_->setEnabled (false);
        else if (def->percussive && ! drumToggle_->getToggleState())
            drumToggle_->setToggleState (true, juce::dontSendNotification);

        std::map<int, juce::String> keyNameMap;
        for (const auto& [k, label] : def->keyNames)
            keyNameMap[k] = utf8 (label);

        const std::size_t shownLimit = 400;
        for (std::size_t i = 0; i < def->regions.size() && i < shownLimit; ++i)
        {
            const auto& r = def->regions[i];
            juce::String mapText;
            if (def->percussive)
            {
                const auto it = keyNameMap.find (r.loKey);
                mapText = utf8 ("键 ") + juce::String (r.loKey)
                    + (it != keyNameMap.end() ? (utf8 (" · ") + it->second) : juce::String());
            }
            else
            {
                mapText = utf8 ("根音 ") + utf8 (pitchName (static_cast<int> (std::llround (r.rootKey))))
                    + utf8 ("  [") + utf8 (pitchName (r.loKey)) + utf8 ("–") + utf8 (pitchName (r.hiKey)) + utf8 ("]");
            }
            const juce::String velText = utf8 ("力度 ") + juce::String (r.loVel) + utf8 ("–") + juce::String (r.hiVel);
            rows_.push_back ({ utf8 (toUtf8 (r.file.filename())), mapText, velText });
        }

        for (const auto& w : def->warnings)
            warnings_.push_back (utf8 (w));

        statusText_ = utf8 ("识别到 ") + juce::String (static_cast<int> (def->regions.size()))
            + utf8 (" 个采样区域 · 音域 ") + formatRangeZh (def->lowKey, def->highKey, def->percussive)
            + (warnings_.empty() ? juce::String() : (utf8 (" · ") + juce::String (static_cast<int> (warnings_.size())) + utf8 (" 条提示")));
        if (def->regions.size() > shownLimit)
            statusText_ += utf8 ("（仅预览前 400 条）");

        saveBtn_->setEnabled (ctx_.app != nullptr && ! def->regions.empty());
    }

    previewList_->updateContent();
    repaint();
}

void AddSoundDialog::saveInstrument()
{
    if (saving_ || ctx_.app == nullptr || paths_.empty())
        return;

    const juce::String name = nameEditor_->getText().trim().isNotEmpty()
        ? nameEditor_->getText().trim()
        : guessDefaultName (paths_);
    const int famIdx = std::clamp (familyBox_->getSelectedId() - 1, 0, static_cast<int> (kAllFamilies.size()) - 1);
    const Family family = kAllFamilies[static_cast<std::size_t> (famIdx)];
    const bool percussive = drumToggle_->getToggleState();
    const bool isSf = isSoundFont_;
    const auto pathsCopy = paths_;

    saving_ = true;
    saveBtn_->setEnabled (false);
    statusText_ = utf8 ("正在保存音色…");
    repaint();

    auto* services = ctx_.app;
    const juce::Component::SafePointer<AddSoundDialog> safe (this);
    const auto alive = alive_;

    worker_.addJob ([services, safe, alive, pathsCopy, name, family, percussive, isSf]
    {
        juce::String err;
        try
        {
            if (isSf)
            {
                const auto& sfPath = pathsCopy.front();
                services->bank().addSoundFont (sfPath);
                auto& list = services->settings.soundFonts;
                if (std::find (list.begin(), list.end(), sfPath) == list.end())
                    list.push_back (sfPath);
                services->settings.save();
            }
            else
            {
                const bool isSfz = pathsCopy.size() == 1 && hasAnyExtension (pathsCopy.front(), { ".sfz" });
                std::optional<bool> percOpt;
                if (! isSfz && percussive)
                    percOpt = true;
                else if (! isSfz)
                    percOpt = false;
                services->bank().addInstrument (pathsCopy, name.toStdString(), family, percOpt);
            }
        }
        catch (const std::exception& e)
        {
            err = utf8 (e.what());
        }

        if (! alive->load())
            return;

        juce::MessageManager::callAsync ([safe, name, err]
        {
            if (safe == nullptr)
                return;
            safe->saving_ = false;
            if (err.isNotEmpty())
            {
                safe->errorText_ = err;
                safe->saveBtn_->setEnabled (true);
                safe->repaint();
                return;
            }
            auto cb = safe->onFinished;
            safe->dismiss();
            if (cb)
                cb (utf8 ("已添加音色：") + name, false);
        });
    });
}

int AddSoundDialog::getNumRows()
{
    return static_cast<int> (rows_.size());
}

void AddSoundDialog::paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= static_cast<int> (rows_.size()))
        return;
    const auto& r = rows_[static_cast<std::size_t> (row)];
    g.fillAll (selected ? theme::col::controlActive : (row % 2 == 0 ? theme::col::well : theme::col::laneB));

    const int velW = 90;
    const int mapW = 150;
    const int fileW = std::max (80, width - velW - mapW - 18);

    g.setFont (theme::ui (11.5f));
    g.setColour (theme::col::text);
    g.drawText (r.file, 8, 0, fileW, height, juce::Justification::centredLeft, true);

    g.setColour (theme::col::accent);
    g.drawText (r.mapping, 8 + fileW + 4, 0, mapW, height, juce::Justification::centredLeft, true);

    g.setColour (theme::col::textDim);
    g.drawText (r.velocity, 8 + fileW + 4 + mapW, 0, velW, height, juce::Justification::centredRight, true);
}

void AddSoundDialog::layoutCard()
{
    const int cw = std::clamp (getWidth() - 80, 460, 620);
    const int ch = std::clamp (getHeight() - 80, 380, 520);
    cardBounds_ = { (getWidth() - cw) / 2, (getHeight() - ch) / 2, cw, ch };

    const int x = cardBounds_.getX() + 20;
    const int w = cardBounds_.getWidth() - 40;
    int y = cardBounds_.getY() + 54;

    pickFilesBtn_->setBounds (x, y, 108, 28);
    pickFolderBtn_->setBounds (x + 116, y, 118, 28);
    y += 40;

    // Name & family row (labels drawn in paint()).
    nameEditor_->setBounds (x + 48, y, std::max (120, w - 218), 28);
    familyBox_->setBounds (cardBounds_.getRight() - 20 - 116, y, 116, 28);
    y += 38;

    drumToggle_->setBounds (x, y, w, 24);
    y += 50; // extra 26 px for status text

    const int footerY = cardBounds_.getBottom() - 20 - 30;
    const int listH = std::max (90, footerY - y - 14);
    previewList_->setBounds (x, y, w, listH);

    cancelBtn_->setBounds (cardBounds_.getRight() - 20 - 80, footerY, 80, 30);
    saveBtn_->setBounds (cancelBtn_->getX() - 88, footerY, 80, 30);
}

void AddSoundDialog::resized()
{
    if (open_)
        layoutCard();
}

void AddSoundDialog::paint (juce::Graphics& g)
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
    g.drawText (utf8 ("添加我的音色"), x, cardBounds_.getY() + 16, w, 26, juce::Justification::centredLeft, false);

    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (11.5f));
    g.drawText (utf8 ("支持直接拖入文件或文件夹"), pickFolderBtn_->getRight() + 12, pickFilesBtn_->getY(),
                std::max (60, cardBounds_.getRight() - 20 - pickFolderBtn_->getRight() - 12), 28,
                juce::Justification::centredLeft, true);

    g.setColour (theme::col::textMid);
    g.setFont (theme::ui (12.0f));
    g.drawText (utf8 ("名称"), x, nameEditor_->getY(), 44, 28, juce::Justification::centredLeft, false);
    g.drawText (utf8 ("家族"), familyBox_->getX() - 40, familyBox_->getY(), 36, 28,
                juce::Justification::centredRight, false);

    const int statusY = drumToggle_->getBottom() + 4;
    if (errorText_.isNotEmpty())
    {
        g.setColour (theme::col::danger);
        g.setFont (theme::ui (11.5f));
        g.drawText (errorText_, x, statusY, w, 20, juce::Justification::centredLeft, true);
    }
    else
    {
        g.setColour (inspecting_ ? theme::col::agent : theme::col::textMid);
        g.setFont (theme::ui (11.5f));
        g.drawText (statusText_, x, statusY, w, 20, juce::Justification::centredLeft, true);
    }
}

void AddSoundDialog::mouseDown (const juce::MouseEvent&)
{
}

bool AddSoundDialog::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        dismiss();
        return true;
    }
    return false;
}

} // namespace bl::ui
