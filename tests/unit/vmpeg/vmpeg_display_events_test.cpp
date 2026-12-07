// Picture events at the end of vertical blanking.
#include "doctest.h"

#include <cstdint>

#include "dvc/dvc.h"
#include "support/dvc_private.h"
#include "support/vmpeg_regs.h"

using zcdi::dvc::Dvc;
using zcdi::dvc::FmvDisplayStatus;
using namespace zcdi::dvc::vmpeg;
using namespace zcdi_test;

namespace {
constexpr int kFirstActiveLine = 26;  // PAL, 280 lines
constexpr uint32_t kPalField = 600'000;
constexpr uint16_t kPictureEvents = kIntPic | kIntGop | kIntSeq | kIntEod;

void run_lines(Dvc& v, int from, int to) {
    for (int line = from; line < to; ++line) v.end_of_line(line, kFirstActiveLine, 280);
}

// Picture start codes received by the FMV demuxer, as an elementary stream.
void receive_pictures(Dvc& v, int pictures) {
    write16(v, kFmvSyscmdOffset, kSysCmdDecoderOn);
    auto xfer = [&](uint8_t a, uint8_t b) { write16(v, kFmvXfer * 2, uint16_t(a << 8 | b)); };
    xfer(0x00, 0x00);
    xfer(0x01, 0xb3);  // sequence header: an elementary stream
    for (int i = 0; i < pictures; ++i) {
        xfer(0x00, 0x00);
        xfer(0x01, 0x00);
    }
}

// Selects a picture at vsync the way Dvc does, then shows it with these events.
void select_and_show(Dvc& v, const FmvDisplayStatus& status, bool last = false) {
    notify_vsync(v);
    REQUIRE(frame_player_field(v, kPalField, 1));
    set_video_frame_ready(v, status);
    set_video_gop_start(v);
    set_video_sequence_start(v);
    if (last) set_video_last_picture(v);
}

// Plays at 25 Hz until a picture is selected.
void play_until_selected(Dvc& v, const FmvDisplayStatus& status, bool last = false) {
    set_video_frame_decoded(v, 3);
    set_playback_active(v, true);
    for (int field = 0; field < 4; ++field) {
        notify_vsync(v);
        if (frame_player_field(v, kPalField, 1)) break;
    }
    set_video_frame_ready(v, status);
    set_video_gop_start(v);
    set_video_sequence_start(v);
    if (last) set_video_last_picture(v);
}

uint16_t picture_events(const Dvc& v) { return fmv_isr(v) & kPictureEvents; }
}  // namespace

TEST_SUITE("vmpeg") {

TEST_CASE("PIC GOP SEQ and EOD are raised when vertical blanking ends") {
    Dvc v;
    receive_pictures(v, 2);
    play_until_selected(v, {.width = 352, .height = 240}, /*last=*/true);
    run_lines(v, 0, kFirstActiveLine - 1);
    CHECK(picture_events(v) == 0);
    run_lines(v, kFirstActiveLine - 1, kFirstActiveLine);
    CHECK(picture_events(v) == kPictureEvents);
}

TEST_CASE("picture events are raised once") {
    Dvc v;
    receive_pictures(v, 2);
    play_until_selected(v, {.width = 352, .height = 240});
    run_lines(v, 0, 312);
    REQUIRE((read16(v, kFmvIsrOffset) & kIntPic) != 0);  // reading clears the ISR
    run_lines(v, 0, 312);
    CHECK(picture_events(v) == 0);
}

TEST_CASE("a one-picture stream played at normal speed reports no PIC and keeps PICSZ") {
    Dvc v;
    receive_pictures(v, 1);
    play_until_selected(v, {.width = 352, .height = 240}, /*last=*/true);
    run_lines(v, 0, kFirstActiveLine);
    CHECK(picture_events(v) == 0);
    CHECK(read16(v, kFmvDisplayW * 2) == 0);
}

TEST_CASE("a Step reports PIC but no EOD, even for a one-picture stream") {
    Dvc v;
    receive_pictures(v, 1);
    write16(v, kFmvSyscmdOffset, kSysCmdStep);
    notify_vsync(v);
    REQUIRE_FALSE(frame_player_field(v, kPalField, 1));  // armed at this vsync
    select_and_show(v, {.width = 352, .height = 240}, /*last=*/true);
    run_lines(v, 0, kFirstActiveLine);
    CHECK(picture_events(v) == (kIntPic | kIntGop | kIntSeq));
    CHECK(read16(v, kFmvDisplayW * 2) == 352);
}

TEST_CASE("PICSZ, time code and Pic Rt change with PIC, not at vsync") {
    Dvc v;
    receive_pictures(v, 2);
    play_until_selected(v, {.timecode = 0x1234, .picture_rate_code = 3, .width = 352, .height = 240});
    CHECK(read16(v, kFmvDisplayW * 2) == 0);
    run_lines(v, 0, kFirstActiveLine - 1);
    CHECK(read16(v, kFmvDisplayW * 2) == 0);
    run_lines(v, kFirstActiveLine - 1, kFirstActiveLine);
    CHECK(read16(v, kFmvDisplayW * 2) == 352);
    CHECK(read16(v, kFmvDisplayH * 2) == 240);
    CHECK(read16(v, kFmvPicRtOffset) == 3);
    CHECK(read32(v, kFmvDisplayTimecodeOffset) == 0x1234);
}

TEST_CASE("Clear FIFO between selection and display drops the picture's PIC") {
    Dvc v;
    receive_pictures(v, 2);
    play_until_selected(v, {.width = 352, .height = 240});
    write16(v, kFmvSyscmdOffset, kSysCmdClearFifo);
    run_lines(v, 0, kFirstActiveLine);
    CHECK(picture_events(v) == 0);
}

}  // TEST_SUITE
