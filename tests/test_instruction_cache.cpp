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
        if (address >= 0x40U) return false;
        value = memory[address / 4U];
        return true;
    };

    std::uint32_t value = 0U;
    std::uint32_t cycles = 0U;
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != memory[2U] || cycles != InstructionCache::miss_cycles ||
        reads != 2U) {
        std::cerr << "[FAIL] instruction cache partial line fill\n";
        return false;
    }
    if (!cache.fetch(0x0000000CU, reader, value, cycles) ||
        value != memory[3U] || cycles != 1U || reads != 2U) {
        std::cerr << "[FAIL] KUSEG/KSEG0 physical alias cache hit\n";
        return false;
    }

    memory[2U] = 0xDEADBEEFU;
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != 0x10000002U || cycles != 1U) {
        std::cerr << "[FAIL] instruction cache retains cached word\n";
        return false;
    }
    cache.invalidate(0x00000008U);
    if (!cache.fetch(0x80000008U, reader, value, cycles) ||
        value != 0xDEADBEEFU || cycles != InstructionCache::miss_cycles ||
        reads != 4U) {
        std::cerr << "[FAIL] physical-address line invalidation\n";
        return false;
    }

    // KSEG1 bypasses the cache and always observes the backing memory.
    memory[2U] = 0xCAFEBABEU;
    if (!cache.fetch(0xA0000008U, reader, value, cycles) ||
        value != 0xCAFEBABEU || cycles != 1U || reads != 5U) {
        std::cerr << "[FAIL] KSEG1 uncached fetch\n";
        return false;
    }
    memory[2U] = 0x0BADF00DU;
    if (!cache.fetch(0xA0000008U, reader, value, cycles) ||
        value != 0x0BADF00DU || reads != 6U) {
        std::cerr << "[FAIL] KSEG1 repeated fetch remains uncached\n";
        return false;
    }

    // BCC.IS1=0 bypasses the cache even for cached KUSEG/KSEG0 addresses.
    memory[2U] = 0x13579BDFU;
    if (!cache.fetch(0x80000008U, reader, value, cycles,
            InstructionCache::words_per_line, false) ||
        value != 0x13579BDFU || cycles != 1U) {
        std::cerr << "[FAIL] BCC-disabled instruction cache bypass\n";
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

    // IBLKSZ limits only fills starting at word zero. A miss at word one
    // fills the remainder of the line even in two-word mode.
    cache.reset();
    reads = 0U;
    if (!cache.fetch(0x80000004U, reader, value, cycles, 2U) ||
        value != memory[1U] || reads != 3U) {
        std::cerr << "[FAIL] IBLKSZ does not truncate word-one refill\n";
        return false;
    }
    if (!cache.fetch(0x8000000CU, reader, value, cycles, 2U) ||
        value != memory[3U] || reads != 3U) {
        std::cerr << "[FAIL] word-one refill covers end of line\n";
        return false;
    }

    // A word-zero miss in two-word mode fills only the first pair; a later
    // miss at word two fills the remaining pair for the same tag.
    cache.reset();
    reads = 0U;
    if (!cache.fetch(0x80000000U, reader, value, cycles, 2U) || reads != 2U ||
        !cache.fetch(0x80000008U, reader, value, cycles, 2U) || reads != 4U) {
        std::cerr << "[FAIL] IBLKSZ two-word progressive refill\n";
        return false;
    }

    // Isolated TAG mode exposes valid bits and the address tag match.
    cache.reset();
    if (!cache.isolated_write(0x00001100U, true, 0x0FU)) return false;
    std::uint32_t isolated_value = 0U;
    if (!cache.isolated_read(0x00001100U, true, isolated_value) ||
        isolated_value != 0x1FU) return false;
    if (!cache.isolated_read(0x00002100U, true, isolated_value) ||
        isolated_value != 0x0FU) return false;
    if (!cache.isolated_write(0x00001100U, true, 0U) ||
        !cache.isolated_read(0x00001100U, true, isolated_value) ||
        isolated_value != 0x10U) return false;
    if (!cache.isolated_write(0x00001104U, false, 0xDEADBEEFU) ||
        !cache.isolated_read(0x00001104U, false, isolated_value) ||
        isolated_value != 0xDEADBEEFU) return false;
    if (!cache.isolated_read(0x00001104U, true, isolated_value) ||
        isolated_value != 0xDEADBEF0U) return false;
    // A TAG write invalidates metadata without altering the code SRAM.
    if (!cache.isolated_write(0x00001100U, true, 0U) ||
        !cache.isolated_read(0x00001104U, false, isolated_value) ||
        isolated_value != 0xDEADBEEFU) return false;

    // Exercise the documented BIOS I-cache flush sequence: invalidate all
    // tags first, clear code SRAM in a second IsC pass, then restore normal
    // cached execution. A modified backing word must be observed after flush.
    cache.reset();
    std::array<std::uint32_t, 1024U> bios_memory{};
    bios_memory[0] = 0x11112222U;
    const auto bios_reader = [&bios_memory](
        std::uint32_t address, std::uint32_t& result) {
        if (address >= 0x1000U) return false;
        result = bios_memory[address / 4U];
        return true;
    };
    if (!cache.fetch(0x80000000U, bios_reader, value, cycles) ||
        value != 0x11112222U) {
        std::cerr << "[FAIL] BIOS flush setup cache fill\\n";
        return false;
    }
    bios_memory[0] = 0x33334444U;
    for (std::uint32_t offset = 0U; offset < 0x1000U; offset += 16U) {
        if (!cache.isolated_write(offset, true, 0U)) {
            std::cerr << "[FAIL] BIOS flush tag invalidation\\n";
            return false;
        }
    }
    for (std::uint32_t offset = 0U; offset < 0x1000U; offset += 4U) {
        if (!cache.isolated_write(offset, false, 0U)) {
            std::cerr << "[FAIL] BIOS flush code SRAM clear\\n";
            return false;
        }
    }
    if (!cache.fetch(0x80000000U, bios_reader, value, cycles) ||
        value != 0x33334444U || cycles != InstructionCache::miss_cycles) {
        std::cerr << "[FAIL] BIOS flush must force a fresh instruction refill\\n";
        return false;
    }

    return true;
}
