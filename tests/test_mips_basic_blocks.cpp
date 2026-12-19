#include <nemesis/mips/basic_block.hpp>

#include <array>
#include <cstdint>

auto test_mips_basic_blocks() -> bool {
    using nemesis::mips::EdgeKind;
    using nemesis::mips::build_control_flow_graph;

    constexpr std::array<std::uint32_t, 6> program{
        0x24080001U, // addiu $t0, $zero, 1
        0x15000002U, // bne $t0, $zero, +2
        0x00000000U, // delay slot
        0x24090002U, // fallthrough block
        0x08000000U, // j 0x80000000
        0x00000000U  // delay slot
    };

    const auto graph = build_control_flow_graph(program, 0x80000000U);
    if (graph.blocks.size() != 3U || graph.truncated_delay_slot ||
        graph.branch_targets_delay_slot) return false;

    if (graph.blocks[0].start_pc != 0x80000000U ||
        graph.blocks[0].instruction_count != 3U ||
        graph.blocks[1].start_pc != 0x8000000CU ||
        graph.blocks[1].instruction_count != 1U ||
        graph.blocks[2].start_pc != 0x80000010U ||
        graph.blocks[2].instruction_count != 2U) return false;

    bool branch_taken = false;
    bool branch_fallthrough = false;
    bool direct_jump = false;
    for (const auto& edge : graph.edges) {
        if (edge.source_block == 0U && edge.kind == EdgeKind::branch_taken &&
            edge.target_pc == 0x80000010U && edge.target_block == 2U) {
            branch_taken = true;
        }
        if (edge.source_block == 0U && edge.kind == EdgeKind::fallthrough &&
            edge.target_pc == 0x8000000CU && edge.target_block == 1U) {
            branch_fallthrough = true;
        }
        if (edge.source_block == 2U && edge.kind == EdgeKind::direct_jump &&
            edge.target_pc == 0x80000000U && edge.target_block == 0U) {
            direct_jump = true;
        }
    }

    const auto truncated = build_control_flow_graph(
        std::array<std::uint32_t, 1>{0x08000000U}, 0x80000000U);
    if (!truncated.truncated_delay_slot) return false;

    const auto indirect = build_control_flow_graph(
        std::array<std::uint32_t, 2>{0x0120F809U, 0x00000000U},
        0x80000020U);
    bool indirect_call = false;
    bool call_return = false;
    for (const auto& edge : indirect.edges) {
        if (edge.kind == EdgeKind::indirect_call &&
            edge.target_block == nemesis::mips::no_block_index) {
            indirect_call = true;
        }
        if (edge.kind == EdgeKind::call_return &&
            edge.target_pc == 0x80000028U) {
            call_return = true;
        }
    }

    const auto misaligned = build_control_flow_graph(program, 0x80000002U);
    if (!misaligned.blocks.empty()) return false;

    return branch_taken && branch_fallthrough && direct_jump &&
           indirect_call && call_return;
}
