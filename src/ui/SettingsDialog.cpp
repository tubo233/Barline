#include "SettingsDialog.h"
#include "Theme.h"
#include "UiHelpers.h"
#include "audio/KongLibrary.h"
#include "core/Paths.h"
#include "library/Http.h"

namespace bl::ui
{

// ---------------------------------------------------------------- ContentComponent
class SettingsDialog::ContentComponent final : public juce::Component
{
public:
    explicit ContentComponent (SettingsDialog& owner) : owner_ (owner)
    {
        setOpaque (true);
    }

    void layout (int width)
    {
        const int w = std::max (420, width);
        const int pad = 16;
        const int innerW = w - pad * 2;
        int y = 10;

        // Section 1: Audio device
        audioHeaderY_ = y;
        y += 24;
        if (owner_.deviceSelector_)
        {
            owner_.deviceSelector_->setBounds (pad, y, innerW, 220);
            owner_.deviceSelector_->setVisible (true);
            audioEmptyBounds_ = {};
            y += 232;
        }
        else
        {
            audioEmptyBounds_ = { pad, y, innerW, 44 };
            y += 56;
        }

        // Section 2: Sound directories
        pathsHeaderY_ = y;
        y += 26;

        soundDirLabelY_ = y;
        y += 18;
        owner_.soundDirEdit_->setBounds (pad, y, innerW - 76, 26);
        owner_.soundDirBtn_->setBounds (pad + innerW - 68, y, 68, 26);
        y += 34;

        kongLabelY_ = y;
        y += 18;
        owner_.kongRootEdit_->setBounds (pad, y, innerW - 134, 26);
        owner_.kongRootBtn_->setBounds (pad + innerW - 126, y, 68, 26);
        owner_.kongClearBtn_->setBounds (pad + innerW - 52, y, 52, 26);
        y += 30;
        kongStatusBounds_ = { pad, y, innerW, 24 };
        y += 32;

        defaultSfLabelY_ = y;
        y += 18;
        owner_.defaultSfEdit_->setBounds (pad, y, innerW - 150, 26);
        owner_.defaultSfBtn_->setBounds (pad + innerW - 142, y, 68, 26);
        owner_.defaultSfResetBtn_->setBounds (pad + innerW - 68, y, 68, 26);
        y += 40;

        // Section 3: Download proxy
        proxyHeaderY_ = y;
        y += 26;
        const int thirdW = (innerW - 12) / 3;
        owner_.proxySysBtn_->setBounds (pad, y, thirdW, 26);
        owner_.proxyDirectBtn_->setBounds (pad + thirdW + 6, y, thirdW, 26);
        owner_.proxyCustomBtn_->setBounds (pad + (thirdW + 6) * 2, y, innerW - (thirdW + 6) * 2, 26);
        y += 34;

        owner_.proxyUrlEdit_->setBounds (pad, y, innerW - 92, 26);
        owner_.proxyTestBtn_->setBounds (pad + innerW - 84, y, 84, 26);
        y += 30;
        proxyStatusBounds_ = { pad, y, innerW, 20 };
        y += 30;

        // Section 4: Autosave
        autosaveHeaderY_ = y;
        y += 26;
        owner_.autosaveToggle_->setBounds (pad, y, innerW, 26);
        y += 36;

        setSize (w, y);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::col::panel);
        const int pad = 16;
        const int innerW = getWidth() - pad * 2;

        auto drawSectionTitle = [&] (int y, const juce::String& title)
        {
            g.setColour (theme::col::accent);
            g.setFont (theme::ui (12.0f, true));
            g.drawText (title, pad, y, innerW, 18, juce::Justification::centredLeft, false);
            g.setColour (theme::col::lineSoft);
            g.fillRect (pad, y + 20, innerW, 1);
        };

