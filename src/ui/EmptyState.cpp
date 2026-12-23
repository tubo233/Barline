#include "EmptyState.h"
#include "Theme.h"

namespace bl::ui
{

EmptyState::EmptyState()
{
    setTitle (juce::String::fromUTF8 ("空工程引导"));

    importBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("导入 MIDI"), IconKind::Import, ButtonStyle::Accent);
    importBtn_->setFontHeight (13.0f);
    importBtn_->setCornerRadius (5.0f);
    importBtn_->onClickAction = [this] { if (onImportMidi) onImportMidi(); };
    addAndMakeVisible (*importBtn_);

    openBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("打开工程"), IconKind::Folder, ButtonStyle::Solid);
    openBtn_->setFontHeight (13.0f);
    openBtn_->setCornerRadius (5.0f);
    openBtn_->onClickAction = [this] { if (onOpenProject) onOpenProject(); };
    addAndMakeVisible (*openBtn_);

    newBtn_ = std::make_unique<FlatButton> (juce::String::fromUTF8 ("新建空工程"), IconKind::NewFile, ButtonStyle::Solid);
    newBtn_->setFontHeight (13.0f);
    newBtn_->setCornerRadius (5.0f);
    newBtn_->onClickAction = [this] { if (onNewProject) onNewProject(); };
    addAndMakeVisible (*newBtn_);
}

void EmptyState::resized()
{
    const int btnW = 136;
    const int btnH = 38;
    const int gap = 14;
    const int totalW = btnW * 3 + gap * 2;
    const int x0 = (getWidth() - totalW) / 2;
    const int y = getHeight() / 2 - 4;
    importBtn_->setBounds (x0, y, btnW, btnH);
    openBtn_->setBounds (x0 + btnW + gap, y, btnW, btnH);
    newBtn_->setBounds (x0 + (btnW + gap) * 2, y, btnW, btnH);
}

void EmptyState::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::window);

    const int cy = getHeight() / 2;
    g.setColour (theme::col::text);
    g.setFont (theme::ui (22.0f, true));
    g.drawText (juce::String::fromUTF8 ("开始编曲"), 0, cy - 68, getWidth(), 30, juce::Justification::centred, false);

    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (13.0f));
    g.drawText (juce::String::fromUTF8 ("选择一种方式打开工程，或直接将 .mid、.barline、.sf2、.sfz、.wav 文件拖入窗口"),
                24, cy + 48, getWidth() - 48, 22, juce::Justification::centred, true);
}

} // namespace bl::ui
