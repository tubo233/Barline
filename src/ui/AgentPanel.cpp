#include "AgentPanel.h"
#include "Theme.h"
#include "UiHelpers.h"
#include "core/Paths.h"

#include <algorithm>

namespace bl::ui
{

namespace
{

juce::String escapeTomlBackslashes (const juce::String& s)
{
    return s.replace ("\\", "\\\\");
}

juce::String historyActorText (const Actor& actor)
{
    if (actor.kind == Actor::Kind::Agent)
        return utf8 ("Agent · ") + utf8 (actor.name.empty() ? "CLI" : actor.name);
    return utf8 ("用户");
}

juce::String trackNamesForIds (const ProjectPtr& proj, const std::vector<Id>& ids)
{
    if (! proj || ids.empty())
        return {};
    juce::String out;
    int shown = 0;
    for (Id id : ids)
    {
        if (shown >= 3)
        {
            out += utf8 (" 等 ") + juce::String (static_cast<int> (ids.size())) + utf8 (" 轨");
            break;
        }
        if (const auto tr = proj->findTrack (id))
        {
            if (shown > 0)
                out += utf8 ("、");
            out += utf8 (tr->name);
            ++shown;
        }
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------- ContentComponent
class AgentPanel::ContentComponent final : public juce::Component
{
public:
    explicit ContentComponent (AgentPanel& owner) : owner_ (owner)
    {
        setOpaque (true);
    }

    struct RectBlock
    {
        juce::Rectangle<int> bounds;
        juce::Colour bg;
        juce::Colour border;
        juce::Colour stripe;
    };

    struct TextBlock
    {
        juce::Rectangle<int> bounds;
        juce::String text;
        juce::Colour colour;
        float fontSize = 11.5f;
        bool bold = false;
        bool multiline = false;
        bool code = false;
        juce::Justification just = juce::Justification::centredLeft;
    };

    struct HistoryRowHit
    {
        juce::Rectangle<int> bounds;
        std::size_t index = 0;
    };

    void rebuild (int width)
    {
        rects_.clear();
        texts_.clear();
        buttons_.clear();
        historyHits_.clear();
        draftSectionY_ = 0;

        const int w = std::max (240, width);
        const int pad = 8;
        const int cardW = w - pad * 2;
        int y = pad;

        // ---- Card 1: Connection & Mode
        {
            const bool isDraftMode = (owner_.ctx_.session.agentMode() == AgentMode::Draft);
            const bool hasErr = ! owner_.pipeError_.empty();
            const int cardH = hasErr ? 164 : 144;
            const juce::Rectangle<int> card (pad, y, cardW, cardH);
            rects_.push_back ({ card, theme::col::laneB, theme::col::line,
                                owner_.accessEnabled_ ? theme::col::agent : theme::col::textDim });

            texts_.push_back ({ { card.getX() + 12, y + 8, 120, 22 }, utf8 ("Agent 协作"),
                                theme::col::text, 12.5f, true });

            // Status pill on top right.
            const juce::String statusStr = owner_.accessEnabled_
                ? (utf8 ("连接数：") + juce::String (owner_.connections_))
                : utf8 ("已关闭");
            texts_.push_back ({ { card.getRight() - 96, y + 8, 86, 22 }, statusStr,
                                owner_.accessEnabled_ ? theme::col::agent : theme::col::textDim,
                                11.0f, true, false, false, juce::Justification::centredRight });

            auto asyncAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)] (std::function<void (AgentPanel&)> fn)
            {
                return [safe, fn = std::move (fn)]
                {
                    juce::MessageManager::callAsync ([safe, fn]
                    {
                        if (safe != nullptr)
                            fn (*safe);
                    });
                };
            };

            // Allow Agent toggle button.
            auto accessBtn = std::make_unique<FlatButton> (
                owner_.accessEnabled_ ? utf8 ("允许 Agent 连接：已开启") : utf8 ("允许 Agent 连接：已关闭"),
                IconKind::Agent,
                owner_.accessEnabled_ ? ButtonStyle::Agent : ButtonStyle::Solid);
            accessBtn->setToggleState (owner_.accessEnabled_, juce::dontSendNotification);
            accessBtn->setFontHeight (11.5f);
            accessBtn->onClickAction = asyncAction ([] (AgentPanel& p) { p.setAgentAccessEnabled (! p.accessEnabled_, true); });
            accessBtn->setBounds (card.getX() + 12, y + 36, cardW - 24, 28);
            addAndMakeVisible (*accessBtn);
            buttons_.push_back (std::move (accessBtn));

            int my = y + 72;
            if (hasErr)
            {
                texts_.push_back ({ { card.getX() + 12, my, cardW - 24, 18 },
                                    utf8 (owner_.pipeError_), theme::col::danger, 10.5f, false });
                my += 20;
            }

            // Mode segmented buttons.
            const int halfW = (cardW - 28) / 2;
            auto directBtn = std::make_unique<FlatButton> (utf8 ("直接生效"), IconKind::None,
                                                           isDraftMode ? ButtonStyle::Solid : ButtonStyle::Agent);
            directBtn->setToggleState (! isDraftMode, juce::dontSendNotification);
            directBtn->setFontHeight (11.5f);
            directBtn->onClickAction = asyncAction ([] (AgentPanel& p) { p.setAgentMode (AgentMode::Direct); });
            directBtn->setBounds (card.getX() + 12, my, halfW, 26);
            addAndMakeVisible (*directBtn);
            buttons_.push_back (std::move (directBtn));

            auto draftModeBtn = std::make_unique<FlatButton> (utf8 ("先放草稿"), IconKind::None,
                                                              isDraftMode ? ButtonStyle::Agent : ButtonStyle::Solid);
            draftModeBtn->setToggleState (isDraftMode, juce::dontSendNotification);
            draftModeBtn->setFontHeight (11.5f);
            draftModeBtn->onClickAction = asyncAction ([] (AgentPanel& p) { p.setAgentMode (AgentMode::Draft); });
            draftModeBtn->setBounds (card.getX() + 16 + halfW, my, cardW - 28 - halfW, 26);
            addAndMakeVisible (*draftModeBtn);
            buttons_.push_back (std::move (draftModeBtn));

            const juce::String desc = isDraftMode
                ? utf8 ("修改进入独立草稿分支，由你对比原版和草稿后决定采用或放弃。")
                : utf8 ("修改立即写入当前工程并记录在历史中，可逐步撤销。");
            texts_.push_back ({ { card.getX() + 12, my + 30, cardW - 24, 34 }, desc,
                                theme::col::textMid, 10.5f, false, true });

            y += cardH + 8;
        }

        // ---- Card 2: Setup guide (Claude Code / Codex)
        {
            const juce::String claudeCmd = AgentPanel::claudeCodeCommand();
            const juce::String codexToml = AgentPanel::codexConfigToml();
            const int claudeBoxH = std::max (48, ((claudeCmd.length() / 34) + 1) * 15 + 10);
            const int codexBoxH = std::max (78, ((codexToml.length() / 30) + 1) * 14 + 14);
            const int cardH = owner_.guideExpanded_ ? (36 + 21 + claudeBoxH + 8 + 21 + codexBoxH + 12) : 38;
            const juce::Rectangle<int> card (pad, y, cardW, cardH);
            rects_.push_back ({ card, theme::col::laneB, theme::col::line, theme::col::transparent });

            texts_.push_back ({ { card.getX() + 10, y + 8, cardW - 82, 22 }, utf8 ("接入方法"),
                                theme::col::text, 12.0f, true });

            auto toggleBtn = std::make_unique<FlatButton> (
                owner_.guideExpanded_ ? utf8 ("收起") : utf8 ("展开"),
                IconKind::None, ButtonStyle::Subtle);
            toggleBtn->setFontHeight (10.5f);
            toggleBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                    {
                        safe->guideExpanded_ = ! safe->guideExpanded_;
                        safe->refreshAll();
                    }
                });
            };
            toggleBtn->setBounds (card.getRight() - 56, y + 7, 48, 22);
            addAndMakeVisible (*toggleBtn);
            buttons_.push_back (std::move (toggleBtn));

