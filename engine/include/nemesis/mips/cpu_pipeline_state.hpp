#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Shadow representation of one in-flight R3000A instruction.
// This structure records data only; it performs no fetches or side effects.
struct CpuPipelineLatch final {
    bool valid{};
    std::uint32_t instruction_pc{};
    std::uint32_t instruction{};

    std::uint8_t source_register_1{};
    std::uint8_t source_register_2{};
    std::uint8_t destination_register{};
    std::uint32_t source_value_1{};
    std::uint32_t source_value_2{};
    std::uint32_t gpr_read_mask{};
    std::uint32_t gpr_write_mask{};

    std::uint32_t alu_result{};
    std::uint32_t memory_address{};
    std::uint32_t memory_write_data{};
    std::uint32_t memory_read_data{};
    std::uint8_t memory_byte_enable{};

    bool branch_taken{};
    std::uint32_t branch_target{};

    bool execution_completed{};
    bool writeback_pending{};
    std::uint32_t writeback_value{};

    // Adjacent architectural instruction dependency, observed from the
    // previous completed instruction. This is not a forwarding decision.
    bool raw_dependency{};
    bool raw_dependency_from_pending_load{};
    std::uint32_t raw_dependency_register_mask{};

    constexpr auto clear() noexcept -> void { *this = {}; }

    friend auto operator==(const CpuPipelineLatch&, const CpuPipelineLatch&)
        -> bool = default;
};

// Exact result of the one authoritative instruction-cache fetch.
// This is an observation record, not a queued request or a second fetch path.
struct CpuInstructionFetchResult final {
    bool valid{};
    std::uint32_t instruction_pc{};
    std::uint32_t instruction_word{};
    std::uint32_t elapsed_cycles{};

    auto clear() noexcept -> void { *this = {}; }

    friend auto operator==(const CpuInstructionFetchResult&,
        const CpuInstructionFetchResult&) -> bool = default;
};

struct CpuPipelineInstructionHistory final {
    bool valid{};
    std::uint32_t successor_pc{};
    std::uint32_t gpr_write_mask{};
    std::uint8_t destination_register{};
    bool writeback_pending{};

    auto clear() noexcept -> void { *this = {}; }

    friend auto operator==(const CpuPipelineInstructionHistory&,
        const CpuPipelineInstructionHistory&) -> bool = default;
};

enum class CpuPipelineStage : std::uint8_t {
    fetch = 0U,
    decode = 1U,
    execute = 2U,
    memory = 3U,
    writeback = 4U
};

// A flush decision is selected before any shadow latch is mutated.
// Exception/interrupt cancellation outranks a branch redirect; a branch
// redirect only discards younger IF while preserving the delay slot in RD.
enum class CpuPipelineFlushAction : std::uint8_t {
    none = 0U,
    branch_preserving_delay_slot = 1U,
    exception_or_interrupt = 2U
};

[[nodiscard]] constexpr auto arbitrate_cpu_pipeline_flush(
    bool exception_or_interrupt_pending, bool branch_redirect_pending) noexcept
    -> CpuPipelineFlushAction {
    if (exception_or_interrupt_pending)
        return CpuPipelineFlushAction::exception_or_interrupt;
    if (branch_redirect_pending)
        return CpuPipelineFlushAction::branch_preserving_delay_slot;
    return CpuPipelineFlushAction::none;
}

// A pure decision for the future shadow cycle driver. These actions do not
// mutate state; they make event precedence explicit before a separate
// next-state planner is introduced.
enum class CpuPipelineCycleAction : std::uint8_t {
    advance = 0U,
    hold_for_decode_backpressure = 1U,
    hold_for_delay_slot_admission = 2U,
    hold_for_continuation = 3U,
    hold_for_debug_boundary = 4U,
    cancel_for_exception_or_interrupt = 5U,
    flush_younger_fetch_for_branch = 6U
};

struct CpuPipelineCycleInputs final {
    bool exception_or_interrupt_pending{};
    bool debug_cancellation_pending{};
    bool continuation_suspended{};
    bool branch_redirect_pending{};
    bool delay_slot_admitted_to_decode{};
    bool decode_ready{true};
};

