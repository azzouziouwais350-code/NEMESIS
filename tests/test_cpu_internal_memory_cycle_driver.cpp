#include <nemesis/mips/cpu_internal_memory_cycle_driver.hpp>
#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/cpu_write_buffer.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstdint>
#include <memory>

namespace {

struct DriverProbe final {
    bool bus_available{};
    bool reader_succeeds{true};
    bool preparation_succeeds{true};
    std::uint32_t prepare_calls{};
    std::uint32_t grant_checks{};
    std::uint32_t reads{};
    std::uint32_t value{0x13579BDFU};
    std::array<std::uint8_t, 16U> events{};
    std::uint32_t event_count{};

    auto record(std::uint8_t event) noexcept -> void {
        if (event_count < events.size()) events[event_count++] = event;
    }
};

auto prepare_internal_memory_read(
    void* context,
    const nemesis::mips::CpuInternalMemoryRequest&) noexcept -> bool {
    auto& probe = *static_cast<DriverProbe*>(context);
    ++probe.prepare_calls;
    return probe.preparation_succeeds;
}

auto check_internal_memory_grant(
    void* context, std::uint32_t address) noexcept -> bool {
    auto& probe = *static_cast<DriverProbe*>(context);
    ++probe.grant_checks;
    (void)address;
    return probe.bus_available;
}

auto read_internal_memory(
    void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request,
    std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<DriverProbe*>(context);
    ++probe.reads;
    if (!probe.reader_succeeds) return false;
    value = probe.value ^ request.virtual_address;
    return true;
}

struct DriverBus final {
    DriverProbe* probe{};
    auto advance_cpu_cycles(std::uint32_t cycles) noexcept -> void {
        for (std::uint32_t i = 0U; i < cycles; ++i) probe->record(1U);
    }
};

struct DriverCpu final {
    DriverProbe* probe{};
    auto advance_hilo_cycles(std::uint32_t cycles) noexcept -> void {
        for (std::uint32_t i = 0U; i < cycles; ++i) probe->record(2U);
    }
};

struct PsxBusReadContext final {
    nemesis::mips::PsxBus* bus{};
    nemesis::mips::CpuState* state{};
    nemesis::mips::CpuSharedClockScheduler* scheduler{};
    std::uint32_t prepare_calls{};
    std::uint32_t grant_checks{};
    std::uint32_t reads{};
};

auto psx_bus_prepare_read(
    void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request) noexcept -> bool {
    auto& probe = *static_cast<PsxBusReadContext*>(context);
    ++probe.prepare_calls;
    nemesis::mips::CpuWriteBuffer write_buffer{
        *probe.bus, *probe.state, *probe.scheduler};
    return write_buffer.prepare_read_ordering(
        request.virtual_address) == nemesis::mips::MemoryAccess::success &&
        !write_buffer.clock_failed();
}

auto psx_bus_grant_check(void* context, std::uint32_t address) noexcept -> bool {
    auto& probe = *static_cast<PsxBusReadContext*>(context);
    ++probe.grant_checks;
    return probe.bus->cpu_bus_available_for(address, true);
}

auto psx_bus_internal_reader(
    void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request,
    std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<PsxBusReadContext*>(context);
    ++probe.reads;
    if (request.transfer_bytes == 1U) {
        std::uint8_t sample = 0U;
        if (probe.bus->read8(request.virtual_address, sample) !=
            nemesis::mips::MemoryAccess::success) return false;
        value = sample;
        return true;
    }
    if (request.transfer_bytes == 2U) {
        std::uint16_t sample = 0U;
        if (probe.bus->read16(request.virtual_address, sample) !=
            nemesis::mips::MemoryAccess::success) return false;
        value = sample;
        return true;
    }
    if (request.transfer_bytes == 4U)
        return probe.bus->read32(request.virtual_address, value) ==
            nemesis::mips::MemoryAccess::success;
    return false;
}

} // namespace

