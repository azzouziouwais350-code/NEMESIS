#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// 4 KiB direct-mapped R3000A instruction cache with 16-byte lines.
// The caller supplies the physical memory reader and applies the returned
// miss cost to the system clock. This component deliberately does not decide
// cache-isolation or bus-arbitration policy.
class InstructionCache final {
public:
    static constexpr std::size_t capacity_bytes = 4U * 1024U;
    static constexpr std::size_t line_bytes = 16U;
    static constexpr std::size_t words_per_line = line_bytes / sizeof(std::uint32_t);
    static constexpr std::size_t line_count = capacity_bytes / line_bytes;
    static constexpr std::uint32_t miss_cycles = 4U;

    InstructionCache() = default;

    auto reset() noexcept -> void {
        for (auto& line : lines_) line.valid = false;
    }

    auto invalidate(std::uint32_t address) noexcept -> void {
        lines_[index(address)].valid = false;
    }

    auto invalidate_all() noexcept -> void { reset(); }

    template <typename Reader>
    [[nodiscard]] auto fetch(
        std::uint32_t address,
        Reader&& reader,
        std::uint32_t& instruction,
        std::uint32_t& elapsed_cycles) noexcept -> bool {
        if ((address & 3U) != 0U) return false;

        auto& line = lines_[index(address)];
        const auto line_address = address & ~static_cast<std::uint32_t>(line_bytes - 1U);
        const auto word_index = static_cast<std::size_t>((address & (line_bytes - 1U)) / 4U);
        if (line.valid && line.tag == line_address) {
            instruction = line.words[word_index];
            elapsed_cycles = 1U;
            return true;
        }

        std::array<std::uint32_t, words_per_line> fetched{};
        for (std::size_t i = 0; i < words_per_line; ++i) {
            const auto word_address = line_address + static_cast<std::uint32_t>(i * 4U);
            if (!reader(word_address, fetched[i])) return false;
        }

        line.words = fetched;
        line.tag = line_address;
        line.valid = true;
        instruction = line.words[word_index];
        elapsed_cycles = miss_cycles;
        return true;
    }

private:
    struct Line final {
        std::array<std::uint32_t, words_per_line> words{};
        std::uint32_t tag{};
        bool valid{};
    };

    [[nodiscard]] static constexpr auto index(std::uint32_t address) noexcept
        -> std::size_t {
        return static_cast<std::size_t>((address >> 4U) & (line_count - 1U));
    }

    std::array<Line, line_count> lines_{};
};

} // namespace nemesis::mips
