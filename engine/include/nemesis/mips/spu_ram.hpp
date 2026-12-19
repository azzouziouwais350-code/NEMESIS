#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nemesis::mips {

// Private 512 KiB sound RAM. Addresses are byte addresses; the SPU's
// register-level address scaling and transfer timing belong to the SPU device.
class SpuRam final {
public:
    static constexpr std::size_t size_bytes = 512U * 1024U;
    static constexpr std::uint32_t address_mask =
        static_cast<std::uint32_t>(size_bytes - 1U);

    SpuRam() : bytes_(size_bytes, 0U) {}

    [[nodiscard]] auto read8(std::uint32_t address) const noexcept -> std::uint8_t {
        return bytes_[wrap(address)];
    }

    [[nodiscard]] auto read16(std::uint32_t address) const noexcept -> std::uint16_t {
        const auto low = static_cast<std::uint16_t>(read8(address));
        const auto high = static_cast<std::uint16_t>(read8(address + 1U));
        return static_cast<std::uint16_t>(low | (high << 8U));
    }

    auto write8(std::uint32_t address, std::uint8_t value) noexcept -> void {
        bytes_[wrap(address)] = value;
    }

    auto write16(std::uint32_t address, std::uint16_t value) noexcept -> void {
        write8(address, static_cast<std::uint8_t>(value & 0xFFU));
        write8(address + 1U, static_cast<std::uint8_t>(value >> 8U));
    }

    auto read(std::uint32_t address, std::span<std::uint8_t> destination) const noexcept -> void {
        for (std::size_t i = 0U; i < destination.size(); ++i) {
            destination[i] = read8(address + static_cast<std::uint32_t>(i));
        }
    }

    auto write(std::uint32_t address, std::span<const std::uint8_t> source) noexcept -> void {
        for (std::size_t i = 0U; i < source.size(); ++i) {
            write8(address + static_cast<std::uint32_t>(i), source[i]);
        }
    }

    auto clear() noexcept -> void {
        for (auto& byte : bytes_) byte = 0U;
    }

    [[nodiscard]] auto bytes() const noexcept -> std::span<const std::uint8_t> {
        return bytes_;
    }

private:
    [[nodiscard]] static constexpr auto wrap(std::uint32_t address) noexcept -> std::size_t {
        return static_cast<std::size_t>(address & address_mask);
    }

    std::vector<std::uint8_t> bytes_;
};

} // namespace nemesis::mips
