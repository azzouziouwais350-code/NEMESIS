#pragma once

#include <cstdint>

#include <nemesis/mips/instruction.hpp>

namespace nemesis::mips {

enum class TransferKind : std::uint8_t {
    none,
    conditional_branch,
    direct_jump,
    direct_call,
    indirect_jump,
    indirect_call
};

struct ControlFlowInfo final {
    TransferKind kind{TransferKind::none};
    bool has_delay_slot{};
    bool has_static_target{};
    std::uint32_t static_target{};
    std::uint32_t fallthrough{};

    [[nodiscard]] constexpr auto is_control_transfer() const noexcept -> bool {
        return kind != TransferKind::none;
    }
};

[[nodiscard]] constexpr auto analyze_control_flow(
    std::uint32_t instruction_pc,
    const DecodedInstruction& instruction) noexcept -> ControlFlowInfo {
    ControlFlowInfo result{};
    result.fallthrough = instruction_pc + 4U;

    switch (instruction.operation) {
    case Operation::beq:
    case Operation::bne:
    case Operation::blez:
    case Operation::bgtz:
    case Operation::bltz:
    case Operation::bgez:
    case Operation::bltzal:
    case Operation::bgezal:
        result.kind = TransferKind::conditional_branch;
        result.has_delay_slot = true;
        result.has_static_target = true;
        result.static_target = result.fallthrough +
            static_cast<std::uint32_t>(instruction.immediate * 4);
        break;

    case Operation::j:
        result.kind = TransferKind::direct_jump;
        result.has_delay_slot = true;
        result.has_static_target = true;
        result.static_target = (result.fallthrough & 0xF0000000U) |
            (instruction.jump_index << 2U);
        break;

    case Operation::jal:
        result.kind = TransferKind::direct_call;
        result.has_delay_slot = true;
        result.has_static_target = true;
        result.static_target = (result.fallthrough & 0xF0000000U) |
            (instruction.jump_index << 2U);
        break;

    case Operation::jr:
        result.kind = TransferKind::indirect_jump;
        result.has_delay_slot = true;
        break;

    case Operation::jalr:
        result.kind = TransferKind::indirect_call;
        result.has_delay_slot = true;
        break;

    default:
        break;
    }

    return result;
}

} // namespace nemesis::mips
