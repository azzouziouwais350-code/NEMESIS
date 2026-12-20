#pragma once

#include <nemesis/mips/cpu_load_transaction.hpp>

#include <cstdint>

namespace nemesis::mips {

// Persistent owner for one CPU load from issue through bus waveform and
// architectural result consumption. This orchestration primitive performs
// no memory access, instruction fetch/decode, or peripheral clock advancement.
struct CpuLoadDispatcherState final {
    CpuMemoryLoadState memory{};
    CpuLoadTransactionState bus{};
    ExternalBusTransactionSession session{};
};

[[nodiscard]] constexpr auto begin_cpu_load_dispatch(
    const CpuMemoryLoadRequest& request,
    const ExternalBusTransactionPlan& plan,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (state.session.active ||
        state.memory.phase != CpuMemoryOperationPhase::idle ||
        state.bus.phase != CpuLoadTransactionPhase::idle)
        return false;
    CpuLoadDispatcherState next{};
    if (!begin_cpu_memory_load_pipeline(
            request, plan, next.memory, next.bus))
        return false;
    state = next;
    return true;
}

// The caller must first obtain a CPU grant from the shared arbiter. The
// architectural continuation and bus transaction become pending together.
[[nodiscard]] constexpr auto start_cpu_load_dispatch_session(
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (state.memory.phase != CpuMemoryOperationPhase::issued ||
        state.bus.phase != CpuLoadTransactionPhase::issued ||
        state.session.active)
        return false;

    auto next = state;
    if (!begin_cpu_load_transaction_session(
            arbiter, plan, timing, next.bus, next.session) ||
        !mark_cpu_memory_load_pipeline_pending(next.memory, next.bus))
        return false;
    state = next;
    return true;
}

// Captures one assembled read value while the final data strobe is active.
// The caller remains responsible for the hardware-qualified sampling edge;
// this helper only enforces phase, direction, final-strobe identity and
// exactly-once capture.
[[nodiscard]] constexpr auto sample_cpu_load_dispatch(
    std::uint32_t sampled_value,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (!state.session.active ||
        state.session.owner != ExternalBusOwner::cpu ||
        state.session.waveform.phase != ExternalBusWaveformPhase::active_strobe ||
        state.session.waveform.strobe_index + 1U !=
            state.session.waveform.strobe_count_snapshot ||
        state.session.waveform.direction_snapshot != ExternalBusDirection::read ||
        state.memory.phase != CpuMemoryOperationPhase::pending ||
        state.bus.phase != CpuLoadTransactionPhase::granted)
        return false;
    auto next_bus = state.bus;
    if (!sample_cpu_memory_load_pipeline(
            sampled_value, state.memory, next_bus))
        return false;
    state.bus = next_bus;
    return true;
}

// Perform the actual read callback only on the final active read strobe.
// Unlike sample_cpu_load_dispatch(), this entry point validates the arbiter,
// immutable transaction plan, timing snapshot, active strobe and correlated
// architectural continuation before invoking the callback. A rejected
// preflight never touches the device. The callback's false-return contract is
// inherited from read_cpu_memory_load_pipeline_at_active_strobe: it must mean
// no externally visible read-side effect occurred.
[[nodiscard]] constexpr auto read_cpu_load_dispatch_at_active_strobe(
    void* context,
    CpuLoadSampleReader reader,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (reader == nullptr || !state.session.active ||
        state.session.owner != ExternalBusOwner::cpu ||
        !state.session.waveform.active ||
        state.session.waveform.phase != ExternalBusWaveformPhase::active_strobe ||
        state.session.waveform.direction_snapshot != ExternalBusDirection::read ||
        state.session.waveform.strobe_count_snapshot == 0U ||
        state.session.waveform.strobe_index + 1U !=
            state.session.waveform.strobe_count_snapshot ||
        state.memory.phase != CpuMemoryOperationPhase::pending ||
        state.bus.phase != CpuLoadTransactionPhase::granted)
        return false;

    auto next_bus = state.bus;
    if (!read_cpu_memory_load_pipeline_at_active_strobe(
            context, reader, arbiter, plan, timing, state.session,
            state.memory, next_bus))
        return false;
    state.bus = next_bus;
    return true;
}

// A read can be sampled before the waveform's final release. Continue stepping
// after sampling, and release ownership only at the waveform boundary.
[[nodiscard]] constexpr auto advance_cpu_load_dispatch_one_cycle(
    ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (!state.session.active ||
        state.session.owner != ExternalBusOwner::cpu ||
        (state.bus.phase != CpuLoadTransactionPhase::granted &&
         state.bus.phase != CpuLoadTransactionPhase::sampled))
        return false;
    auto next_arbiter = arbiter;
    auto next_session = state.session;
    if (!advance_external_bus_transaction_session_one_cycle(
            next_arbiter, plan, timing, next_session))
        return false;
    arbiter = next_arbiter;
    state.session = next_session;
    return true;
}

// Complete only after the waveform has released the bus and exactly one
// sample has been captured. The operation-specific transform is supplied.
[[nodiscard]] constexpr auto complete_cpu_load_dispatch(
    std::uint32_t transformed_value,
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (state.session.active ||
        state.session.waveform.phase != ExternalBusWaveformPhase::complete ||
        state.bus.phase != CpuLoadTransactionPhase::sampled ||
        !state.bus.sample_valid ||
        state.memory.phase != CpuMemoryOperationPhase::pending)
        return false;

    auto next_bus = state.bus;
    auto next_memory = state.memory;
    if (!complete_cpu_load_transaction(next_bus) ||
        !complete_cpu_memory_load_pipeline(
            transformed_value, next_memory, next_bus))
        return false;
    state.bus = next_bus;
    state.memory = next_memory;
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_load_dispatch(
    CpuLoadDispatcherState& state,
    CpuMemoryLoadPipelineResult& output) noexcept -> bool {
    if (state.session.active ||
        !consume_cpu_memory_load_pipeline(
            state.memory, state.bus, output))
        return false;
    state.session = {};
    return true;
}

// A not-yet-started dispatcher can be cancelled as a pair. An active waveform
// must first reach a legal bus boundary; it is never silently abandoned.
[[nodiscard]] constexpr auto cancel_unstarted_cpu_load_dispatch(
    CpuLoadDispatcherState& state) noexcept -> bool {
    if (state.session.active ||
        (state.memory.phase != CpuMemoryOperationPhase::issued &&
         state.memory.phase != CpuMemoryOperationPhase::pending) ||
        (state.bus.phase != CpuLoadTransactionPhase::issued &&
         state.bus.phase != CpuLoadTransactionPhase::granted))
        return false;
    return cancel_cpu_memory_load_pipeline(state.memory, state.bus);
}

} // namespace nemesis::mips
