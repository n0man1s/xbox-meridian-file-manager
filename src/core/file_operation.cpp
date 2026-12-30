// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/file_operation.h"

#include "core/path.h"
#include "core/text.h"

namespace {

constexpr uint32_t COPY_BUFFER_BYTES = 256 * 1024;
constexpr int MAX_FOLDER_DEPTH = 100; // deeper than any real folder tree: the file system is damaged

// It is fine if the item has the new name already, because an earlier attempt may have failed after that.
Status renameCompletely(Volume& volume, const std::string& from, const std::string& to)
{
    const Status status = volume.rename(from, to);
    Entry renamed;
    return status == Status::NotFound && volume.stat(to, renamed) == Status::Ok ? Status::Ok : status;
}

// A folder that is only a link to another one, as NTFS has them, holds nothing itself.
Status listOwnContents(Volume& volume, const std::string& folder, std::vector<Entry>& entries)
{
    const Status status = volume.list(folder, entries);
    return status == Status::WindowsOnly ? Status::Ok : status;
}

} // namespace

FileOperation::FileOperation(OperationListener& listener) : listener_(listener)
{}

// ---- Copy and move ----------------------------------------------------------

Status FileOperation::copy(const Selection& selection, Volume& target, const std::string& targetFolder)
{
    isMove_ = false;
    return finish(transfer(selection, target, targetFolder));
}

Status FileOperation::move(const Selection& selection, Volume& target, const std::string& targetFolder)
{
    isMove_ = true;
    return finish(transfer(selection, target, targetFolder));
}

Status FileOperation::transfer(const Selection& selection, Volume& target, const std::string& targetFolder)
{
    source_ = &selection.volume;
    target_ = &target;

    if (!target.isWritable())
        return target.checkWritable();
    if (isMove_ && !source_->isWritable())
        return source_->checkWritable();

    if (source_ == target_ && path::isSame(selection.folder, targetFolder))
        return Status::SameFolder;

    // Moving within a volume only rewrites directory entries, so there is nothing to measure.
    if (!isRenamePossible()) {
        Measurement measurement;
        // A folder that cannot be read is reported when it is its turn, so that the user can skip it.
        if (const Status status = measureAll(selection, Unreadable::CountsAsEmpty, measurement); status != Status::Ok)
            return status;

        progress_.activity = Progress::Activity::CheckingSpace;
        showItem("");

        const uint64_t neededBytes = target.spaceNeededFor(measurement.bytes);
        SpaceInfo space;
        if (const Status status = checkSpace(neededBytes, space); status != Status::Ok)
            return status;
        if (neededBytes > space.freeBytes && !listener_.askAboutSpace(neededBytes, space.freeBytes))
            return Status::Canceled;

        progress_.bytesTotal = measurement.bytes;
        progress_.itemsTotal = measurement.files + measurement.folders;
        buffer_.resize(COPY_BUFFER_BYTES);
    }

    progress_.activity = isMove_ ? Progress::Activity::Moving : Progress::Activity::Copying;

    UsedNames usedNames;
    for (const Entry& item : selection.items) {
        const std::string sourcePath = path::join(selection.folder, item.name);
        if (transferItem(item, sourcePath, targetFolder, usedNames, 0) == Outcome::Stopped)
            return stopReason_;
    }

    return Status::Ok;
}

FileOperation::Outcome FileOperation::transferItem(const Entry& item, const std::string& sourcePath,
                                                   const std::string& targetFolder, UsedNames& usedNames, int depth)
{
    if (const Status status = beginItem(sourcePath, depth); status != Status::Ok)
        return stop(status);

    const std::string targetPath = path::join(targetFolder, chooseTargetName(item.name, usedNames));
    const uint64_t bytesDoneBefore = progress_.bytesDone;
    const Outcome outcome = item.isFolder ? transferFolder(item, sourcePath, targetPath, depth)
                                          : transferFile(item, sourcePath, targetPath);
    if (outcome == Outcome::Skipped && !item.isFolder)
        progress_.bytesDone = bytesDoneBefore + item.size; // keeps the total reachable

    ++progress_.itemsDone;
    return outcome;
}