auto test_cpu_internal_memory_cycle_driver() -> bool {
    using namespace nemesis::mips;
    DriverProbe probe{};
    DriverBus bus{&probe};
    DriverCpu cpu{&probe};
    CpuSharedClockScheduler scheduler{};
    const auto synchronize = [&probe]() noexcept { probe.record(3U); };

    CpuInternalMemoryState state{};
    const CpuInternalMemoryRequest ram_request{
        0x80000020U, 4U, CpuInternalMemoryRegion::main_ram};
    if (!begin_cpu_internal_memory_transaction(ram_request, state))
        return false;

    // A denied RAM grant advances exactly one shared cycle and suspends.
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::waiting ||
        state.phase != CpuInternalMemoryPhase::waiting ||
        probe.prepare_calls != 1U || probe.grant_checks != 1U || probe.reads != 0U ||
        probe.event_count != 3U ||
        probe.events[0] != 1U || probe.events[1] != 2U ||
        probe.events[2] != 3U ||
        scheduler.ledger().total_cycles != 1U ||
        scheduler.ledger().bus_cycles != 1U ||
        scheduler.ledger().hilo_cycles != 1U ||
        scheduler.ledger().irq_sync_points != 1U)
        return false;

    // Eligibility is re-evaluated at the next call; the granted read samples
    // once and does not advance another cycle.
    probe.bus_available = true;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        state.phase != CpuInternalMemoryPhase::completed ||
        probe.prepare_calls != 1U || probe.grant_checks != 2U || probe.reads != 1U ||
        probe.event_count != 3U)
        return false;

    CpuInternalMemoryResult result{};
    if (!consume_cpu_internal_memory_transaction(result, state) ||
        result.value != (probe.value ^ ram_request.virtual_address) ||
        result.request.region != CpuInternalMemoryRegion::main_ram)
        return false;

    // A preparation callback may make partial ordering progress and fail.
    // The transaction must remain issued, retry preparation, and never query
    // the bus grant or sample until preparation succeeds.
    if (!begin_cpu_internal_memory_transaction(ram_request, state))
        return false;
    probe.preparation_succeeds = false;
    const auto prepares_before_prepare_failure = probe.prepare_calls;
    const auto grants_before_prepare_failure = probe.grant_checks;
    const auto reads_before_prepare_failure = probe.reads;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read,
            read_internal_memory, state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::preparation_failed ||
        state.phase != CpuInternalMemoryPhase::issued ||
        state.read_ordering_prepared ||
        probe.prepare_calls != prepares_before_prepare_failure + 1U ||
        probe.grant_checks != grants_before_prepare_failure ||
        probe.reads != reads_before_prepare_failure)
        return false;
    probe.preparation_succeeds = true;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read,
            read_internal_memory, state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.prepare_calls != prepares_before_prepare_failure + 2U ||
        probe.grant_checks != grants_before_prepare_failure + 1U ||
        probe.reads != reads_before_prepare_failure + 1U ||
        !consume_cpu_internal_memory_transaction(result, state))
        return false;

    // Once granted, a side-effect-free reader failure can be retried without
    // querying arbitration again or advancing the shared clock.
    if (!begin_cpu_internal_memory_transaction(ram_request, state))
        return false;
    probe.reader_succeeds = false;
    const auto prepares_before_failure = probe.prepare_calls;
    const auto checks_before_failure = probe.grant_checks;
    const auto cycles_before_failure = scheduler.ledger().total_cycles;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::sample_failed ||
        state.phase != CpuInternalMemoryPhase::granted ||
        probe.prepare_calls != prepares_before_failure + 1U ||
        probe.grant_checks != checks_before_failure + 1U ||
        scheduler.ledger().total_cycles != cycles_before_failure)
        return false;
    probe.reader_succeeds = true;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.prepare_calls != prepares_before_failure + 1U ||
        probe.grant_checks != checks_before_failure + 1U ||
        !consume_cpu_internal_memory_transaction(result, state))
        return false;

    // Valid scratchpad mappings are CPU-private: no DMA grant query and no
    // shared wait cycle. KSEG1 aliases and cross-boundary requests fail closed.
    const CpuInternalMemoryRequest scratchpad_request{
        0x9F800040U, 2U, CpuInternalMemoryRegion::scratchpad};
    const CpuInternalMemoryRequest kuseg_scratchpad_alias{
        0x1F800040U, 2U, CpuInternalMemoryRegion::scratchpad};
    const CpuInternalMemoryRequest kuseg_ram_alias{
        0x00000020U, 4U, CpuInternalMemoryRegion::main_ram};
    const CpuInternalMemoryRequest mirrored_ram_alias{
        0x00600020U, 4U, CpuInternalMemoryRegion::main_ram};
    if (!cpu_internal_memory_request_matches_mapping(kuseg_scratchpad_alias) ||
        !cpu_internal_memory_request_matches_mapping(kuseg_ram_alias) ||
        !cpu_internal_memory_request_matches_mapping(mirrored_ram_alias))
        return false;
    const auto checks_before_scratchpad = probe.grant_checks;
    const auto cycles_before_scratchpad = scheduler.ledger().total_cycles;
    if (!begin_cpu_internal_memory_transaction(scratchpad_request, state) ||
        step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, prepare_internal_memory_read, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.grant_checks != checks_before_scratchpad ||
        scheduler.ledger().total_cycles != cycles_before_scratchpad ||
        !consume_cpu_internal_memory_transaction(result, state))
        return false;

    const CpuInternalMemoryRequest invalid_kseg1_scratchpad{
        0xBF800040U, 4U, CpuInternalMemoryRegion::scratchpad};
    const CpuInternalMemoryRequest crossing_scratchpad{
        0x1F8003FFU, 2U, CpuInternalMemoryRegion::scratchpad};
    const CpuInternalMemoryRequest crossing_ram{
        0x007FFFFFU, 2U, CpuInternalMemoryRegion::main_ram};
    const CpuInternalMemoryRequest wrapping_address_space{
        0xFFFFFFFEU, 4U, CpuInternalMemoryRegion::main_ram};
    const CpuInternalMemoryRequest mmio_as_ram{
        0x1F801810U, 4U, CpuInternalMemoryRegion::main_ram};
    const CpuInternalMemoryRequest mmio_as_scratchpad{
        0x1F801810U, 4U, CpuInternalMemoryRegion::scratchpad};
    if (cpu_internal_memory_request_matches_mapping(invalid_kseg1_scratchpad) ||
        cpu_internal_memory_request_matches_mapping(crossing_scratchpad) ||
        cpu_internal_memory_request_matches_mapping(crossing_ram) ||
        cpu_internal_memory_request_matches_mapping(wrapping_address_space) ||
        cpu_internal_memory_request_matches_mapping(mmio_as_ram) ||
        cpu_internal_memory_request_matches_mapping(mmio_as_scratchpad) ||
        cpu_internal_memory_request_matches_mapping(
            CpuInternalMemoryRequest{0x80000000U, 4U,
                CpuInternalMemoryRegion::scratchpad}))
        return false;

    // MMIO must never enter the deferred RAM/scratchpad transaction
    // lifecycle, regardless of which internal region the caller claims.
    for (const auto& request : std::array<CpuInternalMemoryRequest, 2U>{
             mmio_as_ram, mmio_as_scratchpad}) {
        CpuInternalMemoryState mmio_state{};
        const auto prepare_count = probe.prepare_calls;
        const auto grant_count = probe.grant_checks;
        const auto read_count = probe.reads;
        const auto clock_count = scheduler.ledger().total_cycles;
        if (!begin_cpu_internal_memory_transaction(request, mmio_state) ||
            step_cpu_internal_memory_transaction(
                &probe, check_internal_memory_grant, prepare_internal_memory_read,
                read_internal_memory, mmio_state, bus, cpu, scheduler, synchronize) !=
                CpuInternalMemoryStepResult::invalid_request ||
            mmio_state.phase != CpuInternalMemoryPhase::issued ||
            probe.prepare_calls != prepare_count ||
            probe.grant_checks != grant_count ||
            probe.reads != read_count ||
            scheduler.ledger().total_cycles != clock_count)
            return false;
    }

    // Corrupt lifecycle metadata is rejected before preparation, arbitration,
    // clock advancement or memory sampling.
    {
        CpuInternalMemoryState malformed{};
        malformed.phase = CpuInternalMemoryPhase::granted;
        malformed.request = ram_request;
        malformed.sample_valid = true;
        const auto prepares = probe.prepare_calls;
        const auto grants = probe.grant_checks;
        const auto reads = probe.reads;
        const auto cycles = scheduler.ledger().total_cycles;
        if (step_cpu_internal_memory_transaction(
                &probe, check_internal_memory_grant, prepare_internal_memory_read,
                read_internal_memory, malformed, bus, cpu, scheduler, synchronize) !=
                CpuInternalMemoryStepResult::invalid_request ||
            probe.prepare_calls != prepares || probe.grant_checks != grants ||
            probe.reads != reads || scheduler.ledger().total_cycles != cycles)
            return false;
    }

    // A RAM transaction cannot run without an explicit existing-arbiter
    // callback; it must not silently become an unconditional grant.
    if (!begin_cpu_internal_memory_transaction(ram_request, state) ||
        step_cpu_internal_memory_transaction(
            &probe, nullptr, prepare_internal_memory_read, read_internal_memory, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::invalid_request)
        return false;

    // Exercise the same driver against the real PSX bus and memory map.
    // DMA6 OTC occupies the bus while the RAM transaction advances one
    // shared cycle per call; the actual bus controller releases the CPU only
    // after its modeled startup and transfer clocks have elapsed.
    {
        PsxBus real_bus{};
        CpuState real_cpu{};
        CpuSharedClockScheduler real_scheduler{};
        PsxBusReadContext real_context{&real_bus, &real_cpu, &real_scheduler};
        constexpr std::uint32_t ram_address = 0x80000100U;
        constexpr std::uint32_t expected_value = 0xC001D00DU;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t otc_destination = 0x00003000U;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));

        real_bus.interrupts().write_mask(timer_irq_mask);
        for (const auto timer_base : timer_bases) {
            if (real_bus.write16(timer_base + 4U, timer_irq_mode) !=
                    MemoryAccess::success ||
                real_bus.write16(timer_base + 8U, 1U) != MemoryAccess::success)
                return false;
        }
        if (real_bus.write32(ram_address, expected_value) !=
                MemoryAccess::success ||
            real_bus.write32(dma_madr, otc_destination) != MemoryAccess::success ||
            real_bus.write32(dma_bcr, 3U) != MemoryAccess::success ||
            real_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
            real_bus.write32(dma_dpcr, 0x08000000U) != MemoryAccess::success ||
            real_bus.cpu_bus_available())
            return false;

        // Four pending CPU stores model a full W-buffer during DMA. The first
        // and third stores share the requested 64-byte region; the second is
        // an older interleaved store in another region; the fourth is newer
        // and unrelated, so it must remain queued after the read preparation.
        auto& write_queue = real_cpu.write_queue();
        if (!write_queue.enqueue(0x00000104U, 0x11111111U) ||
            !write_queue.enqueue(0x00000140U, 0x22222222U) ||
            !write_queue.enqueue(0x00000130U, 0x33333333U) ||
            !write_queue.enqueue(0x00000200U, 0x44444444U) ||
            write_queue.size() != CpuWriteQueue::capacity)
            return false;

        CpuInternalMemoryState real_state{};
        const CpuInternalMemoryRequest real_request{
            ram_address, 4U, CpuInternalMemoryRegion::main_ram};
        if (!begin_cpu_internal_memory_transaction(real_request, real_state))
            return false;

        const auto synchronize_real_irq = [&]() noexcept {
            constexpr std::size_t cause_register = 13U;
            constexpr std::uint32_t cause_ip2 = 1U << 10U;
            auto cause = real_cpu.read_cop0(cause_register);
            if (real_bus.interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            real_cpu.write_cop0(cause_register, cause);
        };

        auto step_result = step_cpu_internal_memory_transaction(
            &real_context, psx_bus_grant_check, psx_bus_prepare_read,
            psx_bus_internal_reader, real_state, real_bus, real_cpu,
            real_scheduler, synchronize_real_irq);

        // W-buffer preparation owns the DMA wait and three FIFO retirements:
        // six DMA wait cycles plus one retirement cycle for each committed
        // entry. The driver's later RAM grant check therefore sees the bus free.
        if (step_result != CpuInternalMemoryStepResult::completed ||
            real_context.prepare_calls != 1U || real_context.grant_checks != 1U ||
            real_context.reads != 1U || write_queue.size() != 1U ||
            write_queue.front() == nullptr ||
            write_queue.front()->address != 0x00000200U ||
            real_scheduler.ledger().total_cycles != 9U ||
            real_scheduler.ledger().bus_cycles != 9U ||
            real_scheduler.ledger().hilo_cycles != 9U ||
            real_scheduler.ledger().irq_sync_points != 9U)
            return false;

        // The live Timer 0/1/2 counters must continue through the eager
        // DMA/W-buffer preparation clocks. Their IRQ lines are synchronized
        // into COP0 Cause.IP2 by the same scheduler before the RAM sample.
        constexpr std::size_t cause_register = 13U;
        constexpr std::uint32_t cause_ip2 = 1U << 10U;
        for (const auto timer_base : timer_bases) {
            std::uint16_t timer_mode = 0U;
            if (real_bus.read16(timer_base + 4U, timer_mode) !=
                    MemoryAccess::success ||
                (timer_mode & TimerController::mode_reached_target) == 0U)
                return false;
        }
        if (!real_bus.interrupts().pending() ||
            (real_cpu.read_cop0(cause_register) & cause_ip2) == 0U)
            return false;

        std::uint32_t committed_first = 0U;
        std::uint32_t committed_interleaved = 0U;
        std::uint32_t committed_last_conflict = 0U;
        if (real_bus.read32(0x00000104U, committed_first) != MemoryAccess::success ||
            real_bus.read32(0x00000140U, committed_interleaved) != MemoryAccess::success ||
            real_bus.read32(0x00000130U, committed_last_conflict) != MemoryAccess::success ||
            committed_first != 0x11111111U ||
            committed_interleaved != 0x22222222U ||
            committed_last_conflict != 0x33333333U)
            return false;

        if (!consume_cpu_internal_memory_transaction(result, real_state) ||
            result.value != expected_value ||
            result.request.virtual_address != ram_address)
            return false;

        // KSEG1 reads retain the legacy full-W-buffer drain rule, including
        // stores in unrelated 64-byte regions.
        if (!write_queue.enqueue(0x00000300U, 0x55555555U) ||
            !write_queue.enqueue(0x00000500U, 0x66666666U))
            return false;
        const auto cycles_before_kseg1 = real_scheduler.ledger().total_cycles;
        if (!begin_cpu_internal_memory_transaction(
                CpuInternalMemoryRequest{0xA0000100U, 4U,
                    CpuInternalMemoryRegion::main_ram}, real_state))
            return false;
        const auto kseg1_step = step_cpu_internal_memory_transaction(
            &real_context, psx_bus_grant_check, psx_bus_prepare_read,
            psx_bus_internal_reader, real_state, real_bus, real_cpu,
            real_scheduler, synchronize_real_irq);
        if (kseg1_step != CpuInternalMemoryStepResult::completed ||
            write_queue.size() != 0U ||
            real_scheduler.ledger().total_cycles != cycles_before_kseg1 + 3U ||
            !consume_cpu_internal_memory_transaction(result, real_state) ||
            result.value != expected_value)
            return false;

        std::uint32_t kseg1_first = 0U;
        std::uint32_t kseg1_second = 0U;
        std::uint32_t kseg1_older_unrelated = 0U;
        if (real_bus.read32(0x00000300U, kseg1_first) != MemoryAccess::success ||
            real_bus.read32(0x00000500U, kseg1_second) != MemoryAccess::success ||
            real_bus.read32(0x00000200U, kseg1_older_unrelated) != MemoryAccess::success ||
            kseg1_first != 0x55555555U || kseg1_second != 0x66666666U ||
            kseg1_older_unrelated != 0x44444444U)
            return false;

        std::uint32_t otc_word = 0U;
        if (real_bus.read32(otc_destination, otc_word) !=
                MemoryAccess::success ||
            otc_word != otc_destination - 4U)
            return false;

        // A real scratchpad read uses GuestMemory's accepted KSEG0 mapping
        // and does not consult the DMA grant callback.
        constexpr std::uint32_t scratchpad_address = 0x9F800080U;
        constexpr std::uint32_t scratchpad_value = 0xA55A1234U;
        if (real_bus.write32(scratchpad_address, scratchpad_value) !=
            MemoryAccess::success) return false;
        const auto prepares_before_scratchpad = real_context.prepare_calls;
        const auto grants_before_scratchpad = real_context.grant_checks;
        const auto real_cycles_before_scratchpad = real_scheduler.ledger().total_cycles;
        if (!begin_cpu_internal_memory_transaction(
                CpuInternalMemoryRequest{scratchpad_address, 4U,
                    CpuInternalMemoryRegion::scratchpad}, real_state) ||
            step_cpu_internal_memory_transaction(
                &real_context, psx_bus_grant_check, psx_bus_prepare_read, psx_bus_internal_reader,
                real_state, real_bus, real_cpu, real_scheduler,
                synchronize_real_irq) != CpuInternalMemoryStepResult::completed ||
            real_context.prepare_calls != prepares_before_scratchpad + 1U ||
            real_context.grant_checks != grants_before_scratchpad ||
            real_scheduler.ledger().total_cycles != real_cycles_before_scratchpad ||
            !consume_cpu_internal_memory_transaction(result, real_state) ||
            result.value != scratchpad_value)
            return false;
    }

    // A real deferred RAM wait advances all three live timers and synchronizes
    // their combined IRQ line into COP0 before the transaction is resumed.
    {
        PsxBus wait_bus{};
        CpuState wait_cpu{};
        CpuSharedClockScheduler wait_scheduler{};
        PsxBusReadContext wait_context{&wait_bus, &wait_cpu, &wait_scheduler};
        constexpr std::uint32_t ram_address = 0x80000180U;
        constexpr std::uint32_t expected_value = 0x2468ACE0U;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        wait_bus.interrupts().write_mask(timer_irq_mask);
        for (const auto timer_base : timer_bases) {
            if (wait_bus.write16(timer_base + 4U, timer_irq_mode) !=
                    MemoryAccess::success ||
                wait_bus.write16(timer_base + 8U, 1U) != MemoryAccess::success)
                return false;
        }
        if (wait_bus.write32(ram_address, expected_value) != MemoryAccess::success ||
            wait_bus.write32(dma_dpcr, 0U) != MemoryAccess::success ||
            wait_bus.write32(dma_madr, 0x00004000U) != MemoryAccess::success ||
            wait_bus.write32(dma_bcr, 64U) != MemoryAccess::success ||
            wait_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
            wait_bus.write32(dma_dpcr, 0x08000000U) != MemoryAccess::success ||
            wait_bus.cpu_bus_available())
            return false;

        CpuInternalMemoryState wait_state{};
        if (!begin_cpu_internal_memory_transaction(
                CpuInternalMemoryRequest{ram_address, 4U,
                    CpuInternalMemoryRegion::main_ram}, wait_state))
            return false;
        const auto synchronize_wait_irq = [&]() noexcept {
            constexpr std::size_t cause_register = 13U;
            constexpr std::uint32_t cause_ip2 = 1U << 10U;
            auto cause = wait_cpu.read_cop0(cause_register);
            if (wait_bus.interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            wait_cpu.write_cop0(cause_register, cause);
        };
        if (step_cpu_internal_memory_transaction(
                &wait_context, psx_bus_grant_check, psx_bus_prepare_read,
                psx_bus_internal_reader, wait_state, wait_bus, wait_cpu,
                wait_scheduler, synchronize_wait_irq) !=
                CpuInternalMemoryStepResult::waiting ||
            wait_state.phase != CpuInternalMemoryPhase::waiting ||
            wait_context.prepare_calls != 1U || wait_context.grant_checks != 1U ||
            wait_context.reads != 0U ||
            wait_scheduler.ledger().total_cycles != 1U ||
            wait_scheduler.ledger().bus_cycles != 1U ||
            wait_scheduler.ledger().hilo_cycles != 1U ||
            wait_scheduler.ledger().irq_sync_points != 1U)
            return false;
        for (const auto timer_base : timer_bases) {
            std::uint16_t timer_mode = 0U;
            if (wait_bus.read16(timer_base + 4U, timer_mode) !=
                    MemoryAccess::success ||
                (timer_mode & TimerController::mode_reached_target) == 0U)
                return false;
        }
        constexpr std::size_t cause_register = 13U;
        constexpr std::uint32_t cause_ip2 = 1U << 10U;
        if (!wait_bus.interrupts().pending() ||
            (wait_cpu.read_cop0(cause_register) & cause_ip2) == 0U)
            return false;
    }

    // Differential oracle: the live deferred RAM wait must expose the same
    // DMA6 OTC, timer, RAM and IRQ state as a synchronous bus advanced by the
    // exact same number of clocks. Compare every wait boundary, not just the
    // final load value. This remains a driver-level test, not interpreter
    // integration.
    {
        auto reference_bus = std::make_unique<PsxBus>();
        auto deferred_bus = std::make_unique<PsxBus>();
        CpuState reference_cpu{};
        CpuState deferred_cpu{};
        CpuSharedClockScheduler deferred_scheduler{};
        PsxBusReadContext deferred_context{
            deferred_bus.get(), &deferred_cpu, &deferred_scheduler};
        constexpr std::uint32_t ram_address = 0x80000180U;
        constexpr std::uint32_t expected_value = 0x6A09E667U;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t dma_dicr = 0x1F8010F4U;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));
        constexpr std::uint32_t cause_register = 13U;
        constexpr std::uint32_t cause_ip2 = 1U << 10U;

        reference_bus->interrupts().write_mask(timer_irq_mask);
        deferred_bus->interrupts().write_mask(timer_irq_mask);
        for (const auto timer_base : timer_bases) {
            for (auto* target : {reference_bus.get(), deferred_bus.get()}) {
                if (target->write16(timer_base + 4U, timer_irq_mode) !=
                        MemoryAccess::success ||
                    target->write16(timer_base + 8U, 3U) != MemoryAccess::success)
                    return false;
            }
        }
        for (auto* target : {reference_bus.get(), deferred_bus.get()}) {
            if (target->write32(ram_address, expected_value) != MemoryAccess::success ||
                target->write32(dma_dpcr, 0U) != MemoryAccess::success ||
                target->write32(dma_madr, 0x00004000U) != MemoryAccess::success ||
                target->write32(dma_bcr, 64U) != MemoryAccess::success ||
                target->write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
                target->write32(dma_dpcr, 0x08000000U) != MemoryAccess::success ||
                target->cpu_bus_available())
                return false;
        }

        CpuInternalMemoryState deferred_state{};
        if (!begin_cpu_internal_memory_transaction(
                CpuInternalMemoryRequest{ram_address, 4U,
                    CpuInternalMemoryRegion::main_ram}, deferred_state))
            return false;

        const auto synchronize_deferred_irq = [&]() noexcept {
            auto cause = deferred_cpu.read_cop0(cause_register);
            if (deferred_bus->interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            deferred_cpu.write_cop0(cause_register, cause);
        };
        const auto synchronize_reference_irq = [&]() noexcept {
            auto cause = reference_cpu.read_cop0(cause_register);
            if (reference_bus->interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            reference_cpu.write_cop0(cause_register, cause);
        };

        const auto states_match = [&]() noexcept {
            if (reference_bus->interrupts().status() != deferred_bus->interrupts().status() ||
                reference_bus->interrupts().pending() != deferred_bus->interrupts().pending() ||
                reference_bus->cpu_bus_available() != deferred_bus->cpu_bus_available() ||
                ((reference_cpu.read_cop0(cause_register) & cause_ip2) !=
                    (deferred_cpu.read_cop0(cause_register) & cause_ip2)))
                return false;

            for (const auto timer_base : timer_bases) {
                std::uint16_t reference_counter = 0U;
                std::uint16_t deferred_counter = 0U;
                std::uint16_t reference_mode = 0U;
                std::uint16_t deferred_mode = 0U;
                if (reference_bus->read16(timer_base, reference_counter) != MemoryAccess::success ||
                    deferred_bus->read16(timer_base, deferred_counter) != MemoryAccess::success ||
                    reference_bus->read16(timer_base + 4U, reference_mode) != MemoryAccess::success ||
                    deferred_bus->read16(timer_base + 4U, deferred_mode) != MemoryAccess::success ||
                    reference_counter != deferred_counter || reference_mode != deferred_mode)
                    return false;
            }

            constexpr std::array<std::uint32_t, 5U> dma_registers{
                dma_madr, dma_bcr, dma_chcr, dma_dpcr, dma_dicr};
            for (const auto address : dma_registers) {
                std::uint32_t reference_value = 0U;
                std::uint32_t deferred_value = 0U;
                if (reference_bus->read32(address, reference_value) != MemoryAccess::success ||
                    deferred_bus->read32(address, deferred_value) != MemoryAccess::success ||
                    reference_value != deferred_value)
                    return false;
            }

            std::uint32_t reference_ram = 0U;
            std::uint32_t deferred_ram = 0U;
            if (reference_bus->read32(ram_address, reference_ram) != MemoryAccess::success ||
                deferred_bus->read32(ram_address, deferred_ram) != MemoryAccess::success ||
                reference_ram != deferred_ram || reference_ram != expected_value)
                return false;

            for (std::uint32_t word = 0U; word < 64U; ++word) {
                const auto address = 0x00004000U - word * 4U;
                std::uint32_t reference_word = 0U;
                std::uint32_t deferred_word = 0U;
                if (reference_bus->read32(address, reference_word) != MemoryAccess::success ||
                    deferred_bus->read32(address, deferred_word) != MemoryAccess::success ||
                    reference_word != deferred_word)
                    return false;
            }
            return true;
        };

        std::uint32_t wait_cycles = 0U;
        bool completed = false;
        for (std::uint32_t attempt = 0U; attempt < 512U; ++attempt) {
            const auto step = step_cpu_internal_memory_transaction(
                &deferred_context, psx_bus_grant_check, psx_bus_prepare_read,
                psx_bus_internal_reader, deferred_state, *deferred_bus,
                deferred_cpu, deferred_scheduler, synchronize_deferred_irq);
            if (step == CpuInternalMemoryStepResult::waiting) {
                if (deferred_state.phase != CpuInternalMemoryPhase::waiting ||
                    deferred_context.reads != 0U)
                    return false;
                reference_bus->advance_cpu_cycles(1U);
                synchronize_reference_irq();
                ++wait_cycles;
            } else if (step == CpuInternalMemoryStepResult::completed) {
                if (deferred_state.phase != CpuInternalMemoryPhase::completed ||
                    deferred_context.reads != 1U)
                    return false;
                completed = true;
            } else {
                return false;
            }

            if (!states_match()) return false;
            if (completed) break;
        }

        if (!completed || wait_cycles == 0U ||
            deferred_scheduler.ledger().total_cycles != wait_cycles ||
            deferred_scheduler.ledger().bus_cycles != wait_cycles ||
            deferred_scheduler.ledger().hilo_cycles != wait_cycles ||
            deferred_scheduler.ledger().irq_sync_points != wait_cycles)
            return false;

        CpuInternalMemoryResult deferred_result{};
        if (!consume_cpu_internal_memory_transaction(deferred_result, deferred_state) ||
            deferred_result.value != expected_value ||
            deferred_result.request.virtual_address != ram_address)
            return false;

        // Continue from the completed deferred wait through a mixed cycle
        // budget: bus-only clocks model a newly-started HI/LO operation,
        // followed by ordinary instruction clocks. The direct reference
        // advances the same live devices without using the scheduler.
        if (!deferred_scheduler.advance_bus_cycles(
                *deferred_bus, 3U, synchronize_deferred_irq))
            return false;
        reference_bus->advance_cpu_cycles(3U);
        synchronize_reference_irq();
        if (!states_match()) return false;

        if (!deferred_scheduler.advance_cycles(
                *deferred_bus, deferred_cpu, 4U, synchronize_deferred_irq))
            return false;
        reference_bus->advance_cpu_cycles(4U);
        reference_cpu.advance_hilo_cycles(4U);
        synchronize_reference_irq();
        if (!states_match()) return false;

        const auto& mixed_ledger = deferred_scheduler.ledger();
        if (mixed_ledger.total_cycles != wait_cycles + 7U ||
            mixed_ledger.bus_cycles != wait_cycles + 7U ||
            mixed_ledger.hilo_cycles != wait_cycles + 4U ||
            mixed_ledger.irq_sync_points != wait_cycles + 7U)
            return false;
    }

    return true;
}