            if (owner_.guideExpanded_)
            {
                int gy = y + 36;
                texts_.push_back ({ { card.getX() + 10, gy, 120, 18 }, utf8 ("Claude Code"),
                                    theme::col::textMid, 11.0f, true });
                auto copyClaude = std::make_unique<FlatButton> (utf8 ("复制"), IconKind::None, ButtonStyle::Solid);
                copyClaude->setFontHeight (10.5f);
                copyClaude->onClickAction = [this, claudeCmd] { owner_.copySnippet (claudeCmd, utf8 ("Claude Code 命令")); };
                copyClaude->setBounds (card.getRight() - 58, gy - 2, 48, 20);
                addAndMakeVisible (*copyClaude);
                buttons_.push_back (std::move (copyClaude));
                gy += 21;

                const juce::Rectangle<int> cBox (card.getX() + 10, gy, cardW - 20, claudeBoxH);
                rects_.push_back ({ cBox, theme::col::well, theme::col::wellBorder, theme::col::transparent });
                texts_.push_back ({ cBox.reduced (6, 5), claudeCmd, theme::col::text, 10.0f, false, true, true });
                gy += claudeBoxH + 8;

                texts_.push_back ({ { card.getX() + 10, gy, 160, 18 }, utf8 ("Codex（config.toml）"),
                                    theme::col::textMid, 11.0f, true });
                auto copyCodex = std::make_unique<FlatButton> (utf8 ("复制"), IconKind::None, ButtonStyle::Solid);
                copyCodex->setFontHeight (10.5f);
                copyCodex->onClickAction = [this, codexToml] { owner_.copySnippet (codexToml, utf8 ("Codex 配置")); };
                copyCodex->setBounds (card.getRight() - 58, gy - 2, 48, 20);
                addAndMakeVisible (*copyCodex);
                buttons_.push_back (std::move (copyCodex));
                gy += 21;

                const juce::Rectangle<int> xBox (card.getX() + 10, gy, cardW - 20, codexBoxH);
                rects_.push_back ({ xBox, theme::col::well, theme::col::wellBorder, theme::col::transparent });
                texts_.push_back ({ xBox.reduced (6, 5), codexToml, theme::col::text, 10.0f, false, true, true });
            }

