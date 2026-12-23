#include "SoundPanel.h"
#include "Theme.h"
#include "UiHelpers.h"
#include "core/Analysis.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace bl::ui
{

namespace
{

std::string soundKey (const SoundRef& r)
{
    return r.library + '\n' + r.preset;
}

class LiveSoundPanelBackend final : public SoundPanelBackend
{
public:
    explicit LiveSoundPanelBackend (Services& s) : services_ (s) {}

    std::vector<SoundInfo> allSounds() const override
    {
        return services_.bank().all();
    }

    std::vector<SoundInfo> searchSounds (const std::string& query, std::optional<Family> family) const override
    {
        return services_.bank().search (query, family, 2000);
    }

    std::vector<SoundInfo> suggestionsFor (const Track& track) const override
    {
        return services_.bank().suggestionsFor (track);
    }

    std::optional<SoundInfo> soundInfo (const SoundRef& ref) const override
    {
        return services_.bank().info (ref);
    }

    std::string soundDisplayName (const SoundRef& ref) const override
    {
        return services_.bank().displayName (ref);
    }

    const std::vector<SoundPack>& catalog() const override
    {
        return services_.catalog();
    }

    std::vector<InstalledPack> installedPacks() const override
    {
        return services_.installer().installed();
    }

    std::vector<Transfer> transfers() const override
    {
        return services_.installer().transfers();
    }

    void startDownload (const SoundPack& pack) override
    {
        services_.installer().start (pack);
    }

    void cancelDownload (const std::string& packId) override
    {
        services_.installer().cancel (packId);
    }

    void uninstallPack (const std::string& packId) override
    {
        services_.installer().uninstall (packId);
    }

    OnlineResult searchOnlinePacks (const OnlineSearch& query, const std::atomic<bool>* cancel) override
    {
        Http http (HttpSettings { services_.settings.proxy });
        return searchOnline (http, query, cancel);
    }

    void setCallbacks (std::function<void()> onProgress,
                       std::function<void()> onInstalledChanged,
                       std::function<void()> onBankChanged) override
    {
        services_.installer().onProgress = std::move (onProgress);
        services_.installer().onInstalledChanged = std::move (onInstalledChanged);
        services_.bank().setChangeCallback (std::move (onBankChanged));
    }

    void clearCallbacks() override
    {
        services_.installer().onProgress = {};
        services_.installer().onInstalledChanged = {};
        services_.bank().setChangeCallback ({});
    }

private:
    Services& services_;
};

// Null-safe placeholder backend used in tests without Services.
class EmptySoundPanelBackend final : public SoundPanelBackend
{
public:
    std::vector<SoundInfo> allSounds() const override { return {}; }
    std::vector<SoundInfo> searchSounds (const std::string&, std::optional<Family>) const override { return {}; }
    std::vector<SoundInfo> suggestionsFor (const Track&) const override { return {}; }
    std::optional<SoundInfo> soundInfo (const SoundRef&) const override { return std::nullopt; }
    std::string soundDisplayName (const SoundRef& ref) const override { return ref.preset; }
    const std::vector<SoundPack>& catalog() const override { static const std::vector<SoundPack> kEmpty; return kEmpty; }
    std::vector<InstalledPack> installedPacks() const override { return {}; }
    std::vector<Transfer> transfers() const override { return {}; }
    void startDownload (const SoundPack&) override {}
    void cancelDownload (const std::string&) override {}
    void uninstallPack (const std::string&) override {}
    OnlineResult searchOnlinePacks (const OnlineSearch&, const std::atomic<bool>*) override { return {}; }
    void setCallbacks (std::function<void()>, std::function<void()>, std::function<void()>) override {}
    void clearCallbacks() override {}
};

bool isAcceptedDropFile (const std::filesystem::path& p)
{
    std::error_code ec;
    if (std::filesystem::is_directory (p, ec))
        return true;
    return hasAnyExtension (p, { ".sf2", ".sf3", ".sfz", ".wav", ".flac" });
}

juce::Colour transferStateColour (Transfer::State st)
{
    switch (st)
    {
        case Transfer::State::Queued:    return theme::col::textMid;
        case Transfer::State::Running:   return theme::col::accent;
        case Transfer::State::Verifying: return theme::col::agent;
        case Transfer::State::Done:      return theme::col::play;
        case Transfer::State::Failed:    return theme::col::danger;
        case Transfer::State::Cancelled: return theme::col::warning;
    }
    return theme::col::textMid;
}

} // namespace

// ---------------------------------------------------------------- InstalledListModel
class SoundPanel::InstalledListModel final : public juce::ListBoxModel
{
public:
    explicit InstalledListModel (SoundPanel& owner) : owner_ (owner) {}

    int getNumRows() override
    {
        return static_cast<int> (owner_.filteredSounds_.size());
    }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (row < 0 || row >= static_cast<int> (owner_.filteredSounds_.size()))
            return;
        const auto& s = owner_.filteredSounds_[static_cast<std::size_t> (row)];
        const bool rec = owner_.isRecommendedSound (s.ref);

        g.fillAll (selected ? theme::col::controlActive
                            : (row % 2 == 0 ? theme::col::laneA : theme::col::laneB));
        if (selected)
        {
            g.setColour (theme::col::accent);
            g.fillRect (0, 0, 3, height);
        }

        const int pad = 8;
        int rightEdge = width - pad;

        if (rec)
        {
            const juce::Rectangle<float> badge (static_cast<float> (rightEdge - 36), 6.0f, 36.0f, 16.0f);
            drawPillBadge (g, badge, utf8 ("推荐"),
                           theme::col::accent.withAlpha (0.20f),
                           theme::col::accent.withAlpha (0.65f),
                           theme::col::accent, 10.0f);
            rightEdge -= 42;
        }

        const juce::String name = utf8 (s.name);
        g.setColour (selected ? theme::col::text : theme::col::text);
        g.setFont (theme::ui (12.0f, rec));
        g.drawText (name, pad, 4, std::max (60, rightEdge - pad), 18, juce::Justification::centredLeft, true);

        juce::String meta = utf8 (s.source);
        if (! s.articulation.empty())
            meta += utf8 (" · ") + utf8 (s.articulation);
        meta += utf8 (" · ") + formatRangeZh (s.low, s.high, s.drum);

        g.setColour (theme::col::textDim);
        g.setFont (theme::ui (10.5f));
        g.drawText (meta, pad, 22, std::max (60, width - pad * 2), 16, juce::Justification::centredLeft, true);

        g.setColour (theme::col::lineSoft);
        g.fillRect (0, height - 1, width, 1);
    }

    void listBoxItemClicked (int row, const juce::MouseEvent&) override
    {
        owner_.selectedInstalledRow_ = row;
        owner_.updateActionButtons();
        owner_.previewSoundAt (row);
    }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        owner_.selectedInstalledRow_ = row;
        if (row >= 0 && row < static_cast<int> (owner_.filteredSounds_.size()))
            owner_.applySound (owner_.filteredSounds_[static_cast<std::size_t> (row)].ref);
    }

    void selectedRowsChanged (int lastRowSelected) override
    {
        owner_.selectedInstalledRow_ = lastRowSelected;
        owner_.updateActionButtons();
    }

private:
    SoundPanel& owner_;
};

// ---------------------------------------------------------------- ArtListComponent
class SoundPanel::ArtListComponent final : public juce::Component
{
public:
    explicit ArtListComponent (SoundPanel& owner) : owner_ (owner) {}

    struct RowWidgets
    {
        int index = 0;
        juce::String name;
        juce::String soundLabel;
        bool selected = false;
        std::unique_ptr<FlatButton> swapBtn;
        std::unique_ptr<FlatButton> renameBtn;
        std::unique_ptr<FlatButton> deleteBtn;
    };

    void rebuild (const Track* track, int selectedArt, SoundPanelBackend& backend)
    {
        rows_.clear();
        if (track == nullptr)
        {
            setSize (getWidth(), 40);
            repaint();
            return;
        }

        const bool canDelete = track->arts.size() > 1;
        for (std::size_t i = 0; i < track->arts.size(); ++i)
        {
            RowWidgets rw;
            rw.index = static_cast<int> (i);
            const auto& art = track->arts[i];
            rw.name = art.name.empty() ? (utf8 ("技法 ") + juce::String (static_cast<int> (i) + 1)) : utf8 (art.name);
            rw.soundLabel = art.sound.empty()
                ? utf8 ("（未指定音色）")
                : utf8 (backend.soundDisplayName (art.sound));
            rw.selected = (static_cast<int> (i) == selectedArt);

            rw.swapBtn = std::make_unique<FlatButton> (utf8 ("换音色"), IconKind::None, ButtonStyle::Subtle);
            rw.swapBtn->setFontHeight (10.5f);
            rw.swapBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), idx = rw.index]
            {
                juce::MessageManager::callAsync ([safe, idx]
                {
                    if (safe != nullptr)
                    {
                        safe->selectArticulation (idx);
                        safe->setSubTab (SubTab::Installed);
                        safe->searchBox_->grabKeyboardFocus();
                    }
                });
            };
            addAndMakeVisible (*rw.swapBtn);

