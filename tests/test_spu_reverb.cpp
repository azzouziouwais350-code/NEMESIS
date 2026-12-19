#include <nemesis/mips/spu_reverb.hpp>
#include <nemesis/mips/spu_reverb_resampler.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

auto test_spu_reverb() -> bool {
    using namespace nemesis::mips;
    SpuRam ram;
    SpuReverb reverb(ram);

    if (reverb.write_register(SpuReverb::v_l_in, 0x7FFFU) == false ||
        reverb.write_register(SpuReverb::v_r_in, 0x7FFFU) == false ||
        reverb.read_register(SpuReverb::v_l_in) != 0x7FFFU ||
        reverb.write_register(SpuReverb::register_count, 1U) ||
        reverb.write_register(SpuReverb::v_comb1, 0x7FFFU) == false) {
        std::cerr << "[SPU-REVERB-TEST] configuration register access failed\n";
        return false;
    }

    // Address registers are expressed in eight-byte units; the current
    // reverb cursor advances by one 16-bit sample per reverb tick.
    reverb.set_work_area_start(0x100U);
    if (reverb.work_area_start() != 0x100U ||
        reverb.current_address() != 0x800U) {
        std::cerr << "[SPU-REVERB-TEST] work-area base mapping failed\n";
        return false;
    }

    // A configured comb tap reads the value in SPU RAM and applies its
    // signed Q15 coefficient. This checks the wet path without requiring
    // an unverified Sony preset or a host audio device.
    reverb.write_register(SpuReverb::m_l_comb1, 0U);
    reverb.write_register(SpuReverb::m_r_comb1, 1U);
    reverb.write_register(SpuReverb::v_comb1, 0x7FFFU);
    reverb.write_register(SpuReverb::v_comb2, 0U);
    reverb.write_register(SpuReverb::v_comb3, 0U);
    reverb.write_register(SpuReverb::v_comb4, 0U);
    reverb.write_register(SpuReverb::v_apf1, 0x7FFFU);
    reverb.write_register(SpuReverb::v_apf2, 0x7FFFU);
    reverb.write_register(SpuReverb::m_l_apf1, 2U);
    reverb.write_register(SpuReverb::m_r_apf1, 2U);
    reverb.write_register(SpuReverb::m_l_apf2, 3U);
    reverb.write_register(SpuReverb::m_r_apf2, 3U);
    reverb.set_output_volumes(0x7FFFU, 0x7FFFU);
    ram.write_spu16(0x800U, 12000U);
    ram.write_spu16(0x808U, static_cast<std::uint16_t>(-9000));
    const auto wet = reverb.process(0, 0, false);
    if (wet.left != 11996 || wet.right != -9000 ||
        reverb.current_address() != 0x802U) {
        std::cerr << "[SPU-REVERB-TEST] comb mix, output gain, or cursor failed output="
            << wet.left << "," << wet.right << " cursor=" << reverb.current_address() << "\n";
        return false;
    }

    // ESA bounds the circular work area. Advancing past the final halfword
    // wraps to ESA rather than exposing the lower part of sound RAM.
    reverb.set_work_area_start(0xFFFFU);
    if (reverb.current_address() != 0x7FFF8U) {
        std::cerr << "[SPU-REVERB-TEST] high work-area base failed\\n";
        return false;
    }
    (void)reverb.process(0, 0, false);
    (void)reverb.process(0, 0, false);
    (void)reverb.process(0, 0, false);
    (void)reverb.process(0, 0, false);
    if (reverb.current_address() != 0x7FFF8U) {
        std::cerr << "[SPU-REVERB-TEST] work-area wrap failed address="
            << reverb.current_address() << " base=" << reverb.work_area_start() << "\\n";
        return false;
    }

    // The 39-tap rate converter consumes one reverb tick per two mixer
    // samples, preserves both stereo channels, and resets its phase/history.
    SpuReverbResampler resampler;
    std::size_t reverb_ticks = 0U;
    std::int16_t last_left = 0;
    std::int16_t last_right = 0;
    SpuReverbSample converted{};
    for (std::size_t frame = 0U; frame < 128U; ++frame) {
        converted = resampler.process(4000, -4000,
            [&reverb_ticks, &last_left, &last_right](
                std::int16_t left, std::int16_t right) noexcept {
                ++reverb_ticks;
                last_left = left;
                last_right = right;
                return SpuReverbSample{left, right};
            });
    }
    if (reverb_ticks != 64U || last_left < 3990 || last_left > 4000 ||
        last_right > -3990 || last_right < -4000 ||
        converted.left == 0 || converted.right == 0 ||
        resampler.position() != 0U) {
        std::cerr << "[SPU-REVERB-TEST] 39-tap rate conversion failed ticks="
            << reverb_ticks << " input=" << last_left << "," << last_right
            << " output=" << converted.left << "," << converted.right
            << " phase=" << resampler.position() << "\\n";
        return false;
    }
    resampler.reset();
    if (resampler.position() != 0U) {
        std::cerr << "[SPU-REVERB-TEST] resampler reset failed\\n";
        return false;
    }

    // Golden impulse check: the center coefficient (0x4000) appears at
    // FIR tap 19, producing half-scale after the >>15 downsample stage.
    // The test also checks the documented 19-sample group delay.
    SpuReverbResampler impulse_resampler;
    std::array<SpuReverbSample, 32> impulse_inputs{};
    std::size_t impulse_ticks = 0U;
    for (std::size_t frame = 0U; frame < 64U; ++frame) {
        const auto left = frame == 0U ? static_cast<std::int16_t>(10000) : 0;
        const auto right = frame == 0U ? static_cast<std::int16_t>(-6000) : 0;
        (void)impulse_resampler.process(left, right,
            [&impulse_inputs, &impulse_ticks](
                std::int16_t input_left, std::int16_t input_right) noexcept {
                if (impulse_ticks < impulse_inputs.size()) {
                    impulse_inputs[impulse_ticks] = {input_left, input_right};
                }
                ++impulse_ticks;
                return SpuReverbSample{input_left, input_right};
            });
    }
    const bool leading_samples_zero =
        std::all_of(impulse_inputs.begin(), impulse_inputs.begin() + 9,
            [](const SpuReverbSample& sample) noexcept {
                return sample.left == 0 && sample.right == 0;
            });
    if (impulse_ticks != 32U || !leading_samples_zero ||
        impulse_inputs[9].left != 5000 ||
        impulse_inputs[9].right != -3000) {
        std::cerr << "[SPU-REVERB-TEST] FIR impulse vector failed ticks="
            << impulse_ticks << " tap19=" << impulse_inputs[9].left
            << "," << impulse_inputs[9].right << "\\n";
        return false;
    }

    // Signed Q15 products must use an arithmetic shift, not C++ division
    // (which truncates negative products toward zero). A -1 sample multiplied
    // by the smallest positive coefficient remains -1 at the SPU boundary.
    SpuReverb negative_q15_reverb(ram);
    negative_q15_reverb.set_work_area_start(0x100U);
    negative_q15_reverb.write_register(SpuReverb::m_l_comb1, 0U);
    negative_q15_reverb.write_register(SpuReverb::m_r_comb1, 0U);
    negative_q15_reverb.write_register(SpuReverb::v_comb1, 1U);
    negative_q15_reverb.write_register(SpuReverb::m_l_apf1, 4U);
    negative_q15_reverb.write_register(SpuReverb::m_r_apf1, 4U);
    negative_q15_reverb.write_register(SpuReverb::d_apf1, 2U);
    negative_q15_reverb.write_register(SpuReverb::v_apf1, 0x7FFFU);
    negative_q15_reverb.write_register(SpuReverb::m_l_apf2, 8U);
    negative_q15_reverb.write_register(SpuReverb::m_r_apf2, 8U);
    negative_q15_reverb.write_register(SpuReverb::d_apf2, 2U);
    negative_q15_reverb.write_register(SpuReverb::v_apf2, 0x7FFFU);
    negative_q15_reverb.set_output_volumes(0x7FFFU, 0x7FFFU);
    ram.write_spu16(0x800U, static_cast<std::uint16_t>(-1));
    ram.write_spu16(0x808U, static_cast<std::uint16_t>(-1));
    // Clear the APF source taps explicitly: this test reuses the RAM instance
    // from earlier vectors, which intentionally left nonzero history behind.
    ram.write_spu16(0x810U, 0U);
    ram.write_spu16(0x830U, 0U);
    const auto negative_q15 = negative_q15_reverb.process(0, 0, false);
    if (negative_q15.left != -1 || negative_q15.right != -1) {
        std::cerr << "[SPU-REVERB-TEST] signed Q15 rounding failed output="
            << negative_q15.left << "," << negative_q15.right << "\\n";
        return false;
    }

    // Reset restores deterministic register/cursor state.
    reverb.reset();
    if (reverb.read_register(SpuReverb::v_comb1) != 0U ||
        reverb.work_area_start() != 0U || reverb.current_address() != 0U ||
        reverb.output_left_volume() != 0U) {
        std::cerr << "[SPU-REVERB-TEST] reset failed\n";
        return false;
    }
    return true;
}
