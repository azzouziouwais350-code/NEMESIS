#pragma once

#include <nemesis/mips/instruction.hpp>

#include <bit>
#include <cstdint>

namespace nemesis::mips {

// Pure post-sample transformation for MIPS load instructions. The caller
// performs address validation and exactly one memory read; this function
// never touches memory, CPU state, or architectural retirement.
[[nodiscard]] constexpr auto transform_cpu_memory_load(
    Operation operation,
    std::uint32_t address,
    std::uint32_t sampled_value,
    std::uint32_t destination_before,
    std::uint32_t& output) noexcept -> bool {
    const auto offset = address & 3U;
    switch (operation) {
    case Operation::lb: {
        const auto value = static_cast<std::uint8_t>(sampled_value);
        output = std::bit_cast<std::uint32_t>(
            static_cast<std::int32_t>(std::bit_cast<std::int8_t>(value)));
        return true;
    }
    case Operation::lbu:
        output = static_cast<std::uint8_t>(sampled_value);
        return true;
    case Operation::lh: {
        if ((address & 1U) != 0U) return false;
        const auto value = static_cast<std::uint16_t>(sampled_value);
        output = std::bit_cast<std::uint32_t>(
            static_cast<std::int32_t>(std::bit_cast<std::int16_t>(value)));
        return true;
    }
    case Operation::lhu:
        if ((address & 1U) != 0U) return false;
        output = static_cast<std::uint16_t>(sampled_value);
        return true;
    case Operation::lw:
        if ((address & 3U) != 0U) return false;
        output = sampled_value;
        return true;
    case Operation::lwl: {
        const auto shift = (3U - offset) * 8U;
        const auto mask = 0xFFFFFFFFU << shift;
        output = (destination_before & ~mask) | (sampled_value << shift);
        return true;
    }
    case Operation::lwr: {
        const auto shift = offset * 8U;
        const auto mask = 0xFFFFFFFFU >> shift;
        output = (destination_before & ~mask) | (sampled_value >> shift);
        return true;
    }
    default:
        return false;
    }
}

} // namespace nemesis::mips
