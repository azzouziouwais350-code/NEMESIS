#include <nemesis/mips/instruction_cache.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_instruction_cache() -> bool {
    using nemesis::mips::InstructionCache;
    InstructionCache cache{};
    std::array<std::uint32_t, 16U> memory{};
    for (std::size_t i = 0; i < memory.size(); ++i)
        memory[i] = 0x10000000U + static_cast<std::uint32_t>(i);

    std::uint32_t reads = 0U;
    const auto reader = [&memory, &reads](std::uint32_t address, std::uint32_t& value) {
        ++reads;
        if (address < 0x80000000U || address >= 0x80000040U) return false;
        value = memory[(address - 0x80000000U) / 4U];
        return true;
    };

    std::uint32_t value = 0U;
    std::uint32_t cycles = 0U;
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != memory[2U] || cycles != InstructionCache::miss_cycles ||
        reads != InstructionCache::words_per_line) {
        std::cerr << "[FAIL] instruction cache cold line fill\n";
        return false;
    }
    if (!cache.fetch(0x8000000CU, reader, value, cycles) ||
        value != memory[3U] || cycles != 1U ||
        reads != InstructionCache::words_per_line) {
        std::cerr << "[FAIL] instruction cache hit\n";
        return false;
    }

    memory[2U] = 0xDEADBEEFU;
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != 0x10000002U || cycles != 1U) {
        std::cerr << "[FAIL] instruction cache retains cached word\n";
        return false;
    }
    cache.invalidate(0x80000008U);
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != 0xDEADBEEFU || cycles != InstructionCache::miss_cycles ||
        reads != 8U) {
        std::cerr << "[FAIL] instruction cache line invalidation\n";
        return false;
    }

    if (cache.fetch(0x80000040U, reader, value, cycles)) {
        std::cerr << "[FAIL] instruction cache failed refill must not succeed\n";
        return false;
    }
    cache.reset();
    reads = 0U;
    if (!cache.fetch(0x80000000U, reader, value, cycles) || reads != 4U) {
        std::cerr << "[FAIL] instruction cache reset\n";
        return false;
    }

    return true;
}
