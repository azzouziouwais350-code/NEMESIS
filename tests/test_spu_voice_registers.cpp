#include <nemesis/mips/spu_voice_registers.hpp>

#include <cstdint>
#include <iostream>

auto test_spu_voice_registers() -> bool {
    using namespace nemesis::mips;
    SpuVoiceRegisterBank bank;

    if (SpuVoiceRegisterBank::voice_count != 24U ||
        bank.read(0U, 0x04U) != 0U ||
        bank.read(23U, 0x04U) != 0U) {
        std::cerr << "[SPU-VOICE-TEST] voice count/default pitch failed\n";
        return false;
    }

    if (!bank.write(23U, 0x00U, 0x1234U) ||
        !bank.write(23U, 0x02U, 0x5678U) ||
        !bank.write(23U, 0x08U, 0x9ABCU) ||
        bank.read(23U, 0x00U) != 0x1234U ||
        bank.read(23U, 0x02U) != 0x5678U ||
        bank.read(23U, 0x08U) != 0x9ABCU ||
        bank.read(24U, 0x00U).has_value() ||
        bank.read(0U, 0x01U).has_value() ||
        bank.write(24U, 0x00U, 1U) ||
        bank.write(0U, 0x10U, 1U) ||
        bank.write(0U, 0x0CU, 0x7FFFU)) {
        std::cerr << "[SPU-VOICE-TEST] voice register access validation failed\n";
        return false;
    }

    bank.write_key_on_low(0xA55AU);
    bank.write_key_on_high(0x00C3U);
    bank.write_key_off_low(0x0F0FU);
    bank.write_key_off_high(0x00F0U);
    if (bank.key_on_mask() != 0x00C3A55AU ||
        bank.key_off_mask() != 0x00F00F0FU) {
        std::cerr << "[SPU-VOICE-TEST] key masks failed\n";
        return false;
    }

    bank.clear_key_on_mask(0x0000000AU);
    bank.clear_key_off_mask(0x0000000FU);
    if (bank.key_on_mask() != 0x00C3A550U ||
        bank.key_off_mask() != 0x00F00F00U) {
        std::cerr << "[SPU-VOICE-TEST] key mask clear failed\n";
        return false;
    }

    bank.reset();
    if (bank.key_on_mask() != 0U || bank.key_off_mask() != 0U ||
        bank.read(23U, 0x00U) != 0U || bank.read(23U, 0x04U) != 0U) {
        std::cerr << "[SPU-VOICE-TEST] reset failed\n";
        return false;
    }
    return true;
}
