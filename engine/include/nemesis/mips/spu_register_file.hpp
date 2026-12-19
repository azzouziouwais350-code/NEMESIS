#pragma once

#include <cstdint>

#include <nemesis/mips/spu_voice_playback_bank.hpp>
#include <nemesis/mips/spu_voice_registers.hpp>

namespace nemesis::mips {

enum class SpuRegisterStatus : std::uint8_t {
    success,
    unmapped,
    read_only,
    write_only,
    unaligned
};

struct SpuRegisterRead {
    SpuRegisterStatus status{SpuRegisterStatus::unmapped};
    std::uint16_t value{};
};

class SpuRegisterFile final {
public:
    static constexpr std::uint32_t voice_base = 0x1F801C00U;
    static constexpr std::uint32_t voice_end = 0x1F801D80U;
    static constexpr std::uint32_t key_on_low = 0x1F801D88U;
    static constexpr std::uint32_t key_on_high = 0x1F801D8AU;
    static constexpr std::uint32_t key_off_low = 0x1F801D8CU;
    static constexpr std::uint32_t key_off_high = 0x1F801D8EU;
    static constexpr std::uint32_t endx_low = 0x1F801D9CU;
    static constexpr std::uint32_t endx_high = 0x1F801D9EU;

    SpuRegisterFile(
        SpuVoiceRegisterBank& registers,
        const SpuVoicePlaybackBank& playback) noexcept
        : registers_(registers), playback_(playback) {}

    [[nodiscard]] auto read16(std::uint32_t address) const noexcept -> SpuRegisterRead {
        if ((address & 1U) != 0U) return {SpuRegisterStatus::unaligned, 0U};
        if (address >= voice_base && address < voice_end) {
            const auto offset = address - voice_base;
            const auto value = registers_.read(offset / 0x10U, offset % 0x10U);
            return value.has_value()
                ? SpuRegisterRead{SpuRegisterStatus::success, *value}
                : SpuRegisterRead{SpuRegisterStatus::unmapped, 0U};
        }
        if (address == endx_low) {
            return {SpuRegisterStatus::success,
                static_cast<std::uint16_t>(playback_.endx_mask() & 0xFFFFU)};
        }
        if (address == endx_high) {
            return {SpuRegisterStatus::success,
                static_cast<std::uint16_t>((playback_.endx_mask() >> 16U) & 0x00FFU)};
        }
        if (address == key_on_low || address == key_on_high ||
            address == key_off_low || address == key_off_high) {
            return {SpuRegisterStatus::write_only, 0U};
        }
        return {SpuRegisterStatus::unmapped, 0U};
    }

    auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> SpuRegisterStatus {
        if ((address & 1U) != 0U) return SpuRegisterStatus::unaligned;
        if (address >= voice_base && address < voice_end) {
            const auto offset = address - voice_base;
            return registers_.write(offset / 0x10U, offset % 0x10U, value)
                ? SpuRegisterStatus::success : SpuRegisterStatus::unmapped;
        }
        switch (address) {
        case key_on_low: registers_.write_key_on_low(value); return SpuRegisterStatus::success;
        case key_on_high: registers_.write_key_on_high(value); return SpuRegisterStatus::success;
        case key_off_low: registers_.write_key_off_low(value); return SpuRegisterStatus::success;
        case key_off_high: registers_.write_key_off_high(value); return SpuRegisterStatus::success;
        case endx_low:
        case endx_high: return SpuRegisterStatus::read_only;
        default: return SpuRegisterStatus::unmapped;
        }
    }

    [[nodiscard]] auto read32(std::uint32_t address) const noexcept
        -> SpuRegisterRead {
        if ((address & 3U) != 0U) return {SpuRegisterStatus::unaligned, 0U};
        const auto low = read16(address);
        const auto high = read16(address + 2U);
        if (low.status != SpuRegisterStatus::success) return low;
        if (high.status != SpuRegisterStatus::success) return high;
        return {SpuRegisterStatus::success,
            static_cast<std::uint16_t>(low.value)}; // Use read32_value for full width.
    }

    [[nodiscard]] auto read32_value(std::uint32_t address, SpuRegisterStatus& status) const noexcept
        -> std::uint32_t {
        if ((address & 3U) != 0U) {
            status = SpuRegisterStatus::unaligned;
            return 0U;
        }
        const auto low = read16(address);
        const auto high = read16(address + 2U);
        if (low.status != SpuRegisterStatus::success) {
            status = low.status;
            return 0U;
        }
        if (high.status != SpuRegisterStatus::success) {
            status = high.status;
            return 0U;
        }
        status = SpuRegisterStatus::success;
        return static_cast<std::uint32_t>(low.value) |
            (static_cast<std::uint32_t>(high.value) << 16U);
    }

    auto write32(std::uint32_t address, std::uint32_t value) noexcept
        -> SpuRegisterStatus {
        if ((address & 3U) != 0U) return SpuRegisterStatus::unaligned;
        const auto low = write16(address, static_cast<std::uint16_t>(value & 0xFFFFU));
        if (low != SpuRegisterStatus::success) return low;
        return write16(address + 2U, static_cast<std::uint16_t>(value >> 16U));
    }

private:
    SpuVoiceRegisterBank& registers_;
    const SpuVoicePlaybackBank& playback_;
};

} // namespace nemesis::mips
