#include <nemesis/mips/control_flow.hpp>

#include <cstdint>

auto test_mips_control_flow() -> bool {
    using nemesis::mips::Operation;
    using nemesis::mips::TransferKind;
    using nemesis::mips::analyze_control_flow;
    using nemesis::mips::decode;

    constexpr std::uint32_t pc = 0x80010000U;

    const auto branch = analyze_control_flow(pc, decode(0x1500FFFDU));
    if (branch.kind != TransferKind::conditional_branch ||
        !branch.has_delay_slot || !branch.has_static_target ||
        branch.static_target != 0x8000FFF8U ||
        branch.fallthrough != 0x80010004U) return false;

    const auto jump = analyze_control_flow(pc, decode(0x08001234U));
    if (jump.kind != TransferKind::direct_jump ||
        jump.static_target != 0x800048D0U || !jump.has_delay_slot) return false;

    const auto call = analyze_control_flow(pc, decode(0x0C001234U));
    if (call.kind != TransferKind::direct_call ||
        call.static_target != 0x800048D0U) return false;

    const auto jr = analyze_control_flow(pc, decode(0x03E00008U));
    if (jr.kind != TransferKind::indirect_jump ||
        !jr.has_delay_slot || jr.has_static_target) return false;

    const auto jalr = analyze_control_flow(pc, decode(0x0120F809U));
    if (jalr.kind != TransferKind::indirect_call ||
        !jalr.has_delay_slot || jalr.has_static_target) return false;

    const auto ordinary = analyze_control_flow(pc, decode(0x012A4021U));
    if (ordinary.kind != TransferKind::none ||
        ordinary.has_delay_slot || ordinary.is_control_transfer()) return false;

    return decode(0x1500FFFDU).operation == Operation::bne;
}
