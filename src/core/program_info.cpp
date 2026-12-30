// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/program_info.h"

#include "core/byte_order.h"
#include "core/text.h"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace {

// Enough for the headers of all programs. They usually have less than 16 KB.
constexpr uint32_t MAX_HEADER_BYTES = 64 * 1024;

// The images of games have at most 90 KB. XBMC4Gamers has the same limit.
constexpr uint32_t MAX_IMAGE_BYTES = 256 * 1024;

struct Section {
    uint32_t fileOffset = 0;
    uint32_t fileBytes = 0; // 0 if there is no such section
};

// The start of the file. The Xbox puts it at the base address, and all addresses in it are places in memory. Whatever a
// damaged file refers to outside of it counts as zero.
class ProgramHeader {
public:
    explicit ProgramHeader(std::vector<uint8_t> bytes)
        : bytes_(std::move(bytes)), baseAddress_(numberAt(BASE_ADDRESS_OFFSET))
    {}

    bool isValid() const { return hasTextAt(0, "XBEH"); }

    std::string title() const
    {
        constexpr uint32_t TITLE_OFFSET = 12;
        constexpr uint32_t MAX_LENGTH = 40; // in UTF-16. The zero at the end is missing if all of it is used.

        const uint32_t start = numberAt(CERTIFICATE_ADDRESS_OFFSET) - baseAddress_ + TITLE_OFFSET;
        std::vector<uint16_t> characters;
        for (uint32_t i = 0; i < MAX_LENGTH; ++i) {
            const uint16_t character = valueAt<uint16_t>(start + i * 2);
            if (character == 0)
                break;

            characters.push_back(std::max<uint16_t>(character, ' ')); // no line breaks and the like
        }

        const std::string title = text::fromUtf16(characters.data(), characters.size());
        const size_t first = title.find_first_not_of(' ');
        return first == std::string::npos ? "" : title.substr(first, title.find_last_not_of(' ') + 1 - first);
    }

    Section findSection(std::string_view name) const
    {
        constexpr uint32_t ENTRY_BYTES = 56;
        constexpr uint32_t FILE_OFFSET_OFFSET = 12;
        constexpr uint32_t FILE_BYTES_OFFSET = 16;
        constexpr uint32_t NAME_ADDRESS_OFFSET = 20;

        const uint32_t table = numberAt(SECTION_TABLE_ADDRESS_OFFSET) - baseAddress_;
        const uint32_t count = std::min<uint32_t>(numberAt(SECTION_COUNT_OFFSET), bytes_.size() / ENTRY_BYTES);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t entry = table + i * ENTRY_BYTES;
            if (hasTextAt(numberAt(entry + NAME_ADDRESS_OFFSET) - baseAddress_, name))
                return {numberAt(entry + FILE_OFFSET_OFFSET), numberAt(entry + FILE_BYTES_OFFSET)};
        }

        return {};
    }

private:
    static constexpr uint32_t BASE_ADDRESS_OFFSET = 0x104;
    static constexpr uint32_t CERTIFICATE_ADDRESS_OFFSET = 0x118;
    static constexpr uint32_t SECTION_COUNT_OFFSET = 0x11C;
    static constexpr uint32_t SECTION_TABLE_ADDRESS_OFFSET = 0x120;

    template <typename T>
    T valueAt(uint32_t offset) const
    {
        const bool isInside = offset < bytes_.size() && bytes_.size() - offset >= sizeof(T);
        return isInside ? readLittleEndian<T>(&bytes_[offset]) : T(0);
    }

    uint32_t numberAt(uint32_t offset) const { return valueAt<uint32_t>(offset); }

    bool hasTextAt(uint32_t offset, std::string_view text) const
    {
        const bool isInside = offset < bytes_.size() && bytes_.size() - offset >= text.size();
        return isInside && std::memcmp(&bytes_[offset], text.data(), text.size()) == 0;
    }

    std::vector<uint8_t> bytes_;
    uint32_t baseAddress_;
};

// Reads up to `maxBytes` from the middle of a file.
Status readPart(Volume& volume, const std::string& path, uint32_t offset, uint32_t maxBytes, std::vector<uint8_t>& part)
{
    std::unique_ptr<FileReader> reader;
    if (const Status status = volume.openFile(path, reader); status != Status::Ok)
        return status;

    const uint64_t available = reader->size() - std::min<uint64_t>(offset, reader->size());
    part.resize(size_t(std::min<uint64_t>(available, maxBytes)));
    if (part.empty())
        return Status::Ok;
    if (const Status status = reader->skip(offset); status != Status::Ok)
        return status;

    uint32_t bytesRead = 0;
    const Status status = reader->read(part.data(), uint32_t(part.size()), bytesRead);
    part.resize(bytesRead);
    return status;
}

} // namespace

Status readProgramInfo(Volume& volume, const std::string& path, ProgramInfo& info)
{
    info = {};
    std::vector<uint8_t> start;
    if (const Status status = readPart(volume, path, 0, MAX_HEADER_BYTES, start); status != Status::Ok)
        return status;

    const ProgramHeader header(std::move(start));
    info.isProgram = header.isValid();
    if (!info.isProgram)
        return Status::Ok;

    info.title = header.title();

    using namespace std::string_view_literals;
    const Section section = header.findSection("$$XTIMAGE\0"sv);
    std::vector<uint8_t> resource;
    const uint32_t resourceBytes = std::min(section.fileBytes, MAX_IMAGE_BYTES);
    if (readPart(volume, path, section.fileOffset, resourceBytes, resource) == Status::Ok)
        info.image = decodeTitleImage(resource);

    return Status::Ok;
}
