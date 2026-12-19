#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>\n#include <utility>

#include <nemesis/mips/sio0_controller.hpp>

namespace nemesis::mips {

enum class MemoryCardStorageStatus : std::uint8_t {
    success,
    not_found,
    invalid_size,
    io_error
};

class PsxMemoryCardStorage final {
public:
    [[nodiscard]] static auto load(
        const std::filesystem::path& path, PsxMemoryCard& card)
        -> MemoryCardStorageStatus {
        std::error_code error;
        const bool exists = std::filesystem::exists(path, error);
        if (error) return MemoryCardStorageStatus::io_error;
        if (!exists) return MemoryCardStorageStatus::not_found;

        const auto size = std::filesystem::file_size(path, error);
        if (error) return MemoryCardStorageStatus::io_error;
        if (size != PsxMemoryCard::image_size)
            return MemoryCardStorageStatus::invalid_size;

        std::ifstream input(path, std::ios::binary);
        if (!input) return MemoryCardStorageStatus::io_error;

        std::array<std::uint8_t, PsxMemoryCard::image_size> image{};
        input.read(reinterpret_cast<char*>(image.data()),
            static_cast<std::streamsize>(image.size()));
        if (!input || input.peek() != std::char_traits<char>::eof())
            return MemoryCardStorageStatus::io_error;

        return card.load_image(image)
            ? MemoryCardStorageStatus::success
            : MemoryCardStorageStatus::invalid_size;
    }

    [[nodiscard]] static auto save(
        const std::filesystem::path& path, const PsxMemoryCard& card)
        -> MemoryCardStorageStatus {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) return MemoryCardStorageStatus::io_error;

        const auto image = card.image();
        output.write(reinterpret_cast<const char*>(image.data()),
            static_cast<std::streamsize>(image.size()));
        output.flush();
        if (!output) return MemoryCardStorageStatus::io_error;
        output.close();
        return output ? MemoryCardStorageStatus::success
                      : MemoryCardStorageStatus::io_error;
    }
};

} // namespace nemesis::mips
