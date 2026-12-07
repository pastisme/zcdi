#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "chips/cdic/cdic.h"
#include "chips/mcd212/mcd212.h"
#include "chips/mk48t08/mk48t08.h"
#include "chips/scc68070/scc68070.h"
#include "chips/slave/slave.h"
#include "core/pointing_device.h"
#include "disc/disc.h"
#include "dvc/dvc.h"

namespace zcdi {

class MusashiCore;

// The Mono-I address map: each region's range, and the table every decode goes through.
namespace address_map {

struct Range {
    uint32_t base, size;
    constexpr bool contains(uint32_t a) const { return a - base < size; }
};
constexpr Range kPlane0{0x000000, 0x080000}; // video plane 0 DRAM
constexpr Range kPlane1{0x200000, 0x080000}; // video plane 1 DRAM
constexpr Range kCdicRam{0x300000, 0x003c00};
constexpr Range kCdicRegs{0x303c00, 0x000400};
constexpr Range kSlave{0x310000, 0x008000};
// Ignored: the video driver writes 0x318000 at every boot.
constexpr Range kSlaveNvramGap{0x318000, 0x008000};
constexpr Range kNvram{0x320000, 0x004000}; // MK48T08 timekeeper, even bytes
constexpr Range kBios{0x400000, 0x080000};
constexpr Range kMcd212{0x4fffe0, 0x000020};
constexpr Range kExtraRam{0x500000, 0x080000}; // additional system RAM
// Faults without a cartridge, so the OS-9 RAM probe never pools it.
constexpr Range kDvcCartRam{0xd00000, 0x100000};
constexpr Range kDvcRegs{0xe00000, 0x040000};
constexpr Range kDvcCartRom{0xe40000, 0x040000}; // vmpega.rom
constexpr Range kDvcDecodeRam{0xe80000, 0x080000}; // hidden until the firmware enables it
constexpr Range kPlayCdiOverlay{0xf00000, 0x010000}; // the Auto Play overlay ROM
constexpr Range kScc{0x80000000, 0x80000000}; // on-chip, supervisor only

// Lookup order; `timing` sets the CPU's wait cycles.

enum class Region : uint8_t {
    kNone,
    kPlane0,
    kPlane1,
    kBios,
    kExtraRam,
    kNvram,
    kCdicRam,
    kDvcCartRam,
    kDvcCartRom,
    kDvcDecodeRam,
    kPlayCdiOverlay,
    kCdicRegs,
    kSlave,
    kMcd212,
    kSlaveNvramGap,
    kScc,
    kDvcRegs,
};
enum class Timing : uint8_t { kNoWait, kVideoRam, kDvcMemory, kSystemRom };
struct MapEntry {
    Range range;
    Region region;
    Timing timing;
};
constexpr MapEntry kMap[] = {
    {kPlane0, Region::kPlane0, Timing::kVideoRam},
    {kPlane1, Region::kPlane1, Timing::kVideoRam},
    {kBios, Region::kBios, Timing::kSystemRom},
    {kExtraRam, Region::kExtraRam, Timing::kNoWait},
    {kNvram, Region::kNvram, Timing::kNoWait},
    {kCdicRam, Region::kCdicRam, Timing::kNoWait},
    {kDvcCartRam, Region::kDvcCartRam, Timing::kDvcMemory},
    {kDvcCartRom, Region::kDvcCartRom, Timing::kDvcMemory},
    {kDvcDecodeRam, Region::kDvcDecodeRam, Timing::kDvcMemory},
    {kPlayCdiOverlay, Region::kPlayCdiOverlay, Timing::kNoWait},
    {kCdicRegs, Region::kCdicRegs, Timing::kNoWait},
    {kSlave, Region::kSlave, Timing::kNoWait},
    {kMcd212, Region::kMcd212, Timing::kNoWait},
    {kSlaveNvramGap, Region::kSlaveNvramGap, Timing::kNoWait},
    {kScc, Region::kScc, Timing::kNoWait},
    {kDvcRegs, Region::kDvcRegs, Timing::kNoWait},
};

constexpr bool map_has_no_overlaps() {
    for (const MapEntry& x : kMap)
        for (const MapEntry& y : kMap)
            if (&x != &y && x.range.contains(y.range.base)) return false;
    return true;
}
static_assert(map_has_no_overlaps());

struct Decoded {
    Region region = Region::kNone;
    uint32_t offset = 0; // from the region's base
    Timing timing = Timing::kNoWait;
};
constexpr Decoded decode(uint32_t a) {
    for (const MapEntry& e : kMap)
        if (e.range.contains(a)) return {e.region, a - e.range.base, e.timing};
    return {};
}

} // namespace address_map

// One drain's worth of decoded audio per source, interleaved stereo S16.
struct AudioStreams {
    std::vector<int16_t> cdic;
    std::vector<int16_t> dvc;
};

// RAM goes through ram_state_io().
struct BoardSaveState {
    // Which device's request holds IN4 (an SR latch on the board).
    enum class In4Owner { kIdle, kCdic, kVmpeg } in4_owner_ = In4Owner::kIdle;
    bool last_reset_by_slave_ = false;
    uint8_t half_wait_carry_ = 0;

