// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reads the name and the picture of programs, also of damaged ones.
//
// usage: program_info_test <image of a drive with halo.xbe> <TitleImage.xbx>
// run.sh makes that program with make_program.py and the script that finishes the app itself. It is called “Halo” and
// has this picture.

#include "check.h"
#include "core/byte_order.h"
#include "core/program_info.h"
#include "core/text.h"
#include "forwarding_volume.h"
#include "image_device.h"
#include "volume_support.h"

#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>

namespace {

using Bytes = std::vector<uint8_t>;

// ---- The picture ------------------------------------------------------------

constexpr uint32_t SIZE = TitleImage::SIZE;

constexpr uint32_t A8R8G8B8 = 0x06;
constexpr uint32_t X8R8G8B8 = 0x07;
constexpr uint32_t DXT1 = 0x0C;
constexpr uint32_t DXT3 = 0x0E;
constexpr uint32_t DXT5 = 0x0F;

Bytes makeResource(uint32_t format, uint32_t widthBits, uint32_t heightBits, const Bytes& texture)
{
    constexpr uint32_t HEADER_BYTES = 2048;
    Bytes resource(HEADER_BYTES);
    std::memcpy(resource.data(), "XPR0", 4);
    writeLittleEndian<uint32_t>(&resource[4], uint32_t(HEADER_BYTES + texture.size()));
    writeLittleEndian<uint32_t>(&resource[8], HEADER_BYTES);
    writeLittleEndian<uint32_t>(&resource[12], 0x40001);
    writeLittleEndian<uint32_t>(&resource[24], heightBits << 24 | widthBits << 20 | 0x10029 | format << 8);
    resource.insert(resource.end(), texture.begin(), texture.end());
    return resource;
}

// The order of the pixels in memory: a quarter of the picture after the other, each of them in the same way.
void addSwizzled(Bytes& texture, uint32_t left, uint32_t top, uint32_t size,
                 const std::function<uint32_t(uint32_t, uint32_t)>& pixelAt)
{
    if (size == 1) {
        texture.resize(texture.size() + 4);
        writeLittleEndian(&texture[texture.size() - 4], pixelAt(left, top));
        return;
    }

    const uint32_t half = size / 2;
    addSwizzled(texture, left, top, half, pixelAt);
    addSwizzled(texture, left + half, top, half, pixelAt);
    addSwizzled(texture, left, top + half, half, pixelAt);
    addSwizzled(texture, left + half, top + half, half, pixelAt);
}

uint32_t patternAt(uint32_t x, uint32_t y)
{
    return (x * 4 + 3) << 24 | x * 4 << 16 | y * 4 << 8 | (x ^ y);
}

void testUncompressed()
{
    constexpr uint32_t OPAQUE = 0xFF000000;
    for (uint32_t bits = 2; bits <= 8; ++bits) {
        const uint32_t size = 1u << bits;
        Bytes texture;
        addSwizzled(texture, 0, 0, size, [size](uint32_t x, uint32_t y) {
            return patternAt(x * SIZE / size, y * SIZE / size); // so that all pixels that are joined are equal
        });

        const TitleImage image = decodeTitleImage(makeResource(A8R8G8B8, bits, bits, texture));
        const TitleImage opaque = decodeTitleImage(makeResource(X8R8G8B8, bits, bits, texture));
        CHECK(image.pixels.size() == SIZE * SIZE && opaque.pixels.size() == SIZE * SIZE);

        for (uint32_t y = 0; y < SIZE; ++y) {
            for (uint32_t x = 0; x < SIZE; ++x) {
                const uint32_t enlarged = std::max(SIZE / size, 1u);
                const uint32_t expected = patternAt(x / enlarged * enlarged, y / enlarged * enlarged);
                CHECK(image.pixels[y * SIZE + x] == expected);
                CHECK(opaque.pixels[y * SIZE + x] == (expected | OPAQUE));
            }
        }
    }
}

// Four pixels become one. See-through ones do not change its color.
void testAverage()
{
    Bytes texture;
    addSwizzled(texture, 0, 0, 2 * SIZE, [](uint32_t x, uint32_t y) {
        constexpr uint32_t COLORS[] = {0xFF640000, 0xFF000064, 0xFF006400, 0x00FFFFFF};
        return COLORS[y % 2 * 2 + x % 2];
    });

    const TitleImage image = decodeTitleImage(makeResource(A8R8G8B8, 7, 7, texture));
    CHECK(image.pixels == std::vector<uint32_t>(SIZE * SIZE, 0xBF212121));
}

// Each block has a plain color of its own, so it matters where it is.
void testOrderOfBlocks()
{
    constexpr uint32_t BLOCKS_PER_ROW = SIZE / 4;
    for (const uint32_t format : {DXT1, DXT3, DXT5}) {
        const uint32_t blockBytes = format == DXT1 ? 8 : 16;
        Bytes texture(BLOCKS_PER_ROW * BLOCKS_PER_ROW * blockBytes, 0xFF); // choice 3: the last color
        for (uint32_t i = 0; i < BLOCKS_PER_ROW * BLOCKS_PER_ROW; ++i) {
            const uint16_t red = uint16_t(i % BLOCKS_PER_ROW);
            const uint16_t green = uint16_t(i / BLOCKS_PER_ROW + 40);
            uint8_t* const colors = &texture[i * blockBytes + blockBytes - 8];

            writeLittleEndian<uint16_t>(colors, uint16_t(red << 11 | green << 5));
            writeLittleEndian<uint16_t>(colors + 2, uint16_t(red << 11 | green << 5));
            writeLittleEndian<uint32_t>(colors + 4, 0); // choice 0: the first color
        }

        const TitleImage image = decodeTitleImage(makeResource(format, 6, 6, texture));
        CHECK(image.pixels.size() == SIZE * SIZE);

        for (uint32_t y = 0; y < SIZE; ++y) {
            for (uint32_t x = 0; x < SIZE; ++x) {
                const uint32_t red = x / 4 * 255 / 31; // of 5 bits
                const uint32_t green = (y / 4 + 40) * 255 / 63; // of 6 bits
                const uint32_t pixel = image.pixels[y * SIZE + x];
                CHECK(pixel >> 24 == 0xFF && (pixel & 0xFF) == 0);
                CHECK((pixel >> 16 & 0xFF) - red <= 1 && (pixel >> 8 & 0xFF) - green <= 1); // may be rounded up
            }
        }

        texture.pop_back();
        CHECK(decodeTitleImage(makeResource(format, 6, 6, texture)).isEmpty());
    }
}

// Fills a texture of 64x64 pixels with a block and returns the 16 pixels in the corner.
std::vector<uint32_t> decodeBlock(uint32_t format, const Bytes& block)
{
    Bytes texture;
    while (texture.size() < SIZE / 4 * SIZE / 4 * block.size())
        texture.insert(texture.end(), block.begin(), block.end());

    const TitleImage image = decodeTitleImage(makeResource(format, 6, 6, texture));
    CHECK(image.pixels.size() == SIZE * SIZE);

    std::vector<uint32_t> pixels;
    for (uint32_t i = 0; i < 16; ++i)
        pixels.push_back(image.pixels[(SIZE - 4 + i / 4) * SIZE + i % 4]);

    return pixels;
}

void testCompressed()
{
    // The pixels of the first row have the four colors from left to right, those of the second row from right to left.
    const Bytes redToBlue = {0x00, 0xF8, 0x1F, 0x00, 0xE4, 0x1B, 0x00, 0x55};
    const Bytes blueToRed = {0x1F, 0x00, 0x00, 0xF8, 0xE4, 0x1B, 0x00, 0x55};
    CHECK((decodeBlock(DXT1, redToBlue)
           == std::vector<uint32_t>{0xFFFF0000, 0xFF0000FF, 0xFFAA0055, 0xFF5500AA, 0xFF5500AA, 0xFFAA0055, 0xFF0000FF,
                                    0xFFFF0000, 0xFFFF0000, 0xFFFF0000, 0xFFFF0000, 0xFFFF0000, 0xFF0000FF, 0xFF0000FF,
                                    0xFF0000FF, 0xFF0000FF}));

    // In this order, the third color is the middle of both, and the fourth is see-through.
    const std::vector<uint32_t> withHoles = decodeBlock(DXT1, blueToRed);
    CHECK(withHoles[0] == 0xFF0000FF && withHoles[1] == 0xFFFF0000 && withHoles[2] == 0xFF7F007F && withHoles[3] == 0);
    CHECK(decodeBlock(DXT1, Bytes(8, 0xFF))[0] == 0); // so it is if the two are equal

    // The opacity comes first. In DXT3 it rises from pixel to pixel, and the order of the colors has no meaning.
    Bytes block = {0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE};
    block.insert(block.end(), blueToRed.begin(), blueToRed.end());
    const std::vector<uint32_t> dxt3 = decodeBlock(DXT3, block);
    CHECK(dxt3[0] == 0 && dxt3[1] == 0x11FF0000 && dxt3[2] == 0x225500AA && dxt3[3] == 0x33AA0055);

    for (uint32_t i = 0; i < 16; ++i)
        CHECK(dxt3[i] >> 24 == i * 0x11);

    // In DXT5, the first eight pixels have the eight opacities one after the other, and so have the others.
    for (const bool isFalling : {true, false}) {
        block = {uint8_t(isFalling ? 210 : 0), uint8_t(isFalling ? 0 : 210), 0x88, 0xC6, 0xFA, 0x88, 0xC6, 0xFA};
        block.insert(block.end(), redToBlue.begin(), redToBlue.end());

        const std::vector<uint32_t> falling = {210, 0, 180, 150, 120, 90, 60, 30};
        const std::vector<uint32_t> rising = {0, 210, 42, 84, 126, 168, 0, 255};

        const std::vector<uint32_t> dxt5 = decodeBlock(DXT5, block);
        for (uint32_t i = 0; i < 16; ++i)
            CHECK(dxt5[i] >> 24 == (isFalling ? falling : rising)[i % 8]);
    }
}

void testUnusableImages()
{
    const Bytes texture(128 * 128 * 4, 0xFF);
    const auto isEmpty = [](const Bytes& resource) { return decodeTitleImage(resource).isEmpty(); };
    const Bytes resource = makeResource(A8R8G8B8, 7, 7, texture);

    CHECK(!isEmpty(resource));
    CHECK(isEmpty({}));
    CHECK(isEmpty(Bytes(resource.begin(), resource.end() - 1)));
    CHECK(isEmpty(Bytes(resource.begin(), resource.begin() + 27)));
    CHECK(isEmpty(makeResource(A8R8G8B8, 7, 6, texture)));
    CHECK(isEmpty(makeResource(A8R8G8B8, 1, 1, texture)));
    CHECK(isEmpty(makeResource(A8R8G8B8, 15, 15, texture)));
    CHECK(isEmpty(makeResource(0x05, 7, 7, texture))); // 16 bits per pixel

    for (const size_t offset : {0, 8, 16}) { // the magic, and both parts of the position of the texture
        for (const uint32_t value : {0x7FFFFFFFu, 0xFFFFF7FFu, 0xFFFFFFFFu}) {
            Bytes damaged = resource;
            writeLittleEndian<uint32_t>(&damaged[offset], value);
            CHECK(isEmpty(damaged));
        }
    }
}

// ---- The file ---------------------------------------------------------------

class BytesReader final : public FileReader {
public:
    BytesReader(const Bytes& bytes, uint64_t defect) : bytes_(bytes), defect_(defect) {}

