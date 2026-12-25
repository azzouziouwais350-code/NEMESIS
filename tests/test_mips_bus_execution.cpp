#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/instruction_cache.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/pio_dma_endpoint.hpp>
#include <nemesis/mips/mdec_dma_endpoint.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_write_buffer.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace {
constexpr auto i_type(
    std::uint32_t opcode, std::uint32_t rs, std::uint32_t rt,
    std::uint16_t immediate) noexcept -> std::uint32_t {
    return (opcode << 26U) | (rs << 21U) | (rt << 16U) | immediate;
}

class BusExecutionGpuSink final : public nemesis::mips::GpuDmaSink {
public:
    [[nodiscard]] auto write_gp0(std::uint32_t value) noexcept
        -> nemesis::mips::MemoryAccess override {
        if (count >= words.size()) return nemesis::mips::MemoryAccess::unmapped;
        words[count++] = value;
        return nemesis::mips::MemoryAccess::success;
    }
    std::array<std::uint32_t, 2U> words{};
    std::size_t count{};
};

class BusExecutionPioEndpoint final : public nemesis::mips::PioDmaEndpoint {
public:
    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        return input_count < input_words.size();
    }
    [[nodiscard]] auto write_input(std::uint32_t value) noexcept -> bool override {
        if (!can_accept_input()) return false;
        input_words[input_count++] = value;
        return true;
    }
    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return false;
    }
    [[nodiscard]] auto read_output(std::uint32_t&) noexcept -> bool override {
        return false;
    }
    std::array<std::uint32_t, 4U> input_words{};
    std::size_t input_count{};
};

class BusExecutionMdecEndpoint final : public nemesis::mips::MdecDmaEndpoint {
public:
    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        return input_count < input_words.size();
    }
    [[nodiscard]] auto write_input(std::uint32_t value) noexcept -> bool override {
        if (!can_accept_input()) return false;
        input_words[input_count++] = value;
        return true;
    }
    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return false;
    }
    [[nodiscard]] auto read_output(std::uint32_t&) noexcept -> bool override {
        return false;
    }
    std::array<std::uint32_t, 4U> input_words{};
    std::size_t input_count{};
};

class CacheFlushSectorSource final : public nemesis::mips::CdromSectorSource {
public:
    [[nodiscard]] auto read_user_data_sector(
        std::uint32_t lba, std::span<std::uint8_t> destination) noexcept
        -> bool override {
        if (lba != 150U || destination.size() != 2048U) return false;
        std::fill(destination.begin(), destination.end(), 0U);
        // ADDIU r1, r0, 2: DMA replaces the previously cached instruction.
        destination[0] = 0x02U;
        destination[1] = 0x00U;
        destination[2] = 0x01U;
        destination[3] = 0x24U;
        return true;
    }
};

}

