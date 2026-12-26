#pragma once

#include <nemesis/mips/cpu_load_execution.hpp>
#include <nemesis/mips/cpu_pipeline_state.hpp>
#include <nemesis/mips/cpu_internal_memory_load_execution.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_store_continuation.hpp>
#include <nemesis/mips/cpu_write_flush_progress.hpp>
#include <nemesis/mips/instruction_cache.hpp>
#include <nemesis/mips/write_queue.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

inline constexpr std::size_t gpr_count = 32;
inline constexpr std::size_t cop0_register_count = 16;
inline constexpr std::size_t gte_register_count = 32;

// Architectural state container for the PlayStation's MIPS R3000A CPU.
// This is a data model only; instruction, exception, and pipeline semantics
// are implemented by the CPU execution layer.
class CpuState final {
public:
    auto reset() noexcept -> void {
        gpr_.fill(0U);
        cop0_.fill(0U);
        gte_data_.fill(0U);
        gte_control_.fill(0U);
        hi_ = 0U;
        lo_ = 0U;
        pc_ = 0U;
        next_pc_ = 0U;
        in_delay_slot_ = false;
        delay_slot_branch_taken_ = false;
        delay_slot_target_address_ = 0U;
        clear_pending_load();
        cpu_load_execution_ = {};
        cpu_internal_memory_load_execution_ = {};
        cpu_store_continuation_ = {};
        cpu_shared_clock_scheduler_.reset_ledger();
        cpu_write_flush_progress_ = {};
        cpu_pipeline_state_.reset();
        instruction_cache_.reset();
        write_queue_.clear();
        instruction_cache_refill_words_ = 4U;
        cancel_hilo_operation();
    }

    // Deterministic PS1 firmware-entry profile. Sony's hardware reference
    // specifies the reset PC and BEV state, while other Status bits are
    // undefined at reset; this model leaves those bits clear. PRId=2 follows
    // the established PS1 R3000A profile used by PCSX-Reloaded.
    static constexpr std::uint32_t psx_bios_entry_address = 0xBFC00000U;
    static constexpr std::uint32_t psx_reset_status_bev = 1U << 22U;
    static constexpr std::uint32_t psx_r3000a_prid = 0x00000002U;

    auto reset_to_bios_entry() noexcept -> void {
        reset();
        pc_ = psx_bios_entry_address;
        next_pc_ = psx_bios_entry_address + 4U;
        cop0_[12U] = psx_reset_status_bev;
        cop0_[15U] = psx_r3000a_prid;
    }

    [[nodiscard]] auto read_gpr(std::size_t index) const noexcept -> std::uint32_t {
        return index < gpr_count ? gpr_[index] : 0U;
    }