            y += cardH + 8;
        }

        // ---- Card 3: Agent Download Suggestions (opt-in only!)
        for (const auto& item : owner_.suggestions_)
        {
            const bool hasMatch = ! item.matches.empty();
            const int cardH = hasMatch ? 142 : 112;
            const juce::Rectangle<int> card (pad, y, cardW, cardH);
            rects_.push_back ({ card, theme::col::agentBg, theme::col::agentBorder, theme::col::agent });

            texts_.push_back ({ { card.getX() + 12, y + 8, cardW - 24, 18 },
                                utf8 ("建议下载音源 · ") + utf8 (item.suggestion.query),
                                theme::col::agent, 11.5f, true });
            texts_.push_back ({ { card.getX() + 12, y + 28, cardW - 24, 34 },
                                utf8 (item.suggestion.reason),
                                theme::col::text, 11.0f, false, true });

            if (hasMatch)
            {
                const auto& m = item.matches.front();
                const juce::String matchText = utf8 ("匹配：") + utf8 (m.name)
                    + utf8 ("（") + utf8 (m.license) + utf8 (" · ") + formatBytes (m.totalSize) + utf8 ("）");
                texts_.push_back ({ { card.getX() + 12, y + 66, cardW - 24, 32 },
                                    matchText, theme::col::textMid, 10.5f, false, true });
            }
            else
            {
                texts_.push_back ({ { card.getX() + 12, y + 64, cardW - 24, 16 },
                                    utf8 ("精选目录中暂未匹配到音源，可前往音色面板在线搜索。"),
                                    theme::col::textDim, 10.5f, false });
            }

            const int by = card.getBottom() - 32;
            auto noBtn = std::make_unique<FlatButton> (utf8 ("不用"), IconKind::None, ButtonStyle::Solid);
            noBtn->setFontHeight (11.0f);
            noBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_), sid = item.id]
            {
                juce::MessageManager::callAsync ([safe, sid]
                {
                    if (safe != nullptr)
                        safe->dismissSuggestion (sid);
                });
            };
            noBtn->setBounds (card.getRight() - 68, by, 56, 24);
            addAndMakeVisible (*noBtn);
            buttons_.push_back (std::move (noBtn));

            if (hasMatch)
            {
                auto dlBtn = std::make_unique<FlatButton> (utf8 ("下载"), IconKind::None, ButtonStyle::Agent);
                dlBtn->setFontHeight (11.0f);
                dlBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_), sid = item.id]
                {
                    juce::MessageManager::callAsync ([safe, sid]
                    {
                        if (safe != nullptr)
                            safe->approveSuggestion (sid, 0);
                    });
                };
                dlBtn->setBounds (card.getRight() - 130, by, 56, 24);
                addAndMakeVisible (*dlBtn);
                buttons_.push_back (std::move (dlBtn));
            }

            y += cardH + 8;
        }

        // ---- Card 4: Draft review & per-conflict resolution
        if (owner_.ctx_.session.hasDraft())
        {
            draftSectionY_ = y;
            const auto steps = owner_.ctx_.session.draftSteps();
            const auto conflicts = owner_.ctx_.session.draftConflicts();
            const bool viewingDraft = owner_.ctx_.view.showDraft;

            const int stepsH = std::max (22, std::min (120, static_cast<int> (steps.size()) * 18 + 6));
            const int conflictH = conflicts.empty() ? 0 : (28 + static_cast<int> (conflicts.size()) * 54);
            const int cardH = 34 + 34 + stepsH + conflictH + 42;

            const juce::Rectangle<int> card (pad, y, cardW, cardH);
            rects_.push_back ({ card, theme::col::draftBg, theme::col::draftLine, theme::col::agent });

            texts_.push_back ({ { card.getX() + 12, y + 8, cardW - 24, 20 },
                                utf8 ("待审核草稿（") + juce::String (static_cast<int> (steps.size())) + utf8 (" 处修改）"),
                                theme::col::agent, 12.0f, true });

            int dy = y + 32;
            const int halfW = (cardW - 28) / 2;
            auto mainViewBtn = std::make_unique<FlatButton> (utf8 ("试听原版"), IconKind::None, ButtonStyle::Solid);
            mainViewBtn->setActiveColour (theme::col::controlActive);
            mainViewBtn->setToggleState (! viewingDraft, juce::dontSendNotification);
            mainViewBtn->setFontHeight (11.0f);
            mainViewBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr && safe->onSwitchDraftView)
                        safe->onSwitchDraftView (false);
                });
            };
            mainViewBtn->setBounds (card.getX() + 12, dy, halfW, 24);
            addAndMakeVisible (*mainViewBtn);
            buttons_.push_back (std::move (mainViewBtn));

            auto draftViewBtn = std::make_unique<FlatButton> (utf8 ("试听草稿"), IconKind::None,
                                                              viewingDraft ? ButtonStyle::Agent : ButtonStyle::Solid);
            draftViewBtn->setToggleState (viewingDraft, juce::dontSendNotification);
            draftViewBtn->setFontHeight (11.0f);
            draftViewBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr && safe->onSwitchDraftView)
                        safe->onSwitchDraftView (true);
                });
            };
            draftViewBtn->setBounds (card.getX() + 16 + halfW, dy, cardW - 28 - halfW, 24);
            addAndMakeVisible (*draftViewBtn);
            buttons_.push_back (std::move (draftViewBtn));
            dy += 32;

            // Change list box.
            const juce::Rectangle<int> listBox (card.getX() + 12, dy, cardW - 24, stepsH);
            rects_.push_back ({ listBox, theme::col::well, theme::col::wellBorder, theme::col::transparent });
            juce::String stepLines;
            for (std::size_t i = 0; i < steps.size(); ++i)
            {
                if (i > 0)
                    stepLines += "\n";
                stepLines += juce::String (static_cast<int> (i) + 1) + ". " + utf8 (steps[i]);
            }
            texts_.push_back ({ listBox.reduced (6, 4),
                                stepLines.isEmpty() ? utf8 ("（无步骤摘要）") : stepLines,
                                theme::col::textMid, 10.5f, false, true });
            dy += stepsH + 6;

            // Per-unit conflict picker.
            if (! conflicts.empty())
            {
                int unresolved = 0;
                for (const auto& c : conflicts)
                    if (! owner_.conflictChoices_.contains (c.track))
                        ++unresolved;

                const juce::String warnText = unresolved > 0
                    ? (utf8 ("存在 ") + juce::String (static_cast<int> (conflicts.size()))
                       + utf8 (" 处冲突，还有 ") + juce::String (unresolved) + utf8 (" 项未选择："))
                    : (utf8 ("已选择全部 ") + juce::String (static_cast<int> (conflicts.size())) + utf8 (" 处冲突的保留版本"));
                texts_.push_back ({ { card.getX() + 12, dy, cardW - 24, 18 }, warnText,
                                    unresolved > 0 ? theme::col::warning : theme::col::play, 10.5f, true });
                dy += 22;

                for (const auto& c : conflicts)
                {
                    const juce::Rectangle<int> row (card.getX() + 12, dy, cardW - 24, 48);
                    rects_.push_back ({ row, theme::col::warningBg, theme::col::warningBorder, theme::col::warning });

                    const juce::String unitName = (c.track == 0)
                        ? utf8 ("曲目级信息（速度/拍号/标记等）")
                        : utf8 (c.name);
                    texts_.push_back ({ { row.getX() + 8, row.getY() + 3, row.getWidth() - 16, 17 },
                                        unitName, theme::col::text, 11.0f, true });

                    const auto cit = owner_.conflictChoices_.find (c.track);
                    const bool pickedDraft = (cit != owner_.conflictChoices_.end() && cit->second);
                    const bool pickedMain = (cit != owner_.conflictChoices_.end() && ! cit->second);

                    const int bw = (row.getWidth() - 20) / 2;
                    auto takeDraftBtn = std::make_unique<FlatButton> (utf8 ("采用草稿"), IconKind::None,
                                                                      pickedDraft ? ButtonStyle::Agent : ButtonStyle::Solid);
                    takeDraftBtn->setToggleState (pickedDraft, juce::dontSendNotification);
                    takeDraftBtn->setFontHeight (10.5f);
                    takeDraftBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_), uid = c.track]
                    {
                        juce::MessageManager::callAsync ([safe, uid]
                        {
                            if (safe != nullptr)
                                safe->setConflictChoice (uid, true);
                        });
                    };
                    takeDraftBtn->setBounds (row.getX() + 8, row.getY() + 22, bw, 21);
                    addAndMakeVisible (*takeDraftBtn);
                    buttons_.push_back (std::move (takeDraftBtn));

                    auto takeMainBtn = std::make_unique<FlatButton> (utf8 ("保留主版"), IconKind::None,
                                                                     pickedMain ? ButtonStyle::Accent : ButtonStyle::Solid);
                    takeMainBtn->setToggleState (pickedMain, juce::dontSendNotification);
                    takeMainBtn->setFontHeight (10.5f);
                    takeMainBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_), uid = c.track]
                    {
                        juce::MessageManager::callAsync ([safe, uid]
                        {
                            if (safe != nullptr)
                                safe->setConflictChoice (uid, false);
                        });
                    };
                    takeMainBtn->setBounds (row.getX() + 12 + bw, row.getY() + 22, row.getWidth() - 20 - bw, 21);
                    addAndMakeVisible (*takeMainBtn);
                    buttons_.push_back (std::move (takeMainBtn));

                    dy += 54;
                }
            }

            const bool ready = owner_.allConflictsResolved();
            auto acceptBtn = std::make_unique<FlatButton> (
                conflicts.empty() ? utf8 ("采用") : utf8 ("采用所选方案"),
                IconKind::None, ButtonStyle::Agent);
            acceptBtn->setEnabled (ready);
            acceptBtn->setFontHeight (11.5f);
            acceptBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                        safe->acceptDraftWithChoices();
                });
            };
            acceptBtn->setBounds (card.getX() + 12, card.getBottom() - 34, cardW - 92, 26);
            addAndMakeVisible (*acceptBtn);
            buttons_.push_back (std::move (acceptBtn));

            auto discardBtn = std::make_unique<FlatButton> (utf8 ("放弃"), IconKind::None, ButtonStyle::Danger);
            discardBtn->setFontHeight (11.5f);
            discardBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_)]
            {
                juce::MessageManager::callAsync ([safe]
                {
                    if (safe != nullptr)
                        safe->discardDraft();
                });
            };
            discardBtn->setBounds (card.getRight() - 74, card.getBottom() - 34, 62, 26);
            addAndMakeVisible (*discardBtn);
            buttons_.push_back (std::move (discardBtn));

            y += cardH + 8;
        }

        // ---- Card 5: History log
        {
            const auto& hist = owner_.ctx_.session.history();
            const std::size_t curIdx = owner_.ctx_.session.historyIndex();
            texts_.push_back ({ { pad + 2, y + 2, cardW, 20 },
                                utf8 ("操作记录（") + juce::String (static_cast<int> (hist.size())) + utf8 ("）"),
                                theme::col::text, 12.0f, true });
            y += 24;

            for (std::size_t rev = hist.size(); rev-- > 0;)
            {
                const auto& entry = hist[rev];
                const bool isAgent = (entry.actor.kind == Actor::Kind::Agent);
                const bool isCurrent = (rev == curIdx);
                const juce::String trackStr = trackNamesForIds (entry.after ? entry.after : owner_.ctx_.shown(), entry.tracks);
                const int rowH = trackStr.isEmpty() ? 46 : 62;
                const juce::Rectangle<int> row (pad, y, cardW, rowH);

                rects_.push_back ({ row,
                                    isCurrent ? theme::col::controlActive : (isAgent ? theme::col::agentBg : theme::col::laneA),
                                    isCurrent ? theme::col::accent : (isAgent ? theme::col::agentBorder : theme::col::lineSoft),
                                    isAgent ? theme::col::agent : theme::col::transparent });
                historyHits_.push_back ({ row, rev });

                const int leftX = row.getX() + 10;
                const int textW = row.getWidth() - (isCurrent ? 20 : 80);

                texts_.push_back ({ { leftX, y + 4, textW, 16 },
                                    formatUnixTime (entry.unixTime) + utf8 ("  ·  ") + historyActorText (entry.actor),
                                    isAgent ? theme::col::agent : theme::col::textDim,
                                    10.5f, isAgent });

                texts_.push_back ({ { leftX, y + 21, textW, 18 },
                                    utf8 (entry.label.empty() ? "操作" : entry.label),
                                    theme::col::text, 11.5f, isCurrent });

                if (trackStr.isNotEmpty())
                {
                    texts_.push_back ({ { leftX, y + 40, textW, 16 },
                                        utf8 ("轨道：") + trackStr,
                                        theme::col::textDim, 10.5f, false });
                }

                if (! isCurrent)
                {
                    auto restoreBtn = std::make_unique<FlatButton> (utf8 ("恢复到此"), IconKind::None, ButtonStyle::Solid);
                    restoreBtn->setFontHeight (10.5f);
                    restoreBtn->onClickAction = [safe = juce::Component::SafePointer<AgentPanel> (&owner_), rev]
                    {
                        juce::MessageManager::callAsync ([safe, rev]
                        {
                            if (safe != nullptr)
                                safe->restoreHistoryAt (rev);
                        });
                    };
                    restoreBtn->setBounds (row.getRight() - 66, y + 12, 58, 22);
                    addAndMakeVisible (*restoreBtn);
                    buttons_.push_back (std::move (restoreBtn));
                }

                y += rowH + 4;
            }
        }

        setSize (w, std::max (200, y + 10));
        repaint();
    }

    int draftSectionY() const { return draftSectionY_; }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (theme::col::panel);

        for (const auto& rb : rects_)
        {
            const auto rf = rb.bounds.toFloat();
            g.setColour (rb.bg);
            g.fillRoundedRectangle (rf, 4.0f);
            if (! rb.stripe.isTransparent())
            {
                g.setColour (rb.stripe);
                g.fillRoundedRectangle (rf.withWidth (3.5f), 2.0f);
            }
            if (! rb.border.isTransparent())
            {
                g.setColour (rb.border);
                g.drawRoundedRectangle (rf.reduced (0.5f), 4.0f, 1.0f);
            }
        }

        for (const auto& tb : texts_)
        {
            g.setColour (tb.colour);
            g.setFont (tb.code ? juce::Font (juce::FontOptions ("Consolas", tb.fontSize, juce::Font::plain))
                               : theme::ui (tb.fontSize, tb.bold));
            if (tb.multiline)
                g.drawFittedText (tb.text, tb.bounds, juce::Justification::topLeft, 5, 1.0f);
            else
                g.drawText (tb.text, tb.bounds, tb.just, true);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const auto& hist = owner_.ctx_.session.history();
        for (const auto& h : historyHits_)
        {
            if (h.bounds.contains (e.getPosition()) && h.index < hist.size())
            {
                if (owner_.onJumpToHistory)
                    owner_.onJumpToHistory (hist[h.index]);
                return;
            }
        }
    }