            rw.renameBtn = std::make_unique<FlatButton> (utf8 ("改名"), IconKind::None, ButtonStyle::Subtle);
            rw.renameBtn->setFontHeight (10.5f);
            rw.renameBtn->onClickAction = [this, idx = rw.index] { owner_.renameArticulationPrompt (idx); };
            addAndMakeVisible (*rw.renameBtn);

            rw.deleteBtn = std::make_unique<FlatButton> (utf8 ("删除"), IconKind::None, ButtonStyle::Danger);
            rw.deleteBtn->setFontHeight (10.5f);
            rw.deleteBtn->setEnabled (canDelete);
            rw.deleteBtn->onClickAction = [this, idx = rw.index] { owner_.removeArticulationPrompt (idx); };
            addAndMakeVisible (*rw.deleteBtn);

            rows_.push_back (std::move (rw));
        }

        const int totalH = std::max (40, static_cast<int> (rows_.size()) * kRowH);
        setSize (std::max (180, getWidth()), totalH);
        resized();
        repaint();
    }

    void resized() override
    {
        const int w = getWidth();
        for (std::size_t i = 0; i < rows_.size(); ++i)
        {
            const int y = static_cast<int> (i) * kRowH + 7;
            int rx = w - 6;
            rows_[i].deleteBtn->setBounds (rx - 38, y, 38, 22);
            rx -= 42;
            rows_[i].renameBtn->setBounds (rx - 38, y, 38, 22);
            rx -= 42;
            rows_[i].swapBtn->setBounds (rx - 48, y, 48, 22);
        }
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::col::well);
        if (rows_.empty())
        {
            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (11.5f));
            g.drawText (utf8 ("请先在时间线选择一条轨道"), getLocalBounds(), juce::Justification::centred, false);
            return;
        }

        for (std::size_t i = 0; i < rows_.size(); ++i)
        {
            const auto& r = rows_[i];
            const int y = static_cast<int> (i) * kRowH;
            g.setColour (r.selected ? theme::col::controlActive : (i % 2 == 0 ? theme::col::laneA : theme::col::laneB));
            g.fillRect (0, y, getWidth(), kRowH);
            if (r.selected)
            {
                g.setColour (theme::col::accent);
                g.fillRect (0, y, 3, kRowH);
            }

            const int textW = std::max (40, r.swapBtn->getX() - 14);
            g.setColour (r.selected ? theme::col::text : theme::col::textMid);
            g.setFont (theme::ui (11.5f, r.selected));
            g.drawText (r.name, 8, y + 3, textW, 16, juce::Justification::centredLeft, true);

            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (10.5f));
            g.drawText (r.soundLabel, 8, y + 19, textW, 15, juce::Justification::centredLeft, true);

            g.setColour (theme::col::lineSoft);
            g.fillRect (0, y + kRowH - 1, getWidth(), 1);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const int idx = e.y / kRowH;
        if (idx >= 0 && idx < static_cast<int> (rows_.size()))
        {
            owner_.selectArticulation (idx);
            owner_.previewArticulationAt (idx);
        }
    }

private:
    static constexpr int kRowH = 38;
    SoundPanel& owner_;
    std::vector<RowWidgets> rows_;
};

// ---------------------------------------------------------------- FreeContentComponent
class SoundPanel::FreeContentComponent final : public juce::Component
{
public:
    explicit FreeContentComponent (SoundPanel& owner) : owner_ (owner)
    {
        setOpaque (true);
    }

    struct PackCard
    {
        SoundPack pack;
        bool installed = false;
        InstalledPack instInfo;
        std::optional<Transfer> transfer;
        juce::Rectangle<int> bounds;
        std::unique_ptr<FlatButton> primaryBtn;
        std::unique_ptr<FlatButton> secondaryBtn;
    };

    struct HeaderEntry
    {
        juce::String title;
        juce::Rectangle<int> bounds;
    };