    bool state_valid() const {
        return (in4_owner_ == In4Owner::kIdle || in4_owner_ == In4Owner::kCdic || in4_owner_ == In4Owner::kVmpeg) &&
               half_wait_carry_ <= 1;
    }
};

class Board : private BoardSaveState {
public:
    Board();

    uint8_t read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    uint32_t read32(uint32_t addr);
    void write8(uint32_t addr, uint8_t v);
    void write16(uint32_t addr, uint16_t v);
    void write32(uint32_t addr, uint32_t v);

    // Memory without side effects (no register reads); 0xff for registers.
    uint8_t peek8(uint32_t addr) const;
    uint16_t peek16(uint32_t addr) const;
    uint32_t peek32(uint32_t addr) const;

    // A cdimono1 BIOS dump (cdi200.rom, cdi220b.rom), loaded as-is.
    void load_bios(const std::span<const std::byte>& content);

    // vmpega.rom, up to 256 KB. Without it there is no DVC cartridge.
    void load_dvc(const std::span<const std::byte>& content);
    std::span<const std::byte> dvc_ram_data() const { return std::as_bytes(std::span(dvc_ram_)); }

    // Verbatim, truncated to Mk48t08::kSize; persistence is the frontend's job.
    void load_nvram(const std::span<const std::byte>& content);
    std::span<const std::byte> nvram_data() const { return std::as_bytes(std::span(nvram_.data(), nvram_.size())); }
    void set_rtc_boot_time(std::chrono::sys_seconds t) { nvram_.set_boot_time(t); }

    std::span<const std::byte> plane0_data() const { return std::as_bytes(std::span(plane0_)); }
    std::span<const std::byte> plane1_data() const { return std::as_bytes(std::span(plane1_)); }
    // Copies the BIOS's SSP/PC to RAM 0; call before the CPU's reset fetch.
    void prepare_reset_vectors();

    // CD-RTOS boot console bytes since the last call; draining clears them.
    std::string drain_uart_output();

    // One field, as Mcd212::begin_field / end_of_line / end_field.
    int video_begin_field(int lines);
    void video_end_of_line(int line);
    void video_end_field();
    const uint32_t* video_framebuffer() const { return mcd212_.framebuffer(); }
    // The shown part starts top-left; its row pitch stays video_width().
    int video_active_width() const { return mcd212_.active_width(); }
    int video_active_height() const { return mcd212_.output_height(); }
    double video_display_aspect() const { return mcd212_.display_aspect(); }
    int video_width() const { return mcd212_.fb_width(); }
    int video_height() const { return mcd212_.fb_height(); }

    // Non-owning; Machine keeps the Disc alive. nullptr unmounts.
    void set_disc(Disc* disc);

    // The disc stays set while the tray is open, but the CDIC can't read it.
    void set_tray_open(bool open);
    bool tray_open() const { return slave_.tray_open(); }

    // Fails the load if the BIOS, DVC ROM or options differ; the disc is
    // Machine's to check.
    template <class T>
    void state_io(T& archive);
    // The BIOS, DVC ROM and options part, which state_io() starts with.
    template <class T>
    void identity_io(T& archive);

    // The subsets Machine keeps across cold boot/reset. Written in place, so
    // nvram_data()'s pointer stays valid.
    template <class T>
    void nvram_state_io(T& archive);
    template <class T>
    void ram_state_io(T& archive);

    // Set once at construction.
    void set_auto_play_enabled(bool enabled) { auto_play_enabled_ = enabled; }

    // Set once at construction.
    void set_video_standard(VideoStandard standard) {
        slave_.set_video_standard(standard);
        dvc_.set_video_standard(standard);
    }

    bool consume_slave_reset_request() { return slave_.consume_reset_request(); }

    // While set, the playcdi overlay stays off.
    void note_reset_by_slave() { last_reset_by_slave_ = true; }

    bool playcdi_overlay_active() const {
        return auto_play_enabled_ && disc_mounted_ && !audio_cd_in_tray_ && !last_reset_by_slave_;
    }

