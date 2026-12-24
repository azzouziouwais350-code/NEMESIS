#pragma once

#include <nemesis/mips/gpu_dma_sink.hpp>
#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interrupt_controller.hpp>
#include <nemesis/mips/mdec_dma_endpoint.hpp>
#include <nemesis/mips/pio_dma_endpoint.hpp>
#include <nemesis/mips/spu_memory_transfer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Register model for the seven PS1 DMA channels, DPCR and DICR.
// Executable transfers cover MDEC channels 0/1, GPU channel 2, CD-ROM 3,
// SPU 4, expansion PIO 5 and OTC 6 through injected device endpoints.
class DmaController final {
public:
    static constexpr std::uint32_t channel_base = 0x1F801080U;
    static constexpr std::uint32_t dpcr_address = 0x1F8010F0U;
    static constexpr std::uint32_t dicr_address = 0x1F8010F4U;
    static constexpr std::uint32_t arbitration_state_address = 0x1F8010F8U;
    static constexpr std::uint32_t irq_line = 1U << 3U;

    // Defensive host-side limits; these are not PS1 hardware timing values.
    static constexpr std::uint32_t max_gpu_linked_list_nodes = 65536U;
    // PSX-SPX timing measurements: first SyncMode 1 block is about 220 clocks;
    // later requests recur after FIFO drain plus DMA bus overhead.
    static constexpr std::uint32_t spu_cycles_per_halfword = 32U;
    // Measured DMA3 rates for the two common DEV5 configurations.
    static constexpr std::uint32_t cdrom_dma_cycles_per_word = 24U;
    static constexpr std::uint32_t cdrom_dma_game_cycles_per_word = 40U;
    static constexpr std::uint32_t cdrom_dev5_bios = 0x00020843U;
    static constexpr std::uint32_t cdrom_dev5_game = 0x00020943U;
    static constexpr std::uint32_t spu_initial_request_cycles = 220U;
    static constexpr std::uint32_t spu_request_bus_overhead_cycles = 72U;
    // Measured GPU linked-list timing is approximately 10 clocks per node
    // plus 1.07 clocks per payload word; the integer model uses 1 clock/word.
    static constexpr std::uint32_t gpu_linked_list_node_overhead_cycles = 10U;
    static constexpr std::uint32_t gpu_dma_cycles_per_word = 1U;
    static constexpr std::uint32_t gpu_dma_cpu_gap_cycles = 1U;
    static constexpr std::uint32_t max_gpu_linked_list_words = 1U << 20U;
    static constexpr std::uint32_t max_cdrom_dma_words = 1U << 20U;
    static constexpr std::uint32_t max_mdec_dma_words = 1U << 20U;
    static constexpr std::uint32_t max_pio_dma_words = 1U << 20U;

    explicit DmaController(GpuDmaSink* gpu_sink = nullptr) noexcept
        : gpu_sink_(gpu_sink) { reset(); }

    // DPCR stores one priority nibble per channel: bits 0..2 are the
    // priority (0 highest, 7 lowest), bit 3 is the channel master-enable.
    [[nodiscard]] static constexpr auto channel_priority(
        std::uint32_t dpcr, std::size_t channel) noexcept -> std::uint8_t {
        return channel < 7U
            ? static_cast<std::uint8_t>((dpcr >> (channel * 4U)) & 0x7U)
            : 0xFFU;
    }

    [[nodiscard]] static constexpr auto channel_enabled(
        std::uint32_t dpcr, std::size_t channel) noexcept -> bool {
        return channel < 7U &&
            (dpcr & (1U << (channel * 4U + 3U))) != 0U;
    }

    // Returns the next channel from a set of simultaneously requesting,
    // enabled channels. Lower numeric priority wins. At equal priority the
    // higher channel number wins, except that the channel served at the
    // preceding arbitration boundary sits out this pick when an equal-priority
    // peer is also requesting. The hardware exclusion duration is unknown.
    using ArbitrationRanks = std::array<std::uint8_t, 7U>;

    // Rank 0 is most recently served; rank 6 is oldest. At reset, higher
    // channel numbers are considered to have waited longest.
    [[nodiscard]] static constexpr auto reset_arbitration_ranks() noexcept
        -> ArbitrationRanks {
        return {0U, 1U, 2U, 3U, 4U, 5U, 6U};
    }

    [[nodiscard]] static constexpr auto select_priority_winner(
        std::uint32_t dpcr, std::uint8_t requesting_mask,
        ArbitrationRanks ranks = reset_arbitration_ranks()) noexcept -> int {
        std::uint8_t best_priority = 0xFFU;
        for (std::size_t channel = 0U; channel < 7U; ++channel) {
            const auto bit = static_cast<std::uint8_t>(1U << channel);
            if ((requesting_mask & bit) == 0U ||
                !channel_enabled(dpcr, channel)) continue;
            const auto priority = channel_priority(dpcr, channel);
            if (priority < best_priority) best_priority = priority;
        }
        if (best_priority == 0xFFU) return -1;

        int winner = -1;
        std::uint8_t oldest_rank = 0U;
        for (std::size_t channel = 0U; channel < 7U; ++channel) {
            const auto bit = static_cast<std::uint8_t>(1U << channel);
            if ((requesting_mask & bit) == 0U ||
                !channel_enabled(dpcr, channel) ||
                channel_priority(dpcr, channel) != best_priority) continue;
            if (winner < 0 || ranks[channel] > oldest_rank ||
                (ranks[channel] == oldest_rank &&
                    channel > static_cast<std::size_t>(winner))) {
                winner = static_cast<int>(channel);
                oldest_rank = ranks[channel];
            }
        }
        return winner;
    }

    // Move the granted channel to rank 0 and age every channel that was
    // more recently served than it. Transfers from all channels count,
    // even when they are not currently requesting.
    static constexpr auto record_arbitration_grant(
        ArbitrationRanks& ranks, std::size_t served_channel) noexcept -> void {
        if (served_channel >= ranks.size()) return;
        const auto previous_rank = ranks[served_channel];
        for (std::size_t channel = 0U; channel < ranks.size(); ++channel) {
            if (channel != served_channel && ranks[channel] < previous_rank)
                ++ranks[channel];
        }
        ranks[served_channel] = 0U;
    }

    [[nodiscard]] auto arbitration_state() const noexcept -> std::uint32_t {
        std::uint32_t value = 0U;
        for (std::size_t channel = 0U; channel < arbitration_ranks_.size(); ++channel)
            value |= static_cast<std::uint32_t>(arbitration_ranks_[channel])
                << (channel * 3U);
        return value;
    }

    auto set_gpu_sink(GpuDmaSink* sink) noexcept -> void { gpu_sink_ = sink; }

    auto set_mdec_dma_endpoint(MdecDmaEndpoint* endpoint) noexcept -> void {
        mdec_dma_endpoint_ = endpoint;
    }

    auto set_pio_dma_endpoint(PioDmaEndpoint* endpoint) noexcept -> void {
        pio_dma_endpoint_ = endpoint;
    }

    [[nodiscard]] auto bus_owned() const noexcept -> bool {
        return dma_bus_owner_ >= 0;
    }

