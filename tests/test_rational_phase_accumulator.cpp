#include <nemesis/mips/rational_phase_accumulator.hpp>

#include <array>
#include <cstddef>
#include <initializer_list>

#include <cstdint>
#include <limits>

auto test_rational_phase_accumulator() -> bool {
    using nemesis::mips::RationalPhaseAccumulator;
    const auto fail = [](int) noexcept { return false; };

    // 3406.1 input units per event, represented exactly as 34061/10.
    RationalPhaseAccumulator batched{34061U, 10U};
    std::uint64_t edges = 99U;
    if (!batched.advance(34061U, edges) || edges != 10U ||
        batched.phase_numerator() != 0U)
        return fail(__LINE__);

    RationalPhaseAccumulator chunked{34061U, 10U};
    std::uint64_t chunk_total = 0U;
    constexpr std::uint64_t chunks[] = {
        1U, 3405U, 17U, 8000U, 12000U, 10638U
    };
    for (const auto chunk : chunks) {
        std::uint64_t chunk_edges = 0U;
        if (!chunked.advance(chunk, chunk_edges) ||
            chunk_edges > std::numeric_limits<std::uint64_t>::max() -
                chunk_total)
            return fail(__LINE__);
        chunk_total += chunk_edges;
    }
    if (chunk_total != 10U || chunked.phase_numerator() !=
            batched.phase_numerator())
        return fail(__LINE__);

    // An explicit initial phase can cause an edge before one full period.
    RationalPhaseAccumulator phased{100U, 1U, 75U};
    if (!phased.advance(25U, edges) || edges != 1U ||
        phased.phase_numerator() != 0U ||
        !phased.reset(50U) || phased.phase_numerator() != 50U)
        return fail(__LINE__);

    // Invalid configuration and arithmetic overflow are failure-atomic.
    RationalPhaseAccumulator invalid{0U, 1U};
    edges = 7U;
    if (invalid.valid() || invalid.advance(1U, edges) || edges != 7U ||
        invalid.reset())
        return fail(__LINE__);

    RationalPhaseAccumulator overflow{
        std::numeric_limits<std::uint64_t>::max(), 2U};
    edges = 11U;
    if (!overflow.valid() || overflow.advance(
            std::numeric_limits<std::uint64_t>::max(), edges) ||
        edges != 11U || overflow.phase_numerator() != 0U)
        return fail(__LINE__);

    // Exact rational edge positions are preserved, including half-tick edges.
    using nemesis::mips::RationalRasterEdge;
    using nemesis::mips::RationalRasterEventSource;
    RationalRasterEventSource raster_batch{5U, 2U};
    std::array<RationalRasterEdge, 4U> batch_edges{};
    std::size_t batch_count = 0U;
    if (!raster_batch.advance_ticks(10U,
            [&](RationalRasterEdge edge) noexcept {
                if (batch_count < batch_edges.size())
                    batch_edges[batch_count] = edge;
                ++batch_count;
            }) || batch_count != 4U ||
        batch_edges[0].tick != 2U ||
        batch_edges[0].fractional_numerator != 1U ||
        batch_edges[0].denominator != 2U ||
        batch_edges[1].tick != 5U ||
        batch_edges[1].fractional_numerator != 0U ||
        batch_edges[2].tick != 7U ||
        batch_edges[2].fractional_numerator != 1U ||
        batch_edges[3].tick != 10U ||
        batch_edges[3].fractional_numerator != 0U ||
        raster_batch.now_tick() != 10U ||
        raster_batch.phase_numerator() != 0U)
        return fail(__LINE__);

    RationalRasterEventSource raster_split{5U, 2U};
    std::array<RationalRasterEdge, 4U> split_edges{};
    std::size_t split_count = 0U;
    for (const auto chunk : {1U, 2U, 3U, 4U}) {
        if (!raster_split.advance_ticks(chunk,
                [&](RationalRasterEdge edge) noexcept {
                    if (split_count < split_edges.size())
                        split_edges[split_count] = edge;
                    ++split_count;
                }))
            return fail(__LINE__);
    }
    if (split_count != batch_count ||
        raster_split.now_tick() != raster_batch.now_tick() ||
        raster_split.phase_numerator() != raster_batch.phase_numerator())
        return fail(__LINE__);
    for (std::size_t index = 0U; index < batch_edges.size(); ++index) {
        if (split_edges[index].tick != batch_edges[index].tick ||
            split_edges[index].fractional_numerator !=
                batch_edges[index].fractional_numerator ||
            split_edges[index].denominator != batch_edges[index].denominator)
            return fail(__LINE__);
    }

    // Initial phase and nonzero timeline origin are explicit and resettable.
    RationalRasterEventSource raster_phased{5U, 2U, 3U, 40U};
    std::size_t phased_count = 0U;
    if (!raster_phased.advance_ticks(1U,
            [&](RationalRasterEdge edge) noexcept {
                ++phased_count;
                if (edge.tick != 41U || edge.fractional_numerator != 0U ||
                    edge.denominator != 2U)
                    phased_count = 99U;
            }) || phased_count != 1U ||
        !raster_phased.reset(0U, 100U) ||
        raster_phased.now_tick() != 100U ||
        raster_phased.phase_numerator() != 0U)
        return fail(__LINE__);

    // Invalid intervals and timestamp overflow do not invoke callbacks.
    RationalRasterEventSource raster_overflow{
        5U, 2U, 0U, std::numeric_limits<std::uint64_t>::max()};
    std::size_t overflow_callbacks = 0U;
    if (raster_overflow.advance_ticks(1U,
            [&](RationalRasterEdge) noexcept { ++overflow_callbacks; }) ||
        overflow_callbacks != 0U ||
        raster_overflow.now_tick() !=
            std::numeric_limits<std::uint64_t>::max() ||
        raster_overflow.phase_numerator() != 0U)
        return fail(__LINE__);

    // Periods shorter than one master tick can produce multiple ordered
    // events inside the same integer tick. Preserve each rational position,
    // including an event exactly on the interval's right boundary.
    RationalRasterEventSource sub_tick_batch{2U, 5U};
    std::array<RationalRasterEdge, 5U> sub_tick_edges{};
    std::size_t sub_tick_count = 0U;
    if (!sub_tick_batch.advance_ticks(2U,
            [&](RationalRasterEdge edge) noexcept {
                if (sub_tick_count < sub_tick_edges.size())
                    sub_tick_edges[sub_tick_count] = edge;
                ++sub_tick_count;
            }) || sub_tick_count != sub_tick_edges.size() ||
        sub_tick_edges[0].tick != 0U ||
        sub_tick_edges[0].fractional_numerator != 2U ||
        sub_tick_edges[0].denominator != 5U ||
        sub_tick_edges[1].tick != 0U ||
        sub_tick_edges[1].fractional_numerator != 4U ||
        sub_tick_edges[1].denominator != 5U ||
        sub_tick_edges[2].tick != 1U ||
        sub_tick_edges[2].fractional_numerator != 1U ||
        sub_tick_edges[2].denominator != 5U ||
        sub_tick_edges[3].tick != 1U ||
        sub_tick_edges[3].fractional_numerator != 3U ||
        sub_tick_edges[3].denominator != 5U ||
        sub_tick_edges[4].tick != 2U ||
        sub_tick_edges[4].fractional_numerator != 0U ||
        sub_tick_edges[4].denominator != 5U)
        return fail(__LINE__);

    RationalRasterEventSource sub_tick_split{2U, 5U};
    std::size_t sub_tick_split_count = 0U;
    for (const auto chunk : {1U, 1U}) {
        if (!sub_tick_split.advance_ticks(chunk,
                [&](RationalRasterEdge edge) noexcept {
                    if (sub_tick_split_count >= sub_tick_edges.size() ||
                        edge.tick != sub_tick_edges[sub_tick_split_count].tick ||
                        edge.fractional_numerator !=
                            sub_tick_edges[sub_tick_split_count].fractional_numerator ||
                        edge.denominator !=
                            sub_tick_edges[sub_tick_split_count].denominator)
                        sub_tick_split_count = sub_tick_edges.size() + 1U;
                    else
                        ++sub_tick_split_count;
                }))
            return fail(__LINE__);
    }
    if (sub_tick_split_count != sub_tick_edges.size() ||
        sub_tick_split.now_tick() != sub_tick_batch.now_tick() ||
        sub_tick_split.phase_numerator() != sub_tick_batch.phase_numerator())
        return fail(__LINE__);

    return true;
}
