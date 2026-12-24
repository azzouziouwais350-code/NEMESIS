#pragma once

#include <cstdint>
#include <optional>

namespace nemesis::mips {

// Source-specific published W-buffer transfer figures. These profiles are
// diagnostic/policy data only; they are not selected by the interpreter.
enum class CpuWriteFlushTimingProfileId : std::uint8_t {
    sony_1996_consecutive_writes,
    sony_1998_same_1k_page
};

// Returns the published cumulative transfer cost for a run of one to four
// words. A zero-length or oversized run is invalid. The two profiles preserve
// their original source conditions and must not be blended.
[[nodiscard]] constexpr auto cpu_write_flush_cumulative_cycles(
    CpuWriteFlushTimingProfileId profile, std::uint8_t word_count) noexcept
    -> std::optional<std::uint8_t> {
    if (word_count == 0U || word_count > 4U) return std::nullopt;

    switch (profile) {
    case CpuWriteFlushTimingProfileId::sony_1996_consecutive_writes: {
        constexpr std::uint8_t costs[] = {4U, 5U, 6U, 7U};
        return costs[word_count - 1U];
    }
    case CpuWriteFlushTimingProfileId::sony_1998_same_1k_page: {
        constexpr std::uint8_t costs[] = {4U, 6U, 8U, 10U};
        return costs[word_count - 1U];
    }
    }
    return std::nullopt;
}

// Returns the marginal cost of the one-based word position in a run. This is
// derived from the source-specific cumulative table, not a universal timing
// rule. Position one is the first word in that run.
[[nodiscard]] constexpr auto cpu_write_flush_incremental_cycles(
    CpuWriteFlushTimingProfileId profile, std::uint8_t word_position) noexcept
    -> std::optional<std::uint8_t> {
    const auto current =
        cpu_write_flush_cumulative_cycles(profile, word_position);
    if (!current) return std::nullopt;
    if (word_position == 1U) return current;

    const auto previous =
        cpu_write_flush_cumulative_cycles(profile,
            static_cast<std::uint8_t>(word_position - 1U));
    if (!previous || *current < *previous) return std::nullopt;
    return static_cast<std::uint8_t>(*current - *previous);
}

// Sony describes a 1 KiB RAM page for W-buffer timing. The caller must pass a
// canonical physical RAM address; alias canonicalization belongs to the bus.
[[nodiscard]] constexpr auto cpu_write_ram_page_index(
    std::uint32_t canonical_physical_address) noexcept -> std::uint32_t {
    return canonical_physical_address >> 10U;
}

} // namespace nemesis::mips
