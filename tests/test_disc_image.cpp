#include <nemesis/disc/disc_image.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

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
