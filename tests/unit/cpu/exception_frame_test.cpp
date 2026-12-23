#include "doctest.h"

#include <cstdint>
#include <initializer_list>

#include "support/cpu_fixture.h"

using zcdi_test::CpuFixture;
using zcdi_test::hi16;
using zcdi_test::lo16;

TEST_SUITE("cpu") {

TEST_CASE("an address error pushes a Format 15 frame with the fault address") {
    CpuFixture f;
    f.park_vector(CpuFixture::kAddressErrorVector);

    // An odd PC raises an address error on every 68k variant.
    constexpr uint32_t kOddTarget = 0x00003001;
    f.code({0x4ef9, hi16(kOddTarget), lo16(kOddTarget)});  // JMP (xxx).L
    f.reset_and_run();

    REQUIRE(f.cpu.pc() == CpuFixture::kHandlerPc);  // parked in the handler's self-loop

    // Below SP: +0 SR, +2 PC, +6 vector offset, +8 SSW, +16 data out,
    // +20 fault address, +24 data in, +30 instruction in (m68ki_stack_frame_1111).
    const uint32_t sp = f.cpu.sp();
    const uint16_t vector_word = f.frame_vector_word();
    CHECK((vector_word & 0xf000) == 0xf000);  // Format 15 marker
    // The bus error vector's offset.
    CHECK((vector_word & 0x0fff) == (2u << 2));
    CHECK(f.board.read16(sp + 8) == 0);   // special status word
    CHECK(f.board.read32(sp + 16) == 0);  // data output buffer
    CHECK(f.board.read32(sp + 24) == 0);  // data input buffer
    CHECK(f.board.read16(sp + 30) == 0);  // instruction input buffer

    // The odd address that was jumped to.
    CHECK(f.frame_fault_address() == kOddTarget);
}

TEST_CASE("CHK, TRAPV and divide by zero push a short format 0 frame") {
    struct Case {
        int vector;
        std::initializer_list<uint16_t> code;
    };
    const Case cases[] = {
        {6, {0x70ff, 0x4181, CpuFixture::kBraSelf}},          // MOVEQ #-1,D0; CHK.W D1,D0
        {7, {0x44fc, 0x0002, 0x4e76, CpuFixture::kBraSelf}},  // MOVE #V,CCR; TRAPV
        {5, {0x80c1, CpuFixture::kBraSelf}},                  // DIVU D1,D0 (D1 = 0)
    };
    for (const Case& c : cases) {
        CAPTURE(c.vector);
        CpuFixture f;
        f.park_vector(c.vector);
        f.code(c.code);
        f.reset_and_run();

        REQUIRE(f.cpu.pc() == CpuFixture::kHandlerPc);
        // SR, PC, format/vector word: 4 words, not the 68020's 6-word format 2.
        CHECK(f.cpu.sp() == CpuFixture::kInitialSsp - 8);
        CHECK(f.frame_vector_word() == uint16_t(c.vector << 2));
    }
}

}  // TEST_SUITE
