#include <cstdlib>
#include <iostream>
auto test_version() -> bool;
auto test_psx_exe() -> bool;
auto test_cpu_state() -> bool;
auto test_mips_decoder() -> bool;
auto test_mips_control_flow() -> bool;
auto test_mips_basic_blocks() -> bool;
auto test_mips_interpreter() -> bool;
auto test_mips_memory() -> bool;
auto test_psx_exe_loader() -> bool;
auto test_mips_exceptions() -> bool;
auto test_interrupt_controller() -> bool;
auto test_psx_bus() -> bool;
auto test_mips_bus_execution() -> bool;
auto test_dma_controller() -> bool;
auto test_psx_gpu() -> bool;
auto test_timer_controller() -> bool;
auto test_cue_sheet() -> bool;
auto test_disc_image() -> bool;
auto test_cdrom_controller() -> bool;
auto test_cdrom_sector_stream() -> bool;
auto test_disc_image_track_source() -> bool;
auto test_xa_adpcm_decoder() -> bool;
auto test_spu_cd_audio_input() -> bool;
auto test_spu_adpcm_decoder() -> bool;
auto test_spu_adsr() -> bool;
auto test_spu_ram() -> bool;
auto test_spu_voice_registers() -> bool;
auto test_spu_voice_playback() -> bool;
auto test_spu_voice_playback_bank() -> bool;
int main() {
    const bool version_ok = test_version();
    const bool psx_exe_ok = test_psx_exe();
    const bool cpu_state_ok = test_cpu_state();
    const bool mips_decoder_ok = test_mips_decoder();
    const bool mips_control_flow_ok = test_mips_control_flow();
    const bool mips_basic_blocks_ok = test_mips_basic_blocks();
    const bool mips_interpreter_ok = test_mips_interpreter();
    const bool mips_memory_ok = test_mips_memory();
    const bool psx_exe_loader_ok = test_psx_exe_loader();
    const bool mips_exceptions_ok = test_mips_exceptions();
    const bool interrupt_controller_ok = test_interrupt_controller();
    const bool psx_bus_ok = test_psx_bus();
    const bool mips_bus_execution_ok = test_mips_bus_execution();
    const bool dma_controller_ok = test_dma_controller();
    const bool psx_gpu_ok = test_psx_gpu();
    const bool timer_controller_ok = test_timer_controller();
    const bool cue_sheet_ok = test_cue_sheet();
    const bool disc_image_ok = test_disc_image();
    const bool cdrom_controller_ok = test_cdrom_controller();
    const bool cdrom_sector_stream_ok = test_cdrom_sector_stream();
    const bool disc_image_track_source_ok = test_disc_image_track_source();
    const bool xa_adpcm_decoder_ok = test_xa_adpcm_decoder();
    const bool spu_cd_audio_input_ok = test_spu_cd_audio_input();
    const bool spu_adpcm_decoder_ok = test_spu_adpcm_decoder();
    const bool spu_adsr_ok = test_spu_adsr();
    const bool spu_ram_ok = test_spu_ram();
    const bool spu_voice_registers_ok = test_spu_voice_registers();
    const bool spu_voice_playback_ok = test_spu_voice_playback();
    const bool spu_voice_playback_bank_ok = test_spu_voice_playback_bank();
    if (!version_ok) std::cerr << "[FAIL] version test\n"; else std::cout << "[PASS] version test\n";
    if (!psx_exe_ok) std::cerr << "[FAIL] PS-X EXE parser test\n"; else std::cout << "[PASS] PS-X EXE parser test\n";
    if (!cpu_state_ok) std::cerr << "[FAIL] MIPS CPU state test\n"; else std::cout << "[PASS] MIPS CPU state test\n";
    if (!mips_decoder_ok) std::cerr << "[FAIL] MIPS decoder test\n"; else std::cout << "[PASS] MIPS decoder test\n";
    if (!mips_control_flow_ok) std::cerr << "[FAIL] MIPS control-flow test\n"; else std::cout << "[PASS] MIPS control-flow test\n";
    if (!mips_basic_blocks_ok) std::cerr << "[FAIL] MIPS basic-block test\n"; else std::cout << "[PASS] MIPS basic-block test\n";
    if (!mips_interpreter_ok) std::cerr << "[FAIL] MIPS interpreter test\n"; else std::cout << "[PASS] MIPS interpreter test\n";
    if (!mips_memory_ok) std::cerr << "[FAIL] MIPS memory test\n"; else std::cout << "[PASS] MIPS memory test\n";
    if (!psx_exe_loader_ok) std::cerr << "[FAIL] PS-X EXE loader test\n"; else std::cout << "[PASS] PS-X EXE loader test\n";
    if (!mips_exceptions_ok) std::cerr << "[FAIL] MIPS exception test\n"; else std::cout << "[PASS] MIPS exception test\n";
    if (!interrupt_controller_ok) std::cerr << "[FAIL] PS1 interrupt controller test\n"; else std::cout << "[PASS] PS1 interrupt controller test\n";
    if (!psx_bus_ok) std::cerr << "[FAIL] PS1 bus test\n"; else std::cout << "[PASS] PS1 bus test\n";
    if (!mips_bus_execution_ok) std::cerr << "[FAIL] MIPS bus execution test\n"; else std::cout << "[PASS] MIPS bus execution test\n";
    if (!dma_controller_ok) std::cerr << "[FAIL] PS1 DMA controller test\n"; else std::cout << "[PASS] PS1 DMA controller test\n";
    if (!psx_gpu_ok) std::cerr << "[FAIL] PS1 GPU test\n"; else std::cout << "[PASS] PS1 GPU test\n";
    if (!timer_controller_ok) std::cerr << "[FAIL] PS1 timer controller test\n"; else std::cout << "[PASS] PS1 timer controller test\n";
    if (!cue_sheet_ok) std::cerr << "[FAIL] CUE sheet parser test\n"; else std::cout << "[PASS] CUE sheet parser test\n";
    if (!disc_image_ok) std::cerr << "[FAIL] CUE/BIN sector reader test\n"; else std::cout << "[PASS] CUE/BIN sector reader test\n";
    if (!cdrom_controller_ok) std::cerr << "[FAIL] CD-ROM controller test\n"; else std::cout << "[PASS] CD-ROM controller test\n";
    if (!cdrom_sector_stream_ok) std::cerr << "[FAIL] CD-ROM sector stream test\n"; else std::cout << "[PASS] CD-ROM sector stream test\n";
    if (!disc_image_track_source_ok) std::cerr << "[FAIL] CD-ROM raw-sector decoder test\n"; else std::cout << "[PASS] CD-ROM raw-sector decoder test\n";
    if (!xa_adpcm_decoder_ok) std::cerr << "[FAIL] XA ADPCM decoder test\n"; else std::cout << "[PASS] XA ADPCM decoder test\n";
    if (!spu_cd_audio_input_ok) std::cerr << "[FAIL] SPU CD audio input test\n"; else std::cout << "[PASS] SPU CD audio input test\n";
    if (!spu_adpcm_decoder_ok) std::cerr << "[FAIL] SPU ADPCM block decoder test\n"; else std::cout << "[PASS] SPU ADPCM block decoder test\n";
    if (!spu_adsr_ok) std::cerr << "[FAIL] SPU ADSR test\n"; else std::cout << "[PASS] SPU ADSR test\n";
    if (!spu_ram_ok) std::cerr << "[FAIL] SPU RAM test\n"; else std::cout << "[PASS] SPU RAM test\n";
    if (!spu_voice_registers_ok) std::cerr << "[FAIL] SPU voice register test\n"; else std::cout << "[PASS] SPU voice register test\n";
    if (!spu_voice_playback_ok) std::cerr << "[FAIL] SPU voice playback test\n"; else std::cout << "[PASS] SPU voice playback test\n";
    if (!spu_voice_playback_bank_ok) std::cerr << "[FAIL] SPU voice playback bank test\n"; else std::cout << "[PASS] SPU voice playback bank test\n";
    return (version_ok && psx_exe_ok && cpu_state_ok && mips_decoder_ok &&
        mips_control_flow_ok && mips_basic_blocks_ok && mips_interpreter_ok &&
        mips_memory_ok && psx_exe_loader_ok && mips_exceptions_ok &&
        interrupt_controller_ok && psx_bus_ok && mips_bus_execution_ok &&
        dma_controller_ok && psx_gpu_ok && timer_controller_ok && cue_sheet_ok &&
        disc_image_ok && cdrom_controller_ok && cdrom_sector_stream_ok && disc_image_track_source_ok && xa_adpcm_decoder_ok && spu_cd_audio_input_ok && spu_adpcm_decoder_ok && spu_adsr_ok && spu_ram_ok && spu_voice_registers_ok && spu_voice_playback_ok && spu_voice_playback_bank_ok) ? EXIT_SUCCESS : EXIT_FAILURE;
}
