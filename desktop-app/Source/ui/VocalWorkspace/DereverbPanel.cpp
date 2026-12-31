// desktop-app/Source/ui/VocalWorkspace/DereverbPanel.cpp
#include "DereverbPanel.h"
#include "../../IAppController.h"
#include "../shared/JobPoller.h"
#include "../shared/RenderPaths.h"
#include "../shared/ServiceErrorHint.h"
#include "../shared/SessionAudioPaths.h"
#include <khensu/ipc/HttpServiceBridge.h>
#include <khensu/ipc/generated/ApiJobStatus.h>
#include <khensu/ipc/generated/ApiSchema.h>
#include <khensu/session/Session.h>

namespace khensu {

namespace af = api::fields; // generated service field names (ApiSchema.h)

void DereverbPanel::applyThemeColours()
{
    runButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentTeal.withAlpha(0.2f));
    runButton_.setColour(juce::TextButton::textColourOffId, KhensuTheme::accentTeal);
    cancelButton_.setColour(juce::TextButton::buttonColourId, KhensuTheme::accentRed.withAlpha(0.35f));
    statusLabel_.setColour(juce::Label::textColourId, KhensuTheme::textTertiary);
}

DereverbPanel::DereverbPanel(IAppController& c, const juce::String& baseUrl)
    : PanelCard(c, "Remove Reverb"), baseUrl_(baseUrl)
{
    applyThemeColours();
    setExplainer(TRANS("Remove Reverb"),
                 TRANS("Takes the room or reverb out of the current vocal, so you can place it in a space of your "
                       "own. Lower the amount to leave some of the room in.\n\n"
                       "It uses a model that is downloaded the first time (about 205 MB) and runs on this computer. "
                       "The result becomes the current vocal; the file it came from is kept."));

    amountSlider_.setRange(0.0, 100.0, 1.0);
    amountSlider_.setValue(100.0, juce::dontSendNotification);
    amountSlider_.setTextValueSuffix(" %");
    amountSlider_.setTitle(TRANS("Reverb to remove"));
    amountSlider_.setTooltip(TRANS("How much of the reverb the model finds is taken out."));
    addAndMakeVisible(amountSlider_);
    runButton_.onClick = [this] { start(); };
    addAndMakeVisible(runButton_);
    cancelButton_.onClick = [this] { cancel(); };
    addChildComponent(cancelButton_);
    statusLabel_.setFont(KhensuTheme::labelFont(type::caption));
    statusLabel_.setText(TRANS("Dry up a vocal that was recorded in a room or printed with reverb."),
                         juce::dontSendNotification);
    addAndMakeVisible(statusLabel_);
}

DereverbPanel::~DereverbPanel()
{
    if (stop_) stop_->store(true);
}

std::string DereverbPanel::bridgeUrl() const
{
    return baseUrl_.isNotEmpty() ? baseUrl_.toStdString() : std::string(ipc::HttpServiceBridge::kDefaultBaseUrl);
}

void DereverbPanel::resetForSession()
{
    cancel();
    statusLabel_.setText({}, juce::dontSendNotification);
}

juce::String DereverbPanel::resultText(const juce::var& result)
{
    const double level = result[af::DereverbResult::reverb_level_db];
    if (level <= -40.0) return TRANS("This vocal was already dry; almost nothing was removed.");
    return TRANS("Done - the reverb sat %d dB below the dry vocal. The result is now the current vocal.")
        .replace("%d", juce::String(juce::roundToInt(-level)));
}

void DereverbPanel::start()
{
    if (stop_) return;
    const juce::String input = session_audio::vocalStemOrSourcePath(controller_);
    if (input.isEmpty()) {
        statusLabel_.setText(TRANS("Load a session first."), juce::dontSendNotification);
        return;
    }
    // Captured at start: the render must reach THIS session only (AUDIT-002).
    const auto session = controller_.getActiveSession();
    const juce::String sessionId = session != nullptr ? juce::String(session->id) : juce::String();
    // A fresh name per render (UIX-11).
    const juce::String output = uniqueRenderFile(juce::File(input), "_dry").getFullPathName();
    const double amount = amountSlider_.getValue() / 100.0;

    stop_ = std::make_shared<std::atomic<bool>>(false);
    runButton_.setEnabled(false);
    cancelButton_.setVisible(true);
    resized();
    statusLabel_.setText(TRANS("Starting..."), juce::dontSendNotification);

    juce::Component::SafePointer<DereverbPanel> self(this);
    controller_.runInBackground([self, input, output, amount, sessionId, stop = stop_, url = bridgeUrl()] {
        auto started = ipc::HttpServiceBridge(url).startDereverbJob(input, output, amount);
        if (stop->load()) { // cancelled, or the panel went, while starting
            if (started.is_ok()) ipc::HttpServiceBridge(url).cancelDereverbJob(started.value());
            return;
        }
        juce::MessageManager::callAsync([self, started = std::move(started), input, sessionId, stop, url]() mutable {
            if (self == nullptr || stop->load()) {
                if (started.is_ok() && self != nullptr)
                    self->controller_.runInBackground(
                        [url, id = started.value()] { ipc::HttpServiceBridge(url).cancelDereverbJob(id); });
                return;
            }
            if (started.is_err()) {
                self->finish(serviceErrorLine(started.error()));
                return;
            }
            self->poll(started.value(), sessionId, input);
        });
    });
}

