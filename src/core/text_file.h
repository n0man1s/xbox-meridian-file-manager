// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/volume.h"

#include <string>

// A file that is read as a whole, edited and written back. Only for the storage worker.
class TextFile {
public:
    TextFile(Volume& volume, const std::string& path) : volume_(&volume), path_(path) {}

    // Fails with FileTooLarge if the file has more than `maxBytes`.
    Status load(uint32_t maxBytes, std::string& contents);

    // Whether save() has a chance, or why not.
    Status checkWritable() const;

    // Replaces the contents. The old file stays until the new one is complete, so there has to be room for both.
    // Can be tried again after an error.
    Status save(const std::string& contents);

    // Where a complete text is if save() could not give it the right name at the end. The file itself may be missing
    // then. After further attempts that have failed, it may be an older text. Empty otherwise.
    std::string strandedPath() const { return newFile_.isComplete ? newFile_.path : ""; }

    // Goes on with a drive that was pulled out and is back as another volume, whether save() has failed in between or
    // not. Fails with FileChanged if it does not have the file as it was left.
    Status continueOn(Volume& volume);

private:
    // Is written beside the old file and takes its place then. If that has failed, the next attempt starts with this
    // one.
    struct NewFile {
        std::string path; // empty if there is none
        std::string contents;
        bool isComplete = false;
    };

    Status createNewFile();
    Status removeNewFile();
    Status putNewFileInPlace();

    Volume* volume_;
    std::string path_;
    Attributes attributes_;
    std::string contents_; // what the file has, if it is there
    NewFile newFile_;
};
