#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace dxt_detail {

inline uint32_t expand565(uint16_t color, uint32_t& r, uint32_t& g, uint32_t& b) {
    uint32_t rv = (color >> 11) & 31u;
    uint32_t gv = (color >> 5) & 63u;
    uint32_t bv = color & 31u;
    r = (rv << 3) | (rv >> 2);
    g = (gv << 2) | (gv >> 4);
    b = (bv << 3) | (bv >> 2);
    return r | (g << 8) | (b << 16);
}

// Exact for all numerator ranges used below (0..765 for /3, 0..1275 for /5, 0..1785 for /7).
inline uint32_t div3(uint32_t v) { return (v * 21846u) >> 16; }
inline uint32_t div5(uint32_t v) { return (v * 13108u) >> 16; }
inline uint32_t div7(uint32_t v) { return (v * 9363u) >> 16; }

inline void buildColorPalette(const uint8_t* colors, bool allowTransparent, uint32_t palette[4]) {
    uint16_t c0, c1;
    std::memcpy(&c0, colors, 2);
    std::memcpy(&c1, colors + 2, 2);
    uint32_t r0, g0, b0, r1, g1, b1;
    uint32_t p0 = expand565(c0, r0, g0, b0);
    uint32_t p1 = expand565(c1, r1, g1, b1);
    palette[0] = p0 | 0xff000000u;
    palette[1] = p1 | 0xff000000u;
    if (!allowTransparent || c0 > c1) {
        palette[2] = div3(2u * r0 + r1) | (div3(2u * g0 + g1) << 8) | (div3(2u * b0 + b1) << 16) | 0xff000000u;
        palette[3] = div3(r0 + 2u * r1) | (div3(g0 + 2u * g1) << 8) | (div3(b0 + 2u * b1) << 16) | 0xff000000u;
    } else {
        palette[2] = ((r0 + r1) >> 1) | (((g0 + g1) >> 1) << 8) | (((b0 + b1) >> 1) << 16) | 0xff000000u;
        palette[3] = 0u;
    }
}

inline void storeBlock(const uint32_t pixels[16], uint8_t* dst, uint32_t pitch,
                       uint32_t copyW, uint32_t copyH) {
    if (copyW == 4 && copyH == 4) {
        std::memcpy(dst, pixels, 16);
        std::memcpy(dst + pitch, pixels + 4, 16);
        std::memcpy(dst + size_t(pitch) * 2, pixels + 8, 16);
        std::memcpy(dst + size_t(pitch) * 3, pixels + 12, 16);
        return;
    }
    size_t rowBytes = size_t(copyW) * 4;
    for (uint32_t y = 0; y < copyH; ++y)
        std::memcpy(dst + size_t(y) * pitch, pixels + y * 4, rowBytes);
}

inline void decodeDXT1Blocks(uint32_t bxStart, uint32_t bxEnd, uint32_t byStart, uint32_t byEnd,
                             uint32_t blocksWide, const uint8_t* source,
                             uint32_t rectWidth, uint32_t rectHeight,
                             uint8_t* destination, uint32_t destinationPitch) {
    for (uint32_t by = byStart; by < byEnd; ++by) {
        uint32_t localY = (by - byStart) * 4;
        uint32_t copyH = std::min(4u, rectHeight - localY);
        uint8_t* rowBase = destination + size_t(localY) * destinationPitch;
        const uint8_t* blockRow = source + size_t(by) * blocksWide * 8;
        for (uint32_t bx = bxStart; bx < bxEnd; ++bx) {
            uint32_t localX = (bx - bxStart) * 4;
            uint32_t copyW = std::min(4u, rectWidth - localX);
            const uint8_t* block = blockRow + size_t(bx) * 8;
            uint32_t palette[4];
            buildColorPalette(block, true, palette);
            uint32_t indices;
            std::memcpy(&indices, block + 4, 4);
            uint32_t pixels[16];
            for (unsigned p = 0; p < 16; ++p)
                pixels[p] = palette[(indices >> (p * 2)) & 3u];
            storeBlock(pixels, rowBase + size_t(localX) * 4, destinationPitch, copyW, copyH);
        }
    }
}

inline void decodeDXT3Blocks(uint32_t bxStart, uint32_t bxEnd, uint32_t byStart, uint32_t byEnd,
                             uint32_t blocksWide, const uint8_t* source,
                             uint32_t rectWidth, uint32_t rectHeight,
                             uint8_t* destination, uint32_t destinationPitch) {
    for (uint32_t by = byStart; by < byEnd; ++by) {
        uint32_t localY = (by - byStart) * 4;
        uint32_t copyH = std::min(4u, rectHeight - localY);
        uint8_t* rowBase = destination + size_t(localY) * destinationPitch;
        const uint8_t* blockRow = source + size_t(by) * blocksWide * 16;
        for (uint32_t bx = bxStart; bx < bxEnd; ++bx) {
            uint32_t localX = (bx - bxStart) * 4;
            uint32_t copyW = std::min(4u, rectWidth - localX);
            const uint8_t* block = blockRow + size_t(bx) * 16;
            uint32_t palette[4];
            buildColorPalette(block + 8, false, palette);
            uint32_t indices;
            std::memcpy(&indices, block + 12, 4);
            uint32_t pixels[16];
            for (unsigned p = 0; p < 16; ++p) {
                uint32_t a = ((block[p >> 1] >> ((p & 1) * 4)) & 15u) * 17u;
                pixels[p] = (palette[(indices >> (p * 2)) & 3u] & 0x00ffffffu) | (a << 24);
            }
            storeBlock(pixels, rowBase + size_t(localX) * 4, destinationPitch, copyW, copyH);
        }
    }
}