    void rebuild (int width)
    {
        headers_.clear();
        curatedCards_.clear();
        detailButtons_.clear();
        onlineCards_.clear();
        onlineHeaderBounds_ = {};
        detailBounds_ = {};

        const int w = std::max (220, width);
        int y = 6;

        // Group curated catalog by Family in canonical order.
        std::map<Family, std::vector<SoundPack>> grouped;
        const auto q = owner_.freeQuery_.trim().toStdString();
        const auto found = searchCatalog (owner_.catalogCache_, q);
        for (const auto& p : found)
            grouped[p.family].push_back (p);

        auto attachPackButtons = [this] (PackCard& card)
        {
            const std::string id = card.pack.id;
            const bool externalOnly = ! card.pack.externalPage.empty() || card.pack.files.empty();
            if (externalOnly && ! card.installed)
            {
                card.primaryBtn = std::make_unique<FlatButton> (utf8 ("打开网页"), IconKind::None, ButtonStyle::Solid);
                card.primaryBtn->setFontHeight (10.5f);
                const std::string url = card.pack.externalPage.empty() ? card.pack.page : card.pack.externalPage;
                card.primaryBtn->onClickAction = [this, url]
                {
                    if (owner_.onOpenUrl)
                        owner_.onOpenUrl (url);
                    else
                        openWebPage (url);
                };
                addAndMakeVisible (*card.primaryBtn);
                return;
            }

            if (card.installed)
            {
                card.primaryBtn = std::make_unique<FlatButton> (utf8 ("卸载"), IconKind::None, ButtonStyle::Danger);
                card.primaryBtn->setFontHeight (10.5f);
                card.primaryBtn->onClickAction = [this, id] { owner_.requestUninstall (id); };
                addAndMakeVisible (*card.primaryBtn);
                return;
            }

            if (card.transfer)
            {
                const auto st = card.transfer->state;
                if (st == Transfer::State::Queued || st == Transfer::State::Running || st == Transfer::State::Verifying)
                {
                    card.primaryBtn = std::make_unique<FlatButton> (utf8 ("取消"), IconKind::None, ButtonStyle::Danger);
                    card.primaryBtn->setFontHeight (10.5f);
                    card.primaryBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), id]
                    {
                        juce::MessageManager::callAsync ([safe, id]
                        {
                            if (safe != nullptr)
                            {
                                safe->backend_->cancelDownload (id);
                                safe->refreshTransfersOnly();
                            }
                        });
                    };
                    addAndMakeVisible (*card.primaryBtn);
                    return;
                }
                if (st == Transfer::State::Failed || st == Transfer::State::Cancelled)
                {
                    card.primaryBtn = std::make_unique<FlatButton> (utf8 ("重试"), IconKind::None, ButtonStyle::Accent);
                    card.primaryBtn->setFontHeight (10.5f);
                    card.primaryBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), pack = card.pack]
                    {
                        juce::MessageManager::callAsync ([safe, pack]
                        {
                            if (safe != nullptr)
                                safe->triggerDownloadPack (pack);
                        });
                    };
                    addAndMakeVisible (*card.primaryBtn);
                    return;
                }
            }

            card.primaryBtn = std::make_unique<FlatButton> (utf8 ("下载"), IconKind::None, ButtonStyle::Accent);
            card.primaryBtn->setFontHeight (10.5f);
            card.primaryBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), pack = card.pack]
            {
                juce::MessageManager::callAsync ([safe, pack]
                {
                    if (safe != nullptr)
                        safe->triggerDownloadPack (pack);
                });
            };
            addAndMakeVisible (*card.primaryBtn);
        };

        if (grouped.empty())
        {
            headers_.push_back ({ owner_.catalogCache_.empty() ? utf8 ("未找到精选音源目录（catalog.json）")
                                                                : utf8 ("没有匹配的精选音源"),
                                  { 8, y, w - 16, 26 } });
            y += 30;
        }
        else
        {
            for (Family f : kAllFamilies)
            {
                const auto git = grouped.find (f);
                if (git == grouped.end() || git->second.empty())
                    continue;
                headers_.push_back ({ familyLabelZh (f) + utf8 ("（") + juce::String (static_cast<int> (git->second.size())) + utf8 ("）"),
                                      { 8, y, w - 16, 22 } });
                y += 24;

                for (const auto& p : git->second)
                {
                    PackCard card;
                    card.pack = p;
                    if (const auto inst = owner_.findInstalled (p.id))
                    {
                        card.installed = true;
                        card.instInfo = *inst;
                    }
                    card.transfer = owner_.findTransfer (p.id);
                    const bool hasTransferExtra = card.transfer.has_value()
                        && (card.transfer->state != Transfer::State::Done || ! card.installed);
                    const int cardH = hasTransferExtra
                        ? (card.transfer->state == Transfer::State::Failed ? 80 : 68)
                        : 52;
                    card.bounds = { 8, y, w - 16, cardH };
                    attachPackButtons (card);
                    if (card.primaryBtn)
                        card.primaryBtn->setBounds (card.bounds.getRight() - 62, y + 10, 54, 24);
                    curatedCards_.push_back (std::move (card));
                    y += cardH + 5;
                }
                y += 4;
            }
        }

        // Selected pack detail panel.
        if (const auto detailPack = owner_.findPack (owner_.selectedPackId_))
        {
            const int dH = detailPack->curated ? 124 : 146;
            detailBounds_ = { 8, y + 4, w - 16, dH };

            const std::string linkUrl = ! detailPack->externalPage.empty() ? detailPack->externalPage : detailPack->page;
            if (! linkUrl.empty())
            {
                auto webBtn = std::make_unique<FlatButton> (utf8 ("打开网页"), IconKind::None, ButtonStyle::Solid);
                webBtn->setFontHeight (11.0f);
                webBtn->onClickAction = [this, linkUrl]
                {
                    if (owner_.onOpenUrl)
                        owner_.onOpenUrl (linkUrl);
                    else
                        openWebPage (linkUrl);
                };
                webBtn->setBounds (detailBounds_.getX() + 10, detailBounds_.getBottom() - 32, 82, 24);
                addAndMakeVisible (*webBtn);
                detailButtons_.push_back (std::move (webBtn));
            }
            if (! detailPack->licenseUrl.empty())
            {
                auto licBtn = std::make_unique<FlatButton> (utf8 ("许可说明"), IconKind::None, ButtonStyle::Subtle);
                licBtn->setFontHeight (11.0f);
                const std::string lUrl = detailPack->licenseUrl;
                licBtn->onClickAction = [this, lUrl]
                {
                    if (owner_.onOpenUrl)
                        owner_.onOpenUrl (lUrl);
                    else
                        openWebPage (lUrl);
                };
                licBtn->setBounds (detailBounds_.getX() + 98, detailBounds_.getBottom() - 32, 74, 24);
                addAndMakeVisible (*licBtn);
                detailButtons_.push_back (std::move (licBtn));
            }

            const bool isInst = owner_.findInstalled (detailPack->id).has_value();
            const auto detailTransfer = owner_.findTransfer (detailPack->id);
            const bool externalOnly = ! detailPack->externalPage.empty() || detailPack->files.empty();
            if (isInst)
            {
                auto unBtn = std::make_unique<FlatButton> (utf8 ("卸载"), IconKind::None, ButtonStyle::Danger);
                unBtn->setFontHeight (11.0f);
                unBtn->onClickAction = [this, id = detailPack->id] { owner_.requestUninstall (id); };
                unBtn->setBounds (detailBounds_.getRight() - 72, detailBounds_.getBottom() - 32, 62, 24);
                addAndMakeVisible (*unBtn);
                detailButtons_.push_back (std::move (unBtn));
            }
            else if (detailTransfer
                     && (detailTransfer->state == Transfer::State::Queued
                         || detailTransfer->state == Transfer::State::Running
                         || detailTransfer->state == Transfer::State::Verifying))
            {
                auto cBtn = std::make_unique<FlatButton> (utf8 ("取消"), IconKind::None, ButtonStyle::Danger);
                cBtn->setFontHeight (11.0f);
                cBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), id = detailPack->id]
                {
                    juce::MessageManager::callAsync ([safe, id]
                    {
                        if (safe != nullptr)
                        {
                            safe->backend_->cancelDownload (id);
                            safe->refreshTransfersOnly();
                        }
                    });
                };
                cBtn->setBounds (detailBounds_.getRight() - 72, detailBounds_.getBottom() - 32, 62, 24);
                addAndMakeVisible (*cBtn);
                detailButtons_.push_back (std::move (cBtn));
            }
            else if (! externalOnly)
            {
                const bool retry = detailTransfer
                    && (detailTransfer->state == Transfer::State::Failed
                        || detailTransfer->state == Transfer::State::Cancelled);
                auto dlBtn = std::make_unique<FlatButton> (utf8 (retry ? "重试" : "下载"), IconKind::None, ButtonStyle::Accent);
                dlBtn->setFontHeight (11.0f);
                dlBtn->onClickAction = [safe = juce::Component::SafePointer<SoundPanel> (&owner_), p = *detailPack]
                {
                    juce::MessageManager::callAsync ([safe, p]
                    {
                        if (safe != nullptr)
                            safe->triggerDownloadPack (p);
                    });
                };
                dlBtn->setBounds (detailBounds_.getRight() - 72, detailBounds_.getBottom() - 32, 62, 24);
                addAndMakeVisible (*dlBtn);
                detailButtons_.push_back (std::move (dlBtn));
            }

            y = detailBounds_.getBottom() + 10;
        }

        // Online search section below curated packs.
        onlineHeaderBounds_ = { 8, y + 6, w - 16, 118 };
        if (owner_.onlineQueryBox_)
        {
            owner_.onlineQueryBox_->setBounds (14, y + 32, std::max (80, w - 100), 24);
            addAndMakeVisible (*owner_.onlineQueryBox_);
        }
        if (owner_.onlineFormatBox_)
        {
            owner_.onlineFormatBox_->setBounds (w - 82, y + 32, 68, 24);
            addAndMakeVisible (*owner_.onlineFormatBox_);
        }
        if (owner_.onlineSearchBtn_)
        {
            owner_.onlineSearchBtn_->setBounds (14, y + 62, 72, 24);
            addAndMakeVisible (*owner_.onlineSearchBtn_);
        }
        if (owner_.onlineCancelBtn_)
        {
            owner_.onlineCancelBtn_->setBounds (92, y + 62, 58, 24);
            addChildComponent (*owner_.onlineCancelBtn_);
            owner_.onlineCancelBtn_->setVisible (owner_.onlineSearching_);
        }
        if (owner_.onlineUnclearToggle_)
        {
            owner_.onlineUnclearToggle_->setBounds (14, y + 92, w - 28, 24);
            addAndMakeVisible (*owner_.onlineUnclearToggle_);
        }
        y = onlineHeaderBounds_.getBottom() + 8;

        for (const auto& p : owner_.onlineResults_)
        {
            PackCard card;
            card.pack = p;
            if (const auto inst = owner_.findInstalled (p.id))
            {
                card.installed = true;
                card.instInfo = *inst;
            }
            card.transfer = owner_.findTransfer (p.id);
            const int cardH = card.transfer.has_value()
                ? (card.transfer->state == Transfer::State::Failed ? 98 : 88)
                : 76;
            card.bounds = { 8, y, w - 16, cardH };
            attachPackButtons (card);
            if (card.primaryBtn)
                card.primaryBtn->setBounds (card.bounds.getRight() - 72, y + 26, 64, 24);
            onlineCards_.push_back (std::move (card));
            y += cardH + 6;
        }

        setSize (w, std::max (200, y + 12));
        repaint();
    }

    int curatedCount() const { return static_cast<int> (curatedCards_.size()); }

    std::vector<juce::String> transferStatusTexts() const
    {
        std::vector<juce::String> out;
        auto collect = [&] (const std::vector<PackCard>& cards)
        {
            for (const auto& c : cards)
                if (c.transfer)
                    out.push_back (SoundPanel::transferStatusSummary (*c.transfer));
        };
        collect (curatedCards_);
        collect (onlineCards_);
        return out;
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::col::panel);

        for (const auto& h : headers_)
        {
            g.setColour (theme::col::textDim);
            g.setFont (theme::ui (11.0f, true));
            g.drawText (h.title, h.bounds, juce::Justification::centredLeft, true);
            g.setColour (theme::col::lineSoft);
            g.fillRect (h.bounds.getX(), h.bounds.getBottom() - 1, h.bounds.getWidth(), 1);
        }

        auto drawCard = [&] (const PackCard& c, bool isOnline)
        {
            const bool selected = (c.pack.id == owner_.selectedPackId_);
            const auto rf = c.bounds.toFloat();
            g.setColour (selected ? theme::col::controlActive : theme::col::laneB);
            g.fillRoundedRectangle (rf, 4.0f);
            g.setColour (selected ? theme::col::accent : (isOnline ? theme::col::warningBorder : theme::col::line));
            g.drawRoundedRectangle (rf.reduced (0.5f), 4.0f, 1.0f);

            const int leftX = c.bounds.getX() + 8;
            const int textW = std::max (60, (c.primaryBtn ? c.primaryBtn->getX() : c.bounds.getRight()) - leftX - 8);
            int ty = c.bounds.getY() + 6;

            if (isOnline || ! c.pack.curated)
            {
                const juce::Rectangle<float> warn (static_cast<float> (leftX), static_cast<float> (ty),
                                                   static_cast<float> (std::max (120, c.bounds.getWidth() - 16)), 17.0f);
                drawPillBadge (g, warn, utf8 ("许可由上传者填写，未经核实"),
                               theme::col::warningBg, theme::col::warningBorder, theme::col::warning, 10.0f);
                ty += 20;
            }

            g.setColour (theme::col::text);
            g.setFont (theme::ui (11.5f, true));
            g.drawText (utf8 (c.pack.name), leftX, ty, textW, 18, juce::Justification::centredLeft, true);
            ty += 18;

            juce::String meta;
            if (! c.pack.collection.empty())
                meta += utf8 (c.pack.collection) + utf8 (" · ");
            const juce::String lic = isOnline
                ? utf8 (c.pack.statedLicense.empty() ? "未注明" : c.pack.statedLicense)
                : utf8 (c.pack.license);
            meta += lic + utf8 (" · ") + formatBytes (c.installed && c.instInfo.bytes > 0 ? c.instInfo.bytes : c.pack.totalSize);
            if (c.installed)
                meta += utf8 (" · 已安装");

            g.setColour (c.installed ? theme::col::play : theme::col::textDim);
            g.setFont (theme::ui (10.5f));
            g.drawText (meta, leftX, ty, textW, 16, juce::Justification::centredLeft, true);
            ty += 18;

            if (c.transfer && (! c.installed || c.transfer->state != Transfer::State::Done))
            {
                const auto& t = *c.transfer;
                const auto col = transferStateColour (t.state);
                const double ratio = (t.total > 0) ? static_cast<double> (t.received) / static_cast<double> (t.total)
                                                   : (t.state == Transfer::State::Verifying ? 1.0 : 0.0);
                if (t.state == Transfer::State::Running || t.state == Transfer::State::Verifying
                    || t.state == Transfer::State::Queued)
                {
                    paintThemedProgress (g, { static_cast<float> (leftX), static_cast<float> (ty),
                                              static_cast<float> (c.bounds.getWidth() - 16), 5.0f },
                                         ratio, col);
                    ty += 7;
                }
                g.setColour (col);
                g.setFont (theme::ui (10.0f));
                g.drawText (SoundPanel::transferStatusSummary (t), leftX, ty, c.bounds.getWidth() - 16, 15,
                            juce::Justification::centredLeft, true);
            }
        };

        for (const auto& c : curatedCards_)
            drawCard (c, false);

        if (! detailBounds_.isEmpty())
        {
            if (const auto p = owner_.findPack (owner_.selectedPackId_))
            {
                const auto df = detailBounds_.toFloat();
                g.setColour (theme::col::well);
                g.fillRoundedRectangle (df, 4.0f);
                g.setColour (p->curated ? theme::col::accent.withAlpha (0.5f) : theme::col::warningBorder);
                g.drawRoundedRectangle (df.reduced (0.5f), 4.0f, 1.0f);

                const int x = detailBounds_.getX() + 10;
                const int tw = detailBounds_.getWidth() - 20;
                int dy = detailBounds_.getY() + 8;

                g.setColour (theme::col::text);
                g.setFont (theme::ui (12.0f, true));
                g.drawText (utf8 (p->name), x, dy, tw, 18, juce::Justification::centredLeft, true);
                dy += 20;

                if (! p->curated)
                {
                    drawPillBadge (g, { static_cast<float> (x), static_cast<float> (dy), static_cast<float> (tw), 18.0f },
                                   utf8 ("许可由上传者填写，未经核实"),
                                   theme::col::warningBg, theme::col::warningBorder, theme::col::warning, 10.0f);
                    dy += 21;
                }

                g.setColour (theme::col::textMid);
                g.setFont (theme::ui (10.5f));
                g.drawText (utf8 ("作者：") + utf8 (p->author.empty() ? "未知" : p->author)
                                + utf8 ("  ·  许可：") + utf8 (p->curated ? p->license : p->statedLicense),
                            x, dy, tw, 16, juce::Justification::centredLeft, true);
                dy += 18;

                g.setColour (theme::col::textDim);
                g.drawFittedText (utf8 (p->terms.empty() ? "请在使用前查阅许可说明与原网页。" : p->terms),
                                  x, dy, tw, 34, juce::Justification::topLeft, 2);
            }
        }

        if (! onlineHeaderBounds_.isEmpty())
        {
            const auto hf = onlineHeaderBounds_.toFloat();
            g.setColour (theme::col::bar);
            g.fillRoundedRectangle (hf, 4.0f);
            g.setColour (theme::col::line);
            g.drawRoundedRectangle (hf.reduced (0.5f), 4.0f, 1.0f);

            g.setColour (theme::col::text);
            g.setFont (theme::ui (11.5f, true));
            g.drawText (utf8 ("在线搜索（musical-artifacts.com）"),
                        onlineHeaderBounds_.getX() + 6, onlineHeaderBounds_.getY() + 6,
                        onlineHeaderBounds_.getWidth() - 12, 18, juce::Justification::centredLeft, true);

            if (owner_.onlineError_.isNotEmpty())
            {
                g.setColour (theme::col::danger);
                g.setFont (theme::ui (10.5f));
                g.drawText (owner_.onlineError_, 154, onlineHeaderBounds_.getY() + 62,
                            std::max (40, getWidth() - 166), 24, juce::Justification::centredLeft, true);
            }
            else if (owner_.onlineSearching_)
            {
                g.setColour (theme::col::agent);
                g.setFont (theme::ui (10.5f));
                g.drawText (utf8 ("正在搜索…"), 154, onlineHeaderBounds_.getY() + 62,
                            std::max (40, getWidth() - 166), 24, juce::Justification::centredLeft, true);
            }
        }

        for (const auto& c : onlineCards_)
            drawCard (c, true);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (const auto& c : curatedCards_)
            if (c.bounds.contains (e.getPosition()))
            {
                owner_.openPackDetailOrSelect (c.pack.id);
                return;
            }
        for (const auto& c : onlineCards_)
            if (c.bounds.contains (e.getPosition()))
            {
                owner_.openPackDetailOrSelect (c.pack.id);
                return;
            }
    }

