#include "doctest.h"

#include <memory>

#include "core/machine.h"
#include "core/machine_inspector.h"
#include "support/fake_machine.h"

using zcdi::DeviceId;
using zcdi::Socket;

namespace {

// The frames out of `frames` whose input was read.
int frames_read(zcdi::Machine& m, int frames, const zcdi::PointingDevice::Input& input = {}) {
    const zcdi::MachineInspector view(m);
    int read = 0;
    for (int i = 0; i < frames; ++i) {
        m.set_socket_input(Socket::kFront, input);
        m.run_frame();
        read += view.input_read();
    }
    return read;
}

}  // namespace

TEST_SUITE("core") {

TEST_CASE("without a device every frame is a lag frame") {
    std::unique_ptr<zcdi::Machine> m = zcdi_test::build_fake_machine();
    CHECK(frames_read(*m, 20) == 0);
}

TEST_CASE("an idle device reads its input every frame, moving or not") {
    std::unique_ptr<zcdi::Machine> m = zcdi_test::build_fake_machine();
    m->plug(Socket::kFront, DeviceId::kManeuvering);
    frames_read(*m, 10);  // power-on delay, ID, first packet
    CHECK(frames_read(*m, 20) == 20);
    // A 3-byte packet takes 25 ms: a 20 ms frame spent sending reads nothing.
    CHECK(frames_read(*m, 20, {.right = true}) == 16);
}

TEST_CASE("a device held by RTS is not read") {
    std::unique_ptr<zcdi::Machine> m = zcdi_test::build_fake_machine();
    m->plug(Socket::kBack, DeviceId::kRelative);  // the back RTS is released until the BIOS drives it
    CHECK(frames_read(*m, 20) == 0);
}

}
