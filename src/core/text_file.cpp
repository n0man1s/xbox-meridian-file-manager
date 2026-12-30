// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/text_file.h"

#include "core/path.h"

namespace {

Status readFile(Volume& volume, const std::string& path, uint32_t maxBytes, std::string& contents)
{
    std::unique_ptr<FileReader> reader;
    if (const Status status = volume.openFile(path, reader); status != Status::Ok)
        return status;
    if (reader->size() > maxBytes)
        return Status::FileTooLarge;

    contents.resize(size_t(reader->size()));
    uint32_t count = 0;
    if (const Status status = reader->read(contents.data(), uint32_t(contents.size()), count); status != Status::Ok)
        return status;

    return count == contents.size() ? Status::Ok : Status::Corrupt;
}

// Ok if the file has these contents, or FileChanged if it has others.
Status compareFile(Volume& volume, const std::string& path, const std::string& contents)
{
    std::string found;
    const Status status = readFile(volume, path, uint32_t(contents.size()), found);
    const bool isDifferent = status == Status::FileTooLarge || (status == Status::Ok && found != contents);
    return isDifferent ? Status::FileChanged : status;
}

} // namespace

Status TextFile::load(uint32_t maxBytes, std::string& contents)
{
    Entry file;
    if (const Status status = volume_->stat(path_, file); status != Status::Ok)
        return status;

    attributes_ = file.attributes;

    if (const Status status = readFile(*volume_, path_, maxBytes, contents); status != Status::Ok)
        return status;

    contents_ = contents;
    return Status::Ok;
}

Status TextFile::checkWritable() const
{
    // Other programs can create names that this one could not give to the new file at the end.
    return isLegalName(path::nameOf(path_), volume_->nameRules()) ? volume_->checkWritable() : Status::InvalidName;
}

Status TextFile::save(const std::string& contents)
{
    if (const Status status = checkWritable(); status != Status::Ok)
        return status;

    if (!newFile_.path.empty()) { // from an earlier attempt
        if (const Status status = newFile_.isComplete ? putNewFileInPlace() : removeNewFile(); status != Status::Ok)
            return status;
    }

    std::string newPath;
    if (const Status status = volume_->findUnusedPath(path_, newPath); status != Status::Ok)
        return status;

    newFile_ = {newPath, contents, false};
    if (const Status status = createNewFile(); status != Status::Ok)
        return status;
    if (const Status status = putNewFileInPlace(); status != Status::Ok)
        return status;

    // These are last, because they could be in the way before.
    return attributes_ == Attributes() ? Status::Ok : volume_->setAttributes(path_, attributes_);
}

Status TextFile::createNewFile()
{
    const std::string& contents = newFile_.contents;
    std::unique_ptr<FileWriter> writer;
    if (const Status status = volume_->createFile(newFile_.path, contents.size(), writer); status != Status::Ok)
        return status;

    if (!contents.empty()) {
        if (const Status status = writer->write(contents.data(), uint32_t(contents.size())); status != Status::Ok)
            return status;
    }

    const Status status = writer->commit(currentDateTime(), {});
    newFile_.isComplete = status == Status::Ok;
    return status;
}

Status TextFile::removeNewFile()
{
    if (const Status status = volume_->removeAnyway(newFile_.path); status != Status::Ok && status != Status::NotFound)
        return status;

    newFile_ = {};
    return Status::Ok;
}

Status TextFile::putNewFileInPlace()
{
    // This is enough if the old file is gone. It also has to come first because the new file can have both names if the
    // drive was pulled out during an earlier attempt. Deleting one of them would destroy it.
    Status status = volume_->rename(newFile_.path, path_);
    if (status == Status::AlreadyExists) {
        status = volume_->removeAnyway(path_);
        if (status == Status::AccessDenied) { // The old file is still there, and not damaged.
            (void)volume_->setAttributes(path_, attributes_);
            newFile_.isComplete = false;
            (void)removeNewFile();
            return status;
        }

        if (status == Status::Ok)
            status = volume_->rename(newFile_.path, path_);
    }

    // This attempt, or an earlier one, may have failed after the file got its name.
    Entry newFile;
    if (status != Status::Ok && volume_->stat(newFile_.path, newFile) != Status::NotFound)
        return status;

    contents_ = std::move(newFile_.contents);
    newFile_ = {};
    return status == Status::NotFound ? Status::Ok : status;
}

Status TextFile::continueOn(Volume& volume)
{
    Status status = compareFile(volume, path_, contents_);
    bool hasNewContents = false;
    bool hasNewFile = false;
    if (!newFile_.path.empty()) {
        if (status == Status::FileChanged) { // The user may have given the new file its name.
            status = compareFile(volume, path_, newFile_.contents);
            hasNewContents = status == Status::Ok;
        }

        Status newFileStatus = compareFile(volume, newFile_.path, newFile_.contents);
        if (newFileStatus == Status::FileChanged && !newFile_.isComplete)
            newFileStatus = compareFile(volume, newFile_.path, "");

        hasNewFile = newFileStatus == Status::Ok;

        if (status == Status::NotFound && newFile_.isComplete)
            status = newFileStatus;
    }

    if (status != Status::Ok)
        return status == Status::NotFound ? Status::FileChanged : status;

    volume_ = &volume;

    if (hasNewContents)
        contents_ = newFile_.contents;

    if (!hasNewFile) // The user may have put another file there.
        newFile_ = {};

    return Status::Ok;
}
