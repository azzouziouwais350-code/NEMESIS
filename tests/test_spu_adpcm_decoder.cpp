#include <nemesis/mips/spu_adpcm_decoder.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_spu_adpcm_decoder() -> bool {
    using namespace nemesis::mips;
    SpuAdpcmDecoder decoder;
    std::array<std::uint8_t, 16U> block{};

    const auto& silence = decoder.decode(block);
    if (silence.status != SpuAdpcmDecodeStatus::success ||
        silence.samples.front() != 0 || silence.samples.back() != 0) {
        std::cerr << "[SPU-ADPCM-TEST] silence failed\n";
        return false;
    }

    decoder.reset();
    block[2U] = 0xF1U;
    const auto& signed_samples = decoder.decode(block);
    if (signed_samples.samples[0U] != 4096 ||
        signed_samples.samples[1U] != -4096) {
        std::cerr << "[SPU-ADPCM-TEST] nibble order/sign failed\n";
        return false;
    }

    decoder.reset();
    block.fill(0U);
    block[0U] = 0x40U;
    block[2U] = 0x11U;
    const auto& filter4 = decoder.decode(block);
    if (filter4.status != SpuAdpcmDecodeStatus::success ||
        filter4.samples[0U] != 4096 || filter4.samples[1U] != 11904) {
        std::cerr << "[SPU-ADPCM-TEST] fifth predictor filter failed\n";
        return false;
    }

    decoder.reset();
    block.fill(0U);
    block[0U] = 0x0FU;
    block[2U] = 0xF1U;
    const auto& reserved_shift = decoder.decode(block);
    if (reserved_shift.shift != 9U ||
        reserved_shift.samples[0U] != 8 ||
        reserved_shift.samples[1U] != -8) {
        std::cerr << "[SPU-ADPCM-TEST] reserved shift failed\n";
        return false;
    }

    decoder.reset();
    block.fill(0U);
    block[1U] = 0x07U;
    const auto& flags = decoder.decode(block);
    if (!flags.loop_end() || !flags.loop_repeat() || !flags.loop_start() ||
        flags.flags != 0x07U) {
        std::cerr << "[SPU-ADPCM-TEST] loop flags failed\n";
        return false;
    }

    decoder.reset();
    block.fill(0U);
    block[0U] = 0x50U;
    const auto& invalid = decoder.decode(block);
    if (invalid.status != SpuAdpcmDecodeStatus::unsupported_filter ||
        decoder.previous_sample() != 0 || decoder.older_sample() != 0) {
        std::cerr << "[SPU-ADPCM-TEST] invalid filter handling failed\n";
        return false;
    }

    return true;
}