        drawSectionTitle (audioHeaderY_, utf8 ("音频设备"));
        if (! audioEmptyBounds_.isEmpty())
        {
            g.setColour (theme::col::well);
            g.fillRoundedRectangle (audioEmptyBounds_.toFloat(), 4.0f);
            g.setColour (theme::col::line);
            g.drawRoundedRectangle (audioEmptyBounds_.toFloat().reduced (0.5f), 4.0f, 1.0f);
            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (11.5f));
            g.drawText (utf8 ("当前环境未启用实时音频设备"), audioEmptyBounds_, juce::Justification::centred, false);
        }

        drawSectionTitle (pathsHeaderY_, utf8 ("音色与采样库"));
        g.setColour (theme::col::textMid);
        g.setFont (theme::ui (11.5f));
        g.drawText (utf8 ("音源文件夹（下载与自定义音色保存位置）"), pad, soundDirLabelY_, innerW, 16,
                    juce::Justification::centredLeft, false);
        g.drawText (utf8 ("国乐采样库位置（Kong Audio ChineeKONG 文件夹，可选）"), pad, kongLabelY_, innerW, 16,
                    juce::Justification::centredLeft, false);

        // Kong Audio validation banner.
        if (! kongStatusBounds_.isEmpty())
        {
            const bool empty = owner_.kongRootEdit_->getText().trim().isEmpty();
            const juce::Colour bg = empty ? theme::col::well
                                          : (owner_.kongValid_ ? theme::col::okBg : theme::col::warningBg);
            const juce::Colour bd = empty ? theme::col::wellBorder
                                          : (owner_.kongValid_ ? theme::col::okBorder : theme::col::warningBorder);
            const juce::Colour fg = empty ? theme::col::textDim
                                          : (owner_.kongValid_ ? theme::col::play : theme::col::warning);
            g.setColour (bg);
            g.fillRoundedRectangle (kongStatusBounds_.toFloat(), 3.0f);
            g.setColour (bd);
            g.drawRoundedRectangle (kongStatusBounds_.toFloat().reduced (0.5f), 3.0f, 1.0f);
            g.setColour (fg);
            g.setFont (theme::ui (11.0f));
            g.drawText (owner_.kongStatus_, kongStatusBounds_.reduced (8, 0), juce::Justification::centredLeft, true);
        }

        g.setColour (theme::col::textMid);
        g.setFont (theme::ui (11.5f));
        g.drawText (utf8 ("默认 SoundFont（留空则使用程序自带音色）"), pad, defaultSfLabelY_, innerW, 16,
                    juce::Justification::centredLeft, false);

        drawSectionTitle (proxyHeaderY_, utf8 ("下载代理"));
        if (owner_.proxyTestStatus_.isNotEmpty())
        {
            g.setColour (owner_.testingProxy_ ? theme::col::agent
                                              : (owner_.proxyTestOk_ ? theme::col::play : theme::col::danger));
            g.setFont (theme::ui (11.0f));
            g.drawText (owner_.proxyTestStatus_, proxyStatusBounds_, juce::Justification::centredLeft, true);
        }

        drawSectionTitle (autosaveHeaderY_, utf8 ("自动保存"));
    }

private:
    SettingsDialog& owner_;
    int audioHeaderY_ = 0;
    int pathsHeaderY_ = 0;
    int soundDirLabelY_ = 0;
    int kongLabelY_ = 0;
    int defaultSfLabelY_ = 0;
    int proxyHeaderY_ = 0;
    int autosaveHeaderY_ = 0;
    juce::Rectangle<int> audioEmptyBounds_;
    juce::Rectangle<int> kongStatusBounds_;
    juce::Rectangle<int> proxyStatusBounds_;
};