    uint64_t size() const override { return bytes_.size(); }

    Status read(void* buffer, uint32_t capacity, uint32_t& bytesRead) override
    {
        bytesRead = uint32_t(std::min<size_t>(capacity, bytes_.size() - position_));
        if (defect_ >= position_ && defect_ < position_ + bytesRead)
            return Status::IoError;

        std::memcpy(buffer, bytes_.data() + position_, bytesRead);
        position_ += bytesRead;
        return Status::Ok;
    }

private:
    const Bytes& bytes_;
    uint64_t defect_;
    size_t position_ = 0;
};

// Has only one file, which tests can change quickly.
class SingleFileVolume final : public ForwardingVolume {
public:
    using ForwardingVolume::ForwardingVolume;

    Status openFile(const std::string&, std::unique_ptr<FileReader>& reader) override
    {
        reader = std::make_unique<BytesReader>(file, defect);
        return Status::Ok;
    }

    Bytes file;
    uint64_t defect = UINT64_MAX; // this byte cannot be read
};

constexpr size_t TITLE = 0x178 + 12;
constexpr size_t TITLE_UNITS = 40;

ProgramInfo readInfo(SingleFileVolume& volume)
{
    ProgramInfo info;
    CHECK_OK(readProgramInfo(volume, "/any.xbe", info));
    return info;
}

std::string titleWith(SingleFileVolume& volume, const Bytes& program, const std::string& title)
{
    std::vector<uint16_t> units = text::toUtf16(title);
    CHECK(units.size() <= TITLE_UNITS);
    units.resize(TITLE_UNITS);

    volume.file = program;
    std::memcpy(&volume.file[TITLE], units.data(), TITLE_UNITS * 2);
    return readInfo(volume).title;
}

void testTitles(SingleFileVolume& volume, const Bytes& program)
{
    CHECK(titleWith(volume, program, "") == "");
    CHECK(titleWith(volume, program, "   ") == "");
    CHECK(titleWith(volume, program, "  Two words ") == "Two words");
    CHECK(titleWith(volume, program, "One\nTwo") == "One Two");
    CHECK(titleWith(volume, program, "メテオス™") == "メテオス™");

    const std::string longest(TITLE_UNITS, 'x'); // the number that follows is not a part of it
    CHECK(titleWith(volume, program, longest) == longest);
}

void testDamagedFiles(SingleFileVolume& volume, const Bytes& program)
{
    volume.file = {};
    CHECK(!readInfo(volume).isProgram);

    volume.file = program;
    volume.file[3] = 'h';
    CHECK(!readInfo(volume).isProgram && readInfo(volume).title.empty() && readInfo(volume).image.isEmpty());

    // The start has to be readable, the picture does not.
    volume.file = program;
    volume.defect = 0x100;
    ProgramInfo info;
    CHECK_STATUS(Status::IoError, readProgramInfo(volume, "/any.xbe", info));

    volume.defect = program.size() - 0x1000; // the picture ends in the last 4 KB of the file
    info = readInfo(volume);
    CHECK(info.isProgram && info.title == "Halo" && info.image.isEmpty());
    volume.defect = UINT64_MAX;

    // A section with another name is not the picture.
    const char sectionName[] = "$$XTIMAGE";
    volume.file = program;
    const auto name = std::search(volume.file.begin(), volume.file.end(), std::begin(sectionName),
                                  std::end(sectionName));
    CHECK(name != volume.file.end());

    name[sizeof sectionName - 1] = '2';
    CHECK(readInfo(volume).title == "Halo" && readInfo(volume).image.isEmpty());

    // Whatever is missing or wrong, it must not lead out of the file. The sanitizers watch over that.
    for (size_t size = 4; size < 0x500; ++size) {
        volume.file = Bytes(program.begin(), program.begin() + size);
        CHECK(readInfo(volume).isProgram && readInfo(volume).image.isEmpty());
    }

    std::mt19937 random(1);
    for (int i = 0; i < 3000; ++i) {
        volume.file = program;
        const bool isAddress = i % 2 == 0;
        for (int change = 0; change < 3; ++change) {
            const size_t offset = isAddress ? 0x100 + random() % 16 * 4 : random() % 0x500;
            writeLittleEndian<uint32_t>(&volume.file[offset], isAddress ? 0x10000 + random() % 0x1000 : random());
        }

        std::memcpy(volume.file.data(), "XBEH", 4);
        CHECK(readInfo(volume).isProgram);
    }
}

} // namespace

int main(int, char** arguments)
{
    testUncompressed();
    testAverage();
    testOrderOfBlocks();
    testCompressed();
    testUnusableImages();

    const std::unique_ptr<Volume> drive = mountImage(std::make_shared<ImageDevice>(arguments[1]));
    ProgramInfo info;
    CHECK_OK(readProgramInfo(*drive, "/halo.xbe", info));

    std::ifstream imageFile(arguments[2], std::ios::binary);
    const TitleImage expected = decodeTitleImage(Bytes(std::istreambuf_iterator<char>(imageFile), {}));
    CHECK(!expected.isEmpty());

    CHECK(info.isProgram && info.title == "Halo" && info.image.pixels == expected.pixels);
    CHECK_STATUS(Status::NotFound, readProgramInfo(*drive, "/other.xbe", info));

    const std::string contents = readText(*drive, "/halo.xbe");
    const Bytes program(contents.begin(), contents.end());
    SingleFileVolume volume(*drive);

    testTitles(volume, program);
    testDamagedFiles(volume, program);
    return 0;
}