    [[nodiscard]] auto bus_available_for_cpu(
        const CdromController& cdrom,
        const SpuMemoryTransfer& spu) const noexcept -> bool {
        if (dma_bus_owner_ >= 0) return false;
        const bool cdrom_request_ready = cdrom_dma_active_ &&
            (dpcr_ & (1U << 15U)) != 0U &&
            cdrom.dma_data_available() >= sizeof(std::uint32_t);
        const bool spu_request_ready = spu_dma_active_ &&
            (dpcr_ & (1U << 19U)) != 0U &&
            spu_dma_request_wait_cycles_ == 0U &&
            ((spu_dma_ram_to_spu_ && spu.dma_write_enabled()) ||
             (!spu_dma_ram_to_spu_ && spu.dma_read_enabled()));
        const bool otc_request_ready = otc_dma_active_ &&
            (dpcr_ & (1U << 27U)) != 0U;
        const bool gpu_request_ready = gpu_dma_active_ &&
            (dpcr_ & (1U << 11U)) != 0U &&
            gpu_dma_cpu_gap_cycles_remaining_ == 0U;
        const bool mdec_request_ready = mdec_dma_request_ready(0U) ||
            mdec_dma_request_ready(1U);
        const bool pio_request_ready = pio_dma_request_ready();
        return !cdrom_request_ready && !spu_request_ready &&
            !otc_request_ready && !gpu_request_ready && !mdec_request_ready &&
            !pio_request_ready;
    }

    // PSX-SPX documents a short DMA6 startup window: an on-die I/O read
    // issued within three clocks after the CHCR start may complete before OTC
    // takes the bus. RAM accesses still wait for the transfer.
    [[nodiscard]] auto bus_available_for_cpu(
        std::uint32_t address, bool is_read, const CdromController& cdrom,
        const SpuMemoryTransfer& spu) const noexcept -> bool {
        if (dma_bus_owner_ >= 0) return false;
        const auto physical = address >= 0x80000000U && address <= 0xBFFFFFFFU
            ? address & 0x1FFFFFFFU : address;
        const bool on_die_io = physical >= 0x1F801000U &&
            physical < 0x1F803000U;
        const bool cdrom_request_ready = cdrom_dma_active_ &&
            (dpcr_ & (1U << 15U)) != 0U &&
            cdrom.dma_data_available() >= sizeof(std::uint32_t);
        const bool spu_request_ready = spu_dma_active_ &&
            (dpcr_ & (1U << 19U)) != 0U &&
            spu_dma_request_wait_cycles_ == 0U &&
            ((spu_dma_ram_to_spu_ && spu.dma_write_enabled()) ||
             (!spu_dma_ram_to_spu_ && spu.dma_read_enabled()));
        const bool otc_request_ready = otc_dma_active_ &&
            (dpcr_ & (1U << 27U)) != 0U &&
            (otc_dma_startup_cycles_remaining_ == 0U ||
             !on_die_io || !is_read);
        const bool gpu_request_ready = gpu_dma_active_ &&
            (dpcr_ & (1U << 11U)) != 0U &&
            gpu_dma_cpu_gap_cycles_remaining_ == 0U;
        const bool mdec_request_ready = mdec_dma_request_ready(0U) ||
            mdec_dma_request_ready(1U);
        const bool pio_request_ready = pio_dma_request_ready();
        return !cdrom_request_ready && !spu_request_ready &&
            !otc_request_ready && !gpu_request_ready && !mdec_request_ready &&
            !pio_request_ready;
    }

    auto set_spu_dev4_delay(std::uint32_t value) noexcept -> void {
        spu_dev4_delay_ = value;
    }

    auto set_spu_com_delay(std::uint32_t value) noexcept -> void {
        spu_com_delay_ = value & 0xFFFFU;
    }

    auto set_cdrom_dev5_delay(std::uint32_t value) noexcept -> void {
        cdrom_dev5_delay_ = value;
    }

