#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/cpu_memory_load_transform.hpp>
#include <nemesis/mips/cpu_internal_memory_load_execution.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_write_buffer.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>

namespace nemesis::mips {
namespace {

[[nodiscard]] constexpr auto signed_value(std::uint32_t value) noexcept -> std::int32_t {
    return std::bit_cast<std::int32_t>(value);
}

[[nodiscard]] constexpr auto branch_target(
    std::uint32_t instruction_pc,
    std::int32_t displacement) noexcept -> std::uint32_t {
    const auto offset = static_cast<std::uint32_t>(displacement) << 2U;
    return instruction_pc + 4U + offset;
}

[[nodiscard]] constexpr auto is_scratchpad_instruction_address(
    std::uint32_t address) noexcept -> bool {
    std::uint32_t physical = 0U;
    if (address <= 0x7FFFFFFFU) {
        physical = address;
    } else if (address >= 0x80000000U && address <= 0xBFFFFFFFU) {
        physical = address & 0x1FFFFFFFU;
    } else {
        return false;
    }
    return physical >= 0x1F800000U && physical < 0x1F800400U;
}

[[nodiscard]] constexpr auto multiply_cycles(
    Operation operation, std::uint32_t rs) noexcept -> std::uint32_t {
    if (operation == Operation::multu) {
        if (rs <= 0x000007FFU) return 6U;
        if (rs <= 0x000FFFFFU) return 9U;
        return 13U;
    }
    const auto signed_rs = signed_value(rs);
    if (signed_rs >= -2048 && signed_rs <= 2047) return 6U;
    if (signed_rs >= -1048576 && signed_rs <= 1048575) return 9U;
    return 13U;
}

struct GteDivisionResult final {
    std::uint32_t quotient{};
    bool overflow{};
};

// The PS1 GTE uses a 257-entry reciprocal table followed by one
// Newton-Raphson refinement, not an exact integer divide. The table can be
// generated from the documented hardware formula, avoiding a copied blob.
[[nodiscard]] constexpr auto gte_unr_divide(
    std::uint16_t h, std::uint16_t sz3) noexcept -> GteDivisionResult {
    if (sz3 == 0U || static_cast<std::uint32_t>(h) >=
            static_cast<std::uint32_t>(sz3) * 2U)
        return {0x1FFFFU, true};

    const auto normalization = static_cast<std::uint32_t>(
        std::countl_zero(static_cast<std::uint32_t>(sz3)) - 16);
    const auto numerator = static_cast<std::uint32_t>(h) << normalization;
    auto denominator = static_cast<std::uint32_t>(sz3) << normalization;
    const auto table_index = (denominator - 0x7FC0U) >> 7U;
    const auto table_value =
        (0x40000U / (table_index + 0x100U) + 1U) / 2U;
    const auto reciprocal = (table_value > 0x101U
        ? table_value - 0x101U : 0U) + 0x101U;
    denominator = (0x2000080U - denominator * reciprocal) >> 8U;
    denominator = (0x80U + denominator * reciprocal) >> 8U;
    const auto refined = (static_cast<std::uint64_t>(numerator) *
        denominator + 0x8000U) >> 16U;
    return {static_cast<std::uint32_t>(
        std::min<std::uint64_t>(0x1FFFFU, refined)), false};
}

[[nodiscard]] constexpr auto is_control_transfer(Operation operation) noexcept -> bool {
    switch (operation) {
    case Operation::jr:
    case Operation::jalr:
    case Operation::j:
    case Operation::jal:
    case Operation::beq:
    case Operation::bne:
    case Operation::blez:
    case Operation::bgtz:
    case Operation::bltz:
    case Operation::bgez:
    case Operation::bltzal:
    case Operation::bgezal:
    case Operation::bc0f:
    case Operation::bc0t:
        return true;
    default:
        return false;
    }
}

// PS1 debug hardware also reports a PC breakpoint in the next three
// dynamic opcode slots alongside a data breakpoint. CpuState::next_pc()
// already represents the next instruction after the current one, including
// a resolved branch target when the current instruction is a delay slot.
// This is an address-comparator look-ahead only: it performs no fetch or
// memory access and does not resolve branches that have not executed yet.
[[nodiscard]] auto pc_breakpoint_lookahead_status_bits(
    const CpuState& state) noexcept -> std::uint32_t {
    const auto dcic = state.read_cop0(cop0_dcic);
    const auto required = cop0_dcic_de | cop0_dcic_pce;
    if ((dcic & required) != required) return 0U;

    const auto bpc = state.read_cop0(cop0_bpc);
    const auto bpcm = state.read_cop0(cop0_bpcm);
    const auto first_candidate = state.next_pc();
    for (std::uint32_t distance = 0U; distance < 3U; ++distance) {
        const auto candidate = first_candidate + distance * 4U;
        const bool in_kuseg = candidate < 0x80000000U;
        const bool in_kseg01 = candidate >= 0x80000000U &&
            candidate <= 0xBFFFFFFFU;
        const bool segment_enabled =
            (in_kuseg && (dcic & cop0_dcic_ud) != 0U) ||
            (in_kseg01 && (dcic & cop0_dcic_kd) != 0U);
        if (segment_enabled && (((candidate ^ bpc) & bpcm) == 0U))
            return cop0_dcic_pc;
    }
    return 0U;
}

// Return the DCIC status flags for the first supported data-address
// breakpoint slice. Merge operations are deliberately excluded until the
// PS1 comparator's address-lane behavior for LWL/LWR/SWL/SWR is qualified.
[[nodiscard]] auto data_breakpoint_status_bits(
    const CpuState& state, Operation operation, std::uint32_t address) noexcept
    -> std::uint32_t {
    bool is_read = false;
    switch (operation) {
    case Operation::lb:
    case Operation::lbu:
        is_read = true;
        break;
    case Operation::lh:
    case Operation::lhu:
        if ((address & 1U) != 0U) return 0U;
        is_read = true;
        break;
    case Operation::lw:
        if ((address & 3U) != 0U) return 0U;
        is_read = true;
        break;
    case Operation::sb:
        break;
    case Operation::sh:
        if ((address & 1U) != 0U) return 0U;
        break;
    case Operation::sw:
        if ((address & 3U) != 0U) return 0U;
        break;
    default:
        return 0U;
    }

    const auto status = state.read_cop0(cop0_status);
    // Privilege violations take the ordinary address-error path before a
    // data watchpoint can observe the access.
    if ((status & cop0_status_ku_current) != 0U &&
        address > 0x7FFFFFFFU)
        return 0U;

    const auto dcic = state.read_cop0(cop0_dcic);
    const auto required = cop0_dcic_de | cop0_dcic_dae |
        (is_read ? cop0_dcic_dr : cop0_dcic_dw);
    if ((dcic & required) != required) return 0U;

    const bool in_kuseg = address < 0x80000000U;
    const bool in_kseg01 = address >= 0x80000000U &&
        address <= 0xBFFFFFFFU;
    const bool segment_enabled =
        (in_kuseg && (dcic & cop0_dcic_ud) != 0U) ||
        (in_kseg01 && (dcic & cop0_dcic_kd) != 0U);
    if (!segment_enabled) return 0U;

    const auto bda = state.read_cop0(cop0_bda);
    const auto bdam = state.read_cop0(cop0_bdam);
    if (((address ^ bda) & bdam) != 0U) return 0U;

    return cop0_dcic_db | cop0_dcic_da |
        (is_read ? cop0_dcic_read : cop0_dcic_write);
}

struct InternalLoadAttempt final {
    bool handled{};
    StepResult result{StepResult::executed};
    std::uint32_t deferred_cycles{};
};

class CpuBusMemory final {
public:
    CpuBusMemory(
        PsxBus& bus, CpuState& state, CpuSharedClockScheduler& scheduler) noexcept
        : bus_(bus), state_(state), scheduler_(scheduler) {}

