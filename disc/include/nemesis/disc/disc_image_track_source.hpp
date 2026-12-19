#pragma once

#include <nemesis/disc/disc_image.hpp>
#include <nemesis/mips/cdrom_sector_source.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::disc {

// Explicit single-track adapter for MODE1/2048 images. The caller supplies
// the absolute disc LBA corresponding to this track's INDEX 01 (normally 150
// for a single-track image whose INDEX 01 is at file frame zero).
class DiscImageTrackSource final : public nemesis::mips::CdromSectorSource {
public:
    DiscImageTrackSource(const DiscImage& image, std::uint8_t track_number,
                         std::uint32_t absolute_index_one_lba = 150U) noexcept
        : image_(&image), track_number_(track_number),
          absolute_index_one_lba_(absolute_index_one_lba) {}

    [[nodiscard]] auto read_user_data_sector(
        std::uint32_t absolute_lba,
        std::span<std::uint8_t> destination) noexcept -> bool override {
        if (image_ == nullptr || image_->sector_size(track_number_) != 2048U ||
            destination.size() != 2048U || absolute_lba < absolute_index_one_lba_)
            return false;
        const auto relative = absolute_lba - absolute_index_one_lba_;
        auto bytes = std::span<std::byte>(
            reinterpret_cast<std::byte*>(destination.data()), destination.size());
        return image_->read_sector(track_number_, static_cast<std::int64_t>(relative),
                                   bytes) == DiscImageError::none;
    }

private:
    const DiscImage* image_{};
    std::uint8_t track_number_{};
    std::uint32_t absolute_index_one_lba_{};
};

} // namespace nemesis::disc
