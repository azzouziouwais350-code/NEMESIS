#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace nemesis::mips {

struct XaAdpcmSectorInfo {
    std::uint8_t file_number{};
    std::uint8_t channel_number{};
    std::uint8_t submode{};
    std::uint8_t coding{};
};

// Receives the 0x900-byte XA sound-group payload. This boundary does not
// decode ADPCM or imply that an SPU/audio mixer is implemented.
class XaAdpcmSectorSink {
public:
    virtual ~XaAdpcmSectorSink() = default;
    virtual auto submit_xa_sector(
        std::uint32_t absolute_lba, const XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> void = 0;
    virtual auto set_audio_muted(bool muted) noexcept -> void { (void)muted; }
};

// Supplies one decoded 2048-byte user-data sector at an absolute CD MSF LBA.
// Implementations own track selection and raw-sector extraction policy.
class CdromSectorSource {
public:
    virtual ~CdromSectorSource() = default;
    [[nodiscard]] virtual auto read_user_data_sector(
        std::uint32_t absolute_lba, std::span<std::uint8_t> destination) noexcept -> bool = 0;

    // Optional Mode 2 Form 2 XA-sector extraction. The destination is the
    // first 0x900 bytes of the 0x914-byte Form 2 user-data area.
    [[nodiscard]] virtual auto read_xa_adpcm_sector(
        std::uint32_t absolute_lba, XaAdpcmSectorInfo& info,
        std::span<std::uint8_t, 2304U> destination) noexcept -> bool {
        (void)absolute_lba;
        (void)info;
        (void)destination;
        return false;
    }

    // Optional eight-byte sector header returned by GetlocL. Bytes are the
    // four-byte header followed by the four-byte subheader (or following data
    // bytes for Mode 1). Unsupported sources leave the command unavailable.
    [[nodiscard]] virtual auto read_sector_header(
        std::uint32_t absolute_lba, std::span<std::uint8_t> destination) noexcept -> bool {
        (void)absolute_lba;
        (void)destination;
        return false;
    }

    // Optional TOC metadata. Sources without a track table keep the default
    // unsupported behavior; CD-ROM GetTN/GetTD commands then report an error.
    [[nodiscard]] virtual auto get_track_range(
        std::uint8_t& first_track, std::uint8_t& last_track) const noexcept -> bool {
        (void)first_track;
        (void)last_track;
        return false;
    }
    [[nodiscard]] virtual auto get_track_start_lba(
        std::uint8_t track_number, std::uint32_t& absolute_lba) const noexcept -> bool {
        (void)track_number;
        (void)absolute_lba;
        return false;
    }
    [[nodiscard]] virtual auto get_lead_out_lba(
        std::uint32_t& absolute_lba) const noexcept -> bool {
        (void)absolute_lba;
        return false;
    }
};

} // namespace nemesis::mips