private:
    SoundPanel& owner_;
    std::vector<HeaderEntry> headers_;
    std::vector<PackCard> curatedCards_;
    std::vector<PackCard> onlineCards_;
    juce::Rectangle<int> detailBounds_;
    std::vector<std::unique_ptr<FlatButton>> detailButtons_;
    juce::Rectangle<int> onlineHeaderBounds_;
};

// ---------------------------------------------------------------- SoundPanel
SoundPanel::SoundPanel (AppContext& ctx, std::shared_ptr<SoundPanelBackend> backend)
    : ctx_ (ctx)
{
    setTitle (utf8 ("音色面板"));
    setOpaque (true);

    if (backend)
        backend_ = std::move (backend);
    else if (ctx_.app != nullptr)
        backend_ = std::make_shared<LiveSoundPanelBackend> (*ctx_.app);
    else
        backend_ = std::make_shared<EmptySoundPanelBackend>();

    // Upper section: current track articulations.
    addArtBtn_ = std::make_unique<FlatButton> (utf8 ("+ 技法"), IconKind::None, ButtonStyle::Subtle);
    addArtBtn_->setFontHeight (11.0f);
    addArtBtn_->onClickAction = [this] { addArticulationPrompt(); };
    addAndMakeVisible (*addArtBtn_);

    artList_ = std::make_unique<ArtListComponent> (*this);
    artViewport_ = std::make_unique<juce::Viewport>();
    artViewport_->setScrollBarsShown (true, false);
    artViewport_->setViewedComponent (artList_.get(), false);
    addAndMakeVisible (*artViewport_);

    // Sub-tabs + Add My Sound.
    installedTabBtn_ = std::make_unique<FlatButton> (utf8 ("已安装"), IconKind::None, ButtonStyle::Subtle);
    installedTabBtn_->setCornerRadius (3.0f);
    installedTabBtn_->onClickAction = [this] { setSubTab (SubTab::Installed); };
    addAndMakeVisible (*installedTabBtn_);

    freeTabBtn_ = std::make_unique<FlatButton> (utf8 ("免费音源"), IconKind::None, ButtonStyle::Subtle);
    freeTabBtn_->setCornerRadius (3.0f);
    freeTabBtn_->onClickAction = [this] { setSubTab (SubTab::Free); };
    addAndMakeVisible (*freeTabBtn_);

    addSoundBtn_ = std::make_unique<FlatButton> (utf8 ("添加我的音色"), IconKind::None, ButtonStyle::Accent);
    addSoundBtn_->setFontHeight (11.0f);
    addSoundBtn_->onClickAction = [this]
    {
        if (onOpenAddSound)
            onOpenAddSound ({});
    };
    addAndMakeVisible (*addSoundBtn_);

    // Installed section.
    searchBox_ = std::make_unique<juce::TextEditor>();
    searchBox_->setFont (theme::ui (12.0f));
    searchBox_->setTextToShowWhenEmpty (utf8 ("搜索音色（长笛 / flute / erhu）"), theme::col::textDim);
    searchBox_->onTextChange = [this]
    {
        installedQuery_ = searchBox_->getText();
        rebuildInstalledList();
    };
    addAndMakeVisible (*searchBox_);

    sourceFilter_ = std::make_unique<juce::ComboBox>();
    sourceFilter_->onChange = [this]
    {
        const int id = sourceFilter_->getSelectedId();
        if (id <= 1)
            installedSourceFilter_.clear();
        else if (id - 2 < static_cast<int> (availableSources_.size()))
            installedSourceFilter_ = utf8 (availableSources_[static_cast<std::size_t> (id - 2)]);
        rebuildInstalledList();
    };
    addAndMakeVisible (*sourceFilter_);

    familyFilter_ = std::make_unique<juce::ComboBox>();
    familyFilter_->addItem (utf8 ("全部家族"), 1);
    for (std::size_t i = 0; i < kAllFamilies.size(); ++i)
        familyFilter_->addItem (familyLabelZh (kAllFamilies[i]), static_cast<int> (i) + 2);
    familyFilter_->setSelectedId (1, juce::dontSendNotification);
    familyFilter_->onChange = [this]
    {
        const int id = familyFilter_->getSelectedId();
        if (id <= 1)
            installedFamilyFilter_.reset();
        else
            installedFamilyFilter_ = kAllFamilies[static_cast<std::size_t> (id - 2)];
        rebuildInstalledList();
    };
    addAndMakeVisible (*familyFilter_);

    installedModel_ = std::make_unique<InstalledListModel> (*this);
    installedList_ = std::make_unique<juce::ListBox> ("installed_sounds", installedModel_.get());
    installedList_->setRowHeight (42);
    installedList_->setColour (juce::ListBox::backgroundColourId, theme::col::well);
    installedList_->setColour (juce::ListBox::outlineColourId, theme::col::line);
    addAndMakeVisible (*installedList_);

    previewSoundBtn_ = std::make_unique<FlatButton> (utf8 ("试听"), IconKind::Play, ButtonStyle::Solid);
    previewSoundBtn_->onClickAction = [this] { previewSoundAt (selectedInstalledRow_); };
    addAndMakeVisible (*previewSoundBtn_);

    useSoundBtn_ = std::make_unique<FlatButton> (utf8 ("使用"), IconKind::None, ButtonStyle::Accent);
    useSoundBtn_->onClickAction = [this] { applySelectedInstalled(); };
    addAndMakeVisible (*useSoundBtn_);

    // Free section.
    freeSearchBox_ = std::make_unique<juce::TextEditor>();
    freeSearchBox_->setFont (theme::ui (12.0f));
    freeSearchBox_->setTextToShowWhenEmpty (utf8 ("筛选精选音源（如 钢琴 / 弦乐 / harp）"), theme::col::textDim);
    freeSearchBox_->onTextChange = [this]
    {
        freeQuery_ = freeSearchBox_->getText();
        rebuildFreeSection();
    };
    addChildComponent (*freeSearchBox_);

    onlineQueryBox_ = std::make_unique<juce::TextEditor>();
    onlineQueryBox_->setFont (theme::ui (11.5f));
    onlineQueryBox_->setTextToShowWhenEmpty (utf8 ("关键词，如 flute / erhu"), theme::col::textDim);
    onlineQueryBox_->onTextChange = [this] { onlineQuery_ = onlineQueryBox_->getText(); };
    onlineQueryBox_->onReturnKey = [this] { runOnlineSearch(); };

    onlineFormatBox_ = std::make_unique<juce::ComboBox>();
    onlineFormatBox_->addItem ("SF2", 1);
    onlineFormatBox_->addItem ("SF3", 2);
    onlineFormatBox_->addItem ("SFZ", 3);
    onlineFormatBox_->setSelectedId (1, juce::dontSendNotification);
    onlineFormatBox_->onChange = [this]
    {
        const int id = onlineFormatBox_->getSelectedId();
        onlineFormat_ = id == 2 ? "sf3" : (id == 3 ? "sfz" : "sf2");
    };

    onlineSearchBtn_ = std::make_unique<FlatButton> (utf8 ("搜索"), IconKind::None, ButtonStyle::Accent);
    onlineSearchBtn_->setFontHeight (11.0f);
    onlineSearchBtn_->onClickAction = [this] { runOnlineSearch(); };

    onlineCancelBtn_ = std::make_unique<FlatButton> (utf8 ("取消"), IconKind::None, ButtonStyle::Danger);
    onlineCancelBtn_->setFontHeight (11.0f);
    onlineCancelBtn_->onClickAction = [this]
    {
        if (onlineCancel_)
            onlineCancel_->store (true);
        onlineSearching_ = false;
        rebuildFreeSection();
    };

    onlineUnclearToggle_ = std::make_unique<juce::ToggleButton> (utf8 ("显示 0 个许可不清楚的结果"));
    onlineUnclearToggle_->onClick = [this]
    {
        showUnclear_ = onlineUnclearToggle_->getToggleState();
        if (onlineQuery_.trim().isNotEmpty())
            runOnlineSearch();
    };

    freeContent_ = std::make_unique<FreeContentComponent> (*this);
    freeViewport_ = std::make_unique<juce::Viewport>();
    freeViewport_->setScrollBarsShown (true, false);
    freeViewport_->setViewedComponent (freeContent_.get(), false);
    addChildComponent (*freeViewport_);

    auto wireCallbacks = [this]
    {
        const juce::Component::SafePointer<SoundPanel> safe (this);
        backend_->setCallbacks (
            [safe]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                        safe->refreshTransfersOnly();
                });
            },
            [safe]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                    {
                        if (safe->ctx_.app != nullptr)
                            safe->ctx_.app->apply();
                        safe->refreshAll();
                    }
                });
            },
            [safe]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                        safe->refreshAll();
                });
            });
    };
    wireCallbacks();

    ctx_.addChangeListener (this);
    sessionToken_ = ctx_.session.addListener ([this] (const Change& ch) { onSessionChanged (ch); });

    setSubTab (SubTab::Installed);
    refreshAll();
}

