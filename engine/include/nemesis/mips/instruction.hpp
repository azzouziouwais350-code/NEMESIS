#pragma once

#include <cstdint>

namespace nemesis::mips {

enum class Operation : std::uint8_t {
    unknown,
    sll, srl, sra, sllv, srlv, srav,
    jr, jalr, syscall, breakpoint,
    mfhi, mthi, mflo, mtlo, mult, multu, div, divu,
    add, addu, sub, subu, bit_and, bit_or, bit_xor, bit_nor, slt, sltu,
    bltz, bgez, bltzal, bgezal,
    j, jal, beq, bne, blez, bgtz, bc0f, bc0t,
    addi, addiu, slti, sltiu, andi, ori, xori, lui,
    lb, lh, lwl, lw, lbu, lhu, lwr,
    sb, sh, swl, sw, swr,
    lwc0, swc0,
    cop0_nop, mfc0, mtc0, rfe,
    mfc2, cfc2, mtc2, ctc2, gte_rtps, gte_rtpt, gte_nclip, gte_avsz3, gte_avsz4, gte_sqr, gte_op, gte_gpf, gte_gpl, gte_mvmva
};

struct DecodedInstruction final {
    std::uint32_t raw{};
    Operation operation{Operation::unknown};
    std::uint8_t rs{};
    std::uint8_t rt{};
    std::uint8_t rd{};
    std::uint8_t shift_amount{};
    std::int32_t immediate{};
    std::uint32_t jump_index{};
    std::uint8_t coprocessor_register{};
    
