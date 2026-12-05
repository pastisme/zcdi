#include "doctest.h"

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include "dvc/dvc_video.h"

using zcdi::dvc::yuv_to_studio_xrgb;

namespace {

// The conversion as plain scalar code, one pixel at a time.
std::vector<uint32_t> reference(const std::vector<uint8_t>& yuv, int width, int height) {
    const size_t cw = size_t(width + 1) / 2, ch = size_t(height + 1) / 2;
    const uint8_t* cb_plane = yuv.data() + size_t(width) * size_t(height);
    const uint8_t* cr_plane = cb_plane + cw * ch;
    auto clamp = [](int v) { return uint32_t(std::clamp(v, 0, 255)); };
    std::vector<uint32_t> out(size_t(width) * size_t(height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int l = yuv[size_t(y) * size_t(width) + size_t(x)];
            const int cb = cb_plane[size_t(y / 2) * cw + size_t(x / 2)] - 128;
            const int cr = cr_plane[size_t(y / 2) * cw + size_t(x / 2)] - 128;
            out[size_t(y) * size_t(width) + size_t(x)] = (clamp(l + ((cr * 91881) >> 16)) << 16) |
                                                         (clamp(l - ((cb * 22554 + cr * 46802) >> 16)) << 8) |
                                                         clamp(l + ((cb * 116130) >> 16));
        }
    }
    return out;
}

std::vector<uint32_t> convert(const std::vector<uint8_t>& yuv, int width, int height) {
    std::vector<uint32_t> out(size_t(width) * size_t(height));
    yuv_to_studio_xrgb(yuv.data(), width, height, out.data());
    return out;
}

}  // namespace

TEST_SUITE_BEGIN("dvc");

TEST_CASE("YUV to RGB matches the scalar formula for every Y, Cb and Cr") {
    // 512x512: chroma sample (x, y) is Cb x, Cr y; its 4 luma samples step through
    // all 256 values over 64 pictures.
    constexpr int kSize = 512;
    std::vector<uint8_t> yuv(kSize * kSize + 2 * (kSize / 2) * (kSize / 2));
    uint8_t* cb = yuv.data() + kSize * kSize;
    uint8_t* cr = cb + (kSize / 2) * (kSize / 2);
    for (int y = 0; y < kSize / 2; ++y) {
        for (int x = 0; x < kSize / 2; ++x) {
            cb[y * (kSize / 2) + x] = uint8_t(x);
            cr[y * (kSize / 2) + x] = uint8_t(y);
        }
    }
    for (int pass = 0; pass < 64; ++pass) {
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) yuv[y * kSize + x] = uint8_t(4 * pass + (y & 1) * 2 + (x & 1));
        }
        CAPTURE(pass);
        REQUIRE(convert(yuv, kSize, kSize) == reference(yuv, kSize, kSize));
    }
}

TEST_CASE("YUV to RGB handles every small size, odd ones included") {
    std::mt19937 rng(1234);
    for (int height = 1; height <= 9; ++height) {
        for (int width = 1; width <= 67; ++width) {
            std::vector<uint8_t> yuv(size_t(width) * size_t(height) +
                                     2 * size_t((width + 1) / 2) * size_t((height + 1) / 2));
            for (uint8_t& b : yuv) b = uint8_t(rng());
            CAPTURE(width);
            CAPTURE(height);
            REQUIRE(convert(yuv, width, height) == reference(yuv, width, height));
        }
    }
}

TEST_SUITE_END();
