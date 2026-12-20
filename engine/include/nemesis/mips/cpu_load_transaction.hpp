#pragma once

#include <nemesis/mips/external_bus_transaction.hpp>
#include <nemesis/mips/cpu_memory_operation.hpp>

#include <cstdint>

namespace nemesis::mips {

// This lifecycle is deliberately separate from CpuState's architectural
// one-instruction load delay. It records when a bus result is sampled and
// completed; it does not perform memory access, arbitration, or clock work.
enum class CpuLoadTransactionPhase : std::uint8_t {
    idle,
    issued,
    granted,
    sampled,
    completed
};

struct CpuLoadTransactionRequest final {
    std::uint32_t virtual_address{};
    std::uint32_t physical_address{};
    std::uint32_t destination_value_before{};
    std::uint8_t destination_register{};
    ExternalBusTransferWidth transfer_width{ExternalBusTransferWidth::bits32};
    // LWL/LWR merge with the old rt value; retain it across the transfer.
    bool merges_destination{};
};

struct CpuLoadTransactionState final {
    CpuLoadTransactionPhase phase{CpuLoadTransactionPhase::idle};
    CpuLoadTransactionRequest request{};
    std::uint32_t sampled_value{};
    bool sample_valid{};
};

struct CpuLoadTransactionResult final {
    std::uint8_t destination_register{};
    std::uint32_t value{};
    std::uint32_t destination_value_before{};
    bool merges_destination{};
};

[[nodiscard]] constexpr auto begin_cpu_load_transaction(
    const CpuLoadTransactionRequest& request,
    CpuLoadTransactionState& state) noexcept -> bool {
    const auto width = static_cast<std::uint8_t>(request.transfer_width);
    if (state.phase != CpuLoadTransactionPhase::idle ||
        request.destination_register >= 32U ||
        (width != 8U && width != 16U && width != 32U))
        return false;

    CpuLoadTransactionState next{};
    next.phase = CpuLoadTransactionPhase::issued;
    next.request = request;
    state = next;
    return true;
}

// Convert a fully captured CPU memory-load request plus a resolved
// external-bus plan into the bus-side load lifecycle. The plan is authoritative
// for the physical address and access width; no memory read or bus grant occurs.
[[nodiscard]] constexpr auto begin_cpu_load_transaction_from_memory_request(
    const CpuMemoryLoadRequest& memory_request,
    const ExternalBusTransactionPlan& plan,
    CpuLoadTransactionState& state) noexcept -> bool {
    if (plan.request.master != ExternalBusMaster::cpu ||
        plan.request.intent != ExternalBusIntent::data_read ||
        plan.request.direction != ExternalBusDirection::read ||
        plan.request.virtual_address != memory_request.virtual_address ||
        plan.request.transfer_width !=
            (memory_request.transfer_bytes == 1U
                ? ExternalBusTransferWidth::bits8
                : memory_request.transfer_bytes == 2U
                    ? ExternalBusTransferWidth::bits16
                    : memory_request.transfer_bytes == 4U
                        ? ExternalBusTransferWidth::bits32
                        : static_cast<ExternalBusTransferWidth>(0U)) ||
        memory_request.destination_register >= 32U)
        return false;

    const CpuLoadTransactionRequest request{
        memory_request.virtual_address,
        plan.request.physical_address,
        memory_request.destination_value_before,
        memory_request.destination_register,
        plan.request.transfer_width,
        memory_request.merges_destination
    };
    return begin_cpu_load_transaction(request, state);
}

// Atomically issue the architectural continuation and its matching bus
// transaction. Temporary states ensure a rejected plan cannot leave only one
// half of the operation active.
[[nodiscard]] constexpr auto begin_cpu_memory_load_pipeline(
    const CpuMemoryLoadRequest& memory_request,
    const ExternalBusTransactionPlan& plan,
    CpuMemoryLoadState& memory_state,
    CpuLoadTransactionState& bus_state) noexcept -> bool {
    if (memory_state.phase != CpuMemoryOperationPhase::idle ||
        bus_state.phase != CpuLoadTransactionPhase::idle)
        return false;

    CpuMemoryLoadState next_memory_state{};
    CpuLoadTransactionState next_bus_state{};
    if (!begin_cpu_memory_load(memory_request, next_memory_state) ||
        !begin_cpu_load_transaction_from_memory_request(
            memory_request, plan, next_bus_state))
        return false;

    memory_state = next_memory_state;
    bus_state = next_bus_state;
    return true;
}

[[nodiscard]] constexpr auto grant_cpu_load_transaction(
    CpuLoadTransactionState& state) noexcept -> bool {
    if (state.phase != CpuLoadTransactionPhase::issued)
        return false;
    state.phase = CpuLoadTransactionPhase::granted;
    return true;
}

// Bind a granted CPU data-read waveform to its issued architectural load.
// This is still a pure orchestration layer: it does not read PsxBus or choose
// the hardware sampling edge. All identity checks happen before either output
// state is changed.
[[nodiscard]] constexpr auto begin_cpu_load_transaction_session(
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadTransactionState& load,
    ExternalBusTransactionSession& session) noexcept -> bool {
    if (load.phase != CpuLoadTransactionPhase::issued ||
        arbiter.owner != ExternalBusOwner::cpu ||
        arbiter.dma_channel != 0xFFU ||
        plan.request.master != ExternalBusMaster::cpu ||
        plan.request.intent != ExternalBusIntent::data_read ||
        plan.request.direction != ExternalBusDirection::read ||
        plan.request.virtual_address != load.request.virtual_address ||
        plan.request.physical_address != load.request.physical_address ||
        plan.request.transfer_width != load.request.transfer_width ||
        session.active)
        return false;

    ExternalBusTransactionSession next_session{};
    if (!begin_external_bus_transaction_session(
            arbiter, plan, timing, next_session))
        return false;
    if (!grant_cpu_load_transaction(load))
        return false;
    session = next_session;
    return true;
}

// Advance only the granted bus waveform. Completion releases bus ownership,
// but intentionally leaves the load in GRANTED: the actual read value must be
// sampled by the future executor at a separately validated hardware edge.
[[nodiscard]] constexpr auto advance_cpu_load_transaction_session_one_cycle(
    ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadTransactionState& load,
    ExternalBusTransactionSession& session) noexcept -> bool {
    if (load.phase != CpuLoadTransactionPhase::granted ||
        session.owner != ExternalBusOwner::cpu)
        return false;
    return advance_external_bus_transaction_session_one_cycle(
        arbiter, plan, timing, session);
}

// The caller supplies the value at the hardware-qualified sampling edge.
// This helper enforces exactly-once capture but deliberately does not choose
// that edge or invoke the underlying memory/MMIO read.
[[nodiscard]] constexpr auto sample_cpu_load_transaction(
    std::uint32_t value,
    CpuLoadTransactionState& state) noexcept -> bool {
    if (state.phase != CpuLoadTransactionPhase::granted || state.sample_valid)
        return false;
    state.sampled_value = value;
    state.sample_valid = true;
    state.phase = CpuLoadTransactionPhase::sampled;
    return true;
}

// Capture a CPU load only while its matching CPU-owned read waveform is
// inside an active data strobe. The live bus executor remains responsible for
// invoking this helper on the hardware-qualified sampling edge; this helper
// prevents sampling before/after the strobe or against a stale/mutated plan.
[[nodiscard]] constexpr auto sample_cpu_load_transaction_at_active_strobe(
    std::uint32_t value,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    const ExternalBusTransactionSession& session,
    CpuLoadTransactionState& load) noexcept -> bool {
    if (load.phase != CpuLoadTransactionPhase::granted ||
        load.sample_valid ||
        !external_bus_session_matches_owner(arbiter, session) ||
        session.owner != ExternalBusOwner::cpu ||
        !session.waveform.active ||
        session.waveform.phase != ExternalBusWaveformPhase::active_strobe ||
        session.waveform.direction_snapshot != ExternalBusDirection::read ||
        !external_bus_strobe_timing_matches(
            session.waveform.timing_snapshot, timing) ||
        timing.direction != ExternalBusDirection::read ||
        plan.request.master != ExternalBusMaster::cpu ||
        plan.request.intent != ExternalBusIntent::data_read ||
        plan.request.direction != ExternalBusDirection::read ||
        plan.request.virtual_address != load.request.virtual_address ||
        plan.request.physical_address != load.request.physical_address ||
        plan.request.transfer_width != load.request.transfer_width ||
        session.waveform.strobe_count_snapshot != plan.strobe_count ||
        session.waveform.strobe_index >= plan.strobe_count ||
        session.waveform.request_snapshot.master != plan.request.master ||
        session.waveform.request_snapshot.intent != plan.request.intent ||
        session.waveform.request_snapshot.direction != plan.request.direction ||
        session.waveform.request_snapshot.region != plan.request.region ||
        session.waveform.request_snapshot.virtual_address !=
            plan.request.virtual_address ||
        session.waveform.request_snapshot.physical_address !=
            plan.request.physical_address ||
        session.waveform.request_snapshot.transfer_width !=
            plan.request.transfer_width ||
        session.waveform.request_snapshot.continues_sequential_burst !=
            plan.request.continues_sequential_burst)
        return false;

    const auto index = session.waveform.strobe_index;
    const auto& active = session.waveform.strobes_snapshot[index];
    const auto& expected = plan.strobes[index];
    if (active.byte_offset != expected.byte_offset ||
        active.payload_bits != expected.payload_bits ||
        active.kind != expected.kind)
        return false;

    return sample_cpu_load_transaction(value, load);
}

[[nodiscard]] constexpr auto complete_cpu_load_transaction(
    CpuLoadTransactionState& state) noexcept -> bool {
    if (state.phase != CpuLoadTransactionPhase::sampled || !state.sample_valid)
        return false;
    state.phase = CpuLoadTransactionPhase::completed;
    return true;
}

// Consuming the completed bus result is distinct from CpuState's architectural
// pending-load commit. The caller still applies the R3000A load-delay rule.
// Exception/reset handling may abandon an in-flight CPU load. This only
// discards the CPU-side result; it cannot roll back a read-side MMIO effect
// that has already occurred at the sampling edge.
[[nodiscard]] constexpr auto cancel_cpu_load_transaction(
    CpuLoadTransactionState& state) noexcept -> bool {
    // Once sampled, the read may already have consumed a FIFO or changed
    // device state. Keep the captured value until it is consumed or reset;
    // silently clearing it could cause a retry and duplicate the side effect.
    if (state.phase == CpuLoadTransactionPhase::idle || state.sample_valid ||
        state.phase == CpuLoadTransactionPhase::sampled ||
        state.phase == CpuLoadTransactionPhase::completed)
        return false;
    state = {};
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_load_transaction(
    CpuLoadTransactionState& state,
    CpuLoadTransactionResult& output) noexcept -> bool {
    if (state.phase != CpuLoadTransactionPhase::completed ||
        !state.sample_valid)
        return false;

    const CpuLoadTransactionResult result{
        state.request.destination_register,
        state.sampled_value,
        state.request.destination_value_before,
        state.request.merges_destination
    };
    output = result;
    state = {};
    return true;
}


struct CpuMemoryLoadPipelineResult final {
    CpuMemoryLoadResult memory{};
    CpuLoadTransactionResult bus{};
};

// Move the architectural continuation to pending only after the bus request
// has actually been granted. Both states are validated before publication.
[[nodiscard]] constexpr auto mark_cpu_memory_load_pipeline_pending(
    CpuMemoryLoadState& memory,
    const CpuLoadTransactionState& bus) noexcept -> bool {
    if (memory.phase != CpuMemoryOperationPhase::issued ||
        bus.phase != CpuLoadTransactionPhase::granted ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before != bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;
    auto next = memory;
    if (!mark_cpu_memory_load_pending(next)) return false;
    memory = next;
    return true;
}

// Capture the single value sampled by the bus executor. No memory read is
// performed here; duplicate samples and mismatched continuations are rejected.
[[nodiscard]] constexpr auto sample_cpu_memory_load_pipeline(
    std::uint32_t sampled_value,
    const CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus) noexcept -> bool {
    if (memory.phase != CpuMemoryOperationPhase::pending ||
        bus.phase != CpuLoadTransactionPhase::granted ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before != bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;
    auto next = bus;
    if (!sample_cpu_load_transaction(sampled_value, next)) return false;
    bus = next;
    return true;
}

// Waveform-qualified variant of pipeline sampling. It keeps the
// architectural continuation and bus-side sample correlated: a rejected
// strobe/plan or mismatched pending continuation leaves both states unchanged.
[[nodiscard]] constexpr auto sample_cpu_memory_load_pipeline_at_active_strobe(
    std::uint32_t value,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    const ExternalBusTransactionSession& session,
    const CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus) noexcept -> bool {
    if (memory.phase != CpuMemoryOperationPhase::pending ||
        bus.phase != CpuLoadTransactionPhase::granted ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before !=
            bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;

    auto next_bus = bus;
    if (!sample_cpu_load_transaction_at_active_strobe(
            value, arbiter, plan, timing, session, next_bus))
        return false;
    bus = next_bus;
    return true;
}

// A read callback is invoked only after the pending continuation and
// active-strobe identity have been validated. If it returns false, its
// contract requires that no externally visible read-side effect occurred.
using CpuLoadSampleReader = bool (*)(void*, std::uint32_t&) noexcept;

[[nodiscard]] constexpr auto read_cpu_memory_load_pipeline_at_active_strobe(
    void* context,
    CpuLoadSampleReader reader,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    const ExternalBusTransactionSession& session,
    const CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus) noexcept -> bool {
    if (reader == nullptr ||
        memory.phase != CpuMemoryOperationPhase::pending ||
        bus.phase != CpuLoadTransactionPhase::granted ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before !=
            bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;

    auto next_bus = bus;
    // Validate the entire waveform and continuation before touching MMIO.
    if (!sample_cpu_load_transaction_at_active_strobe(
            0U, arbiter, plan, timing, session, next_bus))
        return false;

    std::uint32_t sampled_value = 0U;
    if (!reader(context, sampled_value)) return false;
    next_bus.sampled_value = sampled_value;
    bus = next_bus;
    return true;
}

// Called after the bus waveform has finished and the bus transaction has
// entered completed. transformed_value is produced from the one captured
// sample by the operation-specific pure load transform.
[[nodiscard]] constexpr auto complete_cpu_memory_load_pipeline(
    std::uint32_t transformed_value,
    CpuMemoryLoadState& memory,
    const CpuLoadTransactionState& bus) noexcept -> bool {
    if (memory.phase != CpuMemoryOperationPhase::pending ||
        bus.phase != CpuLoadTransactionPhase::completed ||
        !bus.sample_valid ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before != bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;
    auto next = memory;
    if (!complete_cpu_memory_load(transformed_value, next)) return false;
    memory = next;
    return true;
}

// Consume both correlated results atomically. The architectural result carries
// the transformed value; the bus result preserves the exact raw sampled value.
[[nodiscard]] constexpr auto consume_cpu_memory_load_pipeline(
    CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus,
    CpuMemoryLoadPipelineResult& output) noexcept -> bool {
    if (memory.phase != CpuMemoryOperationPhase::completed ||
        bus.phase != CpuLoadTransactionPhase::completed ||
        !bus.sample_valid ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before != bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;

    auto next_memory = memory;
    auto next_bus = bus;
    CpuMemoryLoadPipelineResult result{};
    if (!consume_cpu_memory_load(next_memory, result.memory) ||
        !consume_cpu_load_transaction(next_bus, result.bus))
        return false;
    output = result;
    memory = next_memory;
    bus = next_bus;
    return true;
}


// A pre-sample bus fault terminates the paired request without inventing
// a sampled value. The architectural fault remains available for exception
// dispatch; the bus-side request is discarded atomically.
[[nodiscard]] constexpr auto fault_cpu_memory_load_pipeline(
    CpuMemoryFault fault,
    CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus) noexcept -> bool {
    if (fault == CpuMemoryFault::none ||
        (memory.phase != CpuMemoryOperationPhase::issued &&
         memory.phase != CpuMemoryOperationPhase::pending) ||
        (bus.phase != CpuLoadTransactionPhase::issued &&
         bus.phase != CpuLoadTransactionPhase::granted) ||
        bus.sample_valid ||
        memory.request.virtual_address != bus.request.virtual_address ||
        memory.request.destination_register != bus.request.destination_register ||
        memory.request.destination_value_before != bus.request.destination_value_before ||
        memory.request.merges_destination != bus.request.merges_destination)
        return false;

    auto next_memory = memory;
    auto next_bus = bus;
    if (!fault_cpu_memory_load(fault, next_memory) ||
        !cancel_cpu_load_transaction(next_bus))
        return false;
    memory = next_memory;
    bus = next_bus;
    return true;
}

// Exception/reset cleanup for the paired CPU-side lifecycle. This does not
// undo a sampled MMIO read or release an unrelated arbiter/session owner;
// callers must coordinate those resources separately.
[[nodiscard]] constexpr auto cancel_cpu_memory_load_pipeline(
    CpuMemoryLoadState& memory,
    CpuLoadTransactionState& bus) noexcept -> bool {
    if ((memory.phase == CpuMemoryOperationPhase::idle &&
         bus.phase == CpuLoadTransactionPhase::idle) ||
        bus.sample_valid ||
        bus.phase == CpuLoadTransactionPhase::sampled ||
        bus.phase == CpuLoadTransactionPhase::completed ||
        memory.phase == CpuMemoryOperationPhase::completed)
        return false;
    auto next_memory = memory;
    auto next_bus = bus;
    if (next_memory.phase != CpuMemoryOperationPhase::idle)
        (void)cancel_cpu_memory_load(next_memory);
    if (next_bus.phase != CpuLoadTransactionPhase::idle)
        (void)cancel_cpu_load_transaction(next_bus);
    memory = next_memory;
    bus = next_bus;
    return true;
}

} // namespace nemesis::mips