    auto write_gpr(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index != 0U && index < gpr_count) {
            gpr_[index] = value;
        }
        gpr_[0] = 0U;
    }

    [[nodiscard]] auto read_cop0(std::size_t index) const noexcept -> std::uint32_t {
        return index < cop0_register_count ? cop0_[index] : 0U;
    }

    auto write_cop0(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index < cop0_register_count) {
            cop0_[index] = value;
        }
    }

    [[nodiscard]] auto read_gte_data(std::size_t index) const noexcept -> std::uint32_t {
        return index < gte_register_count ? gte_data_[index] : 0U;
    }

    auto write_gte_data(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index < gte_register_count) gte_data_[index] = value;
    }

    [[nodiscard]] auto read_gte_control(std::size_t index) const noexcept -> std::uint32_t {
        return index < gte_register_count ? gte_control_[index] : 0U;
    }

    auto write_gte_control(std::size_t index, std::uint32_t value) noexcept -> void {
        if (index < gte_register_count) gte_control_[index] = value;
    }

    // One persistent owner contains the deferred instruction continuation,
    // memory operation, external-bus transaction and bus session. The
    // component accessors below are compatibility views into this object;
    // they do not own independent state.
    [[nodiscard]] auto cpu_load_execution() noexcept -> CpuLoadExecutionState& {
        return cpu_load_execution_;
    }

    [[nodiscard]] auto cpu_load_execution() const noexcept
        -> const CpuLoadExecutionState& {
        return cpu_load_execution_;
    }

    [[nodiscard]] auto cpu_load_transaction() noexcept
        -> CpuLoadTransactionState& {
        return cpu_load_execution_.dispatch.bus;
    }

    [[nodiscard]] auto cpu_load_transaction() const noexcept
        -> const CpuLoadTransactionState& {
        return cpu_load_execution_.dispatch.bus;
    }

    auto cancel_cpu_load() noexcept -> bool {
        return cancel_cpu_load_transaction(cpu_load_execution_.dispatch.bus);
    }

    [[nodiscard]] auto cpu_memory_load() noexcept -> CpuMemoryLoadState& {
        return cpu_load_execution_.dispatch.memory;
    }

    [[nodiscard]] auto cpu_memory_load() const noexcept
        -> const CpuMemoryLoadState& {
        return cpu_load_execution_.dispatch.memory;
    }

    auto cancel_cpu_memory_load() noexcept -> bool {
        return nemesis::mips::cancel_cpu_memory_load(
            cpu_load_execution_.dispatch.memory);
    }

    [[nodiscard]] auto instruction_continuation() noexcept
        -> CpuInstructionContinuation& {
        return cpu_load_execution_.instruction;
    }

    [[nodiscard]] auto instruction_continuation() const noexcept
        -> const CpuInstructionContinuation& {
        return cpu_load_execution_.instruction;
    }

    auto cancel_instruction_continuation() noexcept -> bool {
        return cancel_cpu_instruction_continuation(
            cpu_load_execution_.instruction);
    }

    // Internal RAM/scratchpad load state is a separate persistent backend;
    // it must never alias the external BIOS/expansion load transaction.
    [[nodiscard]] auto cpu_internal_memory_load_execution() noexcept
        -> CpuInternalMemoryLoadExecutionState& {
        return cpu_internal_memory_load_execution_;
    }

    [[nodiscard]] auto cpu_internal_memory_load_execution() const noexcept
        -> const CpuInternalMemoryLoadExecutionState& {
        return cpu_internal_memory_load_execution_;
    }

    [[nodiscard]] auto cpu_store_continuation() noexcept
        -> CpuStoreContinuationState& { return cpu_store_continuation_; }

    [[nodiscard]] auto cpu_store_continuation() const noexcept
        -> const CpuStoreContinuationState& { return cpu_store_continuation_; }

    // The scheduler ledger and its ownership survive interpreter step calls.
    [[nodiscard]] auto cpu_shared_clock_scheduler() noexcept
        -> CpuSharedClockScheduler& {
        return cpu_shared_clock_scheduler_;
    }

    [[nodiscard]] auto cpu_shared_clock_scheduler() const noexcept
        -> const CpuSharedClockScheduler& {
        return cpu_shared_clock_scheduler_;
    }

    // Shadow five-stage pipeline state. The interpreter does not consume it yet.
    [[nodiscard]] auto cpu_pipeline_state() noexcept -> CpuPipelineState& {
        return cpu_pipeline_state_;
    }

    [[nodiscard]] auto cpu_pipeline_state() const noexcept
        -> const CpuPipelineState& {
        return cpu_pipeline_state_;
    }

    // The W-buffer and its in-flight retirement progress are CPU state. Both
    // survive adapter recreation and are cleared together by reset().
    [[nodiscard]] auto cpu_write_flush_progress() noexcept
        -> CpuWriteFlushProgress& {
        return cpu_write_flush_progress_;
    }

    [[nodiscard]] auto cpu_write_flush_progress() const noexcept
        -> const CpuWriteFlushProgress& {
        return cpu_write_flush_progress_;
    }

    // The W-buffer is CPU state and therefore persists across interpreter
    // adapter instances and instruction boundaries.
    [[nodiscard]] auto write_queue() noexcept -> CpuWriteQueue& {
        return write_queue_;
    }

    [[nodiscard]] auto write_queue() const noexcept -> const CpuWriteQueue& {
        return write_queue_;
    }

    [[nodiscard]] auto instruction_cache() noexcept -> InstructionCache& {
        return instruction_cache_;
    }

    // GuestMemory-only fallback; PsxBus supplies the live BCC IBLKSZ field.
    [[nodiscard]] auto instruction_cache_refill_words() const noexcept -> std::size_t {
        return instruction_cache_refill_words_;
    }

    auto set_instruction_cache_refill_words(std::size_t words) noexcept -> void {
        instruction_cache_refill_words_ = words == 0U ? 1U : words;
    }

    [[nodiscard]] auto instruction_cache() const noexcept -> const InstructionCache& {
        return instruction_cache_;
    }

    [[nodiscard]] auto hi() const noexcept -> std::uint32_t { return hi_; }
    [[nodiscard]] auto lo() const noexcept -> std::uint32_t { return lo_; }
    auto set_hi(std::uint32_t value) noexcept -> void { hi_ = value; }
    auto set_lo(std::uint32_t value) noexcept -> void { lo_ = value; }

    [[nodiscard]] auto hilo_busy_cycles() const noexcept -> std::uint32_t {
        return hilo_pending_ ? hilo_cycles_remaining_ : 0U;
    }

    auto start_hilo_operation(
        std::uint32_t hi, std::uint32_t lo, std::uint32_t cycles) noexcept -> void {
        pending_hi_ = hi;
        pending_lo_ = lo;
        hilo_cycles_remaining_ = cycles;
        hilo_pending_ = cycles != 0U;
        if (!hilo_pending_) {
            hi_ = hi;
            lo_ = lo;
        }
    }

    auto advance_hilo_cycles(std::uint32_t cycles) noexcept -> void {
        if (!hilo_pending_) return;
        if (cycles >= hilo_cycles_remaining_) {
            hi_ = pending_hi_;
            lo_ = pending_lo_;
            cancel_hilo_operation();
            return;
        }
        hilo_cycles_remaining_ -= cycles;
    }

    auto cancel_hilo_operation() noexcept -> void {
        hilo_pending_ = false;
        hilo_cycles_remaining_ = 0U;
        pending_hi_ = 0U;
        pending_lo_ = 0U;
    }

    [[nodiscard]] auto pc() const noexcept -> std::uint32_t { return pc_; }
    [[nodiscard]] auto next_pc() const noexcept -> std::uint32_t { return next_pc_; }
    auto set_pc(std::uint32_t value) noexcept -> void { pc_ = value; }
    auto set_next_pc(std::uint32_t value) noexcept -> void { next_pc_ = value; }

    [[nodiscard]] auto in_delay_slot() const noexcept -> bool { return in_delay_slot_; }
    auto set_in_delay_slot(bool value) noexcept -> void {
        in_delay_slot_ = value;
        if (!value) {
            delay_slot_branch_taken_ = false;
            delay_slot_target_address_ = 0U;
        }
    }
    [[nodiscard]] auto delay_slot_branch_taken() const noexcept -> bool {
        return in_delay_slot_ && delay_slot_branch_taken_;
    }
    [[nodiscard]] auto delay_slot_target_address() const noexcept -> std::uint32_t {
        return delay_slot_target_address_;
    }
    auto set_delay_slot_branch(bool taken, std::uint32_t target) noexcept -> void {
        if (!in_delay_slot_) return;
        delay_slot_branch_taken_ = taken;
        delay_slot_target_address_ = taken ? target : 0U;
    }

    [[nodiscard]] auto has_pending_load() const noexcept -> bool { return pending_load_valid_; }
    [[nodiscard]] auto pending_load_register() const noexcept -> std::uint8_t {
        return pending_load_register_;
    }
    [[nodiscard]] auto pending_load_value() const noexcept -> std::uint32_t {
        return pending_load_value_;
    }
    auto schedule_load(std::uint8_t index, std::uint32_t value) noexcept -> void {
        pending_load_valid_ = index != 0U;
        pending_load_register_ = index;
        pending_load_value_ = value;
    }
    auto clear_pending_load() noexcept -> void {
        pending_load_valid_ = false;
        pending_load_register_ = 0U;
        pending_load_value_ = 0U;
    }

