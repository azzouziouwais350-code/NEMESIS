add_executable(nemesis_tests
    test_main.cpp
    test_version.cpp
    test_psx_exe.cpp
    test_cpu_state.cpp
    test_mips_decoder.cpp
    test_mips_control_flow.cpp
    test_mips_basic_blocks.cpp
    test_mips_interpreter.cpp
    test_mips_memory.cpp
    test_psx_exe_loader.cpp
    test_mips_exceptions.cpp
    test_interrupt_controller.cpp
    test_psx_bus.cpp
    test_mips_bus_execution.cpp
    test_dma_controller.cpp
    test_psx_gpu.cpp
    test_timer_controller.cpp
    test_cue_sheet.cpp
    test_disc_image.cpp
    test_cdrom_controller.cpp
    test_cdrom_sector_stream.cpp
    test_disc_image_track_source.cpp
    test_xa_adpcm_decoder.cpp
    test_spu_cd_audio_input.cpp
)
target_link_libraries(nemesis_tests PRIVATE NEMESIS::Core nemesis_build_options)
add_test(NAME nemesis_tests COMMAND nemesis_tests)
