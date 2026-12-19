#pragma once

#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interrupt_controller.hpp>

#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Register model for the seven PS1 DMA channels, DPCR and DICR.
// The first executable transfer implemented here is channel 6 (OTC).
class DmaController final {
public:
    static constexpr std::uint32_t channel_base = 0x1F801080U;
    static constexpr std::uint32_t dpcr_address = 0x1F8010F0U;
    static constexpr std::uint32_t dicr_address = 0x1F8010F4U;
    static constexpr std::uint32_t irq_line = 1U << 3U;

    DmaController() noexcept { reset(); }

    [[nodiscard]] auto read32(std::uint32_t address, std::uint32_t& value) const noexcept
        -> MemoryAccess {
        if (address >= channel_base && address < channel_base + 7U * 0x10U) {
            const auto offset = address - channel_base;
            if ((offset & 3U) != 0U) return MemoryAccess::unmapped;
            const auto channel = static_cast<std::size_t>(offset / 0x10U);
            const auto reg = offset & 0x0FU;
            if (reg == 0U) value = channels_[channel].madr;
            else if (reg == 4U) value = channels_[channel].bcr;
            else if (reg == 8U) value = channel == 6U
                ? ((channels_[channel].chcr & otc_writable_bits) | (1U << 1U))
                : channels_[channel].chcr;
            else return MemoryAccess::unmapped;
            return MemoryAccess::success;
        }
        if (address == dpcr_address) {
            value = dpcr_;
            return MemoryAccess::success;
        }
        if (address == dicr_address) {
            value = dicr_value();
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    auto write32(
        std::uint32_t address,
        std::uint32_t value,
        GuestMemory& memory,
        InterruptController& interrupts) noexcept -> MemoryAccess {
        if (address >= channel_base && address < channel_base + 7U * 0x10U) {
            const auto offset = address - channel_base;
            if ((offset & 3U) != 0U) return MemoryAccess::unmapped;
            const auto channel = static_cast<std::size_t>(offset / 0x10U);
            const auto reg = offset & 0x0FU;
            if (reg == 0U) {
                channels_[channel].madr = value & 0x00FFFFFFU;
            } else if (reg == 4U) {
                channels_[channel].bcr = value;
            } else if (reg == 8U) {
                if (channel == 6U) {
                    channels_[channel].chcr = value & otc_writable_bits;
                    channels_[channel].chcr |= 1U << 1U;
                    run_otc_if_ready(memory, interrupts);
                } else {
                    channels_[channel].chcr = value & 0x7FFFFFFFU;
                }
            } else {
                return MemoryAccess::unmapped;
            }
            return MemoryAccess::success;
        }
        if (address == dpcr_address) {
            dpcr_ = value;
            run_otc_if_ready(memory, interrupts);
            return MemoryAccess::success;
        }
        if (address == dicr_address) {
            const auto old_master = master_irq();
            constexpr std::uint32_t control_mask = 0x00FF807FU;
            constexpr std::uint32_t flag_mask = 0x7F000000U;
            dicr_control_ = (dicr_control_ & ~control_mask) | (value & control_mask);
            // DICR channel flags and the bus-error flag are acknowledged by writing 1.
            dicr_flags_ &= ~(value & flag_mask);
            if ((value & (1U << 15U)) != 0U) dicr_bus_error_ = false;
            update_irq(old_master, interrupts);
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    auto reset() noexcept -> void {
        for (auto& channel : channels_) channel = {};
        dpcr_ = 0x07654321U;
        dicr_control_ = 0U;
        dicr_flags_ = 0U;
        dicr_bus_error_ = false;
        master_irq_latched_ = false;
    }

private:
    struct Channel final {
        std::uint32_t madr{};
        std::uint32_t bcr{};
        std::uint32_t chcr{};
    };

    static constexpr std::uint32_t otc_writable_bits =
        (1U << 24U) | (1U << 28U) | (1U << 30U);

    [[nodiscard]] auto master_irq() const noexcept -> bool {
        return dicr_bus_error_ ||
            (((dicr_control_ & (1U << 23U)) != 0U) && dicr_flags_ != 0U);
    }

    [[nodiscard]] auto dicr_value() const noexcept -> std::uint32_t {
        return dicr_control_ | dicr_flags_ |
            (dicr_bus_error_ ? (1U << 15U) : 0U) |
            (master_irq() ? (1U << 31U) : 0U);
    }

    auto update_irq(bool old_master, InterruptController& interrupts) noexcept -> void {
        const auto new_master = master_irq();
        if (!old_master && new_master) interrupts.request(irq_line);
        master_irq_latched_ = new_master;
    }

    auto complete_channel(
        std::size_t channel, InterruptController& interrupts) noexcept -> void {
        const auto old_master = master_irq();
        const auto channel_mask = 1U << (16U + static_cast<unsigned>(channel));
        const auto channel_flag = 1U << (24U + static_cast<unsigned>(channel));
        if ((dicr_control_ & channel_mask) != 0U &&
            (dicr_control_ & (1U << 23U)) != 0U) {
            dicr_flags_ |= channel_flag;
        }
        update_irq(old_master, interrupts);
    }

    auto fail_transfer(InterruptController& interrupts) noexcept -> void {
        const auto old_master = master_irq();
        dicr_bus_error_ = true;
        update_irq(old_master, interrupts);
    }

    auto run_otc_if_ready(
        GuestMemory& memory, InterruptController& interrupts) noexcept -> void {
        auto& otc = channels_[6];
        constexpr std::uint32_t busy = 1U << 24U;
        constexpr std::uint32_t force_start = 1U << 28U;
        constexpr std::uint32_t otc_enable = 1U << 27U;
        if ((otc.chcr & (busy | force_start)) != (busy | force_start) ||
            (dpcr_ & otc_enable) == 0U) return;

        const auto count_field = otc.bcr & 0xFFFFU;
        const std::uint32_t count = count_field == 0U ? 0x10000U : count_field;
        auto address = otc.madr & 0x00FFFFFFU;
        for (std::uint32_t i = 0U; i < count; ++i) {
            const auto next = i + 1U == count
                ? 0x00FFFFFFU
                : ((address - 4U) & 0x00FFFFFFU);
            if (memory.write32(address, next) != MemoryAccess::success) {
                fail_transfer(interrupts);
                otc.chcr &= ~(busy | force_start);
                return;
            }
            address = (address - 4U) & 0x00FFFFFFU;
        }

        otc.chcr &= ~(busy | force_start);
        complete_channel(6U, interrupts);
    }

    Channel channels_[7]{};
    std::uint32_t dpcr_{0x07654321U};
    std::uint32_t dicr_control_{};
    std::uint32_t dicr_flags_{};
    bool dicr_bus_error_{};
    bool master_irq_latched_{};
};

} // namespace nemesis::mips
