#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nemesis::mips {

enum class MemoryAccess : unsigned char {
    success,
    unmapped
};

// PS1 main RAM and scratchpad model. Main RAM is mirrored across its
// 8 MiB physical window. BIOS, MMIO, DMA and cache control are not mapped.
class GuestMemory final {
public:
    static constexpr std::size_t ram_size = 2U * 1024U * 1024U;
    static constexpr std::size_t scratchpad_size = 1024U;

    GuestMemory() : ram_(ram_size) {}

    [[nodiscard]] static auto is_main_ram_address(std::uint32_t address) noexcept -> bool {
        std::uint32_t physical = 0U;
        return physical_address(address, physical) && physical < 0x00800000U;
    }

    // Data-memory mapping: scratchpad is visible through KUSEG and KSEG0,
    // but KSEG1 aliases are intentionally unmapped by GuestMemory::translate().
    [[nodiscard]] static auto is_scratchpad_address(std::uint32_t address) noexcept
        -> bool {
        std::uint32_t physical = 0U;
        if (!physical_address(address, physical)) return false;
        const bool kseg1 = address >= 0xA0000000U && address <= 0xBFFFFFFFU;
        return !kseg1 && physical >= 0x1F800000U && physical < 0x1F800400U;
    }

    [[nodiscard]] auto write_masked_word(
        std::uint32_t address, std::uint32_t value, std::uint8_t byte_enable) noexcept
        -> MemoryAccess {
        if ((address & 3U) != 0U || !is_main_ram_address(address) ||
            (byte_enable & 0x0FU) == 0U) return MemoryAccess::unmapped;
        for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
            if ((byte_enable & (1U << lane)) == 0U) continue;
            const auto byte = static_cast<std::uint8_t>(value >> (lane * 8U));
            if (write8(address + lane, byte) != MemoryAccess::success)
                return MemoryAccess::unmapped;
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto can_write(std::uint32_t address, std::size_t size) const noexcept
        -> bool {
        if (size == 0U) return true;
        constexpr std::uint64_t address_space_size = 0x100000000ULL;
        if (static_cast<std::uint64_t>(size) >
            address_space_size - static_cast<std::uint64_t>(address)) return false;
        const auto last_address = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(address) +
            static_cast<std::uint64_t>(size) - 1U);
        std::uint32_t first_physical = 0U;
        std::uint32_t last_physical = 0U;
        if (!physical_address(address, first_physical) ||
            !physical_address(last_address, last_physical) ||
            last_physical < first_physical ||
            static_cast<std::uint64_t>(last_physical) - first_physical + 1U !=
                static_cast<std::uint64_t>(size))
            return false;

        if (first_physical < 0x00800000U)
            return last_physical < 0x00800000U;

        // Scratchpad is a separate 1 KiB region and is not visible through
        // KSEG1. Checking both endpoints plus the linear physical span proves
        // that the complete range remains inside this mapped region.
        return is_scratchpad_address(address) &&
            is_scratchpad_address(last_address) &&
            last_physical < 0x1F800400U;
    }

