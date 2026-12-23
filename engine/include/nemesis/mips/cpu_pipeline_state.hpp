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
};

enum class CpuPipelineStage : std::uint8_t {
    fetch = 0U,
    decode = 1U,
    execute = 2U,
    memory = 3U,
    writeback = 4U
};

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


// Compile-time regression for the isolated IF->RD valid/ready boundary.
[[nodiscard]] constexpr auto cpu_pipeline_if_rd_handshake_contract_test()
    noexcept -> bool {
    CpuPipelineState pipeline{};
    auto& fetch = pipeline.stage(CpuPipelineStage::fetch);
    auto& decode = pipeline.stage(CpuPipelineStage::decode);

    fetch.valid = true;
    fetch.instruction_pc = 0x80001000U;
    fetch.instruction = 0x24020001U;
    decode.valid = true;
    decode.instruction_pc = 0x80000FFCU;

    if (pipeline.transfer_fetch_to_decode(false)) return false;
    if (!fetch.valid || fetch.instruction_pc != 0x80001000U ||
        !decode.valid || decode.instruction_pc != 0x80000FFCU)
        return false;

    if (!pipeline.transfer_fetch_to_decode(true)) return false;
    if (fetch.valid || !decode.valid ||
        decode.instruction_pc != 0x80001000U ||
        decode.instruction != 0x24020001U)
        return false;

    if (pipeline.transfer_fetch_to_decode(true)) return false;
    return !fetch.valid && !decode.valid;
}

static_assert(cpu_pipeline_if_rd_handshake_contract_test());

} // namespace nemesis::mips