inline void decodeDXT5Blocks(uint32_t bxStart, uint32_t bxEnd, uint32_t byStart, uint32_t byEnd,
                             uint32_t blocksWide, const uint8_t* source,
                             uint32_t rectWidth, uint32_t rectHeight,
                             uint8_t* destination, uint32_t destinationPitch) {
    for (uint32_t by = byStart; by < byEnd; ++by) {
        uint32_t localY = (by - byStart) * 4;
        uint32_t copyH = std::min(4u, rectHeight - localY);
        uint8_t* rowBase = destination + size_t(localY) * destinationPitch;
        const uint8_t* blockRow = source + size_t(by) * blocksWide * 16;
        for (uint32_t bx = bxStart; bx < bxEnd; ++bx) {
            uint32_t localX = (bx - bxStart) * 4;
            uint32_t copyW = std::min(4u, rectWidth - localX);
            const uint8_t* block = blockRow + size_t(bx) * 16;
            uint32_t a0 = block[0], a1 = block[1];
            uint32_t alpha[8];
            alpha[0] = a0 << 24;
            alpha[1] = a1 << 24;
            if (a0 > a1) {
                for (unsigned i = 1; i <= 6; ++i)
                    alpha[i + 1] = div7((7u - i) * a0 + i * a1) << 24;
            } else {
                for (unsigned i = 1; i <= 4; ++i)
                    alpha[i + 1] = div5((5u - i) * a0 + i * a1) << 24;
                alpha[6] = 0u;
                alpha[7] = 0xff000000u;
            }
            uint64_t alphaIndices = 0;
            std::memcpy(&alphaIndices, block + 2, 6);
            uint32_t palette[4];
            buildColorPalette(block + 8, false, palette);
            uint32_t indices;
            std::memcpy(&indices, block + 12, 4);
            uint32_t pixels[16];
            for (unsigned p = 0; p < 16; ++p)
                pixels[p] = (palette[(indices >> (p * 2)) & 3u] & 0x00ffffffu) | alpha[(alphaIndices >> (p * 3)) & 7u];
            storeBlock(pixels, rowBase + size_t(localX) * 4, destinationPitch, copyW, copyH);
        }
    }
}

} // namespace dxt_detail

// Decode a block-aligned DXT1, DXT3 or DXT5 sub-rectangle directly into RGBA8.
inline void decodeDXTRegion(unsigned mode, uint32_t fullWidth, uint32_t fullHeight,
                            const uint8_t* source, size_t sourceBytes,
                            uint32_t rectLeft, uint32_t rectTop,
                            uint32_t rectWidth, uint32_t rectHeight,
                            uint8_t* destination, uint32_t destinationPitch) {
    if (mode != 1 && mode != 3 && mode != 5)
        throw std::invalid_argument("Unsupported DXT mode");
    uint64_t blocksWide = (uint64_t(fullWidth) + 3) / 4;
    uint64_t blocksHigh = (uint64_t(fullHeight) + 3) / 4;
    uint32_t blockBytes = mode == 1 ? 8 : 16;
    if (!fullWidth || !fullHeight || !source || !destination
     || blocksWide * blocksHigh * blockBytes > sourceBytes
     || uint64_t(fullWidth) * fullHeight > 0x1fffffff)
        throw std::invalid_argument("Invalid DXT dimensions or truncated blocks");
    if ((rectLeft & 3u) || (rectTop & 3u) || !rectWidth || !rectHeight
     || uint64_t(rectLeft) + rectWidth > fullWidth
     || uint64_t(rectTop) + rectHeight > fullHeight
     || uint64_t(destinationPitch) < uint64_t(rectWidth) * 4)
        throw std::invalid_argument("Invalid DXT decode region or destination pitch");

    uint32_t bxStart = rectLeft / 4;
    uint32_t bxEnd = (rectLeft + rectWidth + 3) / 4;
    uint32_t byStart = rectTop / 4;
    uint32_t byEnd = (rectTop + rectHeight + 3) / 4;
    if (mode == 1)
        dxt_detail::decodeDXT1Blocks(bxStart, bxEnd, byStart, byEnd, uint32_t(blocksWide), source, rectWidth, rectHeight, destination, destinationPitch);
    else if (mode == 3)
        dxt_detail::decodeDXT3Blocks(bxStart, bxEnd, byStart, byEnd, uint32_t(blocksWide), source, rectWidth, rectHeight, destination, destinationPitch);
    else
        dxt_detail::decodeDXT5Blocks(bxStart, bxEnd, byStart, byEnd, uint32_t(blocksWide), source, rectWidth, rectHeight, destination, destinationPitch);
}

// Decode DXT1, DXT3 or DXT5 into byte-ordered RGBA8, including partial edge blocks.
inline std::vector<uint8_t> decodeDXT(unsigned mode, uint32_t width, uint32_t height,
                                      const uint8_t* source, size_t sourceBytes) {
    if (mode != 1 && mode != 3 && mode != 5)
        throw std::invalid_argument("Unsupported DXT mode");
    uint64_t blocksWide = (uint64_t(width) + 3) / 4;
    uint64_t blocksHigh = (uint64_t(height) + 3) / 4;
    uint32_t blockBytes = mode == 1 ? 8 : 16;
    if (!width || !height || blocksWide * blocksHigh * blockBytes > sourceBytes
     || uint64_t(width) * height > 0x1fffffff)
        throw std::invalid_argument("Invalid DXT dimensions or truncated blocks");
    std::vector<uint8_t> rgba(size_t(width) * height * 4);
    decodeDXTRegion(mode, width, height, source, sourceBytes, 0, 0, width, height, rgba.data(), width * 4);
    return rgba;
}
