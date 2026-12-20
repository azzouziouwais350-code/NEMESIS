#pragma once

#include <nemesis/mips/cpu_load_transaction.hpp>
#include <nemesis/mips/cpu_instruction_continuation.hpp>
#include <nemesis/mips/cpu_memory_operation.hpp>
#include <nemesis/mips/instruction_cache.hpp>
#include <nemesis/mips/write_queue.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

inline constexpr std::size_t gpr_count = 32;
inline constexpr std::size_t cop0_register_count = 16;

// Architectural state container for the PlayStation's MIPS R3000A CPU.
// This is a data model only; instruction, exception, and pipeline semantics
// are implemented by the CPU execution layer.
class CpuState final {
public:
    auto reset() noexcept -> void {
        gpr_.fill(0U);
        cop0_.fill(0U);
        hi_ = 0U;
        lo_ = 0U;
        pc_ = 0U;
        next_pc_ = 0U;
        in_delay_slot_ = false;
        clear_pending_load();
        cpu_load_transaction_ = {};
        cpu_memory_load_ = {};
        instruction_continuation_ = {};
        instruction_cache_.reset();
        write_queue_.clear();
        instruction_cache_refill_words_ = 4U;
        cancel_hilo_operation();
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

    // External load-transaction state persists across interpreter adapter
    // instances. It is intentionally separate from the architectural
    // one-instruction pending-load register above.
    [[nodiscard]] auto cpu_load_transaction() noexcept
        -> CpuLoadTransactionState& {
        return cpu_load_transaction_;
    }

    [[nodiscard]] auto cpu_load_transaction() const noexcept
        -> const CpuLoadTransactionState& {
        return cpu_load_transaction_;
    }

    auto cancel_cpu_load() noexcept -> bool {
        return cancel_cpu_load_transaction(cpu_load_transaction_);
    }

    // Suspended memory-operation context is persistent CPU state, distinct
    // from the external bus waveform and architectural delayed-load register.
    [[nodiscard]] auto cpu_memory_load() noexcept -> CpuMemoryLoadState& {
        return cpu_memory_load_;
    }

    [[nodiscard]] auto cpu_memory_load() const noexcept
        -> const CpuMemoryLoadState& {
        return cpu_memory_load_;
    }

    auto cancel_cpu_memory_load() noexcept -> bool {
        return nemesis::mips::cancel_cpu_memory_load(cpu_memory_load_);
    }

    // Persistent decoded-instruction context for future resumable execution.
    [[nodiscard]] auto instruction_continuation() noexcept
        -> CpuInstructionContinuation& {
        return instruction_continuation_;
    }

    [[nodiscard]] auto instruction_continuation() const noexcept
        -> const CpuInstructionContinuation& {
        return instruction_continuation_;
    }

    auto cancel_instruction_continuation() noexcept -> bool {
        return cancel_cpu_instruction_continuation(instruction_continuation_);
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
    auto set_in_delay_slot(bool value) noexcept -> void { in_delay_slot_ = value; }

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
    std::uint32_t hi_{};
    std::uint32_t lo_{};
    std::uint32_t pending_hi_{};
    std::uint32_t pending_lo_{};
    std::uint32_t hilo_cycles_remaining_{};
    bool hilo_pending_{};
    std::uint32_t pc_{};
    std::uint32_t next_pc_{};
    bool in_delay_slot_{};
    bool pending_load_valid_{};
    std::uint8_t pending_load_register_{};
    std::uint32_t pending_load_value_{};
    CpuLoadTransactionState cpu_load_transaction_{};
    CpuMemoryLoadState cpu_memory_load_{};
    CpuInstructionContinuation instruction_continuation_{};
    InstructionCache instruction_cache_{};
    CpuWriteQueue write_queue_{};
    std::size_t instruction_cache_refill_words_{4U};
};

} // namespace nemesis::mips