SoundPanel::~SoundPanel()
{
    stopTimer();
    alive_->store (false);
    if (onlineCancel_)
        onlineCancel_->store (true);
    onlineWorker_.removeAllJobs (true, 5000);
    if (backend_)
        backend_->clearCallbacks();
    ctx_.session.removeListener (sessionToken_);
    ctx_.removeChangeListener (this);
}

void SoundPanel::setBackend (std::shared_ptr<SoundPanelBackend> backend)
{
    if (backend_)
        backend_->clearCallbacks();
    backend_ = backend ? std::move (backend) : std::make_shared<EmptySoundPanelBackend>();
    const juce::Component::SafePointer<SoundPanel> safe (this);
    backend_->setCallbacks (
        [safe]
        {
            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                    safe->refreshTransfersOnly();
            });
        },
        [safe]
        {
            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                {
                    if (safe->ctx_.app != nullptr)
                        safe->ctx_.app->apply();
                    safe->refreshAll();
                }
            });
        },
        [safe]
        {
            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                    safe->refreshAll();
            });
        });
    refreshAll();
}

void SoundPanel::setSubTab (SubTab tab)
{
    subTab_ = tab;
    const bool inst = (tab == SubTab::Installed);
    installedTabBtn_->setToggleState (inst, juce::dontSendNotification);
    freeTabBtn_->setToggleState (! inst, juce::dontSendNotification);

    searchBox_->setVisible (inst);
    sourceFilter_->setVisible (inst);
    familyFilter_->setVisible (inst);
    installedList_->setVisible (inst);
    previewSoundBtn_->setVisible (inst);
    useSoundBtn_->setVisible (inst);

    freeSearchBox_->setVisible (! inst);
    freeViewport_->setVisible (! inst);

    if (! inst)
        rebuildFreeSection();
    resized();
    repaint();
}

void SoundPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    rebuildArticulations();
    rebuildInstalledList();
    repaint();
}

void SoundPanel::onSessionChanged (const Change&)
{
    rebuildArticulations();
    rebuildInstalledList();
    repaint();
}

void SoundPanel::refreshAll()
{
    allSoundsCache_ = backend_->allSounds();
    catalogCache_ = backend_->catalog();
    installedCache_ = backend_->installedPacks();
    transfersCache_ = backend_->transfers();

    rebuildArticulations();
    rebuildInstalledFilters();
    rebuildInstalledList();
    rebuildFreeSection();
    repaint();
}

void SoundPanel::refreshTransfersOnly()
{
    installedCache_ = backend_->installedPacks();
    transfersCache_ = backend_->transfers();
    rebuildFreeSection();
    repaint();
}

void SoundPanel::focusPackById (const std::string& packId)
{
    setSubTab (SubTab::Free);
    openPackDetailOrSelect (packId);
}

void SoundPanel::triggerDownloadPack (const SoundPack& pack)
{
    backend_->startDownload (pack);
    transfersCache_ = backend_->transfers();
    rebuildFreeSection();
    if (onNotify)
        onNotify (utf8 ("已开始下载：") + utf8 (pack.name), false);
}

void SoundPanel::rebuildArticulations()
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (tr && ! tr->arts.empty())
        selectedArt_ = std::clamp (selectedArt_, 0, static_cast<int> (tr->arts.size()) - 1);
    else
        selectedArt_ = 0;

    recommendedKeys_.clear();
    if (tr)
    {
        for (const auto& s : backend_->suggestionsFor (*tr))
            recommendedKeys_.insert (soundKey (s.ref));
    }

    addArtBtn_->setEnabled (tr != nullptr);
    artList_->rebuild (tr.get(), selectedArt_, *backend_);
    updateActionButtons();
    resized();
}

void SoundPanel::rebuildInstalledFilters()
{
    std::set<std::string> srcSet;
    for (const auto& s : allSoundsCache_)
        if (! s.source.empty())
            srcSet.insert (s.source);
    availableSources_.assign (srcSet.begin(), srcSet.end());

    const juce::String prev = installedSourceFilter_;
    sourceFilter_->clear (juce::dontSendNotification);
    sourceFilter_->addItem (utf8 ("全部来源"), 1);
    int selectId = 1;
    for (std::size_t i = 0; i < availableSources_.size(); ++i)
    {
        const auto label = utf8 (availableSources_[i]);
        sourceFilter_->addItem (label, static_cast<int> (i) + 2);
        if (label == prev)
            selectId = static_cast<int> (i) + 2;
    }
    sourceFilter_->setSelectedId (selectId, juce::dontSendNotification);
    if (selectId == 1)
        installedSourceFilter_.clear();
}

void SoundPanel::rebuildInstalledList()
{
    auto results = backend_->searchSounds (installedQuery_.trim().toStdString(), installedFamilyFilter_);
    if (installedSourceFilter_.isNotEmpty())
    {
        const std::string want = installedSourceFilter_.toStdString();
        std::erase_if (results, [&] (const SoundInfo& s) { return s.source != want; });
    }

    // Bubble recommended sounds to the top when no explicit query narrows the order.
    if (installedQuery_.trim().isEmpty() && ! recommendedKeys_.empty())
    {
        std::stable_sort (results.begin(), results.end(), [&] (const SoundInfo& a, const SoundInfo& b)
        {
            return recommendedKeys_.contains (soundKey (a.ref)) && ! recommendedKeys_.contains (soundKey (b.ref));
        });
    }

    filteredSounds_ = std::move (results);
    if (selectedInstalledRow_ >= static_cast<int> (filteredSounds_.size()))
        selectedInstalledRow_ = -1;
    installedList_->updateContent();
    installedList_->repaint();
    updateActionButtons();
}

void SoundPanel::rebuildFreeSection()
{
    onlineUnclearToggle_->setButtonText (
        utf8 ("显示 ") + juce::String (onlineHidden_) + utf8 (" 个许可不清楚的结果"));
    onlineUnclearToggle_->setToggleState (showUnclear_, juce::dontSendNotification);

    const int vpW = std::max (220, freeViewport_->getWidth() > 0 ? freeViewport_->getWidth() - 10 : getWidth() - 12);
    freeContent_->rebuild (vpW);
}

void SoundPanel::updateActionButtons()
{
    const auto p = ctx_.shown();
    const bool hasTrack = (p && ctx_.view.focusTrack != 0 && p->findTrack (ctx_.view.focusTrack) != nullptr);
    const bool hasRow = selectedInstalledRow_ >= 0 && selectedInstalledRow_ < static_cast<int> (filteredSounds_.size());
    previewSoundBtn_->setEnabled (hasRow);
    useSoundBtn_->setEnabled (hasRow && hasTrack);
}

bool SoundPanel::isRecommendedSound (const SoundRef& ref) const
{
    return recommendedKeys_.contains (soundKey (ref));
}

void SoundPanel::selectArticulation (int index)
{
    selectedArt_ = std::max (0, index);
    rebuildArticulations();
}

void SoundPanel::setInstalledQuery (const juce::String& query)
{
    installedQuery_ = query;
    searchBox_->setText (query, juce::dontSendNotification);
    rebuildInstalledList();
}

void SoundPanel::setInstalledSourceFilter (const juce::String& source)
{
    installedSourceFilter_ = source;
    rebuildInstalledFilters();
    rebuildInstalledList();
}

void SoundPanel::setInstalledFamilyFilter (std::optional<Family> family)
{
    installedFamilyFilter_ = family;
    familyFilter_->setSelectedId (family ? (static_cast<int> (*family) + 2) : 1, juce::dontSendNotification);
    if (installedFamilyFilter_.has_value())
    {
        for (std::size_t i = 0; i < kAllFamilies.size(); ++i)
            if (kAllFamilies[i] == *installedFamilyFilter_)
                familyFilter_->setSelectedId (static_cast<int> (i) + 2, juce::dontSendNotification);
    }
    rebuildInstalledList();
}

int SoundPanel::typicalPitchForTrack (const Track* track, const SoundInfo* info) const
{
    int lo = info ? info->low : 36;
    int hi = info ? info->high : 96;
    if (lo > hi)
        std::swap (lo, hi);

    if (track && ! track->notes.empty())
    {
        std::vector<int> pitches;
        pitches.reserve (std::min<std::size_t> (track->notes.size(), 256));
        const std::size_t step = std::max<std::size_t> (1, track->notes.size() / 256);
        for (std::size_t i = 0; i < track->notes.size(); i += step)
            pitches.push_back (track->notes[i].pitch);
        std::nth_element (pitches.begin(), pitches.begin() + static_cast<std::ptrdiff_t> (pitches.size() / 2), pitches.end());
        return std::clamp (pitches[pitches.size() / 2], lo, hi);
    }
    return std::clamp (60, lo, hi);
}

void SoundPanel::startPhrasePreview (const SoundRef& ref, int basePitch, bool drum)
{
    if (ref.empty())
        return;
    stopPhrasePreview();

    if (drum)
    {
        previewQueue_.push_back ({ ref, 36, 100, 0.22 });
        previewQueue_.push_back ({ ref, 38, 92, 0.22 });
        previewQueue_.push_back ({ ref, 42, 82, 0.18 });
    }
    else
    {
        const int p1 = std::clamp (basePitch, 24, 108);
        const int p2 = std::clamp (p1 + 4, 24, 108);
        const int p3 = std::clamp (p1 + 7, 24, 108);
        previewQueue_.push_back ({ ref, p1, 90, 0.24 });
        previewQueue_.push_back ({ ref, p2, 86, 0.24 });
        previewQueue_.push_back ({ ref, p3, 94, 0.36 });
    }

    // Play the first note immediately without modifying the document.
    const auto first = previewQueue_.front();
    previewQueue_.erase (previewQueue_.begin());
    ctx_.playback.previewSound (first.ref, first.pitch, first.velocity, first.seconds);
    if (! previewQueue_.empty())
        startTimer (180);
}