private:
    AgentPanel& owner_;
    std::vector<RectBlock> rects_;
    std::vector<TextBlock> texts_;
    std::vector<std::unique_ptr<FlatButton>> buttons_;
    std::vector<HistoryRowHit> historyHits_;
    int draftSectionY_ = 0;
};

// ---------------------------------------------------------------- AgentPanel
AgentPanel::AgentPanel (AppContext& ctx) : ctx_ (ctx)
{
    setTitle (utf8 ("Agent 面板"));
    setOpaque (true);

    if (ctx_.app != nullptr)
        accessEnabled_ = ctx_.app->settings.agentAccess;

    content_ = std::make_unique<ContentComponent> (*this);
    viewport_ = std::make_unique<juce::Viewport>();
    viewport_->setScrollBarsShown (true, false);
    viewport_->setViewedComponent (content_.get(), false);
    addAndMakeVisible (*viewport_);

    ctx_.addChangeListener (this);
    sessionToken_ = ctx_.session.addListener ([this] (const Change& ch) { onSessionChanged (ch); });

    refreshAll();
    startTimer (1000);
}

AgentPanel::~AgentPanel()
{
    stopTimer();
    ctx_.session.removeListener (sessionToken_);
    ctx_.removeChangeListener (this);
}

std::filesystem::path AgentPanel::cliExecutablePath()
{
    return executableDir() / "barline-cli.exe";
}

