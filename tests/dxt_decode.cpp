#include "../android/app/src/main/cpp/dxt_decode.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Reference implementation matching the original exact integer division decoder.
std::vector<uint8_t> decodeReference(unsigned mode, uint32_t width, uint32_t height,
                                     const uint8_t* source, size_t sourceBytes) {
    uint64_t blocksWide = (uint64_t(width) + 3) / 4;
    uint64_t blocksHigh = (uint64_t(height) + 3) / 4;
    uint32_t blockBytes = mode == 1 ? 8 : 16;
    if (blocksWide * blocksHigh * blockBytes > sourceBytes)
        throw std::invalid_argument("Truncated reference input");
    std::vector<uint8_t> rgba(size_t(width) * height * 4);
    for (uint32_t by = 0; by < blocksHigh; ++by) {
        for (uint32_t bx = 0; bx < blocksWide; ++bx) {
            const uint8_t* block = source + (size_t(by) * blocksWide + bx) * blockBytes;
            const uint8_t* colors = block + (mode == 1 ? 0 : 8);
            uint16_t endpoints[2];
            std::memcpy(endpoints, colors, 4);
            uint8_t palette[4][4]{};
            for (unsigned i = 0; i < 2; ++i) {
                uint32_t r = (endpoints[i] >> 11) & 31, g = (endpoints[i] >> 5) & 63, b = endpoints[i] & 31;
                palette[i][0] = static_cast<uint8_t>((r << 3) | (r >> 2));
                palette[i][1] = static_cast<uint8_t>((g << 2) | (g >> 4));
                palette[i][2] = static_cast<uint8_t>((b << 3) | (b >> 2));
                palette[i][3] = 255;
            }
            if (mode != 1 || endpoints[0] > endpoints[1]) {
                for (unsigned c = 0; c < 3; ++c) {
                    palette[2][c] = static_cast<uint8_t>((2 * palette[0][c] + palette[1][c]) / 3);
                    palette[3][c] = static_cast<uint8_t>((palette[0][c] + 2 * palette[1][c]) / 3);
                }
                palette[2][3] = palette[3][3] = 255;
            } else {
                for (unsigned c = 0; c < 3; ++c)
                    palette[2][c] = static_cast<uint8_t>((palette[0][c] + palette[1][c]) / 2);
                palette[2][3] = 255;
            }
            uint32_t indices;
            std::memcpy(&indices, colors + 4, 4);
            uint8_t alpha[8]{};
            uint64_t alphaIndices = 0;
            if (mode == 5) {
                alpha[0] = block[0];
                alpha[1] = block[1];
                if (alpha[0] > alpha[1]) {
                    for (unsigned i = 1; i <= 6; ++i)
                        alpha[i + 1] = static_cast<uint8_t>(((7 - i) * alpha[0] + i * alpha[1]) / 7);
                } else {
                    for (unsigned i = 1; i <= 4; ++i)
                        alpha[i + 1] = static_cast<uint8_t>(((5 - i) * alpha[0] + i * alpha[1]) / 5);
                    alpha[6] = 0;
                    alpha[7] = 255;
                }
                for (unsigned i = 0; i < 6; ++i)
                    alphaIndices |= uint64_t(block[2 + i]) << (8 * i);
            }
            for (unsigned p = 0; p < 16; ++p) {
                uint32_t x = bx * 4 + (p & 3), y = by * 4 + (p >> 2);
                if (x >= width || y >= height) continue;
                auto out = rgba.data() + (size_t(y) * width + x) * 4;
                std::memcpy(out, palette[(indices >> (p * 2)) & 3], 4);
                if (mode == 3) out[3] = static_cast<uint8_t>(((block[p / 2] >> ((p & 1) * 4)) & 15) * 17);
                if (mode == 5) out[3] = alpha[(alphaIndices >> (p * 3)) & 7];
            }
        }
    }
    return rgba;
}

uint32_t nextRand(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

std::vector<uint8_t> makeRandomBlocks(unsigned mode, uint32_t width, uint32_t height, uint32_t seed) {
    uint64_t blocks = ((uint64_t(width) + 3) / 4) * ((uint64_t(height) + 3) / 4);
    size_t bytes = size_t(blocks) * (mode == 1 ? 8 : 16);
    std::vector<uint8_t> data(bytes);
    uint32_t state = seed;
    for (size_t i = 0; i < bytes; ++i)
        data[i] = static_cast<uint8_t>(nextRand(state) >> 24);
    return data;
}

void checkInvalid(const std::vector<uint8_t>& buf) {
    auto expectThrow = [&](auto fn, const char* msg) {
        bool threw = false;
        try { fn(); } catch (const std::invalid_argument&) { threw = true; }
        require(threw, msg);
    };
    std::vector<uint8_t> dst(64 * 64 * 4);
    expectThrow([&] { decodeDXT(2, 4, 4, buf.data(), buf.size()); }, "Accepted unsupported mode");
    expectThrow([&] { decodeDXT(5, 4, 4, buf.data(), 15); }, "Accepted truncated DXT5");
    expectThrow([&] { decodeDXTRegion(1, 16, 16, buf.data(), buf.size(), 2, 0, 8, 8, dst.data(), 64); }, "Accepted unaligned rectLeft");
    expectThrow([&] { decodeDXTRegion(1, 16, 16, buf.data(), buf.size(), 0, 3, 8, 8, dst.data(), 64); }, "Accepted unaligned rectTop");
    expectThrow([&] { decodeDXTRegion(1, 16, 16, buf.data(), buf.size(), 12, 0, 8, 8, dst.data(), 64); }, "Accepted OOB rect");
    expectThrow([&] { decodeDXTRegion(1, 16, 16, buf.data(), buf.size(), 0, 0, 8, 8, dst.data(), 31); }, "Accepted small pitch");
}

void checkSubRect(unsigned mode, uint32_t fullW, uint32_t fullH,
                  uint32_t left, uint32_t top, uint32_t rectW, uint32_t rectH,
                  const std::vector<uint8_t>& src, const std::vector<uint8_t>& expectedFull) {
    const uint32_t pitch = rectW * 4 + 28;
    const size_t guardTail = 64;
    std::vector<uint8_t> dst(size_t(pitch) * rectH + guardTail, 0xcd);
    decodeDXTRegion(mode, fullW, fullH, src.data(), src.size(), left, top, rectW, rectH, dst.data(), pitch);
    for (uint32_t y = 0; y < rectH; ++y) {
        const uint8_t* expRow = expectedFull.data() + ((size_t(top) + y) * fullW + left) * 4;
        require(std::memcmp(dst.data() + size_t(y) * pitch, expRow, size_t(rectW) * 4) == 0, "Region pixels mismatch");
        for (uint32_t x = rectW * 4; x < pitch; ++x)
            require(dst[size_t(y) * pitch + x] == 0xcd, "Region decode overwrote row padding");
    }
    for (size_t i = size_t(pitch) * rectH; i < dst.size(); ++i)
        require(dst[i] == 0xcd, "Region decode overwrote tail guard bytes");
}

} // namespace