void SoundPanel::stopPhrasePreview()
{
    stopTimer();
    previewQueue_.clear();
}

void SoundPanel::timerCallback()
{
    if (previewQueue_.empty())
    {
        stopTimer();
        return;
    }
    const auto ev = previewQueue_.front();
    previewQueue_.erase (previewQueue_.begin());
    ctx_.playback.previewSound (ev.ref, ev.pitch, ev.velocity, ev.seconds);
    if (previewQueue_.empty())
        stopTimer();
}

void SoundPanel::previewSoundAt (int row)
{
    if (row < 0 || row >= static_cast<int> (filteredSounds_.size()))
        return;
    const auto& s = filteredSounds_[static_cast<std::size_t> (row)];
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    startPhrasePreview (s.ref, typicalPitchForTrack (tr.get(), &s), s.drum || (tr && tr->drum));
}

void SoundPanel::previewArticulationAt (int index)
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (! tr || index < 0 || index >= static_cast<int> (tr->arts.size()))
        return;
    const auto& art = tr->arts[static_cast<std::size_t> (index)];
    if (art.sound.empty())
        return;
    const auto info = backend_->soundInfo (art.sound);
    startPhrasePreview (art.sound, typicalPitchForTrack (tr.get(), info ? &*info : nullptr),
                        tr->drum || (info && info->drum));
}

bool SoundPanel::applySound (const SoundRef& ref)
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (! tr)
        return false;
    const int artIdx = std::clamp (selectedArt_, 0, std::max (0, static_cast<int> (tr->arts.size()) - 1));
    const auto res = ctx_.run ("set_sound", {
        { "track", tr->id },
        { "articulation", artIdx },
        { "sound", { { "library", ref.library }, { "preset", ref.preset } } }
    });
    const bool ok = res.value ("ok", false);
    if (ok && onNotify)
        onNotify (utf8 ("已应用音色：") + utf8 (backend_->soundDisplayName (ref)), false);
    return ok;
}

bool SoundPanel::applySelectedInstalled()
{
    if (selectedInstalledRow_ < 0 || selectedInstalledRow_ >= static_cast<int> (filteredSounds_.size()))
        return false;
    return applySound (filteredSounds_[static_cast<std::size_t> (selectedInstalledRow_)].ref);
}

void SoundPanel::addArticulationPrompt()
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (! tr || ! onShowTextInput)
        return;
    SoundRef initialSound = tr->arts.empty() ? SoundRef {} : tr->arts.back().sound;
    if (initialSound.empty() && ! filteredSounds_.empty())
        initialSound = filteredSounds_.front().ref;
    onShowTextInput (utf8 ("新增技法"), utf8 ("新技法"), [this, tid = tr->id, initialSound] (const juce::String& name)
    {
        ctx_.run ("add_articulation", {
            { "track", tid },
            { "name", name.toStdString() },
            { "sound", { { "library", initialSound.library }, { "preset", initialSound.preset } } }
        });
    });
}

void SoundPanel::renameArticulationPrompt (int index)
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (! tr || index < 0 || index >= static_cast<int> (tr->arts.size()) || ! onShowTextInput)
        return;
    const auto oldArt = tr->arts[static_cast<std::size_t> (index)];
    const juce::String initial = utf8 (oldArt.name);
    onShowTextInput (utf8 ("重命名技法"), initial, [this, tid = tr->id, index, oldArt] (const juce::String& newName)
    {
        if (newName.trim().isEmpty() || newName.trim().toStdString() == oldArt.name)
            return;
        ctx_.run ("rename_articulation", { { "track", tid }, { "articulation", index }, { "name", newName.trim().toStdString() } });
    });
}

void SoundPanel::removeArticulationPrompt (int index)
{
    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    if (! tr || tr->arts.size() <= 1 || index < 0 || index >= static_cast<int> (tr->arts.size()))
        return;

    int noteUsers = 0;
    for (const auto& n : tr->notes)
        if (n.art == index)
            ++noteUsers;
    int ctrlUsers = 0;
    for (const auto& c : tr->controls)
        if (c.art == index)
            ++ctrlUsers;

    if (noteUsers == 0 && ctrlUsers == 0)
    {
        ctx_.run ("remove_articulation", { { "track", tr->id }, { "articulation", index } });
        return;
    }

    if (! onShowChoices)
        return;

    std::vector<AsyncDialogOverlay::Choice> choices;
    for (std::size_t i = 0; i < tr->arts.size(); ++i)
    {
        if (static_cast<int> (i) == index)
            continue;
        const juce::String targetLabel = tr->arts[i].name.empty()
            ? (utf8 ("迁至技法 ") + juce::String (static_cast<int> (i) + 1))
            : (utf8 ("迁至：") + utf8 (tr->arts[i].name));
        choices.push_back ({ targetLabel, ButtonStyle::Solid,
                             [this, tid = tr->id, index, dst = static_cast<int> (i)]
                             {
                                 ctx_.run ("remove_articulation", {
                                     { "track", tid }, { "articulation", index }, { "move_to", dst }
                                 });
                             } });
    }
    choices.push_back ({ utf8 ("取消"), ButtonStyle::Subtle, {} });
    onShowChoices (utf8 ("删除正在使用的技法"),
                   utf8 ("有 ") + juce::String (noteUsers) + utf8 (" 个音符正在使用该技法，请选择迁移目标："),
                   std::move (choices));
}

void SoundPanel::setFreeQuery (const juce::String& query)
{
    freeQuery_ = query;
    freeSearchBox_->setText (query, juce::dontSendNotification);
    rebuildFreeSection();
}

int SoundPanel::curatedRowCount() const
{
    return freeContent_->curatedCount();
}

std::vector<juce::String> SoundPanel::visibleTransferStatusTexts() const
{
    return freeContent_->transferStatusTexts();
}

void SoundPanel::selectPack (const std::string& packId)
{
    selectedPackId_ = packId;
    rebuildFreeSection();
}

void SoundPanel::openPackDetailOrSelect (const std::string& packId)
{
    selectedPackId_ = (selectedPackId_ == packId) ? std::string() : packId;
    rebuildFreeSection();
}

std::optional<SoundPack> SoundPanel::findPack (const std::string& packId) const
{
    if (packId.empty())
        return std::nullopt;
    for (const auto& p : catalogCache_)
        if (p.id == packId)
            return p;
    for (const auto& p : onlineResults_)
        if (p.id == packId)
            return p;
    return std::nullopt;
}

std::optional<InstalledPack> SoundPanel::findInstalled (const std::string& packId) const
{
    for (const auto& inst : installedCache_)
        if (inst.pack.id == packId)
            return inst;
    return std::nullopt;
}

std::optional<Transfer> SoundPanel::findTransfer (const std::string& packId) const
{
    for (const auto& t : transfersCache_)
        if (t.packId == packId)
            return t;
    return std::nullopt;
}

juce::String SoundPanel::buildUninstallMessage (const InstalledPack& pack) const
{
    return utf8 ("确定卸载“") + utf8 (pack.pack.name) + utf8 ("”吗？\n\n将删除文件夹：")
        + utf8 (toUtf8 (pack.folder)) + utf8 ("\n占用空间：") + formatBytes (pack.bytes);
}

juce::String SoundPanel::transferStatusSummary (const Transfer& t)
{
    switch (t.state)
    {
        case Transfer::State::Queued:
            return utf8 ("排队中…");
        case Transfer::State::Running:
        {
            juce::String s = utf8 ("下载中 ");
            if (t.total > 0)
            {
                const int pct = static_cast<int> (std::clamp (
                    static_cast<double> (t.received) * 100.0 / static_cast<double> (t.total), 0.0, 100.0));
                s += juce::String (pct) + "%（" + formatBytes (t.received) + " / " + formatBytes (t.total) + "）";
            }
            else
            {
                s += formatBytes (t.received);
            }
            const auto speed = formatSpeed (t.bytesPerSecond);
            if (speed.isNotEmpty())
                s += utf8 (" · ") + speed;
            if (t.filesTotal > 1)
                s += utf8 (" · ") + juce::String (t.filesDone) + "/" + juce::String (t.filesTotal);
            return s;
        }
        case Transfer::State::Verifying:
            return utf8 ("正在校验文件…");
        case Transfer::State::Done:
            return utf8 ("已安装");
        case Transfer::State::Failed:
            return utf8 ("失败：") + utf8 (t.error.empty() ? "下载出错" : t.error);
        case Transfer::State::Cancelled:
            return utf8 ("已取消");
    }
    return {};
}