auto test_mips_bus_execution() -> bool {
    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "MIPS bus execution failure at line %d\n", line);
        return false;
    };
    using namespace nemesis::mips;
    const auto step_until_complete = [](CpuState& cpu, PsxBus& bus) noexcept {
        auto result = step_instruction(cpu, bus);
        std::uint32_t waits = 0U;
        while (result == StepResult::waiting && waits < 8192U) {
            ++waits;
            result = step_instruction(cpu, bus);
        }
        return result;
    };
    // The data-memory classifier must match GuestMemory::translate exactly:
    // KUSEG and KSEG0 scratchpad are valid, while KSEG1 is not.
    if (!GuestMemory::is_scratchpad_address(0x1F800100U) ||
        !GuestMemory::is_scratchpad_address(0x9F800100U) ||
        GuestMemory::is_scratchpad_address(0xBF800100U) ||
        GuestMemory::is_scratchpad_address(0x1F800400U) ||
        GuestMemory::is_scratchpad_address(0x9F801000U) ||
        GuestMemory::is_scratchpad_address(0xDF800100U) ||
        !GuestMemory::is_main_ram_address(0x00000000U) ||
        !GuestMemory::is_main_ram_address(0x80200000U) ||
        !GuestMemory::is_main_ram_address(0xA0400000U))
        return fail(__LINE__);

    GuestMemory mapping_probe{};
    std::uint32_t mapped_value = 0U;
    if (mapping_probe.write32(0x1F800100U, 0x1234ABCDU) != MemoryAccess::success ||
        mapping_probe.read32(0x9F800100U, mapped_value) != MemoryAccess::success ||
        mapped_value != 0x1234ABCDU ||
        mapping_probe.read32(0xBF800100U, mapped_value) != MemoryAccess::unmapped)
        return fail(__LINE__);

    constexpr std::uint32_t code = 0x80010000U;
    constexpr std::uint32_t i_stat = 0x1F801070U;
    constexpr std::uint32_t i_mask = 0x1F801074U;
    constexpr std::uint32_t vblank = 1U;

    // DCIC store-discard must stop ordinary CPU stores before they reach
    // either scratchpad RAM or a mapped I/O device.
    {
        constexpr std::uint32_t store_code = code + 0x800U;
        constexpr std::uint32_t scratchpad = 0x1F800100U;
        constexpr std::uint32_t scratch_initial = 0x13579BDFU;
        constexpr std::uint32_t store_value = 0x2468ACE0U;
        constexpr std::array<std::uint32_t, 2U> discard_bits{
            1U << 12U, 1U << 13U};

        PsxBus scratch_bus{};
        CpuState scratch_cpu{};
        for (std::size_t i = 0U; i < discard_bits.size(); ++i) {
            const auto instruction_address = store_code +
                static_cast<std::uint32_t>(i * 4U);
            if (scratch_bus.write32(scratchpad, scratch_initial) !=
                    MemoryAccess::success ||
                scratch_bus.write32(instruction_address,
                    i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
                return fail(__LINE__);
            scratch_cpu.reset();
            scratch_cpu.set_pc(instruction_address);
            scratch_cpu.set_next_pc(instruction_address + 4U);
            scratch_cpu.write_gpr(1U, scratchpad);
            scratch_cpu.write_gpr(2U, store_value);
            scratch_cpu.write_cop0(cop0_dcic, discard_bits[i]);
            scratch_cpu.instruction_cache().invalidate(instruction_address);
            std::uint32_t observed = 0U;
            if (step_instruction(scratch_cpu, scratch_bus) != StepResult::executed ||
                scratch_bus.read32(scratchpad, observed) != MemoryAccess::success ||
                observed != scratch_initial)
                return fail(__LINE__);
        }

        BusExecutionGpuSink gpu_sink{};
        PsxBus gpu_bus{&gpu_sink};
        CpuState gpu_cpu{};
        constexpr std::uint32_t gp0 = 0x1F801810U;
        for (std::size_t i = 0U; i < discard_bits.size(); ++i) {
            const auto instruction_address = store_code + 0x20U +
                static_cast<std::uint32_t>(i * 4U);
            if (gpu_bus.write32(instruction_address,
                    i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
                return fail(__LINE__);
            gpu_cpu.reset();
            gpu_cpu.set_pc(instruction_address);
            gpu_cpu.set_next_pc(instruction_address + 4U);
            gpu_cpu.write_gpr(1U, gp0);
            gpu_cpu.write_gpr(2U, store_value);
            gpu_cpu.write_cop0(cop0_dcic, discard_bits[i]);
            gpu_cpu.instruction_cache().invalidate(instruction_address);
            if (step_instruction(gpu_cpu, gpu_bus) != StepResult::executed ||
                gpu_sink.count != 0U)
                return fail(__LINE__);
        }

        // Control case: with both discard bits clear, SW reaches GP0.
        const auto control_address = store_code + 0x40U;
        if (gpu_bus.write32(control_address,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        gpu_cpu.reset();
        gpu_cpu.set_pc(control_address);
        gpu_cpu.set_next_pc(control_address + 4U);
        gpu_cpu.write_gpr(1U, gp0);
        gpu_cpu.write_gpr(2U, store_value);
        gpu_cpu.instruction_cache().invalidate(control_address);
        if (step_instruction(gpu_cpu, gpu_bus) != StepResult::executed ||
            gpu_sink.count != 1U || gpu_sink.words[0] != store_value)
            return fail(__LINE__);

        // Discarded CPU stores must retire immediately even when the W-buffer
        // is full: they neither reserve a continuation nor force an older
        // queue entry to drain. Exercise every ordinary store encoding.
        constexpr std::array<std::uint32_t, 5U> store_opcodes{
            0x28U, 0x29U, 0x2BU, 0x2AU, 0x2EU};
        constexpr std::array<std::uint16_t, 5U> store_offsets{
            0U, 0U, 0U, 2U, 1U};
        PsxBus discard_bus{};
        CpuState discard_cpu{};
        constexpr std::uint32_t discard_code = store_code + 0x80U;
        constexpr std::uint32_t discard_target = 0x80020000U;
        for (std::size_t i = 0U; i < store_opcodes.size(); ++i) {
            const auto instruction_address = discard_code +
                static_cast<std::uint32_t>(i * 4U);
            if (discard_bus.write32(instruction_address,
                    i_type(store_opcodes[i], 1U, 2U, store_offsets[i])) !=
                MemoryAccess::success)
                return fail(__LINE__);
            discard_cpu.reset();
            discard_cpu.set_pc(instruction_address);
            discard_cpu.set_next_pc(instruction_address + 4U);
            discard_cpu.write_gpr(1U, discard_target);
            discard_cpu.write_gpr(2U, store_value);
            discard_cpu.write_cop0(cop0_dcic, 1U << 12U);
            for (std::uint32_t entry = 0U; entry < CpuWriteQueue::capacity; ++entry) {
                if (!discard_cpu.write_queue().enqueue(
                        0x00001000U + entry * 4U, 0xA5000000U + entry))
                    return fail(__LINE__);
            }
            discard_cpu.instruction_cache().invalidate(instruction_address);
            if (step_instruction(discard_cpu, discard_bus) != StepResult::executed ||
                discard_cpu.pc() != instruction_address + 4U ||
                discard_cpu.write_queue().size() != CpuWriteQueue::capacity ||
                discard_cpu.cpu_store_continuation().phase !=
                    CpuStoreContinuationPhase::idle)
                return fail(__LINE__);
        }
    }

    // A machine reset must cancel an unpublished suspended CPU store,
    // clear the W-buffer and discard its in-flight retirement bookkeeping.
    {
        PsxBus reset_bus{};
        CpuState reset_cpu{};
        constexpr std::uint32_t reset_store_pc = code + 0xA00U;
        constexpr std::uint32_t reset_target = 0x00018000U;
        if (reset_bus.write32(reset_store_pc,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        reset_cpu.set_pc(reset_store_pc);
        reset_cpu.set_next_pc(reset_store_pc + 4U);
        reset_cpu.write_gpr(1U, reset_target);
        reset_cpu.write_gpr(2U, 0xCAFEBABEU);
        for (std::uint32_t entry = 0U; entry < CpuWriteQueue::capacity; ++entry) {
            if (!reset_cpu.write_queue().enqueue(
                    0x00002000U + entry * 4U, 0x5A000000U + entry))
                return fail(__LINE__);
        }
        reset_cpu.schedule_load(7U, 0x12345678U);
        reset_cpu.instruction_cache().invalidate(reset_store_pc);
        if (step_instruction(reset_cpu, reset_bus) != StepResult::waiting ||
            reset_cpu.cpu_store_continuation().phase ==
                CpuStoreContinuationPhase::idle)
            return fail(__LINE__);
        reset_cpu.reset();
        if (reset_cpu.pc() != 0U || reset_cpu.next_pc() != 0U ||
            reset_cpu.has_pending_load() ||
            !reset_cpu.write_queue().empty() ||
            reset_cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::idle ||
            reset_cpu.cpu_write_flush_progress().state() !=
                CpuWriteFlushProgressState::idle)
            return fail(__LINE__);
        // The same instruction can be fetched cleanly after reset; no stale
        // continuation may replay the pre-reset store.
        reset_cpu.set_pc(reset_store_pc);
        reset_cpu.set_next_pc(reset_store_pc + 4U);
        reset_cpu.write_gpr(1U, reset_target);
        reset_cpu.write_gpr(2U, 0xCAFEBABEU);
        reset_cpu.instruction_cache().invalidate(reset_store_pc);
        if (step_instruction(reset_cpu, reset_bus) != StepResult::executed ||
            reset_cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::idle)
            return fail(__LINE__);
    }

    // An IRQ asserted while a CPU store is suspended must not discard
    // or replay that instruction. The continuation publishes exactly once;
    // the interrupt is accepted at the next architectural boundary.
    {
        PsxBus irq_store_bus{};
        CpuState irq_store_cpu{};
        constexpr std::uint32_t irq_store_pc = code + 0xA80U;
        constexpr std::uint32_t irq_store_target = 0x0001A000U;
        constexpr std::uint32_t irq_store_value = 0x13579BDFU;
        if (irq_store_bus.write32(irq_store_pc,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        irq_store_cpu.set_pc(irq_store_pc);
        irq_store_cpu.set_next_pc(irq_store_pc + 4U);
        irq_store_cpu.write_gpr(1U, irq_store_target);
        irq_store_cpu.write_gpr(2U, irq_store_value);
        for (std::uint32_t entry = 0U;
             entry < CpuWriteQueue::capacity; ++entry) {
            if (!irq_store_cpu.write_queue().enqueue(
                    0x00003000U + entry * 4U, 0x66000000U + entry))
                return fail(__LINE__);
        }
        irq_store_cpu.instruction_cache().invalidate(irq_store_pc);
        if (step_instruction(irq_store_cpu, irq_store_bus) != StepResult::waiting ||
            irq_store_cpu.cpu_store_continuation().phase ==
                CpuStoreContinuationPhase::idle)
            return fail(__LINE__);

        irq_store_bus.interrupts().request(1U);
        irq_store_bus.interrupts().write_mask(1U);
        irq_store_cpu.write_cop0(cop0_status, 1U | (1U << 10U));
        if (step_instruction(irq_store_cpu, irq_store_bus) !=
                StepResult::executed ||
            irq_store_cpu.pc() != irq_store_pc + 4U ||
            irq_store_cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::idle ||
            irq_store_cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);

        if (step_instruction(irq_store_cpu, irq_store_bus) !=
                StepResult::exception_taken ||
            irq_store_cpu.read_cop0(cop0_epc) != irq_store_pc + 4U ||
            irq_store_cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);
    }

    // COP0 Status.IsC redirects CPU data stores into the I-cache SRAM
    // when BCC.IS1 is enabled. Verify the interpreter/bus integration, not
    // only the isolated_read/isolated_write helper in isolation.
    {
        PsxBus cache_bus{};
        CpuState cache_cpu{};
        constexpr std::uint32_t cache_store_pc = code + 0xB00U;
        constexpr std::uint32_t cache_address = 0x00003000U;
        constexpr std::uint32_t backing_value = 0x11223344U;
        constexpr std::uint32_t isolated_value = 0xA1B2C3D4U;
        if (cache_bus.write32(cache_address, backing_value) !=
                MemoryAccess::success ||
            cache_bus.write32(cache_store_pc,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        cache_cpu.set_pc(cache_store_pc);
        cache_cpu.set_next_pc(cache_store_pc + 4U);
        cache_cpu.write_gpr(1U, cache_address);
        cache_cpu.write_gpr(2U, isolated_value);
        cache_cpu.write_cop0(cop0_status, 1U << 16U); // Status.IsC
        cache_cpu.instruction_cache().invalidate(cache_store_pc);
        if (step_instruction(cache_cpu, cache_bus) != StepResult::executed)
            return fail(__LINE__);
        std::uint32_t observed_backing = 0U;
        std::uint32_t observed_cache = 0U;
        if (cache_bus.read32(cache_address, observed_backing) !=
                MemoryAccess::success ||
            observed_backing != backing_value ||
            !cache_cpu.instruction_cache().isolated_read(
                cache_address, false, observed_cache) ||
            observed_cache != isolated_value ||
            !cache_cpu.write_queue().empty())
            return fail(__LINE__);
    }

    // Differential scheduler/device clock oracle: compare every cycle,
    // including the exact boundary where Timer 0 asserts its IRQ. The callback
    // mirrors the live interrupt-controller level into COP0 Cause.IP2.
    {
        constexpr std::uint32_t timer0 = TimerController::base_address;
        auto direct_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        CpuState scheduled_cpu{};
        constexpr std::uint16_t timer_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        direct_bus->interrupts().write_mask(TimerController::irq_line_base);
        scheduled_bus->interrupts().write_mask(TimerController::irq_line_base);
        if (direct_bus->write16(timer0 + 4U, timer_mode) != MemoryAccess::success ||
            scheduled_bus->write16(timer0 + 4U, timer_mode) != MemoryAccess::success ||
            direct_bus->write16(timer0 + 8U, 5U) != MemoryAccess::success ||
            scheduled_bus->write16(timer0 + 8U, 5U) != MemoryAccess::success)
            return fail(__LINE__);

        CpuSharedClockScheduler scheduler{};
        std::uint32_t irq_sync_points = 0U;
        for (std::uint32_t cycle = 0U; cycle < 7U; ++cycle) {
            direct_bus->advance_cpu_cycles(1U);
            if (!scheduler.advance_cycles(
                    *scheduled_bus, scheduled_cpu, 1U, [&]() noexcept {
                        ++irq_sync_points;
                        auto cause = scheduled_cpu.read_cop0(cop0_cause);
                        if (scheduled_bus->interrupts().pending()) cause |= (1U << 10U);
                        else cause &= ~(1U << 10U);
                        scheduled_cpu.write_cop0(cop0_cause, cause);
                    }))
                return fail(__LINE__);

            std::uint16_t direct_counter = 0U;
            std::uint16_t scheduled_counter = 0U;
            std::uint16_t direct_mode = 0U;
            std::uint16_t scheduled_mode = 0U;
            if (direct_bus->read16(timer0, direct_counter) != MemoryAccess::success ||
                scheduled_bus->read16(timer0, scheduled_counter) != MemoryAccess::success ||
                direct_bus->read16(timer0 + 4U, direct_mode) != MemoryAccess::success ||
                scheduled_bus->read16(timer0 + 4U, scheduled_mode) != MemoryAccess::success ||
                direct_counter != scheduled_counter ||
                direct_mode != scheduled_mode ||
                direct_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                direct_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                (((scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) != 0U) !=
                    scheduled_bus->interrupts().pending()) ||
                irq_sync_points != cycle + 1U ||
                scheduler.ledger().total_cycles != cycle + 1U ||
                scheduler.ledger().bus_cycles != cycle + 1U ||
                scheduler.ledger().hilo_cycles != cycle + 1U ||
                scheduler.ledger().irq_sync_points != cycle + 1U)
                return fail(__LINE__);
        }
        std::uint16_t final_counter = 0U;
        if (direct_bus->read16(timer0, final_counter) != MemoryAccess::success ||
            final_counter != 7U ||
            (direct_bus->interrupts().status() & TimerController::irq_line_base) == 0U ||
            !direct_bus->interrupts().pending() ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);
    }

    // Exercise bus-only advancement against a live PSX timer and interrupt
    // controller, not only synthetic scheduler endpoints. HI/LO remains
    // untouched while each peripheral/IRQ boundary matches direct bus time.
    {
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mask =
            static_cast<std::uint16_t>(TimerController::irq_line_base |
                (TimerController::irq_line_base << 1U) |
                (TimerController::irq_line_base << 2U));
        // PsxBus owns sizeable device memories; keep both fixtures off the
        // Windows runner's limited test-thread stack.
        auto direct_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        CpuState scheduled_cpu{};
        constexpr std::uint16_t timer_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        direct_bus->interrupts().write_mask(timer_irq_mask);
        scheduled_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto timer_base : timer_bases) {
            if (direct_bus->write16(timer_base + 4U, timer_mode) != MemoryAccess::success ||
                scheduled_bus->write16(timer_base + 4U, timer_mode) != MemoryAccess::success ||
                direct_bus->write16(timer_base + 8U, 5U) != MemoryAccess::success ||
                scheduled_bus->write16(timer_base + 8U, 5U) != MemoryAccess::success)
                return fail(__LINE__);
        }

        CpuSharedClockScheduler scheduler{};
        std::uint32_t irq_sync_points = 0U;
        const auto synchronize = [&]() noexcept {
            ++irq_sync_points;
            auto cause = scheduled_cpu.read_cop0(cop0_cause);
            if (scheduled_bus->interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            scheduled_cpu.write_cop0(cop0_cause, cause);
        };
        for (std::uint32_t cycle = 0U; cycle < 7U; ++cycle) {
            direct_bus->advance_cpu_cycles(1U);
            // The first three cycles model a newly-started MULT/DIV bus-only
            // interval; the remaining cycles model ordinary shared-clock time.
            const auto advanced = cycle < 3U
                ? scheduler.advance_bus_cycles(*scheduled_bus, 1U, synchronize)
                : scheduler.advance_cycles(*scheduled_bus, scheduled_cpu, 1U, synchronize);
            if (!advanced) return fail(__LINE__);

            for (const auto timer_base : timer_bases) {
                std::uint16_t direct_counter = 0U;
                std::uint16_t scheduled_counter = 0U;
                std::uint16_t direct_mode = 0U;
                std::uint16_t scheduled_mode = 0U;
                if (direct_bus->read16(timer_base, direct_counter) != MemoryAccess::success ||
                    scheduled_bus->read16(timer_base, scheduled_counter) != MemoryAccess::success ||
                    direct_bus->read16(timer_base + 4U, direct_mode) != MemoryAccess::success ||
                    scheduled_bus->read16(timer_base + 4U, scheduled_mode) != MemoryAccess::success ||
                    direct_counter != scheduled_counter || direct_mode != scheduled_mode)
                    return fail(__LINE__);
            }
            if (direct_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                direct_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                (((scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) != 0U) !=
                    scheduled_bus->interrupts().pending()) ||
                irq_sync_points != cycle + 1U ||
                scheduler.ledger().total_cycles != cycle + 1U ||
                scheduler.ledger().bus_cycles != cycle + 1U ||
                scheduler.ledger().hilo_cycles != (cycle < 3U ? 0U : cycle - 2U) ||
                scheduler.ledger().irq_sync_points != cycle + 1U)
                return fail(__LINE__);
        }
        for (const auto timer_base : timer_bases) {
            std::uint16_t final_counter = 0U;
            if (direct_bus->read16(timer_base, final_counter) != MemoryAccess::success ||
                final_counter != 7U)
                return fail(__LINE__);
        }
        if ((direct_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !direct_bus->interrupts().pending() ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);
    }

    // Bus-only cycles used when MULT/DIV starts must advance peripherals and
    // IRQ synchronization without aging the newly-started HI/LO countdown.
    {
        struct BusClockProbe final {
            std::uint32_t cycles{};
            auto advance_cpu_cycles(std::uint32_t count) noexcept -> void {
                cycles += count;
            }
        };
        struct CpuClockProbe final {
            std::uint32_t cycles{};
            auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
                cycles += count;
            }
        };

        BusClockProbe bus{};
        CpuClockProbe cpu{};
        CpuSharedClockScheduler scheduler{};
        std::uint32_t irq_sync_points = 0U;
        const auto synchronize = [&]() noexcept { ++irq_sync_points; };

        if (!scheduler.advance_bus_cycles(bus, 3U, synchronize) ||
            bus.cycles != 3U || cpu.cycles != 0U || irq_sync_points != 3U ||
            scheduler.ledger().total_cycles != 3U ||
            scheduler.ledger().bus_cycles != 3U ||
            scheduler.ledger().hilo_cycles != 0U ||
            scheduler.ledger().irq_sync_points != 3U)
            return fail(__LINE__);

        // A zero-cycle bus-only request is a strict no-op.
        if (!scheduler.advance_bus_cycles(bus, 0U, synchronize) ||
            bus.cycles != 3U || cpu.cycles != 0U || irq_sync_points != 3U)
            return fail(__LINE__);

        // Once the operation has started, ordinary shared cycles age HI/LO.
        if (!scheduler.advance_cycles(bus, cpu, 2U, synchronize) ||
            bus.cycles != 5U || cpu.cycles != 2U || irq_sync_points != 5U ||
            scheduler.ledger().total_cycles != 5U ||
            scheduler.ledger().bus_cycles != 5U ||
            scheduler.ledger().hilo_cycles != 2U ||
            scheduler.ledger().irq_sync_points != 5U)
            return fail(__LINE__);
    }

    // Differential peripheral-clock regression: SIO0, SIO1 and CD-ROM
    // receive identical setup and elapsed cycles through the direct bus clock
    // and the shared scheduler. Compare externally visible registers/FIFOs and
    // interrupt-controller state rather than relying only on scheduler counters.
    {
        constexpr std::uint32_t sio0_data = 0x1F801040U;
        constexpr std::uint32_t sio0_mode = 0x1F801048U;
        constexpr std::uint32_t sio0_control = 0x1F80104AU;
        constexpr std::uint32_t sio0_baud = 0x1F80104EU;
        constexpr std::uint32_t sio0_status = 0x1F801044U;
        constexpr std::uint32_t sio1_data = 0x1F801050U;
        constexpr std::uint32_t sio1_mode = 0x1F801058U;
        constexpr std::uint32_t sio1_control = 0x1F80105AU;
        constexpr std::uint32_t sio1_baud = 0x1F80105EU;
        constexpr std::uint32_t sio1_status = 0x1F801054U;
        constexpr std::uint32_t cd_base = CdromController::base_address;
        // Split each elapsed peripheral window across the two scheduler paths:
        // bus-only startup clocks and ordinary shared clocks. Both paths must
        // advance devices identically; only ordinary clocks age HI/LO.
        const auto advance_mixed_clock = [](PsxBus& target, CpuState& cpu,
                                            CpuSharedClockScheduler& clock,
                                            std::uint32_t cycles) noexcept {
            const auto bus_only_cycles = cycles < 3U ? cycles : 3U;
            return clock.advance_bus_cycles(target, bus_only_cycles,
                       []() noexcept {}) &&
                clock.advance_cycles(target, cpu, cycles - bus_only_cycles,
                    []() noexcept {});
        };

        auto direct_sio0_storage = std::make_unique<PsxBus>();

        PsxBus& direct_sio0 = *direct_sio0_storage;
        auto scheduled_sio0_storage = std::make_unique<PsxBus>();
        PsxBus& scheduled_sio0 = *scheduled_sio0_storage;
        CpuState sio0_cpu{};
        // Keep the transfer loop explicit so each byte is read only after its
        // full 2,000-cycle transfer window has elapsed.
        const auto transfer_sio0 = [&](PsxBus& target,
                                       std::array<std::uint8_t, 5U>& received,
                                       CpuSharedClockScheduler* clock,
                                       CpuState& cpu) {
            if (!target.sio0().set_pressed_buttons(0U, (1U << 4U) | (1U << 14U)) ||
                target.write16(sio0_mode, 0x000DU) != MemoryAccess::success ||
                target.write16(sio0_baud, 0x0088U) != MemoryAccess::success ||
                target.write16(sio0_control, 0x1003U) != MemoryAccess::success)
                return false;
            constexpr std::array<std::uint8_t, 5U> tx{{0x01U, 0x42U, 0U, 0U, 0U}};
            for (std::size_t i = 0U; i < tx.size(); ++i) {
                if (target.write8(sio0_data, tx[i]) != MemoryAccess::success)
                    return false;
                if (clock == nullptr) target.advance_cpu_cycles(2000U);
                else if (!advance_mixed_clock(target, cpu, *clock, 2000U))
                    return false;
                if (target.read8(sio0_data, received[i]) != MemoryAccess::success)
                    return false;
            }
            return true;
        };
        std::array<std::uint8_t, 5U> direct_sio0_rx{};
        std::array<std::uint8_t, 5U> scheduled_sio0_rx{};
        CpuSharedClockScheduler sio0_scheduler{};
        if (!transfer_sio0(direct_sio0, direct_sio0_rx, nullptr, sio0_cpu) ||
            !transfer_sio0(scheduled_sio0, scheduled_sio0_rx,
                           &sio0_scheduler, sio0_cpu) ||
            direct_sio0_rx != scheduled_sio0_rx ||
            direct_sio0_rx != std::array<std::uint8_t, 5U>{{0xFFU, 0x41U, 0x5AU, 0xEFU, 0xBFU}})
            return fail(__LINE__);
        std::uint32_t direct_status = 0U;
        std::uint32_t scheduled_status = 0U;
        if (direct_sio0.read32(sio0_status, direct_status) != MemoryAccess::success ||
            scheduled_sio0.read32(sio0_status, scheduled_status) != MemoryAccess::success ||
            direct_status != scheduled_status ||
            direct_sio0.interrupts().status() != scheduled_sio0.interrupts().status() ||
            direct_sio0.interrupts().pending() != scheduled_sio0.interrupts().pending() ||
            sio0_scheduler.ledger().total_cycles != 10000U ||
            sio0_scheduler.ledger().bus_cycles != 10000U ||
            sio0_scheduler.ledger().hilo_cycles != 9985U ||
            sio0_scheduler.ledger().irq_sync_points != 10000U)
            return fail(__LINE__);

        auto direct_sio1_storage = std::make_unique<PsxBus>();

        PsxBus& direct_sio1 = *direct_sio1_storage;
        auto scheduled_sio1_storage = std::make_unique<PsxBus>();
        PsxBus& scheduled_sio1 = *scheduled_sio1_storage;
        CpuState sio1_cpu{};
        const auto setup_sio1 = [&](PsxBus& target) {
            return target.write16(sio1_control, 0x0040U) == MemoryAccess::success &&
                target.write16(sio1_mode, 0U) == MemoryAccess::success &&
                target.write16(sio1_baud, 18U) == MemoryAccess::success &&
                target.write16(sio1_control, 0x0827U) == MemoryAccess::success &&
                target.write8(sio1_data, 0xA4U) == MemoryAccess::success &&
                (target.sio1().set_cts(true, target.interrupts()), true);
        };
        CpuSharedClockScheduler sio1_scheduler{};
        std::uint8_t direct_tx = 0U;
        std::uint8_t scheduled_tx = 0U;
        if (!setup_sio1(direct_sio1) || !setup_sio1(scheduled_sio1))
            return fail(__LINE__);
        direct_sio1.advance_cpu_cycles(5000U);
        if (!advance_mixed_clock(
                scheduled_sio1, sio1_cpu, sio1_scheduler, 5000U) ||
            direct_sio1.write16(sio1_mode, 0x004EU) != MemoryAccess::success ||
            scheduled_sio1.write16(sio1_mode, 0x004EU) != MemoryAccess::success)
            return fail(__LINE__);
        direct_sio1.advance_cpu_cycles(2880U);
        if (!advance_mixed_clock(
                scheduled_sio1, sio1_cpu, sio1_scheduler, 2880U) ||
            !direct_sio1.sio1().pop_transmitted(direct_tx) ||
            !scheduled_sio1.sio1().pop_transmitted(scheduled_tx) ||
            direct_tx != scheduled_tx || direct_tx != 0xA4U ||
            direct_sio1.read32(sio1_status, direct_status) != MemoryAccess::success ||
            scheduled_sio1.read32(sio1_status, scheduled_status) != MemoryAccess::success ||
            direct_status != scheduled_status ||
            direct_sio1.interrupts().status() != scheduled_sio1.interrupts().status() ||
            direct_sio1.interrupts().pending() != scheduled_sio1.interrupts().pending() ||
            sio1_scheduler.ledger().total_cycles != 7880U ||
            sio1_scheduler.ledger().bus_cycles != 7880U ||
            sio1_scheduler.ledger().hilo_cycles != 7874U ||
            sio1_scheduler.ledger().irq_sync_points != 7880U)
            return fail(__LINE__);

        CacheFlushSectorSource direct_source{};
        CacheFlushSectorSource scheduled_source{};
        auto direct_cd_storage = std::make_unique<PsxBus>();
        PsxBus& direct_cd = *direct_cd_storage;
        auto scheduled_cd_storage = std::make_unique<PsxBus>();
        PsxBus& scheduled_cd = *scheduled_cd_storage;
        CpuState cd_cpu{};
        direct_cd.set_cdrom_sector_source(&direct_source);
        scheduled_cd.set_cdrom_sector_source(&scheduled_source);
        const auto configure_cd = [&](PsxBus& target) {
            return target.write8(cd_base, 0U) == MemoryAccess::success &&
                target.write8(cd_base + 2U, 0x00U) == MemoryAccess::success &&
                target.write8(cd_base + 2U, 0x02U) == MemoryAccess::success &&
                target.write8(cd_base + 2U, 0x00U) == MemoryAccess::success &&
                target.write8(cd_base + 1U, CdromController::command_setloc) ==
                    MemoryAccess::success;
        };
        std::uint8_t cd_response = 0U;
        if (!configure_cd(direct_cd) || !configure_cd(scheduled_cd) ||
            direct_cd.read8(cd_base + 1U, cd_response) != MemoryAccess::success ||
            scheduled_cd.read8(cd_base + 1U, cd_response) != MemoryAccess::success ||
            direct_cd.write8(cd_base + 1U, CdromController::command_read_n) !=
                MemoryAccess::success ||
            scheduled_cd.write8(cd_base + 1U, CdromController::command_read_n) !=
                MemoryAccess::success)
            return fail(__LINE__);
        direct_cd.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
        CpuSharedClockScheduler cd_scheduler{};
        if (!advance_mixed_clock(
                scheduled_cd, cd_cpu, cd_scheduler,
                CdromController::normal_sector_period_cycles))
            return fail(__LINE__);
        std::uint8_t direct_cd_status = 0U;
        std::uint8_t scheduled_cd_status = 0U;
        if (direct_cd.read8(cd_base + 3U, direct_cd_status) != MemoryAccess::success ||
            scheduled_cd.read8(cd_base + 3U, scheduled_cd_status) != MemoryAccess::success ||
            direct_cd_status != scheduled_cd_status ||
            direct_cd.interrupts().status() != scheduled_cd.interrupts().status() ||
            direct_cd.interrupts().pending() != scheduled_cd.interrupts().pending() ||
            cd_scheduler.ledger().total_cycles != CdromController::normal_sector_period_cycles ||
            cd_scheduler.ledger().bus_cycles != CdromController::normal_sector_period_cycles ||
            cd_scheduler.ledger().hilo_cycles !=
                CdromController::normal_sector_period_cycles - 3U ||
            cd_scheduler.ledger().irq_sync_points !=
                CdromController::normal_sector_period_cycles)
            return fail(__LINE__);

        // Run all three serial/storage peripherals concurrently on one bus.
        // This catches clock-accounting regressions that isolated device tests
        // cannot detect when their elapsed intervals overlap.
        auto direct_mixed = std::make_unique<PsxBus>();
        auto scheduled_mixed = std::make_unique<PsxBus>();
        CpuState mixed_cpu{};
        CacheFlushSectorSource mixed_direct_source{};
        CacheFlushSectorSource mixed_scheduled_source{};
        direct_mixed->set_cdrom_sector_source(&mixed_direct_source);
        scheduled_mixed->set_cdrom_sector_source(&mixed_scheduled_source);
        constexpr std::array<std::uint32_t, 3U> mixed_timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t mixed_timer_irq_mask =
            static_cast<std::uint16_t>(TimerController::irq_line_base |
                (TimerController::irq_line_base << 1U) |
                (TimerController::irq_line_base << 2U));
        constexpr std::uint16_t mixed_timer_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t mixed_timer_target = 3000U;
        const auto configure_mixed = [&](PsxBus& target) {
            target.interrupts().write_mask(mixed_timer_irq_mask);
            for (const auto timer_base : mixed_timer_bases) {
                if (target.write16(timer_base + 4U, mixed_timer_mode) !=
                        MemoryAccess::success ||
                    target.write16(timer_base + 8U, mixed_timer_target) !=
                        MemoryAccess::success)
                    return false;
            }
            if (!target.sio0().set_pressed_buttons(0U, (1U << 4U) | (1U << 14U)) ||
                target.write16(sio0_mode, 0x000DU) != MemoryAccess::success ||
                target.write16(sio0_baud, 0x0088U) != MemoryAccess::success ||
                target.write16(sio0_control, 0x1003U) != MemoryAccess::success)
                return false;
            if (target.write8(sio0_data, 0x01U) != MemoryAccess::success)
                return false;
            if (target.write16(sio1_control, 0x0040U) != MemoryAccess::success ||
                target.write16(sio1_mode, 0x004EU) != MemoryAccess::success ||
                target.write16(sio1_baud, 18U) != MemoryAccess::success ||
                target.write16(sio1_control, 0x0827U) != MemoryAccess::success)
                return false;
            target.sio1().set_cts(true, target.interrupts());
            if (target.write8(sio1_data, 0xA4U) != MemoryAccess::success)
                return false;
            if (target.write8(cd_base, 0U) != MemoryAccess::success ||
                target.write8(cd_base + 2U, 0x00U) != MemoryAccess::success ||
                target.write8(cd_base + 2U, 0x02U) != MemoryAccess::success ||
                target.write8(cd_base + 2U, 0x00U) != MemoryAccess::success ||
                target.write8(cd_base + 1U, CdromController::command_setloc) !=
                    MemoryAccess::success)
                return false;
            std::uint8_t response = 0U;
            return target.read8(cd_base + 1U, response) == MemoryAccess::success &&
                target.write8(cd_base + 1U, CdromController::command_read_n) ==
                    MemoryAccess::success;
        };
        if (!configure_mixed(*direct_mixed) || !configure_mixed(*scheduled_mixed))
            return fail(__LINE__);
        CpuSharedClockScheduler mixed_scheduler{};
        std::array<std::uint8_t, 5U> direct_pad_rx{};
        std::array<std::uint8_t, 5U> scheduled_pad_rx{};
        constexpr std::array<std::uint8_t, 5U> pad_tx{{0x01U, 0x42U, 0U, 0U, 0U}};
        for (std::size_t i = 0U; i < direct_pad_rx.size(); ++i) {
            direct_mixed->advance_cpu_cycles(2000U);
            if (!advance_mixed_clock(
                    *scheduled_mixed, mixed_cpu, mixed_scheduler, 2000U) ||
                direct_mixed->read8(sio0_data, direct_pad_rx[i]) != MemoryAccess::success ||
                scheduled_mixed->read8(sio0_data, scheduled_pad_rx[i]) !=
                    MemoryAccess::success)
                return fail(__LINE__);
            if (i + 1U < pad_tx.size() &&
                (direct_mixed->write8(sio0_data, pad_tx[i + 1U]) != MemoryAccess::success ||
                 scheduled_mixed->write8(sio0_data, pad_tx[i + 1U]) !=
                    MemoryAccess::success))
                return fail(__LINE__);
        }
        std::uint8_t direct_serial_tx = 0U;
        std::uint8_t scheduled_serial_tx = 0U;
        std::uint32_t direct_sio0_status = 0U;
        std::uint32_t scheduled_sio0_status = 0U;
        std::uint32_t direct_sio1_status = 0U;
        std::uint32_t scheduled_sio1_status = 0U;
        std::uint8_t mixed_direct_cd_status = 0U;
        std::uint8_t mixed_scheduled_cd_status = 0U;
        if (direct_pad_rx != scheduled_pad_rx ||
            !direct_mixed->sio1().pop_transmitted(direct_serial_tx) ||
            !scheduled_mixed->sio1().pop_transmitted(scheduled_serial_tx) ||
            direct_serial_tx != scheduled_serial_tx || direct_serial_tx != 0xA4U ||
            direct_mixed->read32(sio0_status, direct_sio0_status) != MemoryAccess::success ||
            scheduled_mixed->read32(sio0_status, scheduled_sio0_status) !=
                MemoryAccess::success ||
            direct_mixed->read32(sio1_status, direct_sio1_status) != MemoryAccess::success ||
            scheduled_mixed->read32(sio1_status, scheduled_sio1_status) !=
                MemoryAccess::success ||
            direct_mixed->read8(cd_base + 3U, mixed_direct_cd_status) != MemoryAccess::success ||
            scheduled_mixed->read8(cd_base + 3U, mixed_scheduled_cd_status) !=
                MemoryAccess::success ||
            direct_sio0_status != scheduled_sio0_status ||
            direct_sio1_status != scheduled_sio1_status ||
            mixed_direct_cd_status != mixed_scheduled_cd_status ||
            direct_mixed->interrupts().status() != scheduled_mixed->interrupts().status() ||
            direct_mixed->interrupts().pending() != scheduled_mixed->interrupts().pending())
            return fail(__LINE__);
        // All three system-clock timers run concurrently with SIO0, SIO1 and
        // CD-ROM through the mixed bus-only/ordinary scheduler path. Compare
        // their counters, latched target flags and IRQ lines with direct time.
        for (const auto timer_base : mixed_timer_bases) {
            std::uint16_t direct_counter = 0U;
            std::uint16_t scheduled_counter = 0U;
            std::uint16_t direct_mode = 0U;
            std::uint16_t scheduled_mode = 0U;
            if (direct_mixed->read16(timer_base, direct_counter) != MemoryAccess::success ||
                scheduled_mixed->read16(timer_base, scheduled_counter) !=
                    MemoryAccess::success ||
                direct_mixed->read16(timer_base + 4U, direct_mode) != MemoryAccess::success ||
                scheduled_mixed->read16(timer_base + 4U, scheduled_mode) !=
                    MemoryAccess::success ||
                direct_counter != 10000U || scheduled_counter != direct_counter ||
                direct_mode != scheduled_mode ||
                (direct_mode & TimerController::mode_reached_target) == 0U ||
                (scheduled_mode & TimerController::mode_reached_target) == 0U)
                return fail(__LINE__);
        }
        if ((direct_mixed->interrupts().status() & mixed_timer_irq_mask) !=
                mixed_timer_irq_mask ||
            (scheduled_mixed->interrupts().status() & mixed_timer_irq_mask) !=
                mixed_timer_irq_mask ||
            mixed_scheduler.ledger().total_cycles != 10000U ||
            mixed_scheduler.ledger().bus_cycles != 10000U ||
            mixed_scheduler.ledger().hilo_cycles != 9985U ||
            mixed_scheduler.ledger().irq_sync_points != 10000U)
            return fail(__LINE__);
    }

    // Differential DMA-clock regression: OTC DMA6 is advanced by the
    // direct bus clock and by the shared scheduler one cycle at a time. The
    // final transfer registers, bus ownership, RAM chain and IRQ state must
    // agree at the same cycle boundary.
    {
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t dpcr = DmaController::dpcr_address;
        constexpr std::uint32_t destination = 0x00007000U;
        auto direct_dma_storage = std::make_unique<PsxBus>();
        PsxBus& direct_dma = *direct_dma_storage;
        auto scheduled_dma_storage = std::make_unique<PsxBus>();
        PsxBus& scheduled_dma = *scheduled_dma_storage;
        CpuState dma_cpu{};
        const auto configure_otc = [&](PsxBus& target) {
            return target.write32(otc_madr, destination) == MemoryAccess::success &&
                target.write32(otc_bcr, 3U) == MemoryAccess::success &&
                target.write32(otc_chcr, 0x11000000U) == MemoryAccess::success &&
                target.write32(dpcr, 0x08000000U) == MemoryAccess::success;
        };
        if (!configure_otc(direct_dma) || !configure_otc(scheduled_dma))
            return fail(__LINE__);
        CpuSharedClockScheduler dma_scheduler{};
        for (std::uint32_t cycle = 0U; cycle < 64U; ++cycle) {
            direct_dma.advance_cpu_cycles(1U);
            if (!dma_scheduler.advance_cycles(
                    scheduled_dma, dma_cpu, 1U, []() noexcept {}))
                return fail(__LINE__);
            std::uint32_t direct_madr_cycle = 0U;
            std::uint32_t scheduled_madr_cycle = 0U;
            std::uint32_t direct_bcr_cycle = 0U;
            std::uint32_t scheduled_bcr_cycle = 0U;
            std::uint32_t direct_chcr_cycle = 0U;
            std::uint32_t scheduled_chcr_cycle = 0U;
            if (direct_dma.read32(otc_madr, direct_madr_cycle) != MemoryAccess::success ||
                scheduled_dma.read32(otc_madr, scheduled_madr_cycle) != MemoryAccess::success ||
                direct_dma.read32(otc_bcr, direct_bcr_cycle) != MemoryAccess::success ||
                scheduled_dma.read32(otc_bcr, scheduled_bcr_cycle) != MemoryAccess::success ||
                direct_dma.read32(otc_chcr, direct_chcr_cycle) != MemoryAccess::success ||
                scheduled_dma.read32(otc_chcr, scheduled_chcr_cycle) != MemoryAccess::success ||
                direct_madr_cycle != scheduled_madr_cycle ||
                direct_bcr_cycle != scheduled_bcr_cycle ||
                direct_chcr_cycle != scheduled_chcr_cycle)
                return fail(__LINE__);
            if (direct_dma.dma_bus_owned() != scheduled_dma.dma_bus_owned() ||
                direct_dma.cpu_bus_available() != scheduled_dma.cpu_bus_available())
                return fail(__LINE__);
        }
        std::uint32_t direct_chcr = 0U;
        std::uint32_t scheduled_chcr = 0U;
        std::uint32_t direct_bcr = 0U;
        std::uint32_t scheduled_bcr = 0U;
        if (direct_dma.read32(otc_chcr, direct_chcr) != MemoryAccess::success ||
            scheduled_dma.read32(otc_chcr, scheduled_chcr) != MemoryAccess::success ||
            direct_dma.read32(otc_bcr, direct_bcr) != MemoryAccess::success ||
            scheduled_dma.read32(otc_bcr, scheduled_bcr) != MemoryAccess::success ||
            direct_chcr != scheduled_chcr || direct_bcr != scheduled_bcr ||
            (direct_chcr & (1U << 24U)) != 0U ||
            direct_dma.interrupts().status() != scheduled_dma.interrupts().status() ||
            direct_dma.interrupts().pending() != scheduled_dma.interrupts().pending() ||
            dma_scheduler.ledger().total_cycles != 64U ||
            dma_scheduler.ledger().bus_cycles != 64U ||
            dma_scheduler.ledger().hilo_cycles != 64U ||
            dma_scheduler.ledger().irq_sync_points != 64U)
            return fail(__LINE__);
        constexpr std::array<std::uint32_t, 3U> expected_otc{{
            destination - 4U, destination - 8U, 0x00FFFFFFU
        }};
        for (std::size_t i = 0U; i < expected_otc.size(); ++i) {
            std::uint32_t direct_word = 0U;
            std::uint32_t scheduled_word = 0U;
            const auto address = destination - static_cast<std::uint32_t>(i * 4U);
            if (direct_dma.read32(address, direct_word) != MemoryAccess::success ||
                scheduled_dma.read32(address, scheduled_word) != MemoryAccess::success ||
                direct_word != scheduled_word || direct_word != expected_otc[i])
                return fail(__LINE__);
        }
    }

    // Differential DMA4 clock regression: advance an SPU transfer through
    // the direct bus clock and the shared scheduler. Compare external-bus
    // ownership and CPU main-RAM eligibility at every cycle boundary, then
    // compare the final DMA registers and transferred SPU RAM words.
    {
        constexpr std::uint32_t spu_dma_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t spu_dma_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t spu_dma_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t source = 0x00005000U;
        constexpr std::uint32_t main_ram = 0x00006000U;
        auto direct_dma4 = std::make_unique<PsxBus>();
        auto scheduled_dma4 = std::make_unique<PsxBus>();
        CpuState scheduled_dma4_cpu{};
        const auto configure_dma4 = [&](PsxBus& target) {
            return target.write32(source, 0xA1B2C3D4U) == MemoryAccess::success &&
                target.write32(main_ram, 0x12345678U) == MemoryAccess::success &&
                target.write16(0x1F801DA6U, 2U) == MemoryAccess::success &&
                target.write16(0x1F801DACU, 0x0004U) == MemoryAccess::success &&
                target.write16(0x1F801DAAU, 0x0020U) == MemoryAccess::success &&
                target.write32(DmaController::dpcr_address, 1U << 19U) ==
                    MemoryAccess::success &&
                target.write32(spu_dma_madr, source) == MemoryAccess::success &&
                target.write32(spu_dma_bcr, 0x00020001U) == MemoryAccess::success &&
                target.write32(spu_dma_chcr, 0x01000201U) == MemoryAccess::success;
        };
        if (!configure_dma4(*direct_dma4) || !configure_dma4(*scheduled_dma4))
            return fail(__LINE__);

        CpuSharedClockScheduler dma4_scheduler{};
        bool saw_dma_owned = false;
        bool saw_dma_released = false;
        for (std::uint32_t cycle = 0U; cycle < 512U; ++cycle) {
            direct_dma4->advance_cpu_cycles(1U);
            if (!dma4_scheduler.advance_cycles(
                    *scheduled_dma4, scheduled_dma4_cpu, 1U, []() noexcept {}))
                return fail(__LINE__);

            std::uint32_t direct_madr_cycle = 0U;
            std::uint32_t scheduled_madr_cycle = 0U;
            std::uint32_t direct_bcr_cycle = 0U;
            std::uint32_t scheduled_bcr_cycle = 0U;
            std::uint32_t direct_chcr_cycle = 0U;
            std::uint32_t scheduled_chcr_cycle = 0U;
            if (direct_dma4->read32(spu_dma_madr, direct_madr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_madr, scheduled_madr_cycle) !=
                    MemoryAccess::success ||
                direct_dma4->read32(spu_dma_bcr, direct_bcr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_bcr, scheduled_bcr_cycle) !=
                    MemoryAccess::success ||
                direct_dma4->read32(spu_dma_chcr, direct_chcr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_chcr, scheduled_chcr_cycle) !=
                    MemoryAccess::success ||
                direct_madr_cycle != scheduled_madr_cycle ||
                direct_bcr_cycle != scheduled_bcr_cycle ||
                direct_chcr_cycle != scheduled_chcr_cycle)
                return fail(__LINE__);

            if (direct_dma4->dma_bus_owned() != scheduled_dma4->dma_bus_owned() ||
                direct_dma4->cpu_bus_available_for(main_ram, true) !=
                    scheduled_dma4->cpu_bus_available_for(main_ram, true))
                return fail(__LINE__);
            if (direct_dma4->dma_bus_owned()) {
                saw_dma_owned = true;
                if (direct_dma4->cpu_bus_available_for(main_ram, true))
                    return fail(__LINE__);
            } else if (saw_dma_owned) {
                saw_dma_released = true;
            }
        }

        std::uint32_t direct_chcr = 0U;
        std::uint32_t scheduled_chcr = 0U;
        std::uint32_t direct_madr = 0U;
        std::uint32_t scheduled_madr = 0U;
        std::uint32_t direct_bcr = 0U;
        std::uint32_t scheduled_bcr = 0U;
        if (!saw_dma_owned || !saw_dma_released ||
            direct_dma4->read32(spu_dma_chcr, direct_chcr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_chcr, scheduled_chcr) != MemoryAccess::success ||
            direct_dma4->read32(spu_dma_madr, direct_madr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_madr, scheduled_madr) != MemoryAccess::success ||
            direct_dma4->read32(spu_dma_bcr, direct_bcr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_bcr, scheduled_bcr) != MemoryAccess::success ||
            direct_chcr != scheduled_chcr || (direct_chcr & (1U << 24U)) != 0U ||
            direct_madr != scheduled_madr || direct_bcr != scheduled_bcr ||
            direct_dma4->interrupts().status() != scheduled_dma4->interrupts().status() ||
            direct_dma4->interrupts().pending() != scheduled_dma4->interrupts().pending() ||
            direct_dma4->spu_ram().read16(16U) != scheduled_dma4->spu_ram().read16(16U) ||
            direct_dma4->spu_ram().read16(18U) != scheduled_dma4->spu_ram().read16(18U) ||
            direct_dma4->spu_ram().read16(16U) != 0xC3D4U ||
            direct_dma4->spu_ram().read16(18U) != 0xA1B2U)
            return fail(__LINE__);
        if (dma4_scheduler.ledger().total_cycles != 512U ||
            dma4_scheduler.ledger().bus_cycles != 512U ||
            dma4_scheduler.ledger().hilo_cycles != 512U ||
            dma4_scheduler.ledger().irq_sync_points != 512U)
            return fail(__LINE__);
    }

    // Differential DMA4 SPU-to-RAM clock regression. Seed SPU sound RAM,
    // run the reverse transfer through direct and scheduled clocks, and
    // compare ownership at each boundary plus destination RAM and DMA state.
    {
        constexpr std::uint32_t spu_dma_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t spu_dma_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t spu_dma_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t destination = 0x00006000U;
        auto direct_dma4 = std::make_unique<PsxBus>();
        auto scheduled_dma4 = std::make_unique<PsxBus>();
        CpuState scheduled_dma4_cpu{};
        const auto configure_dma4 = [&](PsxBus& target) {
            target.spu_ram().write16(16U, 0xC3D4U);
            target.spu_ram().write16(18U, 0xA1B2U);
            target.spu_ram().write16(20U, 0x7788U);
            target.spu_ram().write16(22U, 0x5566U);
            return target.write32(destination, 0xDEADBEEFU) == MemoryAccess::success &&
                target.write32(destination + 4U, 0xDEADBEEFU) == MemoryAccess::success &&
                target.write16(0x1F801DA6U, 2U) == MemoryAccess::success &&
                target.write16(0x1F801DACU, 0x0004U) == MemoryAccess::success &&
                target.write16(0x1F801DAAU, 0x0030U) == MemoryAccess::success &&
                target.write32(DmaController::dpcr_address, 1U << 19U) ==
                    MemoryAccess::success &&
                target.write32(spu_dma_madr, destination) == MemoryAccess::success &&
                target.write32(spu_dma_bcr, 0x00020001U) == MemoryAccess::success &&
                target.write32(spu_dma_chcr, 0x01000200U) == MemoryAccess::success;
        };
        if (!configure_dma4(*direct_dma4) || !configure_dma4(*scheduled_dma4))
            return fail(__LINE__);

        CpuSharedClockScheduler dma4_scheduler{};
        bool saw_dma_owned = false;
        bool saw_dma_released = false;
        for (std::uint32_t cycle = 0U; cycle < 512U; ++cycle) {
            direct_dma4->advance_cpu_cycles(1U);
            if (!dma4_scheduler.advance_cycles(
                    *scheduled_dma4, scheduled_dma4_cpu, 1U, []() noexcept {}))
                return fail(__LINE__);
            std::uint32_t direct_madr_cycle = 0U;
            std::uint32_t scheduled_madr_cycle = 0U;
            std::uint32_t direct_bcr_cycle = 0U;
            std::uint32_t scheduled_bcr_cycle = 0U;
            std::uint32_t direct_chcr_cycle = 0U;
            std::uint32_t scheduled_chcr_cycle = 0U;
            if (direct_dma4->read32(spu_dma_madr, direct_madr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_madr, scheduled_madr_cycle) !=
                    MemoryAccess::success ||
                direct_dma4->read32(spu_dma_bcr, direct_bcr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_bcr, scheduled_bcr_cycle) !=
                    MemoryAccess::success ||
                direct_dma4->read32(spu_dma_chcr, direct_chcr_cycle) !=
                    MemoryAccess::success ||
                scheduled_dma4->read32(spu_dma_chcr, scheduled_chcr_cycle) !=
                    MemoryAccess::success ||
                direct_madr_cycle != scheduled_madr_cycle ||
                direct_bcr_cycle != scheduled_bcr_cycle ||
                direct_chcr_cycle != scheduled_chcr_cycle)
                return fail(__LINE__);

            if (direct_dma4->dma_bus_owned() != scheduled_dma4->dma_bus_owned() ||
                direct_dma4->cpu_bus_available_for(destination, true) !=
                    scheduled_dma4->cpu_bus_available_for(destination, true))
                return fail(__LINE__);
            if (direct_dma4->dma_bus_owned()) {
                saw_dma_owned = true;
                if (direct_dma4->cpu_bus_available_for(destination, true))
                    return fail(__LINE__);
            } else if (saw_dma_owned) {
                saw_dma_released = true;
            }
        }

        std::uint32_t direct_chcr = 0U;
        std::uint32_t scheduled_chcr = 0U;
        std::uint32_t direct_madr = 0U;
        std::uint32_t scheduled_madr = 0U;
        std::uint32_t direct_bcr = 0U;
        std::uint32_t scheduled_bcr = 0U;
        std::uint32_t direct_word0 = 0U;
        std::uint32_t scheduled_word0 = 0U;
        std::uint32_t direct_word1 = 0U;
        std::uint32_t scheduled_word1 = 0U;
        if (!saw_dma_owned || !saw_dma_released ||
            direct_dma4->read32(spu_dma_chcr, direct_chcr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_chcr, scheduled_chcr) != MemoryAccess::success ||
            direct_dma4->read32(spu_dma_madr, direct_madr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_madr, scheduled_madr) != MemoryAccess::success ||
            direct_dma4->read32(spu_dma_bcr, direct_bcr) != MemoryAccess::success ||
            scheduled_dma4->read32(spu_dma_bcr, scheduled_bcr) != MemoryAccess::success ||
            direct_dma4->read32(destination, direct_word0) != MemoryAccess::success ||
            scheduled_dma4->read32(destination, scheduled_word0) != MemoryAccess::success ||
            direct_dma4->read32(destination + 4U, direct_word1) != MemoryAccess::success ||
            scheduled_dma4->read32(destination + 4U, scheduled_word1) != MemoryAccess::success ||
            direct_chcr != scheduled_chcr || (direct_chcr & (1U << 24U)) != 0U ||
            direct_madr != scheduled_madr || direct_bcr != scheduled_bcr ||
            direct_word0 != scheduled_word0 || direct_word1 != scheduled_word1 ||
            direct_word0 != 0xA1B2C3D4U || direct_word1 != 0x55667788U ||
            direct_dma4->interrupts().status() != scheduled_dma4->interrupts().status() ||
            direct_dma4->interrupts().pending() != scheduled_dma4->interrupts().pending() ||
            direct_dma4->spu_ram().read16(16U) != scheduled_dma4->spu_ram().read16(16U) ||
            direct_dma4->spu_ram().read16(20U) != scheduled_dma4->spu_ram().read16(20U))
            return fail(__LINE__);
        if (dma4_scheduler.ledger().total_cycles != 512U ||
            dma4_scheduler.ledger().bus_cycles != 512U ||
            dma4_scheduler.ledger().hilo_cycles != 512U ||
            dma4_scheduler.ledger().irq_sync_points != 512U)
            return fail(__LINE__);
    }

    auto bus_storage = std::make_unique<PsxBus>();

    PsxBus& bus = *bus_storage;
    CpuState state{};
    // DEV2 controls the external BIOS ROM timing window. The register is
    // exposed independently of CPU load-cost modeling so timing can later
    // consume the live memory-controller configuration.
    std::uint32_t dev2_delay = 0U;
    if (bus.read32(0x1F801010U, dev2_delay) != MemoryAccess::success ||
        dev2_delay != 0x0013243FU ||
        bus.write32(0xBF801010U, 0x0013253FU) != MemoryAccess::success ||
        bus.read32(0x1F801010U, dev2_delay) != MemoryAccess::success ||
        dev2_delay != 0x0013253FU)
        return fail(__LINE__);
    auto reset_bus_storage = std::make_unique<PsxBus>();
    PsxBus& reset_bus = *reset_bus_storage;
    if (reset_bus.read32(0x1F801010U, dev2_delay) != MemoryAccess::success ||
        dev2_delay != 0x0013243FU)
        return fail(__LINE__);

    // The full memory-control base/size register set is CPU-visible through
    // KUSEG/KSEG1 aliases and feeds a copied external-window snapshot.
    {
        auto memory_control_bus_storage = std::make_unique<PsxBus>();
        PsxBus& memory_control_bus = *memory_control_bus_storage;
        constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 6U>
            defaults{{
                {0x1F801000U, 0x1F000000U},
                {0x1F801004U, 0x1F802000U},
                {0x1F801008U, 0x0013243FU},
                {0x1F80100CU, 0x00003022U},
                {0x1F801010U, 0x0013243FU},
                {0x1F80101CU, 0x00070777U}
            }};
        for (const auto& [address, expected] : defaults) {
            std::uint32_t actual = 0U;
            if (memory_control_bus.read32(address, actual) != MemoryAccess::success ||
                actual != expected)
                return fail(__LINE__);
        }

        // Base registers always read the fixed 1Fh high byte. DEV0 is
        // size-aligned when the window snapshot is derived; DEV8 is fixed.
        if (memory_control_bus.write32(0xBF801000U, 0xAA480123U) !=
                MemoryAccess::success ||
            memory_control_bus.write32(0x1F801004U, 0xAA802000U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        std::uint32_t base_value = 0U;
        if (memory_control_bus.read32(0x1F801000U, base_value) !=
                MemoryAccess::success || base_value != 0x1F480123U ||
            memory_control_bus.read32(0xBF801004U, base_value) !=
                MemoryAccess::success || base_value != 0x1F802000U)
            return fail(__LINE__);

        std::array<ExternalBusRegionWindow, 4U> active_windows{};
        if (!memory_control_bus.external_bus_region_windows(active_windows) ||
            active_windows[0].base_address != 0x1F480000U ||
            active_windows[0].size_bytes != 0x00080000U ||
            !active_windows[0].enabled ||
            active_windows[1].base_address != 0x1F802000U ||
            active_windows[1].size_bytes != 0x00000080U ||
            !active_windows[1].enabled ||
            active_windows[2].base_address != 0x1FA00000U ||
            active_windows[2].size_bytes != 1U ||
            !active_windows[2].enabled ||
            active_windows[3].base_address != 0x1FC00000U ||
            active_windows[3].size_bytes != 0x00080000U ||
            !active_windows[3].enabled)
            return fail(__LINE__);

        // CPU-visible address classification applies KUSEG/KSEG0/KSEG1
        // translation before consulting the current memory-control windows.
        ExternalBusRegion region = ExternalBusRegion::unknown;
        if (!memory_control_bus.external_bus_region_for_address(
                0x1F480000U, region) || region != ExternalBusRegion::expansion_1)
            return fail(__LINE__);
        if (!memory_control_bus.external_bus_region_for_address(
                0x9F4FFFFFU, region) || region != ExternalBusRegion::expansion_1)
            return fail(__LINE__);
        if (!memory_control_bus.external_bus_region_for_address(
                0xBF802000U, region) || region != ExternalBusRegion::expansion_2)
            return fail(__LINE__);
        if (!memory_control_bus.external_bus_region_for_address(
                0x1FA00000U, region) || region != ExternalBusRegion::expansion_3)
            return fail(__LINE__);
        if (!memory_control_bus.external_bus_region_for_address(
                0x9FC00000U, region) || region != ExternalBusRegion::bios_rom)
            return fail(__LINE__);
        if (!memory_control_bus.external_bus_region_for_address(
                0xBFC7FFFFU, region) || region != ExternalBusRegion::bios_rom)
            return fail(__LINE__);
        region = ExternalBusRegion::expansion_2;
        if (memory_control_bus.external_bus_region_for_address(
                0x1FC80000U, region) || region != ExternalBusRegion::expansion_2 ||
            memory_control_bus.external_bus_region_for_address(
                0xCFC00000U, region) || region != ExternalBusRegion::expansion_2)
            return fail(__LINE__);

        // Resolve a CPU fetch into a stable BIOS transaction plan. The plan
        // captures the current timing registers and expands the 32-bit fetch
        // into four byte strobes on the default 8-bit BIOS bus.
        ExternalBusTransactionPlan bios_plan{};
        if (!memory_control_bus.make_external_bus_transaction_plan_for_address(
                0xBFC00000U, ExternalBusIntent::instruction_fetch,
                ExternalBusDirection::read, ExternalBusTransferWidth::bits32,
                bios_plan) ||
            bios_plan.request.master != ExternalBusMaster::cpu ||
            bios_plan.request.region != ExternalBusRegion::bios_rom ||
            bios_plan.request.virtual_address != 0xBFC00000U ||
            bios_plan.request.physical_address != 0x1FC00000U ||
            bios_plan.profile.dev_delay_raw != 0x0013243FU ||
            bios_plan.strobe_count != 4U ||
            bios_plan.strobes[0].byte_offset != 0U ||
            bios_plan.strobes[0].kind != ExternalBusStrobeKind::first ||
            bios_plan.strobes[3].byte_offset != 3U ||
            bios_plan.strobes[3].payload_bits != 8U)
            return fail(__LINE__);

        // DEV0 uses its remapped base and profile; a sequential continuation
        // marks every beat as sequential without changing the saved BIOS plan.
        ExternalBusTransactionPlan dev0_plan{};
        if (!memory_control_bus.make_external_bus_transaction_plan_for_address(
                0x9F480000U, ExternalBusIntent::data_write,
                ExternalBusDirection::write, ExternalBusTransferWidth::bits16,
                dev0_plan, true) ||
            dev0_plan.request.region != ExternalBusRegion::expansion_1 ||
            dev0_plan.request.physical_address != 0x1F480000U ||
            dev0_plan.profile.dev_delay_raw != 0x0013243FU ||
            dev0_plan.strobe_count != 2U ||
            dev0_plan.strobes[0].kind != ExternalBusStrobeKind::sequential ||
            dev0_plan.strobes[1].kind != ExternalBusStrobeKind::sequential ||
            bios_plan.request.region != ExternalBusRegion::bios_rom)
            return fail(__LINE__);

        // Invalid intent/direction pairs and DMA requests cannot be silently
        // reinterpreted as CPU external transactions.
        const auto preserved_plan = bios_plan;
        if (memory_control_bus.make_external_bus_transaction_plan_for_address(
                0xBFC00000U, ExternalBusIntent::data_read,
                ExternalBusDirection::write, ExternalBusTransferWidth::bits32,
                bios_plan) ||
            memory_control_bus.make_external_bus_transaction_plan_for_address(
                0xBFC00000U, ExternalBusIntent::dma_transfer,
                ExternalBusDirection::read, ExternalBusTransferWidth::bits32,
                bios_plan) ||
            bios_plan.request.region != preserved_plan.request.region ||
            bios_plan.profile.dev_delay_raw != preserved_plan.profile.dev_delay_raw)
            return fail(__LINE__);

        // A later DEV0/DEV8 reconfiguration produces a new snapshot without
        // changing the previously captured transaction input.
        const auto captured_windows = active_windows;
        if (memory_control_bus.write32(0x1F801008U, 0x0017243FU) !=
                MemoryAccess::success ||
            memory_control_bus.write32(0x1F801004U, 0x1F803000U) !=
                MemoryAccess::success ||
            !memory_control_bus.external_bus_region_windows(active_windows) ||
            active_windows[0].base_address != 0x1F000000U ||
            active_windows[0].size_bytes != 0x00800000U ||
            active_windows[1].enabled)
            return fail(__LINE__);
        // Classification follows the newly programmed live window snapshot:
        // the size-expanded DEV0 window is active and the disabled DEV8 is absent.
        if (!memory_control_bus.external_bus_region_for_address(
                0x1F000000U, region) || region != ExternalBusRegion::expansion_1 ||
            memory_control_bus.external_bus_region_for_address(
                0x1F802000U, region))
            return fail(__LINE__);
        constexpr std::array<ExternalBusRegionWindow, 4U> expected_captured{{
            {ExternalBusRegion::expansion_1, 0x1F480000U, 0x00080000U, true},
            {ExternalBusRegion::expansion_2, 0x1F802000U, 0x00000080U, true},
            {ExternalBusRegion::expansion_3, 0x1FA00000U, 1U, true},
            {ExternalBusRegion::bios_rom, 0x1FC00000U, 0x00080000U, true}
        }};
        for (std::size_t index = 0U; index < captured_windows.size(); ++index) {
            if (captured_windows[index].region != expected_captured[index].region ||
                captured_windows[index].base_address != expected_captured[index].base_address ||
                captured_windows[index].size_bytes != expected_captured[index].size_bytes ||
                captured_windows[index].enabled != expected_captured[index].enabled)
                return fail(__LINE__);
        }
        if (active_windows[2].base_address != expected_captured[2].base_address ||
            active_windows[2].size_bytes != expected_captured[2].size_bytes ||
            active_windows[3].base_address != expected_captured[3].base_address ||
            active_windows[3].size_bytes != expected_captured[3].size_bytes)
            return fail(__LINE__);

        // Invalid BIOS window sizes fail closed and preserve the caller's
        // previous snapshot. Device reset restores all memory-control values.
        const auto before_invalid = active_windows;
        if (memory_control_bus.write32(0x1F801010U, 0x0017243FU) !=
                MemoryAccess::success ||
            memory_control_bus.external_bus_region_windows(active_windows))
            return fail(__LINE__);
        for (std::size_t index = 0U; index < before_invalid.size(); ++index) {
            if (active_windows[index].region != before_invalid[index].region ||
                active_windows[index].base_address != before_invalid[index].base_address ||
                active_windows[index].size_bytes != before_invalid[index].size_bytes ||
                active_windows[index].enabled != before_invalid[index].enabled)
                return fail(__LINE__);
        }
        memory_control_bus.reset_devices();
        for (const auto& [address, expected] : defaults) {
            std::uint32_t actual = 0U;
            if (memory_control_bus.read32(address, actual) != MemoryAccess::success ||
                actual != expected)
                return fail(__LINE__);
        }
    }

    // COM_DELAY is a separate shared phase register. Verify its live value
    // and KSEG1 write path without claiming a calibrated BIOS wait-state model.
    std::uint32_t com_delay = 0U;
    if (reset_bus.read32(0x1F801020U, com_delay) != MemoryAccess::success ||
        com_delay != 0x00001325U ||
        reset_bus.write32(0xBF801020U, 0xFFFF1125U) != MemoryAccess::success ||
        reset_bus.read32(0x1F801020U, com_delay) != MemoryAccess::success ||
        com_delay != 0x00031125U)
        return fail(__LINE__);
    // Load timing address decoding must agree across KUSEG, KSEG0 and
    // KSEG1 aliases. These are current model baselines, not load-shadow
    // overlap targets or a claim of full hardware timing calibration.
    if (bus.cpu_load_cycles(0x00000000U) != 7U ||
        bus.cpu_load_cycles(0x00400000U) != 7U ||
        bus.cpu_load_cycles(0x80000000U) != 7U ||
        bus.cpu_load_cycles(0x80400000U) != 7U ||
        bus.cpu_load_cycles(0xA0000000U) != 7U ||
        bus.cpu_load_cycles(0xA0400000U) != 7U ||
        bus.cpu_load_cycles(i_stat) != 5U ||
        bus.cpu_load_cycles(0x9F801070U) != 5U ||
        bus.cpu_load_cycles(0xBF801070U) != 5U ||
        bus.cpu_load_cycles(0x1F800000U) != 1U ||
        bus.cpu_load_cycles(0x9F800000U) != 1U ||
        bus.cpu_load_cycles(0xBF800000U) != 1U)
        return fail(__LINE__);
    state.set_pc(code);
    state.set_next_pc(code + 4U);
    state.write_gpr(1U, i_stat);
    bus.interrupts().request(vblank);

    // LH reads I_STAT through the CPU bus and obeys the R3000A load delay.
    if (bus.write32(code, i_type(0x21U, 1U, 2U, 0U)) != MemoryAccess::success ||
        bus.write32(code + 4U, 0U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, bus) != StepResult::executed ||
        !state.has_pending_load() || state.read_gpr(2U) != 0U) return fail(__LINE__);
    if (step_instruction(state, bus) != StepResult::executed ||
        state.has_pending_load() || state.read_gpr(2U) != vblank) return fail(__LINE__);

    // Characterize the current on-die LW timing baseline with a system-clock
    // timer. Warm the instruction-cache line first so the measurement isolates
    // the data-load path plus the requested independent NOP instructions.
    // This deliberately records the pre-load-shadow implementation; it is not
    // the hardware overlap target documented in CPU_BUS_TIMING_AUDIT.md.
    for (std::uint32_t nop_count = 0U; nop_count <= 7U; ++nop_count) {
        constexpr std::uint32_t timing_code = 0x80070000U;
        constexpr std::uint32_t timing_code_uncached = 0xA0070000U;
        auto timing_bus_storage = std::make_unique<PsxBus>();
        PsxBus& timing_bus = *timing_bus_storage;
        CpuState timing_cpu{};
        for (std::uint32_t i = 0U; i <= 8U; ++i) {
            const auto instruction = i == 0U
                ? i_type(0x23U, 1U, 2U, 0U) : 0U;
            if (timing_bus.write32(timing_code_uncached + i * 4U, instruction) !=
                MemoryAccess::success) return fail(__LINE__);
        }
        timing_cpu.set_pc(timing_code);
        timing_cpu.set_next_pc(timing_code + 4U);
        timing_cpu.write_gpr(1U, i_stat);
        for (std::uint32_t i = 0U; i <= 8U; ++i) {
            if (step_instruction(timing_cpu, timing_bus) != StepResult::executed)
                return fail(__LINE__);
        }

        // Timer 0 defaults to the system clock. Writing its mode resets the
        // counter without adding CPU-executed MMIO timing to the measurement.
        if (timing_bus.timers().write16(
                TimerController::base_address + 4U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        timing_cpu.set_pc(timing_code);
        timing_cpu.set_next_pc(timing_code + 4U);
        std::uint16_t before = 0U;
        std::uint16_t after = 0U;
        if (timing_bus.timers().read16(TimerController::base_address, before) !=
            MemoryAccess::success) return fail(__LINE__);
        for (std::uint32_t i = 0U; i <= nop_count; ++i) {
            if (step_instruction(timing_cpu, timing_bus) != StepResult::executed)
                return fail(__LINE__);
        }
        if (timing_bus.timers().read16(TimerController::base_address, after) !=
                MemoryAccess::success ||
            static_cast<std::uint16_t>(after - before) != 5U + nop_count)
            return fail(__LINE__);
    }

    // SH writes I_MASK through the same bus abstraction.
    state.set_pc(code + 8U);
    state.set_next_pc(code + 12U);
    state.write_gpr(1U, i_mask);
    state.write_gpr(3U, static_cast<std::uint32_t>(vblank));
    if (bus.write32(code + 8U, i_type(0x29U, 1U, 3U, 0U)) !=
        MemoryAccess::success) return fail(__LINE__);
    state.instruction_cache().invalidate(code + 8U);
    if (step_instruction(state, bus) != StepResult::executed ||
        bus.interrupts().mask() != vblank) return fail(__LINE__);

    // A masked-in hardware IRQ is reflected into COP0 Cause.IP2 and taken
    // through the normal R3000A exception path at the next instruction boundary.
    state.set_pc(code + 12U);
    state.set_next_pc(code + 16U);
    state.write_cop0(cop0_status, 0x00000401U); // IEc + IM2
    if (bus.write32(code + 12U, 0x24040001U) != MemoryAccess::success) return fail(__LINE__);
    state.instruction_cache().invalidate(code + 12U);
    if (step_instruction(state, bus) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        (state.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != 0U ||
        state.read_cop0(cop0_epc) != code + 12U ||
        state.read_gpr(4U) != 0U) return fail(__LINE__);

    // Clearing I_STAT deasserts the wired COP0 Cause.IP2 line on the
    // next CPU boundary; execution then continues at the exception vector.
    if (bus.write16(i_stat, 0U) != MemoryAccess::success ||
        bus.interrupts().pending() ||
        bus.write32(0x80000080U, i_type(0x09U, 0U, 5U, 9U)) !=
            MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, bus) != StepResult::executed ||
        (state.read_cop0(cop0_cause) & (1U << 10U)) != 0U ||
        state.read_gpr(5U) != 9U) return fail(__LINE__);

    // Cached instruction fetches can continue during DMA ownership, while
    // the first external I/O load waits for the current DMA4 block to finish.
    constexpr std::uint32_t spu_dma_madr = 0x1F8010C0U;
    constexpr std::uint32_t spu_dma_bcr = 0x1F8010C4U;
    constexpr std::uint32_t spu_dma_chcr = 0x1F8010C8U;
    constexpr std::uint32_t spu_tsa = 0x1F801DA6U;
    constexpr std::uint32_t spu_cnt = 0x1F801DAAU;
    constexpr std::uint32_t spu_ramctl = 0x1F801DACU;
    constexpr std::uint32_t dma_source = 0x00005000U;
    constexpr std::uint32_t instruction_stream = 0x80020000U; // KSEG0, cached.
    constexpr std::uint32_t instruction_stream_uncached = 0xA0020000U;
    auto timed_bus_storage = std::make_unique<PsxBus>();
    PsxBus& timed_bus = *timed_bus_storage;
    CpuState timed_cpu{};
    for (std::uint32_t i = 0U; i < 220U; ++i) {
        if (timed_bus.write32(instruction_stream_uncached + i * 4U, 0U) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (timed_bus.write32(dma_source, 0xA1B2C3D4U) != MemoryAccess::success ||
        timed_bus.write32(instruction_stream_uncached + 215U * 4U,
            i_type(0x23U, 1U, 2U, 0U)) != MemoryAccess::success)
        return fail(__LINE__);
    timed_cpu.set_pc(instruction_stream);
    timed_cpu.set_next_pc(instruction_stream + 4U);
    timed_cpu.write_gpr(1U, spu_dma_madr);
    // Warm every instruction-cache line used by the NOP loop before DMA starts.
    for (std::uint32_t i = 0U; i < 215U; ++i) {
        if (step_instruction(timed_cpu, timed_bus) != StepResult::executed)
            return fail(__LINE__);
    }
    timed_cpu.set_pc(instruction_stream);
    timed_cpu.set_next_pc(instruction_stream + 4U);
    if (timed_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        timed_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        timed_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        timed_bus.write32(0x1F8010F0U, 1U << 19U) != MemoryAccess::success ||
        timed_bus.write32(spu_dma_madr, dma_source) != MemoryAccess::success ||
        timed_bus.write32(spu_dma_bcr, 0x00010001U) != MemoryAccess::success ||
        timed_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 215U; ++i) {
        if (step_instruction(timed_cpu, timed_bus) != StepResult::executed)
            return fail(__LINE__);
    }
    if (step_instruction(timed_cpu, timed_bus) != StepResult::executed)
        return fail(__LINE__);
    if (timed_bus.spu_ram().read16(16U) != 0xC3D4U ||
        timed_bus.spu_ram().read16(18U) != 0xA1B2U)
        return fail(__LINE__);
    std::uint32_t dma_status = 0U;
    if (timed_bus.read32(spu_dma_chcr, dma_status) != MemoryAccess::success ||
        (dma_status & (1U << 24U)) != 0U) return fail(__LINE__);

    // DMA4 owns the external bus for its initial request/block interval.
    // A cached instruction can still access scratchpad, but a main-RAM load
    // must wait until the DMA block releases the shared bus.
    constexpr std::uint32_t stall_code = 0x80010000U;
    constexpr std::uint32_t stall_code_uncached = 0xA0010000U;
    constexpr std::uint32_t scratchpad_data = 0x1F800100U;
    constexpr std::uint32_t main_ram_data = 0x00006000U;
    auto stall_bus_storage = std::make_unique<PsxBus>();
    PsxBus& stall_bus = *stall_bus_storage;
    CpuState stall_cpu{};
    if (stall_bus.write32(stall_code_uncached, 0U) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 4U,
            i_type(0x23U, 1U, 2U, 0U)) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 8U,
            i_type(0x23U, 9U, 7U, 0U)) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 12U,
            i_type(0x23U, 4U, 3U, 0U)) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 16U,
            i_type(0x23U, 4U, 5U, 0U)) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 20U, 0U) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 24U,
            i_type(0x23U, 4U, 6U, 0U)) != MemoryAccess::success ||
        stall_bus.write32(stall_code_uncached + 28U, 0U) != MemoryAccess::success ||
        stall_bus.write32(scratchpad_data, 0xCAFEBABEU) != MemoryAccess::success ||
        stall_bus.write32(main_ram_data, 0x12345678U) != MemoryAccess::success ||
        stall_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        stall_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        stall_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        stall_bus.write32(0x1F8010F0U, 1U << 19U) != MemoryAccess::success ||
        stall_bus.write32(spu_dma_madr, dma_source) != MemoryAccess::success ||
        stall_bus.write32(spu_dma_bcr, 0x00020001U) != MemoryAccess::success)
        return fail(__LINE__);
    stall_cpu.set_pc(stall_code);
    stall_cpu.set_next_pc(stall_code + 4U);
    stall_cpu.write_gpr(1U, scratchpad_data);
    stall_cpu.write_gpr(4U, main_ram_data);
    stall_cpu.write_gpr(9U, 0x9F800100U); // KSEG0 scratchpad alias.
    // Prime the instruction-cache line before DMA takes the external bus.
    if (step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        stall_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);
    stall_bus.advance_cpu_cycles(1U);
    if (!stall_bus.dma_bus_owned()) return fail(__LINE__);
    // Scratchpad is CPU-private and does not wait for DMA ownership.
    if (step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        !stall_cpu.has_pending_load() || stall_cpu.read_gpr(2U) != 0U ||
        !stall_bus.dma_bus_owned())
        return fail(__LINE__);
    // The KSEG0 alias remains CPU-private while DMA owns the external bus.
    if (step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        !stall_cpu.has_pending_load() || stall_cpu.read_gpr(2U) != 0xCAFEBABEU ||
        stall_cpu.read_gpr(7U) != 0U || !stall_bus.dma_bus_owned())
        return fail(__LINE__);
    // The following cached LW targets main RAM and stalls until DMA4's
    // current block completes; the previous delayed load commits meanwhile.
    // Timer 0 is an independent observer that the wait cycles are not lost
    // when the adapter advances the shared clock.
    constexpr std::uint32_t dma_wait_timer0 = TimerController::base_address;
    constexpr std::uint16_t timer_irq_mode =
        TimerController::mode_irq_target | TimerController::mode_irq_repeat;
    std::uint16_t timer_before_dma_wait = 0U;
    std::uint16_t timer_after_dma_wait = 0U;
    // Arm a short Timer 0 target only after DMA has acquired the bus. The
    // interrupt therefore becomes pending inside the blocked CPU access,
    // not at the step boundary before the wait begins.
    stall_bus.interrupts().write_mask(TimerController::irq_line_base);
    if (stall_bus.write16(dma_wait_timer0 + 4U, timer_irq_mode) != MemoryAccess::success ||
        stall_bus.write16(dma_wait_timer0 + 8U, 1U) != MemoryAccess::success ||
        stall_bus.timers().read16(dma_wait_timer0, timer_before_dma_wait) !=
            MemoryAccess::success)
        return fail(__LINE__);
    auto main_ram_load_result = step_instruction(stall_cpu, stall_bus);
    std::uint32_t main_ram_wait_returns = 0U;
    bool retirement_conflict_recovered = false;
    while (main_ram_load_result == StepResult::waiting &&
           main_ram_wait_returns < 4096U) {
        if (stall_cpu.read_gpr(7U) != 0U ||
            stall_cpu.pending_load_register() != 7U ||
            stall_cpu.pending_load_value() != 0xCAFEBABEU ||
            stall_cpu.read_gpr(2U) != 0xCAFEBABEU)
            return fail(__LINE__);
        ++main_ram_wait_returns;
        if (!stall_bus.dma_bus_owned() && !retirement_conflict_recovered) {
            // Deliberately perturb the architectural PC after the DMA grant
            // becomes available. The read may be sampled, but guarded commit
            // must refuse to publish it against a mismatched CPU snapshot.
            const auto captured_pc = stall_cpu.pc();
            stall_cpu.set_pc(captured_pc + 4U);
            if (step_instruction(stall_cpu, stall_bus) !=
                    StepResult::continuation_conflict ||
                stall_cpu.pc() != captured_pc + 4U ||
                stall_cpu.cpu_internal_memory_load_execution().instruction.phase !=
                    CpuInstructionContinuationPhase::ready_to_resume ||
                stall_cpu.cpu_internal_memory_load_execution().memory.phase !=
                    CpuInternalMemoryPhase::completed ||
                !stall_cpu.cpu_internal_memory_load_execution().memory.sample_valid)
                return fail(__LINE__);

            // Restoring the captured CPU context must retry only retirement;
            // the already sampled RAM value must not be fetched again.
            stall_cpu.set_pc(captured_pc);
            main_ram_load_result = step_instruction(stall_cpu, stall_bus);
            if (main_ram_load_result != StepResult::executed)
                return fail(__LINE__);
            retirement_conflict_recovered = true;
        } else {
            main_ram_load_result = step_instruction(stall_cpu, stall_bus);
        }
    }
    const auto timer_read_after_wait = stall_bus.timers().read16(
        dma_wait_timer0, timer_after_dma_wait);
    if (main_ram_load_result != StepResult::executed ||
        !retirement_conflict_recovered ||
        main_ram_wait_returns == 0U ||
        stall_cpu.read_gpr(2U) != 0xCAFEBABEU ||
        stall_cpu.read_gpr(7U) != 0xCAFEBABEU ||
        !stall_cpu.has_pending_load() || stall_bus.dma_bus_owned() ||
        timer_read_after_wait != MemoryAccess::success ||
        timer_after_dma_wait <= timer_before_dma_wait) {
        std::fprintf(stderr,
            "deferred DMA wait diagnostics: result=%u waits=%u r2=%08X r7=%08X pending=%u dma_owned=%u timer_before=%u timer_after=%u timer_read=%u\\n",
            static_cast<unsigned>(main_ram_load_result), main_ram_wait_returns,
            stall_cpu.read_gpr(2U), stall_cpu.read_gpr(7U),
            static_cast<unsigned>(stall_cpu.has_pending_load()),
            static_cast<unsigned>(stall_bus.dma_bus_owned()),
            timer_before_dma_wait, timer_after_dma_wait,
            static_cast<unsigned>(timer_read_after_wait));
        return fail(__LINE__);
    }
    if ((stall_bus.interrupts().status() & TimerController::irq_line_base) == 0U)
        return fail(__LINE__);
    if (!stall_bus.interrupts().pending())
        return fail(__LINE__);
    if ((stall_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
        return fail(__LINE__);

    // Probe the next architectural boundary on a copy: an enabled Timer 0
    // interrupt must be accepted only after the suspended LW has retired.
    // The production CPU remains untouched for the DMA4 continuation below.
    auto interrupt_probe_cpu = stall_cpu;
    interrupt_probe_cpu.write_cop0(cop0_status, 0x00000401U);
    if (step_instruction(interrupt_probe_cpu, stall_bus) !=
            StepResult::exception_taken ||
        interrupt_probe_cpu.read_cop0(cop0_epc) != stall_code + 16U ||
        (interrupt_probe_cpu.read_cop0(cop0_cause) & 0x7CU) != 0U ||
        (interrupt_probe_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
        interrupt_probe_cpu.pc() != 0x80000080U ||
        interrupt_probe_cpu.next_pc() != 0x80000084U)
        return fail(__LINE__);

    if (stall_bus.read32(spu_dma_chcr, dma_status) != MemoryAccess::success ||
        (dma_status & (1U << 24U)) == 0U ||
        stall_bus.read32(spu_dma_bcr, dma_status) != MemoryAccess::success ||
        dma_status != 0x00010001U)
        return fail(__LINE__);
    // Continue through the remaining DMA block, then prove a subsequent
    // cached CPU RAM load executes after DMA relinquishes the bus. The load
    // delay is retired by the following instruction, so compare only then.
    if (step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        !stall_cpu.has_pending_load() || stall_cpu.read_gpr(5U) != 0U ||
        step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        stall_cpu.has_pending_load() || stall_cpu.read_gpr(5U) != 0x12345678U)
        return fail(__LINE__);

    // SPU DMA has a FIFO-drain interval between blocks: the CPU can run in
    // that gap even though CHCR remains busy. Advance through the measured
    // second-block service window before checking final channel completion.
    stall_bus.advance_cpu_cycles(1200U);
    if (stall_bus.dma_bus_owned() ||
        stall_bus.read32(spu_dma_chcr, dma_status) != MemoryAccess::success ||
        (dma_status & (1U << 24U)) != 0U ||
        step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        !stall_cpu.has_pending_load() || stall_cpu.read_gpr(6U) != 0U ||
        step_instruction(stall_cpu, stall_bus) != StepResult::executed ||
        stall_cpu.has_pending_load() || stall_cpu.read_gpr(6U) != 0x12345678U)
        return fail(__LINE__);


    // Independent DMA4 CPU-wait oracle: the scheduled interpreter and the
    // synchronous execute_instruction path run the same instruction stream
    // against separate live buses. The reference advances bus clocks directly
    // and applies the same documented load baseline after its explicit wait.
    {
        constexpr std::uint32_t code = 0x80010000U;
        constexpr std::uint32_t code_uncached = 0xA0010000U;
        constexpr std::uint32_t scratchpad_data = 0x1F800100U;
        constexpr std::uint32_t main_ram_data = 0x00006000U;
        constexpr std::uint32_t dma_source = 0x00005000U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base + 0x40U;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 0x44U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 0x48U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            timer0, timer0 + TimerController::timer_stride,
            timer0 + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint32_t lw_scratch = i_type(0x23U, 1U, 2U, 0U);
        constexpr std::uint32_t lw_main = i_type(0x23U, 4U, 3U, 0U);
        auto reference_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        CpuState reference_cpu{};
        CpuState scheduled_cpu{};

        const auto configure = [&](PsxBus& bus) {
            return bus.write32(code_uncached, 0U) == MemoryAccess::success &&
                bus.write32(code_uncached + 4U, lw_scratch) == MemoryAccess::success &&
                bus.write32(code_uncached + 8U, lw_main) == MemoryAccess::success &&
                bus.write32(code_uncached + 12U, 0U) == MemoryAccess::success &&
                bus.write32(code_uncached + 16U, 0U) == MemoryAccess::success &&
                bus.write32(scratchpad_data, 0xCAFEBABEU) == MemoryAccess::success &&
                bus.write32(main_ram_data, 0x12345678U) == MemoryAccess::success &&
                bus.write32(dma_source, 0xA1B2C3D4U) == MemoryAccess::success &&
                bus.write16(0x1F801DA6U, 2U) == MemoryAccess::success &&
                bus.write16(0x1F801DACU, 0x0004U) == MemoryAccess::success &&
                bus.write16(0x1F801DAAU, 0x0020U) == MemoryAccess::success &&
                bus.write32(DmaController::dpcr_address, 1U << 19U) ==
                    MemoryAccess::success &&
                bus.write32(dma_madr, dma_source) == MemoryAccess::success &&
                bus.write32(dma_bcr, 0x00020001U) == MemoryAccess::success;
        };
        if (!configure(*reference_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        std::uint32_t direct_scratch_word = 0U;
        std::uint32_t direct_main_word = 0U;
        std::uint32_t direct_nop_word = 0U;
        if (reference_bus->read32(code_uncached + 4U, direct_scratch_word) !=
                MemoryAccess::success ||
            reference_bus->read32(code_uncached + 8U, direct_main_word) !=
                MemoryAccess::success ||
            reference_bus->read32(code_uncached + 12U, direct_nop_word) !=
                MemoryAccess::success)
            return fail(__LINE__);
        const auto direct_scratch_instruction = decode(direct_scratch_word);
        const auto direct_main_instruction = decode(direct_main_word);
        const auto direct_nop_instruction = decode(direct_nop_word);
        reference_cpu.set_pc(code);
        reference_cpu.set_next_pc(code + 4U);
        scheduled_cpu.set_pc(code);
        scheduled_cpu.set_next_pc(code + 4U);

        // Prime the scheduled instruction-cache line. The synchronous oracle
        // executes the same NOP and advances the equivalent four refill cycles.
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, decode(0U), *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(InstructionCache::miss_cycles);
        reference_cpu.set_pc(code + 4U);
        reference_cpu.set_next_pc(code + 8U);
        scheduled_cpu.set_pc(code + 4U);
        scheduled_cpu.set_next_pc(code + 8U);
        reference_cpu.write_gpr(1U, scratchpad_data);
        reference_cpu.write_gpr(4U, main_ram_data);
        scheduled_cpu.write_gpr(1U, scratchpad_data);
        scheduled_cpu.write_gpr(4U, main_ram_data);

        if (reference_bus->write32(dma_chcr, 0x01000201U) != MemoryAccess::success ||
            scheduled_bus->write32(dma_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        scheduled_bus->advance_cpu_cycles(1U);
        if (!reference_bus->dma_bus_owned() || !scheduled_bus->dma_bus_owned())
            return fail(__LINE__);

        reference_bus->interrupts().write_mask(timer_irq_mask);
        scheduled_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto base : timer_bases) {
            if (reference_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                scheduled_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                reference_bus->write16(base + 8U, 1U) != MemoryAccess::success ||
                scheduled_bus->write16(base + 8U, 1U) != MemoryAccess::success)
                return fail(__LINE__);
        }
        const auto synchronize_reference_irq = [&]() noexcept {
            auto cause = reference_cpu.read_cop0(cop0_cause);
            if (reference_bus->interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            reference_cpu.write_cop0(cop0_cause, cause);
        };

        const auto cpu_states_match = [&]() {
            if (reference_cpu.pc() != scheduled_cpu.pc() ||
                reference_cpu.next_pc() != scheduled_cpu.next_pc() ||
                reference_cpu.in_delay_slot() != scheduled_cpu.in_delay_slot() ||
                reference_cpu.hi() != scheduled_cpu.hi() ||
                reference_cpu.lo() != scheduled_cpu.lo() ||
                reference_cpu.hilo_busy_cycles() != scheduled_cpu.hilo_busy_cycles() ||
                reference_cpu.has_pending_load() != scheduled_cpu.has_pending_load() ||
                reference_cpu.pending_load_register() !=
                    scheduled_cpu.pending_load_register() ||
                reference_cpu.pending_load_value() != scheduled_cpu.pending_load_value())
                return false;
            for (std::size_t reg = 0U; reg < gpr_count; ++reg)
                if (reference_cpu.read_gpr(reg) != scheduled_cpu.read_gpr(reg))
                    return false;
            for (std::size_t reg = 0U; reg < cop0_register_count; ++reg)
                if (reference_cpu.read_cop0(reg) != scheduled_cpu.read_cop0(reg))
                    return false;
            return true;
        };
        const auto buses_match = [&]() {
            std::uint32_t ref_madr = 0U;
            std::uint32_t sch_madr = 0U;
            std::uint32_t ref_bcr = 0U;
            std::uint32_t sch_bcr = 0U;
            std::uint32_t ref_chcr = 0U;
            std::uint32_t sch_chcr = 0U;
            std::uint32_t ref_ram = 0U;
            std::uint32_t sch_ram = 0U;
            if (reference_bus->read32(dma_madr, ref_madr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_madr, sch_madr) != MemoryAccess::success ||
                reference_bus->read32(dma_bcr, ref_bcr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_bcr, sch_bcr) != MemoryAccess::success ||
                reference_bus->read32(dma_chcr, ref_chcr) != MemoryAccess::success ||
                scheduled_bus->read32(dma_chcr, sch_chcr) != MemoryAccess::success ||
                reference_bus->read32(main_ram_data, ref_ram) != MemoryAccess::success ||
                scheduled_bus->read32(main_ram_data, sch_ram) != MemoryAccess::success ||
                ref_madr != sch_madr || ref_bcr != sch_bcr || ref_chcr != sch_chcr ||
                ref_ram != sch_ram ||
                reference_bus->dma_bus_owned() != scheduled_bus->dma_bus_owned() ||
                reference_bus->cpu_bus_available_for(main_ram_data, true) !=
                    scheduled_bus->cpu_bus_available_for(main_ram_data, true) ||
                reference_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                reference_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                reference_bus->spu_ram().read16(16U) != scheduled_bus->spu_ram().read16(16U) ||
                reference_bus->spu_ram().read16(18U) != scheduled_bus->spu_ram().read16(18U))
                return false;
            for (const auto base : timer_bases) {
                std::uint16_t ref_counter = 0U, sch_counter = 0U;
                std::uint16_t ref_mode = 0U, sch_mode = 0U;
                if (reference_bus->timers().read16(base, ref_counter) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base, sch_counter) !=
                        MemoryAccess::success ||
                    reference_bus->timers().read16(base + 4U, ref_mode) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base + 4U, sch_mode) !=
                        MemoryAccess::success ||
                    ref_counter != sch_counter || ref_mode != sch_mode)
                    return false;
            }
            return true;
        };
        if (!cpu_states_match() || !buses_match()) return fail(__LINE__);

        // Scratchpad is independent of the DMA-owned main-RAM bus.
        const auto scratch_cycles = reference_bus->cpu_load_cycles(scratchpad_data);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, direct_scratch_instruction,
                *reference_bus) != StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(scratch_cycles);
        synchronize_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.pending_load_value() != 0xCAFEBABEU)
            return fail(__LINE__);

        // The reference waits by advancing the bus directly; the scheduled
        // adapter must reach the same grant boundary and architectural result.
        std::uint32_t reference_wait_cycles = 0U;
        while (!reference_bus->cpu_bus_available_for(main_ram_data, true) &&
               reference_wait_cycles < 4096U) {
            reference_bus->advance_cpu_cycles(1U);
            synchronize_reference_irq();
            ++reference_wait_cycles;
        }
        if (reference_wait_cycles == 0U ||
            !reference_bus->cpu_bus_available_for(main_ram_data, true))
            return fail(__LINE__);
        const auto main_load_cycles = reference_bus->cpu_load_cycles(main_ram_data);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, direct_main_instruction,
                *reference_bus) != StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(main_load_cycles);
        synchronize_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            (reference_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (scheduled_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !reference_bus->interrupts().pending() || !scheduled_bus->interrupts().pending() ||
            (reference_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            !reference_cpu.has_pending_load() ||
            reference_cpu.pending_load_value() != 0x12345678U)
            return fail(__LINE__);

        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, direct_nop_instruction,
                *reference_bus) != StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        synchronize_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.has_pending_load() ||
            reference_cpu.read_gpr(3U) != 0x12345678U ||
            scheduled_cpu.read_gpr(3U) != 0x12345678U)
            return fail(__LINE__);
    }

    // Independent DMA0/MDEC CPU-wait oracle: compare the scheduled
    // interpreter with a synchronous reference while a four-word RAM-to-MDEC
    // transfer owns the external bus. The endpoint payload, DMA state, timer,
    // IRQ level, CPU state, and delayed-load retirement must remain identical.
    {
        constexpr std::uint32_t mdec_code = 0x800B0000U;
        constexpr std::uint32_t mdec_code_uncached = 0xA00B0000U;
        constexpr std::uint32_t mdec_scratchpad = 0x1F800180U;
        constexpr std::uint32_t mdec_main_data = 0x0000C000U;
        constexpr std::uint32_t mdec_source = 0x0000C100U;
        constexpr std::uint32_t mdec_madr = DmaController::channel_base + 0x00U;
        constexpr std::uint32_t mdec_bcr = DmaController::channel_base + 0x04U;
        constexpr std::uint32_t mdec_chcr = DmaController::channel_base + 0x08U;
        constexpr std::uint32_t mdec_dicr = DmaController::dicr_address;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            timer0, timer0 + TimerController::timer_stride,
            timer0 + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        constexpr std::uint32_t mdec_words = 4U;
        constexpr auto lw_scratch = i_type(0x23U, 1U, 2U, 0U);
        constexpr auto lw_main = i_type(0x23U, 4U, 3U, 0U);
        constexpr std::array<std::uint32_t, mdec_words> source_words{
            0x10203040U, 0x50607080U, 0x90A0B0C0U, 0xD0E0F001U};
        BusExecutionMdecEndpoint reference_mdec{};
        BusExecutionMdecEndpoint scheduled_mdec{};
        auto reference_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        auto reference_cpu_storage = std::make_unique<CpuState>();
        auto scheduled_cpu_storage = std::make_unique<CpuState>();
        auto& reference_cpu = *reference_cpu_storage;
        auto& scheduled_cpu = *scheduled_cpu_storage;
        reference_bus->set_mdec_dma_endpoint(&reference_mdec);
        scheduled_bus->set_mdec_dma_endpoint(&scheduled_mdec);

        const auto configure = [&](PsxBus& bus) {
            return bus.write32(mdec_code_uncached, 0U) == MemoryAccess::success &&
                bus.write32(mdec_code_uncached + 4U, lw_scratch) == MemoryAccess::success &&
                bus.write32(mdec_code_uncached + 8U, lw_main) == MemoryAccess::success &&
                bus.write32(mdec_code_uncached + 12U, 0U) == MemoryAccess::success &&
                bus.write32(mdec_code_uncached + 16U, 0U) == MemoryAccess::success &&
                bus.write32(mdec_scratchpad, 0xCAFEBABEU) == MemoryAccess::success &&
                bus.write32(mdec_main_data, 0x12345678U) == MemoryAccess::success &&
                bus.write32(mdec_source, source_words[0]) == MemoryAccess::success &&
                bus.write32(mdec_source + 4U, source_words[1]) == MemoryAccess::success &&
                bus.write32(mdec_source + 8U, source_words[2]) == MemoryAccess::success &&
                bus.write32(mdec_source + 12U, source_words[3]) == MemoryAccess::success &&
                bus.write32(mdec_dicr, (1U << 16U) | (1U << 23U)) ==
                    MemoryAccess::success &&
                bus.write32(DmaController::dpcr_address, 0x00000008U) ==
                    MemoryAccess::success &&
                bus.write32(mdec_madr, mdec_source) == MemoryAccess::success &&
                bus.write32(mdec_bcr, mdec_words) == MemoryAccess::success;
        };
        if (!configure(*reference_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        std::uint32_t scratch_word = 0U;
        std::uint32_t main_word = 0U;
        std::uint32_t nop_word = 0U;
        if (reference_bus->read32(mdec_code_uncached + 4U, scratch_word) !=
                MemoryAccess::success ||
            reference_bus->read32(mdec_code_uncached + 8U, main_word) !=
                MemoryAccess::success ||
            reference_bus->read32(mdec_code_uncached + 12U, nop_word) !=
                MemoryAccess::success)
            return fail(__LINE__);
        const auto scratch_instruction = decode(scratch_word);
        const auto main_instruction = decode(main_word);
        const auto nop_instruction = decode(nop_word);
        reference_cpu.set_pc(mdec_code);
        reference_cpu.set_next_pc(mdec_code + 4U);
        scheduled_cpu.set_pc(mdec_code);
        scheduled_cpu.set_next_pc(mdec_code + 4U);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, decode(0U), *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(InstructionCache::miss_cycles);
        reference_cpu.set_pc(mdec_code + 4U);
        reference_cpu.set_next_pc(mdec_code + 8U);
        scheduled_cpu.set_pc(mdec_code + 4U);
        scheduled_cpu.set_next_pc(mdec_code + 8U);
        reference_cpu.write_gpr(1U, mdec_scratchpad);
        scheduled_cpu.write_gpr(1U, mdec_scratchpad);
        reference_cpu.write_gpr(4U, mdec_main_data);
        scheduled_cpu.write_gpr(4U, mdec_main_data);

        if (reference_bus->write32(mdec_chcr, 0x11000001U) != MemoryAccess::success ||
            scheduled_bus->write32(mdec_chcr, 0x11000001U) != MemoryAccess::success)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        scheduled_bus->advance_cpu_cycles(1U);
        if (reference_mdec.input_count != 1U || scheduled_mdec.input_count != 1U ||
            !std::equal(reference_mdec.input_words.begin(),
                reference_mdec.input_words.begin() + 1,
                source_words.begin()) ||
            !std::equal(scheduled_mdec.input_words.begin(),
                scheduled_mdec.input_words.begin() + 1,
                source_words.begin()) ||
            reference_bus->cpu_bus_available_for(mdec_main_data, true) ||
            scheduled_bus->cpu_bus_available_for(mdec_main_data, true))
            return fail(__LINE__);

        const auto sync_reference_irq = [&]() noexcept {
            auto cause = reference_cpu.read_cop0(cop0_cause);
            if (reference_bus->interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            reference_cpu.write_cop0(cop0_cause, cause);
        };
        const auto cpu_states_match = [&]() {
            if (reference_cpu.pc() != scheduled_cpu.pc() ||
                reference_cpu.next_pc() != scheduled_cpu.next_pc() ||
                reference_cpu.in_delay_slot() != scheduled_cpu.in_delay_slot() ||
                reference_cpu.hi() != scheduled_cpu.hi() ||
                reference_cpu.lo() != scheduled_cpu.lo() ||
                reference_cpu.hilo_busy_cycles() != scheduled_cpu.hilo_busy_cycles() ||
                reference_cpu.has_pending_load() != scheduled_cpu.has_pending_load() ||
                reference_cpu.pending_load_register() != scheduled_cpu.pending_load_register() ||
                reference_cpu.pending_load_value() != scheduled_cpu.pending_load_value())
                return false;
            for (std::size_t reg = 0U; reg < gpr_count; ++reg)
                if (reference_cpu.read_gpr(reg) != scheduled_cpu.read_gpr(reg))
                    return false;
            for (std::size_t reg = 0U; reg < cop0_register_count; ++reg)
                if (reference_cpu.read_cop0(reg) != scheduled_cpu.read_cop0(reg))
                    return false;
            return true;
        };
        const auto buses_match = [&]() {
            std::uint32_t ref_madr = 0U, sch_madr = 0U;
            std::uint32_t ref_bcr = 0U, sch_bcr = 0U;
            std::uint32_t ref_chcr = 0U, sch_chcr = 0U;
            std::uint32_t ref_dicr = 0U, sch_dicr = 0U;
            std::uint32_t ref_ram = 0U, sch_ram = 0U;
            if (reference_bus->read32(mdec_madr, ref_madr) != MemoryAccess::success ||
                scheduled_bus->read32(mdec_madr, sch_madr) != MemoryAccess::success ||
                reference_bus->read32(mdec_bcr, ref_bcr) != MemoryAccess::success ||
                scheduled_bus->read32(mdec_bcr, sch_bcr) != MemoryAccess::success ||
                reference_bus->read32(mdec_chcr, ref_chcr) != MemoryAccess::success ||
                scheduled_bus->read32(mdec_chcr, sch_chcr) != MemoryAccess::success ||
                reference_bus->read32(mdec_dicr, ref_dicr) != MemoryAccess::success ||
                scheduled_bus->read32(mdec_dicr, sch_dicr) != MemoryAccess::success ||
                reference_bus->read32(mdec_main_data, ref_ram) != MemoryAccess::success ||
                scheduled_bus->read32(mdec_main_data, sch_ram) != MemoryAccess::success ||
                ref_madr != sch_madr || ref_bcr != sch_bcr || ref_chcr != sch_chcr ||
                ref_dicr != sch_dicr || ref_ram != sch_ram ||
                reference_bus->dma_bus_owned() != scheduled_bus->dma_bus_owned() ||
                reference_bus->cpu_bus_available_for(mdec_main_data, true) !=
                    scheduled_bus->cpu_bus_available_for(mdec_main_data, true) ||
                reference_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                reference_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                reference_mdec.input_count != scheduled_mdec.input_count ||
                reference_mdec.input_words != scheduled_mdec.input_words)
                return false;

            for (const auto base : timer_bases) {
                std::uint16_t ref_counter = 0U, sch_counter = 0U;
                std::uint16_t ref_mode = 0U, sch_mode = 0U;
                if (reference_bus->timers().read16(base, ref_counter) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base, sch_counter) !=
                        MemoryAccess::success ||
                    reference_bus->timers().read16(base + 4U, ref_mode) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base + 4U, sch_mode) !=
                        MemoryAccess::success ||
                    ref_counter != sch_counter || ref_mode != sch_mode)
                    return false;
            }
            return true;
        };
        if (!cpu_states_match() || !buses_match()) return fail(__LINE__);

        const auto scratch_cycles = reference_bus->cpu_load_cycles(mdec_scratchpad);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, scratch_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(scratch_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.pending_load_value() != 0xCAFEBABEU)
            return fail(__LINE__);

        constexpr std::uint16_t irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        reference_bus->interrupts().write_mask(timer_irq_mask);
        scheduled_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto base : timer_bases) {
            if (reference_bus->write16(base + 4U, irq_mode) != MemoryAccess::success ||
                scheduled_bus->write16(base + 4U, irq_mode) != MemoryAccess::success ||
                reference_bus->write16(base + 8U, 1U) != MemoryAccess::success ||
                scheduled_bus->write16(base + 8U, 1U) != MemoryAccess::success)
                return fail(__LINE__);
        }

        std::uint32_t wait_cycles = 0U;
        while (!reference_bus->cpu_bus_available_for(mdec_main_data, true) &&
               wait_cycles < 64U) {
            reference_bus->advance_cpu_cycles(1U);
            sync_reference_irq();
            ++wait_cycles;
        }
        if (wait_cycles == 0U ||
            !reference_bus->cpu_bus_available_for(mdec_main_data, true))
            return fail(__LINE__);
        const auto main_cycles = reference_bus->cpu_load_cycles(mdec_main_data);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, main_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(main_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            !reference_cpu.has_pending_load() ||
            reference_cpu.pending_load_value() != 0x12345678U ||
            (reference_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (scheduled_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !reference_bus->interrupts().pending() ||
            !scheduled_bus->interrupts().pending() ||
            (reference_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);

        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, nop_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        sync_reference_irq();
        std::uint32_t final_reference_dicr = 0U;
        std::uint32_t final_scheduled_dicr = 0U;
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.has_pending_load() ||
            reference_cpu.read_gpr(3U) != 0x12345678U ||
            scheduled_cpu.read_gpr(3U) != 0x12345678U ||
            reference_mdec.input_count != mdec_words ||
            scheduled_mdec.input_count != mdec_words ||
            reference_mdec.input_words != source_words ||
            scheduled_mdec.input_words != source_words ||
            reference_bus->read32(mdec_dicr, final_reference_dicr) !=
                MemoryAccess::success ||
            scheduled_bus->read32(mdec_dicr, final_scheduled_dicr) !=
                MemoryAccess::success ||
            final_reference_dicr != final_scheduled_dicr ||
            (final_reference_dicr & (1U << 24U)) == 0U ||
            (final_reference_dicr & (1U << 31U)) == 0U ||
            (reference_bus->interrupts().status() & (1U << 3U)) == 0U ||
            (scheduled_bus->interrupts().status() & (1U << 3U)) == 0U)
            return fail(__LINE__);
    }

    // Independent DMA5/PIO CPU-wait oracle: compare the scheduled
    // interpreter with a synchronous reference while a four-word RAM-to-PIO
    // transfer owns the external bus. The endpoint payload, DMA state, timer,
    // IRQ level, CPU state, and delayed-load retirement must remain identical.
    {
        constexpr std::uint32_t pio_code = 0x800B0000U;
        constexpr std::uint32_t pio_code_uncached = 0xA00B0000U;
        constexpr std::uint32_t pio_scratchpad = 0x1F800180U;
        constexpr std::uint32_t pio_main_data = 0x0000C000U;
        constexpr std::uint32_t pio_source = 0x0000C100U;
        constexpr std::uint32_t pio_madr = DmaController::channel_base + 0x50U;
        constexpr std::uint32_t pio_bcr = DmaController::channel_base + 0x54U;
        constexpr std::uint32_t pio_chcr = DmaController::channel_base + 0x58U;
        constexpr std::uint32_t pio_dicr = DmaController::dicr_address;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            timer0, timer0 + TimerController::timer_stride,
            timer0 + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        constexpr std::uint32_t pio_words = 4U;
        constexpr auto lw_scratch = i_type(0x23U, 1U, 2U, 0U);
        constexpr auto lw_main = i_type(0x23U, 4U, 3U, 0U);
        constexpr std::array<std::uint32_t, pio_words> source_words{
            0x10203040U, 0x50607080U, 0x90A0B0C0U, 0xD0E0F001U};
        BusExecutionPioEndpoint reference_pio{};
        BusExecutionPioEndpoint scheduled_pio{};
        auto reference_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        auto reference_cpu_storage = std::make_unique<CpuState>();
        auto scheduled_cpu_storage = std::make_unique<CpuState>();
        auto& reference_cpu = *reference_cpu_storage;
        auto& scheduled_cpu = *scheduled_cpu_storage;
        reference_bus->set_pio_dma_endpoint(&reference_pio);
        scheduled_bus->set_pio_dma_endpoint(&scheduled_pio);

        const auto configure = [&](PsxBus& bus) {
            return bus.write32(pio_code_uncached, 0U) == MemoryAccess::success &&
                bus.write32(pio_code_uncached + 4U, lw_scratch) == MemoryAccess::success &&
                bus.write32(pio_code_uncached + 8U, lw_main) == MemoryAccess::success &&
                bus.write32(pio_code_uncached + 12U, 0U) == MemoryAccess::success &&
                bus.write32(pio_code_uncached + 16U, 0U) == MemoryAccess::success &&
                bus.write32(pio_scratchpad, 0xCAFEBABEU) == MemoryAccess::success &&
                bus.write32(pio_main_data, 0x12345678U) == MemoryAccess::success &&
                bus.write32(pio_source, source_words[0]) == MemoryAccess::success &&
                bus.write32(pio_source + 4U, source_words[1]) == MemoryAccess::success &&
                bus.write32(pio_source + 8U, source_words[2]) == MemoryAccess::success &&
                bus.write32(pio_source + 12U, source_words[3]) == MemoryAccess::success &&
                bus.write32(pio_dicr, (1U << 21U) | (1U << 23U)) ==
                    MemoryAccess::success &&
                bus.write32(DmaController::dpcr_address, 0x00800000U) ==
                    MemoryAccess::success &&
                bus.write32(pio_madr, pio_source) == MemoryAccess::success &&
                bus.write32(pio_bcr, pio_words) == MemoryAccess::success;
        };
        if (!configure(*reference_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        std::uint32_t scratch_word = 0U;
        std::uint32_t main_word = 0U;
        std::uint32_t nop_word = 0U;
        if (reference_bus->read32(pio_code_uncached + 4U, scratch_word) !=
                MemoryAccess::success ||
            reference_bus->read32(pio_code_uncached + 8U, main_word) !=
                MemoryAccess::success ||
            reference_bus->read32(pio_code_uncached + 12U, nop_word) !=
                MemoryAccess::success)
            return fail(__LINE__);
        const auto scratch_instruction = decode(scratch_word);
        const auto main_instruction = decode(main_word);
        const auto nop_instruction = decode(nop_word);
        reference_cpu.set_pc(pio_code);
        reference_cpu.set_next_pc(pio_code + 4U);
        scheduled_cpu.set_pc(pio_code);
        scheduled_cpu.set_next_pc(pio_code + 4U);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, decode(0U), *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(InstructionCache::miss_cycles);
        reference_cpu.set_pc(pio_code + 4U);
        reference_cpu.set_next_pc(pio_code + 8U);
        scheduled_cpu.set_pc(pio_code + 4U);
        scheduled_cpu.set_next_pc(pio_code + 8U);
        reference_cpu.write_gpr(1U, pio_scratchpad);
        scheduled_cpu.write_gpr(1U, pio_scratchpad);
        reference_cpu.write_gpr(4U, pio_main_data);
        scheduled_cpu.write_gpr(4U, pio_main_data);

        if (reference_bus->write32(pio_chcr, 0x11000001U) != MemoryAccess::success ||
            scheduled_bus->write32(pio_chcr, 0x11000001U) != MemoryAccess::success)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        scheduled_bus->advance_cpu_cycles(1U);
        if (reference_pio.input_count != 1U || scheduled_pio.input_count != 1U ||
            !std::equal(reference_pio.input_words.begin(),
                reference_pio.input_words.begin() + 1,
                source_words.begin()) ||
            !std::equal(scheduled_pio.input_words.begin(),
                scheduled_pio.input_words.begin() + 1,
                source_words.begin()) ||
            reference_bus->cpu_bus_available_for(pio_main_data, true) ||
            scheduled_bus->cpu_bus_available_for(pio_main_data, true))
            return fail(__LINE__);

        const auto sync_reference_irq = [&]() noexcept {
            auto cause = reference_cpu.read_cop0(cop0_cause);
            if (reference_bus->interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            reference_cpu.write_cop0(cop0_cause, cause);
        };
        const auto cpu_states_match = [&]() {
            if (reference_cpu.pc() != scheduled_cpu.pc() ||
                reference_cpu.next_pc() != scheduled_cpu.next_pc() ||
                reference_cpu.in_delay_slot() != scheduled_cpu.in_delay_slot() ||
                reference_cpu.hi() != scheduled_cpu.hi() ||
                reference_cpu.lo() != scheduled_cpu.lo() ||
                reference_cpu.hilo_busy_cycles() != scheduled_cpu.hilo_busy_cycles() ||
                reference_cpu.has_pending_load() != scheduled_cpu.has_pending_load() ||
                reference_cpu.pending_load_register() != scheduled_cpu.pending_load_register() ||
                reference_cpu.pending_load_value() != scheduled_cpu.pending_load_value())
                return false;
            for (std::size_t reg = 0U; reg < gpr_count; ++reg)
                if (reference_cpu.read_gpr(reg) != scheduled_cpu.read_gpr(reg))
                    return false;
            for (std::size_t reg = 0U; reg < cop0_register_count; ++reg)
                if (reference_cpu.read_cop0(reg) != scheduled_cpu.read_cop0(reg))
                    return false;
            return true;
        };
        const auto buses_match = [&]() {
            std::uint32_t ref_madr = 0U, sch_madr = 0U;
            std::uint32_t ref_bcr = 0U, sch_bcr = 0U;
            std::uint32_t ref_chcr = 0U, sch_chcr = 0U;
            std::uint32_t ref_dicr = 0U, sch_dicr = 0U;
            std::uint32_t ref_ram = 0U, sch_ram = 0U;
            if (reference_bus->read32(pio_madr, ref_madr) != MemoryAccess::success ||
                scheduled_bus->read32(pio_madr, sch_madr) != MemoryAccess::success ||
                reference_bus->read32(pio_bcr, ref_bcr) != MemoryAccess::success ||
                scheduled_bus->read32(pio_bcr, sch_bcr) != MemoryAccess::success ||
                reference_bus->read32(pio_chcr, ref_chcr) != MemoryAccess::success ||
                scheduled_bus->read32(pio_chcr, sch_chcr) != MemoryAccess::success ||
                reference_bus->read32(pio_dicr, ref_dicr) != MemoryAccess::success ||
                scheduled_bus->read32(pio_dicr, sch_dicr) != MemoryAccess::success ||
                reference_bus->read32(pio_main_data, ref_ram) != MemoryAccess::success ||
                scheduled_bus->read32(pio_main_data, sch_ram) != MemoryAccess::success ||
                ref_madr != sch_madr || ref_bcr != sch_bcr || ref_chcr != sch_chcr ||
                ref_dicr != sch_dicr || ref_ram != sch_ram ||
                reference_bus->dma_bus_owned() != scheduled_bus->dma_bus_owned() ||
                reference_bus->cpu_bus_available_for(pio_main_data, true) !=
                    scheduled_bus->cpu_bus_available_for(pio_main_data, true) ||
                reference_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                reference_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                reference_pio.input_count != scheduled_pio.input_count ||
                reference_pio.input_words != scheduled_pio.input_words)
                return false;
            for (const auto base : timer_bases) {
                std::uint16_t ref_counter = 0U, sch_counter = 0U;
                std::uint16_t ref_mode = 0U, sch_mode = 0U;
                if (reference_bus->timers().read16(base, ref_counter) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base, sch_counter) !=
                        MemoryAccess::success ||
                    reference_bus->timers().read16(base + 4U, ref_mode) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base + 4U, sch_mode) !=
                        MemoryAccess::success ||
                    ref_counter != sch_counter || ref_mode != sch_mode)
                    return false;
            }
            return true;
        };
        if (!cpu_states_match() || !buses_match()) return fail(__LINE__);

        const auto scratch_cycles = reference_bus->cpu_load_cycles(pio_scratchpad);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, scratch_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(scratch_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.pending_load_value() != 0xCAFEBABEU)
            return fail(__LINE__);

        reference_bus->interrupts().write_mask(timer_irq_mask);
        scheduled_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto base : timer_bases) {
            if (reference_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                scheduled_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                reference_bus->write16(base + 8U, 1U) != MemoryAccess::success ||
                scheduled_bus->write16(base + 8U, 1U) != MemoryAccess::success)
                return fail(__LINE__);
        }

        std::uint32_t wait_cycles = 0U;
        while (!reference_bus->cpu_bus_available_for(pio_main_data, true) &&
               wait_cycles < 64U) {
            reference_bus->advance_cpu_cycles(1U);
            sync_reference_irq();
            ++wait_cycles;
        }
        if (wait_cycles == 0U ||
            !reference_bus->cpu_bus_available_for(pio_main_data, true))
            return fail(__LINE__);
        const auto main_cycles = reference_bus->cpu_load_cycles(pio_main_data);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, main_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(main_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            !reference_cpu.has_pending_load() ||
            reference_cpu.pending_load_value() != 0x12345678U ||
            (reference_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (scheduled_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !reference_bus->interrupts().pending() || !scheduled_bus->interrupts().pending() ||
            (reference_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);

        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, nop_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        sync_reference_irq();
        std::uint32_t final_reference_dicr = 0U;
        std::uint32_t final_scheduled_dicr = 0U;
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.has_pending_load() ||
            reference_cpu.read_gpr(3U) != 0x12345678U ||
            scheduled_cpu.read_gpr(3U) != 0x12345678U ||
            reference_pio.input_count != pio_words ||
            scheduled_pio.input_count != pio_words ||
            reference_pio.input_words != source_words ||
            scheduled_pio.input_words != source_words ||
            reference_bus->read32(pio_dicr, final_reference_dicr) !=
                MemoryAccess::success ||
            scheduled_bus->read32(pio_dicr, final_scheduled_dicr) !=
                MemoryAccess::success ||
            final_reference_dicr != final_scheduled_dicr ||
            (final_reference_dicr & (1U << 29U)) == 0U ||
            (final_reference_dicr & (1U << 31U)) == 0U ||
            (reference_bus->interrupts().status() & (1U << 3U)) == 0U ||
            (scheduled_bus->interrupts().status() & (1U << 3U)) == 0U)
            return fail(__LINE__);
    }

    // Independent GPU DMA2 CPU-wait oracle: compare the scheduled live
    // interpreter with a synchronous instruction reference on an independent
    // bus, including linked-list progress, the inter-node CPU slot, IRQ state,
    // DMA registers, GPU payloads, and delayed-load retirement.
    {
        constexpr std::uint32_t gpu_code = 0x80098000U;
        constexpr std::uint32_t gpu_code_uncached = 0xA0098000U;
        constexpr std::uint32_t gpu_data = 0x0000B000U;
        constexpr std::uint32_t gpu_node_a = 0x00003000U;
        constexpr std::uint32_t gpu_node_b = 0x00003100U;
        constexpr std::uint32_t gpu_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t gpu_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t gpu_chcr = DmaController::channel_base + 0x28U;
        constexpr std::uint32_t gpu_dpcr = DmaController::dpcr_address;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            timer0, timer0 + TimerController::timer_stride,
            timer0 + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        constexpr std::uint32_t scratchpad = 0x1F800100U;
        constexpr auto lw_scratch = i_type(0x23U, 1U, 2U, 0U);
        constexpr auto lw_main = i_type(0x23U, 4U, 3U, 0U);
        BusExecutionGpuSink reference_sink{};
        BusExecutionGpuSink scheduled_sink{};
        auto reference_bus = std::make_unique<PsxBus>();
        auto scheduled_bus = std::make_unique<PsxBus>();
        auto reference_cpu_storage = std::make_unique<CpuState>();
        auto scheduled_cpu_storage = std::make_unique<CpuState>();
        auto& reference_cpu = *reference_cpu_storage;
        auto& scheduled_cpu = *scheduled_cpu_storage;
        reference_bus->set_gpu_dma_sink(&reference_sink);
        scheduled_bus->set_gpu_dma_sink(&scheduled_sink);

        const auto configure = [&](PsxBus& bus) {
            return bus.write32(gpu_code_uncached, 0U) == MemoryAccess::success &&
                bus.write32(gpu_code_uncached + 4U, lw_scratch) == MemoryAccess::success &&
                bus.write32(gpu_code_uncached + 8U, lw_main) == MemoryAccess::success &&
                bus.write32(gpu_code_uncached + 12U, 0U) == MemoryAccess::success &&
                bus.write32(scratchpad, 0xCAFEBABEU) == MemoryAccess::success &&
                bus.write32(gpu_data, 0x12345678U) == MemoryAccess::success &&
                bus.write32(gpu_node_a, (1U << 24U) | gpu_node_b) == MemoryAccess::success &&
                bus.write32(gpu_node_a + 4U, 0xA0000001U) == MemoryAccess::success &&
                bus.write32(gpu_node_b, (1U << 24U) | 0x00FFFFFFU) == MemoryAccess::success &&
                bus.write32(gpu_node_b + 4U, 0xB0000002U) == MemoryAccess::success &&
                bus.write32(gpu_dpcr, 1U << 11U) == MemoryAccess::success;
        };
        if (!configure(*reference_bus) || !configure(*scheduled_bus))
            return fail(__LINE__);

        std::uint32_t scratch_word = 0U;
        std::uint32_t main_word = 0U;
        std::uint32_t nop_word = 0U;
        if (reference_bus->read32(gpu_code_uncached + 4U, scratch_word) !=
                MemoryAccess::success ||
            reference_bus->read32(gpu_code_uncached + 8U, main_word) !=
                MemoryAccess::success ||
            reference_bus->read32(gpu_code_uncached + 12U, nop_word) !=
                MemoryAccess::success)
            return fail(__LINE__);
        const auto scratch_instruction = decode(scratch_word);
        const auto main_instruction = decode(main_word);
        const auto nop_instruction = decode(nop_word);
        reference_cpu.set_pc(gpu_code);
        reference_cpu.set_next_pc(gpu_code + 4U);
        scheduled_cpu.set_pc(gpu_code);
        scheduled_cpu.set_next_pc(gpu_code + 4U);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, decode(0U), *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(InstructionCache::miss_cycles);
        reference_cpu.set_pc(gpu_code + 4U);
        reference_cpu.set_next_pc(gpu_code + 8U);
        scheduled_cpu.set_pc(gpu_code + 4U);
        scheduled_cpu.set_next_pc(gpu_code + 8U);
        reference_cpu.write_gpr(1U, scratchpad);
        scheduled_cpu.write_gpr(1U, scratchpad);
        reference_cpu.write_gpr(4U, gpu_data);
        scheduled_cpu.write_gpr(4U, gpu_data);

        if (reference_bus->write32(gpu_madr, gpu_node_a) != MemoryAccess::success ||
            scheduled_bus->write32(gpu_madr, gpu_node_a) != MemoryAccess::success ||
            reference_bus->write32(gpu_bcr, 0U) != MemoryAccess::success ||
            scheduled_bus->write32(gpu_bcr, 0U) != MemoryAccess::success ||
            reference_bus->write32(gpu_chcr, 0x01000401U) != MemoryAccess::success ||
            scheduled_bus->write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        scheduled_bus->advance_cpu_cycles(1U);
        if (!reference_bus->dma_bus_owned() || !scheduled_bus->dma_bus_owned())
            return fail(__LINE__);

        const auto sync_reference_irq = [&]() noexcept {
            auto cause = reference_cpu.read_cop0(cop0_cause);
            if (reference_bus->interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            reference_cpu.write_cop0(cop0_cause, cause);
        };
        const auto cpu_states_match = [&]() {
            if (reference_cpu.pc() != scheduled_cpu.pc() ||
                reference_cpu.next_pc() != scheduled_cpu.next_pc() ||
                reference_cpu.in_delay_slot() != scheduled_cpu.in_delay_slot() ||
                reference_cpu.hi() != scheduled_cpu.hi() ||
                reference_cpu.lo() != scheduled_cpu.lo() ||
                reference_cpu.hilo_busy_cycles() != scheduled_cpu.hilo_busy_cycles() ||
                reference_cpu.has_pending_load() != scheduled_cpu.has_pending_load() ||
                reference_cpu.pending_load_register() != scheduled_cpu.pending_load_register() ||
                reference_cpu.pending_load_value() != scheduled_cpu.pending_load_value())
                return false;
            for (std::size_t reg = 0U; reg < gpr_count; ++reg)
                if (reference_cpu.read_gpr(reg) != scheduled_cpu.read_gpr(reg)) return false;
            for (std::size_t reg = 0U; reg < cop0_register_count; ++reg)
                if (reference_cpu.read_cop0(reg) != scheduled_cpu.read_cop0(reg)) return false;
            return true;
        };
        const auto buses_match = [&]() {
            std::uint32_t ref_madr = 0U, sch_madr = 0U;
            std::uint32_t ref_bcr = 0U, sch_bcr = 0U;
            std::uint32_t ref_chcr = 0U, sch_chcr = 0U;
            std::uint32_t ref_ram = 0U, sch_ram = 0U;
            if (reference_bus->read32(gpu_madr, ref_madr) != MemoryAccess::success ||
                scheduled_bus->read32(gpu_madr, sch_madr) != MemoryAccess::success ||
                reference_bus->read32(gpu_bcr, ref_bcr) != MemoryAccess::success ||
                scheduled_bus->read32(gpu_bcr, sch_bcr) != MemoryAccess::success ||
                reference_bus->read32(gpu_chcr, ref_chcr) != MemoryAccess::success ||
                scheduled_bus->read32(gpu_chcr, sch_chcr) != MemoryAccess::success ||
                reference_bus->read32(gpu_data, ref_ram) != MemoryAccess::success ||
                scheduled_bus->read32(gpu_data, sch_ram) != MemoryAccess::success ||
                ref_madr != sch_madr || ref_bcr != sch_bcr || ref_chcr != sch_chcr ||
                ref_ram != sch_ram ||
                reference_bus->dma_bus_owned() != scheduled_bus->dma_bus_owned() ||
                reference_bus->cpu_bus_available_for(gpu_data, true) !=
                    scheduled_bus->cpu_bus_available_for(gpu_data, true) ||
                reference_bus->interrupts().status() != scheduled_bus->interrupts().status() ||
                reference_bus->interrupts().pending() != scheduled_bus->interrupts().pending() ||
                reference_sink.count != scheduled_sink.count ||
                reference_sink.words != scheduled_sink.words)
                return false;
            for (const auto base : timer_bases) {
                std::uint16_t ref_counter = 0U, sch_counter = 0U;
                std::uint16_t ref_mode = 0U, sch_mode = 0U;
                if (reference_bus->timers().read16(base, ref_counter) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base, sch_counter) !=
                        MemoryAccess::success ||
                    reference_bus->timers().read16(base + 4U, ref_mode) !=
                        MemoryAccess::success ||
                    scheduled_bus->timers().read16(base + 4U, sch_mode) !=
                        MemoryAccess::success ||
                    ref_counter != sch_counter || ref_mode != sch_mode)
                    return false;
            }
            return true;
        };
        if (!cpu_states_match() || !buses_match()) return fail(__LINE__);

        const auto scratch_cycles = reference_bus->cpu_load_cycles(scratchpad);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, scratch_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(scratch_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.pending_load_value() != 0xCAFEBABEU)
            return fail(__LINE__);

        reference_bus->interrupts().write_mask(timer_irq_mask);
        scheduled_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto base : timer_bases) {
            if (reference_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                scheduled_bus->write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                reference_bus->write16(base + 8U, 1U) != MemoryAccess::success ||
                scheduled_bus->write16(base + 8U, 1U) != MemoryAccess::success)
                return fail(__LINE__);
        }

        std::uint32_t wait_cycles = 0U;
        while (!reference_bus->cpu_bus_available_for(gpu_data, true) &&
               wait_cycles < 4096U) {
            reference_bus->advance_cpu_cycles(1U);
            sync_reference_irq();
            ++wait_cycles;
        }
        if (wait_cycles == 0U ||
            !reference_bus->cpu_bus_available_for(gpu_data, true))
            return fail(__LINE__);
        const auto main_cycles = reference_bus->cpu_load_cycles(gpu_data);
        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, main_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(main_cycles);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            !reference_cpu.has_pending_load() ||
            reference_cpu.pending_load_value() != 0x12345678U ||
            (reference_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (scheduled_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !reference_bus->interrupts().pending() || !scheduled_bus->interrupts().pending() ||
            (reference_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            (scheduled_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);

        if (step_until_complete(scheduled_cpu, *scheduled_bus) != StepResult::executed ||
            execute_instruction(reference_cpu, nop_instruction, *reference_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        reference_bus->advance_cpu_cycles(1U);
        sync_reference_irq();
        if (!cpu_states_match() || !buses_match() ||
            reference_cpu.has_pending_load() ||
            reference_cpu.read_gpr(3U) != 0x12345678U ||
            scheduled_cpu.read_gpr(3U) != 0x12345678U)
            return fail(__LINE__);
    }

    // A cached CPU load must wait for GPU DMA2's active linked-list node,
    // then use the documented CPU slot between nodes rather than waiting for
    // the complete linked-list transfer.
    {
        constexpr std::uint32_t gpu_code = 0x800A0000U;
        constexpr std::uint32_t gpu_code_uncached = 0xA00A0000U;
        constexpr std::uint32_t gpu_data = 0x0000B000U;
        constexpr std::uint32_t gpu_node_a = 0x00003000U;
        constexpr std::uint32_t gpu_node_b = 0x00003100U;
        constexpr std::uint32_t gpu_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t gpu_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t gpu_chcr = DmaController::channel_base + 0x28U;
        constexpr std::uint32_t dpcr = DmaController::dpcr_address;
        BusExecutionGpuSink sink{};
        auto gpu_bus_storage = std::make_unique<PsxBus>();
        PsxBus& gpu_bus = *gpu_bus_storage;
        CpuState gpu_cpu{};
        gpu_bus.set_gpu_dma_sink(&sink);
        constexpr std::uint32_t gpu_scratchpad = 0x1F800100U;
        if (gpu_bus.write32(gpu_code_uncached, 0U) != MemoryAccess::success ||
            gpu_bus.write32(gpu_code_uncached + 4U,
                i_type(0x23U, 1U, 2U, 0U)) != MemoryAccess::success ||
            gpu_bus.write32(gpu_code_uncached + 8U,
                i_type(0x23U, 4U, 3U, 0U)) != MemoryAccess::success ||
            gpu_bus.write32(gpu_code_uncached + 12U, 0U) != MemoryAccess::success ||
            gpu_bus.write32(gpu_scratchpad, 0xCAFEBABEU) != MemoryAccess::success ||
            gpu_bus.write32(gpu_data, 0x12345678U) != MemoryAccess::success ||
            gpu_bus.write32(gpu_node_a, (1U << 24U) | gpu_node_b) !=
                MemoryAccess::success ||
            gpu_bus.write32(gpu_node_a + 4U, 0xA0000001U) !=
                MemoryAccess::success ||
            gpu_bus.write32(gpu_node_b, (1U << 24U) | 0x00FFFFFFU) !=
                MemoryAccess::success ||
            gpu_bus.write32(gpu_node_b + 4U, 0xB0000002U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        gpu_cpu.set_pc(gpu_code);
        gpu_cpu.set_next_pc(gpu_code + 4U);
        if (step_until_complete(gpu_cpu, gpu_bus) != StepResult::executed)
            return fail(__LINE__); // Prime the complete instruction-cache line.
        gpu_cpu.set_pc(gpu_code + 4U);
        gpu_cpu.set_next_pc(gpu_code + 8U);
        gpu_cpu.write_gpr(1U, gpu_scratchpad);
        gpu_cpu.write_gpr(4U, gpu_data);

        if (gpu_bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
            gpu_bus.write32(gpu_madr, gpu_node_a) != MemoryAccess::success ||
            gpu_bus.write32(gpu_bcr, 0U) != MemoryAccess::success ||
            gpu_bus.write32(gpu_chcr, 0x01000401U) != MemoryAccess::success)
            return fail(__LINE__);
        gpu_bus.advance_cpu_cycles(1U);
        if (!gpu_bus.dma_bus_owned()) return fail(__LINE__);

        // Scratchpad is CPU-private: it remains accessible while GPU DMA2
        // owns the external RAM bus.
        if (step_until_complete(gpu_cpu, gpu_bus) != StepResult::executed ||
            !gpu_cpu.has_pending_load() || gpu_cpu.read_gpr(2U) != 0U ||
            !gpu_bus.dma_bus_owned())
            return fail(__LINE__);

        // Timer 0 is armed only after GPU DMA2 owns the bus and after the
        // scratchpad access. Its IRQ must synchronize through the following
        // blocked main-RAM load.
        constexpr std::uint32_t gpu_timer0 = TimerController::base_address;
        constexpr std::uint16_t gpu_timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        gpu_bus.interrupts().write_mask(TimerController::irq_line_base);
        if (gpu_bus.write16(gpu_timer0 + 4U, gpu_timer_irq_mode) !=
                MemoryAccess::success ||
            gpu_bus.write16(gpu_timer0 + 8U, 1U) != MemoryAccess::success)
            return fail(__LINE__);

        if (step_until_complete(gpu_cpu, gpu_bus) != StepResult::executed)
            return fail(__LINE__);
        if (!gpu_cpu.has_pending_load() || gpu_cpu.read_gpr(2U) != 0xCAFEBABEU ||
            gpu_cpu.read_gpr(3U) != 0U ||
            (gpu_bus.interrupts().status() & TimerController::irq_line_base) == 0U ||
            !gpu_bus.interrupts().pending() ||
            (gpu_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);
        if (sink.count != 1U || sink.words[0] != 0xA0000001U)
            return fail(__LINE__);
        // The instruction's remaining execution cycles may already have
        // started the next node; the unchanged sink count proves the load
        // itself completed before that node's first payload word.

        // The second node must still be pending after the CPU consumed the
        // inter-node slot; complete it and retire the delayed LW result.
        gpu_bus.advance_cpu_cycles(11U);
        if (sink.count != 2U || sink.words[1] != 0xB0000002U)
            return fail(__LINE__);
        if (step_until_complete(gpu_cpu, gpu_bus) != StepResult::executed ||
            gpu_cpu.read_gpr(3U) != 0x12345678U)
            return fail(__LINE__);
    }

    // GPU DMA2 must not block CPU-private scratchpad writes while it owns
    // the external RAM bus.
    {
        constexpr std::uint32_t store_code = 0x800B8000U;
        constexpr std::uint32_t store_code_uncached = 0xA00B8000U;
        constexpr std::uint32_t scratchpad = 0x1F800100U;
        constexpr std::uint32_t node_a = 0x00005000U;
        constexpr std::uint32_t node_b = 0x00005100U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 0x28U;
        BusExecutionGpuSink sink{};
        auto bus = std::make_unique<PsxBus>();
        CpuState cpu{};
        bus->set_gpu_dma_sink(&sink);
        if (bus->write32(store_code_uncached, 0U) != MemoryAccess::success ||
            bus->write32(store_code_uncached + 4U,
                i_type(0x2BU, 1U, 5U, 4U)) != MemoryAccess::success ||
            bus->write32(store_code_uncached + 8U, 0U) != MemoryAccess::success ||
            bus->write32(scratchpad, 0xCAFEBABEU) != MemoryAccess::success ||
            bus->write32(node_a, (1U << 24U) | node_b) != MemoryAccess::success ||
            bus->write32(node_a + 4U, 0xC0000003U) != MemoryAccess::success ||
            bus->write32(node_b, (1U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
            bus->write32(node_b + 4U, 0xD0000004U) != MemoryAccess::success ||
            bus->write32(DmaController::dpcr_address, 1U << 11U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        cpu.set_pc(store_code);
        cpu.set_next_pc(store_code + 4U);
        if (step_until_complete(cpu, *bus) != StepResult::executed)
            return fail(__LINE__);
        cpu.set_pc(store_code + 4U);
        cpu.set_next_pc(store_code + 8U);
        cpu.write_gpr(1U, scratchpad);
        cpu.write_gpr(5U, 0xDEADBEEFU);

        if (bus->write32(dma_madr, node_a) != MemoryAccess::success ||
            bus->write32(dma_bcr, 0U) != MemoryAccess::success ||
            bus->write32(dma_chcr, 0x01000401U) != MemoryAccess::success)
            return fail(__LINE__);
        bus->advance_cpu_cycles(1U);
        if (!bus->dma_bus_owned() ||
            step_until_complete(cpu, *bus) != StepResult::executed)
            return fail(__LINE__);

        std::uint32_t scratch_value = 0U;
        if (bus->read32(scratchpad + 4U, scratch_value) != MemoryAccess::success ||
            scratch_value != 0xDEADBEEFU)
            return fail(__LINE__);
        // DMA ownership was checked immediately before the SW; the private
        // scratchpad write itself must complete despite that ownership.
    }

    // DMA6 startup arbitration: a cached I/O load immediately following
    // the CHCR start is allowed through, while the subsequent RAM load waits
    // for the OTC transfer to finish.
    {
        constexpr std::uint32_t startup_code = 0x800A0000U;
        constexpr std::uint32_t startup_code_uncached = 0xA00A0000U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t ram_terminal = 0x00008000U;
        constexpr std::uint32_t io_mask = 0x1F801074U;
        auto startup_bus_storage = std::make_unique<PsxBus>();
        PsxBus& startup_bus = *startup_bus_storage;
        CpuState startup_cpu{};
        startup_bus.interrupts().write_mask(0x155U);
        if (startup_bus.write32(otc_madr, 0x0000801CU) != MemoryAccess::success ||
            startup_bus.write32(otc_bcr, 8U) != MemoryAccess::success ||
            startup_bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            startup_bus.write32(startup_code_uncached, 0U) != MemoryAccess::success ||
            startup_bus.write32(startup_code_uncached + 4U,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
            startup_bus.write32(startup_code_uncached + 8U,
                i_type(0x23U, 4U, 3U, 0U)) != MemoryAccess::success ||
            startup_bus.write32(startup_code_uncached + 12U,
                i_type(0x23U, 6U, 5U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        startup_cpu.write_gpr(1U, otc_chcr);
        startup_cpu.write_gpr(2U, 0x11000000U);
        startup_cpu.write_gpr(4U, io_mask);
        startup_cpu.write_gpr(6U, ram_terminal);
        startup_cpu.set_pc(startup_code);
        startup_cpu.set_next_pc(startup_code + 4U);
        // Execute the leading NOP to fill the whole 16-byte instruction line.
        if (step_until_complete(startup_cpu, startup_bus) != StepResult::executed)
            return fail(__LINE__);
        startup_cpu.set_pc(startup_code + 4U);
        startup_cpu.set_next_pc(startup_code + 8U);
        if (step_until_complete(startup_cpu, startup_bus) != StepResult::executed ||
            startup_bus.cpu_bus_available_for(ram_terminal) ||
            !startup_bus.cpu_bus_available_for(io_mask, true) ||
            startup_bus.cpu_bus_available_for(io_mask, false))
            return fail(__LINE__);

        // The I/O load is issued inside the three-clock startup window. Its
        // five-clock device timing advances DMA6, but it must not wait for the
        // entire eight-word OTC transfer to finish.
        if (step_until_complete(startup_cpu, startup_bus) != StepResult::executed ||
            !startup_cpu.has_pending_load() ||
            startup_bus.cpu_bus_available())
            return fail(__LINE__);

        // The next RAM read is serialized behind the remaining OTC transfer.
        if (step_until_complete(startup_cpu, startup_bus) != StepResult::executed ||
            startup_bus.cpu_bus_available() == false ||
            startup_cpu.read_gpr(3U) != 0x155U ||
            startup_cpu.read_gpr(5U) != 0U)
            return fail(__LINE__);
        if (step_until_complete(startup_cpu, startup_bus) != StepResult::executed ||
            startup_cpu.read_gpr(5U) != 0x00FFFFFFU)
            return fail(__LINE__);
    }

    // Cached CPU instructions can enqueue W-buffer stores while DMA owns
    // the external bus. Prime one KSEG0 instruction-cache line before starting
    // OTC, then execute the remaining stores from that cached line during DMA.
    // This verifies CPU-side queue admission only; it deliberately makes no
    // assertion about DMA visibility of pending stores or autonomous retirement.
    {
        constexpr std::uint32_t cached_code = 0x800B0000U;
        constexpr std::uint32_t uncached_code = 0xA00B0000U;
        constexpr std::uint32_t data = 0x0000E000U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};
        if (bus.write32(data, 0U) != MemoryAccess::success ||
            bus.write32(data + 4U, 0U) != MemoryAccess::success ||
            bus.write32(data + 8U, 0U) != MemoryAccess::success ||
            bus.write32(data + 12U, 0U) != MemoryAccess::success ||
            bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success ||
            bus.write32(uncached_code + 4U, i_type(0x2BU, 1U, 3U, 4U)) !=
                MemoryAccess::success ||
            bus.write32(uncached_code + 8U, i_type(0x2BU, 1U, 4U, 8U)) !=
                MemoryAccess::success ||
            bus.write32(uncached_code + 12U, i_type(0x2BU, 1U, 5U, 12U)) !=
                MemoryAccess::success ||
            bus.write32(uncached_code + 16U, i_type(0x2BU, 1U, 6U, 16U)) !=
                MemoryAccess::success ||
            bus.write32(uncached_code + 20U, i_type(0x2BU, 1U, 7U, 20U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(cached_code);
        cpu.set_next_pc(cached_code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x11111111U);
        cpu.write_gpr(3U, 0x22222222U);
        cpu.write_gpr(4U, 0x33333333U);
        cpu.write_gpr(5U, 0x44444444U);
        cpu.write_gpr(6U, 0x55555555U);
        cpu.write_gpr(7U, 0x66666666U);

        // The first SW causes the line refill and is queued before DMA starts.
        if (step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 1U ||
            bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        for (std::uint32_t i = 0U; i < 3U; ++i) {
            if (step_instruction(cpu, bus) != StepResult::executed)
                return fail(__LINE__);
            if (cpu.write_queue().size() != static_cast<std::size_t>(i + 2U))
                return fail(__LINE__);
            std::uint32_t otc_status = 0U;
            if (bus.read32(otc_chcr, otc_status) != MemoryAccess::success ||
                (otc_status & (1U << 24U)) == 0U)
                return fail(__LINE__);
        }
        if (cpu.write_queue().size() != 4U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data)
            return fail(__LINE__);

        // A fifth cached store must wait for DMA to finish before it can
        // retire the oldest queued entry and enqueue the new store.
        cpu.set_pc(cached_code + 12U);
        cpu.set_next_pc(cached_code + 16U);
        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.pc() != cached_code + 12U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);
        if (step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.pc() != cached_code + 16U ||
            cpu.next_pc() != cached_code + 20U ||
            cpu.cpu_store_continuation().phase != CpuStoreContinuationPhase::idle ||
            cpu.write_queue().size() != 4U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 4U)
            return fail(__LINE__);
        std::uint32_t otc_status = 0U;
        std::uint32_t first_committed = 0U;
        if (bus.read32(otc_chcr, otc_status) != MemoryAccess::success ||
            (otc_status & (1U << 24U)) != 0U ||
            bus.read32(data, first_committed) != MemoryAccess::success ||
            first_committed != 0x11111111U)
            return fail(__LINE__);

        // The suspended store must release its instruction slot as soon as
        // it is enqueued. Two later guest stores can then reuse that slot
        // while older FIFO entries are still pending retirement.
        if (step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.pc() != cached_code + 20U ||
            cpu.cpu_store_continuation().phase != CpuStoreContinuationPhase::idle ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 8U ||
            step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.pc() != cached_code + 24U ||
            cpu.cpu_store_continuation().phase != CpuStoreContinuationPhase::idle ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 12U)
            return fail(__LINE__);

        // A pending hardware interrupt must be observed only at the next
        // architectural boundary, after the resumed store and its successors
        // have retired. It must not replay or discard the suspended SW.
        cpu.write_cop0(cop0_status, 0x00000401U); // IEc + IM2
        bus.interrupts().write_mask(1U);
        bus.interrupts().request(1U);
        if (step_instruction(cpu, bus) != StepResult::exception_taken ||
            cpu.read_cop0(cop0_epc) != cached_code + 24U ||
            (cpu.read_cop0(cop0_cause) & 0x7CU) != 0U ||
            (cpu.read_cop0(cop0_cause) & (1U << 31U)) != 0U)
            return fail(__LINE__);
    }

    // A branch-delay-slot store must retain its delay-slot identity while
    // suspended behind a full W-buffer and active OTC DMA. The branch and
    // delay-slot instruction share a primed I-cache line, so the test isolates
    // store continuation behavior from instruction-fetch bus contention.
    {
        constexpr std::uint32_t code = 0x800D0000U;
        constexpr std::uint32_t uncached_code = 0xA00D0000U;
        constexpr std::uint32_t data = 0x0000E800U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, 0U) != MemoryAccess::success ||
            bus.write32(uncached_code + 4U, 0x10000001U) !=
                MemoryAccess::success || // BEQ r0,r0,+1
            bus.write32(uncached_code + 8U, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);

        // Prime the complete instruction line before DMA takes the bus.
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        if (step_instruction(cpu, bus) != StepResult::executed)
            return fail(__LINE__);
        cpu.set_pc(code + 4U);
        cpu.set_next_pc(code + 8U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xD1A70001U);

        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(data + i * 4U, 0xA5000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::executed ||
            !cpu.in_delay_slot() || cpu.pc() != code + 8U)
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            !cpu.in_delay_slot() ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            !cpu.cpu_store_continuation().in_delay_slot ||
            cpu.pc() != code + 8U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);

        if (step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.in_delay_slot() ||
            cpu.cpu_store_continuation().phase != CpuStoreContinuationPhase::idle ||
            cpu.pc() != code + 12U ||
            cpu.next_pc() != code + 16U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 4U)
            return fail(__LINE__);

        std::uint32_t first_committed = 0U;
        if (bus.read32(data, first_committed) != MemoryAccess::success ||
            first_committed != 0xA5000000U)
            return fail(__LINE__);
    }

    // Exercise every queueable store opcode through the live full-W-buffer
    // suspension path while OTC DMA owns the external bus. The queue payload
    // is inspected after resumption to verify lane masks and merge alignment.
    {
        struct SuspendedStoreCase final {
            std::uint32_t opcode;
            std::uint32_t offset;
            std::uint32_t expected_value;
            std::uint8_t expected_byte_enable;
        };
        constexpr std::array<SuspendedStoreCase, 5U> cases{{
            {0x28U, 1U, 0x0000DD00U, 0x02U}, // SB
            {0x29U, 2U, 0xCCDD0000U, 0x0CU}, // SH
            {0x2BU, 0U, 0xAABBCCDDU, 0x0FU}, // SW
            {0x2AU, 2U, 0x00AABBCCU, 0x07U}, // SWL
            {0x2EU, 1U, 0xBBCCDD00U, 0x0EU}, // SWR
        }};
        constexpr std::uint32_t code = 0x800D1000U;
        constexpr std::uint32_t uncached_code = 0xA00D1000U;
        constexpr std::uint32_t data = 0x00002000U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;

        for (const auto& test_case : cases) {
            auto bus_storage = std::make_unique<PsxBus>();
            PsxBus& bus = *bus_storage;
            CpuState cpu{};
            if (bus.write32(uncached_code, 0U) != MemoryAccess::success ||
                bus.write32(uncached_code + 4U,
                    i_type(test_case.opcode, 1U, 2U, test_case.offset)) !=
                    MemoryAccess::success)
                return fail(__LINE__);

            cpu.set_pc(code);
            cpu.set_next_pc(code + 4U);
            cpu.write_gpr(1U, data);
            cpu.write_gpr(2U, 0xAABBCCDDU);
            if (step_instruction(cpu, bus) != StepResult::executed)
                return fail(__LINE__);

            for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
                if (!cpu.write_queue().enqueue(
                        0x00003000U + i * 4U, 0xB0000000U + i))
                    return fail(__LINE__);
            }
            if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
                bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
                bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
                bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                    MemoryAccess::success ||
                bus.cpu_bus_available())
                return fail(__LINE__);

            if (step_instruction(cpu, bus) != StepResult::waiting ||
                cpu.cpu_store_continuation().phase !=
                    CpuStoreContinuationPhase::payload_staged ||
                cpu.write_queue().size() != CpuWriteQueue::capacity)
                return fail(__LINE__);
            if (step_until_complete(cpu, bus) != StepResult::executed ||
                cpu.pc() != code + 8U ||
                cpu.cpu_store_continuation().phase !=
                    CpuStoreContinuationPhase::idle ||
                cpu.write_queue().size() != CpuWriteQueue::capacity)
                return fail(__LINE__);

            auto queue = cpu.write_queue();
            CpuWriteQueueEntry entry{};
            for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity - 1U; ++i) {
                if (!queue.pop(entry) ||
                    entry.address != 0x00003004U + i * 4U)
                    return fail(__LINE__);
            }
            if (!queue.pop(entry) ||
                entry.address != data ||
                entry.value != test_case.expected_value ||
                entry.byte_enable != test_case.expected_byte_enable ||
                !queue.empty())
                return fail(__LINE__);
        }
    }

    // A suspended store must preserve an older delayed load and commit it
    // exactly once when the store finally retires. This covers the architectural
    // dependency that is not exercised by the opcode/lane matrix above.
    {
        constexpr std::uint32_t code = 0x800D2000U;
        constexpr std::uint32_t uncached_code = 0xA00D2000U;
        constexpr std::uint32_t data = 0x00002400U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t delayed_value = 0xC001D00DU;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x51A7E123U);
        cpu.write_gpr(3U, 0x11111111U);
        cpu.schedule_load(3U, delayed_value);

        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(
                    0x00003400U + i * 4U, 0xB1000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            !cpu.has_pending_load() || cpu.pending_load_register() != 3U ||
            cpu.pending_load_value() != delayed_value ||
            cpu.read_gpr(3U) != 0x11111111U ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        if (step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.has_pending_load() || cpu.read_gpr(3U) != delayed_value ||
            cpu.pc() != code + 4U ||
            cpu.cpu_store_continuation().phase != CpuStoreContinuationPhase::idle ||
            cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity - 1U; ++i) {
            if (!queue.pop(entry) || entry.address != 0x00003404U + i * 4U)
                return fail(__LINE__);
        }
        if (!queue.pop(entry) || entry.address != data ||
            entry.value != 0x51A7E123U || entry.byte_enable != 0x0FU ||
            !queue.empty())
            return fail(__LINE__);
    }

    // A suspended store must reject an externally mutated source register
    // rather than publishing a payload derived from a stale architectural snapshot.
    {
        constexpr std::uint32_t code = 0x800D2800U;
        constexpr std::uint32_t uncached_code = 0xA00D2800U;
        constexpr std::uint32_t data = 0x00002800U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x51A7E123U);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(
                    0x00003800U + i * 4U, 0xB2000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.pc() != code)
            return fail(__LINE__);

        cpu.write_gpr(2U, 0xDEADBEEFU);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            cpu.pc() != code || cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!queue.pop(entry) || entry.address != 0x00003800U + i * 4U ||
                entry.value != 0xB2000000U + i)
                return fail(__LINE__);
        }
        if (!queue.empty()) return fail(__LINE__);
    }

    // A suspended store must also reject a changed delayed-load tuple.
    // The pending load belongs to the instruction boundary snapshot just as
    // much as PC and source registers do; publishing after it changes would
    // retire against a different architectural state.
    {
        constexpr std::uint32_t code = 0x800D2C00U;
        constexpr std::uint32_t uncached_code = 0xA00D2C00U;
        constexpr std::uint32_t data = 0x00002C00U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x76543210U);
        cpu.schedule_load(3U, 0x11112222U);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(
                    0x00003C00U + i * 4U, 0xB3000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            !cpu.has_pending_load() ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        cpu.schedule_load(4U, 0x33334444U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            !cpu.has_pending_load() || cpu.pending_load_register() != 4U ||
            cpu.pending_load_value() != 0x33334444U || cpu.pc() != code ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);
    }

    // A suspended store must reject a CP0 Status mutation. In particular,
    // changing IsC while the store is staged must not let it resume under a
    // different cache-isolation mode than the one in which it was captured.
    {
        constexpr std::uint32_t code = 0x800D3800U;
        constexpr std::uint32_t uncached_code = 0xA00D3800U;
        constexpr std::uint32_t data = 0x00003200U;
        constexpr std::uint32_t otc_destination = 0x00007A00U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};
        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x13579BDFU);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i)
            if (!cpu.write_queue().enqueue(0x00004200U + i * 4U, 0xC6000000U + i))
                return fail(__LINE__);
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || bus.cpu_bus_available())
            return fail(__LINE__);
        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);
        cpu.write_cop0(cop0_status, 1U << 16U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            cpu.read_cop0(cop0_status) != (1U << 16U) || cpu.pc() != code ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);
    }

    // A suspended store must reject a KUc privilege-mode mutation. Changing
    // the current privilege mode while the store is staged must not let it
    // resume under a different address-translation/access context.
    {
        constexpr std::uint32_t code = 0x800D3C00U;
        constexpr std::uint32_t uncached_code = 0xA00D3C00U;
        constexpr std::uint32_t data = 0x00003600U;
        constexpr std::uint32_t otc_destination = 0x00007B00U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};
        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x13579BDFU);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i)
            if (!cpu.write_queue().enqueue(0x00004600U + i * 4U, 0xC7000000U + i))
                return fail(__LINE__);
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || bus.cpu_bus_available())
            return fail(__LINE__);
        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);
        cpu.write_cop0(cop0_status, 1U << 1U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            cpu.read_cop0(cop0_status) != (1U << 1U) || cpu.pc() != code ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);
    }

    // Changes to interrupt-enable/mask bits do not alter store semantics.
    // A staged store must remain suspended (not conflict) while DMA owns the
    // bus, even when IEc and IM2 change between attempts to resume it.
    {
        constexpr std::uint32_t code = 0x800D3E00U;
        constexpr std::uint32_t uncached_code = 0xA00D3E00U;
        constexpr std::uint32_t data = 0x00003800U;
        constexpr std::uint32_t otc_destination = 0x00007D00U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};
        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0x2468ACE0U);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i)
            if (!cpu.write_queue().enqueue(0x00004800U + i * 4U, 0xD8000000U + i))
                return fail(__LINE__);
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || bus.cpu_bus_available())
            return fail(__LINE__);
        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity)
            return fail(__LINE__);
        cpu.write_cop0(cop0_status, 0x00000401U); // IEc and IM2 change; store semantics are unchanged
        const auto retry_result = step_instruction(cpu, bus);
        if (retry_result == StepResult::continuation_conflict ||
            cpu.read_cop0(cop0_status) != 0x00000400U)
            return fail(__LINE__);
        if (retry_result == StepResult::waiting) {
            if (cpu.pc() != code ||
                cpu.write_queue().size() != CpuWriteQueue::capacity ||
                cpu.cpu_store_continuation().phase !=
                    CpuStoreContinuationPhase::payload_staged)
                return fail(__LINE__);
        } else if (retry_result == StepResult::executed) {
            if (cpu.pc() != code + 4U ||
                cpu.cpu_store_continuation().phase !=
                    CpuStoreContinuationPhase::idle)
                return fail(__LINE__);
        } else {
            return fail(__LINE__);
        }
    }

    // A suspended store must reject a caller-mutated PC before publishing
    // its staged payload, preserving the queue and the caller's CPU state.
    {
        constexpr std::uint32_t code = 0x800D4000U;
        constexpr std::uint32_t uncached_code = 0xA00D4000U;
        constexpr std::uint32_t data = 0x00003400U;
        constexpr std::uint32_t otc_destination = 0x00007C00U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xA1B2C3D4U);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(
                    0x00004400U + i * 4U, 0xB5000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.pc() != code || cpu.next_pc() != code + 4U)
            return fail(__LINE__);

        cpu.set_pc(code + 4U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            cpu.pc() != code + 4U || cpu.next_pc() != code + 4U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!queue.pop(entry) || entry.address != 0x00004400U + i * 4U ||
                entry.value != 0xB5000000U + i)
                return fail(__LINE__);
        }
        if (!queue.empty()) return fail(__LINE__);
    }

    // A suspended store must reject a changed sequential-control-flow
    // target as well as a changed PC or delayed-load tuple. The staged store
    // cannot be published against a different next-PC snapshot.
    {
        constexpr std::uint32_t code = 0x800D3000U;
        constexpr std::uint32_t uncached_code = 0xA00D3000U;
        constexpr std::uint32_t data = 0x00003000U;
        constexpr std::uint32_t otc_destination = 0x00007800U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xA1B2C3D4U);
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!cpu.write_queue().enqueue(
                    0x00004000U + i * 4U, 0xB4000000U + i))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.pc() != code || cpu.next_pc() != code + 4U)
            return fail(__LINE__);

        cpu.set_next_pc(code + 8U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            cpu.pc() != code || cpu.next_pc() != code + 8U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t i = 0U; i < CpuWriteQueue::capacity; ++i) {
            if (!queue.pop(entry) || entry.address != 0x00004000U + i * 4U ||
                entry.value != 0xB4000000U + i)
                return fail(__LINE__);
        }
        if (!queue.empty()) return fail(__LINE__);
    }

    // A suspended delay-slot store must retain the branch outcome and target.
    // Mutating either while the W-buffer is full would otherwise redirect the
    // architectural successor after the store is published.
    {
        constexpr std::uint32_t code = 0x800D4400U;
        constexpr std::uint32_t uncached_code = 0xA00D4400U;
        constexpr std::uint32_t data = 0x00003440U;
        constexpr std::uint32_t otc_destination = 0x00007C40U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.set_in_delay_slot(true);
        cpu.set_delay_slot_branch(true, code + 0x100U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xA1B2C3D4U);
        for (std::uint32_t entry = 0U; entry < CpuWriteQueue::capacity; ++entry) {
            if (!cpu.write_queue().enqueue(
                    0x00004800U + entry * 4U, 0xB6000000U + entry))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            !cpu.in_delay_slot() || !cpu.delay_slot_branch_taken() ||
            cpu.delay_slot_target_address() != code + 0x100U ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        cpu.set_delay_slot_branch(true, code + 0x200U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            !cpu.in_delay_slot() || !cpu.delay_slot_branch_taken() ||
            cpu.delay_slot_target_address() != code + 0x200U ||
            cpu.pc() != code || cpu.next_pc() != code + 4U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t index = 0U; index < CpuWriteQueue::capacity; ++index) {
            if (!queue.pop(entry) || entry.address != 0x00004800U + index * 4U ||
                entry.value != 0xB6000000U + index)
                return fail(__LINE__);
        }
        if (!queue.empty()) return fail(__LINE__);
    }

    // A suspended delay-slot store must reject a taken-to-not-taken mutation.
    // CpuState canonicalizes the target to zero when the branch is not taken,
    // so the continuation must reject the changed branch-control snapshot.
    {
        constexpr std::uint32_t code = 0x800D4500U;
        constexpr std::uint32_t uncached_code = 0xA00D4500U;
        constexpr std::uint32_t data = 0x00003480U;
        constexpr std::uint32_t otc_destination = 0x00007C80U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.set_in_delay_slot(true);
        cpu.set_delay_slot_branch(true, code + 0x100U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xA1B2C3D4U);
        for (std::uint32_t entry = 0U; entry < CpuWriteQueue::capacity; ++entry) {
            if (!cpu.write_queue().enqueue(
                    0x00004C00U + entry * 4U, 0xB7000000U + entry))
                return fail(__LINE__);
        }
        if (bus.write32(otc_madr, otc_destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || bus.cpu_bus_available())
            return fail(__LINE__);

        if (step_instruction(cpu, bus) != StepResult::waiting ||
            !cpu.in_delay_slot() || !cpu.delay_slot_branch_taken() ||
            cpu.delay_slot_target_address() != code + 0x100U ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        cpu.set_delay_slot_branch(false, code + 0x100U);
        if (step_instruction(cpu, bus) != StepResult::continuation_conflict ||
            !cpu.in_delay_slot() || cpu.delay_slot_branch_taken() ||
            cpu.delay_slot_target_address() != 0U ||
            cpu.pc() != code || cpu.next_pc() != code + 4U ||
            cpu.write_queue().size() != CpuWriteQueue::capacity ||
            cpu.cpu_store_continuation().phase !=
                CpuStoreContinuationPhase::payload_staged)
            return fail(__LINE__);

        auto queue = cpu.write_queue();
        CpuWriteQueueEntry entry{};
        for (std::uint32_t index = 0U; index < CpuWriteQueue::capacity; ++index) {
            if (!queue.pop(entry) || entry.address != 0x00004C00U + index * 4U ||
                entry.value != 0xB7000000U + index)
                return fail(__LINE__);
        }
        if (!queue.empty()) return fail(__LINE__);
    }

    // An uncached KSEG1 instruction fetch is an external-bus access and
    // must wait while OTC DMA6 owns the bus. Unlike a cached KSEG0 hit, it
    // cannot execute from the instruction cache during DMA ownership.
    {
        constexpr std::uint32_t uncached_code = 0xA0090000U;
        constexpr std::uint32_t otc_destination = 0x00007000U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t dpcr = DmaController::dpcr_address;
        auto uncached_fetch_bus_storage = std::make_unique<PsxBus>();
        PsxBus& uncached_fetch_bus = *uncached_fetch_bus_storage;
        CpuState uncached_fetch_cpu{};
        if (uncached_fetch_bus.write32(uncached_code,
                i_type(0x09U, 0U, 1U, 0x0055U)) != MemoryAccess::success ||
            uncached_fetch_bus.write32(uncached_code + 4U, 0U) !=
                MemoryAccess::success ||
            uncached_fetch_bus.write32(otc_madr, otc_destination) !=
                MemoryAccess::success ||
            uncached_fetch_bus.write32(otc_bcr, 3U) != MemoryAccess::success ||
            uncached_fetch_bus.write32(otc_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            uncached_fetch_bus.write32(dpcr, 0x08000000U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        if (uncached_fetch_bus.cpu_bus_available())
            return fail(__LINE__);
        uncached_fetch_cpu.set_pc(uncached_code);
        uncached_fetch_cpu.set_next_pc(uncached_code + 4U);
        if (step_instruction(uncached_fetch_cpu, uncached_fetch_bus) !=
                StepResult::executed ||
            uncached_fetch_cpu.read_gpr(1U) != 0x55U ||
            !uncached_fetch_bus.cpu_bus_available())
            return fail(__LINE__);
        std::uint32_t otc_word = 0U;
        if (uncached_fetch_bus.read32(otc_destination, otc_word) !=
                MemoryAccess::success || otc_word != otc_destination - 4U ||
            uncached_fetch_bus.read32(otc_destination - 4U, otc_word) !=
                MemoryAccess::success || otc_word != otc_destination - 8U ||
            uncached_fetch_bus.read32(otc_destination - 8U, otc_word) !=
                MemoryAccess::success || otc_word != 0x00FFFFFFU)
            return fail(__LINE__);
    }

    // Cached instruction fetches do not bypass the external-bus wait for
    // MMIO data accesses: both a register read and a register write must wait
    // for an active DMA6 OTC transfer to release the bus.
    {
        constexpr std::uint32_t mmio_code = 0x800A0000U;
        constexpr std::uint32_t mmio_code_uncached = 0xA00A0000U;
        constexpr std::uint32_t mmio_otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t mmio_otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t mmio_otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t mmio_dicr = DmaController::dicr_address;
        constexpr std::array<std::uint32_t, 3U> mmio_timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t mmio_timer_irq_mask =
            static_cast<std::uint16_t>(TimerController::irq_line_base |
                (TimerController::irq_line_base << 1U) |
                (TimerController::irq_line_base << 2U));
        constexpr std::uint16_t mmio_timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        auto mmio_stall_bus_storage = std::make_unique<PsxBus>();
        PsxBus& mmio_stall_bus = *mmio_stall_bus_storage;
        CpuState mmio_stall_cpu{};
        if (mmio_stall_bus.write32(mmio_code_uncached, 0U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_code_uncached + 4U, 0U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_code_uncached + 8U,
                i_type(0x23U, 1U, 2U, 0U)) != MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_code_uncached + 12U,
                i_type(0x2BU, 4U, 3U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        mmio_stall_cpu.set_pc(mmio_code);
        mmio_stall_cpu.set_next_pc(mmio_code + 4U);
        mmio_stall_cpu.write_gpr(1U, mmio_otc_chcr);
        mmio_stall_cpu.write_gpr(3U, 0U);
        mmio_stall_cpu.write_gpr(4U, mmio_dicr);
        // Execute two NOPs to fill the cached line containing LW and SW.
        if (step_instruction(mmio_stall_cpu, mmio_stall_bus) !=
                StepResult::executed ||
            step_instruction(mmio_stall_cpu, mmio_stall_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        mmio_stall_cpu.set_pc(mmio_code + 8U);
        mmio_stall_cpu.set_next_pc(mmio_code + 12U);
        if (mmio_stall_bus.write32(DmaController::dpcr_address, 0U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_madr, 0x00007100U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_bcr, 3U) != MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(DmaController::dpcr_address,
                0x08000000U) != MemoryAccess::success)
            return fail(__LINE__);
        if (mmio_stall_bus.cpu_bus_available())
            return fail(__LINE__);
        // Timer 0 must continue advancing while the cached MMIO read waits
        // behind DMA6. Its IRQ must reach both I_STAT and COP0 Cause.IP2
        // before the blocked instruction returns.
        mmio_stall_bus.interrupts().write_mask(mmio_timer_irq_mask);
        for (const auto timer_base : mmio_timer_bases) {
            if (mmio_stall_bus.write16(timer_base + 4U, mmio_timer_irq_mode) !=
                    MemoryAccess::success ||
                mmio_stall_bus.write16(timer_base + 8U, 1U) !=
                    MemoryAccess::success)
                return fail(__LINE__);
        }
        if (step_instruction(mmio_stall_cpu, mmio_stall_bus) !=
                StepResult::executed)
            return fail(__LINE__);
        if (!mmio_stall_cpu.has_pending_load())
            return fail(__LINE__);
        if (mmio_stall_cpu.read_gpr(2U) != 0U)
            return fail(__LINE__);
        if (mmio_stall_bus.cpu_bus_available() ||
            (mmio_stall_bus.interrupts().status() & mmio_timer_irq_mask) !=
                mmio_timer_irq_mask ||
            !mmio_stall_bus.interrupts().pending() ||
            (mmio_stall_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);

        if (mmio_stall_bus.write32(DmaController::dpcr_address, 0U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_madr, 0x00007200U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_bcr, 3U) != MemoryAccess::success ||
            mmio_stall_bus.write32(mmio_otc_chcr, 0x11000000U) !=
                MemoryAccess::success ||
            mmio_stall_bus.write32(DmaController::dpcr_address,
                0x08000000U) != MemoryAccess::success)
            return fail(__LINE__);
        if (mmio_stall_bus.cpu_bus_available())
            return fail(__LINE__);
        if (step_instruction(mmio_stall_cpu, mmio_stall_bus) !=
                StepResult::executed ||
            !mmio_stall_bus.cpu_bus_available() ||
            mmio_stall_cpu.read_gpr(2U) != 0x11000002U)
            return fail(__LINE__);
        std::uint32_t dicr_value = 0xFFFFFFFFU;
        if (mmio_stall_bus.read32(mmio_dicr, dicr_value) !=
                MemoryAccess::success || dicr_value != 0U)
            return fail(__LINE__);
    }


    // A dependent cached RAM read must drain its queued store before reading,
    // even when DMA6 owns the external bus. The drain itself waits for the DMA
    // grant; Timer 0 and Cause.IP2 must continue progressing during that wait.
    {
        constexpr std::uint32_t code = 0x800C0000U;
        constexpr std::uint32_t uncached_code = 0xA00C0000U;
        constexpr std::uint32_t data = 0x0000D400U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        // PsxBus owns sizeable device memories; keep it off the Windows
        // runner's limited test-thread stack.
        auto bus = std::make_unique<PsxBus>();
        CpuState cpu{};
        if (bus->write32(data, 0x01020304U) != MemoryAccess::success ||
            bus->write32(uncached_code, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success ||
            bus->write32(uncached_code + 4U, i_type(0x23U, 1U, 3U, 0U)) !=
                MemoryAccess::success ||
            bus->write32(uncached_code + 8U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xA1B2C3D4U);
        if (step_until_complete(cpu, *bus) != StepResult::executed ||
            cpu.write_queue().size() != 1U ||
            bus->write32(DmaController::dpcr_address, 0U) != MemoryAccess::success ||
            bus->write32(otc_madr, 0x00007600U) != MemoryAccess::success ||
            bus->write32(otc_bcr, 3U) != MemoryAccess::success ||
            bus->write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus->write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus->cpu_bus_available())
            return fail(__LINE__);
        bus->interrupts().write_mask(TimerController::irq_line_base);
        if (bus->write16(timer0 + 4U, timer_irq_mode) != MemoryAccess::success ||
            bus->write16(timer0 + 8U, 1U) != MemoryAccess::success)
            return fail(__LINE__);
        if (step_until_complete(cpu, *bus) != StepResult::executed ||
            !cpu.has_pending_load() || cpu.read_gpr(3U) != 0U ||
            !cpu.write_queue().empty() || !bus->cpu_bus_available() ||
            (bus->interrupts().status() & TimerController::irq_line_base) == 0U ||
            !bus->interrupts().pending() ||
            (cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);
        std::uint32_t committed = 0U;
        if (bus->read32(data, committed) != MemoryAccess::success ||
            committed != 0xA1B2C3D4U)
            return fail(__LINE__);
        if (step_until_complete(cpu, *bus) != StepResult::executed ||
            cpu.read_gpr(3U) != 0xA1B2C3D4U)
            return fail(__LINE__);
    }


    // Halfword MMIO accesses must also wait for DMA ownership. I_STAT is
    // read with LH and I_MASK is written with SH from a cached instruction line.
    {
        constexpr std::uint32_t code = 0x800B0000U;
        constexpr std::uint32_t uncached_code = 0xA00B0000U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t istat = 0x1F801070U;
        constexpr std::uint32_t imask = 0x1F801074U;
        auto halfword_bus_storage = std::make_unique<PsxBus>();
        PsxBus& halfword_bus = *halfword_bus_storage;
        CpuState halfword_cpu{};
        if (halfword_bus.write32(uncached_code, 0U) != MemoryAccess::success ||
            halfword_bus.write32(uncached_code + 4U, 0U) != MemoryAccess::success ||
            halfword_bus.write32(uncached_code + 8U,
                i_type(0x21U, 1U, 2U, 0U)) != MemoryAccess::success ||
            halfword_bus.write32(uncached_code + 12U,
                i_type(0x29U, 3U, 4U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        halfword_cpu.set_pc(code);
        halfword_cpu.set_next_pc(code + 4U);
        halfword_cpu.write_gpr(1U, istat);
        halfword_cpu.write_gpr(3U, imask);
        halfword_cpu.write_gpr(4U, 0x0040U);
        if (step_instruction(halfword_cpu, halfword_bus) != StepResult::executed ||
            step_instruction(halfword_cpu, halfword_bus) != StepResult::executed)
            return fail(__LINE__);

        const auto start_otc = [&halfword_bus, otc_madr, otc_bcr, otc_chcr]() {
            return halfword_bus.write32(DmaController::dpcr_address, 0U) ==
                    MemoryAccess::success &&
                halfword_bus.write32(otc_madr, 0x00007300U) ==
                    MemoryAccess::success &&
                halfword_bus.write32(otc_bcr, 2U) == MemoryAccess::success &&
                halfword_bus.write32(otc_chcr, 0x11000000U) ==
                    MemoryAccess::success &&
                halfword_bus.write32(DmaController::dpcr_address,
                    0x08000000U) == MemoryAccess::success;
        };
        if (!start_otc() || halfword_bus.cpu_bus_available())
            return fail(__LINE__);
        halfword_cpu.set_pc(code + 8U);
        halfword_cpu.set_next_pc(code + 12U);
        if (step_instruction(halfword_cpu, halfword_bus) != StepResult::executed ||
            !halfword_bus.cpu_bus_available() || !halfword_cpu.has_pending_load())
            return fail(__LINE__);

        if (!start_otc() || halfword_bus.cpu_bus_available())
            return fail(__LINE__);
        if (step_instruction(halfword_cpu, halfword_bus) != StepResult::executed ||
            !halfword_bus.cpu_bus_available())
            return fail(__LINE__);
        std::uint16_t mask = 0U;
        if (halfword_bus.read16(imask, mask) != MemoryAccess::success ||
            mask != 0x0040U)
            return fail(__LINE__);
    }


    // Byte-width MMIO reads must wait for DMA ownership just like wider reads.
    {
        constexpr std::uint32_t code = 0x800B1000U;
        constexpr std::uint32_t uncached_code = 0xA00B1000U;
        constexpr std::uint32_t cdrom_status = CdromController::base_address;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto byte_bus_storage = std::make_unique<PsxBus>();
        PsxBus& byte_bus = *byte_bus_storage;
        CpuState byte_cpu{};
        std::uint8_t expected_status = 0U;
        if (byte_bus.read8(cdrom_status, expected_status) != MemoryAccess::success ||
            byte_bus.write32(uncached_code, 0U) != MemoryAccess::success ||
            byte_bus.write32(uncached_code + 4U, 0U) != MemoryAccess::success ||
            byte_bus.write32(uncached_code + 8U,
                i_type(0x24U, 1U, 2U, 0U)) != MemoryAccess::success ||
            byte_bus.write32(uncached_code + 12U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        byte_cpu.set_pc(code);
        byte_cpu.set_next_pc(code + 4U);
        byte_cpu.write_gpr(1U, cdrom_status);
        if (step_instruction(byte_cpu, byte_bus) != StepResult::executed ||
            step_instruction(byte_cpu, byte_bus) != StepResult::executed)
            return fail(__LINE__);
        if (byte_bus.write32(DmaController::dpcr_address, 0U) != MemoryAccess::success ||
            byte_bus.write32(otc_madr, 0x00007400U) != MemoryAccess::success ||
            byte_bus.write32(otc_bcr, 2U) != MemoryAccess::success ||
            byte_bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            byte_bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || byte_bus.cpu_bus_available())
            return fail(__LINE__);
        byte_cpu.set_pc(code + 8U);
        byte_cpu.set_next_pc(code + 12U);
        if (step_instruction(byte_cpu, byte_bus) != StepResult::executed ||
            !byte_bus.cpu_bus_available() || !byte_cpu.has_pending_load())
            return fail(__LINE__);
        if (step_instruction(byte_cpu, byte_bus) != StepResult::executed ||
            byte_cpu.read_gpr(2U) != expected_status)
            return fail(__LINE__);
    }


    // Byte-width MMIO stores must wait for DMA ownership before reaching SIO1.
    {
        constexpr std::uint32_t code = 0x800B2000U;
        constexpr std::uint32_t uncached_code = 0xA00B2000U;
        constexpr std::uint32_t sio1_data = Sio1Controller::base_address;
        constexpr std::uint32_t sio1_status =
            Sio1Controller::base_address + Sio1Controller::status_offset;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        auto byte_store_bus_storage = std::make_unique<PsxBus>();
        PsxBus& byte_store_bus = *byte_store_bus_storage;
        CpuState byte_store_cpu{};
        if (byte_store_bus.write16(
                Sio1Controller::base_address + Sio1Controller::control_offset,
                1U) != MemoryAccess::success)
            return fail(__LINE__);
        byte_store_bus.sio1().set_cts(true, byte_store_bus.interrupts());
        std::uint32_t status = 0U;
        if (byte_store_bus.read32(sio1_status, status) != MemoryAccess::success ||
            (status & 0x5U) != 0x5U ||
            byte_store_bus.write32(uncached_code, 0U) != MemoryAccess::success ||
            byte_store_bus.write32(uncached_code + 4U, 0U) != MemoryAccess::success ||
            byte_store_bus.write32(uncached_code + 8U,
                i_type(0x28U, 1U, 2U, 0U)) != MemoryAccess::success ||
            byte_store_bus.write32(uncached_code + 12U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        byte_store_cpu.set_pc(code);
        byte_store_cpu.set_next_pc(code + 4U);
        byte_store_cpu.write_gpr(1U, sio1_data);
        byte_store_cpu.write_gpr(2U, 0x5AU);
        if (step_instruction(byte_store_cpu, byte_store_bus) != StepResult::executed ||
            step_instruction(byte_store_cpu, byte_store_bus) != StepResult::executed)
            return fail(__LINE__);
        if (byte_store_bus.write32(DmaController::dpcr_address, 0U) !=
                MemoryAccess::success ||
            byte_store_bus.write32(otc_madr, 0x00007500U) != MemoryAccess::success ||
            byte_store_bus.write32(otc_bcr, 2U) != MemoryAccess::success ||
            byte_store_bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            byte_store_bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success || byte_store_bus.cpu_bus_available())
            return fail(__LINE__);
        byte_store_cpu.set_pc(code + 8U);
        byte_store_cpu.set_next_pc(code + 12U);
        if (step_instruction(byte_store_cpu, byte_store_bus) != StepResult::executed ||
            !byte_store_bus.cpu_bus_available())
            return fail(__LINE__);
        if (byte_store_bus.read32(sio1_status, status) != MemoryAccess::success ||
            (status & 0x5U) != 0U)
            return fail(__LINE__);
    }

    // SWL/SWR on I_MASK drive the complete shifted source word onto the
    // internal bus; they are not byte-enable read/modify/write operations.
    {
        constexpr std::uint32_t code = 0xA00B3000U;
        constexpr std::uint32_t mask = InterruptController::mask_address;
        constexpr std::uint32_t source = 0xAABBCCDDU;
        constexpr std::uint32_t swl_expected[4] = {
            0x0AAU, 0x2BBU, 0x3CCU, 0x4DDU
        };
        constexpr std::uint32_t swr_expected[4] = {
            0x4DDU, 0x500U, 0x000U, 0x000U
        };
        auto partial_store_bus_storage = std::make_unique<PsxBus>();
        PsxBus& partial_store_bus = *partial_store_bus_storage;
        CpuState partial_store_cpu{};
        for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
            if (partial_store_bus.write32(code + offset * 4U,
                    i_type(0x2AU, 1U, 2U, static_cast<std::uint16_t>(offset))) !=
                    MemoryAccess::success ||
                partial_store_bus.write32(code + 16U + offset * 4U,
                    i_type(0x2EU, 1U, 2U, static_cast<std::uint16_t>(offset))) !=
                    MemoryAccess::success)
                return fail(__LINE__);
        }
        partial_store_cpu.set_pc(code);
        partial_store_cpu.set_next_pc(code + 4U);
        partial_store_cpu.write_gpr(1U, mask);
        partial_store_cpu.write_gpr(2U, source);
        std::uint32_t actual_mask = 0U;
        for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
            if (step_instruction(partial_store_cpu, partial_store_bus) !=
                    StepResult::executed ||
                partial_store_bus.read32(mask, actual_mask) != MemoryAccess::success ||
                actual_mask != swl_expected[offset])
                return fail(__LINE__);
        }
        for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
            if (step_instruction(partial_store_cpu, partial_store_bus) !=
                    StepResult::executed ||
                partial_store_bus.read32(mask, actual_mask) != MemoryAccess::success ||
                actual_mask != swr_expected[offset])
                return fail(__LINE__);
        }
    }

    // The four-entry CPU W-buffer delays ordinary RAM stores, preserves
    // byte lanes in FIFO order, and drains dependent reads before forwarding.
    constexpr std::uint32_t wbuf_code = 0x80030000U;
    constexpr std::uint32_t wbuf_code_uncached = 0xA0030000U;
    constexpr std::uint32_t wbuf_data = 0x00001000U;
    auto wbuf_bus_storage = std::make_unique<PsxBus>();
    PsxBus& wbuf_bus = *wbuf_bus_storage;
    CpuState wbuf_cpu{};
    if (wbuf_bus.write32(wbuf_data, 0xAABBCCDDU) != MemoryAccess::success ||
        wbuf_bus.write32(wbuf_code_uncached, i_type(0x28U, 1U, 2U, 1U)) !=
            MemoryAccess::success || // SB [base+1], r2
        wbuf_bus.write32(wbuf_code_uncached + 4U, i_type(0x29U, 1U, 3U, 2U)) !=
            MemoryAccess::success || // SH [base+2], r3
        wbuf_bus.write32(wbuf_code_uncached + 8U, i_type(0x28U, 1U, 8U, 3U)) !=
            MemoryAccess::success || // SB [base+3], overlaps SH lane 3
        wbuf_bus.write32(wbuf_code_uncached + 12U,
            i_type(0x23U, 1U, 4U, 0U)) != MemoryAccess::success || // LW r4, [base]
        wbuf_bus.write32(wbuf_code_uncached + 16U, 0U) != MemoryAccess::success ||
        wbuf_bus.write32(wbuf_code_uncached + 20U, i_type(0x2BU, 1U, 5U, 0U)) !=
            MemoryAccess::success || // SW [base], r5
        wbuf_bus.write32(wbuf_code_uncached + 24U,
            i_type(0x23U, 7U, 6U, 0U)) != MemoryAccess::success ||
        wbuf_bus.write32(wbuf_code_uncached + 28U,
            i_type(0x2BU, 1U, 2U, 4U)) != MemoryAccess::success ||
        wbuf_bus.write32(wbuf_code_uncached + 32U,
            i_type(0x2BU, 7U, 5U, 4U)) != MemoryAccess::success ||
        wbuf_bus.write32(wbuf_data + 4U, 0x55667788U) != MemoryAccess::success)
        return fail(__LINE__);
    wbuf_cpu.set_pc(wbuf_code);
    wbuf_cpu.set_next_pc(wbuf_code + 4U);
    wbuf_cpu.write_gpr(1U, wbuf_data);
    wbuf_cpu.write_gpr(2U, 0x11U);
    wbuf_cpu.write_gpr(3U, 0x2233U);
    wbuf_cpu.write_gpr(5U, 0xDEADBEEFU);
    wbuf_cpu.write_gpr(7U, 0xA0001000U); // KSEG1 alias forces a full drain
    wbuf_cpu.write_gpr(8U, 0x44U);
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.write_queue().size() != 1U ||
        step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.write_queue().size() != 2U ||
        step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.write_queue().size() != 3U)
        return fail(__LINE__);

    // The final SB overlaps lane 3 from the preceding SH and must win by FIFO order.
    auto partial_store_queue = wbuf_cpu.write_queue();
    CpuWriteQueueEntry byte_store_entry{};
    CpuWriteQueueEntry halfword_store_entry{};
    CpuWriteQueueEntry overlapping_byte_entry{};
    if (!partial_store_queue.pop(byte_store_entry) ||
        !partial_store_queue.pop(halfword_store_entry) ||
        !partial_store_queue.pop(overlapping_byte_entry) ||
        !partial_store_queue.empty() ||
        byte_store_entry.address != wbuf_data ||
        byte_store_entry.value != 0x00001100U ||
        byte_store_entry.byte_enable != 0x02U ||
        halfword_store_entry.address != wbuf_data ||
        halfword_store_entry.value != 0x22330000U ||
        halfword_store_entry.byte_enable != 0x0CU ||
        overlapping_byte_entry.address != wbuf_data ||
        overlapping_byte_entry.value != 0x44000000U ||
        overlapping_byte_entry.byte_enable != 0x08U)
        return fail(__LINE__);

    if (wbuf_bus.read32(wbuf_data, dma_status) != MemoryAccess::success ||
        dma_status != 0xAABBCCDDU) return fail(__LINE__); // Stores are still buffered.
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        !wbuf_cpu.write_queue().empty() || !wbuf_cpu.has_pending_load() ||
        wbuf_cpu.read_gpr(4U) != 0U)
        return fail(__LINE__);
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.read_gpr(4U) != 0x443311DDU)
        return fail(__LINE__);
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.write_queue().size() != 1U)
        return fail(__LINE__);
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        !wbuf_cpu.write_queue().empty() || !wbuf_cpu.has_pending_load() ||
        wbuf_cpu.read_gpr(6U) != 0U)
        return fail(__LINE__);
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed ||
        wbuf_cpu.read_gpr(6U) != 0xDEADBEEFU)
        return fail(__LINE__);
    // The preceding ordinary store queues one word; this KSEG1 store
    // drains it before performing its own uncached write.
    if (step_instruction(wbuf_cpu, wbuf_bus) != StepResult::executed)
        return fail(__LINE__);
    if (!wbuf_cpu.write_queue().empty()) return fail(__LINE__);
    if (wbuf_bus.read32(wbuf_data + 4U, dma_status) != MemoryAccess::success)
        return fail(__LINE__);
    if (dma_status != 0xDEADBEEFU) return fail(__LINE__);


    // Regression boundary: unrelated cached instruction execution does not
    // currently trigger autonomous W-buffer retirement. This test records
    // the implementation limitation; it is not a claim about hardware timing.
    {
        constexpr std::uint32_t idle_code = 0x800E0000U;
        constexpr std::uint32_t idle_code_uncached = 0xA00E0000U;
        constexpr std::uint32_t idle_data = 0x00004000U;
        auto idle_bus_storage = std::make_unique<PsxBus>();
        PsxBus& idle_bus = *idle_bus_storage;
        CpuState idle_cpu{};
        if (idle_bus.write32(idle_data, 0x11223344U) != MemoryAccess::success ||
            idle_bus.write32(idle_code_uncached,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success)
            return fail(__LINE__);
        for (std::uint32_t i = 1U; i <= 8U; ++i) {
            if (idle_bus.write32(idle_code_uncached + i * 4U, 0U) !=
                MemoryAccess::success) return fail(__LINE__);
        }
        idle_cpu.set_pc(idle_code);
        idle_cpu.set_next_pc(idle_code + 4U);
        idle_cpu.write_gpr(1U, idle_data);
        idle_cpu.write_gpr(2U, 0xCAFEBABEU);
        if (step_instruction(idle_cpu, idle_bus) != StepResult::executed ||
            idle_cpu.write_queue().size() != 1U)
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 8U; ++i) {
            if (step_instruction(idle_cpu, idle_bus) != StepResult::executed ||
                idle_cpu.write_queue().size() != 1U)
                return fail(__LINE__);
        }
        std::uint32_t visible = 0U;
        if (idle_bus.read32(idle_data, visible) != MemoryAccess::success ||
            visible != 0x11223344U)
            return fail(__LINE__);
    }

    // A different word in the same 64-byte region must retire the store.
    // The read uses another 2 MiB RAM mirror to exercise canonicalization too.
    constexpr std::uint32_t region_code = 0x80040000U;
    constexpr std::uint32_t region_code_uncached = 0xA0040000U;
    constexpr std::uint32_t region_data = 0x00001000U;
    auto region_bus_storage = std::make_unique<PsxBus>();
    PsxBus& region_bus = *region_bus_storage;
    CpuState region_cpu{};
    if (region_bus.write32(region_data, 0x11111111U) != MemoryAccess::success ||
        region_bus.write32(region_data + 4U, 0x22222222U) != MemoryAccess::success ||
        region_bus.write32(region_code_uncached,
            i_type(0x2BU, 1U, 2U, 4U)) != MemoryAccess::success ||
        region_bus.write32(region_code_uncached + 4U,
            i_type(0x23U, 4U, 3U, 0U)) != MemoryAccess::success ||
        region_bus.write32(region_code_uncached + 8U, 0U) != MemoryAccess::success)
        return fail(__LINE__);
    region_cpu.set_pc(region_code);
    region_cpu.set_next_pc(region_code + 4U);
    region_cpu.write_gpr(1U, region_data);
    region_cpu.write_gpr(2U, 0xCAFEBABEU);
    region_cpu.write_gpr(4U, 0x00401000U);
    if (step_instruction(region_cpu, region_bus) != StepResult::executed ||
        region_cpu.write_queue().size() != 1U ||
        step_instruction(region_cpu, region_bus) != StepResult::executed ||
        !region_cpu.write_queue().empty() || !region_cpu.has_pending_load() ||
        region_cpu.read_gpr(3U) != 0U ||
        step_instruction(region_cpu, region_bus) != StepResult::executed ||
        region_cpu.read_gpr(3U) != 0x11111111U)
        return fail(__LINE__);
    std::uint32_t region_committed = 0U;
    if (region_bus.read32(region_data + 4U, region_committed) != MemoryAccess::success ||
        region_committed != 0xCAFEBABEU)
        return fail(__LINE__);

    // A read in a different 64-byte region must pass through without draining
    // an unrelated pending store.
    {
        constexpr std::uint32_t pass_code = 0x800F0000U;
        constexpr std::uint32_t pass_code_uncached = 0xA00F0000U;
        constexpr std::uint32_t pass_data = 0x00007000U;
        constexpr std::uint32_t pass_far_data = 0x00007040U;
        auto pass_bus_storage = std::make_unique<PsxBus>();
        PsxBus& pass_bus = *pass_bus_storage;
        CpuState pass_cpu{};
        if (pass_bus.write32(pass_data, 0x11112222U) != MemoryAccess::success ||
            pass_bus.write32(pass_far_data, 0x33334444U) != MemoryAccess::success ||
            pass_bus.write32(pass_code_uncached,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
            pass_bus.write32(pass_code_uncached + 4U,
                i_type(0x23U, 4U, 3U, 0U)) != MemoryAccess::success ||
            pass_bus.write32(pass_code_uncached + 8U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        pass_cpu.set_pc(pass_code);
        pass_cpu.set_next_pc(pass_code + 4U);
        pass_cpu.write_gpr(1U, pass_data);
        pass_cpu.write_gpr(2U, 0xA1B2C3D4U);
        pass_cpu.write_gpr(4U, pass_far_data);
        if (step_instruction(pass_cpu, pass_bus) != StepResult::executed ||
            pass_cpu.write_queue().size() != 1U ||
            step_instruction(pass_cpu, pass_bus) != StepResult::executed ||
            pass_cpu.write_queue().size() != 1U || !pass_cpu.has_pending_load() ||
            step_instruction(pass_cpu, pass_bus) != StepResult::executed ||
            pass_cpu.read_gpr(3U) != 0x33334444U ||
            pass_cpu.write_queue().size() != 1U)
            return fail(__LINE__);
        std::uint32_t still_buffered = 0U;
        if (pass_bus.read32(pass_data, still_buffered) != MemoryAccess::success ||
            still_buffered != 0x11112222U)
            return fail(__LINE__);
    }

    // A later conflicting store retires all older FIFO entries, including an
    // unrelated-region store interleaved between the two conflicts.
    {
        constexpr std::uint32_t multi_code = 0x80080000U;
        constexpr std::uint32_t multi_code_uncached = 0xA0080000U;
        constexpr std::uint32_t multi_a = 0x00008000U;
        constexpr std::uint32_t multi_b = 0x00009000U;
        auto multi_bus_storage = std::make_unique<PsxBus>();
        PsxBus& multi_bus = *multi_bus_storage;
        CpuState multi_cpu{};
        if (multi_bus.write32(multi_a, 0x11111111U) != MemoryAccess::success ||
            multi_bus.write32(multi_b, 0x22222222U) != MemoryAccess::success ||
            multi_bus.write32(multi_code_uncached,
                i_type(0x2BU, 1U, 2U, 4U)) != MemoryAccess::success ||
            multi_bus.write32(multi_code_uncached + 4U,
                i_type(0x2BU, 4U, 3U, 0U)) != MemoryAccess::success ||
            multi_bus.write32(multi_code_uncached + 8U,
                i_type(0x2BU, 1U, 5U, 8U)) != MemoryAccess::success ||
            multi_bus.write32(multi_code_uncached + 12U,
                i_type(0x23U, 1U, 6U, 0U)) != MemoryAccess::success ||
            multi_bus.write32(multi_code_uncached + 16U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        multi_cpu.set_pc(multi_code);
        multi_cpu.set_next_pc(multi_code + 4U);
        multi_cpu.write_gpr(1U, multi_a);
        multi_cpu.write_gpr(2U, 0xAAAAAAAAU);
        multi_cpu.write_gpr(3U, 0xBBBBBBBBU);
        multi_cpu.write_gpr(4U, multi_b);
        multi_cpu.write_gpr(5U, 0xCCCCCCCCU);
        if (step_instruction(multi_cpu, multi_bus) != StepResult::executed ||
            multi_cpu.write_queue().size() != 1U ||
            step_instruction(multi_cpu, multi_bus) != StepResult::executed ||
            multi_cpu.write_queue().size() != 2U ||
            step_instruction(multi_cpu, multi_bus) != StepResult::executed ||
            multi_cpu.write_queue().size() != 3U ||
            step_instruction(multi_cpu, multi_bus) != StepResult::executed ||
            !multi_cpu.write_queue().empty() || !multi_cpu.has_pending_load() ||
            step_instruction(multi_cpu, multi_bus) != StepResult::executed ||
            multi_cpu.read_gpr(6U) != 0x11111111U)
            return fail(__LINE__);
        std::uint32_t interleaved_committed = 0U;
        if (multi_bus.read32(multi_b, interleaved_committed) != MemoryAccess::success ||
            interleaved_committed != 0xBBBBBBBBU)
            return fail(__LINE__);
    }

    // LWL/LWR are exercised through the timed PSX bus for every byte lane.
    // The destination register must retain its old value until the following
    // instruction retires the deferred load.
    {
        constexpr std::uint32_t merge_code = 0x800E0000U;
        constexpr std::uint32_t merge_code_uncached = 0xA00E0000U;
        constexpr std::uint32_t merge_data = 0x00002000U;
        constexpr std::uint32_t initial_rt = 0xA1B2C3D4U;
        constexpr std::uint32_t memory_word = 0x11223344U;
        constexpr std::array<std::uint32_t, 4U> lwl_expected{
            0x44B2C3D4U, 0x3344C3D4U, 0x223344D4U, 0x11223344U};
        constexpr std::array<std::uint32_t, 4U> lwr_expected{
            0x11223344U, 0xA1112233U, 0xA1B21122U, 0xA1B2C311U};
        auto merge_bus_storage = std::make_unique<PsxBus>();
        PsxBus& merge_bus = *merge_bus_storage;
        if (merge_bus.write32(merge_data, memory_word) != MemoryAccess::success)
            return fail(__LINE__);

        for (std::uint32_t operation = 0U; operation < 2U; ++operation) {
            const auto opcode = operation == 0U ? 0x22U : 0x26U;
            const auto& expected = operation == 0U ? lwl_expected : lwr_expected;
            for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
                const auto slot = operation * 4U + offset;
                const auto instruction_address = merge_code + slot * 8U;
                if (merge_bus.write32(merge_code_uncached + slot * 8U,
                        i_type(opcode, 1U, 2U,
                            static_cast<std::uint16_t>(offset))) != MemoryAccess::success ||
                    merge_bus.write32(merge_code_uncached + slot * 8U + 4U, 0U) !=
                        MemoryAccess::success)
                    return fail(__LINE__);

                CpuState merge_cpu{};
                merge_cpu.set_pc(instruction_address);
                merge_cpu.set_next_pc(instruction_address + 4U);
                merge_cpu.write_gpr(1U, merge_data);
                merge_cpu.write_gpr(2U, initial_rt);
                if (step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                    !merge_cpu.has_pending_load() ||
                    merge_cpu.pending_load_register() != 2U ||
                    merge_cpu.pending_load_value() != expected[offset] ||
                    merge_cpu.read_gpr(2U) != initial_rt ||
                    step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                    merge_cpu.has_pending_load() ||
                    merge_cpu.read_gpr(2U) != expected[offset])
                    return fail(__LINE__);
            }
        }
    }

    // Consecutive LWL/LWR instructions must merge through the delayed-load
    // pipeline, including the byte that is still pending from the first load.
    {
        constexpr std::uint32_t merge_code = 0x800F0000U;
        constexpr std::uint32_t merge_code_uncached = 0xA00F0000U;
        constexpr std::uint32_t merge_data = 0x00002000U;
        constexpr std::uint32_t first_word = 0x11223344U;
        constexpr std::uint32_t second_word = 0x55667788U;
        constexpr std::array<std::uint32_t, 3U> expected{
            0x88112233U, 0x77881122U, 0x66778811U};
        auto merge_bus_storage = std::make_unique<PsxBus>();
        PsxBus& merge_bus = *merge_bus_storage;
        if (merge_bus.write32(merge_data, first_word) != MemoryAccess::success ||
            merge_bus.write32(merge_data + 4U, second_word) != MemoryAccess::success)
            return fail(__LINE__);

        for (std::uint32_t offset = 1U; offset < 4U; ++offset) {
            const auto slot = offset - 1U;
            const auto instruction_address = merge_code + slot * 12U;
            const auto first_load = i_type(0x22U, 1U, 2U,
                static_cast<std::uint16_t>(offset + 3U));
            const auto second_load = i_type(0x26U, 1U, 2U,
                static_cast<std::uint16_t>(offset));
            if (merge_bus.write32(merge_code_uncached + slot * 12U, first_load) !=
                    MemoryAccess::success ||
                merge_bus.write32(merge_code_uncached + slot * 12U + 4U, second_load) !=
                    MemoryAccess::success ||
                merge_bus.write32(merge_code_uncached + slot * 12U + 8U, 0U) !=
                    MemoryAccess::success)
                return fail(__LINE__);

            CpuState merge_cpu{};
            merge_cpu.set_pc(instruction_address);
            merge_cpu.set_next_pc(instruction_address + 4U);
            merge_cpu.write_gpr(1U, merge_data);
            merge_cpu.write_gpr(2U, 0xA1B2C3D4U);
            if (step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                !merge_cpu.has_pending_load() ||
                merge_cpu.pending_load_register() != 2U ||
                step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                !merge_cpu.has_pending_load() ||
                merge_cpu.pending_load_register() != 2U ||
                step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                merge_cpu.has_pending_load() ||
                merge_cpu.read_gpr(2U) != expected[slot])
                return fail(__LINE__);
        }
    }

    // The reverse LWR/LWL ordering must produce the same unaligned word.
    {
        constexpr std::uint32_t merge_code = 0x80100000U;
        constexpr std::uint32_t merge_code_uncached = 0xA0100000U;
        constexpr std::uint32_t merge_data = 0x00002000U;
        constexpr std::uint32_t first_word = 0x11223344U;
        constexpr std::uint32_t second_word = 0x55667788U;
        constexpr std::array<std::uint32_t, 3U> expected{
            0x88112233U, 0x77881122U, 0x66778811U};
        auto merge_bus_storage = std::make_unique<PsxBus>();
        PsxBus& merge_bus = *merge_bus_storage;
        if (merge_bus.write32(merge_data, first_word) != MemoryAccess::success ||
            merge_bus.write32(merge_data + 4U, second_word) != MemoryAccess::success)
            return fail(__LINE__);

        for (std::uint32_t offset = 1U; offset < 4U; ++offset) {
            const auto slot = offset - 1U;
            const auto instruction_address = merge_code + slot * 12U;
            const auto first_load = i_type(0x26U, 1U, 2U,
                static_cast<std::uint16_t>(offset));
            const auto second_load = i_type(0x22U, 1U, 2U,
                static_cast<std::uint16_t>(offset + 3U));
            if (merge_bus.write32(merge_code_uncached + slot * 12U, first_load) !=
                    MemoryAccess::success ||
                merge_bus.write32(merge_code_uncached + slot * 12U + 4U, second_load) !=
                    MemoryAccess::success ||
                merge_bus.write32(merge_code_uncached + slot * 12U + 8U, 0U) !=
                    MemoryAccess::success)
                return fail(__LINE__);

            CpuState merge_cpu{};
            merge_cpu.set_pc(instruction_address);
            merge_cpu.set_next_pc(instruction_address + 4U);
            merge_cpu.write_gpr(1U, merge_data);
            merge_cpu.write_gpr(2U, 0xA1B2C3D4U);
            if (step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                !merge_cpu.has_pending_load() ||
                merge_cpu.pending_load_register() != 2U ||
                step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                !merge_cpu.has_pending_load() ||
                merge_cpu.pending_load_register() != 2U ||
                step_until_complete(merge_cpu, merge_bus) != StepResult::executed ||
                merge_cpu.has_pending_load() ||
                merge_cpu.read_gpr(2U) != expected[slot])
                return fail(__LINE__);
        }
    }

    // SWL/SWR use their individual byte-enable masks on the timed CPU bus.
    constexpr std::uint32_t partial_code = 0x80050000U;
    constexpr std::uint32_t partial_code_uncached = 0xA0050000U;
    constexpr std::uint32_t partial_data = 0x00002000U;
    auto partial_bus_storage = std::make_unique<PsxBus>();
    PsxBus& partial_bus = *partial_bus_storage;
    CpuState partial_cpu{};
    if (partial_bus.write32(partial_data, 0x11223344U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
        if (partial_bus.write32(partial_code_uncached + offset * 4U,
                i_type(0x2AU, 1U, 2U, static_cast<std::uint16_t>(offset))) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (partial_bus.write32(partial_code_uncached + 16U,
            i_type(0x23U, 1U, 3U, 0U)) != MemoryAccess::success ||
        partial_bus.write32(partial_code_uncached + 20U, 0U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint32_t offset = 0U; offset < 4U; ++offset) {
        if (partial_bus.write32(partial_code_uncached + 24U + offset * 4U,
                i_type(0x2EU, 1U, 2U, static_cast<std::uint16_t>(offset))) !=
            MemoryAccess::success) return fail(__LINE__);
    }
    if (partial_bus.write32(partial_code_uncached + 40U,
            i_type(0x23U, 1U, 4U, 0U)) != MemoryAccess::success ||
        partial_bus.write32(partial_code_uncached + 44U, 0U) != MemoryAccess::success)
        return fail(__LINE__);
    partial_cpu.set_pc(partial_code);
    partial_cpu.set_next_pc(partial_code + 4U);
    partial_cpu.write_gpr(1U, partial_data);
    partial_cpu.write_gpr(2U, 0xAABBCCDDU);
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        if (step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
            partial_cpu.write_queue().size() != i + 1U) return fail(__LINE__);
    }
    if (step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
        !partial_cpu.write_queue().empty() || !partial_cpu.has_pending_load() ||
        step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
        partial_cpu.read_gpr(3U) != 0xAABBCCDDU)
        return fail(__LINE__);
    if (partial_bus.write32(partial_data, 0x11223344U) != MemoryAccess::success)
        return fail(__LINE__);
    partial_cpu.set_pc(partial_code + 24U);
    partial_cpu.set_next_pc(partial_code + 28U);
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        if (step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
            partial_cpu.write_queue().size() != i + 1U) return fail(__LINE__);
    }
    if (step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
        !partial_cpu.write_queue().empty() || !partial_cpu.has_pending_load() ||
        step_instruction(partial_cpu, partial_bus) != StepResult::executed ||
        partial_cpu.read_gpr(4U) != 0xDDDDDDDDU)
        return fail(__LINE__);


    // A CPU-issued DMA6 CHCR write must retire older CPU stores before OTC
    // starts writing the same RAM word.
    constexpr std::uint32_t ordering_code = 0x80060000U;
    constexpr std::uint32_t ordering_code_uncached = 0xA0060000U;
    constexpr std::uint32_t ordering_destination = 0x00003000U;
    constexpr std::uint32_t otc_chcr = 0x1F8010E8U;
    auto ordering_bus_storage = std::make_unique<PsxBus>();
    PsxBus& ordering_bus = *ordering_bus_storage;
    CpuState ordering_cpu{};
    std::uint32_t ordering_value = 0U;
    if (ordering_bus.write32(ordering_destination, 0x12345678U) !=
            MemoryAccess::success ||
        ordering_bus.write32(0x1F8010E0U, ordering_destination) !=
            MemoryAccess::success ||
        ordering_bus.write32(0x1F8010E4U, 1U) != MemoryAccess::success ||
        ordering_bus.write32(0x1F8010F0U, 0x08000000U) !=
            MemoryAccess::success ||
        ordering_bus.write32(ordering_code_uncached,
            i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
        ordering_bus.write32(ordering_code_uncached + 4U,
            i_type(0x2BU, 4U, 3U, 0U)) != MemoryAccess::success ||
        ordering_bus.write32(ordering_code_uncached + 8U,
            i_type(0x23U, 5U, 6U, 0U)) != MemoryAccess::success ||
        ordering_bus.write32(ordering_code_uncached + 12U, 0U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    ordering_cpu.set_pc(ordering_code);
    ordering_cpu.set_next_pc(ordering_code + 4U);
    ordering_cpu.write_gpr(1U, ordering_destination);
    ordering_cpu.write_gpr(2U, 0xDEADBEEFU);
    ordering_cpu.write_gpr(4U, otc_chcr);
    ordering_cpu.write_gpr(3U, 0x11000000U);
    ordering_cpu.write_gpr(5U, 0xA0003000U);
    if (step_instruction(ordering_cpu, ordering_bus) != StepResult::executed ||
        ordering_cpu.write_queue().size() != 1U ||
        step_instruction(ordering_cpu, ordering_bus) != StepResult::executed ||
        !ordering_cpu.write_queue().empty())
        return fail(__LINE__);
    // The CPU-issued CHCR store starts DMA6, whose first bus grant follows
    // the documented three-clock startup window.
    ordering_bus.advance_cpu_cycles(4U);
    if (ordering_bus.read32(ordering_destination, ordering_value) !=
            MemoryAccess::success ||
        ordering_value != 0x00FFFFFFU)
        return fail(__LINE__);
    if (step_instruction(ordering_cpu, ordering_bus) != StepResult::executed ||
        !ordering_cpu.has_pending_load() ||
        step_instruction(ordering_cpu, ordering_bus) != StepResult::executed ||
        ordering_cpu.read_gpr(6U) != 0x00FFFFFFU)
        return fail(__LINE__);


    // Enabling an already-armed OTC channel through DPCR must drain
    // older buffered CPU stores before the DMA can observe main RAM.
    constexpr std::uint32_t dpcr_order_code = 0x80068000U;
    constexpr std::uint32_t dpcr_order_code_uncached = 0xA0068000U;
    constexpr std::uint32_t dpcr_order_destination = 0x00003400U;
    constexpr std::uint32_t dpcr_register = 0x1F8010F0U;
    auto dpcr_order_bus_storage = std::make_unique<PsxBus>();
    PsxBus& dpcr_order_bus = *dpcr_order_bus_storage;
    CpuState dpcr_order_cpu{};
    std::uint32_t dpcr_order_value = 0U;
    if (dpcr_order_bus.write32(dpcr_order_destination, 0x12345678U) !=
            MemoryAccess::success ||
        dpcr_order_bus.write32(0x1F8010E0U, dpcr_order_destination) !=
            MemoryAccess::success ||
        dpcr_order_bus.write32(0x1F8010E4U, 1U) != MemoryAccess::success ||
        dpcr_order_bus.write32(0x1F8010E8U, 0x11000000U) !=
            MemoryAccess::success ||
        dpcr_order_bus.write32(dpcr_order_code_uncached,
            i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
        dpcr_order_bus.write32(dpcr_order_code_uncached + 4U,
            i_type(0x2BU, 4U, 3U, 0U)) != MemoryAccess::success)
        return fail(__LINE__);
    dpcr_order_cpu.set_pc(dpcr_order_code);
    dpcr_order_cpu.set_next_pc(dpcr_order_code + 4U);
    dpcr_order_cpu.write_gpr(1U, dpcr_order_destination);
    dpcr_order_cpu.write_gpr(2U, 0xDEADBEEFU);
    dpcr_order_cpu.write_gpr(3U, 0x08000000U);
    dpcr_order_cpu.write_gpr(4U, dpcr_register);
    if (step_instruction(dpcr_order_cpu, dpcr_order_bus) != StepResult::executed ||
        dpcr_order_cpu.write_queue().size() != 1U ||
        step_instruction(dpcr_order_cpu, dpcr_order_bus) != StepResult::executed ||
        !dpcr_order_cpu.write_queue().empty())
        return fail(__LINE__);
    // Enabling the armed channel starts the same DMA6 startup countdown.
    dpcr_order_bus.advance_cpu_cycles(4U);
    if (dpcr_order_bus.read32(dpcr_order_destination, dpcr_order_value) !=
            MemoryAccess::success ||
        dpcr_order_value != 0x00FFFFFFU)
        return fail(__LINE__);

    // The fifth buffered store retires the oldest entry without losing the
    // remaining FIFO entries; a KSEG1 load then drains the rest.
    constexpr std::uint32_t overflow_code = 0x80070000U;
    constexpr std::uint32_t overflow_code_uncached = 0xA0070000U;
    constexpr std::uint32_t overflow_data = 0x00004000U;
    auto overflow_bus_storage = std::make_unique<PsxBus>();
    PsxBus& overflow_bus = *overflow_bus_storage;
    CpuState overflow_cpu{};
    for (std::uint32_t i = 0U; i < 5U; ++i) {
        if (overflow_bus.write32(overflow_data + i * 4U, 0U) !=
            MemoryAccess::success ||
            overflow_bus.write32(overflow_code_uncached + i * 4U,
                i_type(0x2BU, 1U, static_cast<std::uint32_t>(i + 2U),
                    static_cast<std::uint16_t>(i * 4U))) != MemoryAccess::success)
            return fail(__LINE__);
    }
    if (overflow_bus.write32(overflow_code_uncached + 20U,
            i_type(0x23U, 8U, 7U, 0U)) != MemoryAccess::success ||
        overflow_bus.write32(overflow_code_uncached + 24U, 0U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    overflow_cpu.set_pc(overflow_code);
    overflow_cpu.set_next_pc(overflow_code + 4U);
    overflow_cpu.write_gpr(1U, overflow_data);
    for (std::uint32_t i = 0U; i < 5U; ++i)
        overflow_cpu.write_gpr(static_cast<std::size_t>(i + 2U),
            0x11110000U + i);
    overflow_cpu.write_gpr(8U, 0xA0004004U);
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        if (step_instruction(overflow_cpu, overflow_bus) != StepResult::executed ||
            overflow_cpu.write_queue().size() != i + 1U)
            return fail(__LINE__);
    }
    // Arm Timer 0 only after the queue is full. Its target IRQ must be
    // synchronized into COP0 Cause.IP2 while the fifth store retires the
    // oldest entry, not deferred until an unrelated later instruction.
    constexpr std::uint32_t overflow_timer0 = TimerController::base_address;
    overflow_bus.interrupts().write_mask(TimerController::irq_line_base);
    if (overflow_bus.write16(overflow_timer0 + 4U,
            TimerController::mode_irq_target | TimerController::mode_irq_repeat) !=
            MemoryAccess::success ||
        overflow_bus.write16(overflow_timer0 + 8U, 1U) != MemoryAccess::success)
        return fail(__LINE__);
    if (step_until_complete(overflow_cpu, overflow_bus) != StepResult::executed ||
        overflow_cpu.write_queue().size() != 4U ||
        overflow_bus.read32(overflow_data, ordering_value) != MemoryAccess::success ||
        ordering_value != 0x11110000U ||
        overflow_bus.read32(overflow_data + 4U, ordering_value) != MemoryAccess::success ||
        ordering_value != 0U ||
        (overflow_bus.interrupts().status() & TimerController::irq_line_base) == 0U ||
        !overflow_bus.interrupts().pending() ||
        (overflow_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
        return fail(__LINE__);
    if (step_instruction(overflow_cpu, overflow_bus) != StepResult::executed ||
        !overflow_cpu.write_queue().empty() || !overflow_cpu.has_pending_load() ||
        overflow_bus.read32(overflow_data + 4U, ordering_value) != MemoryAccess::success ||
        ordering_value != 0x11110001U ||
        step_instruction(overflow_cpu, overflow_bus) != StepResult::executed ||
        overflow_cpu.read_gpr(7U) != 0x11110001U)
        return fail(__LINE__);


    // Interrupt entry after instruction fetch must preserve the shared-clock
    // cost of that fetch and keep COP0 Cause.IP2 synchronized. Compare a
    // cached miss against an uncached fetch with the same pending IRQ.
    {
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::uint32_t cached_pc = 0x8000D000U;
        constexpr std::uint32_t uncached_pc = 0xA000D000U;
        constexpr std::uint32_t physical_code = 0xA000D000U;
        constexpr std::uint32_t instruction = 0x2408002AU; // ADDIU r8, r0, 42
        constexpr std::uint32_t irq_line = 1U;
        auto cached_bus = std::make_unique<PsxBus>();
        auto uncached_bus = std::make_unique<PsxBus>();
        CpuState cached_cpu{};
        CpuState uncached_cpu{};
        const auto configure = [&](PsxBus& bus, CpuState& cpu,
                                   std::uint32_t pc) {
            bus.interrupts().request(irq_line);
            bus.interrupts().write_mask(irq_line);
            cpu.write_cop0(cop0_status, 0x00000401U); // IEc + IM2
            cpu.set_pc(pc);
            cpu.set_next_pc(pc + 4U);
            return bus.write32(physical_code, instruction) == MemoryAccess::success;
        };
        if (!configure(*cached_bus, cached_cpu, cached_pc) ||
            !configure(*uncached_bus, uncached_cpu, uncached_pc) ||
            step_instruction(cached_cpu, *cached_bus) != StepResult::exception_taken ||
            step_instruction(uncached_cpu, *uncached_bus) != StepResult::exception_taken)
            return fail(__LINE__);

        std::uint16_t cached_timer = 0U;
        std::uint16_t uncached_timer = 0U;
        constexpr auto stacked_status = 0x00000404U;
        const auto exception_state_matches = [&](const CpuState& cpu,
                                                 std::uint32_t epc) {
            return cpu.pc() == 0x80000080U &&
                cpu.next_pc() == 0x80000084U &&
                cpu.read_cop0(cop0_epc) == epc &&
                (cpu.read_cop0(cop0_cause) & 0x7CU) == 0U &&
                (cpu.read_cop0(cop0_cause) & (1U << 10U)) != 0U &&
                cpu.read_cop0(cop0_status) == stacked_status &&
                cpu.read_gpr(8U) == 0U;
        };
        if (cached_bus->timers().read16(timer0, cached_timer) != MemoryAccess::success ||
            uncached_bus->timers().read16(timer0, uncached_timer) != MemoryAccess::success ||
            cached_timer != InstructionCache::miss_cycles ||
            uncached_timer != 1U ||
            !cached_bus->interrupts().pending() ||
            !uncached_bus->interrupts().pending() ||
            !exception_state_matches(cached_cpu, cached_pc) ||
            !exception_state_matches(uncached_cpu, uncached_pc))
            return fail(__LINE__);
    }

    // Cached instruction-refill latency must reach the shared peripheral
    // clock exactly once. An otherwise-identical KSEG1 fetch is the one-cycle
    // control; the following cached hit must also cost exactly one cycle.
    {
        constexpr std::uint32_t cached_code = 0x8000C000U;
        constexpr std::uint32_t uncached_code = 0xA000C000U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::uint32_t instruction = 0x2408002AU; // ADDIU r8, r0, 42
        // PsxBus contains large device state; keep both instances off the
        // Windows test runner's comparatively small default stack.
        auto cached_bus = std::make_unique<PsxBus>();
        auto uncached_bus = std::make_unique<PsxBus>();
        CpuState cached_cpu{};
        CpuState uncached_cpu{};
        if (cached_bus->write32(uncached_code, instruction) != MemoryAccess::success ||
            cached_bus->write32(uncached_code + 4U, instruction) != MemoryAccess::success ||
            uncached_bus->write32(uncached_code, instruction) != MemoryAccess::success ||
            uncached_bus->write32(uncached_code + 4U, instruction) != MemoryAccess::success ||
            cached_bus->timers().write16(timer0 + 4U, 0U) != MemoryAccess::success ||
            uncached_bus->timers().write16(timer0 + 4U, 0U) != MemoryAccess::success)
            return fail(__LINE__);

        cached_cpu.set_pc(cached_code);
        cached_cpu.set_next_pc(cached_code + 4U);
        uncached_cpu.set_pc(uncached_code);
        uncached_cpu.set_next_pc(uncached_code + 4U);
        if (step_instruction(cached_cpu, *cached_bus) != StepResult::executed ||
            step_instruction(uncached_cpu, *uncached_bus) != StepResult::executed)
            return fail(__LINE__);

        std::uint16_t cached_cycles = 0U;
        std::uint16_t uncached_cycles = 0U;
        if (cached_bus->timers().read16(timer0, cached_cycles) != MemoryAccess::success ||
            uncached_bus->timers().read16(timer0, uncached_cycles) != MemoryAccess::success ||
            cached_cycles != InstructionCache::miss_cycles ||
            uncached_cycles != 1U ||
            cached_cpu.read_gpr(8U) != 42U || uncached_cpu.read_gpr(8U) != 42U)
            return fail(__LINE__);

        if (step_instruction(cached_cpu, *cached_bus) != StepResult::executed ||
            step_instruction(uncached_cpu, *uncached_bus) != StepResult::executed ||
            cached_bus->timers().read16(timer0, cached_cycles) != MemoryAccess::success ||
            uncached_bus->timers().read16(timer0, uncached_cycles) != MemoryAccess::success ||
            cached_cycles != InstructionCache::miss_cycles + 1U ||
            uncached_cycles != 2U)
            return fail(__LINE__);
    }

    // W-buffer retirement must consume exactly one shared clock. Compare
    // two otherwise-identical five-instruction streams: the control stream
    // ends in a NOP, while the measured stream's fifth SW overflows the
    // four-entry queue and retires its oldest word. Timer 0 is an independent
    // observer of elapsed bus clocks; both streams have identical fetch and
    // instruction timing, so their counter delta must differ by exactly one.
    {
        constexpr std::uint32_t timing_code = 0x800D0000U;
        constexpr std::uint32_t timing_code_uncached = 0xA00D0000U;
        constexpr std::uint32_t timing_data = 0x0000B000U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        auto control_bus_storage = std::make_unique<PsxBus>();
        PsxBus& control_bus = *control_bus_storage;
        auto retire_bus_storage = std::make_unique<PsxBus>();
        PsxBus& retire_bus = *retire_bus_storage;
        CpuState control_cpu{};
        CpuState retire_cpu{};
        const auto configure = [&](PsxBus& target, bool fifth_store) {
            for (std::uint32_t i = 0U; i < 4U; ++i) {
                if (target.write32(timing_data + i * 4U, 0xA5A50000U + i) !=
                        MemoryAccess::success ||
                    target.write32(timing_code_uncached + i * 4U,
                        i_type(0x2BU, 1U, i + 2U,
                            static_cast<std::uint16_t>(i * 4U))) !=
                        MemoryAccess::success)
                    return false;
            }
            const auto fifth = fifth_store
                ? i_type(0x2BU, 1U, 6U, 16U) : 0U;
            if (target.write32(timing_code_uncached + 16U, fifth) !=
                    MemoryAccess::success ||
                target.timers().write16(timer0 + 4U, 0U) != MemoryAccess::success)
                return false;
            return true;
        };
        if (!configure(control_bus, false) || !configure(retire_bus, true))
            return fail(__LINE__);
        for (std::uint32_t i = 0U; i < 2U; ++i) {
            control_cpu.write_gpr(i + 2U, 0xC0DE0000U + i);
            retire_cpu.write_gpr(i + 2U, 0xC0DE0000U + i);
        }
        control_cpu.write_gpr(4U, 0xC0DE0002U);
        control_cpu.write_gpr(5U, 0xC0DE0003U);
        retire_cpu.write_gpr(4U, 0xC0DE0002U);
        retire_cpu.write_gpr(5U, 0xC0DE0003U);
        control_cpu.write_gpr(1U, timing_data);
        retire_cpu.write_gpr(1U, timing_data);
        control_cpu.write_gpr(6U, 0xC0DE0004U);
        retire_cpu.write_gpr(6U, 0xC0DE0004U);
        control_cpu.set_pc(timing_code);
        control_cpu.set_next_pc(timing_code + 4U);
        retire_cpu.set_pc(timing_code);
        retire_cpu.set_next_pc(timing_code + 4U);
        for (std::uint32_t i = 0U; i < 5U; ++i) {
            if (step_instruction(control_cpu, control_bus) != StepResult::executed ||
                (i == 4U
                    ? step_until_complete(retire_cpu, retire_bus)
                    : step_instruction(retire_cpu, retire_bus)) != StepResult::executed)
                return fail(__LINE__);
        }
        std::uint16_t control_cycles = 0U;
        std::uint16_t retire_cycles = 0U;
        std::uint32_t control_oldest = 0U;
        std::uint32_t retire_oldest = 0U;
        if (control_bus.timers().read16(timer0, control_cycles) != MemoryAccess::success ||
            retire_bus.timers().read16(timer0, retire_cycles) != MemoryAccess::success ||
            control_cpu.write_queue().size() != 4U ||
            retire_cpu.write_queue().size() != 4U ||
            control_bus.read32(timing_data, control_oldest) != MemoryAccess::success ||
            retire_bus.read32(timing_data, retire_oldest) != MemoryAccess::success ||
            control_oldest != 0xA5A50000U ||
            retire_oldest != 0xC0DE0000U ||
            static_cast<std::uint16_t>(retire_cycles - control_cycles) != 1U) {
            std::fprintf(stderr,
                "W-buffer timing control=%u retire=%u delta=%u queues=%zu/%zu oldest=%08X/%08X\\n",
                control_cycles, retire_cycles,
                static_cast<std::uint16_t>(retire_cycles - control_cycles),
                control_cpu.write_queue().size(), retire_cpu.write_queue().size(),
                control_oldest, retire_oldest);
            return fail(__LINE__);
        }

        // Inspect copies so the assertions do not mutate the live CPU queues.
        // The control queue retains all four stores; the retirement path must
        // contain stores two through five in their original FIFO order.
        auto control_queue = control_cpu.write_queue();
        auto retire_queue = retire_cpu.write_queue();
        for (std::uint32_t i = 0U; i < 4U; ++i) {
            CpuWriteQueueEntry control_entry{};
            CpuWriteQueueEntry retire_entry{};
            const auto control_address = timing_data + i * 4U;
            const auto retire_address = timing_data + (i + 1U) * 4U;
            if (!control_queue.pop(control_entry) || !retire_queue.pop(retire_entry) ||
                control_entry.address != control_address ||
                control_entry.value != 0xC0DE0000U + i ||
                control_entry.byte_enable != 0x0FU ||
                retire_entry.address != retire_address ||
                retire_entry.value != 0xC0DE0001U + i ||
                retire_entry.byte_enable != 0x0FU)
                return fail(__LINE__);
        }
        if (!control_queue.empty() || !retire_queue.empty())
            return fail(__LINE__);
    }

    // During an active DMA4 SPU transfer, the CPU may continue filling its
    // four-entry W-buffer. A fifth store must wait for DMA to release the
    // main bus before retiring the oldest entry.
    constexpr std::uint32_t dma_wbuf_code = 0x80080000U;
    constexpr std::uint32_t dma_wbuf_code_uncached = 0xA0080000U;
    constexpr std::uint32_t dma_wbuf_data = 0x00009000U;
    constexpr std::uint32_t dma_wbuf_source = 0x0000A000U;
    constexpr std::uint32_t dma4_wbuf_madr = 0x1F8010C0U; // DMA4 SPU
    constexpr std::uint32_t dma4_wbuf_bcr = 0x1F8010C4U;
    constexpr std::uint32_t dma4_wbuf_chcr = 0x1F8010C8U;
    auto dma_wbuf_bus_storage = std::make_unique<PsxBus>();
    PsxBus& dma_wbuf_bus = *dma_wbuf_bus_storage;
    CpuState dma_wbuf_cpu{};
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (dma_wbuf_bus.write32(dma_wbuf_source + i * 4U, 0x01020304U + i) !=
            MemoryAccess::success)
            return fail(__LINE__);
    }
    for (std::uint32_t i = 0U; i < 5U; ++i) {
        if (dma_wbuf_bus.write32(dma_wbuf_data + i * 4U, 0U) !=
                MemoryAccess::success ||
            dma_wbuf_bus.write32(dma_wbuf_code_uncached + i * 4U,
                i_type(0x2BU, 1U, static_cast<std::uint32_t>(2U + i),
                    static_cast<std::uint16_t>(i * 4U))) != MemoryAccess::success)
            return fail(__LINE__);
        dma_wbuf_cpu.write_gpr(static_cast<std::size_t>(2U + i),
            0xCAFE0000U + i);
    }
    if (dma_wbuf_bus.write32(dma_wbuf_code_uncached + 20U,
            i_type(0x23U, 9U, 10U, 16U)) != MemoryAccess::success ||
        dma_wbuf_bus.write32(dma_wbuf_code_uncached + 24U, 0U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    dma_wbuf_cpu.write_gpr(1U, dma_wbuf_data);
    dma_wbuf_cpu.write_gpr(9U, 0xA0009000U);
    dma_wbuf_cpu.set_pc(dma_wbuf_code);
    dma_wbuf_cpu.set_next_pc(dma_wbuf_code + 4U);
    // Warm both instruction-cache lines, then empty the queue before DMA4.
    for (std::uint32_t i = 0U; i < 6U; ++i) {
        if (step_until_complete(dma_wbuf_cpu, dma_wbuf_bus) != StepResult::executed)
            return fail(__LINE__);
    }
    if (!dma_wbuf_cpu.write_queue().empty()) return fail(__LINE__);
    dma_wbuf_cpu.set_pc(dma_wbuf_code);
    dma_wbuf_cpu.set_next_pc(dma_wbuf_code + 4U);
    if (dma_wbuf_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
        dma_wbuf_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
        dma_wbuf_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
        dma_wbuf_bus.write32(0x1F8010F0U, 1U << 19U) != MemoryAccess::success ||
        dma_wbuf_bus.write32(dma4_wbuf_madr, dma_wbuf_source) != MemoryAccess::success ||
        dma_wbuf_bus.write32(dma4_wbuf_bcr, 0x00020001U) != MemoryAccess::success ||
        dma_wbuf_bus.write32(dma4_wbuf_chcr, 0x01000201U) != MemoryAccess::success)
        return fail(__LINE__);
    dma_wbuf_bus.advance_cpu_cycles(1U);
    if (!dma_wbuf_bus.dma_bus_owned()) return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        if (step_instruction(dma_wbuf_cpu, dma_wbuf_bus) != StepResult::executed ||
            dma_wbuf_cpu.write_queue().size() != i + 1U ||
            !dma_wbuf_bus.dma_bus_owned())
            return fail(__LINE__);
    }
    auto dma_full_queue = dma_wbuf_cpu.write_queue();
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        CpuWriteQueueEntry entry{};
        if (!dma_full_queue.pop(entry) ||
            entry.address != dma_wbuf_data + i * 4U ||
            entry.value != 0xCAFE0000U + i ||
            entry.byte_enable != 0x0FU)
            return fail(__LINE__);
    }
    if (!dma_full_queue.empty()) return fail(__LINE__);

    // The fifth store fills no free slot: it waits until DMA4 yields the bus,
    // retires the oldest queued word, then appends the new store.
    if (step_until_complete(dma_wbuf_cpu, dma_wbuf_bus) != StepResult::executed ||
        dma_wbuf_bus.dma_bus_owned() ||
        dma_wbuf_cpu.write_queue().size() != 4U)
        return fail(__LINE__);
    auto dma_retired_queue = dma_wbuf_cpu.write_queue();
    for (std::uint32_t i = 0U; i < 4U; ++i) {
        CpuWriteQueueEntry entry{};
        if (!dma_retired_queue.pop(entry) ||
            entry.address != dma_wbuf_data + (i + 1U) * 4U ||
            entry.value != 0xCAFE0001U + i ||
            entry.byte_enable != 0x0FU)
            return fail(__LINE__);
    }
    if (!dma_retired_queue.empty()) return fail(__LINE__);
    if (step_instruction(dma_wbuf_cpu, dma_wbuf_bus) != StepResult::executed ||
        !dma_wbuf_cpu.write_queue().empty() ||
        step_instruction(dma_wbuf_cpu, dma_wbuf_bus) != StepResult::executed ||
        dma_wbuf_cpu.read_gpr(10U) != 0xCAFE0004U)
        return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 5U; ++i) {
        if (dma_wbuf_bus.read32(dma_wbuf_data + i * 4U, ordering_value) !=
                MemoryAccess::success ||
            ordering_value != 0xCAFE0000U + i)
            return fail(__LINE__);
    }

    // A full W-buffer may retire one entry in GPU DMA2's documented
    // inter-node CPU slot. This complements the SPU inter-block regression:
    // the fifth cached store must use the slot without waiting for the entire
    // linked-list transfer to finish.
    {
        constexpr std::uint32_t code = 0x800C0000U;
        constexpr std::uint32_t code_uncached = 0xA00C0000U;
        constexpr std::uint32_t data = 0x0000F000U;
        constexpr std::uint32_t node_a = 0x00003400U;
        constexpr std::uint32_t node_b = 0x00003500U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base + 0x20U;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 0x24U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 0x28U;
        BusExecutionGpuSink sink{};
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};
        bus.set_gpu_dma_sink(&sink);

        if (bus.write32(code_uncached, i_type(0x2BU, 1U, 2U, 0U)) !=
                MemoryAccess::success ||
            bus.write32(code_uncached + 4U, i_type(0x2BU, 1U, 3U, 4U)) !=
                MemoryAccess::success ||
            bus.write32(code_uncached + 8U, i_type(0x2BU, 1U, 4U, 8U)) !=
                MemoryAccess::success ||
            bus.write32(code_uncached + 12U, i_type(0x2BU, 1U, 5U, 12U)) !=
                MemoryAccess::success ||
            bus.write32(code_uncached + 16U, i_type(0x2BU, 1U, 6U, 16U)) !=
                MemoryAccess::success ||
            bus.write32(code_uncached + 20U, 0U) != MemoryAccess::success ||
            bus.write32(data, 0U) != MemoryAccess::success ||
            bus.write32(data + 4U, 0U) != MemoryAccess::success ||
            bus.write32(data + 8U, 0U) != MemoryAccess::success ||
            bus.write32(data + 12U, 0U) != MemoryAccess::success ||
            bus.write32(data + 16U, 0U) != MemoryAccess::success ||
            bus.write32(node_a, (1U << 24U) | node_b) != MemoryAccess::success ||
            bus.write32(node_a + 4U, 0xA0000001U) != MemoryAccess::success ||
            bus.write32(node_b, (1U << 24U) | 0x00FFFFFFU) !=
                MemoryAccess::success ||
            bus.write32(node_b + 4U, 0xB0000002U) != MemoryAccess::success)
            return fail(__LINE__);

        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);
        cpu.write_gpr(1U, data);
        for (std::uint32_t i = 0U; i < 5U; ++i)
            cpu.write_gpr(static_cast<std::size_t>(2U + i), 0xDADA0000U + i);

        for (std::uint32_t i = 0U; i < 4U; ++i) {
            if (step_until_complete(cpu, bus) != StepResult::executed ||
                cpu.write_queue().size() != static_cast<std::size_t>(i + 1U))
                return fail(__LINE__);
        }
        // Fetch the second code line without executing the fifth store, so
        // its instruction fetch cannot consume the DMA inter-node window.
        cpu.set_pc(code + 20U);
        cpu.set_next_pc(code + 24U);
        if (step_until_complete(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 4U)
            return fail(__LINE__);
        cpu.set_pc(code + 16U);
        cpu.set_next_pc(code + 20U);

        if (bus.write32(DmaController::dpcr_address, 1U << 11U) !=
                MemoryAccess::success ||
            bus.write32(dma_madr, node_a) != MemoryAccess::success ||
            bus.write32(dma_bcr, 0U) != MemoryAccess::success ||
            bus.write32(dma_chcr, 0x01000401U) != MemoryAccess::success)
            return fail(__LINE__);
        bus.advance_cpu_cycles(1U);
        if (!bus.dma_bus_owned()) return fail(__LINE__);

        // The fifth store retires in the one-cycle CPU slot between nodes,
        // before node B's payload is allowed to begin.
        const auto fifth_store_result = step_until_complete(cpu, bus);
        if (fifth_store_result != StepResult::executed ||
            sink.count != 1U || sink.words[0] != 0xA0000001U ||
            !bus.dma_bus_owned() ||
            cpu.write_queue().size() != 4U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 4U) {
            std::fprintf(stderr,
                "WBUF-DMA diag: result=%u sink.count=%zu sink0=%08X dma_owned=%u queue=%zu front=%08X pc=%08X next=%08X\\n",
                static_cast<unsigned>(fifth_store_result), sink.count,
                sink.words[0], static_cast<unsigned>(bus.dma_bus_owned()),
                cpu.write_queue().size(),
                cpu.write_queue().front() == nullptr ? 0U :
                    cpu.write_queue().front()->address,
                cpu.pc(), cpu.next_pc());
            return fail(__LINE__);
        }
        std::uint32_t committed = 0U;
        std::uint32_t still_buffered = 0U;
        if (bus.read32(data, committed) != MemoryAccess::success ||
            committed != 0xDADA0000U ||
            bus.read32(data + 4U, still_buffered) != MemoryAccess::success ||
            still_buffered != 0U)
            return fail(__LINE__);
    }

    // Read-after-write ordering: a cached load drains the W-buffer through
    // the newest queued write to its canonical RAM address. Compare a read of
    // the first queued word (one retirement) with a read of the last word
    // (three FIFO retirements), including the exact Timer 0 clock delta.
    {
        constexpr std::uint32_t ordering_code = 0x800E0000U;
        constexpr std::uint32_t ordering_code_uncached = 0xA00E0000U;
        constexpr std::uint32_t ordering_data = 0x0000D000U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            timer0, timer0 + TimerController::timer_stride,
            timer0 + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        auto first_bus = std::make_unique<PsxBus>();
        auto last_bus = std::make_unique<PsxBus>();
        CpuState first_cpu{};
        CpuState last_cpu{};
        const auto configure = [&](PsxBus& target, bool read_last) {
            for (std::uint32_t i = 0U; i < 3U; ++i) {
                if (target.write32(ordering_data + i * 0x40U, 0U) !=
                        MemoryAccess::success)
                    return false;
            }
            const std::array<std::uint32_t, 5U> program{{
                i_type(0x2BU, 1U, 2U, 0U),
                i_type(0x2BU, 1U, 3U, 0x40U),
                i_type(0x2BU, 1U, 4U, 0x80U),
                i_type(0x23U, 1U, 5U, static_cast<std::uint16_t>(read_last ? 0x80U : 0U)),
                0U
            }};
            for (std::size_t i = 0U; i < program.size(); ++i) {
                if (target.write32(ordering_code_uncached +
                        static_cast<std::uint32_t>(i) * 4U, program[i]) !=
                        MemoryAccess::success)
                    return false;
            }
            target.interrupts().write_mask(timer_irq_mask);
            for (const auto base : timer_bases) {
                if (target.write16(base + 4U, timer_irq_mode) != MemoryAccess::success ||
                    target.write16(base + 8U, 1U) != MemoryAccess::success)
                    return false;
            }
            return true;
        };
        if (!configure(*first_bus, false) || !configure(*last_bus, true))
            return fail(__LINE__);
        for (auto* cpu : {&first_cpu, &last_cpu}) {
            cpu->set_pc(ordering_code);
            cpu->set_next_pc(ordering_code + 4U);
            cpu->write_gpr(1U, ordering_data);
            cpu->write_gpr(2U, 0x11112222U);
            cpu->write_gpr(3U, 0x33334444U);
            cpu->write_gpr(4U, 0x55556666U);
        }
        for (std::uint32_t i = 0U; i < 4U; ++i) {
            if (step_instruction(first_cpu, *first_bus) != StepResult::executed ||
                step_instruction(last_cpu, *last_bus) != StepResult::executed)
                return fail(__LINE__);
        }
        if (first_cpu.write_queue().size() != 2U ||
            last_cpu.write_queue().size() != 0U ||
            !first_cpu.has_pending_load() || !last_cpu.has_pending_load() ||
            first_cpu.read_gpr(5U) != 0U || last_cpu.read_gpr(5U) != 0U)
            return fail(__LINE__);
        std::uint32_t first_value = 0U;
        std::uint32_t last_value = 0U;
        if (first_bus->read32(ordering_data, first_value) != MemoryAccess::success ||
            first_value != 0x11112222U ||
            first_bus->read32(ordering_data + 0x40U, first_value) != MemoryAccess::success ||
            first_value != 0U ||
            first_bus->read32(ordering_data + 0x80U, first_value) != MemoryAccess::success ||
            first_value != 0U ||
            last_bus->read32(ordering_data, last_value) != MemoryAccess::success ||
            last_value != 0x11112222U ||
            last_bus->read32(ordering_data + 0x40U, last_value) != MemoryAccess::success ||
            last_value != 0x33334444U ||
            last_bus->read32(ordering_data + 0x80U, last_value) != MemoryAccess::success ||
            last_value != 0x55556666U)
            return fail(__LINE__);
        auto remaining_queue = first_cpu.write_queue();
        CpuWriteQueueEntry first_pending{};
        CpuWriteQueueEntry second_pending{};
        if (!remaining_queue.pop(first_pending) ||
            !remaining_queue.pop(second_pending) ||
            !remaining_queue.empty() ||
            first_pending.address != ordering_data + 0x40U ||
            first_pending.value != 0x33334444U ||
            first_pending.byte_enable != 0x0FU ||
            second_pending.address != ordering_data + 0x80U ||
            second_pending.value != 0x55556666U ||
            second_pending.byte_enable != 0x0FU)
            return fail(__LINE__);
        if (step_instruction(first_cpu, *first_bus) != StepResult::executed ||
            step_instruction(last_cpu, *last_bus) != StepResult::executed ||
            first_cpu.read_gpr(5U) != 0x11112222U ||
            last_cpu.read_gpr(5U) != 0x55556666U ||
            first_cpu.write_queue().size() != 2U ||
            last_cpu.write_queue().size() != 0U)
            return fail(__LINE__);
        for (const auto base : timer_bases) {
            std::uint16_t first_cycles = 0U, last_cycles = 0U;
            std::uint16_t first_mode = 0U, last_mode = 0U;
            if (first_bus->timers().read16(base, first_cycles) != MemoryAccess::success ||
                last_bus->timers().read16(base, last_cycles) != MemoryAccess::success ||
                first_bus->timers().read16(base + 4U, first_mode) != MemoryAccess::success ||
                last_bus->timers().read16(base + 4U, last_mode) != MemoryAccess::success ||
                static_cast<std::uint16_t>(last_cycles - first_cycles) != 2U ||
                first_mode != last_mode)
                return fail(__LINE__);
        }
        if ((first_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (last_bus->interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !first_bus->interrupts().pending() || !last_bus->interrupts().pending() ||
            (first_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
            (last_cpu.read_cop0(cop0_cause) & (1U << 10U)) == 0U)
            return fail(__LINE__);
    }

    // An exception must not discard stores already accepted by the CPU
    // W-buffer. The handler's KSEG1 read drains the retained entry in FIFO order.
    constexpr std::uint32_t exception_queue_code = 0x80090000U;
    constexpr std::uint32_t exception_queue_code_uncached = 0xA0090000U;
    constexpr std::uint32_t exception_queue_data = 0x00006000U;
    constexpr std::uint32_t exception_handler = 0x80000080U;
    constexpr std::uint32_t exception_handler_uncached = 0xA0000080U;
    auto exception_queue_bus_storage = std::make_unique<PsxBus>();
    PsxBus& exception_queue_bus = *exception_queue_bus_storage;
    CpuState exception_queue_cpu{};
    if (exception_queue_bus.write32(exception_queue_data, 0U) !=
            MemoryAccess::success ||
        exception_queue_bus.write32(exception_queue_code_uncached,
            i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
        exception_queue_bus.write32(exception_queue_code_uncached + 4U,
            0x0000000CU) != MemoryAccess::success ||
        exception_queue_bus.write32(exception_handler_uncached,
            i_type(0x23U, 3U, 4U, 0U)) != MemoryAccess::success ||
        exception_queue_bus.write32(exception_handler_uncached + 4U, 0U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    exception_queue_cpu.set_pc(exception_queue_code);
    exception_queue_cpu.set_next_pc(exception_queue_code + 4U);
    exception_queue_cpu.write_gpr(1U, exception_queue_data);
    exception_queue_cpu.write_gpr(2U, 0xCAFEBABEU);
    exception_queue_cpu.write_gpr(3U, 0xA0006000U);
    if (step_instruction(exception_queue_cpu, exception_queue_bus) !=
            StepResult::executed ||
        exception_queue_cpu.write_queue().size() != 1U)
        return fail(__LINE__);
    if (step_instruction(exception_queue_cpu, exception_queue_bus) !=
            StepResult::exception_taken ||
        exception_queue_cpu.pc() != exception_handler ||
        exception_queue_cpu.write_queue().size() != 1U)
        return fail(__LINE__);
    if (step_instruction(exception_queue_cpu, exception_queue_bus) !=
            StepResult::executed ||
        !exception_queue_cpu.write_queue().empty() ||
        !exception_queue_cpu.has_pending_load() ||
        exception_queue_cpu.read_gpr(4U) != 0U)
        return fail(__LINE__);
    if (step_instruction(exception_queue_cpu, exception_queue_bus) !=
            StepResult::executed ||
        exception_queue_cpu.has_pending_load() ||
        exception_queue_cpu.read_gpr(4U) != 0xCAFEBABEU)
        return fail(__LINE__);


    // Status.IsC routes SWL/SWR into isolated I-cache storage. These
    // operations must not enqueue into, retire, or overwrite an older RAM
    // W-buffer entry.
    constexpr std::uint32_t isolated_code = 0xA00B0000U;
    constexpr std::uint32_t isolated_ram = 0x00001000U;
    constexpr std::uint32_t isolated_cache_a = 0x00002000U;
    constexpr std::uint32_t isolated_cache_b = 0x00002004U;
    auto isolated_bus_storage = std::make_unique<PsxBus>();
    PsxBus& isolated_bus = *isolated_bus_storage;
    CpuState isolated_cpu{};
    if (isolated_bus.write32(isolated_ram, 0U) != MemoryAccess::success ||
        isolated_bus.write32(isolated_code, i_type(0x2BU, 1U, 2U, 0U)) !=
            MemoryAccess::success ||
        isolated_bus.write32(isolated_code + 4U, i_type(0x2AU, 3U, 4U, 0U)) !=
            MemoryAccess::success ||
        isolated_bus.write32(isolated_code + 8U, i_type(0x2EU, 5U, 4U, 0U)) !=
            MemoryAccess::success ||
        isolated_bus.write32(isolated_code + 12U, i_type(0x23U, 6U, 7U, 0U)) !=
            MemoryAccess::success)
        return fail(__LINE__);
    if (!isolated_cpu.instruction_cache().isolated_write(
            isolated_cache_a, false, 0x11223344U) ||
        !isolated_cpu.instruction_cache().isolated_write(
            isolated_cache_b, false, 0x55667788U))
        return fail(__LINE__);
    isolated_cpu.set_pc(isolated_code);
    isolated_cpu.set_next_pc(isolated_code + 4U);
    isolated_cpu.write_gpr(1U, isolated_ram);
    isolated_cpu.write_gpr(2U, 0xCAFEBABEU);
    isolated_cpu.write_gpr(3U, isolated_cache_a + 1U);
    isolated_cpu.write_gpr(4U, 0xAABBCCDDU);
    isolated_cpu.write_gpr(5U, isolated_cache_b + 2U);
    isolated_cpu.write_gpr(6U, isolated_ram | 0xA0000000U);
    if (step_instruction(isolated_cpu, isolated_bus) != StepResult::executed ||
        isolated_cpu.write_queue().size() != 1U)
        return fail(__LINE__);
    if (isolated_bus.write32(0xFFFE0130U, 1U << 11U) != MemoryAccess::success)
        return fail(__LINE__);
    isolated_cpu.write_cop0(cop0_status, 1U << 16U); // Status.IsC
    if (step_instruction(isolated_cpu, isolated_bus) != StepResult::executed ||
        isolated_cpu.write_queue().size() != 1U ||
        isolated_bus.read32(isolated_ram, ordering_value) != MemoryAccess::success ||
        ordering_value != 0U ||
        !isolated_cpu.instruction_cache().isolated_read(
            isolated_cache_a, false, ordering_value) ||
        ordering_value != 0x1122AABBU)
        return fail(__LINE__);
    if (step_instruction(isolated_cpu, isolated_bus) != StepResult::executed ||
        isolated_cpu.write_queue().size() != 1U ||
        !isolated_cpu.instruction_cache().isolated_read(
            isolated_cache_b, false, ordering_value) ||
        ordering_value != 0xCCDD7788U)
        return fail(__LINE__);
    // Leaving cache-isolated mode and reading the pending RAM word must
    // drain the pre-existing queue without disturbing the isolated code data.
    isolated_cpu.write_cop0(cop0_status, 0U);
    if (step_instruction(isolated_cpu, isolated_bus) != StepResult::executed ||
        !isolated_cpu.write_queue().empty() ||
        !isolated_cpu.has_pending_load() ||
        isolated_bus.read32(isolated_ram, ordering_value) != MemoryAccess::success ||
        ordering_value != 0xCAFEBABEU ||
        !isolated_cpu.instruction_cache().isolated_read(
            isolated_cache_a, false, ordering_value) ||
        ordering_value != 0x1122AABBU)
        return fail(__LINE__);
    if (step_instruction(isolated_cpu, isolated_bus) != StepResult::executed ||
        isolated_cpu.has_pending_load() ||
        isolated_cpu.read_gpr(7U) != 0xCAFEBABEU)
        return fail(__LINE__);


    // CD-ROM DMA3 replaces code in main RAM but does not snoop/invalidate
    // the CPU instruction cache. The old instruction remains executable
    // until software explicitly invalidates the cached line.
    {
        constexpr std::uint32_t cached_code = 0x80010000U;
        constexpr std::uint32_t uncached_code = 0xA0010000U;
        constexpr std::uint32_t dma_madr = DmaController::channel_base + 0x30U;
        constexpr std::uint32_t dma_bcr = DmaController::channel_base + 0x34U;
        constexpr std::uint32_t dma_chcr = DmaController::channel_base + 0x38U;
        CacheFlushSectorSource sector_source{};
        auto cache_dma_bus_storage = std::make_unique<PsxBus>();
        PsxBus& cache_dma_bus = *cache_dma_bus_storage;
        CpuState cache_dma_cpu{};
        cache_dma_bus.set_cdrom_sector_source(&sector_source);
        if (cache_dma_bus.write32(uncached_code, 0x24010001U) !=
                MemoryAccess::success ||
            cache_dma_bus.write32(uncached_code + 4U, 0U) !=
                MemoryAccess::success ||
            cache_dma_bus.write32(uncached_code + 8U, 0U) !=
                MemoryAccess::success ||
            cache_dma_bus.write32(uncached_code + 12U, 0U) !=
                MemoryAccess::success)
            return fail(__LINE__);

        cache_dma_cpu.set_pc(cached_code);
        cache_dma_cpu.set_next_pc(cached_code + 4U);
        if (step_instruction(cache_dma_cpu, cache_dma_bus) != StepResult::executed ||
            cache_dma_cpu.read_gpr(1U) != 1U)
            return fail(__LINE__);
        cache_dma_cpu.write_gpr(1U, 0U);

        const auto cd_write = [&cache_dma_bus](std::uint32_t offset,
                                                std::uint8_t value) {
            return cache_dma_bus.write8(CdromController::base_address + offset,
                value) == MemoryAccess::success;
        };
        std::uint8_t response = 0U;
        if (!cd_write(0U, 0U) || !cd_write(2U, 0x00U) ||
            !cd_write(2U, 0x02U) || !cd_write(2U, 0x00U) ||
            !cd_write(1U, CdromController::command_setloc) ||
            cache_dma_bus.read8(CdromController::base_address + 1U, response) !=
                MemoryAccess::success ||
            !cd_write(1U, CdromController::command_read_n))
            return fail(__LINE__);
        cache_dma_bus.advance_cpu_cycles(
            CdromController::normal_sector_period_cycles);
        if (!cd_write(0U, 0U) || !cd_write(3U, 0x80U) ||
            cache_dma_bus.write32(DmaController::dpcr_address, 1U << 15U) !=
                MemoryAccess::success ||
            cache_dma_bus.write32(dma_madr, 0x00010000U) !=
                MemoryAccess::success ||
            cache_dma_bus.write32(dma_bcr, 512U) != MemoryAccess::success ||
            cache_dma_bus.write32(dma_chcr, 0x11000000U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        cache_dma_bus.advance_cpu_cycles(
            512U * DmaController::cdrom_dma_cycles_per_word);
        std::uint32_t dma_status = 0U;
        std::uint32_t replaced_instruction = 0U;
        if (cache_dma_bus.read32(dma_chcr, dma_status) != MemoryAccess::success ||
            (dma_status & (1U << 24U)) != 0U ||
            cache_dma_bus.read32(0x00010000U, replaced_instruction) !=
                MemoryAccess::success ||
            replaced_instruction != 0x24010002U)
            return fail(__LINE__);

        cache_dma_cpu.set_pc(cached_code);
        cache_dma_cpu.set_next_pc(cached_code + 4U);
        if (step_instruction(cache_dma_cpu, cache_dma_bus) != StepResult::executed ||
            cache_dma_cpu.read_gpr(1U) != 1U)
            return fail(__LINE__);

        cache_dma_cpu.instruction_cache().invalidate(cached_code);
        cache_dma_cpu.write_gpr(1U, 0U);
        cache_dma_cpu.set_pc(cached_code);
        cache_dma_cpu.set_next_pc(cached_code + 4U);
        if (step_instruction(cache_dma_cpu, cache_dma_bus) != StepResult::executed ||
            cache_dma_cpu.read_gpr(1U) != 2U)
            return fail(__LINE__);
    }


    // TAG-mode SW updates cache tag/valid metadata directly and must leave
    // an older ordinary-RAM W-buffer entry untouched.
    {
        constexpr std::uint32_t tag_code = 0xA00C0000U;
        constexpr std::uint32_t tag_ram = 0x00001000U;
        constexpr std::uint32_t tag_target = 0x00002000U;
        auto tag_bus_storage = std::make_unique<PsxBus>();
        PsxBus& tag_bus = *tag_bus_storage;
        CpuState tag_cpu{};
        if (tag_bus.write32(tag_ram, 0U) != MemoryAccess::success ||
            tag_bus.write32(tag_code,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
            tag_bus.write32(tag_code + 4U,
                i_type(0x2BU, 3U, 4U, 0U)) != MemoryAccess::success ||
            tag_bus.write32(tag_code + 8U,
                i_type(0x23U, 5U, 6U, 0U)) != MemoryAccess::success ||
            tag_bus.write32(tag_code + 12U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        tag_cpu.set_pc(tag_code);
        tag_cpu.set_next_pc(tag_code + 4U);
        tag_cpu.write_gpr(1U, tag_ram);
        tag_cpu.write_gpr(2U, 0xCAFEBABEU);
        tag_cpu.write_gpr(3U, tag_target);
        tag_cpu.write_gpr(4U, 0x0000000FU);
        tag_cpu.write_gpr(5U, tag_ram | 0xA0000000U);
        if (step_instruction(tag_cpu, tag_bus) != StepResult::executed ||
            tag_cpu.write_queue().size() != 1U)
            return fail(__LINE__);
        if (tag_bus.write32(0xFFFE0130U,
                (1U << 11U) | (1U << 2U)) != MemoryAccess::success)
            return fail(__LINE__);
        tag_cpu.write_cop0(cop0_status, 1U << 16U); // Status.IsC
        if (step_instruction(tag_cpu, tag_bus) != StepResult::executed ||
            tag_cpu.write_queue().size() != 1U)
            return fail(__LINE__);
        std::uint32_t tag_word = 0U;
        std::uint32_t ram_word = 0xFFFFFFFFU;
        if (!tag_cpu.instruction_cache().isolated_read(
                tag_target, true, tag_word) ||
            tag_word != 0x0000001FU ||
            tag_bus.read32(tag_ram, ram_word) != MemoryAccess::success ||
            ram_word != 0U)
            return fail(__LINE__);
        tag_cpu.write_cop0(cop0_status, 0U);
        if (step_instruction(tag_cpu, tag_bus) != StepResult::executed ||
            !tag_cpu.write_queue().empty() || !tag_cpu.has_pending_load() ||
            tag_cpu.read_gpr(6U) != 0U ||
            step_instruction(tag_cpu, tag_bus) != StepResult::executed ||
            tag_cpu.read_gpr(6U) != 0xCAFEBABEU)
            return fail(__LINE__);
    }


    // SB/SH to I_STAT and I_MASK must use the same full-width device bus
    // semantics when issued by the timed CPU interpreter, not only PsxBus.
    {
        constexpr std::uint32_t partial_width_code = 0xA00D0000U;
        constexpr std::uint32_t imask = InterruptController::mask_address;
        constexpr std::uint32_t istat = InterruptController::status_address;
        auto partial_width_bus_storage = std::make_unique<PsxBus>();
        PsxBus& partial_width_bus = *partial_width_bus_storage;
        CpuState partial_width_cpu{};
        if (partial_width_bus.write32(partial_width_code,
                i_type(0x28U, 1U, 2U, 1U)) != MemoryAccess::success ||
            partial_width_bus.write32(partial_width_code + 4U,
                i_type(0x29U, 3U, 4U, 2U)) != MemoryAccess::success ||
            partial_width_bus.write32(partial_width_code + 8U,
                i_type(0x28U, 5U, 6U, 1U)) != MemoryAccess::success)
            return fail(__LINE__);
        partial_width_cpu.set_pc(partial_width_code);
        partial_width_cpu.set_next_pc(partial_width_code + 4U);
        partial_width_cpu.write_gpr(1U, imask);
        partial_width_cpu.write_gpr(2U, 0xA5U);
        partial_width_cpu.write_gpr(3U, imask);
        partial_width_cpu.write_gpr(4U, 0xFFFFU);
        partial_width_cpu.write_gpr(5U, istat);
        partial_width_cpu.write_gpr(6U, 0xFFU);
        if (step_instruction(partial_width_cpu, partial_width_bus) !=
                StepResult::executed ||
            partial_width_bus.interrupts().mask() != 0x500U)
            return fail(__LINE__);
        if (step_instruction(partial_width_cpu, partial_width_bus) !=
                StepResult::executed ||
            partial_width_bus.interrupts().mask() != 0U)
            return fail(__LINE__);
        partial_width_bus.interrupts().request(0x7FFU);
        if (step_instruction(partial_width_cpu, partial_width_bus) !=
                StepResult::executed ||
            partial_width_bus.interrupts().status() != 0x700U)
            return fail(__LINE__);
    }


    // A cached RAM read must first wait for an active OTC transfer, then
    // retire the W-buffer FIFO through the newest store in the same 64-byte
    // region. An interleaved store in another region is retired by FIFO order;
    // a later unrelated-region store must remain queued.
    {
        constexpr std::uint32_t code = 0x800F1000U;
        constexpr std::uint32_t uncached_code = 0xA00F1000U;
        constexpr std::uint32_t data = 0x0000D800U;
        constexpr std::uint32_t interleaved = 0x0000D840U;
        constexpr std::uint32_t unrelated = 0x0000D880U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        constexpr std::uint32_t timer0 = TimerController::base_address;
        auto bus_storage = std::make_unique<PsxBus>();
        PsxBus& bus = *bus_storage;
        CpuState cpu{};

        if (bus.write32(data, 0xAABBCCDDU) != MemoryAccess::success ||
            bus.write32(data + 4U, 0x11223344U) != MemoryAccess::success ||
            bus.write32(data + 8U, 0x13572468U) != MemoryAccess::success ||
            bus.write32(interleaved, 0x24681357U) != MemoryAccess::success ||
            bus.write32(unrelated, 0x89ABCDEFU) != MemoryAccess::success ||
            bus.write32(uncached_code, 0U) != MemoryAccess::success ||
            bus.write32(uncached_code + 4U, 0U) != MemoryAccess::success ||
            bus.write32(uncached_code + 8U,
                i_type(0x2BU, 1U, 2U, 0U)) != MemoryAccess::success ||
            bus.write32(uncached_code + 12U,
                i_type(0x2BU, 4U, 3U, 0U)) != MemoryAccess::success ||
            bus.write32(uncached_code + 16U, 0U) != MemoryAccess::success ||
            bus.write32(uncached_code + 20U,
                i_type(0x2BU, 1U, 5U, 4U)) != MemoryAccess::success ||
            bus.write32(uncached_code + 24U,
                i_type(0x2BU, 7U, 6U, 0U)) != MemoryAccess::success ||
            bus.write32(uncached_code + 28U,
                i_type(0x23U, 1U, 8U, 8U)) != MemoryAccess::success ||
            bus.write32(uncached_code + 32U, 0U) != MemoryAccess::success)
            return fail(__LINE__);

        cpu.write_gpr(1U, data);
        cpu.write_gpr(2U, 0xDEADC0DEU);
        cpu.write_gpr(3U, 0x0BADF00DU);
        cpu.write_gpr(4U, interleaved);
        cpu.write_gpr(5U, 0x55667788U);
        cpu.write_gpr(6U, 0xCAFEBABEU);
        cpu.write_gpr(7U, unrelated);
        cpu.set_pc(code);
        cpu.set_next_pc(code + 4U);

        // Prime both instruction-cache lines without executing any stores.
        if (step_instruction(cpu, bus) != StepResult::executed ||
            step_instruction(cpu, bus) != StepResult::executed)
            return fail(__LINE__);
        cpu.set_pc(code + 16U);
        cpu.set_next_pc(code + 20U);
        if (step_instruction(cpu, bus) != StepResult::executed)
            return fail(__LINE__);
        cpu.set_pc(code + 8U);
        cpu.set_next_pc(code + 12U);

        if (bus.timers().write16(timer0 + 4U, 0U) != MemoryAccess::success)
            return fail(__LINE__);
        std::uint16_t timer_before = 0U;
        if (bus.timers().read16(timer0, timer_before) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0U) != MemoryAccess::success ||
            bus.write32(otc_madr, 0x00010000U) != MemoryAccess::success ||
            bus.write32(otc_bcr, 64U) != MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success)
            return fail(__LINE__);
        // Advance beyond DMA6's startup window. The channel's BUSY state
        // below is the stable activity oracle; bus_owned() is a narrower
        // grant-state query and is not required for this CPU-side regression.
        bus.advance_cpu_cycles(4U);

        if (step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 1U ||
            step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 2U ||
            step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 2U ||
            step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 3U ||
            step_instruction(cpu, bus) != StepResult::executed ||
            cpu.write_queue().size() != 4U)
            return fail(__LINE__);

        std::uint32_t dma_status = 0U;
        if (bus.read32(otc_chcr, dma_status) != MemoryAccess::success ||
            (dma_status & (1U << 24U)) == 0U)
            return fail(__LINE__);

        // LW from data+8 conflicts with entries 1 and 3. FIFO ordering
        // retires entries 1-3, including the interleaved non-conflicting
        // entry, but leaves the later unrelated-region entry pending.
        if (step_instruction(cpu, bus) != StepResult::executed ||
            !cpu.has_pending_load() || cpu.read_gpr(8U) != 0U ||
            cpu.write_queue().size() != 1U ||
            !bus.cpu_bus_available())
            return fail(__LINE__);
        const auto* pending = cpu.write_queue().front();
        if (pending == nullptr || pending->address != unrelated ||
            pending->value != 0xCAFEBABEU ||
            bus.read32(otc_chcr, dma_status) != MemoryAccess::success ||
            (dma_status & (1U << 24U)) != 0U)
            return fail(__LINE__);

        std::uint32_t visible = 0U;
        if (bus.read32(data, visible) != MemoryAccess::success ||
            visible != 0xDEADC0DEU ||
            bus.read32(data + 4U, visible) != MemoryAccess::success ||
            visible != 0x55667788U ||
            bus.read32(interleaved, visible) != MemoryAccess::success ||
            visible != 0x0BADF00DU ||
            bus.read32(unrelated, visible) != MemoryAccess::success ||
            visible != 0x89ABCDEFU)
            return fail(__LINE__);

        std::uint16_t timer_after = 0U;
        if (bus.timers().read16(timer0, timer_after) != MemoryAccess::success ||
            timer_after == timer_before ||
            step_instruction(cpu, bus) != StepResult::executed ||
            cpu.read_gpr(8U) != 0x13572468U)
            return fail(__LINE__);
    }

    // Production deferred-load fault injection: the CPU suspends an LW in a
    // branch delay slot while DMA4 owns RAM. Once DMA grants the bus, the
    // PsxBus RAM-read hook rejects the actual data sample. The interpreter
    // must cancel the still-unsampled transaction and take a DBE with BD/EPC.
    {
        constexpr std::uint32_t fault_code = 0x800B0000U;
        constexpr std::uint32_t fault_code_uncached = 0xA00B0000U;
        constexpr std::uint32_t fault_data = 0x00006000U;
        constexpr std::uint32_t fault_branch = 0x10000001U; // BEQ r0,r0,+1
        constexpr std::uint32_t fault_delay_load = i_type(0x23U, 1U, 2U, 0U);
        struct FaultProbe final {
            std::uint32_t address{};
            std::uint32_t calls{};
        } probe{0x80006000U, 0U};

        auto fault_bus_storage = std::make_unique<PsxBus>();
        PsxBus& fault_bus = *fault_bus_storage;
        CpuState fault_cpu{};
        if (fault_bus.write32(fault_code_uncached, fault_branch) !=
                MemoryAccess::success ||
            fault_bus.write32(fault_code_uncached + 4U, fault_delay_load) !=
                MemoryAccess::success ||
            fault_bus.write32(fault_code_uncached + 8U, 0U) !=
                MemoryAccess::success ||
            fault_bus.write32(fault_data, 0x89ABCDEFU) != MemoryAccess::success ||
            fault_bus.write16(spu_tsa, 2U) != MemoryAccess::success ||
            fault_bus.write16(spu_ramctl, 0x0004U) != MemoryAccess::success ||
            fault_bus.write16(spu_cnt, 0x0020U) != MemoryAccess::success ||
            fault_bus.write32(0x1F8010F0U, 1U << 19U) != MemoryAccess::success ||
            fault_bus.write32(spu_dma_madr, fault_data) != MemoryAccess::success ||
            fault_bus.write32(spu_dma_bcr, 0x00020001U) != MemoryAccess::success)
            return fail(__LINE__);

        fault_cpu.set_pc(fault_code);
        fault_cpu.set_next_pc(fault_code + 4U);
        fault_cpu.write_gpr(1U, probe.address);
        if (step_instruction(fault_cpu, fault_bus) != StepResult::executed ||
            !fault_cpu.in_delay_slot() || fault_cpu.pc() != fault_code + 4U)
            return fail(__LINE__);

        fault_bus.set_memory_read_fault_injector_for_testing(
            &probe,
            [](void* context, std::uint32_t address,
               std::uint8_t width) noexcept -> bool {
                auto& state = *static_cast<FaultProbe*>(context);
                if (address != state.address || width != 4U) return false;
                ++state.calls;
                return true;
            });
        // Raise Timer 0 IRQ during the DMA wait. The suspended load must keep
        // Cause.IP2 synchronized, and its later DBE must not erase the IRQ line.
        fault_bus.interrupts().write_mask(TimerController::irq_line_base);
        if (fault_bus.write16(TimerController::base_address + 4U,
                TimerController::mode_irq_target | TimerController::mode_irq_repeat) !=
                MemoryAccess::success ||
            fault_bus.write16(TimerController::base_address + 8U, 1U) !=
                MemoryAccess::success ||
            fault_bus.write32(spu_dma_chcr, 0x01000201U) != MemoryAccess::success)
            return fail(__LINE__);
        fault_bus.advance_cpu_cycles(1U);
        if (!fault_bus.dma_bus_owned()) return fail(__LINE__);

        const auto cycles_before_load = fault_cpu.cpu_shared_clock_scheduler()
            .ledger().total_cycles;
        auto fault_result = step_instruction(fault_cpu, fault_bus);
        std::uint32_t wait_cycles = 0U;
        while (fault_result == StepResult::waiting && wait_cycles < 4096U) {
            if (!fault_cpu.in_delay_slot() ||
                fault_cpu.pc() != fault_code + 4U ||
                fault_cpu.read_gpr(2U) != 0U ||
                fault_cpu.has_pending_load())
                return fail(__LINE__);
            ++wait_cycles;
            fault_result = step_instruction(fault_cpu, fault_bus);
        }
        const auto cause = fault_cpu.read_cop0(cop0_cause);
        const auto execution = fault_cpu.cpu_internal_memory_load_execution();
        if (fault_result != StepResult::exception_taken || wait_cycles == 0U ||
            probe.calls != 1U ||
            fault_cpu.read_cop0(cop0_epc) != fault_code ||
            (cause & cop0_cause_branch_delay) == 0U ||
            ((cause >> 2U) & 0x1FU) !=
                static_cast<std::uint32_t>(ExceptionCode::data_bus_error) ||
            fault_cpu.pc() != 0x80000080U ||
            fault_cpu.next_pc() != 0x80000084U ||
            fault_cpu.in_delay_slot() ||
            fault_cpu.read_gpr(2U) != 0U || fault_cpu.has_pending_load() ||
            !fault_bus.interrupts().pending() ||
            (cause & (1U << 10U)) == 0U ||
            execution.instruction.phase != CpuInstructionContinuationPhase::idle ||
            execution.memory.phase != CpuInternalMemoryPhase::idle ||
            execution.instruction.sample_valid ||
            fault_cpu.cpu_shared_clock_scheduler().ledger().total_cycles !=
                cycles_before_load + wait_cycles +
                    fault_bus.cpu_load_cycles(probe.address))
            return fail(__LINE__);

        fault_bus.set_memory_read_fault_injector_for_testing(nullptr, nullptr);
        std::uint32_t original_data = 0U;
        if (fault_bus.read32(fault_data, original_data) != MemoryAccess::success ||
            original_data != 0x89ABCDEFU)
            return fail(__LINE__);
    }

    // Bounded W-buffer retirement can yield between calls while DMA owns the
    // bus. The queue head and CPU-owned cursor must survive each yield, then
    // commit exactly once after the DMA grant becomes available.
    {
        constexpr std::uint32_t data = 0x0000F000U;
        constexpr std::uint32_t destination = 0x00008000U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        PsxBus bus{};
        CpuState cpu{};
        CpuSharedClockScheduler scheduler{};
        if (!cpu.write_queue().enqueue(data, 0xC0DEC0DEU) ||
            bus.write32(destination, 0x12345678U) != MemoryAccess::success ||
            bus.write32(otc_madr, destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);

        CpuWriteBuffer writer{bus, cpu, scheduler};
        const auto first = writer.advance_retirement();
        if (first != CpuWriteFlushStepResult::waiting_for_bus ||
            cpu.write_queue().size() != 1U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data ||
            cpu.cpu_write_flush_progress().active_address() != data ||
            cpu.cpu_write_flush_progress().state() !=
                CpuWriteFlushProgressState::waiting_for_bus)
            return fail(__LINE__);

        std::uint32_t wait_steps = 1U;
        CpuWriteFlushStepResult step = first;
        while (step == CpuWriteFlushStepResult::waiting_for_bus &&
               wait_steps < 256U) {
            step = writer.advance_retirement();
            ++wait_steps;
        }
        if (step != CpuWriteFlushStepResult::committed ||
            cpu.write_queue().size() != 0U ||
            cpu.cpu_write_flush_progress().state() !=
                CpuWriteFlushProgressState::complete)
            return fail(__LINE__);

        std::uint32_t committed = 0U;
        if (bus.read32(data, committed) != MemoryAccess::success ||
            committed != 0xC0DEC0DEU ||
            writer.advance_retirement() != CpuWriteFlushStepResult::empty)
            return fail(__LINE__);
    }


    // Four-entry FIFO retirement remains ordered when the first entry must
    // wait for an active OTC DMA grant. Each bounded completion commits only
    // its own head entry; later entries are never skipped or duplicated.
    {
        constexpr std::uint32_t data = 0x0000F100U;
        constexpr std::uint32_t destination = 0x00009000U;
        constexpr std::uint32_t otc_madr = DmaController::channel_base + 0x60U;
        constexpr std::uint32_t otc_bcr = DmaController::channel_base + 0x64U;
        constexpr std::uint32_t otc_chcr = DmaController::channel_base + 0x68U;
        PsxBus bus{};
        CpuState cpu{};
        CpuSharedClockScheduler scheduler{};
        for (std::uint32_t index = 0U; index < 4U; ++index) {
            if (!cpu.write_queue().enqueue(
                    data + index * 4U, 0xA5000000U + index))
                return fail(__LINE__);
        }
        if (bus.write32(destination, 0x12345678U) != MemoryAccess::success ||
            bus.write32(otc_madr, destination) != MemoryAccess::success ||
            bus.write32(otc_bcr, 16U) != MemoryAccess::success ||
            bus.write32(DmaController::dpcr_address, 0x08000000U) !=
                MemoryAccess::success ||
            bus.write32(otc_chcr, 0x11000000U) != MemoryAccess::success)
            return fail(__LINE__);

        CpuWriteBuffer writer{bus, cpu, scheduler};
        if (writer.advance_retirement() !=
                CpuWriteFlushStepResult::waiting_for_bus ||
            cpu.write_queue().size() != 4U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data)
            return fail(__LINE__);

        auto result = CpuWriteFlushStepResult::waiting_for_bus;
        std::uint32_t attempts = 0U;
        while (result == CpuWriteFlushStepResult::waiting_for_bus &&
               attempts++ < 256U)
            result = writer.advance_retirement();
        if (result != CpuWriteFlushStepResult::committed ||
            cpu.write_queue().size() != 3U ||
            cpu.write_queue().front() == nullptr ||
            cpu.write_queue().front()->address != data + 4U)
            return fail(__LINE__);

        for (std::uint32_t index = 1U; index < 4U; ++index) {
            if (writer.advance_retirement() !=
                    CpuWriteFlushStepResult::committed ||
                cpu.write_queue().size() != 3U - index)
                return fail(__LINE__);
            std::uint32_t visible = 0U;
            if (bus.read32(data + (index - 1U) * 4U, visible) !=
                    MemoryAccess::success ||
                visible != 0xA5000000U + index - 1U)
                return fail(__LINE__);
        }
        for (std::uint32_t index = 0U; index < 4U; ++index) {
            std::uint32_t visible = 0U;
            if (bus.read32(data + index * 4U, visible) !=
                    MemoryAccess::success ||
                visible != 0xA5000000U + index)
                return fail(__LINE__);
        }
        if (writer.advance_retirement() != CpuWriteFlushStepResult::empty ||
            cpu.cpu_write_flush_progress().state() !=
                CpuWriteFlushProgressState::complete)
            return fail(__LINE__);
    }


    // Exercise the new BIOS-entry profile through the real instruction-fetch
    // path: the CPU must fetch from the KSEG1 BIOS alias and retire one opcode.
    {
        constexpr std::size_t bios_size = 512U * 1024U;
        constexpr std::uint32_t first_instruction = i_type(0x09U, 0U, 1U, 42U);
        std::vector<std::byte> bios(bios_size);
        bios[0] = static_cast<std::byte>(first_instruction & 0xFFU);
        bios[1] = static_cast<std::byte>((first_instruction >> 8U) & 0xFFU);
        bios[2] = static_cast<std::byte>((first_instruction >> 16U) & 0xFFU);
        bios[3] = static_cast<std::byte>((first_instruction >> 24U) & 0xFFU);

        PsxBus bios_bus{};
        CpuState bios_cpu{};
        if (!bios_bus.load_bios_rom(std::span<const std::byte>{bios}))
            return fail(__LINE__);
        bios_cpu.reset_to_bios_entry();
        if (bios_cpu.pc() != CpuState::psx_bios_entry_address ||
            step_instruction(bios_cpu, bios_bus) != StepResult::executed ||
            bios_cpu.read_gpr(1U) != 42U ||
            bios_cpu.pc() != CpuState::psx_bios_entry_address + 4U ||
            bios_cpu.next_pc() != CpuState::psx_bios_entry_address + 8U)
            return fail(__LINE__);
    }

    return true;
}
