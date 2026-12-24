#include <nemesis/mips/psx_exe_loader.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

auto write_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value)
    -> void {
    for (std::uint32_t i = 0; i < 4U; ++i) {
        bytes[offset + i] = static_cast<std::byte>(value >> (i * 8U));
    }
}

auto make_executable() -> std::vector<std::byte> {
    std::vector<std::byte> file(nemesis::psx_exe_header_size + 8U);
    constexpr char magic[] = "PS-X EXE";
    for (std::size_t i = 0; i < sizeof(magic) - 1U; ++i) {
        file[i] = static_cast<std::byte>(magic[i]);
    }
    write_u32(file, 0x10U, 0x80010000U);
    write_u32(file, 0x14U, 0x12345678U);
    write_u32(file, 0x18U, 0x80010000U);
    write_u32(file, 0x1CU, 8U);
    write_u32(file, 0x28U, 0x80010008U);
    write_u32(file, 0x2CU, 4U);
    write_u32(file, 0x30U, 0x801F0000U);
    write_u32(file, 0x34U, 0x00001000U);
    write_u32(file, nemesis::psx_exe_header_size, 0x2408002AU);
    write_u32(file, nemesis::psx_exe_header_size + 4U, 0x25090001U);
    return file;
}

} // namespace

auto test_psx_exe_loader() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::GuestMemory;
    using nemesis::mips::PsxExeLoadError;
    using nemesis::mips::StepResult;
    using nemesis::mips::load_psx_exe;
    using nemesis::mips::step_instruction;

    auto file = make_executable();

    // Parser boundary cases must fail before exposing a partial executable
    // view or changing any CPU/memory state in the loader.
    const std::vector<std::byte> short_header(
        nemesis::psx_exe_header_size - 1U);
    const auto short_result = nemesis::parse_psx_exe(short_header);
    if (short_result.error != nemesis::PsxExeError::file_too_small)
        return false;

    auto short_payload = file;
    write_u32(short_payload, 0x1CU, 9U);
    const auto short_payload_result = nemesis::parse_psx_exe(short_payload);
    if (short_payload_result.error != nemesis::PsxExeError::payload_too_small)
        return false;

    auto wrapping_load = file;
    write_u32(wrapping_load, 0x18U, 0xFFFFFFFCU);
    const auto wrapping_result = nemesis::parse_psx_exe(wrapping_load);
    if (wrapping_result.error != nemesis::PsxExeError::load_range_overflow)
        return false;

    GuestMemory memory;
    CpuState state{};
    state.write_gpr(10U, 0xDEADBEEFU);
    state.write_cop0(12U, 0xFFFFFFFFU);

    if (memory.write32(0x80010008U, 0xFFFFFFFFU) !=
        nemesis::mips::MemoryAccess::success) return false;

    const auto loaded = load_psx_exe(file, state, memory);
    if (!loaded || state.pc() != 0x80010000U ||
        state.next_pc() != 0x80010004U ||
        state.read_gpr(28U) != 0x12345678U ||
        state.read_gpr(29U) != 0x801F1000U || state.read_gpr(30U) != 0x801F1000U ||
        state.read_gpr(10U) != 0U || state.read_cop0(12U) != 0U) return false;

    std::uint32_t word = 0U;
    if (memory.read32(0x80010008U, word) != nemesis::mips::MemoryAccess::success ||
        word != 0U) return false;

    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 42U || state.pc() != 0x80010004U) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(9U) != 43U || state.pc() != 0x80010008U) return false;

    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    state.set_pc(0x80010009U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        state.read_cop0(14U) != 0x80010009U) return false;

    state.set_pc(0xBFC00000U);
    state.set_next_pc(0xBFC00004U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        state.read_cop0(14U) != 0xBFC00000U) return false;

    state.set_pc(old_pc);
    state.set_next_pc(old_next_pc);
    auto invalid_magic = file;
    invalid_magic[0] = std::byte{0};
    const auto invalid = load_psx_exe(invalid_magic, state, memory);
    if (invalid.error != PsxExeLoadError::invalid_executable ||
        invalid.parse_error != nemesis::PsxExeError::invalid_magic) return false;

    auto unmapped = file;
    write_u32(unmapped, 0x18U, 0xBFC00000U);
    const auto unmapped_result = load_psx_exe(unmapped, state, memory);
    if (unmapped_result.error != PsxExeLoadError::memory_unmapped) return false;

    auto bad_stack = file;
    write_u32(bad_stack, 0x30U, 0xFFFFFFFCU);
    write_u32(bad_stack, 0x34U, 8U);
    const auto stack_result = load_psx_exe(bad_stack, state, memory);
    if (stack_result.error != PsxExeLoadError::stack_overflow) return false;

    // A zero stack base means the caller's SP/FP are retained.
    auto no_stack = file;
    write_u32(no_stack, 0x30U, 0U);
    write_u32(no_stack, 0x34U, 0U);
    state.write_gpr(29U, 0x801EE000U);
    state.write_gpr(30U, 0x801ED000U);
    const auto no_stack_result = load_psx_exe(no_stack, state, memory);
    if (!no_stack_result || state.read_gpr(29U) != 0x801EE000U ||
        state.read_gpr(30U) != 0x801ED000U) return false;

    auto bad_entry = file;
    write_u32(bad_entry, 0x10U, 0x80010002U);
    const auto entry_result = load_psx_exe(bad_entry, state, memory);
    if (entry_result.error != PsxExeLoadError::invalid_entry_point) return false;

    // Full-machine handoff: the same PS-X EXE fixture must load into the
    // RAM owned by PsxBus and execute through the timed CPU/bus path.
    nemesis::mips::PsxBus bus{};
    CpuState bus_state{};
    // Prove the bus-backed overload clears pre-existing BSS bytes rather
    // than merely observing freshly zero-initialized RAM.
    if (bus.write32(0x80010008U, 0xFFFFFFFFU) !=
        nemesis::mips::MemoryAccess::success)
        return false;
    const auto bus_loaded = load_psx_exe(file, bus_state, bus);
    if (!bus_loaded || bus_state.pc() != 0x80010000U ||
        bus_state.next_pc() != 0x80010004U ||
        bus_state.read_gpr(28U) != 0x12345678U ||
        bus_state.read_gpr(29U) != 0x801F1000U ||
        step_instruction(bus_state, bus) != StepResult::executed ||
        bus_state.read_gpr(8U) != 42U ||
        step_instruction(bus_state, bus) != StepResult::executed ||
        bus_state.read_gpr(9U) != 43U ||
        bus_state.cpu_shared_clock_scheduler().ledger().total_cycles == 0U)
        return false;
    std::uint32_t bus_bss = 0xFFFFFFFFU;
    if (bus.read32(0x80010008U, bus_bss) !=
            nemesis::mips::MemoryAccess::success || bus_bss != 0U)
        return false;

    return true;
}
