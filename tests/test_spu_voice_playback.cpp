#include <nemesis/mips/spu_voice_playback.hpp>
#include <nemesis/mips/spu_gaussian_interpolator.hpp>

#include <array>
#include <cstdint>
#include <iostream>

namespace {
auto make_block(std::uint8_t flags, std::uint8_t first_nibble = 1U) -> std::array<std::uint8_t, 16U> {
    std::array<std::uint8_t, 16U> block{};
    block[0U] = 0U;
    block[1U] = flags;
    block[2U] = first_nibble;
    return block;
}
}

auto test_spu_voice_playback() -> bool {
    using namespace nemesis::mips;
    const std::array<std::int16_t, 4U> impulse{0, 0, 0, 4096};
    if (SpuGaussianInterpolator::coefficient(0U) != -1 ||
        SpuGaussianInterpolator::coefficient(511U) != 0x59B3 ||
        SpuGaussianInterpolator::interpolate(impulse, 0U) != -1 ||
        SpuGaussianInterpolator::interpolate(impulse, 0xFFU) != 600) {
        std::cerr << "[SPU-PLAYBACK-TEST] Gaussian coefficient/index mapping failed\n";
        return false;
    }

    SpuRam ram;
    SpuVoicePlayback voice(ram);
    SpuVoiceRegisters registers{};
    registers.pitch = 0x1000U;
    registers.start_address = 2U; // SPU addresses are in 8-byte units.

    const auto normal = make_block(0U);
    ram.write(16U, normal);
    if (!voice.key_on(registers) || !voice.playing() ||
        voice.current_address() != 16U || voice.repeat_address() != 16U) {
        std::cerr << "[SPU-PLAYBACK-TEST] key-on/start address failed\n";
        return false;
    }
    const auto attack_sample = voice.render_sample();
    const auto delayed_sample = voice.render_sample();
    if (attack_sample > 0 || delayed_sample <= 0 || delayed_sample >= 4096 ||
        voice.sample_index() != 2U) {
        std::cerr << "[SPU-PLAYBACK-TEST] Gaussian startup/ADPCM stepping failed\n";
        return false;
    }

    voice.set_pitch(0x2000U);
    if (voice.render_sample() <= 0 || voice.sample_index() != 4U) {
        std::cerr << "[SPU-PLAYBACK-TEST] pitch counter stepping failed\n";
        return false;
    }

    voice.key_off();
    if (!voice.playing() || voice.envelope_phase() != SpuAdsrPhase::release) {
        std::cerr << "[SPU-PLAYBACK-TEST] key-off did not enter release\n";
        return false;
    }
    for (std::size_t i = 0U; i < 8U && voice.playing(); ++i)
        (void)voice.render_sample();
    if (voice.playing() || voice.envelope_level() != 0U) {
        std::cerr << "[SPU-PLAYBACK-TEST] release did not finish\n";
        return false;
    }

    // Loop-end without repeat sets ENDX and stops this simplified voice.
    ram.write(16U, make_block(0x01U));
    if (!voice.key_on(registers)) return false;
    for (std::size_t i = 0U; i < 36U; ++i) (void)voice.render_sample();
    if (voice.playing() || !voice.endx()) {
        std::cerr << "[SPU-PLAYBACK-TEST] end-and-mute handling failed\n";
        return false;
    }

    // Loop-end + repeat returns to the initial sample address.
    ram.write(16U, make_block(0x03U));
    if (!voice.key_on(registers)) return false;
    for (std::size_t i = 0U; i < 28U; ++i) (void)voice.render_sample();
    if (!voice.playing() || !voice.endx() || voice.current_address() != 16U ||
        voice.sample_index() != 0U) {
        std::cerr << "[SPU-PLAYBACK-TEST] end-and-repeat handling failed\n";
        return false;
    }

    // A loop-start marker updates the repeat address to its own block.
    ram.write(16U, make_block(0x04U));
    ram.write(32U, make_block(0x03U));
    if (!voice.key_on(registers)) return false;
    for (std::size_t i = 0U; i < 56U; ++i) (void)voice.render_sample();
    if (!voice.playing() || voice.repeat_address() != 16U ||
        voice.current_address() != 16U) {
        std::cerr << "[SPU-PLAYBACK-TEST] loop-start address tracking failed\n";
        return false;
    }

    registers.pitch = 0U;
    if (voice.key_on(registers) || voice.playing()) {
        std::cerr << "[SPU-PLAYBACK-TEST] zero pitch must not start playback\n";
        return false;
    }
    return true;
}
