#include <nemesis/mips/cpu_internal_memory_cycle_driver.hpp>

#include <array>
#include <cstdint>

namespace {

struct DriverProbe final {
    bool bus_available{};
    bool reader_succeeds{true};
    std::uint32_t grant_checks{};
    std::uint32_t reads{};
    std::uint32_t value{0x13579BDFU};
    std::array<std::uint8_t, 16U> events{};
    std::uint32_t event_count{};

    auto record(std::uint8_t event) noexcept -> void {
        if (event_count < events.size()) events[event_count++] = event;
    }
};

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
            &probe, check_internal_memory_grant, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::waiting ||
        state.phase != CpuInternalMemoryPhase::waiting ||
        probe.grant_checks != 1U || probe.reads != 0U ||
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
            &probe, check_internal_memory_grant, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        state.phase != CpuInternalMemoryPhase::completed ||
        probe.grant_checks != 2U || probe.reads != 1U ||
        probe.event_count != 3U)
        return false;

    CpuInternalMemoryResult result{};
    if (!consume_cpu_internal_memory_transaction(result, state) ||
        result.value != (probe.value ^ ram_request.virtual_address) ||
        result.request.region != CpuInternalMemoryRegion::main_ram)
        return false;

    // Once granted, a side-effect-free reader failure can be retried without
    // querying arbitration again or advancing the shared clock.
    if (!begin_cpu_internal_memory_transaction(ram_request, state))
        return false;
    probe.reader_succeeds = false;
    const auto checks_before_failure = probe.grant_checks;
    const auto cycles_before_failure = scheduler.ledger().total_cycles;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::sample_failed ||
        state.phase != CpuInternalMemoryPhase::granted ||
        probe.grant_checks != checks_before_failure + 1U ||
        scheduler.ledger().total_cycles != cycles_before_failure)
        return false;
    probe.reader_succeeds = true;
    if (step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, read_internal_memory,
            state, bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.grant_checks != checks_before_failure + 1U ||
        !consume_cpu_internal_memory_transaction(result, state))
        return false;

    // Valid scratchpad mappings are CPU-private: no DMA grant query and no
    // shared wait cycle. KSEG1 aliases and cross-boundary requests fail closed.
    const CpuInternalMemoryRequest scratchpad_request{
        0x9F800040U, 2U, CpuInternalMemoryRegion::scratchpad};
    const auto checks_before_scratchpad = probe.grant_checks;
    const auto cycles_before_scratchpad = scheduler.ledger().total_cycles;
    if (!begin_cpu_internal_memory_transaction(scratchpad_request, state) ||
        step_cpu_internal_memory_transaction(
            &probe, check_internal_memory_grant, read_internal_memory,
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
    if (cpu_internal_memory_request_matches_mapping(invalid_kseg1_scratchpad) ||
        cpu_internal_memory_request_matches_mapping(crossing_scratchpad) ||
        cpu_internal_memory_request_matches_mapping(crossing_ram) ||
        cpu_internal_memory_request_matches_mapping(
            CpuInternalMemoryRequest{0x80000000U, 4U,
                CpuInternalMemoryRegion::scratchpad}))
        return false;

    // A RAM transaction cannot run without an explicit existing-arbiter
    // callback; it must not silently become an unconditional grant.
    if (!begin_cpu_internal_memory_transaction(ram_request, state) ||
        step_cpu_internal_memory_transaction(
            &probe, nullptr, read_internal_memory, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::invalid_request)
        return false;

    return true;
}