FileOperation::Outcome FileOperation::transferFolder(const Entry& folder, const std::string& sourcePath,
                                                     const std::string& targetPath, int depth)
{
    if (source_ == target_ && path::isSameOrInside(targetPath, sourcePath))
        return attemptWithRetry(sourcePath, [] { return Status::IntoItself; });

    if (isRenamePossible()) {
        Entry existing;
        if (target_->stat(targetPath, existing) == Status::NotFound || completeEarlierMove(sourcePath, targetPath))
            return attemptWithRetry(sourcePath, [&] { return renameCompletely(*source_, sourcePath, targetPath); });
    }

    std::vector<Entry> children;
    if (const Outcome outcome = attemptWithRetry(sourcePath, [&] { return source_->list(sourcePath, children); });
        outcome != Outcome::Done)
        return outcome;

    // Folders of the same name are merged.
    if (const Outcome outcome = attemptWithRetry(targetPath, [&] { return prepareFolder(folder, targetPath); });
        outcome != Outcome::Done)
        return outcome;

    UsedNames usedNames;
    bool isComplete = true;
    for (const Entry& child : children) {
        const Outcome outcome = transferItem(child, path::join(sourcePath, child.name), targetPath, usedNames,
                                             depth + 1);
        if (outcome == Outcome::Stopped)
            return outcome;

        isComplete &= outcome == Outcome::Done;
    }

    if (!isComplete)
        return Outcome::Skipped; // something stayed behind, so the source folder has to stay too

    return isMove_ ? removeWithRetry(*source_, sourcePath) : Outcome::Done;
}

FileOperation::Outcome FileOperation::transferFile(const Entry& file, const std::string& sourcePath,
                                                   const std::string& targetPath)
{
    if (file.size > target_->maxFileSize())
        return attemptWithRetry(sourcePath, [] { return Status::FileTooLarge; });

    std::optional<Entry> oldFile;
    if (const Outcome outcome = settleConflict(file, sourcePath, targetPath, oldFile); outcome != Outcome::Done)
        return outcome;

    const Outcome outcome = oldFile
                              ? replaceFile(file, sourcePath, *oldFile, targetPath)
                              : attemptWithRetry(sourcePath, [&] { return placeFile(file, sourcePath, targetPath); });
    if (outcome != Outcome::Done || !isMove_ || isRenamePossible())
        return outcome;

    return removeWithRetry(*source_, sourcePath);
}

// Puts a file where another one is. That one stays until the new one is complete, provided that there is room for both.
FileOperation::Outcome FileOperation::replaceFile(const Entry& file, const std::string& sourcePath,
                                                  const Entry& oldFile, const std::string& targetPath)
{
    std::string newPath;
    const auto chooseNewPath = [&] { return target_->findUnusedPath(targetPath, newPath); };
    if (const Outcome outcome = attemptWithRetry(targetPath, chooseNewPath); outcome != Outcome::Done)
        return outcome;

    bool isBesideOldFile = false;
    const auto placeBeside = [&] {
        const Status status = placeFile(file, sourcePath, newPath);
        isBesideOldFile = status == Status::Ok;
        const bool hasNoRoom = status == Status::DiskFull || status == Status::DirectoryFull;
        return hasNoRoom ? checkReplacement(sourcePath, oldFile, status) : status;
    };
    if (const Outcome outcome = attemptWithRetry(sourcePath, placeBeside); outcome != Outcome::Done)
        return outcome;

    if (const Outcome outcome = removeWithRetry(*target_, targetPath); outcome != Outcome::Done) {
        // After any other error the old file may be damaged. Then the new one stays, under its other name.
        if (isBesideOldFile && lastError_ == Status::AccessDenied)
            (void)(isRenamePossible() ? target_->rename(newPath, sourcePath) : target_->removeAnyway(newPath));

        return outcome;
    }

    if (isBesideOldFile) // if this fails, the new file keeps its other name, so that nothing is lost
        return attemptWithRetry(newPath, [&] { return renameCompletely(*target_, newPath, targetPath); });

    // In a full folder there may be no room for a longer name than the old one.
    const std::string oldPath = path::join(path::parentOf(targetPath), oldFile.name);
    return attemptWithRetry(sourcePath, [&] { return placeFile(file, sourcePath, oldPath); });
}

