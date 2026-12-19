#pragma once

#include <cstdint>

namespace nemesis::mips {

// PlayStation 1 interrupt controller registers (I_STAT / I_MASK).
// This models the register-level latch and mask behavior only; device
// timing, priority and the individual interrupt sources are owned elsewhere.
class InterruptController final {
public:
    static constexpr std::uint32_t status_address = 0x1F801070U;
    static constexpr std::uint32_t mask_address = 0x1F801074U;
    static constexpr std::uint32_t valid_lines = 0x000007FFU;

    [[nodiscard]] constexpr auto status() const noexcept -> std::uint32_t {
        return status_ & valid_lines;
    }

    [[nodiscard]] constexpr auto mask() const noexcept -> std::uint32_t {
        return mask_ & valid_lines;
    }

    [[nodiscard]] constexpr auto pending() const noexcept -> bool {
        return (status_ & mask_ & valid_lines) != 0U;
    }

    constexpr void request(std::uint32_t lines) noexcept {
        status_ |= lines & valid_lines;
    }

    // I_STAT is write-zero-to-clear: writing 0 clears a latched bit;
    // writing 1 leaves it unchanged.
    constexpr void write_status(std::uint32_t value) noexcept {
        status_ &= value & valid_lines;
    }

    // I_MASK is a normal read/write mask register.
    constexpr void write_mask(std::uint32_t value) noexcept {
        mask_ = value & valid_lines;
    }

    constexpr void reset() noexcept {
        status_ = 0U;
        mask_ = 0U;
    }

private:
    std::uint32_t status_{};
    std::uint32_t mask_{};
};

} // namespace nemesis::mips