// ---------------------------------------------------------------- SettingsDialog
SettingsDialog::SettingsDialog (AppContext& ctx) : ctx_ (ctx)
{
    setVisible (false);
    setWantsKeyboardFocus (true);
    setTitle (utf8 ("设置"));

    content_ = std::make_unique<ContentComponent> (*this);

    soundDirEdit_ = std::make_unique<juce::TextEditor>();
    soundDirEdit_->setFont (theme::ui (12.0f));
    content_->addAndMakeVisible (*soundDirEdit_);

    soundDirBtn_ = std::make_unique<FlatButton> (utf8 ("浏览…"), IconKind::None, ButtonStyle::Solid);
    soundDirBtn_->onClickAction = [this] { browseDirectory (*soundDirEdit_, utf8 ("选择音源文件夹"), false); };
    content_->addAndMakeVisible (*soundDirBtn_);

    kongRootEdit_ = std::make_unique<juce::TextEditor>();
    kongRootEdit_->setFont (theme::ui (12.0f));
    kongRootEdit_->setTextToShowWhenEmpty (utf8 ("留空表示不使用"), theme::col::textDim);
    kongRootEdit_->onTextChange = [this] { updateKongStatus(); };
    content_->addAndMakeVisible (*kongRootEdit_);

    kongRootBtn_ = std::make_unique<FlatButton> (utf8 ("浏览…"), IconKind::None, ButtonStyle::Solid);
    kongRootBtn_->onClickAction = [this] { browseDirectory (*kongRootEdit_, utf8 ("选择国乐采样库目录"), true); };
    content_->addAndMakeVisible (*kongRootBtn_);

    kongClearBtn_ = std::make_unique<FlatButton> (utf8 ("清空"), IconKind::None, ButtonStyle::Subtle);
    kongClearBtn_->onClickAction = [this]
    {
        kongRootEdit_->clear();
        updateKongStatus();
    };
    content_->addAndMakeVisible (*kongClearBtn_);

    defaultSfEdit_ = std::make_unique<juce::TextEditor>();
    defaultSfEdit_->setFont (theme::ui (12.0f));
    defaultSfEdit_->setTextToShowWhenEmpty (utf8 ("内置默认 SoundFont"), theme::col::textDim);
    content_->addAndMakeVisible (*defaultSfEdit_);

    defaultSfBtn_ = std::make_unique<FlatButton> (utf8 ("浏览…"), IconKind::None, ButtonStyle::Solid);
    defaultSfBtn_->onClickAction = [this] { browseSoundFont(); };
    content_->addAndMakeVisible (*defaultSfBtn_);

    defaultSfResetBtn_ = std::make_unique<FlatButton> (utf8 ("恢复默认"), IconKind::None, ButtonStyle::Subtle);
    defaultSfResetBtn_->onClickAction = [this] { defaultSfEdit_->clear(); };
    content_->addAndMakeVisible (*defaultSfResetBtn_);

    proxySysBtn_ = std::make_unique<FlatButton> (utf8 ("跟随系统"), IconKind::None, ButtonStyle::Solid);
    proxySysBtn_->onClickAction = [this] { setProxyMode (ProxyMode::System); };
    content_->addAndMakeVisible (*proxySysBtn_);

    proxyDirectBtn_ = std::make_unique<FlatButton> (utf8 ("直接连接"), IconKind::None, ButtonStyle::Solid);
    proxyDirectBtn_->onClickAction = [this] { setProxyMode (ProxyMode::Direct); };
    content_->addAndMakeVisible (*proxyDirectBtn_);

    proxyCustomBtn_ = std::make_unique<FlatButton> (utf8 ("自定义代理"), IconKind::None, ButtonStyle::Solid);
    proxyCustomBtn_->onClickAction = [this] { setProxyMode (ProxyMode::Custom, proxyUrlEdit_->getText()); };
    content_->addAndMakeVisible (*proxyCustomBtn_);

    proxyUrlEdit_ = std::make_unique<juce::TextEditor>();
    proxyUrlEdit_->setFont (theme::ui (12.0f));
    proxyUrlEdit_->setTextToShowWhenEmpty ("http://127.0.0.1:1080", theme::col::textDim);
    content_->addAndMakeVisible (*proxyUrlEdit_);

    proxyTestBtn_ = std::make_unique<FlatButton> (utf8 ("测试连接"), IconKind::None, ButtonStyle::Solid);
    proxyTestBtn_->onClickAction = [this] { testProxyConnection(); };
    content_->addAndMakeVisible (*proxyTestBtn_);

    autosaveToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("每隔 2 分钟自动保存恢复副本"));
    content_->addAndMakeVisible (*autosaveToggle_);

    viewport_ = std::make_unique<juce::Viewport>();
    viewport_->setScrollBarsShown (true, false);
    viewport_->setViewedComponent (content_.get(), false);
    addAndMakeVisible (*viewport_);

    saveBtn_ = std::make_unique<FlatButton> (utf8 ("保存"), IconKind::None, ButtonStyle::Accent);
    saveBtn_->onClickAction = [this]
    {
        if (saveNow())
            dismiss();
    };
    addAndMakeVisible (*saveBtn_);

    cancelBtn_ = std::make_unique<FlatButton> (utf8 ("取消"), IconKind::None, ButtonStyle::Solid);
    cancelBtn_->onClickAction = [this] { dismiss(); };
    addAndMakeVisible (*cancelBtn_);
}

