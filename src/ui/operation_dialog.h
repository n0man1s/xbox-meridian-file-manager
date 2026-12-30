// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/file_operation.h"
#include "ui/screen.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

// Runs a long operation on the storage worker while showing its progress. One
// object runs one operation.
//
// The operation asks its questions on the worker, but only the thread of the
// user interface may show a dialog. So the worker leaves a prompt behind and
// sleeps until run() has shown it and stored the answer.
class OperationDialog final : private OperationListener {
public:
    explicit OperationDialog(Screen& screen) : screen_(screen) {}

    // Returns the result of `operation` once it has ended or the user has canceled it.
    Status run(const std::string& title, const std::function<Status(OperationListener&)>& operation);

private:
    using Prompt = std::function<void()>;

    void onProgress(const Progress& progress) override;
    bool isCancelRequested() override;
    ConflictAnswer askAboutConflict(const Entry& source, const Entry& target, const char* criticalReason) override;
    ErrorAnswer askAboutError(const std::string& path, Status error) override;
    bool askAboutSpace(uint64_t neededBytes, uint64_t freeBytes) override;

    Status showUntilDone(const std::string& title);
    void showAndWait(Prompt prompt);
    void draw(DialogBox& box, const Progress& progress, bool isStopping);
    void measureSpeed(uint64_t bytesCopied);
    std::string describeSpeed(uint64_t bytesLeft) const;

    // How much had been copied at some moment.
    struct SpeedSample {
        uint32_t time;
        uint64_t bytesCopied;
    };

    Screen& screen_;
    std::deque<SpeedSample> speedSamples_; // of the last few seconds, the oldest first

    std::mutex mutex_; // guards what follows
    std::condition_variable promptAnswered_;
    Progress progress_;
    Prompt prompt_;
    bool isCancelRequested_ = false;
    bool isDone_ = false;
    Status result_ = Status::Ok;
};