// Conservative software priority, not a hardware timing assertion:
// exception/interrupt > debug boundary > suspended continuation > qualified
// branch redirect > delay-slot admission > decode backpressure > advance.
// Debug is represented as a hold because breakpoint classes have distinct
// architectural boundaries and must not be collapsed into one flush policy.
[[nodiscard]] constexpr auto plan_cpu_pipeline_cycle(
    const CpuPipelineCycleInputs& inputs) noexcept -> CpuPipelineCycleAction {
    if (inputs.exception_or_interrupt_pending)
        return CpuPipelineCycleAction::cancel_for_exception_or_interrupt;
    if (inputs.debug_cancellation_pending)
        return CpuPipelineCycleAction::hold_for_debug_boundary;
    if (inputs.continuation_suspended)
        return CpuPipelineCycleAction::hold_for_continuation;
    if (inputs.branch_redirect_pending) {
        if (inputs.delay_slot_admitted_to_decode)
            return CpuPipelineCycleAction::flush_younger_fetch_for_branch;
        return CpuPipelineCycleAction::hold_for_delay_slot_admission;
    }
    if (!inputs.decode_ready)
        return CpuPipelineCycleAction::hold_for_decode_backpressure;
    return CpuPipelineCycleAction::advance;
}

inline constexpr std::size_t cpu_pipeline_stage_count = 5U;

// Five fixed stage latches for a future cycle-stepped CPU pipeline.
// The current instruction-at-a-time interpreter remains authoritative.
class CpuPipelineState final {
public:
    auto reset() noexcept -> void {
        clear_stages();
        last_completed_instruction_.clear();
    }

    // Clear the per-step stage snapshot while retaining the immediately
    // preceding completed instruction for adjacent RAW observation.
    auto clear_stages() noexcept -> void {
        for (auto& latch : stages_) {
            latch.clear();
        }
        fetch_result_.clear();
    }

    [[nodiscard]] auto fetch_result() noexcept -> CpuInstructionFetchResult& {
        return fetch_result_;
    }

    [[nodiscard]] auto fetch_result() const noexcept
        -> const CpuInstructionFetchResult& {
        return fetch_result_;
    }

    [[nodiscard]] auto last_completed_instruction() noexcept
        -> CpuPipelineInstructionHistory& {
        return last_completed_instruction_;
    }

    [[nodiscard]] auto last_completed_instruction() const noexcept
        -> const CpuPipelineInstructionHistory& {
        return last_completed_instruction_;
    }

    [[nodiscard]] constexpr auto stage(CpuPipelineStage stage) noexcept
        -> CpuPipelineLatch& {
        return stages_[static_cast<std::size_t>(stage)];
    }

    [[nodiscard]] constexpr auto stage(CpuPipelineStage stage) const noexcept
        -> const CpuPipelineLatch& {
        return stages_[static_cast<std::size_t>(stage)];
    }

    // Transfer the IF entry into RD only when RD advertises readiness.
    // A ready RD also accepts an IF bubble, clearing its previous contents.
    // When RD is blocked, both latches remain byte-for-byte unchanged.
    // This state transition does not fetch, advance clocks, or move later
    // stages; the future cycle driver owns those independent decisions.
    [[nodiscard]] constexpr auto transfer_fetch_to_decode(
        bool decode_ready) noexcept -> bool {
        if (!decode_ready) return false;

        auto& fetch = stage(CpuPipelineStage::fetch);
        auto& decode = stage(CpuPipelineStage::decode);
        const bool transferred_instruction = fetch.valid;
        if (transferred_instruction) {
            decode = fetch;
        } else {
            decode.clear();
        }
        fetch.clear();
        return transferred_instruction;
    }

    // When a branch resolves with its architectural delay-slot
    // instruction already in RD, discard only the younger sequential IF
    // entry. RD and all older stages remain untouched. This is a shadow-state
    // primitive; the cycle driver must establish that RD really is the delay
    // slot before calling it.
    auto flush_fetch_preserving_delay_slot() noexcept -> void {
        clear_stage(CpuPipelineStage::fetch);
    }

    // Apply a previously arbitrated shadow flush. Exception/interrupt
    // cancellation invalidates every in-flight observation and adjacent
    // history; branch redirection discards only younger IF. No architectural
    // exception entry, register update, fetch, or clock advancement occurs.
    auto apply_flush_action(CpuPipelineFlushAction action) noexcept -> void {
        switch (action) {
        case CpuPipelineFlushAction::none:
            break;
        case CpuPipelineFlushAction::branch_preserving_delay_slot:
            flush_fetch_preserving_delay_slot();
            break;
        case CpuPipelineFlushAction::exception_or_interrupt:
            clear_stages();
            last_completed_instruction_.clear();
            break;
        }
    }