private:
    std::array<std::uint32_t, gpr_count> gpr_{};
    std::array<std::uint32_t, cop0_register_count> cop0_{};
    std::array<std::uint32_t, gte_register_count> gte_data_{};
    std::array<std::uint32_t, gte_register_count> gte_control_{};
    std::uint32_t hi_{};
    std::uint32_t lo_{};
    std::uint32_t pending_hi_{};
    std::uint32_t pending_lo_{};
    std::uint32_t hilo_cycles_remaining_{};
    bool hilo_pending_{};
    std::uint32_t pc_{};
    std::uint32_t next_pc_{};
    bool in_delay_slot_{};
    bool delay_slot_branch_taken_{};
    std::uint32_t delay_slot_target_address_{};
    bool pending_load_valid_{};
    std::uint8_t pending_load_register_{};
    std::uint32_t pending_load_value_{};
    CpuLoadExecutionState cpu_load_execution_{};
    CpuInternalMemoryLoadExecutionState cpu_internal_memory_load_execution_{};
    CpuStoreContinuationState cpu_store_continuation_{};
    CpuSharedClockScheduler cpu_shared_clock_scheduler_{};
    CpuPipelineState cpu_pipeline_state_{};
    InstructionCache instruction_cache_{};
    CpuWriteQueue write_queue_{};
    CpuWriteFlushProgress cpu_write_flush_progress_{};
    std::size_t instruction_cache_refill_words_{4U};
};

} // namespace nemesis::mips
