#include <nemesis/mips/cpu_internal_memory_transaction.hpp>

#include <cstdint>

namespace {

struct InternalReadProbe final {
    std::uint32_t calls{};
    std::uint32_t value{};
    bool succeeds{true};
};

auto read_internal_memory(
    void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request,
    std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<InternalReadProbe*>(context);
    ++probe.calls;
    if (!probe.succeeds) return false;
    value = probe.value ^ request.virtual_address;
    return true;
}

} // namespace

auto test_cpu_internal_memory_transaction() -> bool {
    using namespace nemesis::mips;

    CpuInternalMemoryState state{};
    const CpuInternalMemoryRequest ram_request{
        0x80001234U, 4U, CpuInternalMemoryRegion::main_ram};
    if (!cpu_internal_memory_request_is_valid(ram_request) ||
        !begin_cpu_internal_memory_transaction(ram_request, state) ||
        state.phase != CpuInternalMemoryPhase::issued ||
        state.request.virtual_address != ram_request.virtual_address ||
        !mark_cpu_internal_memory_waiting(state) ||
        state.phase != CpuInternalMemoryPhase::waiting ||
        !grant_cpu_internal_memory_transaction(state) ||
        state.phase != CpuInternalMemoryPhase::granted)
        return false;

    InternalReadProbe probe{0U, 0xA5A55A5AU, true};
    if (!sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, state) ||
        probe.calls != 1U ||
        state.phase != CpuInternalMemoryPhase::sampled ||
        !state.sample_valid ||
        state.sampled_value != (0xA5A55A5AU ^ ram_request.virtual_address))
        return false;

    // Sampling is exactly once: repeated sampling and re-grant are rejected.
    if (sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, state) ||
        grant_cpu_internal_memory_transaction(state) ||
        probe.calls != 1U ||
        !complete_cpu_internal_memory_transaction(state) ||
        state.phase != CpuInternalMemoryPhase::completed)
        return false;

    CpuInternalMemoryResult result{};
    if (!consume_cpu_internal_memory_transaction(result, state) ||
        result.request.virtual_address != ram_request.virtual_address ||
        result.request.region != CpuInternalMemoryRegion::main_ram ||
        result.request.transfer_bytes != 4U ||
        result.value != (0xA5A55A5AU ^ ram_request.virtual_address) ||
        state.phase != CpuInternalMemoryPhase::idle ||
        consume_cpu_internal_memory_transaction(result, state))
        return false;

    // Scratchpad is represented as a separate backend region, but uses the
    // same lifecycle and never receives external-device timing parameters.
    const CpuInternalMemoryRequest scratchpad_request{
        0x9F800040U, 2U, CpuInternalMemoryRegion::scratchpad};
    if (!begin_cpu_internal_memory_transaction(scratchpad_request, state) ||
        !grant_cpu_internal_memory_transaction(state))
        return false;
    probe = {0U, 0x12345678U, true};
    if (!sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, state) ||
        !complete_cpu_internal_memory_transaction(state) ||
        !consume_cpu_internal_memory_transaction(result, state) ||
        result.request.region != CpuInternalMemoryRegion::scratchpad ||
        result.request.transfer_bytes != 2U ||
        probe.calls != 1U)
        return false;

    // A failed reader leaves the request granted and unsampled. Retry is
    // permitted only because this internal-memory reader promises no side
    // effects on failure.
    if (!begin_cpu_internal_memory_transaction(ram_request, state) ||
        !grant_cpu_internal_memory_transaction(state))
        return false;
    probe = {0U, 0xCAFEBABEU, false};
    if (sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, state) ||
        probe.calls != 1U || state.phase != CpuInternalMemoryPhase::granted ||
        state.sample_valid)
        return false;
    probe.succeeds = true;
    if (!sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, state) ||
        probe.calls != 2U ||
        !complete_cpu_internal_memory_transaction(state) ||
        !consume_cpu_internal_memory_transaction(result, state))
        return false;

    // Pre-sample cancellation is legal at each non-sampled phase.
    if (!begin_cpu_internal_memory_transaction(ram_request, state) ||
        !cancel_unstarted_cpu_internal_memory_transaction(state) ||
        state.phase != CpuInternalMemoryPhase::idle ||
        !begin_cpu_internal_memory_transaction(ram_request, state) ||
        !mark_cpu_internal_memory_waiting(state) ||
        !cancel_unstarted_cpu_internal_memory_transaction(state) ||
        !begin_cpu_internal_memory_transaction(ram_request, state) ||
        !grant_cpu_internal_memory_transaction(state) ||
        !cancel_unstarted_cpu_internal_memory_transaction(state) ||
        state.phase != CpuInternalMemoryPhase::idle)
        return false;

    // Invalid requests and illegal lifecycle transitions are rejected.
    CpuInternalMemoryState malformed_state{};
    malformed_state.phase = CpuInternalMemoryPhase::granted;
    malformed_state.request = ram_request;
    malformed_state.sample_valid = true;
    if (cpu_internal_memory_state_is_coherent(malformed_state) ||
        grant_cpu_internal_memory_transaction(malformed_state) ||
        sample_cpu_internal_memory_transaction(
            &probe, read_internal_memory, malformed_state))
        return false;

    CpuInternalMemoryState invalid_phase_state{};
    invalid_phase_state.phase = static_cast<CpuInternalMemoryPhase>(0xFFU);
    if (cpu_internal_memory_state_is_coherent(invalid_phase_state) ||
        begin_cpu_internal_memory_transaction(ram_request, invalid_phase_state))
        return false;

    const CpuInternalMemoryRequest invalid_region{
        0x1F800000U, 4U, CpuInternalMemoryRegion::none};
    const CpuInternalMemoryRequest unknown_region{
        0x1F800000U, 4U, static_cast<CpuInternalMemoryRegion>(0xFFU)};
    const CpuInternalMemoryRequest invalid_width{
        0x00001000U, 3U, CpuInternalMemoryRegion::main_ram};
    if (cpu_internal_memory_request_is_valid(unknown_region) ||
        begin_cpu_internal_memory_transaction(invalid_region, state) ||
        begin_cpu_internal_memory_transaction(unknown_region, state) ||
        begin_cpu_internal_memory_transaction(invalid_width, state) ||
        mark_cpu_internal_memory_waiting(state) ||
        grant_cpu_internal_memory_transaction(state) ||
        complete_cpu_internal_memory_transaction(state))
        return false;

    return true;
}
