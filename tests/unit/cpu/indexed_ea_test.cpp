// d8(An,Xn) on the SCC68070: brief extension words only.
#include "doctest.h"

#include <cstdint>

#include "support/cpu_fixture.h"

using zcdi_test::CpuFixture;

TEST_SUITE("cpu") {

TEST_CASE("an indexed extension word with bits 8-10 set is still the brief format") {
    CpuFixture f;
    // Bit 8 (full format on a 68020) and scale x2 set; the 68070 ignores both.
    f.code({0x41f8, 0x0100,  // LEA $100.W,A0
            0x7020,          // MOVEQ #$20,D0
            0x43f0, 0x0310,  // LEA $10(A0,D0.W),A1
            CpuFixture::kBraSelf});
    f.reset_and_run();

    CHECK(f.cpu.a(1) == 0x100 + 0x20 + 0x10);
}

}  // TEST_SUITE
