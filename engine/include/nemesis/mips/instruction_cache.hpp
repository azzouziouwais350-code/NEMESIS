#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// PlayStation R3000A 4 KiB direct-mapped instruction cache.
// Physical tags make KUSEG and KSEG0 aliases share entries. KSEG1 bypasses
// the cache. Refill timing is deliberately provisional until bus timing is
// calibrated against hardware measurements.
class InstructionCache final {
public:
    static constexpr std::size_t capacity_bytes = 4U * 1024U;
    static constexpr std::size_t line_bytes = 16U;
    static constexpr std::size_t words_per_line = line_bytes / sizeof(std::uint32_t);
    static constexpr std::size_t line_count = capacity_bytes / line_bytes;
    static constexpr std::uint32_t miss_cycles = 4U;

    InstructionCache() = default;

    auto reset() noexcept -> void {
        for (auto& line : lines_) line.valid_words = 0U;
    }

    auto invalidate(std::uint32_t address) noexcept -> void {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical)) return;
        lines_[index(physical)].valid_words = 0U;
    }

    auto invalidate_all() noexcept -> void { reset(); }

    // COP0 Status.IsC + BCC.IS1 route data accesses into I-cache storage.
    [[nodiscard]] auto isolated_read(
        std::uint32_t address, bool tag_mode, std::uint32_t& value) const noexcept
        -> bool {
        const auto& line = lines_[isolated_index(address)];
        if (tag_mode) {
            std::uint32_t physical = 0U;
            if (!to_physical(address, physical)) return false;
            const auto match = (line.tag & 0xFFFFF000U) == (physical & 0xFFFFF000U);
            const auto code = line.words[isolated_word_index(address)] & 0xFFFFFFE0U;
            value = code | static_cast<std::uint32_t>(line.valid_words & 0x0FU) |
                (match ? (1U << 4U) : 0U);
        } else {
            value = line.words[isolated_word_index(address)];
        }
        return true;
    }

    auto isolated_write(
        std::uint32_t address, bool tag_mode, std::uint32_t value) noexcept -> bool {
        auto& line = lines_[isolated_index(address)];
        if (tag_mode) {
            std::uint32_t physical = 0U;
            if (!to_physical(address, physical)) return false;
            line.tag = (physical & 0xFFFFF000U) | (value & 0x0FU);
            line.valid_words = static_cast<std::uint8_t>(value & 0x0FU);
        } else {
            line.words[isolated_word_index(address)] = value;
        }
        return true;
    }

    template <typename Reader>
    [[nodiscard]] auto fetch(
        std::uint32_t address,
        Reader&& reader,
        std::uint32_t& instruction,
        std::uint32_t& elapsed_cycles,
        std::size_t refill_words = words_per_line,
        bool cache_enabled = true) noexcept -> bool {
        std::uint32_t physical = 0U;
        if (!to_physical(address, physical) || (address & 3U) != 0U) return false;

        // KSEG1 is the uncached mirror. IS1=0 also bypasses the I-cache.
        if (is_uncached(address) || !cache_enabled) {
            elapsed_cycles = 1U;
            return reader(physical, instruction);
        }

        auto& line = lines_[index(physical)];
        const auto line_address =
            physical & ~static_cast<std::uint32_t>(line_bytes - 1U);
        const auto word_index =
            static_cast<std::size_t>((physical & (line_bytes - 1U)) / 4U);
        const auto word_bit = static_cast<std::uint8_t>(1U << word_index);

        if (line.tag == line_address && (line.valid_words & word_bit) != 0U) {
            instruction = line.words[word_index];
            elapsed_cycles = 1U;
            return true;
        }

        if (line.tag != line_address) {
            line.tag = line_address;
            line.valid_words = 0U;
        }

        // Refill begins at the requested word and continues to the end of
        // this line. Previously valid words in the same line are retained.
        const auto remaining_words = words_per_line - word_index;
        const auto requested_words = refill_words == 0U ? 1U : refill_words;
        // IBLKSZ limits only a refill beginning at word zero. A miss at
        // words 1-3 always fills through the end of the cache line.
        const auto refill_limit = word_index == 0U
            ? requested_words : remaining_words;
        const auto refill_count = refill_limit < remaining_words
            ? refill_limit : remaining_words;
        const auto refill_end = word_index + refill_count;
        for (std::size_t i = word_index; i < refill_end; ++i) {
            const auto word_address =
                line_address + static_cast<std::uint32_t>(i * sizeof(std::uint32_t));
            std::uint32_t fetched = 0U;
            if (!reader(word_address, fetched)) return false;
            line.words[i] = fetched;
            line.valid_words = static_cast<std::uint8_t>(
                line.valid_words | static_cast<std::uint8_t>(1U << i));
        }

        instruction = line.words[word_index];
        elapsed_cycles = miss_cycles;
        return true;
    }

private:
    struct Line final {
        std::array<std::uint32_t, words_per_line> words{};
        std::uint32_t tag{};
        std::uint8_t valid_words{};
    };

    [[nodiscard]] static constexpr auto is_uncached(std::uint32_t address) noexcept
        -> bool {
        return address >= 0xA0000000U && address <= 0xBFFFFFFFU;
    }

    [[nodiscard]] static constexpr auto to_physical(
        std::uint32_t address, std::uint32_t& physical) noexcept -> bool {
        if (address <= 0x7FFFFFFFU) {
            physical = address;
            return true;
        }
        if (address >= 0x80000000U && address <= 0xBFFFFFFFU) {
            physical = address & 0x1FFFFFFFU;
            return true;
        }
        return false;
    }

    [[nodiscard]] static constexpr auto index(std::uint32_t physical) noexcept
        -> std::size_t {
        return static_cast<std::size_t>((physical >> 4U) & (line_count - 1U));
    }

    [[nodiscard]] static constexpr auto isolated_index(std::uint32_t address) noexcept
        -> std::size_t {
        return static_cast<std::size_t>((address >> 4U) & (line_count - 1U));
    }

    [[nodiscard]] static constexpr auto isolated_word_index(
        std::uint32_t address) noexcept -> std::size_t {
        return static_cast<std::size_t>((address >> 2U) & 3U);
    }

    std::array<Line, line_count> lines_{};
};

} // namespace nemesis::mips
