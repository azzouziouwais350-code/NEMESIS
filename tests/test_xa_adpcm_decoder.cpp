#include <nemesis/mips/psx_audio_pipeline.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>

auto test_xa_adpcm_decoder() -> bool {
    using namespace nemesis::mips;
    XaAdpcmDecoder decoder;
    std::array<std::uint8_t, 2304U> payload{};
    XaAdpcmSectorInfo info{1U, 0U, 0x44U, 0x00U};

    const auto& mono = decoder.decode_sector(info, payload);
    if (mono.status != XaDecodeStatus::success || mono.channels != 1U ||
        mono.sample_rate != 37800U || mono.frame_count != 4032U ||
        mono.sample_count != 4032U ||
        !std::all_of(mono.samples.begin(), mono.samples.end(),
                     [](std::int16_t value) { return value == 0; }))
        { std::cerr << "[XA-TEST] assertion 1 failed\n"; return false; }

    payload[16U] = 0x01U;
    const auto& nonzero = decoder.decode_sector(info, payload);
    if (nonzero.status != XaDecodeStatus::success || nonzero.samples[0] != 4096)
        { std::cerr << "[XA-TEST] assertion 2 failed\n"; return false; }

    decoder.reset_predictors();
    payload.fill(0U);
    payload[16U] = 0x21U;
    info.coding = 0x05U; // stereo, 18.9 kHz, 4-bit
    const auto& stereo = decoder.decode_sector(info, payload);
    if (stereo.status != XaDecodeStatus::success || stereo.channels != 2U ||
        stereo.sample_rate != 18900U || stereo.frame_count != 2016U ||
        stereo.sample_count != 4032U || stereo.samples[0] != 4096 ||
        stereo.samples[1] != 8192)
        { std::cerr << "[XA-TEST] assertion 3 failed\n"; return false; }

    // Predictor state carries from the final decoded unit into the next sector.
    decoder.reset_predictors();
    payload.fill(0U);
    info.coding = 0x00U;
    payload[17U * 128U + 16U + 27U * 4U + 3U] = 0x10U;
    payload[17U * 128U + 11U] = 0x10U;
    const auto& tail = decoder.decode_sector(info, payload);
    if (tail.status != XaDecodeStatus::success || tail.samples[4031U] != 4096)
        { std::cerr << "[XA-TEST] assertion 4 failed\n"; return false; }
    payload.fill(0U);
    payload[4U] = 0x10U;
    const auto& continued = decoder.decode_sector(info, payload);
    if (continued.status != XaDecodeStatus::success || continued.samples[0U] != 3840)
        { std::cerr << "[XA-TEST] assertion 5 failed\n"; return false; }

    // XA has four predictor filters. Filter 3 uses coefficients 98/-55.
    decoder.reset_predictors();
    payload.fill(0U);
    info.coding = 0x00U;
    payload[4U] = 0x30U;
    payload[16U] = 0x11U;
    const auto& filter3 = decoder.decode_sector(info, payload);
    if (filter3.status != XaDecodeStatus::success ||
        filter3.samples[0U] != 4096 || filter3.samples[1U] != 6272)
        { std::cerr << "[XA-TEST] assertion 6 failed\n"; return false; }

    // Reserved shift values 13..15 behave as shift 9.
    decoder.reset_predictors();
    payload.fill(0U);
    payload[4U] = 0x0FU;
    payload[5U] = 0x0FU;
    payload[16U] = 0xF1U;
    const auto& largeShift = decoder.decode_sector(info, payload);
    if (largeShift.status != XaDecodeStatus::success ||
        largeShift.samples[0U] != 8 || largeShift.samples[28U] != -8)
        { std::cerr << "[XA-TEST] assertion 7 failed\n"; return false; }

    // 8-bit mono: each 128-byte group contains four 28-sample units.
    decoder.reset_predictors();
    payload.fill(0U);
    payload[16U] = 0x01U;
    info.coding = 0x10U;
    const auto& eightMono = decoder.decode_sector(info, payload);
    if (eightMono.status != XaDecodeStatus::success || eightMono.channels != 1U ||
        eightMono.sample_count != 2016U || eightMono.frame_count != 2016U ||
        eightMono.samples[0U] != 256)
        { std::cerr << "[XA-TEST] assertion 8 failed\n"; return false; }

    // 8-bit stereo interleaves unit 0/1 as left/right.
    decoder.reset_predictors();
    payload.fill(0U);
    payload[16U] = 0x01U;
    payload[17U] = 0x02U;
    info.coding = 0x11U;
    const auto& eightStereo = decoder.decode_sector(info, payload);
    if (eightStereo.status != XaDecodeStatus::success || eightStereo.channels != 2U ||
        eightStereo.sample_count != 2016U || eightStereo.frame_count != 1008U ||
        eightStereo.samples[0U] != 256 || eightStereo.samples[1U] != 512)
        { std::cerr << "[XA-TEST] assertion 9 failed\n"; return false; }

    info.coding = 0x80U;
    if (decoder.decode_sector(info, payload).status != XaDecodeStatus::unsupported_coding)
        { std::cerr << "[XA-TEST] assertion 10 failed\n"; return false; }

    info.coding = 0x00U;
    payload.fill(0U);
    PsxAudioPipeline pipeline;
    pipeline.submit_xa_sector(1234U, info, payload);
    pipeline.set_audio_muted(true);
    if (!pipeline.cd_input().muted()) { std::cerr << "[XA-TEST] assertion 10 failed\n"; return false; }
    pipeline.set_audio_muted(false);
    return pipeline.xa_decoder().last_lba() == 1234U &&
        pipeline.xa_decoder().output().status == XaDecodeStatus::success &&
        pipeline.cd_input().accepted_sectors() == 1U &&
        pipeline.cd_input().queued_frames() == 4032U &&
        pipeline.cd_input().input_sample_rate() == 37800U &&
        !pipeline.cd_input().muted();
}
