// DIVU/DIVS flags on overflow.
#include "doctest.h"

#include <cstdint>

#include "support/cpu_fixture.h"

using zcdi_test::CpuFixture;
using zcdi_test::hi16;
using zcdi_test::lo16;

namespace {

constexpr uint16_t kSrC = 0x0001, kSrV = 0x0002;
constexpr uint32_t kDividend = 0x00100000;  // quotient 0x100000 by 1 overflows 16 bits

// C is set just before the divide (MOVE and MOVEQ clear it), so a C left as
// it was reads back set.
uint16_t run_overflowing_divide(CpuFixture& f, uint16_t opcode) {
    f.code({0x203c, hi16(kDividend), lo16(kDividend),      // MOVE.L #kDividend,D0
            0x7201,                                        // MOVEQ #1,D1
            0x003c, kSrC,                                  // ORI #$01,CCR
            opcode,                                        // DIVx D1,D0
            CpuFixture::kBraSelf});
    f.reset_and_run();
    return f.cpu.sr();
}

}  // namespace

TEST_SUITE("cpu") {

TEST_CASE("DIVU and DIVS overflow set V, clear C and leave the destination") {
    for (uint16_t opcode : {uint16_t(0x80c1), uint16_t(0x81c1)}) {  // DIVU D1,D0 / DIVS D1,D0
        CAPTURE(opcode);
        CpuFixture f;
        const uint16_t sr = run_overflowing_divide(f, opcode);
        CHECK((sr & kSrV) != 0);
        CHECK((sr & kSrC) == 0);
        CHECK(f.cpu.d(0) == kDividend);
    }
}

}  // TEST_SUITE
