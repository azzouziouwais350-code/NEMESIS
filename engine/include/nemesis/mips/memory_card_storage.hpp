#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif
#include <utility>

#include <nemesis/mips/sio0_controller.hpp>

namespace nemesis::mips {

enum class MemoryCardStorageStatus : std::uint8_t {
    success,
    not_found,
    invalid_size,
    io_error,
    invalid_slot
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
        // Write beside the destination, then replace it only after the full
        // image has been flushed and the stream has closed successfully.
        static std::atomic<std::uint64_t> sequence{0U};
        auto temporary_path = path;
        const auto nonce = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        temporary_path += ".nemesis-tmp-" +
            std::to_string(nonce) + "-" +
            std::to_string(sequence.fetch_add(1U, std::memory_order_relaxed));

        const auto cleanup = [&temporary_path]() {
            std::error_code ignored;
            std::filesystem::remove(temporary_path, ignored);
        };

        {
            std::ofstream output(temporary_path,
                std::ios::binary | std::ios::trunc);
            if (!output) return MemoryCardStorageStatus::io_error;

            const auto image = card.image();
            output.write(reinterpret_cast<const char*>(image.data()),
                static_cast<std::streamsize>(image.size()));
            output.flush();
            if (!output) {
                output.close();
                cleanup();
                return MemoryCardStorageStatus::io_error;
            }
            output.close();
            if (!output) {
                cleanup();
                return MemoryCardStorageStatus::io_error;
            }
        }

#if defined(_WIN32)
        if (!::MoveFileExW(temporary_path.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            cleanup();
            return MemoryCardStorageStatus::io_error;
        }
#else
        std::error_code rename_error;
        std::filesystem::rename(temporary_path, path, rename_error);
        if (rename_error) {
            cleanup();
            return MemoryCardStorageStatus::io_error;
        }
#endif
        return MemoryCardStorageStatus::success;
    }
};

class PsxMemoryCardSaveSession final {
public:
    explicit PsxMemoryCardSaveSession(std::filesystem::path path)
        : path_(std::move(path)) {}

    [[nodiscard]] auto load(PsxMemoryCard& card) -> MemoryCardStorageStatus {
        const auto result = PsxMemoryCardStorage::load(path_, card);
        if (result == MemoryCardStorageStatus::success) {
            persisted_generation_ = card.generation();
            has_persisted_generation_ = true;
        } else {
            has_persisted_generation_ = false;
        }
        return result;
    }

    // Call at a safe frontend/emulation boundary. A successful card write
    // changes the generation; unchanged images are not rewritten.
    [[nodiscard]] auto flush_if_dirty(const PsxMemoryCard& card)
        -> MemoryCardStorageStatus {
        if (has_persisted_generation_ &&
            persisted_generation_ == card.generation())
            return MemoryCardStorageStatus::success;

        const auto result = PsxMemoryCardStorage::save(path_, card);
        if (result == MemoryCardStorageStatus::success) {
            persisted_generation_ = card.generation();
            has_persisted_generation_ = true;
        }
        return result;
    }

private:
    std::filesystem::path path_;
    std::uint64_t persisted_generation_{};
    bool has_persisted_generation_{};
};


// Owns four independent save sessions for the four multitap card sockets.
// The frontend supplies the card instances owned by SIO0; this helper does not
// impose filenames or create parent directories.
class PsxMultitapMemoryCardSaveSessions final {
public:
    explicit PsxMultitapMemoryCardSaveSessions(
        std::array<std::filesystem::path, 4U> paths)
        : sessions_{
            PsxMemoryCardSaveSession{std::move(paths[0])},
            PsxMemoryCardSaveSession{std::move(paths[1])},
            PsxMemoryCardSaveSession{std::move(paths[2])},
            PsxMemoryCardSaveSession{std::move(paths[3])}} {}

    [[nodiscard]] auto load_all(
        const std::array<PsxMemoryCard*, 4U>& cards) ->
        std::array<MemoryCardStorageStatus, 4U> {
        std::array<MemoryCardStorageStatus, 4U> results{};
        for (std::size_t i = 0U; i < cards.size(); ++i) {
            results[i] = cards[i] == nullptr
                ? MemoryCardStorageStatus::invalid_slot
                : sessions_[i].load(*cards[i]);
        }
        return results;
    }

    [[nodiscard]] auto flush_all(
        const std::array<PsxMemoryCard*, 4U>& cards) ->
        std::array<MemoryCardStorageStatus, 4U> {
        std::array<MemoryCardStorageStatus, 4U> results{};
        for (std::size_t i = 0U; i < cards.size(); ++i) {
            results[i] = cards[i] == nullptr
                ? MemoryCardStorageStatus::invalid_slot
                : sessions_[i].flush_if_dirty(*cards[i]);
        }
        return results;
    }

private:
    std::array<PsxMemoryCardSaveSession, 4U> sessions_;
};

} // namespace nemesis::mips
