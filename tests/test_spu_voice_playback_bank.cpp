#include <nemesis/mips/spu_voice_playback_bank.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_spu_voice_playback_bank() -> bool {
    using namespace nemesis::mips;
    SpuRam ram;
    SpuVoiceRegisterBank registers;
    SpuVoicePlaybackBank players(ram);

    std::array<std::uint8_t, 16U> block0{};
    std::array<std::uint8_t, 16U> block23{};
    block0[2U] = 0x01U;
    block23[2U] = 0x02U;
    ram.write(0U, block0);
    ram.write(16U, block23);

    if (!registers.write(0U, 0x00U, 0x3FFFU) ||
        !registers.write(0U, 0x02U, 0x0000U) ||
        !registers.write(0U, 0x04U, 0x1000U) ||
        !registers.write(0U, 0x06U, 0U) ||
        !registers.write(23U, 0x00U, 0x0000U) ||
        !registers.write(23U, 0x02U, 0x4000U) ||
        !registers.write(23U, 0x04U, 0x1000U) ||
        !registers.write(23U, 0x06U, 2U)) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] voice register setup failed\n";
        return false;
    }

    registers.write_key_on_low(0x0001U);
    registers.write_key_on_high(0x0080U); // Voice 23 is bit 7 of KON high.
    players.apply_key_commands(registers);
    if (!players.playing(0U) || !players.playing(23U) ||
        registers.key_on_mask() != 0U) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] key-on dispatch failed\n";
        return false;
    }
    const auto startup = players.render_stereo(registers);
    const auto stereo = players.render_stereo(registers);
    if (startup.left != 0 || startup.right != 0 ||
        stereo.left <= 0 || stereo.right >= 0 ||
        -static_cast<std::int32_t>(stereo.right) <= stereo.left) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] Gaussian stereo pan failed: "
                  << stereo.left << "," << stereo.right << "\n";
        return false;
    }

    registers.write_key_off_high(0x0080U);
    players.apply_key_commands(registers);
    if (!players.playing(23U) || !players.playing(0U) ||
        registers.key_off_mask() != 0U) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] key-off dispatch failed\n";
        return false;
    }

    for (std::size_t i = 0U; i < 8U && players.playing(23U); ++i)
        (void)players.render_mono();
    if (players.playing(23U) || !players.playing(0U)) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] release completion failed\n";
        return false;
    }

    // Voice 0 reaches a one-shot end marker and contributes to ENDX.
    block0[1U] = 0x01U;
    ram.write(0U, block0);
    registers.write_key_on_low(0x0001U);
    players.apply_key_commands(registers);
    for (std::size_t i = 0U; i < 36U; ++i) (void)players.render_mono();
    if (players.playing(0U) || (players.endx_mask() & 1U) == 0U) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] ENDX aggregation failed\n";
        return false;
    }

    // Direct volume seeds the independent sweep generator. Linear sweep
    // uses the documented shift/step accumulator and saturates at +7FFFh.
    SpuVolumeSweep sweep;
    if (sweep.tick(0x3FFFU) != 32766 ||
        sweep.tick(0x8000U) != 32766 + 14336 ||
        sweep.tick(0x8000U) != 32767) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] linear volume sweep failed\\n";
        return false;
    }
    sweep.reset();
    if (sweep.tick(0x3FFFU) != 32766 ||
        sweep.tick(0xA000U) != 16382) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] decreasing volume sweep failed\\n";
        return false;
    }
    sweep.reset();
    if (sweep.tick(0x8000U) != 14336 ||
        sweep.tick(0x8000U) != 28672) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] sweep from zero failed\\n";
        return false;
    }

    players.reset();
    if (players.playing(0U) || players.playing(23U) || players.endx_mask() != 0U) {
        std::cerr << "[SPU-PLAYBACK-BANK-TEST] reset failed\n";
        return false;
    }
    return true;
}
