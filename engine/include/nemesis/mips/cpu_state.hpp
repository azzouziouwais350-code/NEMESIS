#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

inline constexpr std::size_t gpr_count = 32;
inline constexpr std::size_t cop0_register_count = 16;

// Architectural state container for the PlayStation's MIPS R3000A CPU.
// This is a data model only; instruction, exception, and pipeline semantics
// are implemented by the CPU execution layer.
class CpuState final {
public:
    [[nodiscard]] auto read_gpr(std::size_t index) const noexcept -> std::uint32_t {
        return index < gpr_count ? gpr_[index] : 0U;
    }

    auto write_gpr(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index != 0U && index < gpr_count) {
            gpr_[index] = value;
        }
        gpr_[0] = 0U;
    }

    [[nodiscard]] auto read_cop0(std::size_t index) const noexcept -> std::uint32_t {
        return index < cop0_register_count ? cop0_[index] : 0U;
    }

    auto write_cop0(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index < cop0_register_count) {
            cop0_[index] = value;
        }
    }

    [[nodiscard]] auto hi() const noexcept -> std::uint32_t { return hi_; }
    [[nodiscard]] auto lo() const noexcept -> std::uint32_t { return lo_; }
    auto set_hi(std::uint32_t value) noexcept -> void { hi_ = value; }
    auto set_lo(std::uint32_t value) noexcept -> void { lo_ = value; }

    [[nodiscard]] auto pc() const noexcept -> std::uint32_t { return pc_; }
    [[nodiscard]] auto next_pc() const noexcept -> std::uint32_t { return next_pc_; }
    auto set_pc(std::uint32_t value) noexcept -> void { pc_ = value; }
    auto set_next_pc(std::uint32_t value) noexcept -> void { next_pc_ = value; }

    [[nodiscard]] auto in_delay_slot() const noexcept -> bool { return in_delay_slot_; }
    auto set_in_delay_slot(bool value) noexcept -> void { in_delay_slot_ = value; }

private:
    std::array<std::uint32_t, gpr_count> gpr_{};
    std::array<std::uint32_t, cop0_register_count> cop0_{};
    std::uint32_t hi_{};
    std::uint32_t lo_{};
    std::uint32_t pc_{};
    std::uint32_t next_pc_{};
    bool in_delay_slot_{};
};

} // namespace nemesis::mips
