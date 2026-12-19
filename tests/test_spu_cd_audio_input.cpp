#include <nemesis/mips/spu_cd_audio_input.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_spu_cd_audio_input() -> bool {
    using namespace nemesis::mips;
    SpuCdAudioInput input;
    StereoPcmFrame output{};

    const std::array<std::int16_t, 4U> mono{{0, 1000, 2000, 3000}};
    input.submit_pcm_sector(10U, 37800U, 1U, mono);
    if (input.accepted_sectors() != 1U || input.queued_frames() != 4U ||
        input.input_sample_rate() != 37800U || input.last_lba() != 10U)
        { std::cerr << "[SPU-TEST] assertion 1 failed\n"; return false; }
    if (!input.render_frame(output) || output.left != 0 || output.right != 0)
        { std::cerr << "[SPU-TEST] assertion 2 failed\n"; return false; }
    if (!input.render_frame(output) || output.left < 850 || output.left > 860 ||
        output.right != output.left)
        { std::cerr << "[SPU-TEST] assertion 3 failed\n"; return false; }

    input.reset();
    const std::array<std::int16_t, 6U> stereo{{1000, -1000, 2000, -2000, 3000, -3000}};
    input.submit_pcm_sector(11U, 18900U, 2U, stereo);
    if (input.queued_frames() != 3U || input.input_sample_rate() != 18900U)
        { std::cerr << "[SPU-TEST] assertion 4 failed\n"; return false; }
    if (!input.render_frame(output) || output.left < 998 || output.left > 1000 || output.right > -998 || output.right < -1000)
        { std::cerr << "[SPU-TEST] assertion 5 failed\n"; return false; }

    input.set_volume(0x4000U, 0x2000U);
    if (!input.render_frame(output) || output.left < 713 || output.left > 714 ||
        output.right > -356 || output.right < -357)
        { std::cerr << "[SPU-TEST] assertion 6 failed\n"; return false; }

    input.set_enabled(false);
    if (!input.render_frame(output) || output.left != 0 || output.right != 0)
        { std::cerr << "[SPU-TEST] assertion 7 failed\n"; return false; }
    input.set_enabled(true);
    input.set_muted(true);
    if (!input.render_frame(output) || output.left != 0 || output.right != 0)
        { std::cerr << "[SPU-TEST] assertion 8 failed\n"; return false; }

    // Invalid source rates and malformed interleaving are rejected.
    const std::array<std::int16_t, 3U> malformed{{1, 2, 3}};
    input.submit_pcm_sector(12U, 44100U, 2U, malformed);
    if (input.rejected_sectors() != 1U)
        { std::cerr << "[SPU-TEST] assertion 9 failed\n"; return false; }

    // Bounded FIFO evicts the oldest frames rather than growing without limit.
    input.reset();
    std::array<std::int16_t, SpuCdAudioInput::fifo_capacity_frames + 8U> large{};
    input.submit_pcm_sector(13U, 37800U, 1U, large);
    return input.queued_frames() == SpuCdAudioInput::fifo_capacity_frames &&
        input.dropped_frames() == 8U && input.accepted_sectors() == 1U;
}