    // Arbitrate and apply pending shadow flushes as one operation so
    // callers cannot accidentally apply a branch redirect when an
    // exception/interrupt is simultaneously pending. Returns the selected
    // action for diagnostics; architectural exception handling remains owned
    // by the interpreter.
    [[nodiscard]] auto apply_arbitrated_flush(
        bool exception_or_interrupt_pending,
        bool branch_redirect_pending) noexcept -> CpuPipelineFlushAction {
        const auto action = arbitrate_cpu_pipeline_flush(
            exception_or_interrupt_pending, branch_redirect_pending);
        apply_flush_action(action);
        return action;
    }

    // Explicitly preserve every latch during a modeled stall cycle.
    // No clock or bus is advanced here; the cycle driver owns that work.
    auto hold_one_cycle() noexcept -> void {}

    // Advance one modeled cycle. A new fetch bubble is inserted; callers
    // must populate it explicitly. Stalls are represented by not advancing.
    auto advance_one_cycle() noexcept -> void {
        for (std::size_t index = cpu_pipeline_stage_count - 1U;
             index > 0U; --index) {
            stages_[index] = stages_[index - 1U];
        }
        stages_[0U].clear();
    }

    auto clear_stage(CpuPipelineStage stage) noexcept -> void {
        stages_[static_cast<std::size_t>(stage)].clear();
    }

    [[nodiscard]] auto stages() noexcept
        -> std::array<CpuPipelineLatch, cpu_pipeline_stage_count>& {
        return stages_;
    }

    [[nodiscard]] auto stages() const noexcept
        -> const std::array<CpuPipelineLatch, cpu_pipeline_stage_count>& {
        return stages_;
    }

private:
    std::array<CpuPipelineLatch, cpu_pipeline_stage_count> stages_{};
    CpuPipelineInstructionHistory last_completed_instruction_{};
    CpuInstructionFetchResult fetch_result_{};
};


// Complete immutable shadow-state proposal for one conservative cycle step.
// This is a plan only: callers must explicitly approve/commit it later.
struct CpuPipelineCyclePlan final {
    CpuPipelineCycleAction action{CpuPipelineCycleAction::advance};
    std::array<CpuPipelineLatch, cpu_pipeline_stage_count> stages{};
    CpuInstructionFetchResult fetch_result{};
    CpuPipelineInstructionHistory last_completed_instruction{};

    friend auto operator==(const CpuPipelineCyclePlan&,
        const CpuPipelineCyclePlan&) -> bool = default;
};

[[nodiscard]] inline auto plan_cpu_pipeline_transition(
    const CpuPipelineState& current,
    const CpuPipelineCycleInputs& inputs) noexcept -> CpuPipelineCyclePlan {
    CpuPipelineCyclePlan plan{};
    plan.action = plan_cpu_pipeline_cycle(inputs);
    plan.stages = current.stages();
    plan.fetch_result = current.fetch_result();
    plan.last_completed_instruction = current.last_completed_instruction();

    switch (plan.action) {
    case CpuPipelineCycleAction::cancel_for_exception_or_interrupt:
        plan.stages = {};
        plan.fetch_result.clear();
        plan.last_completed_instruction.clear();
        break;
    case CpuPipelineCycleAction::flush_younger_fetch_for_branch:
        // The qualified delay slot is already in RD. Advance that record and
        // older work, while discarding only the younger sequential IF record.
        for (std::size_t index = cpu_pipeline_stage_count - 1U;
             index > 1U; --index) {
            plan.stages[index] = plan.stages[index - 1U];
        }
        plan.stages[static_cast<std::size_t>(CpuPipelineStage::execute)] =
            plan.stages[static_cast<std::size_t>(CpuPipelineStage::decode)];
        plan.stages[static_cast<std::size_t>(CpuPipelineStage::decode)].clear();
        plan.stages[static_cast<std::size_t>(CpuPipelineStage::fetch)].clear();
        break;
    case CpuPipelineCycleAction::advance:
        for (std::size_t index = cpu_pipeline_stage_count - 1U;
             index > 0U; --index) {
            plan.stages[index] = plan.stages[index - 1U];
        }
        plan.stages[0U].clear();
        break;
    case CpuPipelineCycleAction::hold_for_decode_backpressure:
    case CpuPipelineCycleAction::hold_for_delay_slot_admission:
    case CpuPipelineCycleAction::hold_for_continuation:
    case CpuPipelineCycleAction::hold_for_debug_boundary:
        // Until independent per-stage readiness and debug boundary classes
        // are modeled, holds conservatively preserve the entire snapshot.
        break;
    }
    return plan;
}


} // namespace nemesis::mips