SettingsDialog::~SettingsDialog()
{
    alive_->store (false);
    if (probeCancel_)
        probeCancel_->store (true);
    worker_.removeAllJobs (true, 5000);
    deviceSelector_.reset();
}

void SettingsDialog::open (juce::AudioDeviceManager* deviceManager)
{
    deviceManager_ = deviceManager;
    deviceSelector_.reset();
    if (deviceManager_ != nullptr)
    {
        deviceSelector_ = std::make_unique<juce::AudioDeviceSelectorComponent> (
            *deviceManager_, 0, 0, 1, 2, false, false, true, false);
        content_->addAndMakeVisible (*deviceSelector_);
    }

    if (ctx_.app != nullptr)
        setValues (ctx_.app->settings);
    else
        setValues (Settings::load());

    proxyTestStatus_.clear();
    testingProxy_ = false;
    open_ = true;
    setVisible (true);
    toFront (true);
    layoutCard();
    repaint();
}

void SettingsDialog::dismiss()
{
    if (probeCancel_)
        probeCancel_->store (true);
    testingProxy_ = false;
    open_ = false;
    chooser_.reset();
    deviceSelector_.reset();
    setVisible (false);
}

void SettingsDialog::setValues (const Settings& s)
{
    soundDirEdit_->setText (utf8 (toUtf8 (s.soundDir)), false);
    kongRootEdit_->setText (utf8 (toUtf8 (s.kongRoot)), false);
    defaultSfEdit_->setText (utf8 (toUtf8 (s.defaultSoundFont)), false);
    autosaveToggle_->setToggleState (s.autosave, juce::dontSendNotification);

    if (s.proxy.empty())
        setProxyMode (ProxyMode::System);
    else if (s.proxy == "direct")
        setProxyMode (ProxyMode::Direct);
    else
        setProxyMode (ProxyMode::Custom, utf8 (s.proxy));

    updateKongStatus();
}

void SettingsDialog::setProxyMode (ProxyMode mode, const juce::String& customUrl)
{
    proxyMode_ = mode;
    if (mode == ProxyMode::Custom && customUrl.isNotEmpty())
        proxyUrlEdit_->setText (customUrl, false);
    applyProxyFieldState();
}

void SettingsDialog::applyProxyFieldState()
{
    proxySysBtn_->setToggleState (proxyMode_ == ProxyMode::System, juce::dontSendNotification);
    proxyDirectBtn_->setToggleState (proxyMode_ == ProxyMode::Direct, juce::dontSendNotification);
    proxyCustomBtn_->setToggleState (proxyMode_ == ProxyMode::Custom, juce::dontSendNotification);
    proxyUrlEdit_->setEnabled (proxyMode_ == ProxyMode::Custom);
    content_->repaint();
}

