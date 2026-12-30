// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "check.h"
#include "core/file_operation.h"
#include "core/path.h"
#include "volume_support.h"

#include <map>

// What the tests of FileOperation share.

// Gives prepared answers and counts the questions.
class ScriptedListener final : public OperationListener {
public:
    ConflictAnswer conflictAnswer = ConflictAnswer::Cancel;
    ConflictAnswer criticalAnswer = ConflictAnswer::Cancel;
    ErrorAnswer errorAnswer = ErrorAnswer::Skip;
    Status expectedError = Status::Ok; // Ok: no error may be reported at all
    bool acceptsLowSpace = false;
    int cancelAfterReports = -1;

    int conflicts = 0; // about files that are not critical
    int criticalConflicts = 0;
    int errors = 0;
    int spaceQuestions = 0;
    Progress lastProgress;

    void onProgress(const Progress& progress) override
    {
        CHECK(progress.bytesTotal == 0 || progress.bytesDone <= progress.bytesTotal);
        lastProgress = progress;

        if (cancelAfterReports > 0)
            --cancelAfterReports;
    }

    bool isCancelRequested() override { return cancelAfterReports == 0; }

    ConflictAnswer askAboutConflict(const Entry&, const Entry&, const char* criticalReason) override
    {
        ++(criticalReason ? criticalConflicts : conflicts);
        return criticalReason ? criticalAnswer : conflictAnswer;
    }

    ErrorAnswer askAboutError(const std::string&, Status error) override
    {
        CHECK_STATUS(expectedError, error);
        ++errors;
        return errorAnswer;
    }

    bool askAboutSpace(uint64_t, uint64_t) override
    {
        ++spaceQuestions;
        return acceptsLowSpace;
    }
};

// Path to contents for files, path with a trailing slash to "" for folders.
using Tree = std::map<std::string, std::string>;

inline void addToTree(Volume& volume, const std::string& folder, Tree& tree)
{
    std::vector<Entry> entries;
    CHECK_OK(volume.list(folder, entries));
    for (const Entry& entry : entries) {
        const std::string path = path::join(folder, entry.name);
        if (entry.isFolder) {
            tree[path + "/"] = "";
            addToTree(volume, path, tree);
            continue;
        }

        const std::string text = readText(volume, path);
        CHECK(text.size() == entry.size);
        tree[path] = text;
    }
}

inline Tree readTree(Volume& volume)
{
    Tree tree;
    addToTree(volume, path::ROOT, tree);
    return tree;
}

inline Selection select(Volume& volume, const std::string& folder, const std::vector<std::string>& names)
{
    Selection selection{volume, folder, {}};
    for (const std::string& name : names) {
        Entry entry;
        CHECK_OK(volume.stat(path::join(folder, name), entry));
        selection.items.push_back(entry);
    }

    return selection;
}

inline void removeEverything(Volume& volume)
{
    std::vector<Entry> entries;
    CHECK_OK(volume.list(path::ROOT, entries));
    ScriptedListener listener;
    CHECK_OK(FileOperation(listener).remove({volume, path::ROOT, entries}));
    CHECK(readTree(volume).empty() && listener.errors == 0);
}
