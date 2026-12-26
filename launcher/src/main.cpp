#include <nemesis/mips/psx_boot_machine.hpp>
#include <nemesis/mips/interpreter.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

constexpr std::size_t bios_size = 512U * 1024U;
constexpr std::size_t guest_ram_size = 2U * 1024U * 1024U;

auto read_file(const std::filesystem::path& path, std::vector<std::byte>& bytes)
    -> bool {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return false;
    const auto end = input.tellg();
    if (end < 0) return false;
    const auto size = static_cast<std::uintmax_t>(end);
    if (size > static_cast<std::uintmax_t>(
            std::numeric_limits<std::size_t>::max()))
        return false;
    bytes.resize(static_cast<std::size_t>(size));
    input.seekg(0, std::ios::beg);
    if (!input) return false;
    if (!bytes.empty()) {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
    return input.good() || (input.eof() && input.gcount() ==
        static_cast<std::streamsize>(bytes.size()));
}

auto parse_steps(std::string_view text, std::uint64_t& value) -> bool {
    if (text.empty()) return false;
    const auto result = std::from_chars(
        text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size()
        && value != 0U;
}

auto print_usage() -> void {
    std::cout
        << "NEMESIS boot diagnostic\n"
        << "  nemesis_boot --disc game.cue --bios bios.bin [--steps N]\n"
        << "  nemesis_boot --disc game.cue --direct-exe [--track N] [--steps N]\n"
        << "\n"
        << "BIOS mode executes the user-supplied 512 KiB PS1 BIOS.\n"
        << "Direct-EXE mode uses the development ISO/SYSTEM.CNF loader and\n"
        << "does not emulate the BIOS boot sequence. No game or BIOS is bundled.\n";
}

auto step_result_name(nemesis::mips::StepResult result) -> const char* {
    using nemesis::mips::StepResult;
    switch (result) {
    case StepResult::executed: return "executed";
    case StepResult::unsupported_instruction: return "unsupported_instruction";
    case StepResult::control_transfer_in_delay_slot: return "control_transfer_in_delay_slot";
    case StepResult::arithmetic_overflow: return "arithmetic_overflow";
    case StepResult::reserved_instruction: return "reserved_instruction";
    case StepResult::address_error: return "address_error";
    case StepResult::unmapped_memory: return "unmapped_memory";
    case StepResult::syscall_exception: return "syscall_exception";
    case StepResult::breakpoint_exception: return "breakpoint_exception";
    case StepResult::coprocessor_unusable: return "coprocessor_unusable";
    case StepResult::exception_taken: return "exception_taken";
    case StepResult::waiting: return "waiting";
    case StepResult::continuation_conflict: return "continuation_conflict";
    }
    return "unknown";
}

} // namespace

auto main(int argc, char** argv) -> int {
    std::filesystem::path disc_path;
    std::filesystem::path bios_path;
    bool direct_exe = false;
    bool track_was_specified = false;
    std::uint8_t data_track_number = 1U;
    std::uint64_t instruction_limit = 100000U;

    for (int i = 1; i < argc; ++i) {
        const std::string_view argument{argv[i]};
        if (argument == "--help" || argument == "-h") {
            print_usage();
            return 0;
        }
        if (argument == "--direct-exe") {
            direct_exe = true;
            continue;
        }
        if ((argument == "--disc" || argument == "--bios" ||
             argument == "--steps" || argument == "--track") && i + 1 < argc) {
            const std::string_view value{argv[++i]};
            if (argument == "--disc") disc_path = value;
            else if (argument == "--bios") bios_path = value;
            else if (argument == "--steps") {
                if (!parse_steps(value, instruction_limit)) {
                    std::cerr << "Invalid instruction limit: " << value << '\n';
                    return 2;
                }
            } else {
                std::uint64_t parsed_track = 0U;
                if (!parse_steps(value, parsed_track) || parsed_track > 99U) {
                    std::cerr << "Invalid data track number (expected 1..99): "
                              << value << '\n';
                    return 2;
                }
                data_track_number = static_cast<std::uint8_t>(parsed_track);
                track_was_specified = true;
            }
            continue;
        }
        std::cerr << "Unknown or incomplete argument: " << argument << '\n';
        print_usage();
        return 2;
    }

    if (disc_path.empty() || (direct_exe != bios_path.empty()) ||
        (track_was_specified && !direct_exe)) {
        print_usage();
        return 2;
    }

    nemesis::mips::PsxBootMachine machine;
    if (machine.insert_disc(disc_path) !=
        nemesis::mips::PsxBootMachineMediaError::none) {
        std::cerr << "Could not open CUE disc image: " << disc_path << '\n';
        return 1;
    }

    if (direct_exe) {
        std::vector<std::uint8_t> directory_scratch(4096U);
        std::vector<std::uint8_t> system_cnf_scratch(64U * 1024U);
        std::vector<std::byte> executable_buffer(guest_ram_size);
        const auto loaded = machine.load_disc_executable(
            data_track_number, directory_scratch, system_cnf_scratch,
            executable_buffer);
        if (!loaded) {
            std::cerr << "Direct PS-X EXE load failed (error="
                      << static_cast<unsigned>(loaded.error)
                      << ", ISO error=" << static_cast<unsigned>(loaded.iso_error)
                      << ")\n";
            return 1;
        }
        std::cout << "Loaded PS-X EXE payload: " << loaded.executable_size
                  << " bytes; entry PC=0x" << std::hex
                  << machine.cpu().pc() << std::dec << '\n';
    } else {
        std::vector<std::byte> bios;
        if (!read_file(bios_path, bios) || bios.size() != bios_size) {
            std::cerr << "BIOS must be a readable 512 KiB file: "
                      << bios_path << '\n';
            return 1;
        }
        if (!machine.load_bios_rom(bios) ||
            machine.reset_for_bios_boot() !=
                nemesis::mips::PsxBootMachineMediaError::none) {
            std::cerr << "Could not initialize BIOS boot state.\n";
            return 1;
        }
        std::cout << "BIOS entry PC=0x" << std::hex
                  << machine.cpu().pc() << std::dec << '\n';
    }

    std::uint64_t executed = 0U;
    for (; executed < instruction_limit; ++executed) {
        const auto result = machine.step();
        if (result == nemesis::mips::StepResult::executed ||
            result == nemesis::mips::StepResult::waiting ||
            result == nemesis::mips::StepResult::exception_taken)
            continue;
        std::cerr << "Execution stopped at instruction " << executed
                  << " (result=" << step_result_name(result)
                  << ", PC=0x" << std::hex << machine.cpu().pc()
                  << std::dec << ")\n";
        return 1;
    }

    std::cout << "Instruction budget reached: " << executed
              << "; PC=0x" << std::hex << machine.cpu().pc()
              << std::dec << '\n';
    return 0;
}
