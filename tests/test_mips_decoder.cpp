#include <nemesis/mips/instruction.hpp>

#include <cstdint>

auto test_mips_decoder() -> bool {
    using nemesis::mips::Operation;
    using nemesis::mips::decode;

    const auto addiu = decode(0x2408FFFCU); // addiu $t0, $zero, -4
    if (addiu.operation != Operation::addiu || addiu.rs != 0U ||
        addiu.rt != 8U || addiu.immediate != -4) return false;

    const auto addu = decode(0x012A4021U); // addu $t0, $t1, $t2
    if (addu.operation != Operation::addu || addu.rs != 9U ||
        addu.rt != 10U || addu.rd != 8U) return false;

    const auto branch = decode(0x1500FFFDU); // bne $t0, $zero, -3
    if (branch.operation != Operation::bne || branch.rs != 8U ||
        branch.rt != 0U || branch.immediate != -3) return false;

    const auto jump = decode(0x0C123456U);
    if (jump.operation != Operation::jal || jump.jump_index != 0x00123456U)
        return false;

    const auto load = decode(0x8FA80010U); // lw $t0, 16($sp)
    if (load.operation != Operation::lw || load.rs != 29U ||
        load.rt != 8U || load.immediate != 16) return false;

    const auto mfc0 = decode(0x40086000U);
    if (mfc0.operation != Operation::mfc0 || mfc0.rt != 8U ||
        mfc0.coprocessor_register != 12U) return false;

    const auto ori = decode(0x3408FFFFU);
    if (ori.operation != Operation::ori || ori.immediate != 65535) return false;

    const auto xori = decode(0x3808FFFFU);
    if (xori.operation != Operation::xori || xori.immediate != 65535) return false;

    const auto andi = decode(0x3008FFFFU);
    if (andi.operation != Operation::andi || andi.immediate != 65535) return false;

    const auto lui = decode(0x3C08FFFFU);
    if (lui.operation != Operation::lui || lui.immediate != 65535) return false;

    const auto rfe = decode(0x42000010U);
    if (rfe.operation != Operation::rfe) return false;

    // Reserved-field validation for SPECIAL encodings.
    if (decode(0x00200000U).supported()) return false; // SLL with rs != 0
    if (decode(0x00200002U).supported()) return false; // SRL with rs != 0
    if (decode(0x00000044U).supported()) return false; // SLLV with shamt != 0
    if (decode(0x00010008U).supported()) return false; // JR with rt != 0
    if (decode(0x00010809U).supported()) return false; // JALR with rt != 0
    if (decode(0x00200010U).supported()) return false; // MFHI with rs != 0
    if (decode(0x01090818U).supported()) return false; // MULT with rd != 0
    if (decode(0x0109081AU).supported()) return false; // DIV with rd != 0
    if (decode(0x01094060U).supported()) return false; // ADD with shamt != 0

    // Reserved-field validation for immediate and coprocessor encodings.
    if (decode(0x18080001U).supported()) return false; // BLEZ with rt != 0
    if (decode(0x1C080001U).supported()) return false; // BGTZ with rt != 0
    if (decode(0x3D080001U).supported()) return false; // LUI with rs != 0
    if (decode(0x40086001U).supported()) return false; // MFC0 low reserved bits
    if (decode(0x40886001U).supported()) return false; // MTC0 low reserved bits
    if (decode(0x42000011U).supported()) return false; // malformed RFE
    if (decode(0xFC000000U).supported()) return false;
    return true;
}