    [[nodiscard]] auto cdrom_dma_word_cycles() const noexcept -> std::uint32_t {
        // DEV5 bit 29 selects the DMA-specific strobe width. A 32-bit word
        // spans four 8-bit or two 16-bit strobes; adjacent strobes are
        // separated by one system clock while /CS remains asserted.
        if ((cdrom_dev5_delay_ & (1U << 29U)) != 0U) {
            const auto strobes = (cdrom_dev5_delay_ & (1U << 12U)) != 0U
                ? 2U : 4U;
            const auto active_cycles =
                ((cdrom_dev5_delay_ >> 24U) & 0x0FU) + 1U;
            return strobes * active_cycles + (strobes - 1U);
        }

        // Retail BIOS and common-game profiles have independently measured
        // 24/40-clock word rates. Arbitrary normal-timing field combinations
        // remain uncalibrated and conservatively use the BIOS baseline.
        return cdrom_dev5_delay_ == cdrom_dev5_game
            ? cdrom_dma_game_cycles_per_word : cdrom_dma_cycles_per_word;
    }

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
        if (address == arbitration_state_address) {
            value = arbitration_state();
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    auto write32(
        std::uint32_t address,
        std::uint32_t value,
        GuestMemory& memory,
        InterruptController& interrupts,
        CdromController& cdrom,
        SpuMemoryTransfer& spu) noexcept -> MemoryAccess {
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
                    otc_dma_active_ = false;
                    if (dma_bus_owner_ == 6) dma_bus_owner_ = -1;
                    channels_[channel].chcr = value & otc_writable_bits;
                    channels_[channel].chcr |= 1U << 1U;
                    start_otc_dma_if_ready(interrupts);
                } else {
                    if (channel == 3U) {
                        cdrom_dma_active_ = false;
                        if (dma_bus_owner_ == 3) dma_bus_owner_ = -1;
                    }
                    if (channel == 4U) {
                        spu_dma_active_ = false;
                        if (dma_bus_owner_ == 4) dma_bus_owner_ = -1;
                    }
                    channels_[channel].chcr = value & 0x7FFFFFFFU;
                    if (channel == 5U) {
                        pio_dma_active_ = false;
                        if (dma_bus_owner_ == 5) dma_bus_owner_ = -1;
                        start_pio_dma_if_ready(interrupts);
                    }
                    if (channel < 2U) {
                        mdec_dma_active_[channel] = false;
                        if (dma_bus_owner_ == static_cast<int>(channel)) dma_bus_owner_ = -1;
                        start_mdec_dma_if_ready(channel, interrupts);
                    }
                    if (channel == 2U) {
                        gpu_dma_active_ = false;
                        if (dma_bus_owner_ == 2) dma_bus_owner_ = -1;
                        start_gpu_dma_if_ready(interrupts);
                    }
                    if (channel == 3U)
                        service_cdrom_dma(memory, interrupts, cdrom);
                    if (channel == 4U)
                        run_spu_dma_if_ready(memory, interrupts, spu);
                }
            } else {
                return MemoryAccess::unmapped;
            }
            return MemoryAccess::success;
        }
        if (address == dpcr_address) {
            dpcr_ = value;
            start_otc_dma_if_ready(interrupts);
            start_mdec_dma_if_ready(0U, interrupts);
            start_mdec_dma_if_ready(1U, interrupts);
            start_pio_dma_if_ready(interrupts);
            start_gpu_dma_if_ready(interrupts);
            service_cdrom_dma(memory, interrupts, cdrom);
            run_spu_dma_if_ready(memory, interrupts, spu);
            return MemoryAccess::success;
        }
        if (address == arbitration_state_address) return MemoryAccess::success;
        if (address == dicr_address) {
            const auto old_master = master_irq();
            constexpr std::uint32_t control_mask = 0x00FF003FU; // DICR bit 6 is hardwired to zero (DMA6 has no slices).
            constexpr std::uint32_t flag_mask = 0x7F000000U;
            dicr_control_ = (dicr_control_ & ~control_mask) | (value & control_mask);
            // Channel flags are write-one-to-clear; bit 15 is the bus-error/force flag.
            dicr_flags_ &= ~(value & flag_mask);
            dicr_bus_error_ = (value & (1U << 15U)) != 0U;
            update_irq(old_master, interrupts);
            return MemoryAccess::success;
        }
        return MemoryAccess::unmapped;
    }

    // Starts a pending CD-ROM request when its FIFO and channel state allow it.
    auto service_cdrom_dma(
        GuestMemory&, InterruptController& interrupts,
        CdromController& cdrom) noexcept -> void {
        if (!cdrom_dma_active_) start_cdrom_dma_if_ready(interrupts, cdrom);
    }

    auto service_spu_dma(
        GuestMemory& memory, InterruptController& interrupts,
        SpuMemoryTransfer& spu) noexcept -> void {
        run_spu_dma_if_ready(memory, interrupts, spu);
    }

    // One shared arbiter covers MDEC (DMA0/1), GPU (DMA2), CD-ROM (DMA3),
    // SPU (DMA4), expansion PIO (DMA5) and OTC (DMA6). Device readiness is
    // independent of bus ownership; only the selected channel consumes a grant.
    auto advance_dma_bus(
        GuestMemory& memory, InterruptController& interrupts,
        CdromController& cdrom, SpuMemoryTransfer& spu,
        std::uint32_t cycles) noexcept -> void {
        service_cdrom_dma(memory, interrupts, cdrom);
        service_spu_dma(memory, interrupts, spu);
        start_gpu_dma_if_ready(interrupts);
        start_mdec_dma_if_ready(0U, interrupts);
        start_mdec_dma_if_ready(1U, interrupts);
        start_pio_dma_if_ready(interrupts);
        if (!mdec_dma_active_[0] && !mdec_dma_active_[1] && !pio_dma_active_ &&
            !cdrom_dma_active_ && !spu_dma_active_ && !otc_dma_active_ &&
            !gpu_dma_active_) return;

        const bool cdrom_request_ready = cdrom_dma_active_ &&
            (dpcr_ & (1U << 15U)) != 0U &&
            cdrom.dma_data_available() >= sizeof(std::uint32_t);
        const bool spu_request_possible = spu_dma_active_ &&
            (dpcr_ & (1U << 19U)) != 0U &&
            ((spu_dma_ram_to_spu_ && spu.dma_write_enabled()) ||
             (!spu_dma_ram_to_spu_ && spu.dma_read_enabled()));
        const bool otc_request_ready = otc_dma_active_ &&
            (dpcr_ & (1U << 27U)) != 0U &&
            otc_dma_startup_cycles_remaining_ == 0U;
        const bool gpu_request_possible = gpu_dma_active_ &&
            (dpcr_ & (1U << 11U)) != 0U && gpu_sink_ != nullptr;
        const bool gpu_request_ready = gpu_request_possible &&
            gpu_dma_cpu_gap_cycles_remaining_ == 0U;
        const bool mdec_request_possible = mdec_dma_active_[0] || mdec_dma_active_[1];
        const bool pio_request_possible = pio_dma_active_;
        if (!cdrom_request_ready && !spu_request_possible &&
            !otc_request_ready && !gpu_request_ready && !mdec_request_possible &&
            !pio_request_possible) {
            // Device waits and the GPU's between-node CPU window advance
            // independently when no DMA channel currently requests the bus.
            auto skipped = cycles;
            if (spu_request_possible && spu_dma_bus_cycles_remaining_ == 0U &&
                spu_dma_request_wait_cycles_ != 0U &&
                skipped > spu_dma_request_wait_cycles_)
                skipped = spu_dma_request_wait_cycles_;
            if (gpu_request_possible && gpu_dma_cpu_gap_cycles_remaining_ != 0U &&
                skipped > gpu_dma_cpu_gap_cycles_remaining_)
                skipped = gpu_dma_cpu_gap_cycles_remaining_;
            if (otc_dma_active_ && otc_dma_startup_cycles_remaining_ != 0U &&
                skipped > otc_dma_startup_cycles_remaining_)
                skipped = otc_dma_startup_cycles_remaining_;
            if (skipped == 0U) return;
            if (spu_request_possible && spu_dma_bus_cycles_remaining_ == 0U)
                spu_dma_request_wait_cycles_ -= skipped;
            if (gpu_request_possible)
                gpu_dma_cpu_gap_cycles_remaining_ -= skipped;
            if (otc_dma_active_ && otc_dma_startup_cycles_remaining_ != 0U)
                otc_dma_startup_cycles_remaining_ -= skipped;
            cycles -= skipped;
            if (cycles == 0U) return;
        }

        for (std::uint32_t tick = 0U; tick < cycles; ++tick) {
            // SPU FIFO/DREQ latency is a device-side timer and does not own
            // the bus. A request becoming ready on this tick is arbitrated
            // on the following tick, preserving the full programmed wait.
            const bool spu_request_ready_at_tick_start =
                spu_dma_active_ && spu_dma_request_wait_cycles_ == 0U;
            const bool otc_request_ready_at_tick_start = otc_dma_active_ &&
                (dpcr_ & (1U << 27U)) != 0U &&
                otc_dma_startup_cycles_remaining_ == 0U;
            const bool gpu_request_ready_at_tick_start = gpu_dma_active_ &&
                (dpcr_ & (1U << 11U)) != 0U &&
                gpu_dma_cpu_gap_cycles_remaining_ == 0U;
            if (gpu_dma_active_ && gpu_dma_cpu_gap_cycles_remaining_ != 0U)
                --gpu_dma_cpu_gap_cycles_remaining_;
            if (otc_dma_active_ && otc_dma_startup_cycles_remaining_ != 0U)
                --otc_dma_startup_cycles_remaining_;
            if (spu_dma_active_ && spu_dma_bus_cycles_remaining_ == 0U &&
                spu_dma_request_wait_cycles_ != 0U) {
                --spu_dma_request_wait_cycles_;
            }

            // A granted DMA unit owns the bus until its word/block boundary.
            // Re-arbitration occurs only after that hardware-visible unit ends.
            if (dma_bus_owner_ == 5 && !pio_dma_request_ready()) {
                dma_bus_owner_ = -1;
            } else if ((dma_bus_owner_ == 0 || dma_bus_owner_ == 1) &&
                !mdec_dma_request_ready(static_cast<std::size_t>(dma_bus_owner_))) {
                dma_bus_owner_ = -1;
            } else if (dma_bus_owner_ == 3 &&
                ((dpcr_ & (1U << 15U)) == 0U ||
                 cdrom.dma_data_available() < sizeof(std::uint32_t))) {
                dma_bus_owner_ = -1;
            } else if (dma_bus_owner_ == 4 &&
                ((dpcr_ & (1U << 19U)) == 0U ||
                 (spu_dma_ram_to_spu_ && !spu.dma_write_enabled()) ||
                 (!spu_dma_ram_to_spu_ && !spu.dma_read_enabled()))) {
                dma_bus_owner_ = -1;
            } else if (dma_bus_owner_ == 6 &&
                (!otc_dma_active_ || (dpcr_ & (1U << 27U)) == 0U)) {
                dma_bus_owner_ = -1;
            } else if (dma_bus_owner_ == 2 &&
                (!gpu_dma_active_ || (dpcr_ & (1U << 11U)) == 0U)) {
                dma_bus_owner_ = -1;
            }

            std::uint8_t requesting_mask = 0U;
            for (std::size_t channel = 0U; channel < 2U; ++channel) {
                if (mdec_dma_request_ready(channel))
                    requesting_mask |= static_cast<std::uint8_t>(1U << channel);
            }
            if (pio_dma_request_ready())
                requesting_mask |= static_cast<std::uint8_t>(1U << 5U);
            if (cdrom_dma_active_ && (dpcr_ & (1U << 15U)) != 0U &&
                cdrom.dma_data_available() >= sizeof(std::uint32_t)) {
                requesting_mask |= static_cast<std::uint8_t>(1U << 3U);
            }
            if (spu_dma_active_ && (dpcr_ & (1U << 19U)) != 0U &&
                spu_request_ready_at_tick_start &&
                ((spu_dma_ram_to_spu_ && spu.dma_write_enabled()) ||
                 (!spu_dma_ram_to_spu_ && spu.dma_read_enabled()))) {
                requesting_mask |= static_cast<std::uint8_t>(1U << 4U);
            }
            if (otc_request_ready_at_tick_start)
                requesting_mask |= static_cast<std::uint8_t>(1U << 6U);
            if (gpu_request_ready_at_tick_start)
                requesting_mask |= static_cast<std::uint8_t>(1U << 2U);

            if (dma_bus_owner_ < 0)
                dma_bus_owner_ = select_priority_winner(dpcr_, requesting_mask, arbitration_ranks_);
            const auto winner = dma_bus_owner_;
            if (winner == 5) {
                advance_pio_dma_word(memory, interrupts);
            } else if (winner == 0 || winner == 1) {
                advance_mdec_dma_word(static_cast<std::size_t>(winner), memory, interrupts);
            } else if (winner == 2) {
                advance_gpu_dma_unit(memory, interrupts);
            } else if (winner == 3) {
                if (cdrom_dma_cycles_until_word_ == 0U)
                    cdrom_dma_cycles_until_word_ = cdrom_dma_word_cycles();
                --cdrom_dma_cycles_until_word_;
                if (cdrom_dma_cycles_until_word_ == 0U) {
                    auto& channel = channels_[3];
                    std::uint32_t data = 0U;
                    if (!cdrom.read_dma_word(data) ||
                        memory.write32(cdrom_dma_address_, data) != MemoryAccess::success) {
                        fail_transfer(interrupts);
                        channel.chcr &= ~(1U << 24U);
                        cdrom_dma_active_ = false;
                        dma_bus_owner_ = -1;
                    } else {
                        cdrom_dma_address_ = cdrom_dma_decrement_
                            ? ((cdrom_dma_address_ - 4U) & 0x00FFFFFFU)
                            : ((cdrom_dma_address_ + 4U) & 0x00FFFFFFU);
                        --cdrom_dma_words_remaining_;
                        if (cdrom_dma_words_remaining_ == 0U) {
                            channel.chcr &= ~(1U << 24U);
                            cdrom_dma_active_ = false;
                            dma_bus_owner_ = -1;
                            complete_channel(3U, interrupts);
                        } else {
                            cdrom_dma_cycles_until_word_ = cdrom_dma_word_cycles();
                            dma_bus_owner_ = -1;
                        }
                    }
                }
            } else if (winner == 6) {
                auto& channel = channels_[6];
                const auto next = otc_dma_words_remaining_ == 1U
                    ? 0x00FFFFFFU
                    : ((otc_dma_address_ - 4U) & 0x00FFFFFFU);
                if (memory.write32(otc_dma_address_, next) != MemoryAccess::success) {
                    fail_transfer(interrupts);
                    channel.chcr &= ~((1U << 24U) | (1U << 28U));
                    otc_dma_active_ = false;
                    dma_bus_owner_ = -1;
                } else {
                    otc_dma_address_ = (otc_dma_address_ - 4U) & 0x00FFFFFFU;
                    --otc_dma_words_remaining_;
                    // OTC transfers one word per granted clock; re-arbitrate
                    // at each word boundary so higher-priority requests win.
                    dma_bus_owner_ = -1;
                    if (otc_dma_words_remaining_ == 0U) {
                        channel.chcr &= ~((1U << 24U) | (1U << 28U));
                        otc_dma_active_ = false;
                        complete_channel(6U, interrupts);
                    }
                }
            } else if (winner == 4) {
                if (spu_dma_bus_cycles_remaining_ == 0U)
                    spu_dma_bus_cycles_remaining_ = spu_dma_bus_cycles_for_block();
                --spu_dma_bus_cycles_remaining_;
                if (spu_dma_bus_cycles_remaining_ == 0U) {
                    if (!transfer_spu_dma_block(memory, interrupts, spu)) continue;
                    if (spu_dma_blocks_remaining_ == 0U) {
                        auto& channel = channels_[4];
                        channel.chcr &= ~(1U << 24U);
                        channel.bcr &= 0x0000FFFFU;
                        spu_dma_active_ = false;
                        dma_bus_owner_ = -1;
                        complete_channel(4U, interrupts);
                    } else {
                        // DICR bit 4 requests an interrupt after every
                        // completed SyncMode 1 SPU block.
                        if ((dicr_control_ & (1U << 4U)) != 0U)
                            complete_channel(4U, interrupts);
                        // The next SPU request is delayed by FIFO drain and
                        // calibrated device overhead; its bus cost is separate.
                        spu_dma_request_wait_cycles_ =
                            spu_dma_block_words_ * 2U * spu_cycles_per_halfword +
                            spu_request_bus_overhead_cycles -
                            (spu_dma_ram_to_spu_ ? 3U : 0U);
                        dma_bus_owner_ = -1;
                    }
                }
            }
            // Every completed grant updates the global age order. The next
            // pick among equal-priority requests goes to the longest-waiting
            // channel, including channels served in earlier transfers.
            if (winner >= 0 && dma_bus_owner_ != winner)
                record_arbitration_grant(arbitration_ranks_,
                    static_cast<std::size_t>(winner));
        }
    }

    auto reset() noexcept -> void {
        for (auto& channel : channels_) channel = {};
        dpcr_ = 0x07654321U;
        dicr_control_ = 0U;
        dicr_flags_ = 0U;
        dicr_bus_error_ = false;
        cdrom_dma_active_ = false;
        mdec_dma_active_[0] = false;
        mdec_dma_active_[1] = false;
        pio_dma_active_ = false;
        pio_dma_address_ = 0U;
        pio_dma_words_remaining_ = 0U;
        mdec_dma_address_[0] = 0U;
        mdec_dma_address_[1] = 0U;
        mdec_dma_words_remaining_[0] = 0U;
        mdec_dma_words_remaining_[1] = 0U;
        mdec_dma_request_block_words_[0] = 0U;
        mdec_dma_request_block_words_[1] = 0U;
        mdec_dma_request_block_words_remaining_[0] = 0U;
        mdec_dma_request_block_words_remaining_[1] = 0U;
        otc_dma_active_ = false;
        otc_dma_startup_cycles_remaining_ = 0U;
        otc_dma_address_ = 0U;
        otc_dma_words_remaining_ = 0U;
        gpu_dma_active_ = false;
        gpu_dma_node_address_ = 0U;
        gpu_dma_node_next_ = 0x00FFFFFFU;
        gpu_dma_node_words_remaining_ = 0U;
        gpu_dma_node_word_index_ = 0U;
        gpu_dma_total_words_ = 0U;
        gpu_dma_nodes_ = 0U;
        gpu_dma_node_overhead_remaining_ = 0U;
        gpu_dma_cpu_gap_cycles_remaining_ = 0U;
        gpu_dma_node_loaded_ = false;
        dma_bus_owner_ = -1;
        arbitration_ranks_ = reset_arbitration_ranks();
        cdrom_dma_address_ = 0U;
        cdrom_dma_words_remaining_ = 0U;
        cdrom_dma_cycles_until_word_ = 0U;
        cdrom_dma_decrement_ = false;
        cdrom_dev5_delay_ = cdrom_dev5_bios;
        spu_dma_active_ = false;
        spu_dma_ram_to_spu_ = false;
        spu_dma_decrement_ = false;
        spu_dma_block_words_ = 0U;
        spu_dma_blocks_remaining_ = 0U;
        spu_dma_request_wait_cycles_ = 0U;
        spu_dma_bus_cycles_remaining_ = 0U;
        spu_dev4_delay_ = 0x200931E1U;
        spu_com_delay_ = 0x00001325U;
    }

