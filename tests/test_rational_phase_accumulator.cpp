#include <nemesis/mips/rational_phase_accumulator.hpp>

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

    return true;
}
