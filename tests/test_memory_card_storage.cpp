#include <nemesis/mips/memory_card_storage.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>

auto test_memory_card_storage() -> bool {
    using nemesis::mips::MemoryCardStorageStatus;
    using nemesis::mips::PsxMemoryCard;
    using nemesis::mips::PsxMemoryCardStorage;
    using nemesis::mips::PsxMemoryCardSaveSession;

    const auto directory = std::filesystem::temp_directory_path() /
        "nemesis_memory_card_storage_test";
    const auto path = directory / "card.mcd";
    const auto short_path = directory / "short.mcd";
    const auto long_path = directory / "long.mcd";
    const auto session_path = directory / "session.mcd";
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    error.clear();
    if (!std::filesystem::create_directories(directory, error) || error)
        return false;

    PsxMemoryCard card{};
    if (PsxMemoryCardStorage::load(path, card) !=
        MemoryCardStorageStatus::not_found)
        return false;

    std::array<std::uint8_t, PsxMemoryCard::sector_size> sector{};
    sector.fill(0xA6U);
    if (!card.write_sector(17U, sector) ||
        PsxMemoryCardStorage::save(path, card) != MemoryCardStorageStatus::success)
        return false;

    std::error_code size_error;
    if (std::filesystem::file_size(path, size_error) != PsxMemoryCard::image_size ||
        size_error)
        return false;

    PsxMemoryCard loaded{};
    if (PsxMemoryCardStorage::load(path, loaded) !=
        MemoryCardStorageStatus::success ||
        !std::equal(card.image().begin(), card.image().end(), loaded.image().begin()))
        return false;

    {
        std::ofstream output(short_path, std::ios::binary);
        output.put('x');
    }
    {
        std::ofstream output(long_path, std::ios::binary);
        std::array<char, PsxMemoryCard::image_size + 1U> bytes{};
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    if (PsxMemoryCardStorage::load(short_path, loaded) !=
            MemoryCardStorageStatus::invalid_size ||
        PsxMemoryCardStorage::load(long_path, loaded) !=
            MemoryCardStorageStatus::invalid_size)
        return false;

    PsxMemoryCardSaveSession session{session_path};
    PsxMemoryCard session_card{};
    if (session.load(session_card) != MemoryCardStorageStatus::not_found ||
        session.flush_if_dirty(session_card) != MemoryCardStorageStatus::success ||
        session.flush_if_dirty(session_card) != MemoryCardStorageStatus::success)
        return false;

    sector.fill(0x3CU);
    if (!session_card.write_sector(23U, sector) ||
        session.flush_if_dirty(session_card) != MemoryCardStorageStatus::success)
        return false;

    PsxMemoryCard session_reload{};
    if (PsxMemoryCardStorage::load(session_path, session_reload) !=
            MemoryCardStorageStatus::success ||
        !std::equal(session_card.image().begin(), session_card.image().end(),
            session_reload.image().begin()))
        return false;

    std::filesystem::remove_all(directory, error);
    return !error;
}
