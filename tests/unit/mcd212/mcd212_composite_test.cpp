// composite_row and composite_pixel (weight tables) against the Green Book formula.
#include "doctest.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "chips/mcd212/mcd212.h"
#include "support/mcd212_field.h"
#include "support/mcd212_private.h"
#include "support/mcd212_regs.h"

using zcdi::chips::Mcd212;
using zcdi_test::load_register;
using namespace zcdi::chips::mcd212;

namespace {

constexpr int kFbWidth = zcdi::chips::Mcd212SaveState::kFbWidth;
constexpr uint32_t kNoPixel = 0xff000000u;

struct Setup {
    bool mix = true;
    bool b_in_front = false;
    bool fmv_backdrop = false;
    uint8_t backdrop = 0;
};

Mcd212 make(const Setup& s) {
    Mcd212 mcd;
    load_register(mcd, 0, kRegTransparencyControl, s.mix ? 0u : uint32_t(kTcrDisableMx));
    zcdi_test::state_of(mcd).plane_order_ = s.b_in_front ? kPorBa : 0;
    zcdi_test::state_of(mcd).backdrop_color_ = s.backdrop;
    zcdi_test::state_of(mcd).icm_ev_ = s.fmv_backdrop;
    mcd.set_dvc_attached(s.fmv_backdrop);
    return mcd;
}

// Green Book V.5.9/V.5.9.1, computed directly: ICF * (C' - 16), ICF = ICF'/63, rounded
// half away from zero; mixing sums both planes with one +16 pedestal and clips only the sum.
uint32_t spec_pixel(const Setup& s, uint32_t a, bool opaque_a, uint32_t b, bool opaque_b, int wa, int wb) {
    auto weighted = [](int c, int w) {
        const int d = (c - 16) * w;
        return d >= 0 ? (d + 31) / 63 : -((31 - d) / 63);
    };
    auto channels = [](auto f) {
        uint32_t out = 0;
        for (int shift : {16, 8, 0}) out |= uint32_t(std::clamp(f(shift), 0, 255)) << shift;
        return out;
    };
    auto solo = [&](uint32_t c, int w) {
        return channels([&](int shift) { return weighted(int((c >> shift) & 0xff), w) + 16; });
    };
    if (s.mix && (opaque_a || opaque_b)) {
        return channels([&](int shift) {
            return (opaque_a ? weighted(int((a >> shift) & 0xff), wa) : 0) +
                   (opaque_b ? weighted(int((b >> shift) & 0xff), wb) : 0) + 16;
        });
    }
    const bool front_opaque = s.b_in_front ? opaque_b : opaque_a;
    if (front_opaque) return s.b_in_front ? solo(b, wb) : solo(a, wa);
    if (opaque_a || opaque_b) return opaque_a ? solo(a, wa) : solo(b, wb);
    return zcdi::chips::mcd212::k4bppColor[s.backdrop & 0xf];
}

void reference(Mcd212& mcd, const Setup& s, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b,
               int width, int step, std::vector<uint32_t>& row, std::vector<uint8_t>& mask) {
    const zcdi_test::RegionWeights& w = access_private::weight_factor_line_(mcd);
    for (int i = 0; i < width; ++i) {
        const int x = i * step;
        const bool opaque_a = a[i] != kNoPixel, opaque_b = b[i] != kNoPixel;
        const bool backdrop = !opaque_a && !opaque_b;
        const uint32_t out = (backdrop && s.fmv_backdrop) ? zcdi::chips::mcd212::kStudioBlack
                                                          : spec_pixel(s, a[i], opaque_a, b[i], opaque_b, w[0][x], w[1][x]);
        const uint32_t pixel = call_private::composite_pixel(mcd, a[i], opaque_a, b[i], opaque_b, w[0][x], w[1][x]);
        if (!backdrop) REQUIRE(pixel == out);
        for (int k = 0; k < step; ++k) {
            row[x + k] = out;
            mask[x + k] = backdrop;
        }
    }
}

void check_row(Mcd212& mcd, const Setup& s, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, int width,
               int step) {
    std::vector<uint32_t> want(kFbWidth, 0x12345678u), got(kFbWidth, 0x12345678u);
    std::vector<uint8_t> want_mask(kFbWidth, 7), got_mask(kFbWidth, 7);
    reference(mcd, s, a, b, width, step, want, want_mask);
    call_private::composite_row(mcd, a.data(), b.data(), width, step, got.data(), got_mask.data());
    REQUIRE(got == want);
    REQUIRE(got_mask == want_mask);
}

std::vector<Setup> setups() {
    std::vector<Setup> out;
    for (bool mix : {true, false}) {
        for (bool front : {false, true}) {
            for (bool fmv : {false, true}) out.push_back({mix, front, fmv, uint8_t(out.size() % 16)});
        }
    }
    return out;
}

}  // namespace

TEST_SUITE_BEGIN("mcd212");

TEST_CASE("composite_row weights every channel value by every weight per the Green Book") {
    for (const Setup& s : setups()) {
        Mcd212 mcd = make(s);
        zcdi_test::RegionWeights& w = access_private::weight_factor_line_(mcd);
        for (int weight = 0; weight < 64; ++weight) {
            for (int x = 0; x < kFbWidth; ++x) {
                w[0][x] = uint8_t(weight);
                w[1][x] = uint8_t(63 - weight);
            }
            // Each channel value in R, G and B, against a plane that is there or not.
            std::vector<uint32_t> a(kFbWidth), b(kFbWidth);
            for (int i = 0; i < kFbWidth; ++i) {
                const uint32_t c = uint32_t(i & 0xff);
                a[i] = (c << 16) | (uint32_t(255 - c) << 8) | uint32_t((c * 7) & 0xff);
                b[i] = (i & 0x100) ? kNoPixel : ((uint32_t((c * 3) & 0xff) << 16) | (c << 8) | (255 - c));
            }
            CAPTURE(weight);
            check_row(mcd, s, a, b, kFbWidth, 1);
        }
    }
}