// Puts a file where there is none yet.
Status FileOperation::placeFile(const Entry& file, const std::string& sourcePath, const std::string& targetPath)
{
    return isRenamePossible() ? renameCompletely(*source_, sourcePath, targetPath)
                              : copyFile(file, sourcePath, targetPath);
}

Status FileOperation::copyFile(const Entry& file, const std::string& sourcePath, const std::string& targetPath)
{
    const uint64_t bytesDoneBefore = progress_.bytesDone;
    const auto abandon = [&](Status status) {
        progress_.bytesDone = bytesDoneBefore;
        return status;
    };

    if (const Status status = removeUnfinishedCopy(targetPath); status != Status::Ok)
        return status;

    std::unique_ptr<FileReader> reader;
    if (const Status status = source_->openFile(sourcePath, reader); status != Status::Ok)
        return status;

    std::unique_ptr<FileWriter> writer;
    const uint64_t size = reader->size();
    const Status created = target_->createFile(targetPath, size, writer);
    if (created != Status::AlreadyExists)
        unfinishedCopy_ = targetPath;

    if (created != Status::Ok)
        return created;

    for (;;) {
        uint32_t count = 0;
        if (const Status status = reader->read(buffer_.data(), COPY_BUFFER_BYTES, count); status != Status::Ok)
            return abandon(status);

        if (count == 0)
            break;

        if (const Status status = writer->write(buffer_.data(), count); status != Status::Ok)
            return abandon(status);

        progress_.bytesDone += count;
        progress_.bytesCopied += count;
        listener_.onProgress(progress_);

        if (listener_.isCancelRequested())
            return abandon(Status::Canceled);
    }

    if (progress_.bytesDone - bytesDoneBefore != size)
        return abandon(Status::Corrupt);

    if (const Status status = writer->commit(file.modified, file.attributes); status != Status::Ok)
        return abandon(status);

    unfinishedCopy_.clear();
    return Status::Ok;
}

// A volume removes an unfinished file itself, unless its drive fails then as well. In that
// case the next attempt has to do it. `path` was unused before the first one.
Status FileOperation::removeUnfinishedCopy(const std::string& path)
{
    if (path != unfinishedCopy_)
        return Status::Ok;

    const Status status = target_->removeAnyway(path);
    return status == Status::NotFound ? Status::Ok : status;
}

// Makes sure that a folder exists at `targetPath`.
Status FileOperation::prepareFolder(const Entry& folder, const std::string& targetPath)
{
    Entry existing;
    const Status status = target_->stat(targetPath, existing);
    if (status == Status::Ok)
        return existing.isFolder ? Status::Ok : Status::AlreadyExists;
    if (status != Status::NotFound)
        return status;

    if (const Status created = target_->createFolder(targetPath); created != Status::Ok)
        return created;

    // Read-only means nothing for a folder's contents, but some systems refuse to add files to it.
    Attributes attributes = folder.attributes;
    attributes.readOnly = false;
    return attributes == Attributes() ? Status::Ok : target_->setAttributes(targetPath, attributes);
}

// Looks for a file that is in the way at `targetPath`. Done means that there is none, or that
// the user wants `oldFile` to be replaced.
FileOperation::Outcome FileOperation::settleConflict(const Entry& file, const std::string& sourcePath,
                                                     const std::string& targetPath, std::optional<Entry>& oldFile)
{
    Entry existing;
    bool exists = false;
    const Outcome outcome = attemptWithRetry(targetPath, [&] {
        const Status status = target_->stat(targetPath, existing);
        exists = status == Status::Ok;
        if (exists && existing.isFolder)
            return Status::AlreadyExists;

        return status == Status::NotFound ? Status::Ok : status;
    });
    if (outcome != Outcome::Done || !exists || completeEarlierMove(sourcePath, targetPath))
        return outcome;

    const char* const criticalReason = target_->criticalReason(targetPath);
    std::optional<ConflictAnswer> answer = criticalReason ? answerForAllCritical_ : answerForAll_;
    if (!answer) {
        (void)settle();
        answer = listener_.askAboutConflict(file, existing, criticalReason);
        rememberForAll(*answer, criticalReason != nullptr);
    }

    if (*answer == ConflictAnswer::Cancel)
        return stop(Status::Canceled);
    if (*answer == ConflictAnswer::Skip || *answer == ConflictAnswer::SkipAll)
        return Outcome::Skipped;

    oldFile = existing;
    return Outcome::Done;
}