    // False means the CPU bus-errors at `a`; ROMs count as decoded for writes.
    bool is_decoded(uint32_t a) const;

    // Direct pointers for plain memory, or nullptr to take the full path.
    inline const uint8_t* cpu_read_ptr(uint32_t a, uint32_t size) const;
    inline uint8_t* cpu_write_ptr(uint32_t a, uint32_t size);

    // Half wait cycles of a CPU access, without charging them.
    int access_half_waits(address_map::Timing timing, bool write) const;
    int cpu_wait_cycles(address_map::Timing timing, bool write) {
        const int half = half_wait_carry_ + access_half_waits(timing, write);
        half_wait_carry_ = uint8_t(half & 1);
        return half >> 1;
    }
    int cpu_wait_cycles(uint32_t a, bool write) { return cpu_wait_cycles(address_map::decode(a).timing, write); }

    // SR.S of the attached CPU; false without one.
    bool cpu_supervisor() const;

    void periph_tick(int cpu_cycles);

    bool cdic_disc_active() const { return cdic_.disc_active(); }

    void slave_tick_frame();

    // Call every field before video_end_field().
    void dvc_tick_frame(double refresh_rate_hz);

    // Audio since the last drain, one stream per source; Mixer sums them.
    AudioStreams drain_audio();

    // Not saved; the same type keeps the plugged device.
    void plug(Socket socket, std::optional<DeviceId> id);
    std::optional<DeviceId> plugged(Socket socket) const;
    // Once per frame, before run_frame().
    void set_socket_input(Socket socket, const PointingDevice::Input& input);

    bool input_consumed() const;
    void clear_input_consumed();

    // Returns the CPU interrupt level; Machine polls it after every CPU chunk.
    int update_interrupts();

    void set_cpu(MusashiCore* cpu);

    int interrupt_ack(int level);

private:
    friend class MachineInspector;

    // Memory without side effects (RAM, ROM, NVRAM, CDIC RAM, overlay);
    // false for registers and unmapped addresses.
    bool plain_byte(uint32_t a, uint8_t& v) const;
    bool plain_byte(const address_map::Decoded& d, uint8_t& v) const;

    void perform_cdic_dma();
    void perform_vmpeg_dma();

    bool auto_play_enabled_ = false;
    bool disc_mounted_ = false;
    bool audio_cd_in_tray_ = false;

    // Handed to the CDIC only while the tray is closed: sync_tray() after
    // anything that can move the tray.
    Disc* disc_ = nullptr;
    void sync_tray() { cdic_.set_disc(slave_.tray_closed() ? disc_ : nullptr); }

    std::vector<uint8_t> plane0_; // 0x000000-0x07ffff: video plane 0 DRAM
    std::vector<uint8_t> plane1_; // 0x200000-0x27ffff: video plane 1 DRAM
    std::vector<uint8_t> extra_ram_; // 0x500000-0x57ffff: additional system RAM
    std::vector<uint8_t> dvc_ram_; // 0xd00000-0xdfffff: DVC cartridge RAM (cartridge only)
    std::vector<uint8_t> dvc_rom_; // 0xe40000-0xe7ffff: DVC cartridge ROM (vmpega.rom)
    bool dvc_cart_present() const { return !dvc_rom_.empty(); }
    // 0xe80000-0xefffff, hidden until dvc_.mpeg_ram_enabled().
    std::vector<uint8_t> dvc_decode_ram_;
    chips::Mk48t08 nvram_; // 0x320000-0x323fff: MK48T08 timekeeper
    std::vector<uint8_t> rom_; // 0x400000-0x47ffff: BIOS ROM
    // Save-state fingerprints.
    uint32_t rom_crc_ = 0;
    uint32_t dvc_rom_crc_ = 0;

    void apply_interrupts_now();

    MusashiCore* cpu_ = nullptr;

    chips::Mcd212 mcd212_; // 0x4fffe0-0x4fffff
    chips::Scc68070Periph scc_; // 0x80000000+
    chips::SlaveHle slave_; // 0x310000-0x317fff
    std::optional<PointingDevice> front_device_;
    std::optional<PointingDevice> back_device_;
    std::optional<PointingDevice>& socket(Socket s) { return s == Socket::kFront ? front_device_ : back_device_; }
    const std::optional<PointingDevice>& socket(Socket s) const {
        return s == Socket::kFront ? front_device_ : back_device_;
    }
    template <class T>
    void socket_state_io(T& archive, Socket s);
    chips::Cdic cdic_; // 0x300000-0x303fff
    dvc::Dvc dvc_; // 0xe00000-0xe3ffff registers
};

} // namespace zcdi