juce::String AgentPanel::claudeCodeCommand (const std::filesystem::path& cliPath)
{
    return utf8 ("claude mcp add barline -- \"") + utf8 (toUtf8 (cliPath)) + utf8 ("\" mcp");
}

juce::String AgentPanel::codexConfigToml (const std::filesystem::path& cliPath)
{
    return utf8 ("[mcp_servers.barline]\ncommand = \"")
        + escapeTomlBackslashes (utf8 (toUtf8 (cliPath)))
        + utf8 ("\"\nargs = [\"mcp\"]");
}

void AgentPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshAll();
}

void AgentPanel::onSessionChanged (const Change&)
{
    syncConflictMap();
    refreshAll();
}

void AgentPanel::timerCallback()
{
    if (onGetConnectionCount)
    {
        const int nextConn = onGetConnectionCount();
        const std::string nextErr = onGetPipeError ? onGetPipeError() : std::string();
        if (nextConn != connections_ || nextErr != pipeError_)
        {
            connections_ = nextConn;
            pipeError_ = nextErr;
            refreshAll();
        }
    }
}

void AgentPanel::syncConflictMap()
{
    if (! ctx_.session.hasDraft())
    {
        conflictChoices_.clear();
        return;
    }
    const auto conflicts = ctx_.session.draftConflicts();
    std::map<Id, bool> next;
    for (const auto& c : conflicts)
    {
        if (const auto it = conflictChoices_.find (c.track); it != conflictChoices_.end())
            next[c.track] = it->second;
    }
    conflictChoices_ = std::move (next);
}