void SoundPanel::requestUninstall (const std::string& packId)
{
    const auto inst = findInstalled (packId);
    if (! inst)
        return;

    const juce::String body = buildUninstallMessage (*inst);
    if (! onShowChoices)
        return;

    onShowChoices (utf8 ("确认卸载音源"), body, {
        { utf8 ("卸载"), ButtonStyle::Danger, [this, packId] { handleConfirmUninstall (packId); } },
        { utf8 ("取消"), ButtonStyle::Subtle, {} }
    });
}

void SoundPanel::handleConfirmUninstall (const std::string& packId)
{
    try
    {
        backend_->uninstallPack (packId);
        refreshAll();
        if (onNotify)
            onNotify (utf8 ("已卸载音源包"), false);
    }
    catch (const std::exception& e)
    {
        if (onNotify)
            onNotify (utf8 (e.what()), true);
    }
}

void SoundPanel::setOnlineQuery (const juce::String& query, const std::string& format)
{
    onlineQuery_ = query;
    onlineFormat_ = format;
    onlineQueryBox_->setText (query, juce::dontSendNotification);
    onlineFormatBox_->setSelectedId (format == "sf3" ? 2 : (format == "sfz" ? 3 : 1), juce::dontSendNotification);
}

void SoundPanel::setShowUnclearResults (bool show)
{
    showUnclear_ = show;
    onlineUnclearToggle_->setToggleState (show, juce::dontSendNotification);
    rebuildFreeSection();
}

void SoundPanel::runOnlineSearch()
{
    if (onlineQuery_.trim().isEmpty())
    {
        onlineError_ = utf8 ("请输入关键词");
        rebuildFreeSection();
        return;
    }

    if (onlineCancel_)
        onlineCancel_->store (true);
    onlineCancel_ = std::make_shared<std::atomic<bool>> (false);
    const int gen = ++onlineGen_;
    onlineSearching_ = true;
    onlineError_.clear();
    rebuildFreeSection();

    OnlineSearch req;
    req.query = onlineQuery_.trim().toStdString();
    req.format = onlineFormat_;
    req.includeUnclear = showUnclear_;

    auto backend = backend_;
    auto cancel = onlineCancel_;
    auto alive = alive_;
    const juce::Component::SafePointer<SoundPanel> safe (this);

    onlineWorker_.addJob ([backend, cancel, alive, safe, gen, req]
    {
        OnlineResult res;
        juce::String err;
        try
        {
            res = backend->searchOnlinePacks (req, cancel.get());
        }
        catch (const std::exception& e)
        {
            err = utf8 (e.what());
        }

        if (! alive->load() || cancel->load())
            return;

        juce::MessageManager::callAsync ([safe, gen, res = std::move (res), err]
        {
            if (safe == nullptr || gen != safe->onlineGen_)
                return;
            safe->applyOnlineResultSyncForTest (res, err);
        });
    });
}

void SoundPanel::applyOnlineResultSyncForTest (const OnlineResult& result, const juce::String& error)
{
    onlineSearching_ = false;
    onlineError_ = error;
    if (error.isEmpty())
    {
        onlineResults_ = result.packs;
        onlineHidden_ = result.hidden;
    }
    rebuildFreeSection();
}

bool SoundPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isAcceptedDropFile (fromUtf8 (f.toStdString())))
            return true;
    return false;
}

void SoundPanel::filesDropped (const juce::StringArray& files, int, int)
{
    std::vector<std::filesystem::path> accepted;
    for (const auto& f : files)
    {
        auto p = fromUtf8 (f.toStdString());
        if (isAcceptedDropFile (p))
            accepted.push_back (std::move (p));
    }
    if (! accepted.empty() && onOpenAddSound)
        onOpenAddSound (accepted);
}

void SoundPanel::resized()
{
    const int w = getWidth();
    const int h = getHeight();
    const int pad = 8;

    const auto p = ctx_.shown();
    const auto tr = (p && ctx_.view.focusTrack != 0) ? p->findTrack (ctx_.view.focusTrack) : TrackPtr();
    const int artCount = tr ? static_cast<int> (tr->arts.size()) : 1;
    const int maxTrackH = std::max (92, std::min (210, h / 3));
    const int trackH = std::clamp (46 + std::max (1, artCount) * 38, 86, maxTrackH);
    trackCardBounds_ = { 0, 0, w, trackH };
    addArtBtn_->setBounds (w - pad - 58, 8, 58, 22);
    artViewport_->setBounds (pad, 36, std::max (80, w - pad * 2), std::max (40, trackH - 44));
    artList_->setSize (std::max (80, artViewport_->getWidth() - 8), std::max (40, artList_->getHeight()));

    subTabStripBounds_ = { 0, trackH, w, 34 };
    installedTabBtn_->setBounds (pad, trackH + 5, 62, 24);
    freeTabBtn_->setBounds (pad + 66, trackH + 5, 72, 24);
    addSoundBtn_->setBounds (w - pad - 96, trackH + 5, 96, 24);

    lowerBodyBounds_ = { 0, trackH + 34, w, std::max (40, h - trackH - 34) };

    if (subTab_ == SubTab::Installed)
    {
        int y = lowerBodyBounds_.getY() + 6;
        searchBox_->setBounds (pad, y, std::max (80, w - pad * 2), 26);
        y += 32;
        const int halfW = std::max (60, (w - pad * 2 - 6) / 2);
        sourceFilter_->setBounds (pad, y, halfW, 24);
        familyFilter_->setBounds (pad + halfW + 6, y, std::max (60, w - pad * 2 - halfW - 6), 24);
        y += 30;

        const int footerH = 38;
        installedList_->setBounds (pad, y, std::max (80, w - pad * 2), std::max (40, h - y - footerH));
        const int btnY = h - footerH + 6;
        previewSoundBtn_->setBounds (pad, btnY, 74, 26);
        useSoundBtn_->setBounds (pad + 82, btnY, std::max (80, w - pad * 2 - 82), 26);
    }
    else
    {
        int y = lowerBodyBounds_.getY() + 6;
        freeSearchBox_->setBounds (pad, y, std::max (80, w - pad * 2), 26);
        y += 32;
        freeViewport_->setBounds (0, y, w, std::max (40, h - y));
        freeContent_->rebuild (std::max (220, w - 10));
    }
}

void SoundPanel::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::panel);
    drawCurrentTrackCard (g, trackCardBounds_);

    g.setColour (theme::col::bar);
    g.fillRect (subTabStripBounds_);
    g.setColour (theme::col::line);
    g.fillRect (subTabStripBounds_.getX(), subTabStripBounds_.getBottom() - 1, subTabStripBounds_.getWidth(), 1);
    g.fillRect (trackCardBounds_.getX(), trackCardBounds_.getBottom() - 1, trackCardBounds_.getWidth(), 1);

    const auto& activeBtn = (subTab_ == SubTab::Installed) ? *installedTabBtn_ : *freeTabBtn_;
    g.setColour (theme::col::accent);
    g.fillRect (activeBtn.getX() + 6, subTabStripBounds_.getBottom() - 2, activeBtn.getWidth() - 12, 2);

    if (subTab_ == SubTab::Installed && filteredSounds_.empty())
        drawEmptyHint (g, installedList_->getBounds(), utf8 ("没有匹配的已安装音色"));
}

void SoundPanel::drawCurrentTrackCard (juce::Graphics& g, juce::Rectangle<int> area)
{
    g.setColour (theme::col::panel);
    g.fillRect (area);

    const auto p = ctx_.shown();
    const int idx = (p && ctx_.view.focusTrack != 0) ? p->trackIndex (ctx_.view.focusTrack) : -1;
    const auto tr = idx >= 0 ? p->tracks[static_cast<std::size_t> (idx)] : TrackPtr();

    if (tr)
    {
        const auto col = theme::track (trackColor (*p, idx));
        g.setColour (col);
        g.fillRect (0, area.getY(), 4, 34);
        g.setColour (theme::col::text);
        g.setFont (theme::ui (12.5f, true));
        g.drawText (utf8 (tr->name), 12, 8, std::max (60, addArtBtn_->getX() - 20), 22,
                    juce::Justification::centredLeft, true);
    }
    else
    {
        g.setColour (theme::col::textDim);
        g.setFont (theme::ui (12.0f, true));
        g.drawText (utf8 ("当前轨道（未选择）"), 12, 8, std::max (60, addArtBtn_->getX() - 20), 22,
                    juce::Justification::centredLeft, true);
    }
}

void SoundPanel::drawEmptyHint (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& text)
{
    g.setColour (theme::col::textDim);
    g.setFont (theme::ui (11.5f));
    g.drawText (text, area, juce::Justification::centred, true);
}

} // namespace bl::ui
