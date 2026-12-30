// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/title_image.h"

#include "core/byte_order.h"

#include <algorithm>
#include <cstring>

namespace {

// The resource begins with this, and with what the graphics chip has to know about the texture.
constexpr char MAGIC[] = {'X', 'P', 'R', '0'};
constexpr size_t HEADER_BYTES_OFFSET = 8;
constexpr size_t DATA_OFFSET = 16; // where the texture is, counted from the end of the header
constexpr size_t FORMAT_OFFSET = 24;
constexpr size_t DESCRIPTION_BYTES = 28;

// The numbers of the graphics chip.
enum class TextureFormat : uint8_t {
    A8R8G8B8 = 0x06,
    X8R8G8B8 = 0x07,
    DXT1 = 0x0C,
    DXT3 = 0x0E,
    DXT5 = 0x0F,
};

struct Texture {
    TextureFormat format;
    uint32_t size; // both width and height, a power of two
    const uint8_t* data;
};

constexpr uint32_t OPAQUE = 0xFF000000;

// Moves the bits of a coordinate apart: abc becomes 0a0b0c.
uint32_t spreadBits(uint32_t coordinate)
{
    uint32_t spread = 0;
    for (uint32_t bit = 0; coordinate >> bit != 0; ++bit)
        spread |= (coordinate >> bit & 1) << (2 * bit);

    return spread;
}

// Expands five bits of red, six of green and five of blue.
uint32_t expandColor(uint32_t packed)
{
    const uint32_t red = packed >> 11;
    const uint32_t green = packed >> 5 & 0x3F;
    const uint32_t blue = packed & 0x1F;
    return OPAQUE | (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 | (blue << 3 | blue >> 2);
}

uint32_t mixColors(uint32_t first, uint32_t firstParts, uint32_t second, uint32_t secondParts)
{
    uint32_t mixed = OPAQUE;
    for (const int shift : {0, 8, 16}) {
        const uint32_t sum = (first >> shift & 0xFF) * firstParts + (second >> shift & 0xFF) * secondParts;
        mixed |= sum / (firstParts + secondParts) << shift;
    }

    return mixed;
}

// The compressed formats consist of blocks with 4x4 pixels. A block has two colors, and each of its pixels says whether
// it has one of them or a mixture. In DXT1, the order of the two tells whether there are see-through pixels.
uint32_t colorInBlock(const uint8_t* block, uint32_t pixel, bool canBeTransparent)
{
    const uint32_t firstPacked = readLittleEndian<uint16_t>(block);
    const uint32_t secondPacked = readLittleEndian<uint16_t>(block + 2);
    const uint32_t first = expandColor(firstPacked);
    const uint32_t second = expandColor(secondPacked);
    const bool hasTransparentPixels = canBeTransparent && firstPacked <= secondPacked;

    switch (readLittleEndian<uint32_t>(block + 4) >> (2 * pixel) & 3) {
    case 0:  return first;
    case 1:  return second;
    case 2:  return hasTransparentPixels ? mixColors(first, 1, second, 1) : mixColors(first, 2, second, 1);
    default: return hasTransparentPixels ? 0 : mixColors(first, 1, second, 2);
    }
}

// DXT3 has the opacity of each pixel in four bits.
uint32_t opacityInDxt3(const uint8_t* block, uint32_t pixel)
{
    return uint32_t(readLittleEndian<uint64_t>(block) >> (4 * pixel) & 0xF) * 0x11;
}

// DXT5 has two opacities and mixtures of them, as with the colors.
uint32_t opacityInDxt5(const uint8_t* block, uint32_t pixel)
{
    const uint32_t first = block[0];
    const uint32_t second = block[1];
    const uint32_t choice = uint32_t(readLittleEndian<uint64_t>(block) >> (16 + 3 * pixel) & 7);
    if (choice < 2)
        return choice == 0 ? first : second;
    if (first > second)
        return ((8 - choice) * first + (choice - 1) * second) / 7;
    if (choice < 6)
        return ((6 - choice) * first + (choice - 1) * second) / 5;

    return choice == 6 ? 0 : 0xFF;
}

uint32_t bytesPerBlock(TextureFormat format)
{
    return format == TextureFormat::DXT1 ? 8 : 16;
}

uint32_t compressedPixelAt(const Texture& texture, uint32_t x, uint32_t y)
{
    const uint32_t blockIndex = y / 4 * (texture.size / 4) + x / 4;
    const uint8_t* const block = texture.data + blockIndex * bytesPerBlock(texture.format);
    const uint32_t pixel = y % 4 * 4 + x % 4;
    if (texture.format == TextureFormat::DXT1)
        return colorInBlock(block, pixel, true);

    const uint32_t opacity = texture.format == TextureFormat::DXT3 ? opacityInDxt3(block, pixel)
                                                                   : opacityInDxt5(block, pixel);
    return (colorInBlock(block + 8, pixel, false) & ~OPAQUE) | opacity << 24;
}

uint32_t pixelAt(const Texture& texture, uint32_t x, uint32_t y)
{
    if (texture.format != TextureFormat::A8R8G8B8 && texture.format != TextureFormat::X8R8G8B8)
        return compressedPixelAt(texture, x, y);

    // The pixels that are next to each other in any direction are close to each other in memory, too.
    const uint32_t index = spreadBits(x) | spreadBits(y) << 1;
    const uint32_t pixel = readLittleEndian<uint32_t>(texture.data + index * 4);
    return texture.format == TextureFormat::X8R8G8B8 ? pixel | OPAQUE : pixel;
}

// The average of a square of `size` x `size` pixels. A color counts as much as it can be seen, because see-through
// pixels are usually black and would leave a dark edge around the picture.
uint32_t averageOf(const Texture& texture, uint32_t left, uint32_t top, uint32_t size)
{
    uint32_t opacity = 0;
    uint32_t red = 0;
    uint32_t green = 0;
    uint32_t blue = 0;
    for (uint32_t y = top; y < top + size; ++y) {
        for (uint32_t x = left; x < left + size; ++x) {
            const uint32_t pixel = pixelAt(texture, x, y);
            const uint32_t weight = pixel >> 24;

            opacity += weight;
            red += (pixel >> 16 & 0xFF) * weight;
            green += (pixel >> 8 & 0xFF) * weight;
            blue += (pixel & 0xFF) * weight;
        }
    }

    if (opacity == 0)
        return 0;

    return opacity / (size * size) << 24 | red / opacity << 16 | green / opacity << 8 | blue / opacity;
}

// Returns false if the picture is not complete or cannot be shown.
bool findTexture(const std::vector<uint8_t>& resource, Texture& texture)
{
    if (resource.size() < DESCRIPTION_BYTES || std::memcmp(resource.data(), MAGIC, sizeof MAGIC) != 0)
        return false;

    const uint32_t description = readLittleEndian<uint32_t>(&resource[FORMAT_OFFSET]);
    const uint32_t widthBits = description >> 20 & 0xF;
    const uint32_t heightBits = description >> 24 & 0xF;

    constexpr uint32_t MIN_BITS = 2; // a block of a compressed texture
    constexpr uint32_t MAX_BITS = 10;
    if (widthBits != heightBits || widthBits < MIN_BITS || widthBits > MAX_BITS)
        return false;

    texture.format = TextureFormat(description >> 8 & 0xFF);
    texture.size = 1u << widthBits;

    const uint32_t pixelCount = texture.size * texture.size;
    uint32_t textureBytes = 0;
    switch (texture.format) {
    case TextureFormat::A8R8G8B8:
    case TextureFormat::X8R8G8B8: textureBytes = pixelCount * 4; break;
    case TextureFormat::DXT1:
    case TextureFormat::DXT3:
    case TextureFormat::DXT5:     textureBytes = pixelCount / 16 * bytesPerBlock(texture.format); break;
    default:                      return false;
    }

    const uint64_t start = uint64_t(readLittleEndian<uint32_t>(&resource[HEADER_BYTES_OFFSET]))
                         + readLittleEndian<uint32_t>(&resource[DATA_OFFSET]);
    if (start + textureBytes > resource.size())
        return false;

    texture.data = &resource[size_t(start)];
    return true;
}

} // namespace

TitleImage decodeTitleImage(const std::vector<uint8_t>& resource)
{
    TitleImage image;
    Texture texture;
    if (!findTexture(resource, texture))
        return image;

    constexpr uint32_t SIZE = TitleImage::SIZE;
    const uint32_t squareSize = std::max(texture.size / SIZE, 1u); // a texture that is smaller gets larger pixels
    image.pixels.reserve(SIZE * SIZE);
    for (uint32_t y = 0; y < SIZE; ++y) {
        for (uint32_t x = 0; x < SIZE; ++x)
            image.pixels.push_back(averageOf(texture, x * texture.size / SIZE, y * texture.size / SIZE, squareSize));
    }

    return image;
}