void AgentPanel::refreshAll()
{
    if (onGetConnectionCount)
        connections_ = onGetConnectionCount();
    if (onGetPipeError)
        pipeError_ = onGetPipeError();
    syncConflictMap();
    const int vw = std::max (240, viewport_->getWidth() > 0 ? viewport_->getWidth() - 10 : getWidth() - 10);
    content_->rebuild (vw);
}

void AgentPanel::scrollToDraftSection()
{
    refreshAll();
    const int dy = content_->draftSectionY();
    if (dy > 0)
        viewport_->setViewPosition (0, std::max (0, dy - 8));
}

void AgentPanel::setAgentAccessEnabled (bool enabled, bool notify)
{
    accessEnabled_ = enabled;
    if (ctx_.app != nullptr)
        ctx_.app->settings.agentAccess = enabled;
    if (notify && onSetAgentAccess)
        onSetAgentAccess (enabled);
    if (onGetConnectionCount)
        connections_ = onGetConnectionCount();
    if (onGetPipeError)
        pipeError_ = onGetPipeError();
    refreshAll();
}

void AgentPanel::setAgentMode (AgentMode mode)
{
    ctx_.run ("set_agent_mode", { { "mode", mode == AgentMode::Draft ? "draft" : "direct" } });
    refreshAll();
}

