// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/progress.h"
#include "core/volume.h"

#include <optional>
#include <set>
#include <vector>

struct Measurement {
    uint32_t files = 0;
    uint32_t folders = 0;
    uint64_t bytes = 0;
};

enum class ConflictAnswer : uint8_t { Replace, ReplaceAll, Skip, SkipAll, Cancel };
enum class ErrorAnswer : uint8_t { Retry, Skip, SkipAll, Cancel };

// How an operation talks to the user. Called on the thread that runs the
// operation, which waits for the answer.
class OperationListener : public ProgressListener {
public:
    // A file of that name exists at the target. `criticalReason` is what Volume::criticalReason() says about it.
    // See rememberForAll() for what the answer means for further files.
    virtual ConflictAnswer askAboutConflict(const Entry& source, const Entry& target, const char* criticalReason) = 0;
    virtual ErrorAnswer askAboutError(const std::string& path, Status error) = 0;

    // The target probably lacks room. Returns true to try anyway.
    virtual bool askAboutSpace(uint64_t neededBytes, uint64_t freeBytes) = 0;
};

// Some items of one folder, as marked by the user.
struct Selection {
    Volume& volume;
    std::string folder;
    std::vector<Entry> items;
};

// Copies, moves, deletes and measures whole folder trees, within a volume or
// from one to another. One object runs one operation, but can measure several selections.
//
// Every method returns Ok when all items were handled or deliberately skipped,
// Canceled when the user stopped it, and an error only when going on is
// pointless, for example because a drive was pulled out.
class FileOperation {
public:
    explicit FileOperation(OperationListener& listener);

    Status copy(const Selection& selection, Volume& target, const std::string& targetFolder);
    Status move(const Selection& selection, Volume& target, const std::string& targetFolder);
    Status remove(const Selection& selection);
    Status measure(const Selection& selection, Measurement& measurement);

private:
    enum class Outcome : uint8_t { Done, Skipped, Stopped }; // Stopped: the reason is in stopReason_

    // Names already taken in the target folder by this operation, as text::foldCase() makes them.
    using UsedNames = std::set<std::string>;

    enum class Unreadable : uint8_t { IsAnError, CountsAsEmpty }; // what to do about such a folder

    Status transfer(const Selection& selection, Volume& target, const std::string& targetFolder);
    Status removeAll(const Selection& selection);

    Outcome transferItem(const Entry& item, const std::string& sourcePath, const std::string& targetFolder,
                         UsedNames& usedNames, int depth);
    Outcome transferFolder(const Entry& folder, const std::string& sourcePath, const std::string& targetPath,
                           int depth);
    Outcome transferFile(const Entry& file, const std::string& sourcePath, const std::string& targetPath);
    Outcome replaceFile(const Entry& file, const std::string& sourcePath, const Entry& oldFile,
                        const std::string& targetPath);
    Status placeFile(const Entry& file, const std::string& sourcePath, const std::string& targetPath);
    Status copyFile(const Entry& file, const std::string& sourcePath, const std::string& targetPath);
    Status removeUnfinishedCopy(const std::string& path);
    Status prepareFolder(const Entry& folder, const std::string& targetPath);

    Outcome settleConflict(const Entry& file, const std::string& sourcePath, const std::string& targetPath,
                           std::optional<Entry>& oldFile);
    bool completeEarlierMove(const std::string& sourcePath, const std::string& targetPath);
    Status checkReplacement(const std::string& sourcePath, const Entry& oldFile, Status whyNotBeside);
    Status checkSpace(uint64_t neededBytes, SpaceInfo& space);

    Outcome removeItem(Volume& volume, const Entry& item, const std::string& path, int depth);

    Status measureAll(const Selection& selection, Unreadable unreadable, Measurement& measurement);
    Status measureItems(Volume& volume, const std::string& folder, const std::vector<Entry>& items,
                        Unreadable unreadable, Measurement& measurement, int depth);
    Status measureFolder(Volume& volume, const std::string& folder, Unreadable unreadable, Measurement& measurement,
                         int depth);

    // Runs `attempt` until it succeeds or the user gives up on this item.
    template <typename Attempt>
    Outcome attemptWithRetry(const std::string& path, Attempt attempt);
    Outcome removeWithRetry(Volume& volume, const std::string& path);

    void rememberForAll(ConflictAnswer answer, bool isCritical);

    // Brings both volumes into a state in which their drives can be pulled out.
    Status settle();
    Status finish(Status status);

    std::string chooseTargetName(const std::string& name, UsedNames& usedNames) const;
    bool isRenamePossible() const { return isMove_ && source_ == target_; }

    void showItem(const std::string& path);
    Status beginItem(const std::string& path, int depth);
    Outcome stop(Status reason);

    OperationListener& listener_;
    Progress progress_;

    Volume* source_ = nullptr;
    Volume* target_ = nullptr;
    bool isMove_ = false;

    std::optional<ConflictAnswer> answerForAll_; // ReplaceAll or SkipAll, once the user has said so
    std::optional<ConflictAnswer> answerForAllCritical_;
    bool skipAllErrors_ = false;

    Status stopReason_ = Status::Ok;
    Status lastError_ = Status::Ok; // of the last attempt that failed
    std::string unfinishedCopy_;    // what copyFile() has begun last, unless it was completed
    std::vector<uint8_t> buffer_;
};
