// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/operation_dialog.h"

#include "core/path.h"
#include "ui/dialogs.h"
#include "ui/icons.h"
#include "ui/text_layout.h"
#include "ui/theme.h"

#include <algorithm>

namespace {

constexpr int WIDTH = 440;
constexpr int LINE_HEIGHT = 22;
constexpr int BAR_HEIGHT = 16;
constexpr int BAR_GAP = 8;
constexpr int CONTENT_HEIGHT = 3 * LINE_HEIGHT + BAR_GAP + BAR_HEIGHT + BAR_GAP + LINE_HEIGHT;

std::string describeFile(const Entry& file)
{
    const std::string time = formatDateTime(file.modified);
    return formatBytes(file.size) + (time.empty() ? "" : ", " + time);
}

const char* verbFor(Progress::Activity activity)
{
    switch (activity) {
    case Progress::Activity::Measuring:     return "Counting files";
    case Progress::Activity::CheckingSpace: return "Checking free space";
    case Progress::Activity::Copying:       return "Copying";
    case Progress::Activity::Moving:        return "Moving";
    case Progress::Activity::Deleting:      return "Deleting";
    case Progress::Activity::Erasing:       return "Erasing";
    case Progress::Activity::Formatting:    return "Formatting";
    case Progress::Activity::Verifying:     return "Verifying";
    }

    return "";
}

} // namespace

// ---- On the thread of the user interface ------------------------------------

Status OperationDialog::run(const std::string& title, const std::function<Status(OperationListener&)>& operation)
{
    Platform& platform = screen_.platform();
    platform.runOnWorker([this, &operation, &platform] {
        const Status result = operation(*this);
        platform.refreshDrives();

        std::lock_guard<std::mutex> lock(mutex_);
        result_ = result;
        isDone_ = true;
    });

    screen_.notice().setStorageBusy(true);
    const Status result = showUntilDone(title);
    screen_.notice().setStorageBusy(false);
    return result;
}

Status OperationDialog::showUntilDone(const std::string& title)
{
    constexpr uint32_t REDRAW_INTERVAL_MS = 100;
    Platform& platform = screen_.platform();

    DialogBox box(screen_, title, WIDTH, CONTENT_HEIGHT, {{Button::B, "Cancel"}});
    screen_.show();

    uint32_t drawnAt = platform.milliseconds() - REDRAW_INTERVAL_MS;
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);

        if (isDone_)
            return result_;

        const Progress progress = progress_;
        const Prompt prompt = prompt_;
        const bool isStopping = isCancelRequested_;
        lock.unlock();

        if (prompt) {
            prompt();

            lock.lock();
            prompt_ = nullptr;
            lock.unlock();
            promptAnswered_.notify_one();

            speedSamples_.clear(); // the time that the user took does not count
        }

        if (platform.milliseconds() - drawnAt >= REDRAW_INTERVAL_MS) {
            drawnAt = platform.milliseconds();
            measureSpeed(progress.bytesCopied);
            draw(box, progress, isStopping);
        }

        if (screen_.nextFrame().has(Button::B)) {
            lock.lock();
            isCancelRequested_ = true;
        }
    }
}

void OperationDialog::measureSpeed(uint64_t bytesCopied)
{
    constexpr uint32_t INTERVAL_MS = 500; // a figure that changes more often cannot be read
    constexpr uint32_t WINDOW_MS = 3000;  // evens out that the bytes arrive in large pieces

    const uint32_t now = screen_.platform().milliseconds();
    if (!speedSamples_.empty() && now - speedSamples_.back().time < INTERVAL_MS)
        return;

    if (bytesCopied == 0)
        speedSamples_.clear(); // the time before the first byte does not count either

    speedSamples_.push_back({now, bytesCopied});
    while (now - speedSamples_.front().time > WINDOW_MS)
        speedSamples_.pop_front();
}

// "1.1 MB/s, 2:30 left", or nothing before there is anything to say.
std::string OperationDialog::describeSpeed(uint64_t bytesLeft) const
{
    const SpeedSample& oldest = speedSamples_.front();
    const SpeedSample& latest = speedSamples_.back();
    if (latest.time == oldest.time)
        return "";

    const uint64_t bytesPerSecond = (latest.bytesCopied - oldest.bytesCopied) * 1000 / (latest.time - oldest.time);
    const std::string speed = formatBytes(bytesPerSecond) + "/s";
    return bytesPerSecond == 0 ? speed : speed + ", " + formatDuration(uint32_t(bytesLeft / bytesPerSecond)) + " left";
}

