#include "MainWindow.h"
#include "Theme.h"
#include "core/Paths.h"

namespace bl::ui
{

MainWindow::MainWindow (AppContext& ctx, bool showWindow)
    : DocumentWindow ("Barline", theme::col::window, allButtons)
    , ctx_ (ctx)
{
    setUsingNativeTitleBar (true);
    setResizable (true, true);
    setResizeLimits (1100, 640, 7680, 4320);

    content_ = new MainComponent (ctx_);
    content_->onTitleChanged = [this] { updateWindowTitle(); };
    content_->onQuitRequested = [this] { closeButtonPressed(); };
    setContentOwned (content_, true);

    if (showWindow)
    {
        tooltips_ = std::make_unique<juce::TooltipWindow> (this, 450);
        restoreWindowGeometry();
        geometryRestored_ = true;
        setVisible (true);
        content_->grabKeyboardFocus();
    }
    updateWindowTitle();
}

MainWindow::~MainWindow()
{
    if (content_ != nullptr)
        saveWindowGeometry();
    tooltips_.reset();
}

void MainWindow::updateWindowTitle()
{
    juce::String name = juce::String::fromUTF8 ("未命名");
    if (const auto p = ctx_.session.project(); p && ! p->title.empty())
        name = juce::String::fromUTF8 (p->title.c_str());
    else if (! ctx_.currentFile.empty())
        name = juce::String::fromUTF8 (toUtf8 (ctx_.currentFile.stem()).c_str());

    if (ctx_.session.dirty())
        name += " *";
    setName (name + " - Barline");
}

void MainWindow::restoreWindowGeometry()
{
    if (ctx_.app != nullptr && ctx_.app->settings.window.is_object())
    {
        const auto& w = ctx_.app->settings.window;
        const int width = std::clamp (w.value ("width", 1440), 1100, 7680);
        const int height = std::clamp (w.value ("height", 860), 640, 4320);
        if (w.contains ("x") && w.contains ("y") && w["x"].is_number_integer() && w["y"].is_number_integer())
        {
            setBounds (w["x"].get<int>(), w["y"].get<int>(), width, height);
            return;
        }
        centreWithSize (width, height);
        return;
    }
    centreWithSize (1440, 860);
}

void MainWindow::saveWindowGeometry()
{
    if (ctx_.app == nullptr || ! geometryRestored_) // the first layout happens before the saved size is applied
        return;
    auto& w = ctx_.app->settings.window;
    if (! w.is_object())
        w = Json::object();
    const auto b = getBounds();
    w["x"] = b.getX();
    w["y"] = b.getY();
    w["width"] = b.getWidth();
    w["height"] = b.getHeight();
    if (content_ != nullptr)
        content_->savePanelSettings();
}

void MainWindow::resized()
{
    DocumentWindow::resized();
    saveWindowGeometry();
}

void MainWindow::moved()
{
    DocumentWindow::moved();
    saveWindowGeometry();
}

void MainWindow::closeButtonPressed()
{
    if (quitting_ || content_ == nullptr)
    {
        juce::JUCEApplication::getInstance()->quit();
        return;
    }
    content_->requestCloseWithPrompt ([this]
    {
        quitting_ = true;
        saveWindowGeometry();
        if (content_->onSaveSettings)
            content_->onSaveSettings();
        juce::JUCEApplication::getInstance()->quit();
    });
}

} // namespace bl::ui
