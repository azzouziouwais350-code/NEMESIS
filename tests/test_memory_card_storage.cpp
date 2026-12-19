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
    using nemesis::mips::PsxMultitapMemoryCardSaveSessions;

    const auto directory = std::filesystem::temp_directory_path() /
        "nemesis_memory_card_storage_test";
    const auto path = directory / "card.mcd";
    const auto short_path = directory / "short.mcd";
    const auto long_path = directory / "long.mcd";
    const auto session_path = directory / "session.mcd";
    const std::array<std::filesystem::path, 4U> multitap_paths{
        directory / "slot-a.mcd", directory / "slot-b.mcd",
        directory / "slot-c.mcd", directory / "slot-d.mcd"};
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

    // Replacing an existing image must expose the complete newer image.
    sector.fill(0x5BU);
    if (!card.write_sector(18U, sector) ||
        PsxMemoryCardStorage::save(path, card) !=
            MemoryCardStorageStatus::success ||
        PsxMemoryCardStorage::load(path, loaded) !=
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

    // A failed replacement must preserve the existing destination and clean
    // up its temporary sibling.
    const auto blocked_path = directory / "blocked.mcd";
    if (!std::filesystem::create_directory(blocked_path, error) || error)
        return false;
    if (PsxMemoryCardStorage::save(blocked_path, card) !=
            MemoryCardStorageStatus::io_error ||
        !std::filesystem::is_directory(blocked_path))
        return false;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().filename().string().find(
                "blocked.mcd.nemesis-tmp-") == 0U)
            return false;
    }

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

    // Four multitap sockets retain independent files and dirty generations.
    std::array<PsxMemoryCard, 4U> multitap_cards{};
    std::array<PsxMemoryCard*, 4U> multitap_ptrs{
        &multitap_cards[0], &multitap_cards[1],
        &multitap_cards[2], &multitap_cards[3]};
    PsxMultitapMemoryCardSaveSessions multitap_sessions{multitap_paths};
    const auto initial_load = multitap_sessions.load_all(multitap_ptrs);
    for (const auto status : initial_load)
        if (status != MemoryCardStorageStatus::not_found) return false;

    for (std::size_t slot = 0U; slot < multitap_cards.size(); ++slot) {
        sector.fill(static_cast<std::uint8_t>(0x40U + slot));
        if (!multitap_cards[slot].write_sector(
                static_cast<std::uint16_t>(slot + 30U), sector)) return false;
    }
    const auto saved = multitap_sessions.flush_all(multitap_ptrs);
    for (const auto status : saved)
        if (status != MemoryCardStorageStatus::success) return false;

    std::array<PsxMemoryCard, 4U> restored_cards{};
    std::array<PsxMemoryCard*, 4U> restored_ptrs{
        &restored_cards[0], &restored_cards[1],
        &restored_cards[2], &restored_cards[3]};
    PsxMultitapMemoryCardSaveSessions restored_sessions{multitap_paths};
    const auto restored = restored_sessions.load_all(restored_ptrs);
    for (std::size_t slot = 0U; slot < restored.size(); ++slot) {
        if (restored[slot] != MemoryCardStorageStatus::success ||
            !std::equal(multitap_cards[slot].image().begin(),
                multitap_cards[slot].image().end(),
                restored_cards[slot].image().begin())) return false;
    }
    const std::array<PsxMemoryCard*, 4U> one_missing{
        &restored_cards[0], nullptr, &restored_cards[2], &restored_cards[3]};
    if (restored_sessions.flush_all(one_missing)[1] !=
        MemoryCardStorageStatus::invalid_slot) return false;


    std::filesystem::remove_all(directory, error);
    return !error;
}
