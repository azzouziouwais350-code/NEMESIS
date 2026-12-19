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
// sectors also receive EDC/ECC validation. Damaged sectors are not repaired.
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
        last_read_valid_ = false;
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
            if (sector_size != 2336U ||
                validate_cdrom_mode2_2336(
                    std::span<const std::uint8_t>(raw_sector_).first(2336U)) !=
                    CdromSectorIntegrity::valid)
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
        last_read_absolute_lba_ = absolute_lba;
        last_read_valid_ = true;
        return true;
    }

    [[nodiscard]] auto read_xa_adpcm_sector(
        std::uint32_t absolute_lba, nemesis::mips::XaAdpcmSectorInfo& info,
        std::span<std::uint8_t, 2304U> destination) noexcept -> bool override {
        last_read_valid_ = false;
        if (image_ == nullptr) return false;
        auto selected_track_number = track_number_;
        if (track_number_ == 0U) {
            const auto* entry = image_->track_at_lba(absolute_lba);
            if (entry == nullptr) return false;
            selected_track_number = entry->number;
        } else if (absolute_lba < absolute_index_one_lba_) return false;

        const CueTrack* track = nullptr;
        for (const auto& candidate : image_->cue_sheet().tracks)
            if (candidate.number == selected_track_number) { track = &candidate; break; }
        if (track == nullptr || track->audio ||
            (track->mode != CueTrackMode::mode2_2336 &&
             track->mode != CueTrackMode::mode2_2352)) return false;
        const auto sector_size = track->sector_size;
        if ((track->mode == CueTrackMode::mode2_2336 && sector_size != 2336U) ||
            (track->mode == CueTrackMode::mode2_2352 && sector_size != 2352U)) return false;
        auto raw_bytes = std::span<std::byte>(
            reinterpret_cast<std::byte*>(raw_sector_.data()), sector_size);
        if (track_number_ == 0U) {
            if (image_->read_disc_sector(absolute_lba, raw_bytes) != DiscImageError::none)
                return false;
        } else {
            const auto relative_lba = static_cast<std::int64_t>(absolute_lba) -
                static_cast<std::int64_t>(absolute_index_one_lba_);
            if (image_->read_sector(selected_track_number, relative_lba, raw_bytes) !=
                DiscImageError::none) return false;
        }

        std::size_t subheader_offset = 0U;
        std::size_t payload_offset = 0U;
        if (track->mode == CueTrackMode::mode2_2352) {
            if (validate_cdrom_sector(
                    std::span<const std::uint8_t>(raw_sector_),
                    CdromSectorKind::mode2_form2) != CdromSectorIntegrity::valid)
                return false;
            subheader_offset = 16U;
            payload_offset = 24U;
        } else {
            const auto body = std::span<const std::uint8_t>(raw_sector_).first(2336U);
            if (validate_cdrom_mode2_2336(body) != CdromSectorIntegrity::valid ||
                (body[2] & 0x20U) == 0U) return false;
            subheader_offset = 0U;
            payload_offset = 8U;
        }
        info.file_number = raw_sector_[subheader_offset];
        info.channel_number = raw_sector_[subheader_offset + 1U];
        info.submode = raw_sector_[subheader_offset + 2U];
        info.coding = raw_sector_[subheader_offset + 3U];
        std::copy_n(raw_sector_.begin() + static_cast<std::ptrdiff_t>(payload_offset),
                    destination.size(), destination.begin());
        last_read_absolute_lba_ = absolute_lba;
        last_read_valid_ = true;
        return true;
    }

    [[nodiscard]] auto read_sector_header(
        std::uint32_t absolute_lba,
        std::span<std::uint8_t> destination) noexcept -> bool override {
        if (destination.size() != 8U || !last_read_valid_ ||
            last_read_absolute_lba_ != absolute_lba || image_ == nullptr)
            return false;

        const DiscTrackInfo* info = nullptr;
        auto selected_track_number = track_number_;
        if (track_number_ == 0U) {
            info = image_->track_at_lba(absolute_lba);
            if (info == nullptr) return false;
            selected_track_number = info->number;
        }
        const CueTrack* track = nullptr;
        for (const auto& candidate : image_->cue_sheet().tracks) {
            if (candidate.number == selected_track_number) {
                track = &candidate;
                break;
            }
        }
        if (track == nullptr) return false;

        if (track->mode == CueTrackMode::mode1_2048) {
            const auto minutes = absolute_lba / 4500U;
            if (minutes > 99U) return false;
            destination[0] = to_bcd(static_cast<std::uint8_t>(minutes));
            destination[1] = to_bcd(static_cast<std::uint8_t>((absolute_lba / 75U) % 60U));
            destination[2] = to_bcd(static_cast<std::uint8_t>(absolute_lba % 75U));
            destination[3] = 1U;
            std::copy_n(raw_sector_.begin(), 4U, destination.begin() + 4);
            return true;
        }
        if (track->mode == CueTrackMode::mode2_2336) {
            const auto minutes = absolute_lba / 4500U;
            if (minutes > 99U) return false;
            destination[0] = to_bcd(static_cast<std::uint8_t>(minutes));
            destination[1] = to_bcd(static_cast<std::uint8_t>((absolute_lba / 75U) % 60U));
            destination[2] = to_bcd(static_cast<std::uint8_t>(absolute_lba % 75U));
            destination[3] = 2U;
            std::copy_n(raw_sector_.begin(), 4U, destination.begin() + 4);
            return true;
        }
        std::copy_n(raw_sector_.begin() + 12, 8U, destination.begin());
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

    [[nodiscard]] static constexpr auto to_bcd(std::uint8_t value) noexcept
        -> std::uint8_t {
        return static_cast<std::uint8_t>(((value / 10U) << 4U) | (value % 10U));
    }

    const DiscImage* image_{};
    std::uint8_t track_number_{};
    std::uint32_t absolute_index_one_lba_{};
    std::array<std::uint8_t, 2352U> raw_sector_{};
    std::uint32_t last_read_absolute_lba_{};
    bool last_read_valid_{};
};

} // namespace nemesis::disc