void DereverbPanel::cancel()
{
    if (!stop_) return;
    stop_->store(true); // the poller, or the start in flight, cancels the job
    finish(TRANS("Cancelled - the vocal is unchanged."));
}

void DereverbPanel::finish(const juce::String& text)
{
    currentJobId_ = {};
    stop_.reset();
    runButton_.setEnabled(true);
    cancelButton_.setVisible(false);
    resized();
    statusLabel_.setText(text, juce::dontSendNotification);
}

void DereverbPanel::poll(const juce::String& jobId, const juce::String& sessionId, const juce::String& input)
{
    currentJobId_ = jobId;
    juce::Component::SafePointer<DereverbPanel> self(this);
    controller_.runLongInBackground([self, jobId, sessionId, input, stop = stop_, url = bridgeUrl()] {
        ipc::HttpServiceBridge bridge(url);
        using Status = ipc::HttpServiceBridge::DereverbJobStatus;
        using Poller = JobPoller<Status>;
        Poller::Hooks hooks;
        hooks.poll = [&bridge](const std::string& id) { return bridge.getDereverbJobStatus(juce::String(id)); };
        hooks.cancel = [&bridge](const std::string& id) { bridge.cancelDereverbJob(juce::String(id)); };
        hooks.isTerminal = [](const Status& st) { return !api::isActiveStatus(st.status); };
        hooks.onProgress = [self, jobId](const Status& st) {
            const auto text =
                TRANS("Removing reverb... %p%").replace("%p", juce::String(juce::roundToInt(st.progress * 100.0)));
            juce::MessageManager::callAsync([self, jobId, text] {
                if (self != nullptr && self->currentJobId_ == jobId)
                    self->statusLabel_.setText(text, juce::dontSendNotification);
            });
        };
        hooks.shouldStop = [stop] { return stop->load(); };
        Poller::Options options;
        options.pollIntervalMs = 1000;
        options.maxConsecutiveErrors = 6;
        options.deadlineSeconds = 60 * 60;
        const auto out = Poller::run(hooks, options, jobId.toStdString());
        juce::MessageManager::callAsync([self, jobId, sessionId, input, out] {
            if (self == nullptr || self->currentJobId_ != jobId) return;
            if (!out.finished() || !out.status.has_value()) {
                self->finish(out.describe());
                return;
            }
            const Status& st = *out.status;
            const juce::String rendered = st.result[af::DereverbResult::rendered_path].toString();
            if (st.status != api::job_status::completed || !juce::File(rendered).existsAsFile()) {
                self->finish(st.error.isNotEmpty() ? TRANS("Removing the reverb failed:") + " " + st.error
                                                   : TRANS("Removing the reverb failed."));
                return;
            }
            const auto session = self->controller_.getActiveSession();
            if (session == nullptr || juce::String(session->id) != sessionId) {
                self->finish(TRANS("Session changed - the result was not applied."));
                return;
            }
            // With no separated vocal the input is the mix itself; a dry mix
            // is auditioned, never made the master (UIX-01).
            session_audio::applyRender(self->controller_, rendered, sessionId, session_audio::RenderScope::Stem, input);
            self->finish(resultText(st.result));
        });
    });
}

void DereverbPanel::resized()
{
    PanelCard::resized();
    auto b = bodyArea();
    auto row = b.removeFromTop(24);
    runButton_.setBounds(row.removeFromLeft(130));
    row.removeFromLeft(6);
    if (cancelButton_.isVisible()) {
        cancelButton_.setBounds(row.removeFromLeft(80));
        row.removeFromLeft(6);
    }
    amountSlider_.setBounds(row.removeFromLeft(juce::jmin(260, row.getWidth())));
    b.removeFromTop(4);
    statusLabel_.setBounds(b.removeFromTop(16));
}

} // namespace khensu
