#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include <nemesis/mips/control_flow.hpp>

namespace nemesis::mips {

inline constexpr std::size_t no_block_index = std::numeric_limits<std::size_t>::max();

struct BasicBlock final {
    std::uint32_t start_pc{};
    std::size_t first_instruction{};
    std::size_t instruction_count{};
};

enum class EdgeKind : std::uint8_t {
    fallthrough,
    branch_taken,
    direct_jump,
    direct_call,
    call_return,
    indirect_jump,
    indirect_call
};

struct ControlFlowEdge final {
    std::size_t source_block{};
    EdgeKind kind{EdgeKind::fallthrough};
    std::uint32_t target_pc{};
    std::size_t target_block{no_block_index};
};

struct ControlFlowGraph final {
    std::vector<BasicBlock> blocks{};
    std::vector<ControlFlowEdge> edges{};
    bool truncated_delay_slot{};
    bool branch_targets_delay_slot{};
};

[[nodiscard]] inline auto build_control_flow_graph(
    std::span<const std::uint32_t> words,
    std::uint32_t start_pc) -> ControlFlowGraph {
    ControlFlowGraph graph{};
    if (words.empty() || (start_pc & 3U) != 0U) {
        return graph;
    }

    const auto byte_count = static_cast<std::uint64_t>(words.size()) * 4U;
    const auto end_address = static_cast<std::uint64_t>(start_pc) + byte_count;
    if (end_address > 0x100000000ULL) {
        return graph;
    }
    std::vector<bool> leaders(words.size(), false);
    leaders[0] = true;

    for (std::size_t index = 0; index < words.size(); ++index) {
        const auto pc = start_pc + static_cast<std::uint32_t>(index * 4U);
        const auto flow = analyze_control_flow(pc, decode(words[index]));
        if (!flow.is_control_transfer()) {
            continue;
        }

        const auto after_delay_slot = index + 2U;
        if (after_delay_slot < words.size()) {
            leaders[after_delay_slot] = true;
        }

        if (flow.has_static_target) {
            const auto target = static_cast<std::uint64_t>(flow.static_target);
            if (target >= start_pc && target < end_address &&
                ((target - start_pc) & 3U) == 0U) {
                const auto target_index = static_cast<std::size_t>((target - start_pc) / 4U);
                leaders[target_index] = true;
                if (target_index == index + 1U) {
                    graph.branch_targets_delay_slot = true;
                }
            }
        }
    }

    for (std::size_t index = 0; index < words.size(); ++index) {
        if (!leaders[index]) {
            continue;
        }
        auto end = index + 1U;
        while (end < words.size() && !leaders[end]) {
            ++end;
        }
        graph.blocks.push_back(BasicBlock{
            start_pc + static_cast<std::uint32_t>(index * 4U),
            index,
            end - index
        });
    }

    const auto find_block = [&graph](std::uint32_t address) noexcept -> std::size_t {
        for (std::size_t i = 0; i < graph.blocks.size(); ++i) {
            if (graph.blocks[i].start_pc == address) {
                return i;
            }
        }
        return no_block_index;
    };

    const auto append_edge = [&graph, &find_block](
        std::size_t source,
        EdgeKind kind,
        std::uint32_t target) {
        graph.edges.push_back(ControlFlowEdge{source, kind, target, find_block(target)});
    };

    for (std::size_t block_index = 0; block_index < graph.blocks.size(); ++block_index) {
        const auto& block = graph.blocks[block_index];
        const auto block_end = block.first_instruction + block.instruction_count;
        const auto last_index = block_end - 1U;
        const auto last_pc = start_pc + static_cast<std::uint32_t>(last_index * 4U);
        const auto last_flow = analyze_control_flow(last_pc, decode(words[last_index]));

        if (last_flow.is_control_transfer()) {
            graph.truncated_delay_slot = true;
            continue;
        }

        if (block.instruction_count >= 2U) {
            const auto control_index = last_index - 1U;
            const auto control_pc = start_pc + static_cast<std::uint32_t>(control_index * 4U);
            const auto flow = analyze_control_flow(control_pc, decode(words[control_index]));
            if (flow.is_control_transfer()) {
                const auto continuation = control_pc + 8U;
                switch (flow.kind) {
                case TransferKind::conditional_branch:
                    append_edge(block_index, EdgeKind::branch_taken, flow.static_target);
                    append_edge(block_index, EdgeKind::fallthrough, continuation);
                    break;
                case TransferKind::direct_jump:
                    append_edge(block_index, EdgeKind::direct_jump, flow.static_target);
                    break;
                case TransferKind::direct_call:
                    append_edge(block_index, EdgeKind::direct_call, flow.static_target);
                    append_edge(block_index, EdgeKind::call_return, continuation);
                    break;
                case TransferKind::indirect_jump:
                    graph.edges.push_back(ControlFlowEdge{
                        block_index, EdgeKind::indirect_jump, 0U, no_block_index
                    });
                    break;
                case TransferKind::indirect_call:
                    graph.edges.push_back(ControlFlowEdge{
                        block_index, EdgeKind::indirect_call, 0U, no_block_index
                    });
                    append_edge(block_index, EdgeKind::call_return, continuation);
                    break;
                case TransferKind::none:
                    break;
                }
                continue;
            }
        }

        if (block_end < words.size()) {
            const auto continuation = start_pc + static_cast<std::uint32_t>(block_end * 4U);
            append_edge(block_index, EdgeKind::fallthrough, continuation);
        }
    }

    return graph;
}

} // namespace nemesis::mips