void SettingsDialog::updateKongStatus()
{
    const auto text = kongRootEdit_->getText().trim();
    if (text.isEmpty())
    {
        kongValid_ = false;
        kongStatus_ = utf8 ("未配置（可选，配置后可使用国乐采样音色）");
    }
    else
    {
        const auto path = fromUtf8 (text.toStdString());
        kongValid_ = KongLibrary::looksValid (path);
        kongStatus_ = kongValid_
            ? utf8 ("有效：已检测到国乐采样库目录")
            : utf8 ("未检测到 ChineeKONG 采样库结构（需包含 Chinee PiPa 等子目录）");
    }
    content_->repaint();
}

Settings SettingsDialog::collectValues() const
{
    Settings s = (ctx_.app != nullptr) ? ctx_.app->settings : Settings::load();
    s.soundDir = fromUtf8 (soundDirEdit_->getText().trim().toStdString());
    s.kongRoot = fromUtf8 (kongRootEdit_->getText().trim().toStdString());
    s.defaultSoundFont = fromUtf8 (defaultSfEdit_->getText().trim().toStdString());
    s.autosave = autosaveToggle_->getToggleState();

    switch (proxyMode_)
    {
        case ProxyMode::System: s.proxy.clear(); break;
        case ProxyMode::Direct: s.proxy = "direct"; break;
        case ProxyMode::Custom: s.proxy = proxyUrlEdit_->getText().trim().toStdString(); break;
    }

    if (deviceManager_ != nullptr)
    {
        if (const auto xml = deviceManager_->createStateXml())
            s.audioDevice = xml->toString().toStdString();
    }
    return s;
}

bool SettingsDialog::saveNow()
{
    auto next = collectValues();
    if (proxyMode_ == ProxyMode::Custom && next.proxy.empty())
    {
        proxyTestOk_ = false;
        proxyTestStatus_ = utf8 ("请填写自定义代理地址（例如 http://127.0.0.1:1080）");
        content_->repaint();
        return false;
    }

    try
    {
        if (ctx_.app != nullptr)
        {
            ctx_.app->settings = std::move (next);
            ctx_.app->apply();
        }
        else
        {
            next.save();
        }
        if (onSaved)
            onSaved();
        if (onNotify)
            onNotify (utf8 ("设置已保存"), false);
        return true;
    }
    catch (const std::exception& e)
    {
        if (onNotify)
            onNotify (utf8 (e.what()), true);
        return false;
    }
}

void SettingsDialog::testProxyConnection()
{
    if (testingProxy_)
        return;

    std::string proxyStr;
    if (proxyMode_ == ProxyMode::Direct)
        proxyStr = "direct";
    else if (proxyMode_ == ProxyMode::Custom)
        proxyStr = proxyUrlEdit_->getText().trim().toStdString();

    if (proxyMode_ == ProxyMode::Custom && proxyStr.empty())
    {
        proxyTestOk_ = false;
        proxyTestStatus_ = utf8 ("请先输入代理地址");
        content_->repaint();
        return;
    }

    if (proxyProbeOverride)
    {
        const auto [ok, msg] = proxyProbeOverride (proxyStr);
        proxyTestOk_ = ok;
        proxyTestStatus_ = utf8 (msg);
        testingProxy_ = false;
        content_->repaint();
        return;
    }

    if (probeCancel_)
        probeCancel_->store (true);
    probeCancel_ = std::make_shared<std::atomic<bool>> (false);
    testingProxy_ = true;
    proxyTestStatus_ = utf8 ("正在测试连接…");
    proxyTestBtn_->setEnabled (false);
    content_->repaint();

    auto cancel = probeCancel_;
    auto alive = alive_;
    const juce::Component::SafePointer<SettingsDialog> safe (this);

    worker_.addJob ([safe, alive, cancel, proxyStr]
    {
        bool ok = false;
        juce::String msg;
        try
        {
            Http http (HttpSettings { proxyStr, 8000, 10000, 0 });
            const auto resp = http.get ("https://musical-artifacts.com/robots.txt", 65536, cancel.get());
            ok = (resp.status >= 200 && resp.status < 400);
            msg = ok ? (utf8 ("连接成功（HTTP ") + juce::String (resp.status) + utf8 ("）"))
                     : (utf8 ("返回异常状态码：") + juce::String (resp.status));
        }
        catch (const std::exception& e)
        {
            msg = utf8 ("连接失败：") + utf8 (e.what());
        }

        if (! alive->load() || cancel->load())
            return;

        juce::MessageManager::callAsync ([safe, ok, msg]
        {
            if (safe == nullptr)
                return;
            safe->testingProxy_ = false;
            safe->proxyTestOk_ = ok;
            safe->proxyTestStatus_ = msg;
            safe->proxyTestBtn_->setEnabled (true);
            safe->content_->repaint();
        });
    });
}

