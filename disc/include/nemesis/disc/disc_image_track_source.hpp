#pragma once

#include <nemesis/disc/disc_image.hpp>
#include <nemesis/disc/cdrom_sector_integrity.hpp>
#include <nemesis/mips/cdrom_sector_source.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::disc {

// The explicit constructor adapts one selected track. The TOC constructor
// resolves the track from each absolute disc LBA, including stored INDEX 00
// pregaps and multi-file images. Virtual PREGAP sectors have no backing bytes.
//
// Decodes user data from MODE1/2048, MODE1/2352, MODE2/2336 and MODE2/2352
// Form 1 sectors. Raw 2352-byte sectors are checked for EDC/ECC; 2336-byte
// sectors receive subheader/Form 1 checks only. Damaged sectors are not repaired.
class DiscImageTrackSource final : public nemesis::mips::CdromSectorSource {
public:
    explicit DiscImageTrackSource(const DiscImage& image) noexcept
        : image_(&image), track_number_(0U), absolute_index_one_lba_(150U) {}

    DiscImageTrackSource(const DiscImage& image, std::uint8_t track_number,
                         std::uint32_t absolute_index_one_lba = 150U) noexcept
        : image_(&image), track_number_(track_number),
          absolute_index_one_lba_(absolute_index_one_lba) {}

    [[nodiscard]] auto read_user_data_sector(
        std::uint32_t absolute_lba,
        std::span<std::uint8_t> destination) noexcept -> bool override {
        if (image_ == nullptr || destination.size() != user_sector_size)
            return false;

        auto selected_track_number = track_number_;
        const DiscTrackInfo* toc_entry = nullptr;
        if (track_number_ == 0U) {
            toc_entry = image_->track_at_lba(absolute_lba);
            if (toc_entry == nullptr) return false;
            selected_track_number = toc_entry->number;
        } else if (absolute_lba < absolute_index_one_lba_) {
            return false;
        }

        const CueTrack* track = nullptr;
        for (const auto& candidate : image_->cue_sheet().tracks) {
            if (candidate.number == selected_track_number) {
                track = &candidate;
                break;
            }
        }
        if (track == nullptr || track->audio) return false;

        const auto sector_size = track->sector_size;
        if (sector_size == 0U || sector_size > raw_sector_.size()) return false;
        auto raw_bytes = std::span<std::byte>(
            reinterpret_cast<std::byte*>(raw_sector_.data()), sector_size);
        if (track_number_ == 0U) {
            if (image_->read_disc_sector(absolute_lba, raw_bytes) !=
                DiscImageError::none)
                return false;
        } else {
            const auto relative_lba = static_cast<std::int64_t>(
                absolute_lba - absolute_index_one_lba_);
            if (image_->read_sector(selected_track_number, relative_lba, raw_bytes) !=
                DiscImageError::none)
                return false;
        }

        std::size_t data_offset = 0U;
        switch (track->mode) {
        case CueTrackMode::mode1_2048:
            if (sector_size != 2048U) return false;
            data_offset = 0U;
            break;
        case CueTrackMode::mode1_2352:
            if (sector_size != 2352U ||
                validate_cdrom_sector(raw_sector_, CdromSectorKind::mode1) !=
                    CdromSectorIntegrity::valid)
                return false;
            data_offset = 16U;
            break;
        case CueTrackMode::mode2_2336:
            if (sector_size != 2336U || !valid_mode2_subheader(0U))
                return false;
            data_offset = 8U;
            break;
        case CueTrackMode::mode2_2352:
            if (sector_size != 2352U ||
                validate_cdrom_sector(raw_sector_, CdromSectorKind::mode2_form1) !=
                    CdromSectorIntegrity::valid)
                return false;
            data_offset = 24U;
            break;
        case CueTrackMode::audio:
            return false;
        }

        std::copy_n(raw_sector_.begin() + static_cast<std::ptrdiff_t>(data_offset),
                    user_sector_size, destination.begin());
        return true;
    }

    [[nodiscard]] auto get_track_range(
        std::uint8_t& first_track, std::uint8_t& last_track) const noexcept -> bool override {
        if (image_ == nullptr || image_->cue_sheet().tracks.empty()) return false;
        first_track = image_->cue_sheet().tracks.front().number;
        last_track = image_->cue_sheet().tracks.back().number;
        return true;
    }

    [[nodiscard]] auto get_track_start_lba(
        std::uint8_t track_number, std::uint32_t& absolute_lba) const noexcept
        -> bool override {
        if (image_ == nullptr) return false;
        const auto* info = image_->track_info(track_number);
        if (info == nullptr) return false;
        absolute_lba = info->index01_lba;
        return true;
    }

    [[nodiscard]] auto get_lead_out_lba(
        std::uint32_t& absolute_lba) const noexcept -> bool override {
        if (image_ == nullptr || image_->cue_sheet().tracks.empty()) return false;
        const auto* info = image_->track_info(image_->cue_sheet().tracks.back().number);
        if (info == nullptr) return false;
        absolute_lba = info->end_lba;
        return true;
    }

private:
    static constexpr std::size_t user_sector_size = 2048U;

    [[nodiscard]] auto valid_mode2_subheader(std::size_t offset) const noexcept -> bool {
        for (std::size_t i = 0U; i < 4U; ++i) {
            if (raw_sector_[offset + i] != raw_sector_[offset + 4U + i])
                return false;
        }
        return (raw_sector_[offset + 2U] & 0x20U) == 0U;
    }

    const DiscImage* image_{};
    std::uint8_t track_number_{};
    std::uint32_t absolute_index_one_lba_{};
    std::array<std::uint8_t, 2352U> raw_sector_{};
};

} // namespace nemesis::disc