// If the drive was pulled out while an item was moved within it, the item can have both names. Deleting one of them
// would destroy it, but a volume recognizes this when it renames the item again, and only takes the old name away.
bool FileOperation::completeEarlierMove(const std::string& sourcePath, const std::string& targetPath)
{
    return isRenamePossible() && source_->rename(sourcePath, targetPath) == Status::Ok;
}

// An answer for all files goes for those of the same kind, critical or not. Whoever has all critical
// files replaced means the others, too. Whoever keeps all of the others also keeps the critical ones.
void FileOperation::rememberForAll(ConflictAnswer answer, bool isCritical)
{
    if (answer != ConflictAnswer::ReplaceAll && answer != ConflictAnswer::SkipAll)
        return;

    if (isCritical || answer == ConflictAnswer::SkipAll)
        answerForAllCritical_ = answer;

    if (!isCritical || answer == ConflictAnswer::ReplaceAll)
        answerForAll_ = answer;
}

// Ok if a file that does not fit beside `oldFile` is certain to fit once that one is gone.
Status FileOperation::checkReplacement(const std::string& sourcePath, const Entry& oldFile, Status whyNotBeside)
{
    uint64_t size = 0; // a file that only gets another name brings its contents along
    if (!isRenamePossible()) {
        std::unique_ptr<FileReader> reader;
        if (const Status status = source_->openFile(sourcePath, reader); status != Status::Ok)
            return status;

        size = reader->size();
    }

    const uint64_t neededBytes = target_->largestNeedFor(size);
    SpaceInfo space;
    if (const Status status = checkSpace(neededBytes, space); status != Status::Ok)
        return status;

    return neededBytes <= space.freeBytes + oldFile.allocatedBytes ? Status::Ok : whyNotBeside;
}

// Adapts a name to the target's rules. Two names that would end up the same get numbers. That includes
// names like É and é on FATX, because the console's kernel may take them for the same one.
std::string FileOperation::chooseTargetName(const std::string& name, UsedNames& usedNames) const
{
    const NameRules& rules = target_->nameRules();
    std::string targetName = makeLegalName(name, rules);
    for (unsigned number = 2; !usedNames.insert(text::foldCase(targetName)).second; ++number)
        targetName = makeNumberedName(name, number, rules);

    return targetName;
}

// ---- Delete -----------------------------------------------------------------

Status FileOperation::remove(const Selection& selection)
{
    source_ = &selection.volume;
    target_ = &selection.volume;
    return finish(removeAll(selection));
}

Status FileOperation::removeAll(const Selection& selection)
{
    if (!selection.volume.isWritable())
        return selection.volume.checkWritable();

    progress_.activity = Progress::Activity::Deleting;

    for (const Entry& item : selection.items) {
        if (removeItem(selection.volume, item, path::join(selection.folder, item.name), 0) == Outcome::Stopped)
            return stopReason_;
    }

    return Status::Ok;
}

FileOperation::Outcome FileOperation::removeItem(Volume& volume, const Entry& item, const std::string& path, int depth)
{
    if (const Status status = beginItem(path, depth); status != Status::Ok)
        return stop(status);

    if (item.isFolder) {
        std::vector<Entry> children;
        if (const Outcome outcome = attemptWithRetry(path, [&] { return listOwnContents(volume, path, children); });
            outcome != Outcome::Done)
            return outcome;

        bool isComplete = true;
        for (const Entry& child : children) {
            const Outcome outcome = removeItem(volume, child, path::join(path, child.name), depth + 1);
            if (outcome == Outcome::Stopped)
                return outcome;

            isComplete &= outcome == Outcome::Done;
        }

        if (!isComplete)
            return Outcome::Skipped;
    }

    return removeWithRetry(volume, path);
}

// ---- Measure ----------------------------------------------------------------

Status FileOperation::measure(const Selection& selection, Measurement& measurement)
{
    return measureAll(selection, Unreadable::IsAnError, measurement);
}

