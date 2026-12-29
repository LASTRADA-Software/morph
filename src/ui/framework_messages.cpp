// SPDX-License-Identifier: Apache-2.0
#include "morph/ui/framework_messages.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace morph::ui {
namespace {

struct Message {
    std::string_view key;
    std::string_view en;
    std::string_view de;
};

constexpr std::array<Message, 55> kMessages = {{
    // NOLINTBEGIN(modernize-use-designated-initializers): the columns are key, English, German.
    // Refusals and reasons a job failed.
    {"morph.jobs.notFound", "This job no longer exists.", "Diesen Auftrag gibt es nicht mehr."},
    {"morph.jobs.finished", "This job has already ended.", "Dieser Auftrag ist bereits beendet."},
    {"morph.jobs.unfinished", "This job has not ended yet.", "Dieser Auftrag ist noch nicht beendet."},
    {"morph.jobs.notFailed", "Only a failed job can be run again.",
     "Nur ein fehlgeschlagener Auftrag kann wiederholt werden."},
    {"morph.jobs.interrupted", "The job was interrupted. It may have done part of its work.",
     "Der Auftrag wurde unterbrochen. Ein Teil der Arbeit kann schon erledigt sein."},
    {"morph.jobs.timeout", "The job took too long.", "Der Auftrag hat zu lange gedauert."},
    {"morph.jobs.unauthorized", "The person who started this job may no longer run it.",
     "Die Person, die diesen Auftrag gestartet hat, darf ihn nicht mehr ausführen."},
    {"morph.jobs.unknownAction", "This job can no longer be run here.",
     "Dieser Auftrag kann hier nicht mehr ausgeführt werden."},
    {"morph.jobs.payloadChanged", "This job was started with an earlier version. Start it again.",
     "Dieser Auftrag wurde mit einer früheren Version gestartet. Starten Sie ihn neu."},
    {"morph.jobs.badStep", "The job stopped because of an internal error.",
     "Der Auftrag wurde wegen eines internen Fehlers beendet."},
    {"morph.jobs.noProgress", "The job stopped because it made no progress.",
     "Der Auftrag wurde beendet, weil er nicht vorankam."},
    {"morph.jobs.cursorTooLarge", "The job stopped because its saved position became too large.",
     "Der Auftrag wurde beendet, weil sein gespeicherter Stand zu groß wurde."},
    {"morph.jobs.resultTooLarge", "The job's result is too large to keep.",
     "Das Ergebnis des Auftrags ist zu groß, um es aufzubewahren."},
    {"morph.jobs.alreadyRunning", "This job is already running.", "Dieser Auftrag läuft bereits."},
    {"morph.jobs.resumeGiven", "This job cannot be started from a saved position.",
     "Dieser Auftrag kann nicht ab einem gespeicherten Stand gestartet werden."},
    {"morph.jobs.tooMany", "You already have {$limit} jobs that have not ended. Wait for one, or cancel one.",
     "Sie haben bereits {$limit} Aufträge, die nicht beendet sind. Warten Sie auf einen oder brechen Sie einen ab."},
    {"morph.jobs.operatorOnly", "Only an operator may do this.", "Das ist nur dem Betrieb erlaubt."},
    {"morph.jobs.noResult", "This job has no result.", "Dieser Auftrag hat kein Ergebnis."},
    {"morph.jobs.file", "The job's file could not be kept.", "Die Datei des Auftrags konnte nicht aufbewahrt werden."},
    {"morph.jobs.onlyAsJob", "This can only be run as a job.", "Das kann nur als Auftrag ausgeführt werden."},
    // The question a retry asks.
    {"morph.jobs.mayRepeat", "This job may already have done part of its work. Run it again?",
     "Dieser Auftrag hat vielleicht schon einen Teil der Arbeit erledigt. Noch einmal ausführen?"},
    {"morph.jobs.mayRepeat.answer.repeat", "Run again", "Noch einmal ausführen"},
    {"morph.jobs.mayRepeat.answer.cancel", "Do not run", "Nicht ausführen"},
    // The states, and what was asked of a job that has not happened yet.
    {"morph.jobs.state.queued", "Waiting", "Wartet"},
    {"morph.jobs.state.running", "Running", "Läuft"},
    {"morph.jobs.state.paused", "Paused", "Angehalten"},
    {"morph.jobs.state.succeeded", "Done", "Fertig"},
    {"morph.jobs.state.failed", "Failed", "Fehlgeschlagen"},
    {"morph.jobs.state.cancelled", "Cancelled", "Abgebrochen"},
    {"morph.jobs.requested.cancel", "Cancelling", "Wird abgebrochen"},
    {"morph.jobs.requested.pause", "Pausing", "Wird angehalten"},
    // The jobs list.
    {"morph.jobs.list.title", "Jobs", "Aufträge"},
    {"morph.jobs.list.job", "Job", "Auftrag"},
    {"morph.jobs.list.state", "State", "Zustand"},
    {"morph.jobs.list.created", "Started", "Gestartet"},
    {"morph.jobs.list.actions", "Actions", "Aktionen"},
    {"morph.jobs.list.principal", "Person", "Person"},
    {"morph.jobs.list.empty", "No jobs", "Keine Aufträge"},
    {"morph.jobs.list.newest", "Newest", "Neueste"},
    {"morph.jobs.list.older", "Older", "Ältere"},
    {"morph.jobs.list.retryAt", "Tried again at {$time}", "Neuer Versuch um {$time}"},
    {"morph.jobs.list.cancel", "Cancel", "Abbrechen"},
    {"morph.jobs.list.cancelJob", "Cancel {$job}", "{$job} abbrechen"},
    {"morph.jobs.list.dismiss", "Dismiss", "Entfernen"},
    {"morph.jobs.list.dismissJob", "Dismiss {$job}", "{$job} entfernen"},
    {"morph.jobs.list.download", "Download", "Herunterladen"},
    {"morph.jobs.list.downloadFile", "Download {$file}", "{$file} herunterladen"},
    {"morph.jobs.list.retry", "Retry", "Wiederholen"},
    {"morph.jobs.list.retryJob", "Retry {$job}", "{$job} wiederholen"},
    {"morph.jobs.list.pause", "Pause", "Anhalten"},
    {"morph.jobs.list.pauseJob", "Pause {$job}", "{$job} anhalten"},
    {"morph.jobs.list.resume", "Resume", "Fortsetzen"},
    {"morph.jobs.list.resumeJob", "Resume {$job}", "{$job} fortsetzen"},
    {"morph.jobs.list.ended", "{$job}: {$state}", "{$job}: {$state}"},
    {"morph.jobs.list.endedMany", "{$count} jobs have ended", "{$count} Aufträge sind beendet"},
    // NOLINTEND(modernize-use-designated-initializers)
}};

}  // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a message key, then a locale tag.
std::optional<std::string_view> frameworkMessage(std::string_view key, std::string_view locale) {
    // NOLINTNEXTLINE(readability-qualified-auto): an array iterator is a pointer on some standard libraries only.
    auto const found = std::ranges::find(kMessages, key, &Message::key);
    if (key.empty() || found == kMessages.end()) {
        return std::nullopt;
    }
    bool const german = locale == "de" || locale.starts_with("de-");
    return german ? found->de : found->en;
}

std::optional<std::string> messagePattern(std::string_view key, FormatContext const& format) {
    if (format.translations) {
        if (auto pattern = format.translations(key, format.locale)) {
            return pattern;
        }
    }
    if (auto const own = frameworkMessage(key, format.locale)) {
        return std::string{*own};
    }
    return std::nullopt;
}

}  // namespace morph::ui
