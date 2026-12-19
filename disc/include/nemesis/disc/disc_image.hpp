#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <nemesis/disc/cue_sheet.hpp>

namespace nemesis::disc {

enum class DiscImageError : std::uint8_t {
    none,
    cue_open_failed,
    cue_read_failed,
    cue_parse_failed,
    referenced_file_missing,
    unsupported_mixed_sector_sizes,
    invalid_image_size,
    index_out_of_range,
    track_not_found,
    sector_out_of_range,
    buffer_size_mismatch,
    sector_read_failed,
};

struct DiscTrackInfo {
    std::uint8_t number{};
    std::uint32_t index01_lba{};
    std::uint32_t index00_lba{};
    std::uint32_t end_lba{};
    std::uint32_t virtual_pregap_frames{};
    bool has_stored_index00{};
};

struct DiscImageOpenResult;

class DiscImage final {
public:
    DiscImage() = default;

    [[nodiscard]] static auto open(const std::filesystem::path& cue_path)
        -> DiscImageOpenResult;

    [[nodiscard]] auto read_sector(
        std::uint8_t track_number,
        std::int64_t track_lba,
        std::span<std::byte> destination) const noexcept -> DiscImageError;

    [[nodiscard]] auto cue_sheet() const noexcept -> const CueSheet& {
        return sheet_;
    }

    [[nodiscard]] auto sector_size(std::uint8_t track_number) const noexcept
        -> std::uint16_t;

    [[nodiscard]] auto track_info(std::uint8_t track_number) const noexcept
        -> const DiscTrackInfo*;

    [[nodiscard]] auto track_at_lba(std::uint32_t absolute_lba) const noexcept
        -> const DiscTrackInfo*;

    [[nodiscard]] auto read_disc_sector(
        std::uint32_t absolute_lba,
        std::span<std::byte> destination) const noexcept -> DiscImageError;

private:
    struct FileInfo {
        std::filesystem::path path;
        std::uint64_t byte_size{};
        std::uint64_t sector_count{};
        std::uint16_t sector_size{};
    };

    CueSheet sheet_;
    std::vector<FileInfo> files_;
    std::vector<DiscTrackInfo> tracks_;
};

struct DiscImageOpenResult {
    DiscImage image;
    DiscImageError error{DiscImageError::none};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == DiscImageError::none;
    }
};

} // namespace nemesis::disc