void AgentPanel::addSuggestion (const DownloadSuggestion& suggestion,
                                const std::vector<SoundPack>* catalogOverride)
{
    SuggestionItem item;
    item.id = nextSuggestionId_++;
    item.suggestion = suggestion;

    const std::vector<SoundPack>* cat = catalogOverride;
    if (cat == nullptr && ctx_.app != nullptr)
        cat = &ctx_.app->catalog();

    if (cat != nullptr)
    {
        if (! suggestion.packId.empty())
        {
            for (const auto& p : *cat)
                if (p.id == suggestion.packId)
                    item.matches.push_back (p);
        }
        if (item.matches.empty() && ! suggestion.query.empty())
            item.matches = searchCatalog (*cat, suggestion.query);
    }

    // An agent that asks again replaces its earlier card.
    std::erase_if (suggestions_, [&] (const SuggestionItem& old)
    {
        return old.suggestion.query == suggestion.query && old.suggestion.packId == suggestion.packId;
    });

    // Never initiate any download here; the user must explicitly click "下载".
    suggestions_.insert (suggestions_.begin(), std::move (item));
    refreshAll();
}

bool AgentPanel::approveSuggestion (std::uint64_t suggestionId, std::size_t matchIndex)
{
    for (auto it = suggestions_.begin(); it != suggestions_.end(); ++it)
    {
        if (it->id != suggestionId)
            continue;
        if (matchIndex >= it->matches.size())
            return false;
        const SoundPack pack = it->matches[matchIndex];
        suggestions_.erase (it);
        refreshAll();
        if (onDownloadPack)
            onDownloadPack (pack);
        else if (ctx_.app != nullptr)
            ctx_.app->installer().start (pack);
        if (onNotify)
            onNotify (utf8 ("已加入下载队列：") + utf8 (pack.name), false);
        return true;
    }
    return false;
}

