#pragma once

#include <nemesis/mips/external_bus_transaction.hpp>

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
        request.destination_register == 0U ||
        request.destination_register >= 32U ||
        (width != 8U && width != 16U && width != 32U))
        return false;

    CpuLoadTransactionState next{};
    next.phase = CpuLoadTransactionPhase::issued;
    next.request = request;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto grant_cpu_load_transaction(
    CpuLoadTransactionState& state) noexcept -> bool {
    if (state.phase != CpuLoadTransactionPhase::issued)
        return false;
    state.phase = CpuLoadTransactionPhase::granted;
    return true;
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
    if (state.phase == CpuLoadTransactionPhase::idle)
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

} // namespace nemesis::mips
