#include "doctest.h"

#include <cstdint>

#include "core/board.h"
#include "support/cpu_fixture.h"

using zcdi_test::CpuFixture;

namespace {
using zcdi::address_map::Timing;

// The first run() after reset() also charges the reset-vector fetch.
int cycles_of_first_instruction(CpuFixture& f, uint16_t opcode) {
    f.code({opcode});
    f.cpu.reset();
    f.cpu.run(1);
    return f.cpu.run(1);
}
}  // namespace

TEST_SUITE("cpu") {

// The fixture's code and stack are in video RAM, outside the display: 4 waits per read.
TEST_CASE("MOVEQ takes 7 cycles") {
    CpuFixture f;
    CHECK(cycles_of_first_instruction(f, 0x7005) == 7 + 4);  // MOVEQ #5,D0
    CHECK(f.cpu.d(0) == 5);
}

TEST_CASE("taken BRA.S takes 13 cycles") {
    CpuFixture f;
    CHECK(cycles_of_first_instruction(f, 0x60fe) == 13 + 4);
}

TEST_CASE("BSR.S takes 17 cycles") {
    CpuFixture f;
    // The return address is two word writes, 2.5 waits each.
    CHECK(cycles_of_first_instruction(f, 0x6102) == 17 + 4 + 5);
}

TEST_CASE("wait cycles per access follow the memory and the display") {
    using namespace zcdi::address_map;
    CpuFixture f;
    CHECK(f.board.access_half_waits(Timing::kVideoRam, false) == 8);
    CHECK(f.board.access_half_waits(Timing::kVideoRam, true) == 5);
    CHECK(f.board.access_half_waits(Timing::kDvcMemory, false) == 5);
    CHECK(f.board.access_half_waits(Timing::kDvcMemory, true) == 5);
    CHECK(f.board.access_half_waits(Timing::kSystemRom, false) == 2);
    for (uint32_t a : {kPlane0.base, kPlane1.base}) CHECK(decode(a).timing == Timing::kVideoRam);
    CHECK(decode(kBios.base).timing == Timing::kSystemRom);
    for (uint32_t a : {kDvcCartRam.base, kDvcCartRom.base, kDvcDecodeRam.base}) CHECK(decode(a).timing == Timing::kDvcMemory);
    for (uint32_t a : {kExtraRam.base, kNvram.base, kCdicRam.base, kCdicRegs.base, kSlave.base, kMcd212.base}) {
        CAPTURE(a);
        CHECK(decode(a).timing == Timing::kNoWait);
    }
}

TEST_CASE("half wait cycles carry over to the next access") {
    CpuFixture f;
    CHECK(f.board.cpu_wait_cycles(Timing::kDvcMemory, false) == 2);
    CHECK(f.board.cpu_wait_cycles(Timing::kDvcMemory, false) == 3);
    CHECK(f.board.cpu_wait_cycles(Timing::kSystemRom, false) == 1);
}

}  // TEST_SUITE