bool AgentPanel::dismissSuggestion (std::uint64_t suggestionId)
{
    const auto erased = std::erase_if (suggestions_, [suggestionId] (const SuggestionItem& i)
    {
        return i.id == suggestionId;
    });
    if (erased > 0)
    {
        refreshAll();
        return true;
    }
    return false;
}

void AgentPanel::setConflictChoice (Id unitId, bool takeDraft)
{
    conflictChoices_[unitId] = takeDraft;
    refreshAll();
}

bool AgentPanel::allConflictsResolved() const
{
    if (! ctx_.session.hasDraft())
        return false;
    const auto conflicts = ctx_.session.draftConflicts();
    for (const auto& c : conflicts)
        if (! conflictChoices_.contains (c.track))
            return false;
    return true;
}

bool AgentPanel::acceptDraftWithChoices()
{
    if (! ctx_.session.hasDraft())
        return false;
    const auto conflicts = ctx_.session.draftConflicts();
    if (conflicts.empty())
    {
        const auto res = ctx_.run ("accept_draft");
        const bool ok = res.value ("ok", false);
        if (ok)
        {
            conflictChoices_.clear();
            if (onNotify)
                onNotify (utf8 ("已采用草稿修改"), false);
            if (onDraftResolved)
                onDraftResolved();
        }
        return ok;
    }

    if (! allConflictsResolved())
    {
        if (onNotify)
            onNotify (utf8 ("请先逐条选择每一处冲突要保留的版本"), true);
        return false;
    }

    Json takeDraft = Json::array();
    Json takeMain = Json::array();
    for (const auto& c : conflicts)
    {
        if (conflictChoices_.at (c.track))
            takeDraft.push_back (c.track);
        else
            takeMain.push_back (c.track);
    }

    const auto res = ctx_.run ("accept_draft", {
        { "take_draft", std::move (takeDraft) },
        { "take_main", std::move (takeMain) }
    });
    const bool ok = res.value ("ok", false);
    if (ok)
    {
        conflictChoices_.clear();
        if (onNotify)
            onNotify (utf8 ("已按所选方案合并草稿"), false);
        if (onDraftResolved)
            onDraftResolved();
    }
    return ok;
}

void AgentPanel::discardDraft()
{
    if (! ctx_.session.hasDraft())
        return;
    const auto res = ctx_.run ("discard_draft");
    if (res.value ("ok", false))
    {
        conflictChoices_.clear();
        if (onNotify)
            onNotify (utf8 ("已放弃草稿"), false);
        if (onDraftResolved)
            onDraftResolved();
    }
}

bool AgentPanel::restoreHistoryAt (std::size_t historyIndex)
{
    const bool ok = ctx_.session.restore (historyIndex, Actor::user());
    if (ok && onNotify)
        onNotify (utf8 ("已恢复到所选历史状态（可撤销）"), false);
    return ok;
}

void AgentPanel::copySnippet (const juce::String& text, const juce::String& what)
{
    if (onCopyText)
        onCopyText (text);
    else
        juce::SystemClipboard::copyTextToClipboard (text);
    if (onNotify)
        onNotify (utf8 ("已复制 ") + what, false);
}

void AgentPanel::resized()
{
    viewport_->setBounds (getLocalBounds());
    content_->rebuild (std::max (240, getWidth() - 10));
}

void AgentPanel::paint (juce::Graphics& g)
{
    g.fillAll (theme::col::panel);
}

} // namespace bl::ui
