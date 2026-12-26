#include <nemesis/mips/instruction.hpp>

#include <cstdint>
#include <initializer_list>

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

    const auto mfc2 = decode(0x48082800U); // MFC2 r8, data register 5
    const auto cfc2 = decode(0x48482800U); // CFC2 r8, control register 5
    const auto mtc2 = decode(0x48882800U); // MTC2 data register 5, r8
    const auto ctc2 = decode(0x48C82800U); // CTC2 control register 5, r8
    if (mfc2.operation != Operation::mfc2 || mfc2.rt != 8U ||
        mfc2.coprocessor_register != 5U ||
        cfc2.operation != Operation::cfc2 || cfc2.coprocessor_register != 5U ||
        mtc2.operation != Operation::mtc2 || mtc2.coprocessor_register != 5U ||
        ctc2.operation != Operation::ctc2 || ctc2.coprocessor_register != 5U)
        return false;

    const auto nclip = decode(0x4A000006U); // NCLIP
    if (nclip.operation != Operation::gte_nclip) return false;
    if (decode(0x4A000028U).operation != Operation::gte_sqr ||
        decode(0x4A00002DU).operation != Operation::gte_avsz3 ||
        decode(0x4A00002EU).operation != Operation::gte_avsz4)
        return false;
    if (decode(0x4A200006U).supported()) return false; // Invalid COP2 command rs.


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

    const auto bc0f = decode(0x41000003U); // BC0F +3
    const auto bc0t = decode(0x41010003U); // BC0T +3
    const auto bc0f_bit1 = decode(0x41020003U); // RT bit 1 ignored
    const auto bc0t_bit1 = decode(0x41030003U); // RT bit 1 ignored
    if (bc0f.operation != Operation::bc0f || bc0f.immediate != 3 ||
        bc0t.operation != Operation::bc0t || bc0t.immediate != 3 ||
        bc0f_bit1.operation != Operation::bc0f ||
        bc0t_bit1.operation != Operation::bc0t) return false;


    const auto lwc0 = decode(0xC0220010U); // LWC0 rt,16(rs)
    const auto swc0 = decode(0xE0220010U); // SWC0 rt,16(rs)
    if (lwc0.operation != Operation::lwc0 || lwc0.rs != 1U ||
        lwc0.rt != 2U || lwc0.immediate != 16 ||
        swc0.operation != Operation::swc0 || swc0.rs != 1U ||
        swc0.rt != 2U || swc0.immediate != 16) return false;

    // PS1 COP0 command decoding: only command bits 0-4 are significant.
    if (decode(0x42000010U).operation != Operation::rfe ||
        decode(0x42000030U).operation != Operation::rfe ||
        decode(0x42000000U).operation != Operation::cop0_nop ||
        decode(0x43FFFFFFU).operation != Operation::cop0_nop)
        return false;
    for (const auto command : {0x01U, 0x02U, 0x06U, 0x08U}) {
        if (decode(0x42000000U | command).supported()) return false;
    }
    if (decode(0x41800003U).operation != Operation::bc0f ||
        decode(0x41810003U).operation != Operation::bc0t)
        return false; // rs=0Ch alias of BC0F/BC0T.

    // Unused COP0 transfer encodings are inert.
    for (const auto rs : {1U, 2U, 3U, 5U, 6U, 7U, 9U, 10U, 11U, 13U, 14U, 15U}) {
        const auto instruction = decode(0x40000000U | (rs << 21U));
        if (instruction.operation != Operation::cop0_nop) return false;
    }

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
    if (decode(0x00200003U).supported()) return false; // SRA with rs != 0
    if (decode(0x00221847U).supported()) return false; // SRAV with shamt != 0
    if (decode(0x00200012U).supported()) return false; // MFLO with rs != 0
    if (decode(0x01000813U).supported()) return false; // MTLO with rd != 0
    if (decode(0x01090819U).supported()) return false; // MULTU with rd != 0
    if (decode(0x0109081BU).supported()) return false; // DIVU with rd != 0
    if (decode(0x0120F849U).supported()) return false; // JALR with shamt != 0

    // Reserved-field validation for immediate and coprocessor encodings.
    if (decode(0x18080001U).supported()) return false; // BLEZ with rt != 0
    if (decode(0x1C080001U).supported()) return false; // BGTZ with rt != 0
    if (decode(0x3D080001U).supported()) return false; // LUI with rs != 0
    if (decode(0x40086001U).supported()) return false; // MFC0 low reserved bits
    if (decode(0x40886001U).supported()) return false; // MTC0 low reserved bits
    if (decode(0x42000011U).operation != Operation::cop0_nop) return false; // unused command
    if (decode(0x41040001U).supported()) return false; // BC0 RT reserved bits
    if (decode(0x41200001U).operation != Operation::cop0_nop) return false; // unused COP0 transfer encoding
    if (decode(0xFC000000U).supported()) return false;

    // Operation-aware GPR dependency metadata used by CPU hazard modeling.
    const auto lui_dependencies = decode(0x3C080123U); // lui $t0, 0x123
    if (nemesis::mips::gpr_read_mask(lui_dependencies) != 0U ||
        !nemesis::mips::writes_gpr(lui_dependencies, 8U) ||
        nemesis::mips::writes_gpr(lui_dependencies, 0U)) return false;

    const auto addiu_dependencies = decode(0x25280004U); // addiu $t0, $t1, 4
    if (!nemesis::mips::reads_gpr(addiu_dependencies, 9U) ||
        nemesis::mips::reads_gpr(addiu_dependencies, 8U) ||
        !nemesis::mips::writes_gpr(addiu_dependencies, 8U)) return false;

    const auto addu_dependencies = decode(0x012A4021U); // addu $t0, $t1, $t2
    if (!nemesis::mips::reads_gpr(addu_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(addu_dependencies, 10U) ||
        !nemesis::mips::writes_gpr(addu_dependencies, 8U)) return false;

    const auto lw_dependencies = decode(0x8FA80010U); // lw $t0, 16($sp)
    if (!nemesis::mips::reads_gpr(lw_dependencies, 29U) ||
        nemesis::mips::reads_gpr(lw_dependencies, 8U) ||
        !nemesis::mips::writes_gpr(lw_dependencies, 8U)) return false;

    const auto lwl_dependencies = decode(0x89280001U); // lwl $t0, 1($t1)
    if (!nemesis::mips::reads_gpr(lwl_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(lwl_dependencies, 8U) ||
        !nemesis::mips::writes_gpr(lwl_dependencies, 8U)) return false;

    const auto sw_dependencies = decode(0xAD280010U); // sw $t0, 16($t1)
    if (!nemesis::mips::reads_gpr(sw_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(sw_dependencies, 8U) ||
        nemesis::mips::writes_gpr(sw_dependencies, 8U)) return false;

    const auto mfc0_dependencies = decode(0x40086000U);
    const auto mtc0_dependencies = decode(0x40886000U);
    const auto mfc0_absent_dependencies = decode(0x40088000U);
    const auto mtc0_absent_dependencies = decode(0x40888000U);
    if (nemesis::mips::gpr_read_mask(mfc0_dependencies) != 0U ||
        !nemesis::mips::writes_gpr(mfc0_dependencies, 8U) ||
        !nemesis::mips::reads_gpr(mtc0_dependencies, 8U) ||
        nemesis::mips::gpr_write_mask(mtc0_dependencies) != 0U ||
        nemesis::mips::gpr_write_mask(mfc0_absent_dependencies) != 0U ||
        nemesis::mips::writes_gpr(mfc0_absent_dependencies, 8U) ||
        nemesis::mips::gpr_read_mask(mtc0_absent_dependencies) != 0U ||
        nemesis::mips::reads_gpr(mtc0_absent_dependencies, 8U)) return false;

    const auto bc0f_dependencies = decode(0x41000003U);
    const auto bc0t_dependencies = decode(0x41010003U);
    if (nemesis::mips::gpr_read_mask(bc0f_dependencies) != 0U ||
        nemesis::mips::gpr_write_mask(bc0f_dependencies) != 0U ||
        nemesis::mips::gpr_read_mask(bc0t_dependencies) != 0U ||
        nemesis::mips::gpr_write_mask(bc0t_dependencies) != 0U) return false;

    const auto jal_dependencies = decode(0x0C123456U);
    const auto jalr_dependencies = decode(0x0120F809U); // jalr $ra, $t1
    const auto bgezal_dependencies = decode(0x05310001U);
    if (!nemesis::mips::writes_gpr(jal_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(jalr_dependencies, 9U) ||
        !nemesis::mips::writes_gpr(jalr_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(bgezal_dependencies, 9U) ||
        !nemesis::mips::writes_gpr(bgezal_dependencies, 31U)) return false;

    const auto shift_dependencies = decode(0x00094080U); // sll $t0, $t1, 2
    if (!nemesis::mips::reads_gpr(shift_dependencies, 9U) ||
        nemesis::mips::reads_gpr(shift_dependencies, 0U) ||
        !nemesis::mips::writes_gpr(shift_dependencies, 8U)) return false;

    // Centralized memory-operation classification for bus hazard modeling.
    constexpr Operation loads[] = {
        Operation::lb, Operation::lh, Operation::lwl, Operation::lw,
        Operation::lbu, Operation::lhu, Operation::lwr
    };
    constexpr Operation stores[] = {
        Operation::sb, Operation::sh, Operation::swl, Operation::sw, Operation::swr
    };
    for (const auto operation : loads) {
        if (!nemesis::mips::is_load_operation(operation) ||
            nemesis::mips::is_store_operation(operation) ||
            !nemesis::mips::is_memory_access_operation(operation)) return false;
    }
    for (const auto operation : stores) {
        if (nemesis::mips::is_load_operation(operation) ||
            !nemesis::mips::is_store_operation(operation) ||
            !nemesis::mips::is_memory_access_operation(operation)) return false;
    }
    if (nemesis::mips::is_memory_access_operation(Operation::addu) ||
        nemesis::mips::is_load_operation(Operation::unknown) ||
        nemesis::mips::is_store_operation(Operation::unknown)) return false;


    // Complete control-transfer dependency metadata coverage.
    const auto beq_dependencies = decode(0x112A0001U); // beq $t1, $t2, +1
    const auto bne_dependencies = decode(0x152A0001U); // bne $t1, $t2, +1
    const auto blez_dependencies = decode(0x19200001U); // blez $t1, +1
    const auto bgtz_dependencies = decode(0x1D200001U); // bgtz $t1, +1
    const auto bltz_dependencies = decode(0x05200001U); // bltz $t1, +1
    const auto bgez_dependencies = decode(0x05210001U); // bgez $t1, +1
    const auto bltzal_link_dependencies = decode(0x05300001U);
    const auto j_dependencies = decode(0x08000001U);
    const auto jr_dependencies = decode(0x01200008U); // jr $t1
    if (!nemesis::mips::reads_gpr(beq_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(beq_dependencies, 10U) ||
        nemesis::mips::writes_gpr(beq_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(bne_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(bne_dependencies, 10U) ||
        nemesis::mips::writes_gpr(bne_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(blez_dependencies, 9U) ||
        nemesis::mips::reads_gpr(blez_dependencies, 0U) ||
        nemesis::mips::writes_gpr(blez_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(bgtz_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(bltz_dependencies, 9U) ||
        !nemesis::mips::reads_gpr(bgez_dependencies, 9U) ||
        nemesis::mips::writes_gpr(bltz_dependencies, 31U) ||
        !nemesis::mips::reads_gpr(bltzal_link_dependencies, 9U) ||
        !nemesis::mips::writes_gpr(bltzal_link_dependencies, 31U) ||
        nemesis::mips::gpr_read_mask(j_dependencies) != 0U ||
        nemesis::mips::gpr_write_mask(j_dependencies) != 0U ||
        !nemesis::mips::reads_gpr(jr_dependencies, 9U) ||
        nemesis::mips::gpr_write_mask(jr_dependencies) != 0U) return false;


    // Exact read/write masks across the remaining instruction families.
    const auto has_dependencies = [](const auto& instruction,
        std::uint32_t expected_reads, std::uint32_t expected_writes) {
        return nemesis::mips::gpr_read_mask(instruction) == expected_reads &&
            nemesis::mips::gpr_write_mask(instruction) == expected_writes;
    };
    constexpr std::uint32_t r8 = std::uint32_t{1U} << 8U;
    constexpr std::uint32_t r9 = std::uint32_t{1U} << 9U;
    constexpr std::uint32_t r10 = std::uint32_t{1U} << 10U;
    constexpr std::uint32_t ra = std::uint32_t{1U} << 31U;
    if (!has_dependencies(decode(0x00094080U), r9, r8) || // SLL
        !has_dependencies(decode(0x012A4024U), r9 | r10, r8) || // SLLV
        !has_dependencies(decode(0x01200008U), r9, 0U) || // JR
        !has_dependencies(decode(0x0120F809U), r9, ra) || // JALR
        !has_dependencies(decode(0x00004010U), 0U, r8) || // MFHI
        !has_dependencies(decode(0x01200011U), r9, 0U) || // MTHI
        !has_dependencies(decode(0x012A0018U), r9 | r10, 0U) || // MULT
        !has_dependencies(decode(0x012A4021U), r9 | r10, r8) || // ADDU
        !has_dependencies(decode(0x112A0001U), r9 | r10, 0U) || // BEQ
        !has_dependencies(decode(0x19200001U), r9, 0U) || // BLEZ
        !has_dependencies(decode(0x25280004U), r9, r8) || // ADDIU
        !has_dependencies(decode(0x3C080123U), 0U, r8) || // LUI
        !has_dependencies(decode(0x8D280010U), r9, r8) || // LW
        !has_dependencies(decode(0x89280001U), r9 | r8, r8) || // LWL
        !has_dependencies(decode(0xAD280010U), r9 | r8, 0U) || // SW
        !has_dependencies(decode(0xA9280001U), r9 | r8, 0U) || // SWL
        !has_dependencies(decode(0x40086000U), 0U, r8) || // MFC0
        !has_dependencies(decode(0x48082800U), 0U, r8) || // MFC2
        !has_dependencies(decode(0x48482800U), 0U, r8) || // CFC2
        !has_dependencies(decode(0x48882800U), r8, 0U) || // MTC2
        !has_dependencies(decode(0x48C82800U), r8, 0U) || // CTC2
        !has_dependencies(decode(0x40886000U), r8, 0U) || // MTC0
        !has_dependencies(decode(0x0C123456U), 0U, ra) || // JAL
        !has_dependencies(decode(0x05300001U), r9, ra)) return false; // BLTZAL

    return true;
}