TEST_CASE("composite_row matches the Green Book on random rows of every width") {
    std::mt19937 rng(42);
    for (const Setup& s : setups()) {
        Mcd212 mcd = make(s);
        zcdi_test::RegionWeights& w = access_private::weight_factor_line_(mcd);
        for (int x = 0; x < kFbWidth; ++x) {
            w[0][x] = uint8_t(rng() % 64);
            w[1][x] = uint8_t(rng() % 64);
        }
        auto random_row = [&] {
            std::vector<uint32_t> r(kFbWidth);
            for (uint32_t& p : r) p = (rng() % 3 == 0) ? kNoPixel : (rng() & 0x00ffffffu);
            return r;
        };
        for (int step : {1, 2}) {
            const int full = kFbWidth / step;
            for (int width : {1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 31, 33, full - 1, full}) {
                const std::vector<uint32_t> a = random_row(), b = random_row();
                CAPTURE(step);
                CAPTURE(width);
                check_row(mcd, s, a, b, width, step);
            }
        }
    }
}

TEST_CASE("composite_row matches the Green Book on rows with an empty or opaque plane") {
    std::mt19937 rng(3);
    enum Kind { kEmpty, kOpaque, kMixed };
    auto make_row = [&](Kind kind) {
        std::vector<uint32_t> r(kFbWidth);
        for (uint32_t& p : r) {
            const bool absent = kind == kEmpty || (kind == kMixed && rng() % 3 == 0);
            p = absent ? kNoPixel : (rng() & 0x00ffffffu);
        }
        return r;
    };
    for (const Setup& s : setups()) {
        Mcd212 mcd = make(s);
        zcdi_test::RegionWeights& w = access_private::weight_factor_line_(mcd);
        for (bool identity : {true, false}) {
            for (int x = 0; x < kFbWidth; ++x) {
                w[0][x] = identity ? 63 : uint8_t(rng() % 64);
                w[1][x] = identity ? 63 : uint8_t(rng() % 64);
            }
            for (Kind ka : {kEmpty, kOpaque, kMixed}) {
                for (Kind kb : {kEmpty, kOpaque, kMixed}) {
                    for (int step : {1, 2}) {
                        CAPTURE(identity);
                        CAPTURE(int(ka));
                        CAPTURE(int(kb));
                        CAPTURE(step);
                        check_row(mcd, s, make_row(ka), make_row(kb), kFbWidth / step, step);
                    }
                }
            }
        }
    }
}

TEST_CASE("decode_plane_row hides the pixels plane_transparent picks, for every condition") {
    constexpr int kLineWidth = zcdi::chips::Mcd212SaveState::kLineWidth;
    constexpr uint32_t kLine = 0x1000;
    std::mt19937 rng(7);
    std::vector<uint8_t> ram(0x80000);
    for (uint8_t& v : ram) v = uint8_t(rng() % 8);  // few colours, so the key matches some
    for (uint32_t field = 0; field < 16; ++field) {
        for (int step : {1, 2}) {
            Mcd212 mcd;
            for (int n = 0; n < 256; ++n) zcdi_test::load_clut(mcd, n / 64, n % 64, uint32_t(n) << 2);
            load_register(mcd, 0, kRegImageCodingMethod, kIcmClut8);
            zcdi_test::write_mmio16(mcd, kDcr1, uint16_t(kDcrIc));
            zcdi_test::write_mmio16(mcd, kVsr1, uint16_t(kLine));
            load_register(mcd, 0, kRegTransparencyControl, field);
            load_register(mcd, 0, kRegTransparentColorA, 3u << 2);
            load_register(mcd, 0, kRegMaskColorA, field & 1 ? 0x000004u : 0u);
            zcdi_test::RegionFlags& flags = access_private::region_flag_line_(mcd);
            for (int f = 0; f < 2; ++f) {
                for (int x = 0; x < kFbWidth; ++x) flags[f][x] = rng() % 2;
            }
            REQUIRE_FALSE(call_private::plane_parked(mcd, 0));

            Mcd212 ref = mcd;
            uint32_t lores[kLineWidth];
            bool present[kLineWidth];
            call_private::decode_plane_line(ref, 0, ram.data(), ram.size(), lores, present);
            call_private::apply_pixel_hold(ref, 0, lores, present, kLineWidth);
            const int width = step == 2 ? kLineWidth : kFbWidth;
            std::vector<uint32_t> want(kFbWidth, 0x12345678u), got(kFbWidth, 0x12345678u);
            for (int i = 0; i < width; ++i) {
                const int src = step == 2 ? i : i / 2;
                const bool hidden = !present[src] || call_private::plane_transparent(ref, 0, lores[src], i * step);
                want[i] = hidden ? kNoPixel : lores[src];
            }
            call_private::decode_plane_row(mcd, 0, ram.data(), ram.size(), got.data(), step);
            CAPTURE(field);
            CAPTURE(step);
            REQUIRE(got == want);
        }
    }
}

TEST_SUITE_END();
