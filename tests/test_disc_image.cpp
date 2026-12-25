#include <nemesis/disc/disc_image.hpp>
#include <nemesis/disc/disc_image_track_source.hpp>
#include <nemesis/disc/cdrom_sector_integrity.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <span>
#include <string>

namespace {
void finalize_mode1(std::array<std::uint8_t, 2352U>& raw) {
    const auto edc = nemesis::disc::detail::edc(
        std::span<const std::uint8_t>(raw).first(2064U));
    for (unsigned i = 0U; i < 4U; ++i)
        raw[2064U + i] = static_cast<std::uint8_t>(edc >> (i * 8U));
    std::array<std::uint8_t, 2340U> source{};
    std::copy_n(raw.begin() + 12, source.size(), source.begin());
    std::array<std::uint8_t, 172U> p{};
    nemesis::disc::detail::ecc_compute(source, 86U, 24U, 2U, 86U, p);
    std::copy(p.begin(), p.end(), raw.begin() + 2076);
    std::copy_n(raw.begin() + 12, source.size(), source.begin());
    std::array<std::uint8_t, 104U> q{};
    nemesis::disc::detail::ecc_compute(source, 52U, 43U, 86U, 88U, q);
    std::copy(q.begin(), q.end(), raw.begin() + 2248);
}
} // namespace