void SettingsDialog::browseDirectory (juce::TextEditor& target, const juce::String& title, bool validateKong)
{
    const juce::File initial (target.getText().trim());
    chooser_ = std::make_unique<juce::FileChooser> (title, initial);
    chooser_->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                           [this, &target, validateKong] (const juce::FileChooser& fc)
                           {
                               const auto f = fc.getResult();
                               if (f != juce::File())
                               {
                                   target.setText (f.getFullPathName(), false);
                                   if (validateKong)
                                       updateKongStatus();
                               }
                           });
}

void SettingsDialog::browseSoundFont()
{
    const juce::File initial (defaultSfEdit_->getText().trim());
    chooser_ = std::make_unique<juce::FileChooser> (utf8 ("选择默认 SoundFont"), initial, "*.sf2;*.sf3");
    chooser_->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                           [this] (const juce::FileChooser& fc)
                           {
                               const auto f = fc.getResult();
                               if (f != juce::File())
                                   defaultSfEdit_->setText (f.getFullPathName(), false);
                           });
}

void SettingsDialog::layoutCard()
{
    const int cw = std::clamp (getWidth() - 80, 520, 720);
    const int ch = std::clamp (getHeight() - 60, 460, 720);
    cardBounds_ = { (getWidth() - cw) / 2, (getHeight() - ch) / 2, cw, ch };

    const int headerH = 48;
    const int footerH = 54;
    viewport_->setBounds (cardBounds_.getX() + 1, cardBounds_.getY() + headerH,
                          cardBounds_.getWidth() - 2, std::max (120, cardBounds_.getHeight() - headerH - footerH));
    content_->layout (viewport_->getWidth() - 10);

    const int btnY = cardBounds_.getBottom() - 42;
    cancelBtn_->setBounds (cardBounds_.getRight() - 20 - 80, btnY, 80, 30);
    saveBtn_->setBounds (cancelBtn_->getX() - 88, btnY, 80, 30);
}

void SettingsDialog::resized()
{
    if (open_)
        layoutCard();
}

void SettingsDialog::paint (juce::Graphics& g)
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

    g.setColour (theme::col::text);
    g.setFont (theme::ui (15.0f, true));
    g.drawText (utf8 ("设置"), cardBounds_.getX() + 20, cardBounds_.getY() + 12, cardBounds_.getWidth() - 40, 26,
                juce::Justification::centredLeft, false);
    g.setColour (theme::col::line);
    g.fillRect (cardBounds_.getX() + 1, cardBounds_.getY() + 47, cardBounds_.getWidth() - 2, 1);
    g.fillRect (cardBounds_.getX() + 1, cardBounds_.getBottom() - 54, cardBounds_.getWidth() - 2, 1);
}

void SettingsDialog::mouseDown (const juce::MouseEvent&)
{
}

bool SettingsDialog::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress::escapeKey)
    {
        dismiss();
        return true;
    }
    return false;
}

} // namespace bl::ui
