#include <nemesis/mips/spu_register_file.hpp>
#include <nemesis/mips/spu_ram.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_spu_register_file() -> bool {
    using namespace nemesis::mips;
    SpuRam ram;
    SpuVoiceRegisterBank registers;
    SpuVoicePlaybackBank playback(ram);
    SpuRegisterFile file(ram, registers, playback);
    InterruptController interrupts;
    file.set_interrupt_controller(&interrupts);

    constexpr auto voice23_pitch = SpuRegisterFile::voice_base + 23U * 0x10U + 0x04U;
    if (file.write16(voice23_pitch, 0x1000U) != SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::voice_base + 23U * 0x10U + 0x06U, 2U) != SpuRegisterStatus::success ||
        file.read16(voice23_pitch).value != 0x1000U ||
        file.read16(voice23_pitch).status != SpuRegisterStatus::success) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] voice register mapping failed\n";
        return false;
    }

    std::array<std::uint8_t, 16U> block{};
    block[1U] = 0x01U;
    block[2U] = 0x01U;
    ram.write(16U, block);

    if (file.write32(SpuRegisterFile::key_on_low, 0x00800000U) != SpuRegisterStatus::success ||
        registers.key_on_mask() != 0x00800000U) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] 32-bit KON mapping failed\n";
        return false;
    }
    if (file.write16(SpuRegisterFile::voice_base + 0x0CU, 0x7FFFU) !=
        SpuRegisterStatus::read_only) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] ENVX write protection failed\n";
        return false;
    }

    const auto write_only = file.read16(SpuRegisterFile::key_on_low);
    if (write_only.status != SpuRegisterStatus::write_only) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] KON read access status failed\n";
        return false;
    }

    if (file.write16(SpuRegisterFile::irq_address, 2U) != SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::spu_control, 0x0040U) != SpuRegisterStatus::success) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] IRQ configuration failed\\n";
        return false;
    }

    playback.apply_key_commands(registers);
    if (!playback.playing(23U)) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] voice 23 key-on dispatch failed\n";
        return false;
    }
    const auto irq_status = file.read16(SpuRegisterFile::spu_status);
    if ((interrupts.status() & (1U << 9U)) == 0U ||
        irq_status.status != SpuRegisterStatus::success ||
        (irq_status.value & 0x0040U) == 0U) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] voice IRQ address match failed\\n";
        return false;
    }
    if (file.write16(SpuRegisterFile::spu_control, 0U) != SpuRegisterStatus::success ||
        (file.read16(SpuRegisterFile::spu_status).value & 0x0040U) != 0U) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] SPUCNT IRQ acknowledgement failed\\n";
        return false;
    }
    interrupts.write_status(~(1U << 9U));

    for (std::size_t i = 0U; i < 28U; ++i) (void)playback.render_mono();
    const auto endx = file.read32(SpuRegisterFile::endx_low);
    if (endx.status != SpuRegisterStatus::success || (endx.value & 0x00800000U) == 0U ||
        file.write16(SpuRegisterFile::endx_low, 0xFFFFU) != SpuRegisterStatus::read_only) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] ENDX mapping/access failed\n";
        return false;
    }

    // Manual SPU RAM transfers also compare each accessed byte address
    // against IRQA and request the same system IRQ9 source.
    if (file.write16(SpuRegisterFile::irq_address, 2U) != SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::transfer_address, 2U) != SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::spu_control, 0x0050U) != SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::transfer_fifo, 0xABCDU) != SpuRegisterStatus::success ||
        (file.read16(SpuRegisterFile::spu_status).value & 0x0040U) == 0U ||
        (interrupts.status() & (1U << 9U)) == 0U) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] transfer IRQ address match failed\\n";
        return false;
    }
    (void)file.write16(SpuRegisterFile::spu_control, 0U);
    interrupts.write_status(~(1U << 9U));

    // Main volume is independently programmable per channel. The live
    // MVOLX readback reflects the current sweep output and is read-only.
    if (file.write16(SpuRegisterFile::main_volume_left, 0x2000U) !=
            SpuRegisterStatus::success ||
        file.write16(SpuRegisterFile::main_volume_right, 0x1000U) !=
            SpuRegisterStatus::success ||
        file.read16(SpuRegisterFile::main_volume_left).value != 0x2000U ||
        file.read16(SpuRegisterFile::main_volume_right).value != 0x1000U) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] main volume register mapping failed\n";
        return false;
    }
    (void)playback.render_stereo(registers);
    const auto current_left = file.read16(SpuRegisterFile::current_main_volume_left);
    const auto current_right = file.read16(SpuRegisterFile::current_main_volume_right);
    if (current_left.status != SpuRegisterStatus::success ||
        current_left.value != 0x4000U ||
        current_right.status != SpuRegisterStatus::success ||
        current_right.value != 0x2000U ||
        file.write16(SpuRegisterFile::current_main_volume_left, 0U) !=
            SpuRegisterStatus::read_only) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] current main volume readback failed\n";
        return false;
    }

    const auto rev_write_left = file.write16(SpuRegisterFile::reverb_output_volume_left, 0x2000U);
    const auto rev_write_right = file.write16(SpuRegisterFile::reverb_output_volume_right, 0x1000U);
    const auto rev_write_esa = file.write16(SpuRegisterFile::reverb_work_area_start, 0x0100U);
    const auto rev_write_eon0 = file.write16(SpuRegisterFile::reverb_send_low, 0xA55AU);
    const auto rev_write_eon1 = file.write16(SpuRegisterFile::reverb_send_high, 0x01A5U);
    const auto rev_write_vlin = file.write16(SpuRegisterFile::reverb_config_base + 30U * 2U, 0x7FFFU);
    if (rev_write_left != SpuRegisterStatus::success ||
        rev_write_right != SpuRegisterStatus::success ||
        rev_write_esa != SpuRegisterStatus::success ||
        rev_write_eon0 != SpuRegisterStatus::success ||
        rev_write_eon1 != SpuRegisterStatus::success ||
        rev_write_vlin != SpuRegisterStatus::success ||
        file.read16(SpuRegisterFile::reverb_output_volume_left).value != 0x2000U ||
        file.read16(SpuRegisterFile::reverb_output_volume_right).value != 0x1000U ||
        file.read16(SpuRegisterFile::reverb_work_area_start).value != 0x0100U ||
        file.reverb_send_mask() != 0x00A5A55AU ||
        file.reverb().read_register(SpuReverb::v_l_in) != 0x7FFFU) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] reverb register map failed status="
            << static_cast<int>(rev_write_left) << ","
            << static_cast<int>(rev_write_right) << ","
            << static_cast<int>(rev_write_esa) << ","
            << static_cast<int>(rev_write_eon0) << ","
            << static_cast<int>(rev_write_eon1) << ","
            << static_cast<int>(rev_write_vlin)
            << " read=" << file.read16(SpuRegisterFile::reverb_output_volume_left).value
            << "," << file.read16(SpuRegisterFile::reverb_output_volume_right).value
            << "," << file.read16(SpuRegisterFile::reverb_work_area_start).value
            << " mask=" << file.reverb_send_mask()
            << " vlin=" << file.reverb().read_register(SpuReverb::v_l_in) << "\\n";
        return false;
    }

    if (file.write16(SpuRegisterFile::voice_base + 1U, 0U) != SpuRegisterStatus::unaligned ||
        file.read16(0x1F801DA0U).status != SpuRegisterStatus::unmapped) {
        std::cerr << "[SPU-REGISTER-FILE-TEST] invalid address handling failed\n";
        return false;
    }
    return true;
}