Status FileOperation::measureAll(const Selection& selection, Unreadable unreadable, Measurement& measurement)
{
    measurement = {};
    progress_ = {};
    return measureItems(selection.volume, selection.folder, selection.items, unreadable, measurement, 0);
}

// Adds these items of a folder, together with everything inside of them.
Status FileOperation::measureItems(Volume& volume, const std::string& folder, const std::vector<Entry>& items,
                                   Unreadable unreadable, Measurement& measurement, int depth)
{
    for (const Entry& item : items) {
        if (!item.isFolder) {
            ++measurement.files;
            measurement.bytes += item.size;
            continue;
        }

        ++measurement.folders;
        const std::string path = path::join(folder, item.name);
        if (const Status status = measureFolder(volume, path, unreadable, measurement, depth); status != Status::Ok)
            return status;
    }

    return Status::Ok;
}

Status FileOperation::measureFolder(Volume& volume, const std::string& folder, Unreadable unreadable,
                                    Measurement& measurement, int depth)
{
    if (const Status status = beginItem(folder, depth); status != Status::Ok)
        return status;

    std::vector<Entry> children;
    if (const Status status = listOwnContents(volume, folder, children); status != Status::Ok) {
        const bool countsAsEmpty = unreadable == Unreadable::CountsAsEmpty && status != Status::DeviceRemoved;
        return countsAsEmpty ? Status::Ok : status;
    }

    return measureItems(volume, folder, children, unreadable, measurement, depth + 1);
}

// ---- Shared by all operations -----------------------------------------------

template <typename Attempt>
FileOperation::Outcome FileOperation::attemptWithRetry(const std::string& path, Attempt attempt)
{
    for (;;) {
        const Status status = attempt();
        if (status == Status::Ok)
            return Outcome::Done;

        lastError_ = status;

        if (status == Status::Canceled || status == Status::DeviceRemoved)
            return stop(status);
        if (skipAllErrors_)
            return Outcome::Skipped;

        (void)settle(); // the user may take a while. If this fails, so will the next change.

        switch (listener_.askAboutError(path, status)) {
        case ErrorAnswer::Retry:   break;
        case ErrorAnswer::Skip:    return Outcome::Skipped;
        case ErrorAnswer::SkipAll: skipAllErrors_ = true; return Outcome::Skipped;
        case ErrorAnswer::Cancel:  return stop(Status::Canceled);
        }
    }
}

// Deletes a file or an empty folder. If one attempt fails, the item may be gone nevertheless.
FileOperation::Outcome FileOperation::removeWithRetry(Volume& volume, const std::string& path)
{
    bool hasFailed = false;
    return attemptWithRetry(path, [&] {
        const Status status = volume.removeAnyway(path);
        const bool isGone = status == Status::NotFound && hasFailed;
        hasFailed = true;
        return isGone ? Status::Ok : status;
    });
}

// Asks how much space the target has. It may take several steps to find out, which end once there is enough.
Status FileOperation::checkSpace(uint64_t neededBytes, SpaceInfo& space)
{
    do {
        if (listener_.isCancelRequested())
            return Status::Canceled;
        if (const Status status = target_->querySpace(space); status != Status::Ok)
            return status;
    } while (space.freeBytes < neededBytes && !space.isComplete);

    return Status::Ok;
}

Status FileOperation::settle()
{
    return firstError(target_->settle(), source_->settle());
}

// Returns the result of the whole operation. If a drive does not accept changes
// anymore, the user has to know, even after having canceled the operation.
Status FileOperation::finish(Status status)
{
    status = firstError(status, settle());
    status = firstError(target_->checkWritable(), status);
    return isMove_ ? firstError(source_->checkWritable(), status) : status;
}

void FileOperation::showItem(const std::string& path)
{
    progress_.itemPath = path;
    listener_.onProgress(progress_);
}

// To be called before anything is done with an item. Fails if the operation has to end here.
Status FileOperation::beginItem(const std::string& path, int depth)
{
    if (depth > MAX_FOLDER_DEPTH)
        return Status::Corrupt;

    showItem(path);
    return listener_.isCancelRequested() ? Status::Canceled : Status::Ok;
}

FileOperation::Outcome FileOperation::stop(Status reason)
{
    stopReason_ = reason;
    return Outcome::Stopped;
}
