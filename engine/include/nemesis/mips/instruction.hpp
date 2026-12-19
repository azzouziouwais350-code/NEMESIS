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
    j, jal, beq, bne, blez, bgtz,
    addi, addiu, slti, sltiu, andi, ori, xori, lui,
    lb, lh, lwl, lw, lbu, lhu, lwr,
    sb, sh, swl, sw, swr,
    mfc0, mtc0, rfe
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
    case 0x10:
        if (result.rs == 0x00) result.operation = Operation::mfc0;
        else if (result.rs == 0x04) result.operation = Operation::mtc0;
        else if (result.rs == 0x10 && (word & 0x3FU) == 0x10)
            result.operation = Operation::rfe;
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
        valid = (word & 0x7FFU) == 0U;
        break;
    case Operation::rfe:
        valid = word == 0x42000010U;
        break;
    default:
        break;
    }
    if (!valid) result.operation = Operation::unknown;

    return result;
}

} // namespace nemesis::mips