auto test_disc_image() -> bool {
    using nemesis::disc::DiscImage;
    using nemesis::disc::DiscImageError;

    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
        ("nemesis-disc-test-" + unique);
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) return false;

    const auto cleanup = [&root]() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    };

    const auto bin_path = root / "tiny.bin";
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) { cleanup(); return false; }
        for (unsigned sector = 0; sector < 4U; ++sector) {
            for (unsigned byte = 0; byte < 2048U; ++byte) {
                const auto value = static_cast<char>((sector * 17U + byte) & 0xFFU);
                bin.put(value);
            }
        }
    }
    const auto cue_path = root / "tiny.cue";
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
    }

    auto opened = DiscImage::open(cue_path);
    if (!opened || opened.image.sector_size(1U) != 2048U) {
        cleanup();
        return false;
    }

    std::array<std::byte, 2048> sector{};
    if (opened.image.read_sector(1U, 2, sector) != DiscImageError::none ||
        sector[0] != std::byte{34U} || sector[1] != std::byte{35U}) {
        cleanup();
        return false;
    }
    if (opened.image.read_sector(1U, -1, sector) !=
            DiscImageError::sector_out_of_range ||
        opened.image.read_sector(1U, 0, std::span<std::byte>(sector).first(2047U)) !=
            DiscImageError::buffer_size_mismatch ||
        opened.image.read_sector(2U, 0, sector) != DiscImageError::track_not_found ||
        opened.image.read_sector(1U, 4, sector) != DiscImageError::sector_out_of_range) {
        cleanup();
        return false;
    }

    // Two tracks sharing one BIN: INDEX 00 belongs to track 02 and
    // terminates track 01; INDEX 01 starts track 02 one sector later.
    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
               "TRACK 02 MODE1/2048\nINDEX 00 00:00:02\n"
               "INDEX 01 00:00:03\n";
    }
    opened = DiscImage::open(cue_path);
    if (!opened || opened.image.track_info(1U) == nullptr ||
        opened.image.track_info(2U) == nullptr ||
        opened.image.track_info(1U)->end_lba != 152U ||
        opened.image.track_info(2U)->index00_lba != 152U ||
        opened.image.track_info(2U)->index01_lba != 153U ||
        opened.image.read_disc_sector(152U, sector) != DiscImageError::none ||
        sector[0] != std::byte{34U} ||
        opened.image.read_disc_sector(153U, sector) != DiscImageError::none ||
        sector[0] != std::byte{51U}) {
        cleanup();
        return false;
    }

    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 00 00:00:00\n"
               "INDEX 01 00:00:01\n";
    }
    opened = DiscImage::open(cue_path);
    if (!opened || opened.image.read_sector(1U, -1, sector) !=
            DiscImageError::none || sector[0] != std::byte{0U}) {
        cleanup();
        return false;
    }

    // Build a two-file, mixed-mode TOC with a synthetic virtual pregap.
    const auto second_bin_path = root / "second.bin";
    {
        std::ofstream bin(second_bin_path, std::ios::binary);
        if (!bin) { cleanup(); return false; }
        for (unsigned sector_index = 0U; sector_index < 3U; ++sector_index) {
            std::array<unsigned char, 2352U> raw{};
            for (std::size_t i = 1U; i < 11U; ++i) raw[i] = 0xFFU;
            raw[15] = 1U;
            std::fill(raw.begin() + 16, raw.begin() + 2064, 0x5AU);
            finalize_mode1(raw);
            bin.write(reinterpret_cast<const char*>(raw.data()),
                      static_cast<std::streamsize>(raw.size()));
        }
    }
    // Reusing a BIN after another FILE declaration must not extend the
    // earlier track to the end of that BIN.
    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
               "FILE \"second.bin\" BINARY\n"
               "TRACK 02 MODE1/2352\nINDEX 01 00:00:00\n"
               "FILE \"./tiny.bin\" BINARY\n"
               "TRACK 03 MODE1/2048\nINDEX 01 00:00:02\n";
    }
    opened = DiscImage::open(cue_path);
    if (!opened || opened.image.cue_sheet().files.size() != 2U ||
        opened.image.cue_sheet().files[0].name != "tiny.bin" ||
        opened.image.cue_sheet().tracks[0].file_index !=
            opened.image.cue_sheet().tracks[2].file_index ||
        opened.image.track_info(1U) == nullptr ||
        opened.image.track_info(2U) == nullptr ||
        opened.image.track_info(3U) == nullptr ||
        opened.image.track_info(1U)->end_lba != 152U ||
        opened.image.track_info(2U)->index01_lba != 152U ||
        opened.image.track_info(2U)->end_lba != 155U ||
        opened.image.track_info(3U)->index01_lba != 155U ||
        opened.image.track_info(3U)->end_lba != 157U ||
        opened.image.track_at_lba(152U) == nullptr ||
        opened.image.track_at_lba(152U)->number != 2U ||
        opened.image.read_sector(1U, 2, sector) !=
            DiscImageError::sector_out_of_range ||
        opened.image.read_disc_sector(155U, sector) != DiscImageError::none ||
        sector[0] != std::byte{34U})
    {
        cleanup();
        return false;
    }

    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n"
               "FILE \"second.bin\" BINARY\n"
               "TRACK 02 MODE1/2352\nPREGAP 00:00:02\n"
               "INDEX 01 00:00:00\n";
    }
    opened = DiscImage::open(cue_path);
    if (!opened) { cleanup(); return false; }
    const auto* first_info = opened.image.track_info(1U);
    const auto* second_info = opened.image.track_info(2U);
    if (first_info == nullptr || second_info == nullptr ||
        first_info->index01_lba != 150U || first_info->end_lba != 154U ||
        second_info->index01_lba != 156U || second_info->end_lba != 159U ||
        second_info->virtual_pregap_frames != 2U ||
        opened.image.track_at_lba(154U) != nullptr ||
        opened.image.track_at_lba(155U) != nullptr ||
        opened.image.track_at_lba(156U) == nullptr ||
        opened.image.read_disc_sector(154U, std::span<std::byte>(sector)) !=
            DiscImageError::sector_out_of_range) {
        cleanup();
        return false;
    }
    std::array<std::byte, 2352U> raw_sector{};
    if (opened.image.read_disc_sector(156U, raw_sector) != DiscImageError::none ||
        raw_sector[15] != std::byte{1U} || raw_sector[16] != std::byte{0x5AU}) {
        cleanup();
        return false;
    }
    nemesis::disc::DiscImageTrackSource toc_source(opened.image);
    std::uint8_t first_track = 0U;
    std::uint8_t last_track = 0U;
    std::uint32_t track_two_lba = 0U;
    std::uint32_t lead_out_lba = 0U;
    std::array<std::uint8_t, 2048U> user_data{};
    if (!toc_source.get_track_range(first_track, last_track) ||
        first_track != 1U || last_track != 2U ||
        !toc_source.get_track_start_lba(2U, track_two_lba) ||
        track_two_lba != 156U ||
        !toc_source.get_lead_out_lba(lead_out_lba) || lead_out_lba != 159U ||
        !toc_source.read_user_data_sector(156U, user_data) ||
        user_data.front() != 0x5AU || user_data.back() != 0x5AU ||
        toc_source.read_user_data_sector(154U, user_data)) {
        cleanup();
        return false;
    }

    const auto misaligned_bin_path = root / "misaligned.bin";
    {
        std::ofstream bin(misaligned_bin_path, std::ios::binary);
        if (!bin) { cleanup(); return false; }
        std::array<char, 2049U> bytes{};
        bin.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"misaligned.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
    }
    opened = DiscImage::open(cue_path);
    if (opened.error != DiscImageError::invalid_image_size) {
        cleanup();
        return false;
    }
    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:04\n";
    }
    opened = DiscImage::open(cue_path);
    if (opened.error != DiscImageError::index_out_of_range) {
        cleanup();
        return false;
    }

    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"tiny.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
    }
    opened = DiscImage::open(cue_path);
    if (!opened) {
        cleanup();
        return false;
    }
    {
        std::ofstream bin(bin_path, std::ios::binary | std::ios::trunc);
        if (!bin) { cleanup(); return false; }
        std::array<char, 17U> partial{};
        partial.fill(static_cast<char>(0x7BU));
        bin.write(partial.data(), static_cast<std::streamsize>(partial.size()));
    }
    sector.fill(std::byte{0xA5U});
    if (opened.image.read_sector(1U, 0, sector) !=
            DiscImageError::sector_read_failed ||
        sector.front() != std::byte{0xA5U} ||
        sector.back() != std::byte{0xA5U}) {
        cleanup();
        return false;
    }

    {
        std::ofstream cue(cue_path, std::ios::binary | std::ios::trunc);
        if (!cue) { cleanup(); return false; }
        cue << "FILE \"missing.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
    }
    opened = DiscImage::open(cue_path);
    const bool missing_file = opened.error == DiscImageError::referenced_file_missing;
    cleanup();
    return missing_file;
}