    [[nodiscard]] auto read8(std::uint32_t address, std::uint8_t& value) const noexcept
        -> MemoryAccess {
        if (prepare_read(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.read8(address, value);
    }

    [[nodiscard]] auto read16(std::uint32_t address, std::uint16_t& value) const noexcept
        -> MemoryAccess {
        if (prepare_read(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.read16(address, value);
    }

    [[nodiscard]] auto read32(std::uint32_t address, std::uint32_t& value) const noexcept
        -> MemoryAccess {
        if (prepare_read(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.read32(address, value);
    }

    auto write8(std::uint32_t address, std::uint8_t value) noexcept -> MemoryAccess {
        if (queueable_store(address)) {
            const auto lane = address & 3U;
            return enqueue_store(address, static_cast<std::uint32_t>(value) << (lane * 8U),
                static_cast<std::uint8_t>(1U << lane));
        }
        if (prepare_write(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.write8(address, value);
    }

    auto write16(std::uint32_t address, std::uint16_t value) noexcept -> MemoryAccess {
        if (queueable_store(address)) {
            const auto lane = address & 2U;
            return enqueue_store(address,
                static_cast<std::uint32_t>(value) << (lane * 8U),
                static_cast<std::uint8_t>(3U << lane));
        }
        if (prepare_write(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.write16(address, value);
    }

    auto write32(std::uint32_t address, std::uint32_t value) noexcept -> MemoryAccess {
        if (queueable_store(address))
            return enqueue_store(address, value, 0x0FU);
        // DMA may begin reading/writing RAM as soon as CHCR is written.
        // Commit all older CPU stores first so the DMA sees program order.
        if (is_dma_start_register(address)) {
            const auto result = drain_all();
            if (result != MemoryAccess::success) return result;
        }
        if (prepare_write(address) != MemoryAccess::success) return MemoryAccess::unmapped;
        return bus_.write32(address, value);
    }

    auto write_masked32(
        std::uint32_t address, std::uint32_t value, std::uint8_t byte_enable) noexcept
        -> MemoryAccess {
        if (queueable_store(address))
            return enqueue_store(address, value, byte_enable);
        if (is_dma_start_register(address)) {
            const auto result = drain_all();
            if (result != MemoryAccess::success) return result;
        }
        if constexpr (requires(const PsxBus& candidate, std::uint32_t target) {
            candidate.mmio_ignores_byte_enables(target);
        }) {
            if (bus_.mmio_ignores_byte_enables(address)) {
                if (prepare_write(address) != MemoryAccess::success)
                    return MemoryAccess::unmapped;
                return bus_.write32(address, value);
            }
        }
        std::uint32_t previous = 0U;
        if (prepare_read(address) != MemoryAccess::success ||
            bus_.read32(address, previous) != MemoryAccess::success)
            return MemoryAccess::unmapped;
        for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
            if ((byte_enable & (1U << lane)) == 0U) continue;
            const auto mask = 0xFFU << (lane * 8U);
            previous = (previous & ~mask) | (value & mask);
        }
        if (prepare_write(address) != MemoryAccess::success)
            return MemoryAccess::unmapped;
        return bus_.write32(address, previous);
    }

    [[nodiscard]] auto instruction_cache_enabled() const noexcept -> bool {
        return bus_.instruction_cache_enabled();
    }

    [[nodiscard]] auto instruction_cache_refill_words() const noexcept -> std::size_t {
        return bus_.instruction_cache_refill_words();
    }

    [[nodiscard]] auto instruction_cache_tag_mode() const noexcept -> bool {
        return bus_.instruction_cache_tag_mode();
    }

    [[nodiscard]] auto cpu_load_cycles(std::uint32_t address) const noexcept
        -> std::uint32_t {
        return bus_.cpu_load_cycles(address);
    }

    // Explicit read preparation stages for the future resumable RAM path.
    // Ordering remains a synchronous W-buffer operation; bus waiting is kept
    // separate so a cycle driver can own the subsequent arbitration wait.
    auto prepare_read_ordering(std::uint32_t address) const noexcept
        -> MemoryAccess {
        CpuWriteBuffer write_buffer{bus_, state_, scheduler_};
        const auto result = write_buffer.prepare_read_ordering(address);
        if (write_buffer.clock_failed()) clock_failed_ = true;
        return result;
    }

    [[nodiscard]] auto read_bus_available(std::uint32_t address) const noexcept
        -> bool {
        // Scratchpad is CPU-private and does not participate in external DMA
        // arbitration. All other reads use the bus controller's grant view.
        return GuestMemory::is_scratchpad_address(address) ||
            bus_.cpu_bus_available_for(address, true);
    }

    auto advance_read_wait_cycle() const noexcept -> bool {
        advance_shared_cycle();
        return !clock_failed_;
    }

    auto wait_for_read_bus(std::uint32_t address) const noexcept
        -> MemoryAccess {
        while (!read_bus_available(address)) {
            if (!advance_read_wait_cycle()) return MemoryAccess::unmapped;
        }
        return MemoryAccess::success;
    }

    auto begin_internal_memory_load(
        CpuState& cpu, const DecodedInstruction& instruction,
        std::uint32_t deferred_cycles) noexcept -> InternalLoadAttempt {
        const auto operation = instruction.operation;
        if (!is_load_operation(operation)) return {};
        // Status.IsC redirects data accesses into the isolated I-cache only
        // when the cache is enabled; preserve that synchronous tag/data path.
        if ((cpu.read_cop0(cop0_status) & (1U << 16U)) != 0U &&
            bus_.instruction_cache_enabled())
            return {};
        const auto address = cpu.read_gpr(instruction.rs) +
            static_cast<std::uint32_t>(instruction.immediate);
        if ((cpu.read_cop0(cop0_status) & cop0_status_ku_current) != 0U &&
            address > 0x7FFFFFFFU)
            return {};
        if (((operation == Operation::lh || operation == Operation::lhu) &&
                (address & 1U) != 0U) ||
            (operation == Operation::lw && (address & 3U) != 0U))
            return {};

        const auto width = cpu_internal_memory_load_width(operation);
        const bool merge = operation == Operation::lwl || operation == Operation::lwr;
        const auto internal_address = merge ? address & ~3U : address;
        const auto region = GuestMemory::is_main_ram_address(internal_address)
            ? CpuInternalMemoryRegion::main_ram
            : GuestMemory::is_scratchpad_address(internal_address)
                ? CpuInternalMemoryRegion::scratchpad
                : CpuInternalMemoryRegion::none;
        const CpuInternalMemoryRequest internal_request{
            internal_address, width, region};
        if (region == CpuInternalMemoryRegion::none ||
            !cpu_internal_memory_request_matches_mapping(internal_request))
            return {};

        CpuInternalMemoryLoadExecutionRequest request{};
        request.instruction = instruction;
        request.instruction_pc = cpu.pc();
        request.next_pc = cpu.next_pc();
        request.in_delay_slot = cpu.in_delay_slot();
        request.rs_value = cpu.read_gpr(instruction.rs);
        request.rt_value = cpu.read_gpr(instruction.rt);
        request.architectural = {
            request.instruction_pc, instruction.raw, address,
            request.rt_value, instruction.rt, width, merge,
            request.next_pc, cpu.pending_load_value(),
            cpu.pending_load_register(), request.in_delay_slot,
            cpu.has_pending_load()};
        request.internal = internal_request;
        auto& execution = cpu.cpu_internal_memory_load_execution();
        if (!begin_cpu_internal_memory_load_execution(request, execution))
            return {true, StepResult::unmapped_memory, 0U};
        execution.deferred_instruction_cycles = deferred_cycles;
        return advance_internal_memory_load(cpu);
    }

    auto resume_internal_memory_load(CpuState& cpu) noexcept
        -> InternalLoadAttempt {
        const auto& execution = cpu.cpu_internal_memory_load_execution();
        if (execution.instruction.phase == CpuInstructionContinuationPhase::idle &&
            execution.memory.phase == CpuInternalMemoryPhase::idle)
            return {};
        return advance_internal_memory_load(cpu);
    }

    // Suspend a queueable guest store before it can be published when the
    // four-entry W-buffer is full. The complete instruction and architectural
    // snapshot are retained so the next step resumes without refetch/redecode.
    auto suspend_store_if_full(
        const DecodedInstruction& instruction,
        std::uint32_t effective_address) noexcept -> StepResult {
        if (!queueable_store(effective_address) || !state_.write_queue().full())
            return StepResult::executed;

        auto& continuation = state_.cpu_store_continuation();
        if (!begin_cpu_store_continuation(
                instruction, state_.pc(), state_.next_pc(),
                state_.in_delay_slot(), effective_address,
                state_.read_gpr(instruction.rs),
                state_.read_gpr(instruction.rt), continuation) ||
            !validate_cpu_store_continuation(continuation) ||
            !stage_cpu_store_continuation_payload(continuation) ||
            !capture_cpu_store_architectural_guard(
                state_.pc(), state_.next_pc(), state_.in_delay_slot(),
                state_.delay_slot_branch_taken(), state_.delay_slot_target_address(),
                state_.read_cop0(cop0_status) & cpu_store_architectural_status_mask,
                state_.has_pending_load(), state_.pending_load_register(),
                state_.pending_load_value(), continuation)) {
            if (continuation.phase == CpuStoreContinuationPhase::captured ||
                continuation.phase == CpuStoreContinuationPhase::validated ||
                continuation.phase == CpuStoreContinuationPhase::payload_staged)
                (void)cancel_unpublished_cpu_store_continuation(continuation);
            return StepResult::continuation_conflict;
        }
        return StepResult::waiting;
    }

    auto resume_cpu_store(CpuState& cpu) noexcept -> InternalLoadAttempt {
        auto& continuation = cpu.cpu_store_continuation();
        if (continuation.phase == CpuStoreContinuationPhase::idle) return {};
        if (continuation.phase != CpuStoreContinuationPhase::payload_staged ||
            !cpu_store_architectural_guard_matches(
                continuation, cpu.pc(), cpu.next_pc(), cpu.in_delay_slot(),
                cpu.delay_slot_branch_taken(), cpu.delay_slot_target_address(),
                cpu.read_cop0(cop0_status) & cpu_store_architectural_status_mask,
                cpu.read_gpr(continuation.instruction.rs),
                cpu.read_gpr(continuation.instruction.rt),
                cpu.has_pending_load(), cpu.pending_load_register(),
                cpu.pending_load_value()))
            return {true, StepResult::continuation_conflict, 0U};

        if (cpu.write_queue().full()) {
            CpuWriteBuffer write_buffer{bus_, cpu, scheduler_};
            const auto retired = write_buffer.advance_retirement();
            if (retired == CpuWriteFlushStepResult::waiting_for_bus)
                return {true, StepResult::waiting, 0U};
            if (retired == CpuWriteFlushStepResult::failed)
                return {true, StepResult::continuation_conflict, 0U};
        }

        // Copy the decode record before release clears the continuation;
        // the queue entry owns the published store from this point onward.
        const auto completed_instruction = continuation.instruction;
        const auto deferred_instruction_cycles =
            continuation.deferred_instruction_cycles;
        if (!publish_cpu_store_continuation(cpu.write_queue(), continuation) ||
            !release_cpu_store_continuation_after_enqueue(continuation))
            return {true, StepResult::continuation_conflict, 0U};

        // Retire the guest instruction architecturally only after its store
        // has been published exactly once to the FIFO. Older delayed loads
        // commit in the same order as the synchronous interpreter path.
        const auto successor = cpu.next_pc();
        cpu.set_pc(successor);
        cpu.set_next_pc(successor + 4U);
        cpu.set_in_delay_slot(false);
        if (cpu.has_pending_load())
            cpu.write_gpr(cpu.pending_load_register(), cpu.pending_load_value());
        cpu.clear_pending_load();

        auto& pipeline = cpu.cpu_pipeline_state();
        pipeline.stage(CpuPipelineStage::decode).execution_completed = true;
        auto& history = pipeline.last_completed_instruction();
        history.valid = true;
        history.successor_pc = successor;
        history.gpr_write_mask = gpr_write_mask(completed_instruction);
        history.destination_register = 0U;
        history.writeback_pending = false;

        // The W-buffer transfer consumed its own cycle above. Now charge
        // the fetch latency and ordinary issue cycle that were deferred while
        // the guest instruction was suspended.
        const auto synchronize_interrupt_line = [this, &cpu]() noexcept {
            auto cause = cpu.read_cop0(cop0_cause);
            if (bus_.interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            cpu.write_cop0(cop0_cause, cause);
        };
        if (!scheduler_.advance_cycles(
                bus_, cpu, deferred_instruction_cycles + 1U,
                synchronize_interrupt_line))
            return {true, StepResult::continuation_conflict, 0U};
        return {true, StepResult::executed, 0U};
    }

private:
    static auto internal_memory_grant_check(
        void* context, std::uint32_t address) noexcept -> bool {
        return static_cast<CpuBusMemory*>(context)->read_bus_available(address);
    }

    static auto internal_memory_read_prepare(
        void* context, const CpuInternalMemoryRequest& request) noexcept -> bool {
        auto& memory = *static_cast<CpuBusMemory*>(context);
        return memory.prepare_read_ordering(request.virtual_address) ==
            MemoryAccess::success;
    }

    static auto internal_memory_sample(
        void* context, const CpuInternalMemoryRequest& request,
        std::uint32_t& value) noexcept -> bool {
        auto& memory = *static_cast<CpuBusMemory*>(context);
        switch (request.transfer_bytes) {
        case 1U: {
            std::uint8_t sample = 0U;
            if (memory.bus_.read8(request.virtual_address, sample) !=
                MemoryAccess::success) return false;
            value = sample;
            return true;
        }
        case 2U: {
            std::uint16_t sample = 0U;
            if (memory.bus_.read16(request.virtual_address, sample) !=
                MemoryAccess::success) return false;
            value = sample;
            return true;
        }
        case 4U:
            return memory.bus_.read32(request.virtual_address, value) ==
                MemoryAccess::success;
        default:
            return false;
        }
    }

    auto advance_internal_memory_load(CpuState& cpu) noexcept
        -> InternalLoadAttempt {
        auto& execution = cpu.cpu_internal_memory_load_execution();
        const auto synchronize_interrupt_line = [this, &cpu]() noexcept {
            auto cause = cpu.read_cop0(cop0_cause);
            if (bus_.interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            cpu.write_cop0(cop0_cause, cause);
        };
        // A previous attempt may already have sampled and transformed the
        // load but failed its guarded architectural commit because the caller
        // changed CpuState while the continuation was suspended. In that case
        // retain the sample and retry only the commit after state is restored.
        if (execution.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume) {
            const auto step = step_cpu_internal_memory_load_execution(
                this, internal_memory_grant_check, internal_memory_read_prepare,                internal_memory_sample, execution, bus_, cpu, scheduler_,
                synchronize_interrupt_line);
            if (step == CpuInternalMemoryStepResult::waiting)
                return {true, StepResult::waiting, 0U};
            if (step != CpuInternalMemoryStepResult::completed) {
                // A failed prepare/sample/clock operation is terminal for this
                // interpreter attempt. It is safe to abandon only before the
                // sample; a sampled transaction must remain owned by the CPU.
                const auto deferred_cycles = execution.deferred_instruction_cycles;
                if (cpu_internal_memory_load_execution_is_coherent(execution) &&
                    !execution.instruction.sample_valid &&
                    cancel_unstarted_cpu_internal_memory_load_execution(execution))
                    return {true, StepResult::unmapped_memory, deferred_cycles};
                return {true, StepResult::continuation_conflict, 0U};
            }
            if (!complete_cpu_internal_memory_load_execution(execution))
                return {true, StepResult::continuation_conflict, 0U};
        }
        const auto deferred_cycles = execution.deferred_instruction_cycles;
        CpuInternalMemoryLoadExecutionResult result{};
        if (!commit_cpu_internal_memory_load_execution(cpu, result, execution))
            return {true, StepResult::continuation_conflict, 0U};
        return {true, StepResult::executed, deferred_cycles};
    }

    [[nodiscard]] static auto is_kseg1_address(std::uint32_t address) noexcept -> bool {
        return address >= 0xA0000000U && address <= 0xBFFFFFFFU;
    }

    [[nodiscard]] static auto physical_address(std::uint32_t address) noexcept
        -> std::uint32_t {
        return address >= 0x80000000U && address <= 0xBFFFFFFFU
            ? address & 0x1FFFFFFFU : address;
    }

    [[nodiscard]] static auto canonical_ram_address(std::uint32_t address) noexcept
        -> std::uint32_t {
        const auto physical = physical_address(address);
        return GuestMemory::is_main_ram_address(address)
            ? physical & 0x001FFFFFU : physical;
    }

    [[nodiscard]] static auto is_dma_start_register(std::uint32_t address) noexcept
        -> bool {
        const auto physical = physical_address(address);
        // CHCR starts an enabled channel immediately; DPCR can also start a
        // previously armed channel by setting its master-enable bit.
        return physical == 0x1F8010F0U ||
            (physical >= 0x1F801088U && physical <= 0x1F8010E8U &&
             ((physical - 0x1F801088U) & 0x0FU) == 0U);
    }

    [[nodiscard]] auto queueable_store(std::uint32_t address) const noexcept -> bool {
        // KSEG1 is uncached and bypasses the W-buffer. MMIO and scratchpad
        // are excluded by PsxBus::can_queue_cpu_write().
        return !is_kseg1_address(address) && bus_.can_queue_cpu_write(address);
    }

    auto synchronize_interrupt_line() const noexcept -> void {
        auto cause = state_.read_cop0(cop0_cause);
        if (bus_.interrupts().pending()) cause |= (1U << 10U);
        else cause &= ~(1U << 10U);
        state_.write_cop0(cop0_cause, cause);
    }

    auto advance_shared_cycle() const noexcept -> void {
        if (!scheduler_.advance_cycles(
                bus_, state_, 1U,
                [this]() noexcept { synchronize_interrupt_line(); }))
            clock_failed_ = true;
    }

    [[nodiscard]] auto advance_hilo_interlock(std::uint32_t cycles) const noexcept
        -> bool {
        return scheduler_.advance_cycles(
            bus_, state_, cycles,
            [this]() noexcept { synchronize_interrupt_line(); });
    }

    auto wait_for_bus(
        std::uint32_t address, bool is_read = false) const noexcept -> void {
        // Scratchpad is private to the CPU and remains accessible while DMA
        // owns the external bus. Instruction-cache hits never call this path;
        // cache refills and uncached fetches do.
        if (GuestMemory::is_scratchpad_address(address)) return;
        while (!clock_failed_ && !bus_.cpu_bus_available_for(address, is_read))
            advance_shared_cycle();
    }

    auto retire_one() const noexcept -> MemoryAccess {
        CpuWriteBuffer write_buffer{bus_, state_, scheduler_};
        const auto result = write_buffer.retire_one();
        if (write_buffer.clock_failed()) clock_failed_ = true;
        return result;
    }

    auto drain_all() const noexcept -> MemoryAccess {
        CpuWriteBuffer write_buffer{bus_, state_, scheduler_};
        const auto result = write_buffer.drain_all();
        if (write_buffer.clock_failed()) clock_failed_ = true;
        return result;
    }

    auto prepare_read(std::uint32_t address) const noexcept -> MemoryAccess {
        const auto ordering = prepare_read_ordering(address);
        if (ordering != MemoryAccess::success) return ordering;
        return wait_for_read_bus(address);
    }

    auto prepare_write(std::uint32_t address) const noexcept -> MemoryAccess {
        if (is_kseg1_address(address)) {
            const auto result = drain_all();
            if (result != MemoryAccess::success) return result;
        }
        wait_for_bus(address);
        return clock_failed_ ? MemoryAccess::unmapped : MemoryAccess::success;
    }

    auto enqueue_store(
        std::uint32_t address, std::uint32_t value, std::uint8_t byte_enable) noexcept
        -> MemoryAccess {
        auto& queue = state_.write_queue();
        while (queue.full()) {
            const auto result = retire_one();
            if (result != MemoryAccess::success) return result;
        }
        return queue.enqueue(canonical_ram_address(address), value, byte_enable)
            ? MemoryAccess::success : MemoryAccess::unmapped;
    }

    PsxBus& bus_;
    CpuState& state_;
    CpuSharedClockScheduler& scheduler_;
    mutable bool clock_failed_{};
};

} // namespace

template <typename Memory>
static auto execute_instruction_impl(
    CpuState& state,
    const DecodedInstruction& instruction,
    Memory* memory, bool timed_execution = false) noexcept -> StepResult {
    const auto operation = instruction.operation;
    if (!instruction.supported()) {
        return StepResult::unsupported_instruction;
    }

    const auto instruction_pc = state.pc();
    const auto sequential_pc = state.next_pc();
    const auto after_sequential_pc = sequential_pc + 4U;
    const auto was_delay_slot = state.in_delay_slot();

    if (was_delay_slot && is_control_transfer(operation)) {
        return StepResult::control_transfer_in_delay_slot;
    }

    const auto rs_value = state.read_gpr(instruction.rs);
    const auto rt_value = state.read_gpr(instruction.rt);
    // R3000A forwards an immediately preceding delayed load into a same-
    // register LWL/LWR merge, even though ordinary instructions still see
    // the old architectural GPR value during the load delay slot.
    const auto merge_base_value =
        (operation == Operation::lwl || operation == Operation::lwr) &&
        state.has_pending_load() &&
        state.pending_load_register() == instruction.rt
            ? state.pending_load_value()
            : rt_value;
    const auto signed_rs = signed_value(rs_value);
    const auto signed_rt = signed_value(rt_value);
    const auto immediate_bits = static_cast<std::uint32_t>(instruction.immediate);

    bool write_register = false;
    std::uint8_t destination = instruction.rt;
    std::uint32_t result_value = 0U;
    bool schedule_branch = false;
    bool branch_taken = false;
    std::uint32_t branch_destination = 0U;
    bool schedule_load = false;
    std::uint32_t load_value = 0U;
    bool write_hi = false;
    bool write_lo = false;
    std::uint32_t hi_value = 0U;
    std::uint32_t lo_value = 0U;
    bool write_cop0 = false;
    std::uint8_t cop0_destination = 0U;
    std::uint32_t cop0_value = 0U;
    bool write_gte_data = false;
    bool write_gte_control = false;
    std::uint8_t gte_destination = 0U;
    std::uint32_t gte_value = 0U;
    std::uint8_t gte_control_destination = 0U;
    std::uint32_t gte_control_value = 0U;
    bool write_gte_flag = false;
    bool write_gte_otz = false;
    std::uint32_t gte_otz_value = 0U;

    switch (operation) {
    case Operation::sll:
        write_register = true;
        destination = instruction.rd;
        result_value = rt_value << instruction.shift_amount;
        break;
    case Operation::srl:
        write_register = true;
        destination = instruction.rd;
        result_value = rt_value >> instruction.shift_amount;
        break;
    case Operation::sra:
        write_register = true;
        destination = instruction.rd;
        result_value = std::bit_cast<std::uint32_t>(
            signed_rt >> instruction.shift_amount);
        break;
    case Operation::sllv:
        write_register = true;
        destination = instruction.rd;
        result_value = rt_value << (rs_value & 0x1FU);
        break;
    case Operation::srlv:
        write_register = true;
        destination = instruction.rd;
        result_value = rt_value >> (rs_value & 0x1FU);
        break;
    case Operation::srav:
        write_register = true;
        destination = instruction.rd;        result_value = std::bit_cast<std::uint32_t>(
            signed_rt >> (rs_value & 0x1FU));
        break;
    case Operation::mfhi:
        write_register = true;
        destination = instruction.rd;
        result_value = state.hi();
        break;
    case Operation::mthi:
        state.cancel_hilo_operation();
        write_hi = true;
        hi_value = rs_value;
        break;
    case Operation::mflo:
        write_register = true;
        destination = instruction.rd;
        result_value = state.lo();
        break;
    case Operation::mult: {
        const auto product = static_cast<std::int64_t>(signed_rs) *
            static_cast<std::int64_t>(signed_rt);
        const auto bits = std::bit_cast<std::uint64_t>(product);
        hi_value = static_cast<std::uint32_t>(bits >> 32U);
        lo_value = static_cast<std::uint32_t>(bits);
        if (timed_execution) {
            state.start_hilo_operation(
                hi_value, lo_value, multiply_cycles(operation, rs_value));
        } else {
            write_hi = true;
            write_lo = true;
        }
        break;
    }
    case Operation::multu: {
        const auto product = static_cast<std::uint64_t>(rs_value) *
            static_cast<std::uint64_t>(rt_value);
        hi_value = static_cast<std::uint32_t>(product >> 32U);
        lo_value = static_cast<std::uint32_t>(product);
        if (timed_execution) {
            state.start_hilo_operation(
                hi_value, lo_value, multiply_cycles(operation, rs_value));
        } else {
            write_hi = true;
            write_lo = true;
        }
        break;
    }
    case Operation::div: {
        if (rt_value == 0U) {
            // R3000A division-by-zero result: quotient is selected by the
            // dividend sign; the remainder retains the dividend.
            hi_value = rs_value;
            lo_value = signed_rs < 0 ? 1U : 0xFFFFFFFFU;
        } else if (rs_value == 0x80000000U && rt_value == 0xFFFFFFFFU) {
            // The only signed quotient that cannot be represented in int32_t.
            hi_value = 0U;
            lo_value = 0x80000000U;
        } else {
            const auto quotient = signed_rs / signed_rt;
            const auto remainder = signed_rs % signed_rt;
            hi_value = std::bit_cast<std::uint32_t>(remainder);
            lo_value = std::bit_cast<std::uint32_t>(quotient);
        }
        if (timed_execution) {
            state.start_hilo_operation(hi_value, lo_value, 36U);
        } else {
            write_hi = true;
            write_lo = true;
        }
        break;
    }
    case Operation::divu:
        if (rt_value == 0U) {
            hi_value = rs_value;
            lo_value = 0xFFFFFFFFU;
        } else {
            hi_value = rs_value % rt_value;
            lo_value = rs_value / rt_value;
        }
        if (timed_execution) {
            state.start_hilo_operation(hi_value, lo_value, 36U);
        } else {
            write_hi = true;
            write_lo = true;
        }
        break;
    case Operation::mtlo:
        state.cancel_hilo_operation();
        write_lo = true;
        lo_value = rs_value;
        break;
    case Operation::add:
    case Operation::addi: {
        const auto operand = operation == Operation::add
            ? static_cast<std::int64_t>(signed_rt)
            : static_cast<std::int64_t>(instruction.immediate);
        const auto sum = static_cast<std::int64_t>(signed_rs) + operand;
        if (sum < std::numeric_limits<std::int32_t>::min() ||
            sum > std::numeric_limits<std::int32_t>::max()) {
            return StepResult::arithmetic_overflow;
        }
        write_register = true;
        destination = operation == Operation::add ? instruction.rd : instruction.rt;
        result_value = std::bit_cast<std::uint32_t>(static_cast<std::int32_t>(sum));
        break;
    }
    case Operation::addu:
    case Operation::addiu:
        write_register = true;
        destination = operation == Operation::addu ? instruction.rd : instruction.rt;
        result_value = rs_value + (operation == Operation::addu ? rt_value : immediate_bits);
        break;
    case Operation::sub: {
        const auto difference = static_cast<std::int64_t>(signed_rs) -
            static_cast<std::int64_t>(signed_rt);
        if (difference < std::numeric_limits<std::int32_t>::min() ||
            difference > std::numeric_limits<std::int32_t>::max()) {
            return StepResult::arithmetic_overflow;
        }
        write_register = true;
        destination = instruction.rd;
        result_value = std::bit_cast<std::uint32_t>(
            static_cast<std::int32_t>(difference));
        break;
    }
    case Operation::subu:
        write_register = true;
        destination = instruction.rd;
        result_value = rs_value - rt_value;
        break;
    case Operation::bit_and:
        write_register = true;
        destination = instruction.rd;
        result_value = rs_value & rt_value;
        break;
    case Operation::bit_or:
        write_register = true;
        destination = instruction.rd;
        result_value = rs_value | rt_value;
        break;
    case Operation::bit_xor:
        write_register = true;
        destination = instruction.rd;
        result_value = rs_value ^ rt_value;
        break;
    case Operation::bit_nor:
        write_register = true;
        destination = instruction.rd;
        result_value = ~(rs_value | rt_value);
        break;
    case Operation::slt:
        write_register = true;
        destination = instruction.rd;
        result_value = signed_rs < signed_rt ? 1U : 0U;
        break;
    case Operation::sltu:
        write_register = true;
        destination = instruction.rd;
        result_value = rs_value < rt_value ? 1U : 0U;
        break;
    case Operation::slti:
        write_register = true;
        result_value = signed_rs < instruction.immediate ? 1U : 0U;
        break;
    case Operation::sltiu:
        write_register = true;
        result_value = rs_value < immediate_bits ? 1U : 0U;
        break;
    case Operation::andi:
        write_register = true;
        result_value = rs_value & static_cast<std::uint32_t>(instruction.raw & 0xFFFFU);
        break;
    case Operation::ori:
        write_register = true;
        result_value = rs_value | static_cast<std::uint32_t>(instruction.raw & 0xFFFFU);
        break;
    case Operation::xori:
        write_register = true;
        result_value = rs_value ^ static_cast<std::uint32_t>(instruction.raw & 0xFFFFU);
        break;
    case Operation::lui:
        write_register = true;
        result_value = static_cast<std::uint32_t>(instruction.raw & 0xFFFFU) << 16U;        break;
    case Operation::syscall:
        return StepResult::syscall_exception;
    case Operation::breakpoint:
        return StepResult::breakpoint_exception;
    case Operation::gte_gpf: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;
        const auto ir0 = static_cast<std::int32_t>(
            state.read_gte_data(8U) & 0xFFFFU);
        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> saturation_bits{24U, 23U, 22U};
        constexpr std::array<std::uint8_t, 3U> color_saturation_bits{21U, 20U, 19U};
        std::uint32_t rgb = state.read_gte_data(6U) & 0xFF000000U;
        std::uint32_t flag = 0U;
        for (std::size_t index = 0U; index < ir_registers.size(); ++index) {
            const auto ir = static_cast<std::int16_t>(
                state.read_gte_data(ir_registers[index]) & 0xFFFFU);
            const auto mac = static_cast<std::int64_t>(ir) * ir0;
            const auto scaled = mac >> shift;
            const auto minimum = limit_mode ? 0LL : -32768LL;
            const auto clamped = scaled < minimum ? minimum
                : scaled > 32767LL ? 32767LL : scaled;
            if (scaled < minimum || scaled > 32767LL)
                flag |= 1U << saturation_bits[index];
            state.write_gte_data(mac_registers[index],
                static_cast<std::uint32_t>(scaled));
            state.write_gte_data(ir_registers[index],
                static_cast<std::uint32_t>(clamped) & 0xFFFFU);
            const auto color_component = scaled >> 4U;
            const auto saturated_color = color_component < 0 ? 0LL
                : color_component > 255LL ? 255LL : color_component;
            if (color_component < 0 || color_component > 255LL)
                flag |= 1U << color_saturation_bits[index];
            rgb |= static_cast<std::uint32_t>(saturated_color) << (index * 8U);
        }
        state.write_gte_data(20U, state.read_gte_data(21U));
        state.write_gte_data(21U, state.read_gte_data(22U));
        state.write_gte_data(22U, rgb);
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_gpl: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;
        const auto ir0 = static_cast<std::int64_t>(
            state.read_gte_data(8U) & 0xFFFFU);
        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> positive_overflow_bits{30U, 29U, 28U};
        constexpr std::array<std::uint8_t, 3U> negative_overflow_bits{27U, 26U, 25U};
        constexpr std::array<std::uint8_t, 3U> saturation_bits{24U, 23U, 22U};
        constexpr std::array<std::uint8_t, 3U> color_saturation_bits{21U, 20U, 19U};
        std::uint32_t rgb = state.read_gte_data(6U) & 0xFF000000U;
        constexpr auto accumulator_max = (std::int64_t{1} << 43U) - 1;
        constexpr auto accumulator_min = -(std::int64_t{1} << 43U);
        std::uint32_t flag = 0U;
        for (std::size_t index = 0U; index < ir_registers.size(); ++index) {
            const auto ir = static_cast<std::int16_t>(
                state.read_gte_data(ir_registers[index]) & 0xFFFFU);
            const auto previous_mac = signed_value(
                state.read_gte_data(mac_registers[index]));
            const auto accumulator = static_cast<std::int64_t>(previous_mac) *
                (std::int64_t{1} << shift) +
                static_cast<std::int64_t>(ir) * ir0;
            if (accumulator > accumulator_max)
                flag |= 1U << positive_overflow_bits[index];
            if (accumulator < accumulator_min)
                flag |= 1U << negative_overflow_bits[index];
            const auto scaled = accumulator >> shift;
            const auto minimum = limit_mode ? 0LL : -32768LL;
            const auto clamped = scaled < minimum ? minimum
                : scaled > 32767LL ? 32767LL : scaled;
            if (scaled < minimum || scaled > 32767LL)
                flag |= 1U << saturation_bits[index];
            state.write_gte_data(mac_registers[index],
                static_cast<std::uint32_t>(accumulator));
            state.write_gte_data(ir_registers[index],
                static_cast<std::uint32_t>(clamped) & 0xFFFFU);
            const auto color_component = scaled >> 4U;
            const auto saturated_color = color_component < 0 ? 0LL
                : color_component > 255LL ? 255LL : color_component;
            if (color_component < 0 || color_component > 255LL)
                flag |= 1U << color_saturation_bits[index];
            rgb |= static_cast<std::uint32_t>(saturated_color) << (index * 8U);
        }
        state.write_gte_data(20U, state.read_gte_data(21U));
        state.write_gte_data(21U, state.read_gte_data(22U));
        state.write_gte_data(22U, rgb);
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_rtps:
    case Operation::gte_rtpt: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;

        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;
        const bool triple = instruction.operation == Operation::gte_rtpt;
        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> positive_overflow_bits{30U, 29U, 28U};
        constexpr std::array<std::uint8_t, 3U> negative_overflow_bits{27U, 26U, 25U};
        constexpr std::array<std::uint8_t, 3U> ir_saturation_bits{24U, 23U, 22U};
        constexpr std::array<std::uint8_t, 3U> translation_registers{5U, 6U, 7U};
        constexpr auto accumulator_max = (std::int64_t{1} << 43U) - 1;
        constexpr auto accumulator_min = -(std::int64_t{1} << 43U);
        constexpr auto accumulator_mask = (std::uint64_t{1} << 44U) - 1U;
        constexpr auto accumulator_sign = std::uint64_t{1} << 43U;

        std::array<std::int64_t, 9U> rotation{};
        for (std::size_t row = 0U; row < 3U; ++row) {
            for (std::size_t column = 0U; column < 3U; ++column) {
                const auto element = row * 3U + column;
                const auto packed = state.read_gte_control(element / 2U);
                rotation[element] = static_cast<std::int16_t>(
                    static_cast<std::uint16_t>(
                        packed >> ((element & 1U) * 16U)));
            }
        }

        std::uint32_t flag = 0U;
        const auto vertex_count = triple ? 3U : 1U;
        for (std::uint32_t vertex_index = 0U;
             vertex_index < vertex_count; ++vertex_index) {
            const auto vertex_register = vertex_index * 2U;
            const std::array<std::int64_t, 3U> vertex{
                static_cast<std::int16_t>(
                    state.read_gte_data(vertex_register) & 0xFFFFU),
                static_cast<std::int16_t>(
                    state.read_gte_data(vertex_register) >> 16U),
                static_cast<std::int16_t>(
                    state.read_gte_data(vertex_register + 1U) & 0xFFFFU)};
            std::array<std::int64_t, 3U> transformed{};
            for (std::size_t row = 0U; row < 3U; ++row) {
                auto accumulator = static_cast<std::int64_t>(
                    signed_value(state.read_gte_control(
                        translation_registers[row]))) * 4096;
                for (std::size_t column = 0U; column < 3U; ++column) {
                    accumulator += rotation[row * 3U + column] * vertex[column];
                    if (accumulator > accumulator_max)
                        flag |= 1U << positive_overflow_bits[row];
                    if (accumulator < accumulator_min)
                        flag |= 1U << negative_overflow_bits[row];
                    const auto wrapped =
                        static_cast<std::uint64_t>(accumulator) & accumulator_mask;
                    accumulator = (wrapped & accumulator_sign) != 0U
                        ? static_cast<std::int64_t>(wrapped) -
                            (std::int64_t{1} << 44U)
                        : static_cast<std::int64_t>(wrapped);
                }
                const auto scaled = accumulator >> shift;
                transformed[row] = scaled;
                const auto minimum = limit_mode ? 0LL : -32768LL;
                const auto clamped = scaled < minimum ? minimum
                    : scaled > 32767LL ? 32767LL : scaled;
                // The RTPS family tests IR3's lower-bound flag with LM clear.
                const auto flag_minimum = row == 2U ? -32768LL : minimum;
                if (scaled < flag_minimum || scaled > 32767LL)
                    flag |= 1U << ir_saturation_bits[row];
                state.write_gte_data(mac_registers[row],
                    static_cast<std::uint32_t>(scaled));
                state.write_gte_data(ir_registers[row],
                    static_cast<std::uint32_t>(clamped) & 0xFFFFU);
            }

            const auto depth = transformed[2] >> (12U - shift);
            std::uint32_t sz3 = 0U;
            if (depth < 0) {
                flag |= 1U << 18U;
            } else if (depth > 0xFFFFLL) {
                flag |= 1U << 18U;
                sz3 = 0xFFFFU;
            } else {
                sz3 = static_cast<std::uint32_t>(depth);
            }

            const auto h = static_cast<std::uint16_t>(
                state.read_gte_control(26U) & 0xFFFFU);
            const auto division = gte_unr_divide(
                h, static_cast<std::uint16_t>(sz3));
            const auto quotient = division.quotient;
            if (division.overflow) flag |= 1U << 17U;

            const auto project = [&](std::size_t axis,
                    std::uint8_t offset_register,
                    std::uint8_t saturation_bit) {
                const auto offset =
                    signed_value(state.read_gte_control(offset_register));
                const auto ir = static_cast<std::int16_t>(
                    state.read_gte_data(ir_registers[axis]) & 0xFFFFU);
                const auto mac0 =
                    static_cast<std::int64_t>(quotient) * ir + offset;
                if (mac0 > std::numeric_limits<std::int32_t>::max())
                    flag |= 1U << 16U;
                if (mac0 < std::numeric_limits<std::int32_t>::min())
                    flag |= 1U << 15U;
                state.write_gte_data(24U, static_cast<std::uint32_t>(mac0));
                const auto screen = mac0 >> 16U;
                const auto clamped = screen < -1024LL ? -1024LL
                    : screen > 1023LL ? 1023LL : screen;
                if (screen < -1024LL || screen > 1023LL)
                    flag |= 1U << saturation_bit;
                return static_cast<std::uint16_t>(clamped);
            };

            const auto sx = project(0U, 24U, 14U);
            const auto sy = project(1U, 25U, 13U);
            const auto screen_xy = static_cast<std::uint32_t>(sx) |
                (static_cast<std::uint32_t>(sy) << 16U);

            state.write_gte_data(16U, state.read_gte_data(17U));
            state.write_gte_data(17U, state.read_gte_data(18U));
            state.write_gte_data(18U, state.read_gte_data(19U));
            state.write_gte_data(19U, sz3);
            state.write_gte_data(12U, state.read_gte_data(13U));
            state.write_gte_data(13U, state.read_gte_data(14U));
            state.write_gte_data(14U, screen_xy);
            state.write_gte_data(15U, screen_xy);

            // RTPT computes depth cueing only for V2; RTPS does it for V0.
            if (vertex_index + 1U == vertex_count) {
                const auto dqa = static_cast<std::int16_t>(
                    state.read_gte_control(27U) & 0xFFFFU);
                const auto dqb = signed_value(state.read_gte_control(28U));
                const auto depth_cue_mac0 =
                    static_cast<std::int64_t>(quotient) * dqa + dqb;
                if (depth_cue_mac0 > std::numeric_limits<std::int32_t>::max())
                    flag |= 1U << 16U;
                if (depth_cue_mac0 < std::numeric_limits<std::int32_t>::min())
                    flag |= 1U << 15U;
                state.write_gte_data(24U,
                    static_cast<std::uint32_t>(depth_cue_mac0));
                const auto depth_cue = depth_cue_mac0 >> 12U;
                const auto ir0 = depth_cue < 0 ? 0LL
                    : depth_cue > 0x1000LL ? 0x1000LL : depth_cue;
                if (depth_cue < 0 || depth_cue > 0x1000LL)
                    flag |= 1U << 12U;
                state.write_gte_data(8U, static_cast<std::uint32_t>(ir0));
            }
        }
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_mvmva: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;

        const auto matrix_selector = (instruction.raw >> 17U) & 3U;
        const auto vector_selector = (instruction.raw >> 15U) & 3U;
        const auto translation_selector = (instruction.raw >> 13U) & 3U;
        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;

        std::array<std::int64_t, 9U> matrix{};
        for (std::size_t row = 0U; row < 3U; ++row) {
            for (std::size_t column = 0U; column < 3U; ++column) {
                const auto element = row * 3U + column;
                const auto packed = state.read_gte_control(
                    (matrix_selector == 0U ? 0U :
                     matrix_selector == 1U ? 8U : 16U) + element / 2U);
                const auto half = static_cast<std::uint16_t>(
                    packed >> ((element & 1U) * 16U));
                matrix[element] = static_cast<std::int16_t>(half);
            }
        }
        if (matrix_selector == 3U) {
            const auto red = static_cast<std::int64_t>(
                state.read_gte_data(6U) & 0xFFU) * 16;
            const auto ir0 = static_cast<std::int16_t>(
                state.read_gte_data(8U) & 0xFFFFU);
            const auto rt13 = static_cast<std::int16_t>(
                state.read_gte_control(1U) & 0xFFFFU);
            const auto rt22 = static_cast<std::int16_t>(
                state.read_gte_control(2U) & 0xFFFFU);
            matrix = {-red, red, ir0, rt13, rt13, rt13,
                rt22, rt22, rt22};
        }

        std::array<std::int64_t, 3U> vector{};
        if (vector_selector == 3U) {
            for (std::size_t index = 0U; index < vector.size(); ++index)
                vector[index] = static_cast<std::int16_t>(
                    state.read_gte_data(9U + index) & 0xFFFFU);
        } else {
            constexpr std::array<std::uint8_t, 3U> vector_registers{
                0U, 2U, 4U};
            const auto vector_base = vector_registers[vector_selector];
            vector = {
                static_cast<std::int16_t>(
                    state.read_gte_data(vector_base) & 0xFFFFU),
                static_cast<std::int16_t>(
                    state.read_gte_data(vector_base) >> 16U),
                static_cast<std::int16_t>(
                    state.read_gte_data(vector_base + 1U) & 0xFFFFU)};
        }
        constexpr std::array<std::uint8_t, 3U> translation_registers{
            5U, 13U, 21U};
        std::array<std::int64_t, 3U> translation{};
        if (translation_selector != 3U) {
            const auto base = translation_registers[translation_selector];
            for (std::size_t index = 0U; index < translation.size(); ++index)
                translation[index] = signed_value(state.read_gte_control(base + index));
        }

        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> positive_overflow_bits{30U, 29U, 28U};
        constexpr std::array<std::uint8_t, 3U> negative_overflow_bits{27U, 26U, 25U};
        constexpr std::array<std::uint8_t, 3U> saturation_bits{24U, 23U, 22U};
        constexpr auto accumulator_max = (std::int64_t{1} << 43U) - 1;
        constexpr auto accumulator_min = -(std::int64_t{1} << 43U);
        std::uint32_t flag = 0U;
        for (std::size_t row = 0U; row < 3U; ++row) {
            if (translation_selector == 2U) {
                // MVMVA's FC selection is a hardware quirk: the translation
                // plus first matrix column is evaluated only for the IR
                // saturation flags (always with LM=0). MAC/IR output is
                // restarted from zero and uses columns two and three only.
                const auto discarded = translation[row] * 4096 +
                    matrix[row * 3U] * vector[0U];
                const auto discarded_scaled = discarded >> shift;
                if (discarded_scaled < -32768LL ||
                    discarded_scaled > 32767LL)
                    flag |= 1U << saturation_bits[row];
            }

            auto accumulator = translation_selector == 2U
                ? std::int64_t{0} : translation[row] * 4096;
            const auto first_column = translation_selector == 2U ? 1U : 0U;
            constexpr auto accumulator_mask = (std::uint64_t{1} << 44U) - 1U;
            constexpr auto accumulator_sign = std::uint64_t{1} << 43U;
            for (std::size_t column = first_column; column < 3U; ++column) {
                accumulator += matrix[row * 3U + column] * vector[column];
                if (accumulator > accumulator_max)
                    flag |= 1U << positive_overflow_bits[row];
                if (accumulator < accumulator_min)
                    flag |= 1U << negative_overflow_bits[row];
                // The GTE wraps the internal accumulator to signed 44-bit
                // after each addition; a later term cannot erase an earlier
                // overflow flag.
                const auto wrapped = static_cast<std::uint64_t>(accumulator) &
                    accumulator_mask;
                accumulator = (wrapped & accumulator_sign) != 0U
                    ? static_cast<std::int64_t>(wrapped) -
                        (std::int64_t{1} << 44U)
                    : static_cast<std::int64_t>(wrapped);
            }
            const auto scaled = accumulator >> shift;
            const auto minimum = limit_mode ? 0LL : -32768LL;
            const auto clamped = scaled < minimum ? minimum
                : scaled > 32767LL ? 32767LL : scaled;
            if (scaled < minimum || scaled > 32767LL)
                flag |= 1U << saturation_bits[row];
            state.write_gte_data(mac_registers[row],
                static_cast<std::uint32_t>(accumulator));
            state.write_gte_data(ir_registers[row],
                static_cast<std::uint32_t>(clamped) & 0xFFFFU);
        }
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_op: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const auto ir1 = static_cast<std::int16_t>(
            state.read_gte_data(9U) & 0xFFFFU);
        const auto ir2 = static_cast<std::int16_t>(
            state.read_gte_data(10U) & 0xFFFFU);
        const auto ir3 = static_cast<std::int16_t>(
            state.read_gte_data(11U) & 0xFFFFU);
        const auto r11 = static_cast<std::int16_t>(
            state.read_gte_control(0U) & 0xFFFFU);
        const auto r22 = static_cast<std::int16_t>(
            state.read_gte_control(2U) & 0xFFFFU);
        const auto r33 = static_cast<std::int16_t>(
            state.read_gte_control(4U) & 0xFFFFU);
        const std::array<std::int64_t, 3U> mac{
            static_cast<std::int64_t>(ir3) * r22 -
                static_cast<std::int64_t>(ir2) * r33,
            static_cast<std::int64_t>(ir1) * r33 -
                static_cast<std::int64_t>(ir3) * r11,
            static_cast<std::int64_t>(ir2) * r11 -
                static_cast<std::int64_t>(ir1) * r22};
        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> saturation_bits{24U, 23U, 22U};
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;
        std::uint32_t flag = 0U;
        for (std::size_t index = 0U; index < mac.size(); ++index) {
            const auto scaled = mac[index] >> shift;
            const auto minimum = limit_mode ? 0LL : -32768LL;
            const auto clamped = scaled < minimum ? minimum
                : scaled > 32767LL ? 32767LL : scaled;
            if (scaled < minimum || scaled > 32767LL)
                flag |= 1U << saturation_bits[index];
            state.write_gte_data(mac_registers[index],
                static_cast<std::uint32_t>(mac[index]));
            state.write_gte_data(ir_registers[index],
                static_cast<std::uint32_t>(clamped) & 0xFFFFU);
        }
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_sqr: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto shift = (instruction.raw & (1U << 19U)) != 0U ? 12U : 0U;
        const bool limit_mode = (instruction.raw & (1U << 10U)) != 0U;
        constexpr std::array<std::uint8_t, 3U> ir_registers{9U, 10U, 11U};
        constexpr std::array<std::uint8_t, 3U> mac_registers{25U, 26U, 27U};
        constexpr std::array<std::uint8_t, 3U> saturation_bits{24U, 23U, 22U};
        std::uint32_t flag = 0U;
        for (std::size_t index = 0U; index < ir_registers.size(); ++index) {
            const auto ir = static_cast<std::int16_t>(
                state.read_gte_data(ir_registers[index]) & 0xFFFFU);
            const auto mac = static_cast<std::int64_t>(ir) *
                static_cast<std::int64_t>(ir);
            const auto scaled = mac >> shift;
            const auto minimum = limit_mode ? 0LL : -32768LL;
            const auto clamped = scaled < minimum ? minimum
                : scaled > 32767LL ? 32767LL : scaled;
            if (scaled < minimum || scaled > 32767LL)
                flag |= 1U << saturation_bits[index];
            state.write_gte_data(mac_registers[index],
                static_cast<std::uint32_t>(mac));
            state.write_gte_data(ir_registers[index],
                static_cast<std::uint32_t>(clamped) & 0xFFFFU);
        }
        if (flag != 0U) flag |= 1U << 31U;
        state.write_gte_control(31U, flag);
        break;
    }
    case Operation::gte_avsz3:
    case Operation::gte_avsz4: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const bool four_vertices = operation == Operation::gte_avsz4;
        const auto first_register = four_vertices ? 16U : 17U;
        const auto zsf_register = four_vertices ? 30U : 29U;
        std::int64_t depth_sum = 0;
        for (std::size_t index = 0U; index < (four_vertices ? 4U : 3U); ++index)
            depth_sum += static_cast<std::uint16_t>(
                state.read_gte_data(first_register + index) & 0xFFFFU);
        const auto zsf = static_cast<std::int16_t>(
            state.read_gte_control(zsf_register) & 0xFFFFU);
        const auto mac0 = depth_sum * static_cast<std::int64_t>(zsf);
        const auto scaled_depth = mac0 >> 12U;
        std::uint32_t flag = 0U;
        if (mac0 > static_cast<std::int64_t>(
                std::numeric_limits<std::int32_t>::max()))
            flag |= 1U << 16U;
        if (mac0 < static_cast<std::int64_t>(
                std::numeric_limits<std::int32_t>::min()))
            flag |= 1U << 15U;
        std::uint32_t otz = 0U;
        if (scaled_depth < 0) {
            flag |= 1U << 18U;
        } else if (scaled_depth > 0xFFFF) {
            flag |= 1U << 18U;
            otz = 0xFFFFU;
        } else {
            otz = static_cast<std::uint32_t>(scaled_depth);
        }
        if (flag != 0U) flag |= 1U << 31U;
        write_gte_data = true;
        gte_destination = 24U; // MAC0
        gte_value = static_cast<std::uint32_t>(mac0);
        write_gte_flag = true;
        gte_control_destination = 31U;
        gte_control_value = flag;
        // OTZ is an unsigned 16-bit depth result in data register 7.
        write_gte_otz = true;
        gte_otz_value = otz;
        break;
    }
    case Operation::gte_nclip: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        if ((state.read_cop0(cop0_status) & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto sx0 = static_cast<std::int16_t>(
            state.read_gte_data(12U) & 0xFFFFU);
        const auto sy0 = static_cast<std::int16_t>(
            state.read_gte_data(12U) >> 16U);
        const auto sx1 = static_cast<std::int16_t>(
            state.read_gte_data(13U) & 0xFFFFU);
        const auto sy1 = static_cast<std::int16_t>(
            state.read_gte_data(13U) >> 16U);
        const auto sx2 = static_cast<std::int16_t>(
            state.read_gte_data(14U) & 0xFFFFU);
        const auto sy2 = static_cast<std::int16_t>(
            state.read_gte_data(14U) >> 16U);
        const auto mac0 = static_cast<std::int64_t>(sx0) * sy1 +
            static_cast<std::int64_t>(sx1) * sy2 +
            static_cast<std::int64_t>(sx2) * sy0 -
            static_cast<std::int64_t>(sx0) * sy2 -
            static_cast<std::int64_t>(sx1) * sy0 -
            static_cast<std::int64_t>(sx2) * sy1;
        constexpr auto mac0_max = static_cast<std::int64_t>(
            std::numeric_limits<std::int32_t>::max());
        constexpr auto mac0_min = static_cast<std::int64_t>(
            std::numeric_limits<std::int32_t>::min());
        std::uint32_t flag = 0U;
        if (mac0 > mac0_max) flag |= 1U << 16U;
        if (mac0 < mac0_min) flag |= 1U << 15U;
        if (flag != 0U) flag |= 1U << 31U;
        write_gte_data = true;
        gte_destination = 24U; // MAC0
        gte_value = static_cast<std::uint32_t>(mac0);
        write_gte_flag = true;
        gte_control_destination = 31U;
        gte_control_value = flag;
        break;
    }
    case Operation::mfc2:
    case Operation::cfc2:
    case Operation::mtc2:
    case Operation::ctc2: {
        constexpr std::uint32_t cop0_status_cu2 = 1U << 30U;
        const auto status = state.read_cop0(cop0_status);
        if ((status & cop0_status_cu2) == 0U)
            return StepResult::coprocessor_unusable_2;
        const auto reg = instruction.coprocessor_register;
        if (operation == Operation::mfc2 || operation == Operation::cfc2) {
            schedule_load = true;
            load_value = operation == Operation::mfc2
                ? state.read_gte_data(reg)
                : state.read_gte_control(reg);
        } else {
            gte_destination = reg;
            gte_value = rt_value;
            write_gte_data = operation == Operation::mtc2;
            write_gte_control = operation == Operation::ctc2;
        }
        break;
    }
    case Operation::lwc0:
    case Operation::swc0:
        // The PS1 has no usable COP0 load/store data path. Both encodings
        // raise CpU regardless of CU0; no effective-address or bus access
        // is performed.
        return StepResult::coprocessor_unusable;
    case Operation::cop0_nop: {
        // Unused COP0 transfer/command encodings are inert, but still pass
        // through the normal COP0 enable check.
        constexpr std::uint32_t cop0_status_cu0 = 1U << 28U;
        const auto status = state.read_cop0(cop0_status);
        if ((status & cop0_status_ku_current) != 0U &&
            (status & cop0_status_cu0) == 0U)
            return StepResult::coprocessor_unusable;
        break;
    }
    case Operation::mfc0:
    case Operation::mtc0:
    case Operation::rfe: {
        // PS1 COP0 registers 16-31 are the non-existent register window:
        // MFC0/MTC0 access there is not gated by CU0. Ordinary registers
        // (0-15) and RFE still require kernel mode or Status.CU0.
        constexpr std::uint32_t cop0_status_cu0 = 1U << 28U;
        const auto status = state.read_cop0(cop0_status);
        const auto cop0_reg = instruction.coprocessor_register;
        const bool requires_cu0 =
            operation == Operation::rfe || cop0_reg < 16U;
        if (requires_cu0 &&
            (status & cop0_status_ku_current) != 0U &&
            (status & cop0_status_cu0) == 0U) {
            return StepResult::coprocessor_unusable;
        }
        if (operation == Operation::mfc0) {
            write_register = false;
            // PS1 COP0 registers 16-31 do not exist. MFC0 from this
            // window neither faults nor modifies rt; it does not schedule
            // a delayed load. Keep the special no-CU0 access behavior.
            if (cop0_reg < 16U) {
                schedule_load = true;
                load_value = state.read_cop0(cop0_reg);
            }
        } else if (operation == Operation::mtc0) {
            const auto reg = instruction.coprocessor_register;
            // Only the implemented PS1 COP0 write registers accept MTC0.
            // Read-only (TAR, BadVaddr, EPC, PRID) and N/A registers ignore
            // writes rather than raising Reserved Instruction.
            write_cop0 = reg == 3U || reg == 5U || reg == cop0_dcic ||
                reg == 9U || reg == 11U || reg == cop0_status ||
                reg == cop0_cause;
            cop0_destination = reg;
            cop0_value = rt_value;
            if (reg == cop0_status) {
                // PS1 COP0 Status bits 6-7, 20-21 and 23-27 are
                // unimplemented and read back as zero.
                constexpr std::uint32_t unused_status_bits =
                    (0x3U << 6U) | (1U << 20U) | (1U << 21U) |
                    (0x1FU << 23U);
                cop0_value &= ~unused_status_bits;
            }
            if (reg == cop0_dcic) {
                // PS1 DCIC bits 6-11 and 16-22 are unused and read as zero.
                // Preserve bits 14-15: their writable behavior is unknown.
                constexpr std::uint32_t unused_dcic_bits =
                    (0x3FU << 6U) | (0x7FU << 16U);
                cop0_value &= ~unused_dcic_bits;
            }
            if (reg == cop0_cause) {
                cop0_value = (state.read_cop0(cop0_cause) & ~0x300U) |
                    (rt_value & 0x300U);
            }
        } else {
            write_cop0 = true;
            cop0_destination = cop0_status;
            const auto current_status = state.read_cop0(cop0_status);
            cop0_value = (current_status & ~0x0FU) |
                ((current_status >> 2U) & 0x0FU);
        }
        break;
    }
    case Operation::lb:
    case Operation::lbu:    case Operation::lh:
    case Operation::lhu:
    case Operation::lw:
    case Operation::lwl:
    case Operation::lwr:
    case Operation::sb:
    case Operation::sh:
    case Operation::sw:
    case Operation::swl:
    case Operation::swr: {
        if (memory == nullptr) return StepResult::unsupported_instruction;
        const auto address = rs_value + immediate_bits;
        if ((state.read_cop0(cop0_status) & cop0_status_ku_current) != 0U &&
            address > 0x7FFFFFFFU) {
            return StepResult::address_error;
        }
        const auto aligned_address = address & ~3U;
        const auto offset = address & 3U;
        const bool discard_cpu_stores =
            (state.read_cop0(cop0_dcic) & cop0_dcic_discard_stores_mask) != 0U;
        auto access = MemoryAccess::success;
        std::uint8_t byte_value = 0U;
        std::uint16_t half_value = 0U;
        std::uint32_t word_value = 0U;
        bool isolated_instruction_cache = false;
        bool instruction_cache_tag_mode = false;
        if ((state.read_cop0(cop0_status) & (1U << 16U)) != 0U) {
            if constexpr (requires(const Memory& candidate) {
                candidate.instruction_cache_enabled();
                candidate.instruction_cache_tag_mode();
            }) {
                isolated_instruction_cache = memory->instruction_cache_enabled();
                instruction_cache_tag_mode = memory->instruction_cache_tag_mode();
            }
        }
        const auto read_word = [&](std::uint32_t target, std::uint32_t& result) noexcept {
            if (isolated_instruction_cache)
                return state.instruction_cache().isolated_read(
                    target, instruction_cache_tag_mode, result)
                    ? MemoryAccess::success : MemoryAccess::unmapped;
            return memory->read32(target, result);
        };
        const auto write_word = [&](std::uint32_t target, std::uint32_t value) noexcept {
            if (isolated_instruction_cache)
                return state.instruction_cache().isolated_write(
                    target, instruction_cache_tag_mode, value)
                    ? MemoryAccess::success : MemoryAccess::unmapped;
            return memory->write32(target, value);
        };
        const auto write_masked_word = [&](
            std::uint32_t target, std::uint32_t value,
            std::uint8_t byte_enable) noexcept {
            if (isolated_instruction_cache) {
                std::uint32_t previous = 0U;
                if (read_word(target, previous) != MemoryAccess::success)
                    return MemoryAccess::unmapped;
                for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
                    if ((byte_enable & (1U << lane)) == 0U) continue;
                    const auto mask = 0xFFU << (lane * 8U);
                    previous = (previous & ~mask) | (value & mask);
                }
                return write_word(target, previous);
            }
            if constexpr (requires(Memory& candidate, std::uint32_t a,
                    std::uint32_t v, std::uint8_t mask) {
                candidate.write_masked32(a, v, mask);
            }) {
                return memory->write_masked32(target, value, byte_enable);
            } else {
                std::uint32_t previous = 0U;
                if (read_word(target, previous) != MemoryAccess::success)
                    return MemoryAccess::unmapped;
                for (std::uint32_t lane = 0U; lane < 4U; ++lane) {
                    if ((byte_enable & (1U << lane)) == 0U) continue;
                    const auto mask = 0xFFU << (lane * 8U);
                    previous = (previous & ~mask) | (value & mask);
                }
                return write_word(target, previous);
            }
        };
        const auto read_byte = [&](std::uint32_t target, std::uint8_t& result) noexcept {
            if (!isolated_instruction_cache) return memory->read8(target, result);
            std::uint32_t data = 0U;
            if (read_word(target & ~3U, data) != MemoryAccess::success)
                return MemoryAccess::unmapped;
            result = static_cast<std::uint8_t>(data >> ((target & 3U) * 8U));
            return MemoryAccess::success;
        };
        const auto read_half = [&](std::uint32_t target, std::uint16_t& result) noexcept {
            if (!isolated_instruction_cache) return memory->read16(target, result);
            std::uint32_t data = 0U;
            if (read_word(target & ~3U, data) != MemoryAccess::success)
                return MemoryAccess::unmapped;
            result = static_cast<std::uint16_t>(data >> ((target & 2U) * 8U));
            return MemoryAccess::success;
        };
        const auto write_byte = [&](std::uint32_t target, std::uint8_t value) noexcept {
            if (!isolated_instruction_cache) return memory->write8(target, value);
            const auto shift = (target & 3U) * 8U;
            std::uint32_t data = 0U;
            if (read_word(target & ~3U, data) != MemoryAccess::success)
                return MemoryAccess::unmapped;
            data = (data & ~(0xFFU << shift)) | (static_cast<std::uint32_t>(value) << shift);
            return write_word(target & ~3U, data);
        };
        const auto write_half = [&](std::uint32_t target, std::uint16_t value) noexcept {
            if (!isolated_instruction_cache) return memory->write16(target, value);
            const auto shift = (target & 2U) * 8U;
            std::uint32_t data = 0U;
            if (read_word(target & ~3U, data) != MemoryAccess::success)
                return MemoryAccess::unmapped;
            data = (data & ~(0xFFFFU << shift)) | (static_cast<std::uint32_t>(value) << shift);
            return write_word(target & ~3U, data);
        };
        const auto suspend_store_if_full = [&]() noexcept -> StepResult {
            if (discard_cpu_stores || isolated_instruction_cache)
                return StepResult::executed;
            if constexpr (requires(Memory& candidate,
                    const DecodedInstruction& decoded, std::uint32_t target) {
                candidate.suspend_store_if_full(decoded, target);
            }) {
                return memory->suspend_store_if_full(instruction, address);
            }
            return StepResult::executed;
        };
        switch (operation) {
        case Operation::lb:
        case Operation::lbu:
            access = read_byte(address, byte_value);
            if (access != MemoryAccess::success) return StepResult::unmapped_memory;
            if (!transform_cpu_memory_load(
                    operation, address, byte_value, rt_value, load_value))
                return StepResult::address_error;
            schedule_load = true;
            break;
        case Operation::lh:
        case Operation::lhu:
            if ((address & 1U) != 0U) return StepResult::address_error;
            access = read_half(address, half_value);
            if (access != MemoryAccess::success) return StepResult::unmapped_memory;
            if (!transform_cpu_memory_load(
                    operation, address, half_value, rt_value, load_value))
                return StepResult::address_error;
            schedule_load = true;
            break;
        case Operation::lw:
            if ((address & 3U) != 0U) return StepResult::address_error;
            access = read_word(address, word_value);
            if (access != MemoryAccess::success) return StepResult::unmapped_memory;
            if (!transform_cpu_memory_load(
                    operation, address, word_value, rt_value, load_value))
                return StepResult::address_error;
            schedule_load = true;
            break;
        case Operation::lwl:
        case Operation::lwr:
            access = read_word(aligned_address, word_value);
            if (access != MemoryAccess::success) return StepResult::unmapped_memory;
            if (!transform_cpu_memory_load(
                    operation, address, word_value, merge_base_value, load_value))
                return StepResult::address_error;
            schedule_load = true;
            break;
        case Operation::sb: {
            if (!discard_cpu_stores) {
                const auto suspended = suspend_store_if_full();
                if (suspended != StepResult::executed) return suspended;
                access = write_byte(address, static_cast<std::uint8_t>(rt_value));
            }
            break;
        }
        case Operation::sh: {
            if ((address & 1U) != 0U) return StepResult::address_error;
            if (!discard_cpu_stores) {
                const auto suspended = suspend_store_if_full();
                if (suspended != StepResult::executed) return suspended;
                access = write_half(address, static_cast<std::uint16_t>(rt_value));
            }
            break;
        }
        case Operation::sw: {
            if ((address & 3U) != 0U) return StepResult::address_error;
            if (!discard_cpu_stores) {
                const auto suspended = suspend_store_if_full();
                if (suspended != StepResult::executed) return suspended;
                access = write_word(address, rt_value);
            }
            break;
        }
        case Operation::swl: {
            if (!discard_cpu_stores) {
                const auto suspended = suspend_store_if_full();
                if (suspended != StepResult::executed) return suspended;
            }
            std::uint8_t byte_enable = 0U;
            if (offset == 0U) { word_value = rt_value >> 24U; byte_enable = 0x01U; }
            else if (offset == 1U) { word_value = rt_value >> 16U; byte_enable = 0x03U; }
            else if (offset == 2U) { word_value = rt_value >> 8U; byte_enable = 0x07U; }
            else { word_value = rt_value; byte_enable = 0x0FU; }
            if (!discard_cpu_stores)
                access = write_masked_word(aligned_address, word_value, byte_enable);
            break;
        }
        case Operation::swr: {
            if (!discard_cpu_stores) {
                const auto suspended = suspend_store_if_full();
                if (suspended != StepResult::executed) return suspended;
            }
            std::uint8_t byte_enable = 0U;
            if (offset == 0U) { word_value = rt_value; byte_enable = 0x0FU; }
            else if (offset == 1U) { word_value = rt_value << 8U; byte_enable = 0x0EU; }
            else if (offset == 2U) { word_value = rt_value << 16U; byte_enable = 0x0CU; }
            else { word_value = rt_value << 24U; byte_enable = 0x08U; }
            if (!discard_cpu_stores)
                access = write_masked_word(aligned_address, word_value, byte_enable);
            break;
        }
        default:
            break;
        }
        if (access != MemoryAccess::success) return StepResult::unmapped_memory;
        break;
    }
    case Operation::beq:
    case Operation::bne:
    case Operation::blez:
    case Operation::bgtz:
    case Operation::bltz:
    case Operation::bgez:
    case Operation::bltzal:
    case Operation::bgezal:
    case Operation::bc0f:
    case Operation::bc0t: {
        const bool cop0_branch = operation == Operation::bc0f ||
            operation == Operation::bc0t;
        // Unlike MFC0/MTC0, PS1 BC0F/BC0T require CU0 even in kernel mode.
        if (cop0_branch &&
            (state.read_cop0(cop0_status) & (1U << 28U)) == 0U) {
            return StepResult::coprocessor_unusable;
        }
        if ((operation == Operation::blez || operation == Operation::bgtz) &&
            instruction.rt != 0U) {
            return StepResult::reserved_instruction;
        }
        bool taken = false;
        switch (operation) {
        case Operation::beq: taken = rs_value == rt_value; break;
        case Operation::bne: taken = rs_value != rt_value; break;
        case Operation::blez: taken = signed_rs <= 0; break;
        case Operation::bgtz: taken = signed_rs > 0; break;
        case Operation::bltz:
        case Operation::bltzal: taken = signed_rs < 0; break;
        case Operation::bgez:
        case Operation::bgezal: taken = signed_rs >= 0; break;
        case Operation::bc0f: taken = true; break;
        case Operation::bc0t: taken = false; break;
        default: break;
        }
        // The PS1 coprocessor condition input is hardwired false. Both forms
        // still execute a delay slot: BC0F always takes, BC0T never takes.
        schedule_branch = true;
        if (taken) {
            branch_taken = true;
            branch_destination = branch_target(instruction_pc, instruction.immediate);
        }
        // R3000A BLTZAL/BGEZAL write the link register regardless of
        // whether the condition is satisfied. signed_rs was captured before
        // this write, so rs == $ra still tests the pre-link value.
        if (operation == Operation::bltzal || operation == Operation::bgezal) {
            write_register = true;
            destination = 31U;
            result_value = instruction_pc + 8U;
        }
        break;
    }
    case Operation::j:
    case Operation::jal:
        schedule_branch = true;
        branch_taken = true;
        branch_destination = ((instruction_pc + 4U) & 0xF0000000U) |
            (instruction.jump_index << 2U);
        if (operation == Operation::jal) {
            write_register = true;
            destination = 31U;
            result_value = instruction_pc + 8U;
        }
        break;
    case Operation::jr:
    case Operation::jalr:
        schedule_branch = true;
        branch_taken = true;
        branch_destination = rs_value;
        if (operation == Operation::jalr) {
            write_register = true;
            destination = instruction.rd;
            result_value = instruction_pc + 8U;
        }
        break;
    default:        return StepResult::unsupported_instruction;
    }

    state.set_pc(sequential_pc);
    state.set_next_pc(schedule_branch && branch_taken
        ? branch_destination
        : after_sequential_pc);
    state.set_in_delay_slot(schedule_branch);
    if (schedule_branch)
        state.set_delay_slot_branch(branch_taken, branch_destination);

    if (was_delay_slot) {
        state.set_in_delay_slot(false);
    }
    if (state.has_pending_load()) {
        state.write_gpr(state.pending_load_register(), state.pending_load_value());
    }
    state.clear_pending_load();
    if (write_register) {
        state.write_gpr(destination, result_value);
    }
    if (schedule_load) {
        state.schedule_load(instruction.rt, load_value);
    }
    if (write_hi) {
        state.set_hi(hi_value);
    }
    if (write_lo) {
        state.set_lo(lo_value);
    }
    if (write_cop0) {
        state.write_cop0(cop0_destination, cop0_value);
    }
    if (write_gte_data) state.write_gte_data(gte_destination, gte_value);
    if (write_gte_control)
        state.write_gte_control(gte_destination, gte_value);
    if (write_gte_flag)
        state.write_gte_control(gte_control_destination, gte_control_value);
    if (write_gte_otz) state.write_gte_data(7U, gte_otz_value);

    return StepResult::executed;
}

auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction) noexcept -> StepResult {
    return execute_instruction_impl<GuestMemory>(state, instruction, nullptr);
}

auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction,
    GuestMemory& memory) noexcept -> StepResult {
    return execute_instruction_impl(state, instruction, &memory);
}

auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction,
    PsxBus& bus) noexcept -> StepResult {
    return execute_instruction_impl(state, instruction, &bus);
}

struct CpuInstructionTiming final {
    std::uint32_t cycles{1U};
    bool advance_hilo{};
};

template <typename Memory>
static auto step_instruction_impl(
    CpuState& state, Memory& memory,
    CpuInstructionTiming* timing = nullptr) noexcept -> StepResult {
    const auto instruction_address = state.pc();
    // KUSEG is the only address segment accessible in user mode on PS1.
    if ((state.read_cop0(cop0_status) & cop0_status_ku_current) != 0U &&
        instruction_address > 0x7FFFFFFFU) {
        raise_exception(state, ExceptionCode::address_error_load,
            instruction_address, true);
        return StepResult::exception_taken;
    }
    if ((instruction_address & 3U) != 0U) {
        raise_exception(state, ExceptionCode::address_error_load,
            instruction_address, true);
        return StepResult::exception_taken;
    }

    // The PS1 maps the CPU's 1 KiB data cache as scratchpad RAM.
    // It is data-only: instruction fetches from any cached/uncached mirror
    // of this physical range raise an instruction bus error.
    if (is_scratchpad_instruction_address(instruction_address)) {
        raise_exception(state, ExceptionCode::instruction_bus_error);
        return StepResult::exception_taken;
    }

    std::uint32_t word = 0U;
    std::uint32_t fetch_cycles = 1U;
    const auto instruction_reader = [&memory](
        std::uint32_t address, std::uint32_t& value) noexcept {
        return memory.read32(address, value) == MemoryAccess::success;
    };
    auto refill_words = state.instruction_cache_refill_words();
    bool instruction_cache_enabled = true;
    if constexpr (requires(const Memory& candidate) {
        candidate.instruction_cache_enabled();
        candidate.instruction_cache_refill_words();
    }) {
        instruction_cache_enabled = memory.instruction_cache_enabled();
        refill_words = memory.instruction_cache_refill_words();
    }
    if (!state.instruction_cache().fetch(            instruction_address, instruction_reader, word, fetch_cycles,
            refill_words, instruction_cache_enabled)) {
        raise_exception(state, ExceptionCode::instruction_bus_error);
        return StepResult::exception_taken;
    }

    if (interrupt_pending(state)) {
        if (timing != nullptr) timing->cycles = fetch_cycles;
        raise_exception(state, ExceptionCode::interrupt);
        return StepResult::exception_taken;
    }

    // Freeze the one authoritative fetch into a value record. Decode and
    // the shadow RD observer both consume this exact PC/word pair; neither
    // performs another cache or bus access.
    const CpuInstructionFetchResult fetch_result{
        true, instruction_address, word, fetch_cycles};
    const auto instruction = decode(fetch_result.instruction_word);

    // Non-invasive shadow observation: retain the fetch result alongside
    // the RD snapshot. This is diagnostic state only, not an independently
    // advancing IF stage or a cycle-stepped fetch queue.
    auto& pipeline = state.cpu_pipeline_state();
    pipeline.clear_stages();
    pipeline.fetch_result() = fetch_result;
    auto& decode_latch = pipeline.stage(CpuPipelineStage::decode);
    decode_latch.valid = true;
    decode_latch.instruction_pc = fetch_result.instruction_pc;
    decode_latch.instruction = fetch_result.instruction_word;
    decode_latch.gpr_read_mask = gpr_read_mask(instruction);
    decode_latch.gpr_write_mask = gpr_write_mask(instruction);

    // Compare only with the immediately preceding instruction that actually
    // completed and whose resolved successor is this instruction's PC.
    // Register zero is architecturally constant and never creates a RAW edge.
    auto& previous = pipeline.last_completed_instruction();
    if (previous.valid && previous.successor_pc != instruction_address)
        previous.clear();
    if (previous.valid) {
        decode_latch.raw_dependency_register_mask =
            previous.gpr_write_mask & decode_latch.gpr_read_mask & ~1U;
        decode_latch.raw_dependency =
            decode_latch.raw_dependency_register_mask != 0U;
        decode_latch.raw_dependency_from_pending_load =
            decode_latch.raw_dependency && previous.writeback_pending;
    }

    if (reads_gpr(instruction, instruction.rs)) {
        decode_latch.source_register_1 = instruction.rs;
        decode_latch.source_value_1 = state.read_gpr(instruction.rs);
    }
    if (reads_gpr(instruction, instruction.rt)) {
        decode_latch.source_register_2 = instruction.rt;
        decode_latch.source_value_2 = state.read_gpr(instruction.rt);
    }
    for (std::uint8_t reg = 1U; reg < 32U; ++reg) {
        if ((decode_latch.gpr_write_mask & (std::uint32_t{1U} << reg)) != 0U) {
            decode_latch.destination_register = reg;
            break;
        }
    }

    // PS1 COP0 execution breakpoint: match the fetched PC before the opcode
    // executes. Segment gating is based on the address, not current KU mode.
    const auto dcic = state.read_cop0(cop0_dcic);
    const bool pc_in_kuseg = instruction_address < 0x80000000U;
    const bool pc_in_kseg = instruction_address >= 0x80000000U &&
        instruction_address <= 0xBFFFFFFFU;
    const bool pc_segment_enabled =
        (pc_in_kuseg && (dcic & cop0_dcic_ud) != 0U) ||
        (pc_in_kseg && (dcic & cop0_dcic_kd) != 0U);
    const bool pc_breakpoint_enabled =
        (dcic & (cop0_dcic_de | cop0_dcic_pce)) ==
            (cop0_dcic_de | cop0_dcic_pce);
    const auto bpc = state.read_cop0(cop0_bpc);
    const auto bpcm = state.read_cop0(cop0_bpcm);
    const bool pc_breakpoint_match = pc_breakpoint_enabled &&
        pc_segment_enabled && (((instruction_address ^ bpc) & bpcm) == 0U);
    if (pc_breakpoint_match) {
        constexpr std::uint32_t debug_flags = cop0_dcic_db | cop0_dcic_pc;
        if ((dcic & cop0_dcic_tr) != 0U) {
            if (timing != nullptr) timing->cycles = fetch_cycles;
            if (!raise_debug_exception(state, debug_flags))
                return StepResult::continuation_conflict;
            return StepResult::exception_taken;
        }
        // With TR clear, hardware records the cause and lets the opcode run.
        state.write_cop0(cop0_dcic, dcic | debug_flags);
    }

    // PS1 COP0 trace breaks occur before a branch/jump/call executes,
    // regardless of whether a conditional branch will be taken.
    const auto trace_dcic = state.read_cop0(cop0_dcic);
    const bool trace_segment_enabled =
        (pc_in_kuseg && (trace_dcic & cop0_dcic_ud) != 0U) ||
        (pc_in_kseg && (trace_dcic & cop0_dcic_kd) != 0U);
    const bool trace_enabled =
        (trace_dcic & (cop0_dcic_de | cop0_dcic_te)) ==
            (cop0_dcic_de | cop0_dcic_te);
    if (is_control_transfer(instruction.operation) &&
        trace_enabled && trace_segment_enabled) {
        constexpr std::uint32_t trace_flags = cop0_dcic_db | cop0_dcic_trace;
        if ((trace_dcic & cop0_dcic_tr) != 0U) {
            if (timing != nullptr) timing->cycles = fetch_cycles;
            if (!raise_debug_exception(state, trace_flags))
                return StepResult::continuation_conflict;
            return StepResult::exception_taken;
        }
        state.write_cop0(cop0_dcic, trace_dcic | trace_flags);
    }

    // Data-address breakpoints are evaluated after privilege/fetch checks but
    // before either the synchronous access path or the resumable RAM-load path.
    // This guarantees that a trapped load cannot sample a device twice and a
    // trapped store cannot enqueue or publish a write.
    if (is_memory_access_operation(instruction.operation)) {
        const auto address = state.read_gpr(instruction.rs) +
            static_cast<std::uint32_t>(instruction.immediate);
        const auto data_flags =
            data_breakpoint_status_bits(state, instruction.operation, address);
        if (data_flags != 0U) {
            const auto combined_flags = data_flags |
                pc_breakpoint_lookahead_status_bits(state);
            const auto current_dcic = state.read_cop0(cop0_dcic);
            if ((current_dcic & cop0_dcic_tr) != 0U) {
                if (timing != nullptr) timing->cycles = fetch_cycles;
                if (!raise_debug_exception(state, combined_flags))
                    return StepResult::continuation_conflict;
                return StepResult::exception_taken;
            }
            state.write_cop0(cop0_dcic, current_dcic | combined_flags);
        }
    }

    std::uint32_t instruction_cycles = 1U;
    if constexpr (requires(Memory& candidate, std::uint32_t address) {
        candidate.cpu_load_cycles(address);
    }) {
        if (is_load_operation(instruction.operation)) {
            const auto address = state.read_gpr(instruction.rs) +
                static_cast<std::uint32_t>(instruction.immediate);
            instruction_cycles = memory.cpu_load_cycles(address);
        }
    }
    const bool starts_hilo = instruction.operation == Operation::mult ||
        instruction.operation == Operation::multu ||
        instruction.operation == Operation::div ||
        instruction.operation == Operation::divu;
    std::uint32_t hilo_stall_cycles = 0U;
    if ((instruction.operation == Operation::mfhi ||
         instruction.operation == Operation::mflo) &&
        state.hilo_busy_cycles() != 0U) {
        hilo_stall_cycles = state.hilo_busy_cycles();
        if (timing == nullptr) {
            state.advance_hilo_cycles(hilo_stall_cycles);
        } else if constexpr (requires(Memory& candidate, std::uint32_t cycles) {
            candidate.advance_hilo_interlock(cycles);
        }) {
            if (!memory.advance_hilo_interlock(hilo_stall_cycles)) {
                raise_exception(state, ExceptionCode::data_bus_error);
                return StepResult::exception_taken;
            }
        } else {
            state.advance_hilo_cycles(hilo_stall_cycles);
        }
    }

    if (timing != nullptr) {
        if constexpr (requires(Memory& candidate, CpuState& cpu,
                const DecodedInstruction& decoded) {
            candidate.begin_internal_memory_load(cpu, decoded, std::uint32_t{});
        }) {
            if (is_load_operation(instruction.operation)) {
                const auto deferred_cycles = instruction_cycles +
                    (fetch_cycles - 1U) + hilo_stall_cycles;
                const auto deferred = memory.begin_internal_memory_load(
                    state, instruction, deferred_cycles);
                if (deferred.handled) {
                    timing->cycles = deferred.deferred_cycles;
                    timing->advance_hilo = true;
                    return deferred.result;
                }
            }
        }
    }

    auto result = execute_instruction_impl(state, instruction, &memory, true);

    if (result == StepResult::waiting) {
        auto& store_continuation = state.cpu_store_continuation();
        if (store_continuation.phase == CpuStoreContinuationPhase::payload_staged)
            store_continuation.deferred_instruction_cycles = fetch_cycles - 1U;
    }

    // Record the result of the one authoritative execution. These are
    // read-only observations of state already published by the interpreter;
    // the shadow path never writes registers or repeats memory operations.
    if (result == StepResult::executed) {
        decode_latch.execution_completed = true;
        decode_latch.branch_taken =
            state.in_delay_slot() && state.delay_slot_branch_taken();
        decode_latch.branch_target = decode_latch.branch_taken
            ? state.delay_slot_target_address() : 0U;
        if (decode_latch.gpr_write_mask != 0U) {
            const auto destination = decode_latch.destination_register;
            decode_latch.writeback_pending = state.has_pending_load() &&
                state.pending_load_register() == destination;
            decode_latch.writeback_value = decode_latch.writeback_pending
                ? state.pending_load_value() : state.read_gpr(destination);
        }
        previous.valid = true;
        previous.successor_pc = state.pc();
        previous.gpr_write_mask = decode_latch.gpr_write_mask;
        previous.destination_register = decode_latch.destination_register;
        previous.writeback_pending = decode_latch.writeback_pending;
    }

    // A suspended store has not retired yet. Defer all fetch/issue cycles
    // until the W-buffer slot is acquired; charging them here could consume
    // the one-cycle DMA inter-node grant before the continuation can use it.
    if (result == StepResult::waiting) {
        instruction_cycles = 0U;
    } else {
        if (result != StepResult::executed) instruction_cycles = 1U;
        instruction_cycles += (fetch_cycles - 1U) +
            (timing == nullptr ? hilo_stall_cycles : 0U);
    }
    if (timing == nullptr) {
        if (!starts_hilo) state.advance_hilo_cycles(instruction_cycles);
    } else {
        timing->cycles = instruction_cycles;
        timing->advance_hilo = !starts_hilo;
    }
    if (result == StepResult::unsupported_instruction) {
        result = StepResult::reserved_instruction;
    }

    switch (result) {
    case StepResult::arithmetic_overflow:
        raise_exception(state, ExceptionCode::overflow);
        return StepResult::exception_taken;
    case StepResult::reserved_instruction:
        raise_exception(state, ExceptionCode::reserved_instruction);
        return StepResult::exception_taken;
    case StepResult::syscall_exception:
        raise_exception(state, ExceptionCode::syscall);
        return StepResult::exception_taken;
    case StepResult::breakpoint_exception:
        raise_exception(state, ExceptionCode::breakpoint);
        return StepResult::exception_taken;
    case StepResult::coprocessor_unusable:
        raise_exception(state, ExceptionCode::coprocessor_unusable);
        return StepResult::exception_taken;
    case StepResult::coprocessor_unusable_2:
        raise_exception(state, ExceptionCode::coprocessor_unusable, 0U, false, 2U);
        return StepResult::exception_taken;
    case StepResult::address_error: {
        const auto operation = instruction.operation;
        const bool store = is_store_operation(operation);
        raise_exception(state, store ? ExceptionCode::address_error_store
                                     : ExceptionCode::address_error_load,
            instruction.rs == 0U
                ? static_cast<std::uint32_t>(instruction.immediate)
                : state.read_gpr(instruction.rs) +
                    static_cast<std::uint32_t>(instruction.immediate),
            true);
        return StepResult::exception_taken;
    }
    case StepResult::unmapped_memory:
        raise_exception(state, ExceptionCode::data_bus_error);
        return StepResult::exception_taken;
    default:
        return result;
    }
}

auto step_instruction(CpuState& state, GuestMemory& memory) noexcept -> StepResult {
    return step_instruction_impl(state, memory);
}

auto step_instruction(CpuState& state, PsxBus& bus) noexcept -> StepResult {
    // The PS1 interrupt controller output is wired to COP0 Cause.IP2.
    auto cause = state.read_cop0(cop0_cause);
    if (bus.interrupts().pending()) {
        cause |= (1U << 10U);
    } else {
        cause &= ~(1U << 10U);
    }
    state.write_cop0(cop0_cause, cause);

    // Elapsed time includes instruction-cache refill latency, modeled memory
    // wait states, and HI/LO interlocks. Peripherals advance on the shared clock.
    auto& scheduler = state.cpu_shared_clock_scheduler();
    CpuBusMemory cpu_memory{bus, state, scheduler};
    const auto synchronize_interrupt_line = [&]() noexcept {
        auto current_cause = state.read_cop0(cop0_cause);
        if (bus.interrupts().pending()) current_cause |= (1U << 10U);
        else current_cause &= ~(1U << 10U);
        state.write_cop0(cop0_cause, current_cause);
    };
    const auto resumed_store = cpu_memory.resume_cpu_store(state);
    if (resumed_store.handled) return resumed_store.result;
    const auto resumed = cpu_memory.resume_internal_memory_load(state);
    if (resumed.handled) {
        if (resumed.result == StepResult::unmapped_memory) {
            // The adapter only reports this after safely cancelling an
            // unsampled internal transaction. Convert it through the same
            // architectural data-bus exception path as a synchronous read.
            if (resumed.deferred_cycles != 0U &&
                !scheduler.advance_cycles(
                    bus, state, resumed.deferred_cycles, synchronize_interrupt_line))
                return StepResult::unmapped_memory;
            raise_exception(state, ExceptionCode::data_bus_error);
            return StepResult::exception_taken;
        }
        if (resumed.deferred_cycles != 0U &&
            !scheduler.advance_cycles(
                bus, state, resumed.deferred_cycles, synchronize_interrupt_line))
            return StepResult::unmapped_memory;
        return resumed.result;
    }
    CpuInstructionTiming timing{};
    const auto result = step_instruction_impl(state, cpu_memory, &timing);
    const auto advanced = timing.advance_hilo
        ? scheduler.advance_cycles(bus, state, timing.cycles, synchronize_interrupt_line)
        : scheduler.advance_bus_cycles(bus, timing.cycles, synchronize_interrupt_line);
    if (!advanced) return StepResult::unmapped_memory;
    return result;
}


auto commit_cpu_internal_memory_load_execution(
    CpuState& cpu,
    CpuInternalMemoryLoadExecutionResult& output,
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.result_consumed ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume)
        return false;

    const auto& instruction = state.instruction;
    const auto& architectural = state.architectural_request;
    if (cpu.pc() != architectural.instruction_pc ||
        cpu.next_pc() != architectural.next_pc ||
        cpu.in_delay_slot() != architectural.in_delay_slot ||
        cpu.read_gpr(instruction.instruction.rs) != instruction.rs_value ||
        cpu.read_gpr(instruction.instruction.rt) !=
            instruction.destination_value_before ||
        cpu.has_pending_load() != architectural.pending_load_valid ||
        cpu.pending_load_register() != architectural.pending_load_register ||
        cpu.pending_load_value() != architectural.pending_load_value)
        return false;

    CpuInternalMemoryLoadExecutionResult result{};
    if (!consume_cpu_internal_memory_load_execution(result, state))
        return false;

    // Preserve the synchronous interpreter's delayed-load retirement order.
    cpu.set_pc(result.next_pc);
    cpu.set_next_pc(result.next_pc + 4U);
    cpu.set_in_delay_slot(false);
    if (result.pending_load_valid)
        cpu.write_gpr(result.pending_load_register, result.pending_load_value);
    cpu.clear_pending_load();
    cpu.schedule_load(result.destination_register, result.result_value);

    // Publish the resumed load to the same adjacent-instruction shadow
    // history used by the synchronous interpreter. This happens only after
    // the guarded architectural commit, so a waiting/retried continuation
    // cannot publish the producer twice.
    const auto decoded = decode(result.instruction_word);
    auto& history = cpu.cpu_pipeline_state().last_completed_instruction();
    history.valid = true;
    history.successor_pc = result.next_pc;
    history.gpr_write_mask = gpr_write_mask(decoded);
    history.destination_register = result.destination_register;
    history.writeback_pending = cpu.has_pending_load() &&
        cpu.pending_load_register() == result.destination_register;

    output = result;
    return retire_cpu_internal_memory_load_execution(state);
}

} // namespace nemesis::mips