private:
    struct Channel final {
        std::uint32_t madr{};
        std::uint32_t bcr{};
        std::uint32_t chcr{};
    };

    static constexpr std::uint32_t otc_writable_bits =
        (1U << 24U) | (1U << 28U) | (1U << 30U);

    [[nodiscard]] auto spu_dma_bus_cycles_for_block() const noexcept
        -> std::uint32_t {
        // DEV4 bit 30 is unused on PS1 hardware. DMA always uses the
        // configured 8- or 16-bit bus width; SPU words therefore require
        // four or two bus strobes respectively.
        const auto bus_16bit = (spu_dev4_delay_ & (1U << 12U)) != 0U;
        const auto strobes_per_word = bus_16bit ? 2U : 4U;
        const auto strobe_count = spu_dma_block_words_ * strobes_per_word;
        const auto write_extra = spu_dma_ram_to_spu_ ? 3U : 0U;

        if ((spu_dev4_delay_ & (1U << 29U)) != 0U) {
            // DMA override: /WR or /RD is active for N+1 clocks, with
            // one clock between strobes. The block keeps /CS asserted.
            const auto override_n = (spu_dev4_delay_ >> 24U) & 0x0FU;
            return strobe_count * (override_n + 2U) + write_extra;
        }

        // Normal DEV4 timing follows the documented first-access (1ST) and
        // sequential-access (SEQ) model. COM0 contributes recovery; COM1 is
        // the write hold period, COM2 the read floating period, and COM3
        // imposes the minimum strobe setup time.
        const auto delay_nibble = spu_dma_ram_to_spu_
            ? (spu_dev4_delay_ & 0x0FU)
            : ((spu_dev4_delay_ >> 4U) & 0x0FU);
        const auto access_time = delay_nibble + 1U;
        const auto com0 = spu_com_delay_ & 0x0FU;
        const auto com1 = (spu_com_delay_ >> 4U) & 0x0FU;
        const auto com2 = (spu_com_delay_ >> 8U) & 0x0FU;
        const auto com3 = (spu_com_delay_ >> 12U) & 0x0FU;
        const bool use_com0 = (spu_dev4_delay_ & (1U << 8U)) != 0U;
        const bool use_direction_phase = (spu_dev4_delay_ &
            (1U << (spu_dma_ram_to_spu_ ? 9U : 10U))) != 0U;
        const bool use_com3 = (spu_dev4_delay_ & (1U << 11U)) != 0U;

        std::uint32_t first_access = 0U;
        std::uint32_t sequential_access = 0U;
        std::uint32_t minimum_strobe = 0U;
        if (use_com0 && com0 != 0U) {
            first_access += com0 - 1U;
            sequential_access += com0 - 1U;
        }
        if (use_direction_phase) {
            const auto phase = spu_dma_ram_to_spu_ ? com1 : com2;
            first_access += phase;
            sequential_access += phase;
        }
        if (use_com3) minimum_strobe = com3;
        if (first_access < 6U) ++first_access;
        first_access += access_time + 2U;
        sequential_access += access_time + 2U;
        if (first_access < minimum_strobe + 6U)
            first_access = minimum_strobe + 6U;
        if (sequential_access < minimum_strobe + 2U)
            sequential_access = minimum_strobe + 2U;

        return first_access + (strobe_count - 1U) * sequential_access +
            write_extra;
    }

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
    }

    auto complete_channel(
        std::size_t channel, InterruptController& interrupts) noexcept -> void {
        const auto old_master = master_irq();
        const auto channel_mask = 1U << (16U + static_cast<unsigned>(channel));
        const auto channel_flag = 1U << (24U + static_cast<unsigned>(channel));
        if ((dicr_control_ & channel_mask) != 0U) {
            dicr_flags_ |= channel_flag;
        }
        update_irq(old_master, interrupts);
    }

    auto fail_transfer(InterruptController& interrupts) noexcept -> void {
        const auto old_master = master_irq();
        dicr_bus_error_ = true;
        update_irq(old_master, interrupts);
    }

    [[nodiscard]] auto pio_dma_request_ready() const noexcept -> bool {
        if (!pio_dma_active_ || pio_dma_endpoint_ == nullptr ||
            !channel_enabled(dpcr_, 5U)) return false;
        return (channels_[5].chcr & 1U) != 0U
            ? pio_dma_endpoint_->can_accept_input()
            : pio_dma_endpoint_->has_output();
    }

    auto start_pio_dma_if_ready(InterruptController& interrupts) noexcept -> void {
        if (pio_dma_active_ || pio_dma_endpoint_ == nullptr) return;
        auto& state = channels_[5];
        constexpr std::uint32_t busy = 1U << 24U;
        constexpr std::uint32_t force_start = 1U << 28U;
        constexpr std::uint32_t sync_mask = 3U << 9U;
        if ((state.chcr & busy) == 0U || !channel_enabled(dpcr_, 5U)) return;
        if ((state.chcr & sync_mask) != 0U) {
            fail_transfer(interrupts);
            state.chcr &= ~(busy | force_start);
            return;
        }
        if ((state.chcr & force_start) == 0U) return;
        const auto count = state.bcr & 0xFFFFU;
        const auto words = count == 0U ? 0x10000U : count;
        if (words > max_pio_dma_words) {
            fail_transfer(interrupts);
            state.chcr &= ~(busy | force_start);
            return;
        }
        state.chcr &= ~force_start;
        pio_dma_address_ = state.madr & 0x00FFFFFFU;
        pio_dma_words_remaining_ = words;
        pio_dma_active_ = true;
    }

    auto advance_pio_dma_word(
        GuestMemory& memory, InterruptController& interrupts) noexcept -> void {
        if (pio_dma_endpoint_ == nullptr) return;
        auto& state = channels_[5];
        std::uint32_t word = 0U;
        const bool ram_to_pio = (state.chcr & 1U) != 0U;
        const bool success = ram_to_pio
            ? (memory.read32(pio_dma_address_, word) == MemoryAccess::success &&
               pio_dma_endpoint_->write_input(word))
            : (pio_dma_endpoint_->read_output(word) &&
               memory.write32(pio_dma_address_, word) == MemoryAccess::success);
        if (!success) {
            fail_transfer(interrupts);
            state.chcr &= ~(1U << 24U);
            pio_dma_active_ = false;
            dma_bus_owner_ = -1;
            return;
        }
        pio_dma_address_ = (state.chcr & (1U << 1U)) != 0U
            ? ((pio_dma_address_ - 4U) & 0x00FFFFFFU)
            : ((pio_dma_address_ + 4U) & 0x00FFFFFFU);
        state.madr = pio_dma_address_;
        --pio_dma_words_remaining_;
        dma_bus_owner_ = -1;
        if (pio_dma_words_remaining_ == 0U) {
            state.chcr &= ~((1U << 24U) | (1U << 28U));
            pio_dma_active_ = false;
            complete_channel(5U, interrupts);
        }
    }

    [[nodiscard]] auto mdec_dma_request_ready(std::size_t channel) const noexcept -> bool {
        if (channel > 1U || !mdec_dma_active_[channel] ||
            mdec_dma_endpoint_ == nullptr ||
            !channel_enabled(dpcr_, channel)) return false;
        if (channel == 1U &&
            (channels_[1].chcr & (3U << 9U)) == (1U << 9U)) {
            // Once DREQ1 starts a request-mode block, the rest of that
            // programmed block remains eligible while FIFO data is readable,
            // even if the request signal itself has deasserted.
            return mdec_dma_request_block_words_remaining_[1] != 0U
                ? mdec_dma_endpoint_->has_output()
                : mdec_dma_endpoint_->has_output_request();
        }
        return channel == 0U
            ? mdec_dma_endpoint_->can_accept_input()
            : mdec_dma_endpoint_->has_output();
    }

    auto start_mdec_dma_if_ready(
        std::size_t channel, InterruptController& interrupts) noexcept -> void {
        if (channel > 1U || mdec_dma_active_[channel] ||
            mdec_dma_endpoint_ == nullptr) return;
        auto& state = channels_[channel];
        constexpr std::uint32_t busy = 1U << 24U;
        constexpr std::uint32_t force_start = 1U << 28U;
        constexpr std::uint32_t sync_mask = 3U << 9U;
        constexpr std::uint32_t manual = 0U;
        constexpr std::uint32_t request = 1U << 9U;
        if ((state.chcr & busy) == 0U || !channel_enabled(dpcr_, channel)) return;

        const auto mode = state.chcr & sync_mask;
        if (mode != manual && mode != request) {
            fail_transfer(interrupts);
            state.chcr &= ~(busy | force_start);
            return;
        }
        const bool ram_to_mdec = (state.chcr & 1U) != 0U;
        if (ram_to_mdec != (channel == 0U)) {
            fail_transfer(interrupts);
            state.chcr &= ~(busy | force_start);
            return;
        }
        if (mode == manual && (state.chcr & force_start) == 0U) return;

        std::uint64_t words = 0U;
        if (mode == manual) {
            const auto count = state.bcr & 0xFFFFU;
            words = count == 0U ? 0x10000ULL : count;
        } else {
            const auto block_words_field = state.bcr & 0xFFFFU;
            const auto block_count_field = state.bcr >> 16U;
            const auto block_words = block_words_field == 0U
                ? 0x10000ULL : block_words_field;
            const auto block_count = block_count_field == 0U
                ? 0x10000ULL : block_count_field;
            words = block_words * block_count;
        }
        if (words == 0U || words > max_mdec_dma_words) {
            fail_transfer(interrupts);
            state.chcr &= ~(busy | force_start);
            return;
        }
        state.chcr &= ~force_start;
        mdec_dma_address_[channel] = state.madr & 0x00FFFFFFU;
        mdec_dma_words_remaining_[channel] = static_cast<std::uint32_t>(words);
        mdec_dma_request_block_words_[channel] =
            mode == request
                ? static_cast<std::uint32_t>((state.bcr & 0xFFFFU) == 0U
                    ? 0x10000U : (state.bcr & 0xFFFFU))
                : 0U;
        mdec_dma_request_block_words_remaining_[channel] = 0U;
        mdec_dma_active_[channel] = true;
    }

    auto advance_mdec_dma_word(
        std::size_t channel, GuestMemory& memory,
        InterruptController& interrupts) noexcept -> void {
        if (channel > 1U || mdec_dma_endpoint_ == nullptr) return;
        auto& state = channels_[channel];
        const bool request_mode = (state.chcr & (3U << 9U)) == (1U << 9U);
        if (request_mode &&
            mdec_dma_request_block_words_remaining_[channel] == 0U)
            mdec_dma_request_block_words_remaining_[channel] =
                mdec_dma_request_block_words_[channel];
        std::uint32_t word = 0U;
        std::uint8_t output_block = 0xFFU;
        const bool success = channel == 0U
            ? (memory.read32(mdec_dma_address_[channel], word) == MemoryAccess::success &&
               mdec_dma_endpoint_->write_input(word))
            : (mdec_dma_endpoint_->read_output_with_block(word, output_block) &&
               memory.write32(mdec_dma_address_[channel], word) == MemoryAccess::success);
        // Preserve the block tag at the DMA1 boundary. Destination placement
        // remains linear until hardware address-stepping evidence is available.
        (void)output_block;
        if (!success) {
            fail_transfer(interrupts);
            state.chcr &= ~((1U << 24U) | (1U << 28U));
            mdec_dma_active_[channel] = false;
            mdec_dma_request_block_words_remaining_[channel] = 0U;
            dma_bus_owner_ = -1;
            return;
        }

        const bool decrement = (state.chcr & (1U << 1U)) != 0U;
        mdec_dma_address_[channel] = decrement
            ? ((mdec_dma_address_[channel] - 4U) & 0x00FFFFFFU)
            : ((mdec_dma_address_[channel] + 4U) & 0x00FFFFFFU);
        state.madr = mdec_dma_address_[channel];
        --mdec_dma_words_remaining_[channel];
        if (request_mode &&
            mdec_dma_request_block_words_remaining_[channel] != 0U)
            --mdec_dma_request_block_words_remaining_[channel];
        dma_bus_owner_ = -1;
        if (mdec_dma_words_remaining_[channel] != 0U && request_mode &&
            mdec_dma_request_block_words_remaining_[channel] == 0U &&
            (dicr_control_ & (1U << channel)) != 0U) {
            // DICR bit 0/1 requests an interrupt at each completed
            // SyncMode 1 block, not at each individual word.
            complete_channel(channel, interrupts);
        }
        if (mdec_dma_words_remaining_[channel] == 0U) {
            state.chcr &= ~((1U << 24U) | (1U << 28U));
            mdec_dma_active_[channel] = false;
            mdec_dma_request_block_words_remaining_[channel] = 0U;
            complete_channel(channel, interrupts);
        }
    }

    auto start_otc_dma_if_ready(InterruptController&) noexcept -> void {
        auto& otc = channels_[6];
        constexpr std::uint32_t busy = 1U << 24U;
        constexpr std::uint32_t force_start = 1U << 28U;
        constexpr std::uint32_t otc_enable = 1U << 27U;
        if (otc_dma_active_ ||
            (otc.chcr & (busy | force_start)) != (busy | force_start) ||
            (dpcr_ & otc_enable) == 0U) return;

        const auto count_field = otc.bcr & 0xFFFFU;
        otc_dma_words_remaining_ = count_field == 0U ? 0x10000U : count_field;
        otc_dma_address_ = otc.madr & 0x00FFFFFFU;
        otc_dma_startup_cycles_remaining_ = 3U;
        otc_dma_active_ = true;
    }

    auto start_cdrom_dma_if_ready(
        InterruptController& interrupts, CdromController& cdrom) noexcept -> void {
        auto& channel = channels_[3];
        constexpr std::uint32_t start_busy = 1U << 24U;
        constexpr std::uint32_t decrement_step = 1U << 1U;
        constexpr std::uint32_t sync_mode_mask = 3U << 9U;
        constexpr std::uint32_t manual_mode = 0U;
        constexpr std::uint32_t force_start = 1U << 28U;
        constexpr std::uint32_t cdrom_enable = 1U << 15U;

        if ((channel.chcr & start_busy) == 0U ||
            (dpcr_ & cdrom_enable) == 0U) return;

        if ((channel.chcr & 1U) != 0U ||
            (channel.chcr & sync_mode_mask) != manual_mode) {
            fail_transfer(interrupts);
            channel.chcr &= ~start_busy;
            return;
        }
        // CD-ROM does not assert DMA DREQ. The normal channel-3 setup is
        // manual sync mode with bit 28 forcing the transfer to begin.
        if ((channel.chcr & force_start) == 0U) return;

        const auto count_field = channel.bcr & 0xFFFFU;
        const std::uint64_t words =
            count_field == 0U ? 0x10000U : count_field;
        if (words > max_cdrom_dma_words) {
            fail_transfer(interrupts);
            channel.chcr &= ~(start_busy | force_start);
            return;
        }

        if (cdrom.dma_data_available() < sizeof(std::uint32_t)) return;
        channel.chcr &= ~force_start;
        cdrom_dma_active_ = true;
        cdrom_dma_address_ = channel.madr & 0x00FFFFFFU;
        cdrom_dma_words_remaining_ = static_cast<std::uint32_t>(words);
        cdrom_dma_decrement_ = (channel.chcr & decrement_step) != 0U;
        cdrom_dma_cycles_until_word_ = cdrom_dma_word_cycles();
    }

    auto run_spu_dma_if_ready(
        GuestMemory&, InterruptController& interrupts,
        SpuMemoryTransfer& spu) noexcept -> void {
        if (spu_dma_active_) return;
        auto& channel = channels_[4];
        constexpr std::uint32_t start_busy = 1U << 24U;
        constexpr std::uint32_t from_ram = 1U;
        constexpr std::uint32_t decrement_step = 1U << 1U;
        constexpr std::uint32_t sync_mode_mask = 3U << 9U;
        constexpr std::uint32_t block_mode = 1U << 9U;
        constexpr std::uint32_t spu_enable = 1U << 19U;
        constexpr std::uint64_t max_words = 1U << 20U;

        if ((channel.chcr & start_busy) == 0U || (dpcr_ & spu_enable) == 0U)
            return;
        if ((channel.chcr & sync_mode_mask) != block_mode) {
            fail_transfer(interrupts);
            channel.chcr &= ~start_busy;
            return;
        }

        // DMA4 uses 16-word-or-smaller blocks. BA is the number of blocks;
        // zero in either BCR half is the hardware's 65536 encoding.
        const auto block_words_field = channel.bcr & 0xFFFFU;
        const auto block_count_field = channel.bcr >> 16U;
        const std::uint64_t block_words =
            block_words_field == 0U ? 0x10000ULL : block_words_field;
        const std::uint64_t block_count =
            block_count_field == 0U ? 0x10000ULL : block_count_field;
        const auto words = block_words * block_count;
        if (block_words > 16U || words > max_words) {
            fail_transfer(interrupts);
            channel.chcr &= ~start_busy;
            return;
        }

        const bool ram_to_spu = (channel.chcr & from_ram) != 0U;
        if ((ram_to_spu && !spu.dma_write_enabled()) ||
            (!ram_to_spu && !spu.dma_read_enabled())) {
            // Device-side ATTR may be programmed after CHCR. Keep the
            // request pending until the matching direction is selected.
            return;
        }

        spu_dma_active_ = true;
        spu_dma_ram_to_spu_ = ram_to_spu;
        spu_dma_decrement_ = (channel.chcr & decrement_step) != 0U;
        spu_dma_block_words_ = static_cast<std::uint32_t>(block_words);
        spu_dma_blocks_remaining_ = static_cast<std::uint32_t>(block_count);
        // The measured first-block latency includes the first block's
        // bus occupancy; subsequent FIFO/DREQ waits are tracked separately.
        spu_dma_request_wait_cycles_ = 0U;
        spu_dma_bus_cycles_remaining_ = spu_initial_request_cycles;
    }

    auto transfer_spu_dma_block(
        GuestMemory& memory, InterruptController& interrupts,
        SpuMemoryTransfer& spu) noexcept -> bool {
        auto& channel = channels_[4];
        auto address = channel.madr & 0x00FFFFFFU;
        for (std::uint32_t i = 0U; i < spu_dma_block_words_; ++i) {
            std::uint32_t data = 0U;
            if (spu_dma_ram_to_spu_) {
                if (memory.read32(address, data) != MemoryAccess::success ||
                    !spu.dma_write_word(data)) {
                    fail_transfer(interrupts);
                    channel.chcr &= ~(1U << 24U);
                    spu_dma_active_ = false;
                    dma_bus_owner_ = -1;
                    return false;
                }
            } else {
                if (!spu.dma_read_word(data) ||
                    memory.write32(address, data) != MemoryAccess::success) {
                    fail_transfer(interrupts);
                    channel.chcr &= ~(1U << 24U);
                    spu_dma_active_ = false;
                    return false;
                }
                spu.advance_dma_read_address();
            }
            address = spu_dma_decrement_
                ? ((address - 4U) & 0x00FFFFFFU)
                : ((address + 4U) & 0x00FFFFFFU);
        }
        channel.madr = address;
        if (spu_dma_blocks_remaining_ != 0U) --spu_dma_blocks_remaining_;
        // BA is decremented after every completed block; BS is retained.
        channel.bcr = (channel.bcr & 0x0000FFFFU) |
            (spu_dma_blocks_remaining_ << 16U);
        return true;
    }

    auto start_gpu_dma_if_ready(InterruptController& interrupts) noexcept -> void {
        auto& gpu = channels_[2];
        constexpr std::uint32_t start_busy = 1U << 24U;
        constexpr std::uint32_t direction_from_ram = 1U;
        constexpr std::uint32_t linked_list_mode = 2U << 9U;
        constexpr std::uint32_t mode_mask = 3U << 9U;
        constexpr std::uint32_t gpu_enable = 1U << 11U;
        constexpr std::uint32_t terminal = 0x00FFFFFFU;

        if (gpu_dma_active_ || (gpu.chcr & start_busy) == 0U ||
            (dpcr_ & gpu_enable) == 0U) return;
        if ((gpu.chcr & 1U) != direction_from_ram ||
            (gpu.chcr & mode_mask) != linked_list_mode || gpu_sink_ == nullptr) {
            fail_transfer(interrupts);
            gpu.chcr &= ~start_busy;
            return;
        }

        gpu_dma_node_address_ = gpu.madr & 0x00FFFFFFU;
        if (gpu_dma_node_address_ == terminal) {
            gpu.chcr &= ~start_busy;
            complete_channel(2U, interrupts);
            return;
        }
        gpu_dma_active_ = true;
        gpu_dma_node_next_ = terminal;
        gpu_dma_node_words_remaining_ = 0U;
        gpu_dma_node_word_index_ = 0U;
        gpu_dma_total_words_ = 0U;
        gpu_dma_nodes_ = 0U;
        gpu_dma_node_overhead_remaining_ = 0U;
        gpu_dma_cpu_gap_cycles_remaining_ = 0U;
        gpu_dma_node_loaded_ = false;
    }

    auto advance_gpu_dma_unit(
        GuestMemory& memory, InterruptController& interrupts) noexcept -> void {
        auto& gpu = channels_[2];
        constexpr std::uint32_t terminal = 0x00FFFFFFU;
        const auto fail_gpu_transfer = [&]() noexcept {
            fail_transfer(interrupts);
            gpu.chcr &= ~(1U << 24U);
            gpu_dma_active_ = false;
            gpu_dma_node_loaded_ = false;
            dma_bus_owner_ = -1;
        };

        if (!gpu_dma_node_loaded_) {
            if (++gpu_dma_nodes_ > max_gpu_linked_list_nodes ||
                (gpu_dma_node_address_ & 3U) != 0U ||
                gpu_dma_node_address_ > 0x00FFFFFCU) {
                fail_gpu_transfer();
                return;
            }
            std::uint32_t header = 0U;
            if (memory.read32(gpu_dma_node_address_, header) != MemoryAccess::success) {
                fail_gpu_transfer();
                return;
            }
            const auto word_count = header >> 24U;
            const auto next = header & 0x00FFFFFFU;
            if (word_count > max_gpu_linked_list_words - gpu_dma_total_words_ ||
                (next != terminal && (next & 3U) != 0U)) {
                fail_gpu_transfer();
                return;
            }
            gpu_dma_total_words_ += word_count;
            gpu_dma_node_next_ = next;
            gpu_dma_node_words_remaining_ = word_count;
            gpu_dma_node_word_index_ = 0U;
            gpu_dma_node_overhead_remaining_ = gpu_linked_list_node_overhead_cycles;
            gpu_dma_node_loaded_ = true;
        }

        if (gpu_dma_node_overhead_remaining_ != 0U) {
            --gpu_dma_node_overhead_remaining_;
            if (gpu_dma_node_overhead_remaining_ != 0U ||
                gpu_dma_node_words_remaining_ != 0U) return;
        } else if (gpu_dma_node_words_remaining_ != 0U) {
            const auto data_address =
                static_cast<std::uint64_t>(gpu_dma_node_address_) + 4ULL +
                static_cast<std::uint64_t>(gpu_dma_node_word_index_) * 4ULL;
            if (data_address > 0x00FFFFFCULL) {
                fail_gpu_transfer();
                return;
            }
            std::uint32_t command = 0U;
            if (memory.read32(static_cast<std::uint32_t>(data_address), command) !=
                    MemoryAccess::success ||
                gpu_sink_->write_gp0(command) != MemoryAccess::success) {
                fail_gpu_transfer();
                return;
            }
            ++gpu_dma_node_word_index_;
            --gpu_dma_node_words_remaining_;
            if (gpu_dma_node_words_remaining_ != 0U) return;
        }

        gpu_dma_node_address_ = gpu_dma_node_next_;
        gpu_dma_node_loaded_ = false;
        gpu_dma_node_word_index_ = 0U;
        gpu_dma_node_overhead_remaining_ = 0U;
        dma_bus_owner_ = -1;
        if (gpu_dma_node_address_ == terminal) {
            gpu.chcr &= ~(1U << 24U);
            gpu_dma_active_ = false;
            complete_channel(2U, interrupts);
        } else {
            // DICR bit 2 requests a channel interrupt at each completed
            // linked-list node, in addition to the final-list completion.
            if ((dicr_control_ & (1U << 2U)) != 0U)
                complete_channel(2U, interrupts);
            // The PS1 allows the CPU to run between linked-list nodes.
            gpu_dma_cpu_gap_cycles_remaining_ = gpu_dma_cpu_gap_cycles;
        }
    }

    Channel channels_[7]{};
    bool mdec_dma_active_[2]{};
    bool pio_dma_active_{};
    std::uint32_t pio_dma_address_{};
    std::uint32_t pio_dma_words_remaining_{};
    std::uint32_t mdec_dma_address_[2]{};
    std::uint32_t mdec_dma_words_remaining_[2]{};
    std::uint32_t mdec_dma_request_block_words_[2]{};
    std::uint32_t mdec_dma_request_block_words_remaining_[2]{};
    std::uint32_t dpcr_{0x07654321U};
    std::uint32_t dicr_control_{};
    std::uint32_t dicr_flags_{};
    bool dicr_bus_error_{};
    int dma_bus_owner_{-1};
    ArbitrationRanks arbitration_ranks_{reset_arbitration_ranks()};
    bool otc_dma_active_{};
    std::uint32_t otc_dma_startup_cycles_remaining_{};
    std::uint32_t otc_dma_address_{};
    std::uint32_t otc_dma_words_remaining_{};
    bool gpu_dma_active_{};
    std::uint32_t gpu_dma_node_address_{};
    std::uint32_t gpu_dma_node_next_{0x00FFFFFFU};
    std::uint32_t gpu_dma_node_words_remaining_{};
    std::uint32_t gpu_dma_node_word_index_{};
    std::uint32_t gpu_dma_total_words_{};
    std::uint32_t gpu_dma_nodes_{};
    std::uint32_t gpu_dma_node_overhead_remaining_{};
    std::uint32_t gpu_dma_cpu_gap_cycles_remaining_{};
    bool gpu_dma_node_loaded_{};
    bool cdrom_dma_active_{};
    std::uint32_t cdrom_dma_address_{};
    std::uint32_t cdrom_dma_words_remaining_{};
    std::uint32_t cdrom_dma_cycles_until_word_{};
    bool cdrom_dma_decrement_{};
    std::uint32_t cdrom_dev5_delay_{cdrom_dev5_bios};
    bool spu_dma_active_{};
    bool spu_dma_ram_to_spu_{};
    bool spu_dma_decrement_{};
    std::uint32_t spu_dma_block_words_{};
    std::uint32_t spu_dma_blocks_remaining_{};
    std::uint32_t spu_dma_request_wait_cycles_{};
    std::uint32_t spu_dma_bus_cycles_remaining_{};
    std::uint32_t spu_dev4_delay_{0x200931E1U};
    std::uint32_t spu_com_delay_{0x00001325U};
    GpuDmaSink* gpu_sink_{};
    MdecDmaEndpoint* mdec_dma_endpoint_{};
    PioDmaEndpoint* pio_dma_endpoint_{};
};

} // namespace nemesis::mips