    [[nodiscard]] constexpr auto supported() const noexcept -> bool {
        return operation != Operation::unknown;
    }
};

// Explicit memory-operation classification for bus hazards and timing.
[[nodiscard]] constexpr auto is_load_operation(Operation operation) noexcept -> bool {
    switch (operation) {
    case Operation::lb:
    case Operation::lh:
    case Operation::lwl:
    case Operation::lw:
    case Operation::lbu:
    case Operation::lhu:
    case Operation::lwr:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] constexpr auto is_store_operation(Operation operation) noexcept -> bool {
    switch (operation) {
    case Operation::sb:
    case Operation::sh:
    case Operation::swl:
    case Operation::sw:
    case Operation::swr:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] constexpr auto is_memory_access_operation(
    Operation operation) noexcept -> bool {
    return is_load_operation(operation) || is_store_operation(operation);
}

// Operation-aware GPR dependency metadata for pipeline and hazard modeling.
// Read masks include $zero when the instruction names it as a source;
// write masks omit $zero because writes to register zero have no effect.
[[nodiscard]] constexpr auto gpr_read_mask(
    const DecodedInstruction& instruction) noexcept -> std::uint32_t {
    const auto rs = static_cast<std::uint32_t>(instruction.rs);
    const auto rt = static_cast<std::uint32_t>(instruction.rt);
    const auto rs_bit = std::uint32_t{1U} << rs;
    const auto rt_bit = std::uint32_t{1U} << rt;
    switch (instruction.operation) {
    case Operation::sll:
    case Operation::srl:
    case Operation::sra:
        return rt_bit;
    case Operation::sllv:
    case Operation::srlv:
    case Operation::srav:
    case Operation::add:
    case Operation::addu:
    case Operation::sub:
    case Operation::subu:
    case Operation::bit_and:
    case Operation::bit_or:
    case Operation::bit_xor:
    case Operation::bit_nor:
    case Operation::slt:
    case Operation::sltu:
    case Operation::mult:
    case Operation::multu:
    case Operation::div:
    case Operation::divu:
    case Operation::beq:
    case Operation::bne:
        return rs_bit | rt_bit;
    case Operation::jr:
    case Operation::jalr:
    case Operation::mthi:
    case Operation::mtlo:
    case Operation::bltz:
    case Operation::bgez:
    case Operation::bltzal:
    case Operation::bgezal:
    case Operation::blez:
    case Operation::bgtz:
    case Operation::addi:
    case Operation::addiu:
    case Operation::slti:
    case Operation::sltiu:
    case Operation::andi:
    case Operation::ori:
    case Operation::xori:
    case Operation::lb:
    case Operation::lh:
    case Operation::lw:
    case Operation::lbu:
    case Operation::lhu:
        return rs_bit;
    case Operation::sb:
    case Operation::sh:
    case Operation::sw:
    case Operation::lwl:
    case Operation::lwr:
    case Operation::swl:
    case Operation::swr:
        return rs_bit | rt_bit;
    case Operation::mtc0:
        return instruction.coprocessor_register < 16U ? rt_bit : 0U;
    case Operation::mtc2:
    case Operation::ctc2:
        return rt_bit;
    default:
        return 0U;
    }
}

[[nodiscard]] constexpr auto gpr_write_mask(
    const DecodedInstruction& instruction) noexcept -> std::uint32_t {
    const auto rt = static_cast<std::uint32_t>(instruction.rt);
    const auto rd = static_cast<std::uint32_t>(instruction.rd);
    const auto rt_bit = rt == 0U ? 0U : (std::uint32_t{1U} << rt);
    const auto rd_bit = rd == 0U ? 0U : (std::uint32_t{1U} << rd);
    switch (instruction.operation) {
    case Operation::sll:
    case Operation::srl:
    case Operation::sra:
    case Operation::sllv:
    case Operation::srlv:
    case Operation::srav:
    case Operation::mfhi:
    case Operation::mflo:
    case Operation::add:
    case Operation::addu:
    case Operation::sub:
    case Operation::subu:
    case Operation::bit_and:
    case Operation::bit_or:
    case Operation::bit_xor:
    case Operation::bit_nor:
    case Operation::slt:
    case Operation::sltu:
    case Operation::jalr:
        return rd_bit;
    case Operation::bltzal:
    case Operation::bgezal:
    case Operation::jal:
        return std::uint32_t{1U} << 31U;
    case Operation::addi:
    case Operation::addiu:
    case Operation::slti:
    case Operation::sltiu:
    case Operation::andi:
    case Operation::ori:
    case Operation::xori:
    case Operation::lui:
    case Operation::lb:
    case Operation::lh:
    case Operation::lwl:
    case Operation::lw:
    case Operation::lbu:
    case Operation::lhu:
    case Operation::lwr:
        return rt_bit;
    case Operation::mfc0:
        return instruction.coprocessor_register < 16U ? rt_bit : 0U;
    case Operation::mfc2:
    case Operation::cfc2:
        return rt_bit;
    default:
        return 0U;
    }
}

[[nodiscard]] constexpr auto reads_gpr(
    const DecodedInstruction& instruction, std::uint8_t index) noexcept -> bool {
    return index < 32U &&
        (gpr_read_mask(instruction) & (std::uint32_t{1U} << index)) != 0U;
}

[[nodiscard]] constexpr auto writes_gpr(
    const DecodedInstruction& instruction, std::uint8_t index) noexcept -> bool {
    return index < 32U &&
        (gpr_write_mask(instruction) & (std::uint32_t{1U} << index)) != 0U;
}

[[nodiscard]] constexpr auto decode(std::uint32_t word) noexcept -> DecodedInstruction {
    DecodedInstruction result{};
    result.raw = word;
    const auto opcode = static_cast<std::uint8_t>((word >> 26U) & 0x3FU);
    result.rs = static_cast<std::uint8_t>((word >> 21U) & 0x1FU);
    result.rt = static_cast<std::uint8_t>((word >> 16U) & 0x1FU);
    result.rd = static_cast<std::uint8_t>((word >> 11U) & 0x1FU);
    result.shift_amount = static_cast<std::uint8_t>((word >> 6U) & 0x1FU);
    const auto raw_immediate = word & 0xFFFFU;
    result.immediate = static_cast<std::int32_t>(raw_immediate);
    if ((raw_immediate & 0x8000U) != 0U) result.immediate -= 0x10000;
    result.jump_index = word & 0x03FFFFFFU;
    result.coprocessor_register = result.rd;

    switch (opcode) {
    case 0x00: {
        const auto funct = static_cast<std::uint8_t>(word & 0x3FU);
        switch (funct) {
        case 0x00: result.operation = Operation::sll; break;
        case 0x02: result.operation = Operation::srl; break;
        case 0x03: result.operation = Operation::sra; break;
        case 0x04: result.operation = Operation::sllv; break;
        case 0x06: result.operation = Operation::srlv; break;
        case 0x07: result.operation = Operation::srav; break;
        case 0x08: result.operation = Operation::jr; break;
        case 0x09: result.operation = Operation::jalr; break;
        case 0x0C: result.operation = Operation::syscall; break;
        case 0x0D: result.operation = Operation::breakpoint; break;
        case 0x10: result.operation = Operation::mfhi; break;
        case 0x11: result.operation = Operation::mthi; break;
        case 0x12: result.operation = Operation::mflo; break;
        case 0x13: result.operation = Operation::mtlo; break;
        case 0x18: result.operation = Operation::mult; break;
        case 0x19: result.operation = Operation::multu; break;
        case 0x1A: result.operation = Operation::div; break;
        case 0x1B: result.operation = Operation::divu; break;
        case 0x20: result.operation = Operation::add; break;
        case 0x21: result.operation = Operation::addu; break;
        case 0x22: result.operation = Operation::sub; break;
        case 0x23: result.operation = Operation::subu; break;
        case 0x24: result.operation = Operation::bit_and; break;
        case 0x25: result.operation = Operation::bit_or; break;
        case 0x26: result.operation = Operation::bit_xor; break;
        case 0x27: result.operation = Operation::bit_nor; break;
        case 0x2A: result.operation = Operation::slt; break;
        case 0x2B: result.operation = Operation::sltu; break;
        default: break;
        }
        break;
    }
    case 0x01:
        switch (result.rt) {
        case 0x00: result.operation = Operation::bltz; break;
        case 0x01: result.operation = Operation::bgez; break;
        case 0x10: result.operation = Operation::bltzal; break;
        case 0x11: result.operation = Operation::bgezal; break;
        default: break;
        }
        break;
    case 0x02: result.operation = Operation::j; break;
    case 0x03: result.operation = Operation::jal; break;
    case 0x04: result.operation = Operation::beq; break;
    case 0x05: result.operation = Operation::bne; break;
    case 0x06: result.operation = Operation::blez; break;
    case 0x07: result.operation = Operation::bgtz; break;
    case 0x08: result.operation = Operation::addi; break;
    case 0x09: result.operation = Operation::addiu; break;
    case 0x0A: result.operation = Operation::slti; break;
    case 0x0B: result.operation = Operation::sltiu; break;
    case 0x0C:
        result.operation = Operation::andi;
        result.immediate = static_cast<std::int32_t>(word & 0xFFFFU);
        break;
    case 0x0D:
        result.operation = Operation::ori;
        result.immediate = static_cast<std::int32_t>(word & 0xFFFFU);
        break;
    case 0x0E:
        result.operation = Operation::xori;
        result.immediate = static_cast<std::int32_t>(word & 0xFFFFU);
        break;
    case 0x0F:
        result.operation = Operation::lui;
        result.immediate = static_cast<std::int32_t>(word & 0xFFFFU);
        break;
    case 0x12:
        if ((word & (1U << 25U)) == 0U) {
            switch (result.rs) {
            case 0x00: result.operation = Operation::mfc2; break;
            case 0x02: result.operation = Operation::cfc2; break;
            case 0x04: result.operation = Operation::mtc2; break;
            case 0x06: result.operation = Operation::ctc2; break;
            default: break;
            }
        } else if (result.rs == 0x10U) {
            switch (word & 0x3FU) {
            case 0x01: result.operation = Operation::gte_rtps; break;
            case 0x30: result.operation = Operation::gte_rtpt; break;
            case 0x06: result.operation = Operation::gte_nclip; break;
            case 0x0C: result.operation = Operation::gte_op; break;
            case 0x3D: result.operation = Operation::gte_gpf; break;
            case 0x3E: result.operation = Operation::gte_gpl; break;
            case 0x12: result.operation = Operation::gte_mvmva; break;
            case 0x28: result.operation = Operation::gte_sqr; break;
            case 0x2D: result.operation = Operation::gte_avsz3; break;
            case 0x2E: result.operation = Operation::gte_avsz4; break;
            default: break;
            }
        }
        break;
    case 0x10:
        if ((word & (1U << 25U)) != 0U) {
            // PS1 COP0 command encoding decodes only command bits 0-4.
            // TLB commands 01/02/06/08 remain unsupported (RI); RFE is
            // command 10; every other command value is a no-op.
            switch (word & 0x1FU) {
            case 0x01:
            case 0x02:
            case 0x06:
            case 0x08:
                break;
            case 0x10:
                result.operation = Operation::rfe;
                break;
            default:
                result.operation = Operation::cop0_nop;
                break;
            }
        } else {
            switch (result.rs) {
            case 0x00: result.operation = Operation::mfc0; break;
            case 0x04: result.operation = Operation::mtc0; break;
            case 0x08:
            case 0x0C: // PS1 decodes 0Ch as an alias of 08h.
                if ((result.rt & 0x1CU) == 0U)
                    result.operation = (result.rt & 1U) == 0U
                        ? Operation::bc0f : Operation::bc0t;
                break;
            // CFC0/CTC0 and the other unused COP0 transfer encodings
            // execute as no-ops when COP0 is enabled.
            default:
                result.operation = Operation::cop0_nop;
                break;
            }
        }
        break;
    case 0x20: result.operation = Operation::lb; break;
    case 0x21: result.operation = Operation::lh; break;
    case 0x22: result.operation = Operation::lwl; break;
    case 0x23: result.operation = Operation::lw; break;
    case 0x24: result.operation = Operation::lbu; break;
    case 0x25: result.operation = Operation::lhu; break;
    case 0x26: result.operation = Operation::lwr; break;
    case 0x28: result.operation = Operation::sb; break;
    case 0x29: result.operation = Operation::sh; break;
    case 0x2A: result.operation = Operation::swl; break;
    case 0x2B: result.operation = Operation::sw; break;
    case 0x2E: result.operation = Operation::swr; break;
    case 0x30: result.operation = Operation::lwc0; break;
    case 0x38: result.operation = Operation::swc0; break;
    default: break;
    }

    // Reject encodings whose architecturally reserved fields are non-zero.
    // These checks are deliberately applied after primary opcode decoding so
    // malformed encodings never reach the interpreter as valid operations.
    const auto shamt = result.shift_amount;
    const auto rs = result.rs;
    const auto rt = result.rt;
    const auto rd = result.rd;
    bool valid = true;
    switch (result.operation) {
    case Operation::sll:
    case Operation::srl:
    case Operation::sra:
        valid = rs == 0U;
        break;
    case Operation::sllv:
    case Operation::srlv:
    case Operation::srav:
        valid = shamt == 0U;
        break;
    case Operation::jr:
        valid = rt == 0U && rd == 0U && shamt == 0U;
        break;
    case Operation::jalr:
        valid = rt == 0U && shamt == 0U;
        break;
    case Operation::mfhi:
    case Operation::mflo:
        valid = rs == 0U && rt == 0U && shamt == 0U;
        break;
    case Operation::mthi:
    case Operation::mtlo:
        valid = rt == 0U && rd == 0U && shamt == 0U;
        break;
    case Operation::mult:
    case Operation::multu:
    case Operation::div:
    case Operation::divu:
        valid = rd == 0U && shamt == 0U;
        break;
    case Operation::add:
    case Operation::addu:
    case Operation::sub:
    case Operation::subu:
    case Operation::bit_and:
    case Operation::bit_or:
    case Operation::bit_xor:
    case Operation::bit_nor:
    case Operation::slt:
    case Operation::sltu:
        valid = shamt == 0U;
        break;
    case Operation::blez:
    case Operation::bgtz:
        valid = rt == 0U;
        break;
    case Operation::lui:
        valid = rs == 0U;
        break;
    case Operation::mfc0:
    case Operation::mtc0:
    case Operation::mfc2:
    case Operation::cfc2:
    case Operation::mtc2:
    case Operation::ctc2:
        valid = (word & 0x7FFU) == 0U;
        break;
    case Operation::bc0f:
    case Operation::bc0t:
        // RT bit 1 is ignored by the PS1; bits 4..2 must be zero.
        valid = (rt & 0x1CU) == 0U;
        break;
    case Operation::rfe:
        // Only command bits 0-4 are decoded by the PS1 COP0 command path.
        valid = (word & (1U << 25U)) != 0U && (word & 0x1FU) == 0x10U;
        break;
    default:
        break;
    }
    if (!valid) result.operation = Operation::unknown;

    return result;
}

} // namespace nemesis::mips
