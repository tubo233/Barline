// Non-modal Settings overlay: audio device selector (JUCE), sound directory, Kong Audio validation,
// default SoundFont, proxy modes with test button, and autosave toggle.
#pragma once

#include "AppContext.h"
#include "controls/Controls.h"

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <functional>
#include <memory>

namespace bl::ui
{

class SettingsDialog : public juce::Component
{
public:
    enum class ProxyMode { System, Direct, Custom };

    explicit SettingsDialog (AppContext& ctx);
    ~SettingsDialog() override;

    void open (juce::AudioDeviceManager* deviceManager = nullptr);
    void dismiss();
    bool isOpen() const { return open_; }

    // Called after settings have been validated and saved.
    std::function<void (const juce::String& message, bool isError)> onNotify;
    std::function<void()> onSaved;
    // Optional proxy probe override for automated tests (never hits network).
    std::function<std::pair<bool, std::string> (const std::string& proxy)> proxyProbeOverride;

    // Helpers for unit tests & programmatic verification.
    void setValues (const Settings& s);
    Settings collectValues() const;
    bool saveNow();
    void updateKongStatus();
    juce::String kongStatusText() const { return kongStatus_; }
    bool kongValid() const { return kongValid_; }
    ProxyMode proxyMode() const { return proxyMode_; }
    void setProxyMode (ProxyMode mode, const juce::String& customUrl = {});
    void testProxyConnection();
    juce::String proxyTestResult() const { return proxyTestStatus_; }

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    class ContentComponent;

    void layoutCard();
    void browseDirectory (juce::TextEditor& target, const juce::String& title, bool validateKong);
    void browseSoundFont();
    void applyProxyFieldState();

    AppContext& ctx_;
    juce::AudioDeviceManager* deviceManager_ = nullptr;
    bool open_ = false;
    bool kongValid_ = false;
    juce::String kongStatus_;
    ProxyMode proxyMode_ = ProxyMode::System;
    bool testingProxy_ = false;
    juce::String proxyTestStatus_;
    bool proxyTestOk_ = false;

    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>> (true);
    std::shared_ptr<std::atomic<bool>> probeCancel_;
    juce::ThreadPool worker_ { juce::ThreadPoolOptions{}.withThreadName ("Barline proxy test").withNumberOfThreads (1) };

    juce::Rectangle<int> cardBounds_;
    std::unique_ptr<juce::Viewport> viewport_;
    std::unique_ptr<ContentComponent> content_;
    std::unique_ptr<FlatButton> saveBtn_;
    std::unique_ptr<FlatButton> cancelBtn_;
    std::unique_ptr<juce::FileChooser> chooser_;

    // Controls hosted inside ContentComponent.
    std::unique_ptr<juce::AudioDeviceSelectorComponent> deviceSelector_;
    std::unique_ptr<juce::TextEditor> soundDirEdit_;
    std::unique_ptr<FlatButton> soundDirBtn_;
    std::unique_ptr<juce::TextEditor> kongRootEdit_;
    std::unique_ptr<FlatButton> kongRootBtn_;
    std::unique_ptr<FlatButton> kongClearBtn_;
    std::unique_ptr<juce::TextEditor> defaultSfEdit_;
    std::unique_ptr<FlatButton> defaultSfBtn_;
    std::unique_ptr<FlatButton> defaultSfResetBtn_;
    std::unique_ptr<FlatButton> proxySysBtn_;
    std::unique_ptr<FlatButton> proxyDirectBtn_;
    std::unique_ptr<FlatButton> proxyCustomBtn_;
    std::unique_ptr<juce::TextEditor> proxyUrlEdit_;
    std::unique_ptr<FlatButton> proxyTestBtn_;
    std::unique_ptr<juce::ToggleButton> autosaveToggle_;
};

} // namespace bl::ui