    [[nodiscard]] auto write_bytes(
        std::uint32_t address,
        std::span<const std::byte> bytes) noexcept -> MemoryAccess {
        if (!can_write(address, bytes.size())) return MemoryAccess::unmapped;
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            const auto result = write8(
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(address) + i),
                std::to_integer<std::uint8_t>(bytes[i]));
            if (result != MemoryAccess::success) return result;
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto fill(
        std::uint32_t address,
        std::size_t size,
        std::byte value) noexcept -> MemoryAccess {
        if (!can_write(address, size)) return MemoryAccess::unmapped;
        for (std::size_t i = 0; i < size; ++i) {
            const auto result = write8(
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(address) + i),
                std::to_integer<std::uint8_t>(value));
            if (result != MemoryAccess::success) return result;
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto read8(std::uint32_t address, std::uint8_t& value) const noexcept
        -> MemoryAccess {
        std::size_t offset = 0;
        const auto region = translate(address, offset);
        if (region == Region::ram) {
            value = static_cast<std::uint8_t>(ram_[offset]);
            return MemoryAccess::success;
        }
        if (region == Region::scratchpad) {
            value = static_cast<std::uint8_t>(scratchpad_[offset]);
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    [[nodiscard]] auto read16(std::uint32_t address, std::uint16_t& value) const noexcept
        -> MemoryAccess {
        if ((address & 1U) != 0U) return MemoryAccess::unmapped;
        std::uint8_t b0 = 0, b1 = 0;
        if (read8(address, b0) != MemoryAccess::success ||
            read8(address + 1U, b1) != MemoryAccess::success) return MemoryAccess::unmapped;
        value = static_cast<std::uint16_t>(static_cast<std::uint16_t>(b0) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(b1) << 8U));
        return MemoryAccess::success;
    }

    [[nodiscard]] auto read32(std::uint32_t address, std::uint32_t& value) const noexcept
        -> MemoryAccess {
        if ((address & 3U) != 0U) return MemoryAccess::unmapped;
        std::uint8_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
        if (read8(address, b0) != MemoryAccess::success ||
            read8(address + 1U, b1) != MemoryAccess::success ||
            read8(address + 2U, b2) != MemoryAccess::success ||
            read8(address + 3U, b3) != MemoryAccess::success) return MemoryAccess::unmapped;
        value = static_cast<std::uint32_t>(b0) |
            (static_cast<std::uint32_t>(b1) << 8U) |
            (static_cast<std::uint32_t>(b2) << 16U) |
            (static_cast<std::uint32_t>(b3) << 24U);
        return MemoryAccess::success;
    }

    [[nodiscard]] auto write8(std::uint32_t address, std::uint8_t value) noexcept
        -> MemoryAccess {
        std::size_t offset = 0;
        const auto region = translate(address, offset);
        if (region == Region::ram) {
            ram_[offset] = static_cast<std::byte>(value);
            return MemoryAccess::success;
        }
        if (region == Region::scratchpad) {
            scratchpad_[offset] = static_cast<std::byte>(value);
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    [[nodiscard]] auto write16(std::uint32_t address, std::uint16_t value) noexcept
        -> MemoryAccess {
        if ((address & 1U) != 0U) return MemoryAccess::unmapped;
        if (write8(address, static_cast<std::uint8_t>(value)) != MemoryAccess::success ||
            write8(address + 1U, static_cast<std::uint8_t>(value >> 8U)) != MemoryAccess::success)
            return MemoryAccess::unmapped;
        return MemoryAccess::success;
    }

    [[nodiscard]] auto write32(std::uint32_t address, std::uint32_t value) noexcept
        -> MemoryAccess {
        if ((address & 3U) != 0U) return MemoryAccess::unmapped;
        for (std::uint32_t i = 0; i < 4U; ++i) {
            if (write8(address + i, static_cast<std::uint8_t>(value >> (i * 8U))) !=
                MemoryAccess::success) return MemoryAccess::unmapped;
        }
        return MemoryAccess::success;
    }

private:
    enum class Region : unsigned char { unmapped, ram, scratchpad };

    [[nodiscard]] static auto physical_address(std::uint32_t address, std::uint32_t& physical)
        noexcept -> bool {
        if (address <= 0x1FFFFFFFU) {
            physical = address;
            return true;
        }
        if (address >= 0x80000000U && address <= 0xBFFFFFFFU) {
            physical = address & 0x1FFFFFFFU;
            return true;
        }
        return false;
    }

    [[nodiscard]] static auto translate(std::uint32_t address, std::size_t& offset)
        noexcept -> Region {
        std::uint32_t physical = 0;
        if (!physical_address(address, physical)) return Region::unmapped;
        if (physical < 0x00800000U) {
            offset = static_cast<std::size_t>(physical & 0x001FFFFFU);
            return Region::ram;
        }
        // The scratchpad is visible through KUSEG and KSEG0, but not KSEG1.
        if (is_scratchpad_address(address)) {
            offset = static_cast<std::size_t>(physical - 0x1F800000U);
            return Region::scratchpad;
        }
        return Region::unmapped;
    }

    std::vector<std::byte> ram_;
    std::array<std::byte, scratchpad_size> scratchpad_{};
};

} // namespace nemesis::mips
