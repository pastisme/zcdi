#include "chips/mcd212/mcd212.h"

#include "core/util.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <type_traits>

namespace zcdi {
namespace chips {

using namespace mcd212;

namespace {
// A plane pixel that shows nothing; real colors only use the low 24 bits.
constexpr uint32_t kNoPixel = 0xff000000u;

// ICF * (C' - 16), ICF = ICF'/63, rounded half away from zero (Green Book V.5.9).
constexpr int weighted_component(int c, int w) {
    const int d = (c - 16) * w;
    return d >= 0 ? (d + 31) / 63 : -((31 - d) / 63);
}

using WeightTable = std::array<std::array<int16_t, 256>, 64>;

constexpr WeightTable make_weight_table() {
    WeightTable t{};
    for (std::size_t w = 0; w < t.size(); ++w)
        for (std::size_t c = 0; c < t[w].size(); ++c)
            t[w][c] = int16_t(weighted_component(int(c), int(w)));
    return t;
}

// weighted_component(c, w) is kWeighted[w][c].
constexpr WeightTable kWeighted = make_weight_table();

// One plane, weight w. v + 16 stays within 0..255 for every entry: no clamp.
inline uint32_t solo(uint32_t color, uint8_t w) {
    if (w == 63) return color & 0x00ffffffu; // ICF 63 is a factor of 1: the color as it is
    const int16_t* t = kWeighted[w].data();
    return (uint32_t(t[(color >> 16) & 0xff] + 16) << 16) | (uint32_t(t[(color >> 8) & 0xff] + 16) << 8) |
           uint32_t(t[color & 0xff] + 16);
}

// Both planes: C(A)+C(B)-16, one +16 pedestal for the sum, only the sum clipped (V.5.9.1).
inline uint32_t blend(uint32_t a, uint8_t wa, uint32_t b, uint8_t wb) {
    const int16_t* ta = kWeighted[wa].data();
    const int16_t* tb = kWeighted[wb].data();
    auto ch = [&](int shift) {
        return uint32_t(clamp_u8(ta[(a >> shift) & 0xff] + tb[(b >> shift) & 0xff] + 16)) << shift;
    };
    return ch(16) | ch(8) | ch(0);
}
} // namespace

void Mcd212::invalidate_region_arrays() {
    // Rebuilt when next used, with the NR bit as it is now.
    region_arrays_nr_ = icm_nr_;
    region_arrays_dirty_ = true;
}

void Mcd212::update_region_arrays() {
    if (!region_arrays_dirty_) return;
    region_arrays_dirty_ = false;
    fill_region_arrays();
}

void Mcd212::fill_region_arrays() {
    auto region_weight = [&](int idx) -> uint8_t { return uint8_t((region_control_[idx] & kRcWf) >> kRcWfShift); };
    auto region_op = [&](int idx) -> uint32_t { return (region_control_[idx] & kRcOp) >> kRcOpShift; };
    auto apply_op = [&](uint32_t op, int flag, uint8_t& wfa, uint8_t& wfb, bool* rf, int region_idx) {
        switch (op) {
            case kRcOpWfA: wfa = region_weight(region_idx); break;
            case kRcOpWfB: wfb = region_weight(region_idx); break;
            case kRcOpResetRf: rf[flag] = false; break;
            case kRcOpSetRf: rf[flag] = true; break;
            case kRcOpWfAResetRf:
                wfa = region_weight(region_idx);
                rf[flag] = false;
                break;
            case kRcOpWfASetRf:
                wfa = region_weight(region_idx);
                rf[flag] = true;
                break;
            case kRcOpWfBResetRf:
                wfb = region_weight(region_idx);
                rf[flag] = false;
                break;
            case kRcOpWfBSetRf:
                wfb = region_weight(region_idx);
                rf[flag] = true;
                break;
            default: break; // 0/1/2/3/5/7/10/11: end-of-line or unused
        }
    };

    uint8_t wfa = weight_factor_[0];
    uint8_t wfb = weight_factor_[1];
    bool rf[2] = {false, false};
    // Only an entry at an odd column splits a Normal Resolution pixel.
    region_pairs_uniform_ = true;

    if (region_arrays_nr_) {
        for (int x = 0; x < kFbWidth; ++x) {
            for (int flag = 0; flag < 2; ++flag) {
                for (int region = 0; region < 4; ++region) {
                    int region_idx = (flag << 2) + region;
                    uint32_t op = region_op(region_idx);
                    if (op == kRcOpEnd) break;
                    // RC_X is in Double Resolution units (Green Book V.5.10.2).
                    if (uint32_t(x) == (region_control_[region_idx] & kRcX)) {
                        apply_op(op, flag, wfa, wfb, rf, region_idx);
                        if (x & 1) region_pairs_uniform_ = false;
                    }
                }
            }
            weight_factor_line_[0][x] = wfa;
            weight_factor_line_[1][x] = wfb;
            region_flag_line_[0][x] = rf[0];
            region_flag_line_[1][x] = rf[1];
        }
        return;
    }

    // NR clear: one ordered pass; an entry behind the previous one, or op 0,
    // ends the list.
    auto fill = [&](int from, int to) {
        std::fill(weight_factor_line_[0] + from, weight_factor_line_[0] + to, wfa);
        std::fill(weight_factor_line_[1] + from, weight_factor_line_[1] + to, wfb);
        std::fill(region_flag_line_[0] + from, region_flag_line_[0] + to, rf[0]);
        std::fill(region_flag_line_[1] + from, region_flag_line_[1] + to, rf[1]);
    };
    int filled = 0; // columns before this one are final
    int earliest = 0; // the next entry can apply from this column on
    for (int region_idx = 0; region_idx < 8; ++region_idx) {
        const uint32_t op = region_op(region_idx);
        const int rc_x = int(region_control_[region_idx] & kRcX);
        if (op == kRcOpEnd || rc_x < earliest || rc_x >= kFbWidth) break;
        fill(filled, rc_x);
        apply_op(op, int((region_control_[region_idx] >> kRcRfBit) & 1u), wfa, wfb, rf, region_idx);
        if (rc_x & 1) region_pairs_uniform_ = false;
        filled = rc_x;
        earliest = rc_x + 1;
    }
    fill(filled, kFbWidth);
}

// De Morgan covers the inverted RF || Key conditions (13/14).
Mcd212::TransparencyRule Mcd212::transparency_rule(int path) const {
    const uint32_t field = transparency_control_ >> (path == 0 ? 0 : kTcrPlaneBShift);
    TransparencyRule rule;
    switch (field & kTcrCondition) {
        case kTcrAlways: rule.always = true; break;
        case kTcrKey: rule.color_key = true; break;
        case kTcrRf0: rule.flag = 0; break;
        case kTcrRf1: rule.flag = 1; break;
        case kTcrRf0Key:
            rule.flag = 0;
            rule.color_key = true;
            break;
        case kTcrRf1Key:
            rule.flag = 1;
            rule.color_key = true;
            break;
        default: break; // kTcrRgb, 7 (unused): never matches
    }
    rule.invert = (field & kTcrInvert) != 0;
    // Color Key is for CLUT planes only, bits 2-7, Mask Color bits don't-care
    // (Green Book V.5.7.2.2).
    const bool clut_coded =
        icm_[path] == kIcmClut8 || icm_[path] == kIcmClut7 || icm_[path] == kIcmClut77 || icm_[path] == kIcmClut4;
    rule.color_key = rule.color_key && clut_coded;
    rule.key = transparent_color_[path];
    rule.compared_bits = ~mask_color_[path] & kColorBits;
    // Inverted Color Key on DYUV is undefined; keeping the plane visible fixes Jeopardy.
    if ((field & kTcrField) == kTcrNotKey && icm_[path] == kIcmDyuv) rule.invert = false;
    return rule;
}

inline bool Mcd212::is_transparent(const TransparencyRule& rule, uint32_t color, int x) const {
    const bool matches = rule.always || (rule.flag >= 0 && region_flag_line_[rule.flag][x]) ||
                         (rule.color_key && ((color ^ rule.key) & rule.compared_bits) == 0);
    return matches != rule.invert;
}

bool Mcd212::plane_transparent(int path, uint32_t color, int x) const {
    return is_transparent(transparency_rule(path), color, x);
}

bool Mcd212::rgb555_transparent(int x, bool transparency_bit) const {
    // RGB555 is plane B only (V.4.6.1): TB, with the T bit instead of Color Key.
    uint8_t field = uint8_t(transparency_control_ >> kTcrPlaneBShift) & kTcrField;
    bool matches;
    switch (field & kTcrCondition) {
        case kTcrAlways: matches = true; break;
        case kTcrKey: matches = false; break; // unavailable for RGB555
        case kTcrRgb: matches = transparency_bit; break;
        case kTcrRf0: matches = region_flag_line_[0][x]; break;
        case kTcrRf1: matches = region_flag_line_[1][x]; break;
        case kTcrRf0Key: matches = region_flag_line_[0][x]; break;
        case kTcrRf1Key: matches = region_flag_line_[1][x]; break;
        default: matches = false; break; // reserved
    }
    return matches != ((field & kTcrInvert) != 0);
}

// The weights are this column's, from Region Control.
uint32_t Mcd212::composite_pixel(uint32_t color_a, bool opaque_a, uint32_t color_b, bool opaque_b, uint8_t weight_a,
                                 uint8_t weight_b) const {
    // Mixing: a transparent plane counts as black, which is the other plane alone.
    // Mix disabled: the front plane if opaque, else the back one. Neither: backdrop.
    if (opaque_a && opaque_b) {
        if ((transparency_control_ & kTcrDisableMx) == 0) return blend(color_a, weight_a, color_b, weight_b);
        return (plane_order_ & kPorBa) ? solo(color_b, weight_b) : solo(color_a, weight_a);
    }
    if (opaque_a) return solo(color_a, weight_a);
    if (opaque_b) return solo(color_b, weight_b);
    return k4bppColor[backdrop_color_ & 0xf];
}

void Mcd212::render_line(int line, const uint8_t* plane_a, const uint8_t* plane_b, std::size_t plane_size) {
    update_region_arrays();
    uint32_t* row = fb_.data() + static_cast<std::size_t>(line) * kFbWidth;
    uint8_t* mask = backdrop_mask_.data() + static_cast<std::size_t>(line) * kFbWidth;
    uint32_t row_a[kFbWidth], row_b[kFbWidth];

    // RGB555: plane A Off, CM1 = 1, composited as plane B (V.4.4.8/V.4.6.1).
    if (icm_[0] == kIcmOff && icm_[1] == kIcmRgb555) {
        uint32_t lores[kLineWidth];
        bool t_bit[kLineWidth];
        render_line_rgb555(lores, t_bit, plane_a, plane_b, plane_size);
        apply_pixel_hold(1, lores, t_bit, kLineWidth);
        for (int x = 0; x < kFbWidth; ++x) {
            row_a[x] = kNoPixel;
            row_b[x] = rgb555_transparent(x, t_bit[x / 2]) ? kNoPixel : lores[x / 2];
        }
        composite_row(row_a, row_b, kFbWidth, 1, row, mask);
        return;
    }

    // No Double Resolution plane and uniform region pairs: both columns of
    // each pixel come out identical, so do one and copy it.
    const int step = (icm_[0] != kIcmClut4 && icm_[1] != kIcmClut4 && region_pairs_uniform_) ? 2 : 1;
    decode_plane_row(0, plane_a, plane_size, row_a, step);
    decode_plane_row(1, plane_b, plane_size, row_b, step);
    composite_row(row_a, row_b, kFbWidth / step, step, row, mask);
}

void Mcd212::composite_row(const uint32_t* row_a, const uint32_t* row_b, int width, int step, uint32_t* row,
                           uint8_t* mask) const {
    const uint8_t* weight_a = weight_factor_line_[0];
    const uint8_t* weight_b = weight_factor_line_[1];
    const bool mix = (transparency_control_ & kTcrDisableMx) == 0;
    const bool b_in_front = (plane_order_ & kPorBa) != 0;
    // The frame player shows on every vsd pixel, studio black outside its window.
    const uint32_t backdrop = dvc_attached_ && icm_ev_ ? kStudioBlack : k4bppColor[backdrop_color_ & 0xf];
    // One loop per step, so the column doubling isn't tested per pixel.
    auto run = [&](auto pixel) {
        auto loop = [&](auto step_c) {
            constexpr int kStep = decltype(step_c)::value;
            for (int i = 0; i < width; ++i) {
                const int x = i * kStep;
                bool is_backdrop = false;
                const uint32_t out = pixel(i, x, is_backdrop);
                for (int k = 0; k < kStep; ++k) {
                    row[x + k] = out;
                    mask[x + k] = is_backdrop;
                }
            }
        };
        if (step == 2) {
            loop(std::integral_constant<int, 2>{});
        } else {
            loop(std::integral_constant<int, 1>{});
        }
    };

    // Whole rows first: a plane with no pixel drops out, and so does the back plane
    // behind an opaque front plane when mixing is off.
    int count_a = 0, count_b = 0;
    for (int i = 0; i < width; ++i) {
        count_a += row_a[i] != kNoPixel;
        count_b += row_b[i] != kNoPixel;
    }
    const uint32_t* plane = nullptr;
    const uint8_t* weight = nullptr;
    if (count_a == 0 && count_b == 0) {
        std::fill(row, row + width * step, backdrop);
        std::fill(mask, mask + width * step, uint8_t(1));
        return;
    } else if (count_b == 0 || (!mix && !b_in_front && count_a == width)) {
        plane = row_a;
        weight = weight_a;
    } else if (count_a == 0 || (!mix && b_in_front && count_b == width)) {
        plane = row_b;
        weight = weight_b;
    }
    // ICF 63 is a factor of 1: the colors as they are.
    // Column 0 rejects most rows; no early exit after it, to help the compiler vectorise the loop.
    auto identity = [&](const uint8_t* w) {
        if (w[0] != 63) return false;
        uint8_t other = 0;
        for (int x = 0; x < width * step; ++x)
            other |= w[x] ^ 63;
        return other == 0;
    };
    if (plane) {
        if (identity(weight)) {
            run([&](int i, int, bool& is_backdrop) {
                is_backdrop = plane[i] == kNoPixel;
                return is_backdrop ? backdrop : plane[i] & 0x00ffffffu;
            });
        } else {
            run([&](int i, int x, bool& is_backdrop) {
                is_backdrop = plane[i] == kNoPixel;
                return is_backdrop ? backdrop : solo(plane[i], weight[x]);
            });
        }
        return;
    }
    if (!mix && identity(weight_a) && identity(weight_b)) {
        const uint32_t* front = b_in_front ? row_b : row_a;
        const uint32_t* back = b_in_front ? row_a : row_b;
        run([&](int i, int, bool& is_backdrop) {
            const uint32_t c = front[i] != kNoPixel ? front[i] : back[i];
            is_backdrop = c == kNoPixel;
            return is_backdrop ? backdrop : c & 0x00ffffffu;
        });
        return;
    }

    run([&](int i, int x, bool& is_backdrop) {
        const uint32_t a = row_a[i], b = row_b[i];
        const bool opaque_a = a != kNoPixel, opaque_b = b != kNoPixel;
        is_backdrop = !opaque_a && !opaque_b;
        if (opaque_a && opaque_b) {
            return mix ? blend(a, weight_a[x], b, weight_b[x])
                       : (b_in_front ? solo(b, weight_b[x]) : solo(a, weight_a[x]));
        }
        if (opaque_a) return solo(a, weight_a[x]);
        if (opaque_b) return solo(b, weight_b[x]);
        return backdrop;
    });
}

void Mcd212::decode_plane_row(int path, const uint8_t* plane_ram, std::size_t plane_size, uint32_t* row, int step) {
    bool opaque[kFbWidth];
    // Transparency per Double Resolution column after Pixel Hold, as
    // RC_X can split a Normal Resolution pixel.
    int width = kFbWidth;
    if (icm_[path] == kIcmClut4) {
        decode_double_res_line(path, plane_ram, plane_size, row, opaque);
        apply_pixel_hold(path, row, opaque, kFbWidth);
    } else if (step == 2) {
        width = kLineWidth;
        decode_plane_line(path, plane_ram, plane_size, row, opaque);
        apply_pixel_hold(path, row, opaque, kLineWidth);
    } else {
        uint32_t lores[kLineWidth];
        bool lores_present[kLineWidth];
        decode_plane_line(path, plane_ram, plane_size, lores, lores_present);
        apply_pixel_hold(path, lores, lores_present, kLineWidth);
        for (int x = 0; x < kFbWidth; ++x) {
            row[x] = lores[x / 2];
            opaque[x] = lores_present[x / 2];
        }
    }
    TransparencyRule rule = transparency_rule(path);
    if (plane_parked(path)) rule.color_key = false; // no pixels to compare
    if (rule.always) {
        // Every pixel matches: all hidden, or (inverted) only the absent ones.
        for (int i = 0; i < width; ++i)
            if (!rule.invert || !opaque[i]) row[i] = kNoPixel;
        return;
    }
    // One loop per condition, so the rule isn't decoded per pixel.
    const bool* flags = rule.flag >= 0 ? region_flag_line_[rule.flag] : nullptr;
    auto hide = [&](auto use_flag, auto use_key) {
        for (int i = 0; i < width; ++i) {
            bool matches = false;
            if constexpr (decltype(use_flag)::value) matches = flags[i * step];
            if constexpr (decltype(use_key)::value) matches |= ((row[i] ^ rule.key) & rule.compared_bits) == 0;
            row[i] = (!opaque[i] | (matches != rule.invert)) ? kNoPixel : row[i];
        }
    };
    using Yes = std::true_type;
    using No = std::false_type;
    if (flags && rule.color_key) {
        hide(Yes{}, Yes{});
    } else if (flags) {
        hide(Yes{}, No{});
    } else if (rule.color_key) {
        hide(No{}, Yes{});
    } else {
        hide(No{}, No{});
    }
}

// One frame of blink timing; CON or COF 0 disables blinking.
void Mcd212::update_cursor_blink() {
    int cof = int((cursor_control_ & kCurcntCofMask) >> kCurcntCofShift);
    int con = int((cursor_control_ & kCurcntConMask) >> kCurcntConShift);
    if (cof == 0 || con == 0) {
        cursor_blink_framecnt_ = 0;
        cursor_blink_periodcnt_ = 0;
        cursor_blink_state_ = false;
        return;
    }
    if (cursor_blink_framecnt_ == kCursorBlinkSubPeriodFrames - 1) {
        cursor_blink_framecnt_ = 0;
        if (cursor_blink_state_ && cursor_blink_periodcnt_ == cof - 1) {
            cursor_blink_state_ = false;
            cursor_blink_periodcnt_ = 0;
        } else if (!cursor_blink_state_ && cursor_blink_periodcnt_ == con - 1) {
            cursor_blink_state_ = true;
            cursor_blink_periodcnt_ = 0;
        } else {
            ++cursor_blink_periodcnt_;
        }
    } else {
        ++cursor_blink_framecnt_;
    }
}

// X is a Double Resolution column, Y a line, both from the active area's origin.
void Mcd212::draw_cursor() {
    if (!(cursor_control_ & kCurcntEn) || !(dcr_[0] & kDcrDe)) return;
    // Off phase: BLKC 0 hides the cursor, BLKC 1 complements its colour.
    if (cursor_blink_state_ && !(cursor_control_ & kCurcntBlkc)) return;
    int cursor_x = int(cursor_position_ & 0x3ffu);
    int cursor_y = int((cursor_position_ >> 12) & 0x3ffu);
    uint32_t color_index = cursor_control_ & kCurcntColor;
    if (cursor_blink_state_) color_index ^= 0x7u; // complementary: flip R/G/B, keep Y
    uint32_t color = k4bppColor[color_index];
    int px_per_bit = (cursor_control_ & kCurcntCuw) ? 1 : 2;
    int width = 16 * px_per_bit;

    for (int row = 0; row < 16; ++row) {
        int y = cursor_y + row;
        if (y < 0 || y >= kFbHeight) continue;
        uint32_t* line = fb_.data() + static_cast<std::size_t>(y) * kFbWidth;
        uint16_t pattern = cursor_pattern_[row];
        for (int i = 0; i < width; ++i) {
            int x = cursor_x + i;
            if (x < 0 || x >= kFbWidth) continue;
            if (pattern & (1u << (15 - (i / px_per_bit)))) line[x] = color;
        }
        output_row(y);
    }
}

void Mcd212::overlay_dvc_frame() {
    if (!dvc_attached_) return;
    if (!dvc_frame_ || dvc_frame_width_ <= 0 || dvc_frame_height_ <= 0) return;
    if (dvc_decwin_w_ == 0 || dvc_decwin_h_ == 0 || !dvc_fmv_show_) return;

    // Placement and the frame are in Normal Resolution pixels.
    const int height = std::min({int(dvc_decwin_h_), kFbHeight - dvc_scrpos_y_, dvc_frame_height_ - dvc_decoff_y_});
    const int width = std::min(int(dvc_decwin_w_), dvc_frame_width_ - dvc_decoff_x_);
    // VCD clock: a decoded pixel per 512/231 columns, else two.
    const bool vcd = dvc_vcd_pixel_clock_;
    const int columns = vcd ? std::min((width * 512 + 230) / 231, 2 * (kLineWidth - dvc_scrpos_x_))
                            : 2 * std::min(width, kLineWidth - dvc_scrpos_x_);
    for (int y = 0; y < height; ++y) {
        const std::size_t row = std::size_t(dvc_scrpos_y_ + y) * kFbWidth + 2 * std::size_t(dvc_scrpos_x_);
        const std::size_t src_y = std::size_t(dvc_decoff_y_) + y;
        const uint32_t* src = dvc_frame_ + src_y * dvc_frame_width_ + dvc_decoff_x_;
        // Locals: stores through `out` would otherwise reload members per pixel.
        uint32_t* out = fb_.data() + row;
        const uint8_t* vsd = backdrop_mask_.data() + row;
        if (vcd) {
            const uint32_t lead = dvc_scrpos_x_ == 0 ? 0 : src[0];
            auto sample = [&](int t) { return t < 0 ? lead : src[std::size_t(t) * 231 / 1024]; };
            for (int c = 0; c < columns; ++c) {
                if (!vsd[c]) continue;
                uint32_t r = 0, g = 0, b = 0;
                for (int t = 2 * c - 3; t <= 2 * c; ++t) {
                    const uint32_t p = sample(t);
                    r += (p >> 16) & 0xff;
                    g += (p >> 8) & 0xff;
                    b += p & 0xff;
                }
                out[c] = ((r / 4) << 16) | ((g / 4) << 8) | (b / 4);
            }
            continue;
        }
        for (int c = 0; c < columns; c += 2) {
            const uint32_t color = src[c / 2];
            if (vsd[c]) out[c] = color;
            if (vsd[c + 1]) out[c + 1] = color;
        }
    }
    for (int y = 0; y < height; ++y)
        output_row(dvc_scrpos_y_ + y);
}

} // namespace chips
} // namespace zcdi
