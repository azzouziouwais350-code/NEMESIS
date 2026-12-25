#include <nemesis/disc/disc_image.hpp>

#include <fstream>
#include <array>
#include <algorithm>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

namespace nemesis::disc {
namespace {
auto find_index(const CueTrack& track, std::uint8_t number) noexcept
    -> const CueIndex* {
    for (const auto& index : track.indices) {
        if (index.number == number) return &index;
    }
    return nullptr;
}
} // namespace

auto DiscImage::open(const std::filesystem::path& cue_path)
    -> DiscImageOpenResult {
    DiscImageOpenResult result{};
    std::ifstream cue_stream(cue_path, std::ios::binary);
    if (!cue_stream) {
        result.error = DiscImageError::cue_open_failed;
        return result;
    }
    std::string cue_text(
        (std::istreambuf_iterator<char>(cue_stream)),
        std::istreambuf_iterator<char>());
    if (cue_stream.bad()) {
        result.error = DiscImageError::cue_read_failed;
        return result;
    }
    auto parsed = parse_cue_sheet(cue_text);
    if (!parsed) {
        result.error = DiscImageError::cue_parse_failed;
        return result;
    }

    result.image.sheet_ = std::move(parsed.sheet);
    result.image.files_.reserve(result.image.sheet_.files.size());
    const auto base_directory = cue_path.parent_path();
    std::vector<std::size_t> file_index_map;
    std::vector<CueFile> unique_cue_files;
    file_index_map.reserve(result.image.sheet_.files.size());
    unique_cue_files.reserve(result.image.sheet_.files.size());
    for (const auto& cue_file : result.image.sheet_.files) {
        const std::filesystem::path declared_path(cue_file.name);
        const auto resolved_path = declared_path.is_absolute()
            ? declared_path : base_directory / declared_path;
        std::error_code ec;
        const auto byte_size = std::filesystem::file_size(resolved_path, ec);
        if (ec || !std::filesystem::is_regular_file(resolved_path, ec) || ec) {
            result.error = DiscImageError::referenced_file_missing;
            return result;
        }
        const auto absolute_path = std::filesystem::absolute(resolved_path, ec);
        if (ec) {
            result.error = DiscImageError::referenced_file_missing;
            return result;
        }
        const auto normalized_path = absolute_path.lexically_normal();
        const auto existing = std::find_if(
            result.image.files_.begin(), result.image.files_.end(),
            [&normalized_path](const DiscImage::FileInfo& candidate) {
                return candidate.path == normalized_path;
            });
        if (existing != result.image.files_.end()) {
            file_index_map.push_back(static_cast<std::size_t>(
                std::distance(result.image.files_.begin(), existing)));
        } else {
            file_index_map.push_back(result.image.files_.size());
            result.image.files_.push_back({
                normalized_path, static_cast<std::uint64_t>(byte_size), 0U, 0U});
            unique_cue_files.push_back(cue_file);
        }
    }
    for (auto& track : result.image.sheet_.tracks) {
        if (track.file_index >= file_index_map.size()) {
            result.error = DiscImageError::cue_parse_failed;
            return result;
        }
        track.file_index = file_index_map[track.file_index];
    }
    result.image.sheet_.files = std::move(unique_cue_files);

    for (const auto& track : result.image.sheet_.tracks) {
        if (track.file_index >= result.image.files_.size()) {
            result.error = DiscImageError::cue_parse_failed;
            return result;
        }
        auto& owner = result.image.files_[track.file_index];
        if (owner.sector_size != 0U && owner.sector_size != track.sector_size) {
            result.error = DiscImageError::unsupported_mixed_sector_sizes;
            return result;
        }
        owner.sector_size = track.sector_size;
    }
    for (auto& file : result.image.files_) {
        if (file.sector_size == 0U || file.byte_size == 0U ||
            file.byte_size % file.sector_size != 0U) {
            result.error = DiscImageError::invalid_image_size;
            return result;
        }
        file.sector_count = file.byte_size / file.sector_size;
    }
    for (const auto& track : result.image.sheet_.tracks) {
        const auto& file = result.image.files_[track.file_index];
        for (const auto& index : track.indices) {
            if (index.frame >= file.sector_count) {
                result.error = DiscImageError::index_out_of_range;
                return result;
            }
        }
    }
    // Build an absolute-LBA table from the CUE's ordered track/index data.
    // 150 sectors are reserved for the conventional CD lead-in.
    std::uint64_t disc_cursor = 150U;
    result.image.tracks_.reserve(result.image.sheet_.tracks.size());
    for (std::size_t i = 0U; i < result.image.sheet_.tracks.size(); ++i) {
        const auto& track = result.image.sheet_.tracks[i];
        const auto& file = result.image.files_[track.file_index];
        const auto* index_one = find_index(track, 1U);
        const auto* index_zero = find_index(track, 0U);
        if (index_one == nullptr) {
            result.error = DiscImageError::cue_parse_failed;
            return result;
        }
        const auto stored_start = index_zero != nullptr
            ? index_zero->frame : index_one->frame;
        if (stored_start > index_one->frame || stored_start >= file.sector_count) {
            result.error = DiscImageError::index_out_of_range;
            return result;
        }
        auto stored_end = file.sector_count;
        // A CUE may switch FILE declarations and later return to an earlier
        // BIN. The next track using this file, not necessarily the next CUE
        // track, defines this track's stored-sector boundary.
        for (std::size_t next_index = i + 1U;
             next_index < result.image.sheet_.tracks.size(); ++next_index) {
            const auto& next = result.image.sheet_.tracks[next_index];
            if (next.file_index != track.file_index) continue;
            const auto* next_start = find_index(next, 0U);
            if (next_start == nullptr) next_start = find_index(next, 1U);
            if (next_start == nullptr || next_start->frame < stored_start) {
                result.error = DiscImageError::index_out_of_range;
                return result;
            }
            stored_end = next_start->frame;
            break;
        }
        if (stored_end < index_one->frame || stored_end > file.sector_count) {
            result.error = DiscImageError::index_out_of_range;
            return result;
        }
        const auto virtual_gap = track.pregap_frames;
        const auto stored_length = stored_end - stored_start;
        if (disc_cursor > std::numeric_limits<std::uint32_t>::max() ||
            virtual_gap > std::numeric_limits<std::uint32_t>::max() - disc_cursor ||
            stored_length > std::numeric_limits<std::uint32_t>::max() -
                disc_cursor - virtual_gap) {
            result.error = DiscImageError::invalid_image_size;
            return result;
        }
        const auto index00_lba = disc_cursor + virtual_gap;
        const auto index01_lba = index00_lba + (index_one->frame - stored_start);
        const auto end_lba = index00_lba + stored_length;
        result.image.tracks_.push_back({
            track.number,
            static_cast<std::uint32_t>(index01_lba),
            static_cast<std::uint32_t>(index_zero != nullptr ? index00_lba : index01_lba),
            static_cast<std::uint32_t>(end_lba),
            static_cast<std::uint32_t>(virtual_gap),
            index_zero != nullptr});
        disc_cursor = end_lba;
    }
    return result;
}

auto DiscImage::sector_size(std::uint8_t track_number) const noexcept
    -> std::uint16_t {
    for (const auto& track : sheet_.tracks) {
        if (track.number == track_number) return track.sector_size;
    }
    return 0U;
}

auto DiscImage::track_info(std::uint8_t track_number) const noexcept
    -> const DiscTrackInfo* {
    for (const auto& track : tracks_) {
        if (track.number == track_number) return &track;
    }
    return nullptr;
}

auto DiscImage::track_at_lba(std::uint32_t absolute_lba) const noexcept
    -> const DiscTrackInfo* {
    for (const auto& track : tracks_) {
        const auto stored_start = track.has_stored_index00
            ? track.index00_lba : track.index01_lba;
        if (absolute_lba >= stored_start && absolute_lba < track.end_lba)
            return &track;
    }
    return nullptr;
}

auto DiscImage::read_disc_sector(
    std::uint32_t absolute_lba,
    std::span<std::byte> destination) const noexcept -> DiscImageError {
    const auto* info = track_at_lba(absolute_lba);
    if (info == nullptr) return DiscImageError::sector_out_of_range;
    const auto relative = static_cast<std::int64_t>(absolute_lba) -
        static_cast<std::int64_t>(info->index01_lba);
    return read_sector(info->number, relative, destination);
}

auto DiscImage::read_sector(
    std::uint8_t track_number,
    std::int64_t track_lba,
    std::span<std::byte> destination) const noexcept -> DiscImageError {
    const CueTrack* selected = nullptr;
    std::size_t selected_index = 0U;
    for (std::size_t i = 0U; i < sheet_.tracks.size(); ++i) {
        if (sheet_.tracks[i].number == track_number) {
            selected = &sheet_.tracks[i];
            selected_index = i;
            break;
        }
    }
    if (selected == nullptr) return DiscImageError::track_not_found;
    if (selected->file_index >= files_.size()) return DiscImageError::cue_parse_failed;
    const auto& file = files_[selected->file_index];
    if (destination.size() != selected->sector_size)
        return DiscImageError::buffer_size_mismatch;

    const auto* index_one = find_index(*selected, 1U);
    if (index_one == nullptr) return DiscImageError::cue_parse_failed;
    std::uint64_t file_lba = index_one->frame;
    if (track_lba < 0) {
        const auto* index_zero = find_index(*selected, 0U);
        if (index_zero == nullptr || index_zero->frame > index_one->frame)
            return DiscImageError::sector_out_of_range;
        const auto distance = static_cast<std::uint64_t>(-(track_lba + 1)) + 1U;
        if (distance > index_one->frame - index_zero->frame)
            return DiscImageError::sector_out_of_range;
        file_lba -= distance;
    } else {
        const auto relative = static_cast<std::uint64_t>(track_lba);
        if (relative > std::numeric_limits<std::uint64_t>::max() - file_lba)
            return DiscImageError::sector_out_of_range;
        file_lba += relative;
    }
    if (file_lba >= file.sector_count)
        return DiscImageError::sector_out_of_range;

    if (track_lba >= 0) {
        for (std::size_t i = selected_index + 1U; i < sheet_.tracks.size(); ++i) {
            const auto& next = sheet_.tracks[i];
            if (next.file_index != selected->file_index) continue;
            const auto* next_start = find_index(next, 0U);
            if (next_start == nullptr) next_start = find_index(next, 1U);
            if (next_start != nullptr && file_lba >= next_start->frame)
                return DiscImageError::sector_out_of_range;
            break;
        }
    }

    const auto byte_offset = file_lba * file.sector_size;
    if (byte_offset > static_cast<std::uint64_t>(
            std::numeric_limits<std::streamoff>::max()))
        return DiscImageError::sector_out_of_range;
    std::ifstream stream(file.path, std::ios::binary);
    if (!stream) return DiscImageError::sector_read_failed;
    stream.seekg(static_cast<std::streamoff>(byte_offset), std::ios::beg);
    if (!stream) return DiscImageError::sector_read_failed;
    // Read into bounded staging storage so a short or failed backing-file
    // read cannot expose a partially overwritten sector to the caller.
    std::array<std::byte, 2352U> staged_sector{};
    stream.read(reinterpret_cast<char*>(staged_sector.data()),
                static_cast<std::streamsize>(destination.size()));
    if (stream.gcount() != static_cast<std::streamsize>(destination.size()))
        return DiscImageError::sector_read_failed;
    std::copy_n(staged_sector.begin(), destination.size(), destination.begin());
    return DiscImageError::none;
}
} // namespace nemesis::disc