void OperationDialog::draw(DialogBox& box, const Progress& progress, bool isStopping)
{
    box.clear();
    Canvas& canvas = screen_.canvas();
    Rect line = {box.content().x, box.content().y, box.content().width, LINE_HEIGHT};

    drawSpinner(canvas, line, screen_.platform().milliseconds() / SPINNER_INTERVAL_MS);
    const Rect activity = {line.x + ICON_WIDTH + theme::PADDING, line.y, 0, line.height};
    canvas.drawText(BODY_FONT, activity, theme::TEXT, isStopping ? "Stopping" : verbFor(progress.activity));

    if (progress.itemsTotal > 0) {
        const std::string items = std::to_string(progress.itemsDone) + " of "
                                + formatCount(progress.itemsTotal, "item", "items");
        canvas.drawText(BODY_FONT, line, theme::TEXT, items, Align::Right);
    }

    line.y += LINE_HEIGHT;
    if (!progress.itemPath.empty()) {
        const std::string folder = displayPath("", path::parentOf(progress.itemPath));
        canvas.drawText(BODY_FONT, line, theme::FAINT_TEXT, fitPath(BODY_FONT, folder, line.width));

        const Rect name = {line.x, line.y + LINE_HEIGHT, line.width, line.height};
        canvas.drawText(BODY_FONT, name, theme::TEXT, fitName(BODY_FONT, path::nameOf(progress.itemPath), name.width));
    }

    line.y += 2 * LINE_HEIGHT + BAR_GAP;

    // A tree may consist of empty files, so items count if there are no bytes. Deleting, and moving within a drive,
    // have no total at all: the bar stays empty.
    const bool countsBytes = progress.bytesTotal > 0;
    const uint64_t done = countsBytes ? progress.bytesDone : progress.itemsDone;
    const uint64_t total = countsBytes ? progress.bytesTotal : progress.itemsTotal;

    const Rect bar = {line.x, line.y, line.width, BAR_HEIGHT};
    canvas.fill(bar, theme::TRACK);

    if (total > 0)
        canvas.fill({bar.x, bar.y, int(uint64_t(bar.width) * std::min(done, total) / total), bar.height},
                    theme::ACCENT);

    canvas.drawFrame(bar, theme::BORDER);

    line.y += BAR_HEIGHT + BAR_GAP;
    if (countsBytes) {
        const uint64_t bytesLeft = progress.bytesTotal - std::min(progress.bytesDone, progress.bytesTotal);
        canvas.drawText(BODY_FONT, line, theme::FAINT_TEXT,
                        formatBytes(progress.bytesDone) + " of " + formatBytes(progress.bytesTotal));
        canvas.drawText(BODY_FONT, line, theme::TEXT, describeSpeed(bytesLeft), Align::Right);
    }

    screen_.show(box.content());
}

// ---- On the storage worker --------------------------------------------------

void OperationDialog::onProgress(const Progress& progress)
{
    std::lock_guard<std::mutex> lock(mutex_);
    progress_ = progress;
}

bool OperationDialog::isCancelRequested()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return isCancelRequested_;
}

void OperationDialog::showAndWait(Prompt prompt)
{
    std::unique_lock<std::mutex> lock(mutex_);
    prompt_ = std::move(prompt);
    promptAnswered_.wait(lock, [this] { return !prompt_; });
}

ConflictAnswer OperationDialog::askAboutConflict(const Entry& source, const Entry& target, const char* criticalReason)
{
    constexpr ConflictAnswer ANSWERS[] = {ConflictAnswer::Skip, ConflictAnswer::SkipAll, ConflictAnswer::Replace,
                                          ConflictAnswer::ReplaceAll};
    int choice = NO_CHOICE;
    showAndWait([this, &source, &target, criticalReason, &choice] {
        const std::string message = inQuotes(target.name) + "\nNew: " + describeFile(source)
                                  + "\nExisting: " + describeFile(target);
        if (criticalReason)
            choice = choose(screen_, CRITICAL_TITLE, message + "\n" + criticalReason,
                            {"Skip", "Skip all critical files", "Replace anyway", "Replace all, even critical files"});
        else
            choice = choose(screen_, "File already exists", message, {"Skip", "Skip all", "Replace", "Replace all"});
    });

    return choice == NO_CHOICE ? ConflictAnswer::Cancel : ANSWERS[choice];
}

ErrorAnswer OperationDialog::askAboutError(const std::string& path, Status error)
{
    constexpr ErrorAnswer ANSWERS[] = {ErrorAnswer::Retry, ErrorAnswer::Skip, ErrorAnswer::SkipAll};
    int choice = NO_CHOICE;
    showAndWait([this, &path, error, &choice] {
        choice = choose(screen_, "Error", displayPath("", path) + "\n" + describe(error),
                        {"Try again", "Skip", "Skip all errors"});
    });

    return choice == NO_CHOICE ? ErrorAnswer::Cancel : ANSWERS[choice];
}

bool OperationDialog::askAboutSpace(uint64_t neededBytes, uint64_t freeBytes)
{
    bool wantsToContinue = false;
    showAndWait([this, neededBytes, freeBytes, &wantsToContinue] {
        const std::string message = "Needs " + formatBytes(neededBytes) + ", but only " + formatBytes(freeBytes)
                                  + " free. Continue anyway?";
        wantsToContinue = confirm(screen_, "Not enough space", message, "Continue");
    });

    return wantsToContinue;
}