int main() {
    try {
        // Exhaustive check of multiply-shift helpers over full input domains.
        for (uint32_t v = 0; v <= 765; ++v) require(dxt_detail::div3(v) == v / 3, "div3 mismatch");
        for (uint32_t v = 0; v <= 1275; ++v) require(dxt_detail::div5(v) == v / 5, "div5 mismatch");
        for (uint32_t v = 0; v <= 1785; ++v) require(dxt_detail::div7(v) == v / 7, "div7 mismatch");

        const unsigned modes[] = {1, 3, 5};
        const std::pair<uint32_t, uint32_t> dims[] = {{1, 1}, {2, 3}, {5, 5}, {7, 9}, {64, 64}};

        for (unsigned mode : modes) {
            for (auto [w, h] : dims) {
                auto src = makeRandomBlocks(mode, w, h, 0x12345u + mode * 97u + w * 13u + h);
                auto expected = decodeReference(mode, w, h, src.data(), src.size());
                auto actual = decodeDXT(mode, w, h, src.data(), src.size());
                require(actual == expected, "Full decode mismatch vs reference");

                if (w >= 5 && h >= 5) {
                    checkSubRect(mode, w, h, 4, 4, w - 4, h - 4, src, expected);
                    checkSubRect(mode, w, h, 0, 0, std::min(w, 4u), std::min(h, 4u), src, expected);
                }
                if (w == 64 && h == 64) {
                    checkSubRect(mode, w, h, 8, 12, 24, 20, src, expected);
                }
            }
        }

        // Explicit DXT1 c0<=c1 transparency and DXT5 a0>a1 / a0<=a1 modes.
        {
            uint8_t dxt1[16] = {
                0x00, 0x00, 0xff, 0xff, 0xe4, 0xe4, 0xe4, 0xe4,
                0xff, 0xff, 0x00, 0x00, 0xe4, 0xe4, 0xe4, 0xe4
            };
            require(decodeDXT(1, 8, 4, dxt1, sizeof(dxt1)) == decodeReference(1, 8, 4, dxt1, sizeof(dxt1)),
                    "DXT1 explicit transparent/opaque mismatch");
            uint8_t dxt5[32] = {
                220, 40, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa, 0x1f, 0x00, 0xe0, 0x07, 0x1b, 0xe4, 0x39, 0xc6,
                40, 220, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa, 0x00, 0xf8, 0xff, 0x03, 0xb1, 0x4e, 0x93, 0x6c
            };
            require(decodeDXT(5, 8, 4, dxt5, sizeof(dxt5)) == decodeReference(5, 8, 4, dxt5, sizeof(dxt5)),
                    "DXT5 explicit alpha interpolation mismatch");
        }

        checkInvalid(makeRandomBlocks(1, 16, 16, 7));

        // 512x512 throughput check vs reference.
        auto benchSrc = makeRandomBlocks(5, 512, 512, 0xbeefu);
        std::vector<uint8_t> benchDst(512 * 512 * 4);
        constexpr int iters = 20;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < iters; ++i)
            decodeReference(5, 512, 512, benchSrc.data(), benchSrc.size());
        auto t1 = std::chrono::steady_clock::now();
        for (int i = 0; i < iters; ++i)
            decodeDXTRegion(5, 512, 512, benchSrc.data(), benchSrc.size(), 0, 0, 512, 512, benchDst.data(), 512 * 4);
        auto t2 = std::chrono::steady_clock::now();
        double refMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / iters;
        double optMs = std::chrono::duration<double, std::milli>(t2 - t1).count() / iters;
        require(benchDst == decodeReference(5, 512, 512, benchSrc.data(), benchSrc.size()), "512x512 bench mismatch");
        std::printf("DXT decode tests passed (DXT5 512x512: ref %.3f ms, opt %.3f ms, %.2fx)\n",
                    refMs, optMs, optMs > 0.0 ? refMs / optMs : 0.0);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
