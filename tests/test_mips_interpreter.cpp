#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/instruction_cache.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>

auto test_mips_interpreter() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::GuestMemory;
    using nemesis::mips::PsxBus;
    using nemesis::mips::StepResult;
    using nemesis::mips::decode;
    using nemesis::mips::execute_instruction;

    const auto require = [](bool condition, const char* stage) {
        if (!condition) {
            std::cerr << "[FAIL] MIPS interpreter: " << stage << std::endl;
        }
        return condition;
    };

    {
        // COP2 register moves use the architectural GTE banks and preserve
        // the R3000A delayed-load behavior of MFC2/CFC2.
        static CpuState cpu{};
        cpu = CpuState{};
        const auto mfc2 = decode(0x48082800U);
        const auto cfc2 = decode(0x48482800U);
        const auto mtc2 = decode(0x48882800U);
        const auto ctc2 = decode(0x48C82800U);
        cpu.write_cop0(12U, 1U << 30U); // Status.CU2 enables the GTE.
        cpu.write_gte_data(5U, 0x12345678U);
        cpu.write_gte_control(5U, 0x89ABCDEFU);
        if (!require(execute_instruction(cpu, mfc2) == StepResult::executed &&
                cpu.has_pending_load() && cpu.read_gpr(8U) == 0U,
                "MFC2 schedules a delayed GPR load"))
            return false;
        if (!require(execute_instruction(cpu, decode(0x24090001U)) ==
                StepResult::executed && cpu.read_gpr(8U) == 0x12345678U,
                "MFC2 delayed load retires at the next instruction"))
            return false;
        if (!require(execute_instruction(cpu, cfc2) == StepResult::executed &&
                cpu.has_pending_load(),
                "CFC2 schedules a delayed GPR load"))
            return false;
        if (!require(execute_instruction(cpu, decode(0x24090001U)) ==
                StepResult::executed && cpu.read_gpr(8U) == 0x89ABCDEFU,
                "CFC2 delayed load retires at the next instruction"))
            return false;
        cpu.write_gpr(9U, 0x0BADF00DU);
        const auto mtc2_instruction = decode(0x48892800U);
        const auto ctc2_instruction = decode(0x48C92800U);
        if (!require(execute_instruction(cpu, mtc2_instruction) ==
                StepResult::executed && cpu.read_gte_data(5U) == 0x0BADF00DU,
                "MTC2 writes the selected GTE data register"))
            return false;
        if (!require(execute_instruction(cpu, ctc2_instruction) ==
                StepResult::executed && cpu.read_gte_control(5U) == 0x0BADF00DU,
                "CTC2 writes the selected GTE control register"))
            return false;
    }

    {
        // NCLIP computes the signed screen-space triangle area into MAC0.
        static CpuState gte_cpu{};
        gte_cpu = CpuState{};
        gte_cpu.write_cop0(12U, 1U << 30U);
        gte_cpu.write_gte_data(12U, 0U);             // SXY0 = (0, 0)
        gte_cpu.write_gte_data(13U, 10U);            // SXY1 = (10, 0)
        gte_cpu.write_gte_data(14U, 10U << 16U);      // SXY2 = (0, 10)
        if (!require(execute_instruction(gte_cpu, decode(0x4A000006U)) ==
                StepResult::executed &&
                gte_cpu.read_gte_data(24U) == 100U,
                "NCLIP writes triangle area to MAC0"))
            return false;

        // SQR squares each signed IR component. SF selects the 12-bit
        // fixed-point shift and LM selects non-negative IR saturation.
        static CpuState square_cpu{};
        square_cpu = CpuState{};
        square_cpu.write_cop0(12U, 1U << 30U);
        square_cpu.write_gte_data(9U, 0xFFFFU);
        square_cpu.write_gte_data(10U, 12U);
        square_cpu.write_gte_data(11U, 0x8000U);
        if (!require(execute_instruction(square_cpu, decode(0x4A080028U)) ==
                StepResult::executed &&
                square_cpu.read_gte_data(25U) == 1U &&
                square_cpu.read_gte_data(26U) == 144U &&
                square_cpu.read_gte_data(27U) == 0x40000000U &&
                square_cpu.read_gte_data(9U) == 0U &&
                square_cpu.read_gte_data(10U) == 0U &&
                square_cpu.read_gte_data(11U) == 32767U &&
                square_cpu.read_gte_control(31U) == ((1U << 31U) |
                    (1U << 22U)),
                "SQR applies SF scaling, IR saturation and FLAG bits"))
            return false;

        // GPF multiplies signed IR1-IR3 by unsigned IR0.
        static CpuState gpf_cpu{};
        gpf_cpu = CpuState{};
        gpf_cpu.write_cop0(12U, 1U << 30U);
        gpf_cpu.write_gte_data(8U, 2U); // IR0 = 2
        gpf_cpu.write_gte_data(9U, 3U);
        gpf_cpu.write_gte_data(10U, 0xFFFCU); // IR2 = -4
        gpf_cpu.write_gte_data(11U, 5U);
        if (!require(execute_instruction(gpf_cpu, decode(0x4A00003DU)) ==
                StepResult::executed &&
                gpf_cpu.read_gte_data(25U) == 6U &&
                gpf_cpu.read_gte_data(26U) == 0xFFFFFFF8U &&
                gpf_cpu.read_gte_data(27U) == 10U &&
                gpf_cpu.read_gte_data(9U) == 6U &&
                gpf_cpu.read_gte_data(10U) == 0xFFF8U &&
                gpf_cpu.read_gte_data(11U) == 10U &&
                gpf_cpu.read_gte_control(31U) == ((1U << 31U) | (1U << 20U)),
                "GPF multiplies signed IR vector by unsigned IR0"))
            return false;

        // GPF also converts the scaled MAC values into RGB components,
        // saturates them to 8 bits, and pushes one entry into the color FIFO.
        static CpuState gpf_fifo_cpu{};
        gpf_fifo_cpu = CpuState{};
        gpf_fifo_cpu.write_cop0(12U, 1U << 30U);
        gpf_fifo_cpu.write_gte_data(8U, 0x1000U); // IR0 = 1.0
        gpf_fifo_cpu.write_gte_data(9U, 1U);
        gpf_fifo_cpu.write_gte_data(10U, 0xFFFFU);
        gpf_fifo_cpu.write_gte_data(11U, 1U);
        gpf_fifo_cpu.write_gte_data(6U, 0xAB112233U); // RGBC.CODE = 0xAB
        gpf_fifo_cpu.write_gte_data(20U, 0x11111111U);
        gpf_fifo_cpu.write_gte_data(21U, 0x22222222U);
        gpf_fifo_cpu.write_gte_data(22U, 0x33333333U);
        if (!require(execute_instruction(gpf_fifo_cpu, decode(0x4A00003DU)) ==
                StepResult::executed &&
                gpf_fifo_cpu.read_gte_data(25U) == 0x00001000U &&
                gpf_fifo_cpu.read_gte_data(26U) == 0xFFFFF000U &&
                gpf_fifo_cpu.read_gte_data(27U) == 0x00001000U &&
                gpf_fifo_cpu.read_gte_data(20U) == 0x22222222U &&
                gpf_fifo_cpu.read_gte_data(21U) == 0x33333333U &&
                gpf_fifo_cpu.read_gte_data(22U) == 0xABFF00FFU &&
                gpf_fifo_cpu.read_gte_control(31U) ==
                    ((1U << 31U) | (1U << 21U) | (1U << 20U) | (1U << 19U)),
                "GPF saturates RGB and advances the color FIFO"))
            return false;

        // GPL accumulates IR*IR0 onto the previous MAC values. SF
        // selects whether the prior MAC is restored to the 12-bit fixed
        // point domain before accumulation.
        static CpuState gpl_cpu{};
        gpl_cpu = CpuState{};
        gpl_cpu.write_cop0(12U, 1U << 30U);
        gpl_cpu.write_gte_data(8U, 2U);
        gpl_cpu.write_gte_data(9U, 3U);
        gpl_cpu.write_gte_data(10U, 0xFFFCU);
        gpl_cpu.write_gte_data(11U, 5U);
        gpl_cpu.write_gte_data(25U, 10U);
        gpl_cpu.write_gte_data(26U, 0xFFFFFFECU);
        gpl_cpu.write_gte_data(27U, 30U);
        gpl_cpu.write_gte_data(6U, 0xAA112233U);
        gpl_cpu.write_gte_data(20U, 0x11111111U);
        gpl_cpu.write_gte_data(21U, 0x22222222U);
        gpl_cpu.write_gte_data(22U, 0x33333333U);
        if (!require(execute_instruction(gpl_cpu, decode(0x4A00003EU)) ==
                StepResult::executed &&
                gpl_cpu.read_gte_data(25U) == 16U &&
                gpl_cpu.read_gte_data(26U) == 0xFFFFFFE4U &&
                gpl_cpu.read_gte_data(27U) == 40U &&
                gpl_cpu.read_gte_data(9U) == 16U &&
                gpl_cpu.read_gte_data(10U) == 0xFFE4U &&
                gpl_cpu.read_gte_data(11U) == 40U &&
                gpl_cpu.read_gte_data(20U) == 0x22222222U &&
                gpl_cpu.read_gte_data(21U) == 0x33333333U &&
                gpl_cpu.read_gte_data(22U) == 0xAA020001U &&
                gpl_cpu.read_gte_control(31U) == ((1U << 31U) | (1U << 20U)),
                "GPL accumulates MAC, saturates RGB and advances the color FIFO"))
            return false;

        static CpuState gpl_scaled_cpu{};

        gpl_scaled_cpu = CpuState{};
        gpl_scaled_cpu.write_cop0(12U, 1U << 30U);
        gpl_scaled_cpu.write_gte_data(8U, 2U);
        gpl_scaled_cpu.write_gte_data(9U, 3U);
        gpl_scaled_cpu.write_gte_data(10U, 0xFFFCU);
        gpl_scaled_cpu.write_gte_data(11U, 5U);
        gpl_scaled_cpu.write_gte_data(25U, 1U);
        gpl_scaled_cpu.write_gte_data(26U, 0xFFFFFFFEU);
        gpl_scaled_cpu.write_gte_data(27U, 3U);
        if (!require(execute_instruction(gpl_scaled_cpu, decode(0x4A08003EU)) ==
                StepResult::executed &&
                gpl_scaled_cpu.read_gte_data(25U) == 4102U &&
                gpl_scaled_cpu.read_gte_data(26U) == 0xFFFFDFF8U &&
                gpl_scaled_cpu.read_gte_data(27U) == 12298U &&
                gpl_scaled_cpu.read_gte_data(9U) == 1U &&
                gpl_scaled_cpu.read_gte_data(10U) == 0xFFFDU &&
                gpl_scaled_cpu.read_gte_data(11U) == 3U &&
                gpl_scaled_cpu.read_gte_control(31U) == ((1U << 31U) | (1U << 20U)),
                "GPL applies SF scaling to prior MAC and IR output"))
            return false;

        // GPL's 44-bit accumulator overflow must set the positive MAC1
        // overflow flag before the shifted result is clamped into IR1.
        static CpuState gpl_overflow_cpu{};
        gpl_overflow_cpu = CpuState{};
        gpl_overflow_cpu.write_cop0(12U, 1U << 30U);
        gpl_overflow_cpu.write_gte_data(8U, 0x1000U);
        gpl_overflow_cpu.write_gte_data(9U, 1U);
        gpl_overflow_cpu.write_gte_data(10U, 0U);
        gpl_overflow_cpu.write_gte_data(11U, 0U);
        gpl_overflow_cpu.write_gte_data(25U, 0x7FFFFFFFU);
        if (!require(execute_instruction(gpl_overflow_cpu, decode(0x4A08003EU)) ==
                StepResult::executed &&
                gpl_overflow_cpu.read_gte_data(25U) == 0U &&
                gpl_overflow_cpu.read_gte_data(9U) == 32767U &&
                gpl_overflow_cpu.read_gte_control(31U) ==
                    ((1U << 31U) | (1U << 30U) | (1U << 24U) | (1U << 21U)),
                "GPL reports 44-bit MAC1 overflow and IR/RGB saturation"))
            return false;

        // MVMVA with the rotation identity matrix, V0 and TR applies
        // translation in 12-bit fixed-point space before SF scaling.
        static CpuState mvmva_cpu{};
        mvmva_cpu = CpuState{};
        mvmva_cpu.write_cop0(12U, 1U << 30U);
        mvmva_cpu.write_gte_data(0U, 0x00030002U); // V0 = (2,3,4)
        mvmva_cpu.write_gte_data(1U, 4U);
        mvmva_cpu.write_gte_data(20U, 0x11223344U);
        mvmva_cpu.write_gte_data(21U, 0x55667788U);
        mvmva_cpu.write_gte_data(22U, 0x99AABBCCU);
        mvmva_cpu.write_gte_control(0U, 0x00001000U); // RT11=1, RT12=0
        mvmva_cpu.write_gte_control(1U, 0U);
        mvmva_cpu.write_gte_control(2U, 0x00001000U); // RT22=1, RT23=0
        mvmva_cpu.write_gte_control(3U, 0U);
        mvmva_cpu.write_gte_control(4U, 0x00001000U); // RT33=1
        mvmva_cpu.write_gte_control(5U, 10U);
        mvmva_cpu.write_gte_control(6U, 20U);
        mvmva_cpu.write_gte_control(7U, 30U);
        if (!require(execute_instruction(mvmva_cpu, decode(0x4A080012U)) ==
                StepResult::executed &&
                mvmva_cpu.read_gte_data(25U) == 0x0000C000U &&
                mvmva_cpu.read_gte_data(26U) == 0x00017000U &&
                mvmva_cpu.read_gte_data(27U) == 0x00022000U &&
                mvmva_cpu.read_gte_data(9U) == 12U &&
                mvmva_cpu.read_gte_data(10U) == 23U &&
                mvmva_cpu.read_gte_data(11U) == 34U &&
                mvmva_cpu.read_gte_data(20U) == 0x11223344U &&
                mvmva_cpu.read_gte_data(21U) == 0x55667788U &&
                mvmva_cpu.read_gte_data(22U) == 0x99AABBCCU &&
                mvmva_cpu.read_gte_control(31U) == 0U,
                "MVMVA transforms V0 with rotation matrix and translation"))
            return false;

        // The fourth MVMVA vector selector reads IR1/IR2/IR3 as
        // three independent sign-extended registers, not packed VXY data.
        static CpuState mvmva_ir_cpu{};
        mvmva_ir_cpu = CpuState{};
        mvmva_ir_cpu.write_cop0(12U, 1U << 30U);
        mvmva_ir_cpu.write_gte_data(9U, 5U);
        mvmva_ir_cpu.write_gte_data(10U, 0xFFFFFFFAU);
        mvmva_ir_cpu.write_gte_data(11U, 7U);
        mvmva_ir_cpu.write_gte_control(0U, 0x00001000U);
        mvmva_ir_cpu.write_gte_control(2U, 0x00001000U);
        mvmva_ir_cpu.write_gte_control(4U, 0x00001000U);
        if (!require(execute_instruction(mvmva_ir_cpu, decode(0x4A09E012U)) ==
                StepResult::executed &&
                mvmva_ir_cpu.read_gte_data(25U) == 0x00005000U &&
                mvmva_ir_cpu.read_gte_data(26U) == 0xFFFFA000U &&
                mvmva_ir_cpu.read_gte_data(27U) == 0x00007000U &&
                mvmva_ir_cpu.read_gte_data(9U) == 5U &&
                mvmva_ir_cpu.read_gte_data(10U) == 0xFFFAU &&
                mvmva_ir_cpu.read_gte_data(11U) == 7U,
                "MVMVA selects the separate IR vector registers"))
            return false;

        // Matrix selector 1 uses the light matrix and translation
        // selector 1 uses the BK vector. This checks that the packed matrix
        // register layout and background-color translation are independent
        // of the rotation/TR path above.
        static CpuState mvmva_light_cpu{};
        mvmva_light_cpu = CpuState{};
        mvmva_light_cpu.write_cop0(12U, 1U << 30U);
        mvmva_light_cpu.write_gte_data(0U, 0x00030002U); // V0 = (2,3,4)
        mvmva_light_cpu.write_gte_data(1U, 4U);
        mvmva_light_cpu.write_gte_control(8U, 0x00002000U); // L11=2
        mvmva_light_cpu.write_gte_control(10U, 0x00003000U); // L22=3
        mvmva_light_cpu.write_gte_control(12U, 0x00004000U); // L33=4
        mvmva_light_cpu.write_gte_control(13U, 10U); // BK1
        mvmva_light_cpu.write_gte_control(14U, 20U); // BK2
        mvmva_light_cpu.write_gte_control(15U, 30U); // BK3
        if (!require(execute_instruction(
                mvmva_light_cpu, decode(0x4A0A2012U)) == StepResult::executed &&
                mvmva_light_cpu.read_gte_data(25U) == 0x0000E000U &&
                mvmva_light_cpu.read_gte_data(26U) == 0x0001D000U &&
                mvmva_light_cpu.read_gte_data(27U) == 0x0002E000U &&
                mvmva_light_cpu.read_gte_data(9U) == 14U &&
                mvmva_light_cpu.read_gte_data(10U) == 29U &&
                mvmva_light_cpu.read_gte_data(11U) == 46U &&
                mvmva_light_cpu.read_gte_control(31U) == 0U,
                "MVMVA selects light matrix with BK translation"))
            return false;

        // Matrix selector 3 exercises the documented MVMVA garbage
        // matrix assembled from RGBC red, IR0, RT13 and RT22.
        static CpuState mvmva_garbage_cpu{};
        mvmva_garbage_cpu = CpuState{};
        mvmva_garbage_cpu.write_cop0(12U, 1U << 30U);
        mvmva_garbage_cpu.write_gte_data(0U, 0x00030002U); // V0 = (2,3,4)
        mvmva_garbage_cpu.write_gte_data(1U, 4U);
        mvmva_garbage_cpu.write_gte_data(6U, 2U); // RGBC red
        mvmva_garbage_cpu.write_gte_data(8U, 5U); // IR0
        mvmva_garbage_cpu.write_gte_control(1U, 6U); // RT13
        mvmva_garbage_cpu.write_gte_control(2U, 7U); // RT22
        if (!require(execute_instruction(
                mvmva_garbage_cpu, decode(0x4A066012U)) == StepResult::executed &&
                mvmva_garbage_cpu.read_gte_data(25U) == 52U &&
                mvmva_garbage_cpu.read_gte_data(26U) == 54U &&
                mvmva_garbage_cpu.read_gte_data(27U) == 63U &&
                mvmva_garbage_cpu.read_gte_data(9U) == 52U &&
                mvmva_garbage_cpu.read_gte_data(10U) == 54U &&
                mvmva_garbage_cpu.read_gte_data(11U) == 63U &&
                mvmva_garbage_cpu.read_gte_control(31U) == 0U,
                "MVMVA selects the hardware garbage matrix"))
            return false;

        // FC mode evaluates translation + matrix column one only for
        // saturation flags (LM=0), then restarts MAC from columns two/three.
        static CpuState mvmva_fc_cpu{};
        mvmva_fc_cpu = CpuState{};
        mvmva_fc_cpu.write_cop0(12U, 1U << 30U);
        mvmva_fc_cpu.write_gte_data(0U, 0x00030002U); // V0 = (2,3,4)
        mvmva_fc_cpu.write_gte_data(1U, 4U);
        mvmva_fc_cpu.write_gte_control(0U, 0x00001000U);
        mvmva_fc_cpu.write_gte_control(2U, 0x00001000U);
        mvmva_fc_cpu.write_gte_control(4U, 0x00001000U);
        mvmva_fc_cpu.write_gte_control(21U, 0x00010000U);
        mvmva_fc_cpu.write_gte_control(22U, 0x00010000U);
        mvmva_fc_cpu.write_gte_control(23U, 0x00010000U);
        if (!require(execute_instruction(
                mvmva_fc_cpu, decode(0x4A084012U)) == StepResult::executed &&
                mvmva_fc_cpu.read_gte_data(25U) == 0U &&
                mvmva_fc_cpu.read_gte_data(26U) == 0x00003000U &&
                mvmva_fc_cpu.read_gte_data(27U) == 0x00004000U &&
                mvmva_fc_cpu.read_gte_data(9U) == 0U &&
                mvmva_fc_cpu.read_gte_data(10U) == 3U &&
                mvmva_fc_cpu.read_gte_data(11U) == 4U &&
                mvmva_fc_cpu.read_gte_control(31U) == 0x81C00000U,
                "MVMVA FC suppresses first-column output but preserves its IR saturation flags"))
            return false;

        // The discarded FC intermediate is always checked with LM=0,
        // even when the command requests LM=1. Use negative FC translation
        // values so the special path must preserve lower-limit saturation.
        static CpuState mvmva_fc_limit_cpu{};
        mvmva_fc_limit_cpu = CpuState{};
        mvmva_fc_limit_cpu.write_cop0(12U, 1U << 30U);
        mvmva_fc_limit_cpu.write_gte_data(0U, 0x00030002U);
        mvmva_fc_limit_cpu.write_gte_data(1U, 4U);
        mvmva_fc_limit_cpu.write_gte_control(0U, 0x00001000U);
        mvmva_fc_limit_cpu.write_gte_control(2U, 0x00001000U);
        mvmva_fc_limit_cpu.write_gte_control(4U, 0x00001000U);
        mvmva_fc_limit_cpu.write_gte_control(21U, 0xFFFF0000U);
        mvmva_fc_limit_cpu.write_gte_control(22U, 0xFFFF0000U);
        mvmva_fc_limit_cpu.write_gte_control(23U, 0xFFFF0000U);
        if (!require(execute_instruction(
                mvmva_fc_limit_cpu, decode(0x4A084412U)) == StepResult::executed &&
                mvmva_fc_limit_cpu.read_gte_data(25U) == 0U &&
                mvmva_fc_limit_cpu.read_gte_data(26U) == 0x00003000U &&
                mvmva_fc_limit_cpu.read_gte_data(27U) == 0x00004000U &&
                mvmva_fc_limit_cpu.read_gte_data(9U) == 0U &&
                mvmva_fc_limit_cpu.read_gte_data(10U) == 3U &&
                mvmva_fc_limit_cpu.read_gte_data(11U) == 4U &&
                mvmva_fc_limit_cpu.read_gte_control(31U) == 0x81C00000U,
                "MVMVA FC uses LM=0 for discarded negative intermediate saturation"))
            return false;

        // LM=1 clamps negative MVMVA results to zero while retaining the
        // signed MAC accumulators and reporting IR1/IR3 saturation.
        static CpuState mvmva_limit_cpu{};
        mvmva_limit_cpu = CpuState{};
        mvmva_limit_cpu.write_cop0(12U, 1U << 30U);
        mvmva_limit_cpu.write_gte_data(0U, 0x0003FFFEU); // V0 = (-2,3,-4)
        mvmva_limit_cpu.write_gte_data(1U, 0x0000FFFCU);
        mvmva_limit_cpu.write_gte_control(0U, 0x00001000U);
        mvmva_limit_cpu.write_gte_control(2U, 0x00001000U);
        mvmva_limit_cpu.write_gte_control(4U, 0x00001000U);
        if (!require(execute_instruction(
                mvmva_limit_cpu, decode(0x4A000412U)) == StepResult::executed &&
                mvmva_limit_cpu.read_gte_data(25U) == 0xFFFFE000U &&
                mvmva_limit_cpu.read_gte_data(26U) == 0x00003000U &&
                mvmva_limit_cpu.read_gte_data(27U) == 0xFFFFC000U &&
                mvmva_limit_cpu.read_gte_data(9U) == 0U &&
                mvmva_limit_cpu.read_gte_data(10U) == 0x3000U &&
                mvmva_limit_cpu.read_gte_data(11U) == 0U &&
                mvmva_limit_cpu.read_gte_control(31U) == 0x81400000U,
                "MVMVA applies LM lower saturation and FLAG bits"))
            return false;

        // A maximum positive translation plus a positive matrix product
        // crosses the signed 44-bit boundary, wraps the accumulator, and
        // therefore saturates IR1 at the negative limit.
        static CpuState mvmva_overflow_cpu{};
        mvmva_overflow_cpu = CpuState{};
        mvmva_overflow_cpu.write_cop0(12U, 1U << 30U);
        mvmva_overflow_cpu.write_gte_data(0U, 0x00007FFFU);
        mvmva_overflow_cpu.write_gte_control(0U, 0x00007FFFU);
        mvmva_overflow_cpu.write_gte_control(5U, 0x7FFFFFFFU);
        if (!require(execute_instruction(
                mvmva_overflow_cpu, decode(0x4A000012U)) == StepResult::executed &&
                mvmva_overflow_cpu.read_gte_data(25U) == 0x3FFEF001U &&
                mvmva_overflow_cpu.read_gte_data(9U) == 0x8000U &&
                mvmva_overflow_cpu.read_gte_control(31U) == 0xC1000000U,
                "MVMVA reports positive 44-bit accumulator overflow"))
            return false;

        // A later negative product wraps an already-overflowed positive
        // partial sum back to the original positive range. Hardware retains
        // both overflow flags and the signed 44-bit wrap result.
        static CpuState mvmva_cancel_overflow_cpu{};
        mvmva_cancel_overflow_cpu = CpuState{};
        mvmva_cancel_overflow_cpu.write_cop0(12U, 1U << 30U);
        mvmva_cancel_overflow_cpu.write_gte_data(0U, 0x7FFF7FFFU);
        mvmva_cancel_overflow_cpu.write_gte_control(0U, 0x80017FFFU);
        mvmva_cancel_overflow_cpu.write_gte_control(5U, 0x7FFFFFFFU);
        if (!require(execute_instruction(
                mvmva_cancel_overflow_cpu, decode(0x4A080012U)) ==
                    StepResult::executed &&
                mvmva_cancel_overflow_cpu.read_gte_data(25U) == 0xFFFFF000U &&
                mvmva_cancel_overflow_cpu.read_gte_data(9U) == 0x7FFFU &&
                mvmva_cancel_overflow_cpu.read_gte_control(31U) == 0xC9000000U,
                "MVMVA preserves intermediate positive and negative overflow flags"))
            return false;

        // RTPS transforms V0, projects it and advances screen/depth FIFOs.
        static CpuState rtps_cpu{};
        rtps_cpu = CpuState{};
        rtps_cpu.write_cop0(12U, 1U << 30U);
        rtps_cpu.write_gte_data(0U, 0x00C80064U); // V0 = (100, 200)
        rtps_cpu.write_gte_data(1U, 1000U);
        rtps_cpu.write_gte_control(0U, 0x00001000U); // R11=1.0, R12=0
        rtps_cpu.write_gte_control(1U, 0U);           // R13=0, R21=0
        rtps_cpu.write_gte_control(2U, 0x00001000U); // R22=1.0, R23=0
        rtps_cpu.write_gte_control(3U, 0U);           // R31=0, R32=0
        rtps_cpu.write_gte_control(4U, 0x00001000U); // R33=1.0
        rtps_cpu.write_gte_control(26U, 1000U);       // H
        if (!require(execute_instruction(rtps_cpu, decode(0x4A080001U)) ==
                StepResult::executed &&
                rtps_cpu.read_gte_data(25U) == 100U &&
                rtps_cpu.read_gte_data(26U) == 200U &&
                rtps_cpu.read_gte_data(27U) == 1000U &&
                rtps_cpu.read_gte_data(9U) == 100U &&
                rtps_cpu.read_gte_data(10U) == 200U &&
                rtps_cpu.read_gte_data(11U) == 1000U &&
                rtps_cpu.read_gte_data(19U) == 1000U &&
                rtps_cpu.read_gte_data(14U) == 0x00C80064U &&
                rtps_cpu.read_gte_data(15U) == 0x00C80064U &&
                rtps_cpu.read_gte_data(8U) == 0U &&
                rtps_cpu.read_gte_control(31U) == 0U,
                "RTPS transforms V0 and projects screen/depth FIFOs"))
            return false;

        // The hardware UNR reciprocal is intentionally not an exact
        // integer divide. This vector distinguishes it: H=1000, SZ3=501
        // produces 130811 (rather than the exact-division result 130810).
        static CpuState rtps_unr_cpu{};
        rtps_unr_cpu = CpuState{};
        rtps_unr_cpu.write_cop0(12U, 1U << 30U);
        rtps_unr_cpu.write_gte_data(1U, 501U);
        rtps_unr_cpu.write_gte_control(0U, 0x00001000U);
        rtps_unr_cpu.write_gte_control(2U, 0x00001000U);
        rtps_unr_cpu.write_gte_control(4U, 0x00001000U);
        rtps_unr_cpu.write_gte_control(26U, 1000U);
        rtps_unr_cpu.write_gte_control(27U, 4096U);
        rtps_unr_cpu.write_gte_control(28U, 0xE08D5000U);
        if (!require(execute_instruction(rtps_unr_cpu, decode(0x4A080001U)) ==
                StepResult::executed &&
                rtps_unr_cpu.read_gte_data(19U) == 501U &&
                rtps_unr_cpu.read_gte_data(8U) == 2000U &&
                rtps_unr_cpu.read_gte_control(31U) == 0U,
                "RTPS uses the hardware UNR reciprocal approximation"))
            return false;

        // At SZ3 == H/2, RTPS clamps the perspective reciprocal and
        // raises the divide-overflow flag while preserving the depth FIFO.
        static CpuState rtps_near_cpu{};
        rtps_near_cpu = rtps_cpu;
        rtps_near_cpu.write_gte_data(1U, 500U);
        if (!require(execute_instruction(rtps_near_cpu, decode(0x4A080001U)) ==
                StepResult::executed &&
                rtps_near_cpu.read_gte_data(19U) == 500U &&
                rtps_near_cpu.read_gte_control(31U) == 0x80020000U,
                "RTPS clamps reciprocal at the near-plane boundary"))
            return false;

        // RTPS clamps both signed screen axes at their asymmetric limits.
        static CpuState rtps_screen_limit_cpu{};
        rtps_screen_limit_cpu = CpuState{};
        rtps_screen_limit_cpu.write_cop0(12U, 1U << 30U);
        rtps_screen_limit_cpu.write_gte_data(0U, 0x80007FFFU);
        rtps_screen_limit_cpu.write_gte_data(1U, 1000U);
        rtps_screen_limit_cpu.write_gte_control(0U, 0x00001000U);
        rtps_screen_limit_cpu.write_gte_control(2U, 0x00001000U);
        rtps_screen_limit_cpu.write_gte_control(4U, 0x00001000U);
        rtps_screen_limit_cpu.write_gte_control(26U, 1000U);
        if (!require(execute_instruction(
                rtps_screen_limit_cpu, decode(0x4A080001U)) ==
                    StepResult::executed &&
                rtps_screen_limit_cpu.read_gte_data(25U) == 32767U &&
                rtps_screen_limit_cpu.read_gte_data(26U) == 0xFFFF8000U &&
                rtps_screen_limit_cpu.read_gte_data(27U) == 1000U &&
                rtps_screen_limit_cpu.read_gte_data(14U) == 0xFC0003FFU &&
                rtps_screen_limit_cpu.read_gte_control(31U) == 0x80006000U,
                "RTPS clamps positive and negative screen coordinate limits"))
            return false;

        // LM=1 clamps a negative transformed IR component to zero.
        static CpuState rtps_lm_cpu{};
        rtps_lm_cpu = CpuState{};
        rtps_lm_cpu.write_cop0(12U, 1U << 30U);
        rtps_lm_cpu.write_gte_data(0U, 0x0014FFF6U);
        rtps_lm_cpu.write_gte_data(1U, 1000U);
        rtps_lm_cpu.write_gte_control(0U, 0x00001000U);
        rtps_lm_cpu.write_gte_control(2U, 0x00001000U);
        rtps_lm_cpu.write_gte_control(4U, 0x00001000U);
        rtps_lm_cpu.write_gte_control(26U, 1000U);
        if (!require(execute_instruction(rtps_lm_cpu, decode(0x4A080401U)) ==
                StepResult::executed &&
                rtps_lm_cpu.read_gte_data(25U) == 0xFFFFFFF6U &&
                rtps_lm_cpu.read_gte_data(9U) == 0U &&
                rtps_lm_cpu.read_gte_data(10U) == 20U &&
                rtps_lm_cpu.read_gte_data(11U) == 1000U &&
                rtps_lm_cpu.read_gte_data(14U) == 0x00140000U &&
                rtps_lm_cpu.read_gte_control(31U) == 0x81000000U,
                "RTPS LM clamps negative IR component and sets saturation flag"))
            return false;

        // RTPT transforms V0, V1 and V2 in order, filling all three
        // SXY stages and the newest three SZ stages. MAC/IR retain V2.
        static CpuState rtpt_cpu{};
        rtpt_cpu = CpuState{};
        rtpt_cpu.write_cop0(12U, 1U << 30U);
        rtpt_cpu.write_gte_data(0U, 0x00C80064U); // V0=(100,200)
        rtpt_cpu.write_gte_data(1U, 1000U);
        rtpt_cpu.write_gte_data(2U, 0x006400C8U); // V1=(200,100)
        rtpt_cpu.write_gte_data(3U, 2000U);
        rtpt_cpu.write_gte_data(4U, 0x0032FF9CU); // V2=(-100,50)
        rtpt_cpu.write_gte_data(5U, 4000U);
        rtpt_cpu.write_gte_control(0U, 0x00001000U);
        rtpt_cpu.write_gte_control(2U, 0x00001000U);
        rtpt_cpu.write_gte_control(4U, 0x00001000U);
        rtpt_cpu.write_gte_control(26U, 1000U);
        if (!require(decode(0x4A080030U).operation == nemesis::mips::Operation::gte_rtpt &&
                execute_instruction(rtpt_cpu, decode(0x4A080030U)) ==
                    StepResult::executed &&
                rtpt_cpu.read_gte_data(12U) == 0x00C80064U &&
                rtpt_cpu.read_gte_data(13U) == 0x00320064U &&
                rtpt_cpu.read_gte_data(14U) == 0x000CFFE7U &&
                rtpt_cpu.read_gte_data(16U) == 0U &&
                rtpt_cpu.read_gte_data(17U) == 1000U &&
                rtpt_cpu.read_gte_data(18U) == 2000U &&
                rtpt_cpu.read_gte_data(25U) == 0xFFFFFF9CU &&
                rtpt_cpu.read_gte_data(26U) == 50U &&
                rtpt_cpu.read_gte_data(27U) == 4000U &&
                rtpt_cpu.read_gte_control(31U) == 0U,
                "RTPT transforms three vertices and fills SXY/SZ FIFOs"))
            return false;

        // A non-identity rotation matrix swaps X/Y for every RTPT vertex.
        static CpuState rtpt_matrix_cpu{};
        rtpt_matrix_cpu = CpuState{};
        rtpt_matrix_cpu.write_cop0(12U, 1U << 30U);
        rtpt_matrix_cpu.write_gte_data(0U, 0x00C80064U);
        rtpt_matrix_cpu.write_gte_data(1U, 1000U);
        rtpt_matrix_cpu.write_gte_data(2U, 0x006400C8U);
        rtpt_matrix_cpu.write_gte_data(3U, 2000U);
        rtpt_matrix_cpu.write_gte_data(4U, 0x0032FF9CU);
        rtpt_matrix_cpu.write_gte_data(5U, 4000U);
        rtpt_matrix_cpu.write_gte_control(0U, 0x10000000U); // R12=1
        rtpt_matrix_cpu.write_gte_control(1U, 0x10000000U); // R21=1
        rtpt_matrix_cpu.write_gte_control(4U, 0x00001000U); // R33=1
        rtpt_matrix_cpu.write_gte_control(26U, 1000U);
        const auto rtpt_matrix_result = execute_instruction(
            rtpt_matrix_cpu, decode(0x4A080030U));
        if (!require(rtpt_matrix_result == StepResult::executed &&
                rtpt_matrix_cpu.read_gte_data(12U) == 0x006400C8U &&
                rtpt_matrix_cpu.read_gte_data(13U) == 0x00640032U &&
                rtpt_matrix_cpu.read_gte_data(14U) == 0xFFE7000CU &&
                rtpt_matrix_cpu.read_gte_data(25U) == 50U &&
                rtpt_matrix_cpu.read_gte_data(26U) == 0xFFFFFF9CU &&
                rtpt_matrix_cpu.read_gte_data(27U) == 4000U &&
                rtpt_matrix_cpu.read_gte_control(31U) == 0U,
                "RTPT applies non-identity rotation matrix to all vertices"))
            return false;
        // RTPT applies DQA/DQB depth cueing after the third vertex only.
        // The final MAC0 must contain the depth-cue expression, and IR0 the
        // saturated 12-bit interpolation factor derived from that result.
        static CpuState rtpt_depth_cue_cpu{};
        rtpt_depth_cue_cpu = CpuState{};
        rtpt_depth_cue_cpu.write_cop0(12U, 1U << 30U);
        rtpt_depth_cue_cpu.write_gte_data(0U, 100U);
        rtpt_depth_cue_cpu.write_gte_data(1U, 1000U);
        rtpt_depth_cue_cpu.write_gte_data(2U, 200U);
        rtpt_depth_cue_cpu.write_gte_data(3U, 2000U);
        rtpt_depth_cue_cpu.write_gte_data(4U, 300U);
        rtpt_depth_cue_cpu.write_gte_data(5U, 4000U);
        rtpt_depth_cue_cpu.write_gte_control(0U, 0x00001000U);
        rtpt_depth_cue_cpu.write_gte_control(2U, 0x00001000U);
        rtpt_depth_cue_cpu.write_gte_control(4U, 0x00001000U);
        rtpt_depth_cue_cpu.write_gte_control(26U, 1000U); // H
        rtpt_depth_cue_cpu.write_gte_control(27U, 256U); // DQA
        rtpt_depth_cue_cpu.write_gte_control(28U, 0x00100000U); // DQB
        std::cerr << "[RTPT-CUE] IR0=" << rtpt_depth_cue_cpu.read_gte_data(8U)
                  << " MAC0=" << rtpt_depth_cue_cpu.read_gte_data(24U)
                  << " MAC1=" << rtpt_depth_cue_cpu.read_gte_data(25U)
                  << " MAC2=" << rtpt_depth_cue_cpu.read_gte_data(26U)
                  << " MAC3=" << rtpt_depth_cue_cpu.read_gte_data(27U)
                  << " FLAG=" << rtpt_depth_cue_cpu.read_gte_control(31U)
                  << std::endl;
        if (!require(execute_instruction(
                rtpt_depth_cue_cpu, decode(0x4A000030U)) ==
                    StepResult::executed &&
                rtpt_depth_cue_cpu.read_gte_data(8U) == 1280U &&
                rtpt_depth_cue_cpu.read_gte_data(24U) == 5242880U &&
                rtpt_depth_cue_cpu.read_gte_data(25U) == 300U &&
                rtpt_depth_cue_cpu.read_gte_data(26U) == 300U &&
                rtpt_depth_cue_cpu.read_gte_data(27U) == 4000U,
                "RTPT applies depth cueing using the final vertex")) 
            return false;

        // RTPT accumulates FLAG conditions across all three vertices.
        // V0 exceeds the positive screen-X limit while V1/V2 remain centered;
        // the earlier saturation must survive the later successful transforms.
        static CpuState rtpt_flag_cpu{};
        rtpt_flag_cpu = CpuState{};
        rtpt_flag_cpu.write_cop0(12U, 1U << 30U);
        rtpt_flag_cpu.write_gte_data(0U, 2000U);
        rtpt_flag_cpu.write_gte_data(1U, 1000U);
        rtpt_flag_cpu.write_gte_data(2U, 0U);
        rtpt_flag_cpu.write_gte_data(3U, 1000U);
        rtpt_flag_cpu.write_gte_data(4U, 0U);
        rtpt_flag_cpu.write_gte_data(5U, 1000U);
        rtpt_flag_cpu.write_gte_control(0U, 0x00001000U);
        rtpt_flag_cpu.write_gte_control(2U, 0x00001000U);
        rtpt_flag_cpu.write_gte_control(4U, 0x00001000U);
        rtpt_flag_cpu.write_gte_control(26U, 1000U);
        const auto rtpt_flag_result = execute_instruction(
            rtpt_flag_cpu, decode(0x4A000030U));
        const auto rtpt_flag = rtpt_flag_cpu.read_gte_control(31U);
        if (!require(rtpt_flag_result == StepResult::executed &&
                rtpt_flag_cpu.read_gte_data(12U) == 0x000003FFU &&
                rtpt_flag_cpu.read_gte_data(13U) == 0U &&
                rtpt_flag_cpu.read_gte_data(14U) == 0U &&
                (rtpt_flag & 0x80004000U) == 0x80004000U,
                "RTPT preserves V0 screen saturation in aggregate FLAG"))
            return false;

        // RTPS stores IR3 using LM, but its IR3 saturation flag is
        // evaluated as if LM were clear. A negative in-range IR3 therefore
        // clamps to zero without setting FLAG.22.
        static CpuState rtps_ir3_lm_cpu{};
        rtps_ir3_lm_cpu = CpuState{};
        rtps_ir3_lm_cpu.write_cop0(12U, 1U << 30U);
        rtps_ir3_lm_cpu.write_gte_data(1U, 0xFFFFFFF6U);
        rtps_ir3_lm_cpu.write_gte_control(4U, 0x00001000U);
        if (!require(execute_instruction(
                rtps_ir3_lm_cpu, decode(0x4A080401U)) == StepResult::executed &&
                rtps_ir3_lm_cpu.read_gte_data(11U) == 0U &&
                rtps_ir3_lm_cpu.read_gte_data(19U) == 0U &&
                rtps_ir3_lm_cpu.read_gte_control(31U) == 0x80060000U,
                "RTPS IR3 saturation flag ignores LM lower clamp"))
            return false;

        // OP computes the IR vector cross product with the diagonal
        // elements of the rotation matrix.
        static CpuState op_cpu{};
        op_cpu = CpuState{};
        op_cpu.write_cop0(12U, 1U << 30U);
        op_cpu.write_gte_data(9U, 1U);
        op_cpu.write_gte_data(10U, 2U);
        op_cpu.write_gte_data(11U, 3U);
        op_cpu.write_gte_control(0U, 4U); // R11
        op_cpu.write_gte_control(2U, 5U); // R22
        op_cpu.write_gte_control(4U, 6U); // R33
        if (!require(execute_instruction(op_cpu, decode(0x4A00000CU)) ==
                StepResult::executed &&
                op_cpu.read_gte_data(25U) == 3U &&
                op_cpu.read_gte_data(26U) == 0xFFFFFFFAU &&
                op_cpu.read_gte_data(27U) == 3U &&
                op_cpu.read_gte_data(9U) == 3U &&
                op_cpu.read_gte_data(10U) == 0xFFFAU &&
                op_cpu.read_gte_data(11U) == 3U &&
                op_cpu.read_gte_control(31U) == 0U,
                "OP computes diagonal-matrix IR cross product"))
            return false;

        // AVSZ3/4 multiply the depth sum by their signed Z scale and
        // write the clamped 12-bit-shifted result to OTZ.
        static CpuState depth_cpu{};
        depth_cpu = CpuState{};
        depth_cpu.write_cop0(12U, 1U << 30U);
        depth_cpu.write_gte_data(17U, 100U);
        depth_cpu.write_gte_data(18U, 200U);
        depth_cpu.write_gte_data(19U, 300U);
        depth_cpu.write_gte_control(29U, 0x1000U); // ZSF3 = 1.0
        if (!require(execute_instruction(depth_cpu, decode(0x4A00002DU)) ==
                StepResult::executed &&
                depth_cpu.read_gte_data(7U) == 600U &&
                depth_cpu.read_gte_data(24U) == 2457600U,
                "AVSZ3 computes OTZ and MAC0"))
            return false;
        depth_cpu.write_gte_data(16U, 400U);
        depth_cpu.write_gte_control(30U, 0x1000U); // ZSF4 = 1.0
        if (!require(execute_instruction(depth_cpu, decode(0x4A00002EU)) ==
                StepResult::executed &&
                depth_cpu.read_gte_data(7U) == 1000U,
                "AVSZ4 computes OTZ from four depths"))
            return false;

        // User-mode COP2 access without Status.CU2 raises CpU with CE=2.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t pc = 0x80001200U;
        constexpr std::uint32_t mfc2_r8_data5 = 0x48082800U;
        if (!require(memory.write32(0x00001200U, mfc2_r8_data5) ==
                nemesis::mips::MemoryAccess::success,
                "COP2 unusable fixture setup"))
            return false;
        cpu.set_pc(pc);
        cpu.set_next_pc(pc + 4U);
        cpu.write_cop0(12U, 0U); // CU2=disabled
        if (!require(step_instruction(cpu, memory) == StepResult::exception_taken &&
                ((cpu.read_cop0(13U) >> 28U) & 3U) == 2U &&
                ((cpu.read_cop0(13U) >> 2U) & 0x1FU) == 11U,
                "COP2 unusable exception records CE=2"))
            return false;
    }

    {
        // The shadow observer must capture the one real fetch/decode without
        // issuing a second read or changing architectural execution.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t instruction_pc = 0x80001000U;
        constexpr std::uint32_t instruction_word = 0x00221821U; // ADDU r3,r1,r2
        if (!require(memory.write32(0x00001000U, instruction_word) ==
                nemesis::mips::MemoryAccess::success,
                "shadow decode fixture setup"))
            return false;
        cpu.set_pc(instruction_pc);
        cpu.set_next_pc(instruction_pc + 4U);
        cpu.write_gpr(1U, 0x11U);
        cpu.write_gpr(2U, 0x22U);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(3U) == 0x33U,
                "shadow decode leaves interpreter result unchanged"))
            return false;
        const auto& fetch_result = cpu.cpu_pipeline_state().fetch_result();
        const auto& decode_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(fetch_result.valid &&
                fetch_result.instruction_pc == instruction_pc &&
                fetch_result.instruction_word == instruction_word &&
                fetch_result.elapsed_cycles ==
                    nemesis::mips::InstructionCache::miss_cycles &&
                decode_latch.valid &&
                decode_latch.instruction_pc == fetch_result.instruction_pc &&
                decode_latch.instruction == fetch_result.instruction_word &&
                decode_latch.source_register_1 == 1U &&
                decode_latch.source_register_2 == 2U &&
                decode_latch.source_value_1 == 0x11U &&
                decode_latch.source_value_2 == 0x22U &&
                decode_latch.destination_register == 3U &&
                decode_latch.gpr_read_mask == ((1U << 1U) | (1U << 2U)) &&
                decode_latch.gpr_write_mask == (1U << 3U) &&
                decode_latch.execution_completed &&
                !decode_latch.writeback_pending &&
                decode_latch.writeback_value == 0x33U,
                "shadow observer captures decode dependencies and ALU writeback"))
            return false;
        if (!require(!cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::fetch).valid &&
                !cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::execute).valid &&
                !cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::memory).valid &&
                !cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::writeback).valid,
                "shadow observer does not fabricate in-flight stage occupancy"))
            return false;
    }

    {
        // Adjacent completed instructions expose a RAW edge without
        // modeling forwarding, stalls, or an overlapping pipeline.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t pc = 0x80001100U;
        constexpr std::uint32_t producer = 0x00221821U; // ADDU r3,r1,r2
        constexpr std::uint32_t consumer = 0x00622021U; // ADDU r4,r3,r2
        constexpr std::uint32_t independent = 0x00A63821U; // ADDU r7,r5,r6
        if (!require(
                memory.write32(0x00001100U, producer) ==
                    nemesis::mips::MemoryAccess::success &&
                memory.write32(0x00001104U, consumer) ==
                    nemesis::mips::MemoryAccess::success &&
                memory.write32(0x00001108U, independent) ==
                    nemesis::mips::MemoryAccess::success,
                "shadow RAW fixture setup"))
            return false;
        cpu.set_pc(pc);
        cpu.set_next_pc(pc + 4U);
        cpu.write_gpr(1U, 0x11U);
        cpu.write_gpr(2U, 0x22U);
        cpu.write_gpr(5U, 0x55U);
        cpu.write_gpr(6U, 0x66U);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(3U) == 0x33U &&
                step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(4U) == 0x55U,
                "consecutive ALU instructions execute normally"))
            return false;
        const auto& consumer_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(consumer_latch.raw_dependency &&
                !consumer_latch.raw_dependency_from_pending_load &&
                consumer_latch.raw_dependency_register_mask == (1U << 3U) &&
                consumer_latch.source_register_1 == 3U &&
                consumer_latch.source_value_1 == 0x33U,
                "shadow observer detects adjacent ALU RAW dependency"))
            return false;
        if (!require(step_instruction(cpu, memory) == StepResult::executed,
                "independent instruction executes"))
            return false;
        const auto& independent_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(!independent_latch.raw_dependency &&
                independent_latch.raw_dependency_register_mask == 0U,
                "shadow observer rejects independent register pair"))
            return false;
    }

    {
        // A load result is observed as pending writeback, not as an already
        // committed GPR value. The observer must not retire it early.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t instruction_pc = 0x80002000U;
        constexpr std::uint32_t instruction_word = 0x8C220000U; // LW r2,0(r1)
        constexpr std::uint32_t loaded_value = 0x12345678U;
        if (!require(
                memory.write32(0x00002000U, instruction_word) ==
                    nemesis::mips::MemoryAccess::success &&
                memory.write32(0x00002004U, 0x00411821U) ==
                    nemesis::mips::MemoryAccess::success && // ADDU r3,r2,r1
                memory.write32(0x00003000U, loaded_value) ==
                    nemesis::mips::MemoryAccess::success,
                "shadow pending-load fixture setup"))
            return false;
        cpu.set_pc(instruction_pc);
        cpu.set_next_pc(instruction_pc + 4U);
        cpu.write_gpr(1U, 0x00003000U);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.has_pending_load() && cpu.read_gpr(2U) == 0U,
                "interpreter retains normal delayed-load architectural state"))
            return false;
        const auto& load_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(load_latch.execution_completed &&
                load_latch.writeback_pending &&
                load_latch.destination_register == 2U &&
                load_latch.writeback_value == loaded_value,
                "shadow observer records pending load without early GPR commit"))
            return false;
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(2U) == loaded_value &&
                cpu.read_gpr(3U) == 0x00003000U,
                "load-use instruction preserves architectural load delay"))
            return false;
        const auto& consumer_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(consumer_latch.raw_dependency &&
                consumer_latch.raw_dependency_from_pending_load &&
                consumer_latch.raw_dependency_register_mask == (1U << 2U) &&
                consumer_latch.source_register_1 == 2U &&
                consumer_latch.source_value_1 == 0U,
                "shadow observer identifies RAW dependency on pending load"))
            return false;
    }

    {
        // Writes to r0 do not create a producer edge because r0 is immutable.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t pc = 0x80002100U;
        if (!require(
                memory.write32(0x00002100U, 0x20200001U) ==
                    nemesis::mips::MemoryAccess::success && // ADDIU r0,r1,1
                memory.write32(0x00002104U, 0x00021821U) ==
                    nemesis::mips::MemoryAccess::success, // ADDU r3,r0,r2
                "shadow r0 dependency fixture setup"))
            return false;
        cpu.set_pc(pc);
        cpu.set_next_pc(pc + 4U);
        cpu.write_gpr(1U, 5U);
        cpu.write_gpr(2U, 7U);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                step_instruction(cpu, memory) == StepResult::executed,
                "r0 producer and consumer execute"))
            return false;
        const auto& latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(!latch.raw_dependency &&
                latch.raw_dependency_register_mask == 0U,
                "shadow observer excludes r0 from RAW dependencies"))
            return false;
    }

    {
        // Branch outcome is observed after the interpreter resolves it; the
        // shadow path does not independently evaluate or redirect the branch.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t instruction_pc = 0x80004000U;
        constexpr std::uint32_t instruction_word = 0x10220001U; // BEQ r1,r2,+1
        if (!require(memory.write32(0x00004000U, instruction_word) ==
                nemesis::mips::MemoryAccess::success,
                "shadow branch fixture setup"))
            return false;
        cpu.set_pc(instruction_pc);
        cpu.set_next_pc(instruction_pc + 4U);
        cpu.write_gpr(1U, 7U);
        cpu.write_gpr(2U, 7U);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.in_delay_slot() && cpu.delay_slot_branch_taken(),
                "interpreter resolves taken branch and schedules delay slot"))
            return false;
        const auto& branch_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(branch_latch.execution_completed &&
                branch_latch.branch_taken &&
                branch_latch.branch_target == instruction_pc + 8U,
                "shadow observer records resolved branch outcome and target"))
            return false;
    }

    {
        // JAL writes $ra, the delay-slot consumer reads it, and execution
        // then continues at the resolved jump target rather than PC+8.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t instruction_pc = 0x80005000U;
        constexpr std::uint32_t delay_slot_pc = instruction_pc + 4U;
        constexpr std::uint32_t target_pc = instruction_pc + 0x10U;
        constexpr std::uint32_t jal = 0x0C001404U; // JAL 0x80005010
        constexpr std::uint32_t consume_link = 0x03E01821U; // ADDU r3,r31,r0
        constexpr std::uint32_t consume_delay_result = 0x00602021U; // ADDU r4,r3,r0
        if (!require(
                memory.write32(0x00005000U, jal) ==
                    nemesis::mips::MemoryAccess::success &&
                memory.write32(0x00005004U, consume_link) ==
                    nemesis::mips::MemoryAccess::success &&
                memory.write32(0x00005010U, consume_delay_result) ==
                    nemesis::mips::MemoryAccess::success,
                "shadow JAL dependency fixture setup"))
            return false;
        cpu.set_pc(instruction_pc);
        cpu.set_next_pc(delay_slot_pc);
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.in_delay_slot() && cpu.delay_slot_branch_taken() &&
                cpu.pc() == delay_slot_pc,
                "JAL resolves target and schedules its delay slot"))
            return false;
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.pc() == target_pc && cpu.read_gpr(3U) == instruction_pc + 8U,
                "JAL delay slot consumes architectural link value"))
            return false;
        const auto& delay_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(delay_latch.raw_dependency &&
                !delay_latch.raw_dependency_from_pending_load &&
                delay_latch.raw_dependency_register_mask == (1U << 31U) &&
                delay_latch.source_register_1 == 31U &&
                delay_latch.source_value_1 == instruction_pc + 8U,
                "shadow observer detects JAL link-to-delay-slot RAW edge"))
            return false;
        if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(4U) == instruction_pc + 8U,
                "jump target consumes delay-slot result"))
            return false;
        const auto& target_latch = cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        if (!require(target_latch.raw_dependency &&
                target_latch.raw_dependency_register_mask == (1U << 3U) &&
                target_latch.source_register_1 == 3U &&
                target_latch.source_value_1 == instruction_pc + 8U,
                "shadow observer follows resolved jump target for next RAW edge"))
            return false;
    }

    {
        // Both outcomes of a conditional branch must select the successor
        // used by the adjacent RAW observer after the delay slot.
        for (const bool taken : std::array<bool, 2>{true, false}) {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            const std::uint32_t base = taken ? 0x80006000U : 0x80006100U;
            const std::uint32_t successor = taken ? base + 16U : base + 8U;
            const std::uint32_t branch = 0x10220003U; // BEQ r1,r2,+3
            constexpr std::uint32_t delay_producer = 0x00A61821U; // ADDU r3,r5,r6
            constexpr std::uint32_t successor_consumer = 0x00602021U; // ADDU r4,r3,r0
            if (!require(
                    memory.write32(base & 0x1FFFFFFFU, branch) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32((base + 4U) & 0x1FFFFFFFU, delay_producer) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32((successor) & 0x1FFFFFFFU, successor_consumer) ==
                        nemesis::mips::MemoryAccess::success,
                    "shadow conditional-branch RAW fixture setup"))
                return false;
            cpu.set_pc(base);
            cpu.set_next_pc(base + 4U);
            cpu.write_gpr(1U, 1U);
            cpu.write_gpr(2U, taken ? 1U : 2U);
            cpu.write_gpr(5U, 0x50U);
            cpu.write_gpr(6U, 0x60U);
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.in_delay_slot() && cpu.delay_slot_branch_taken() == taken,
                    "conditional branch resolves expected path"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.pc() == successor && cpu.read_gpr(3U) == 0xB0U,
                    "delay slot retires onto resolved conditional successor"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.read_gpr(4U) == 0xB0U,
                    "resolved conditional successor consumes delay-slot result"))
                return false;
            const auto& latch = cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::decode);
            if (!require(latch.raw_dependency &&
                    latch.raw_dependency_register_mask == (1U << 3U) &&
                    latch.source_register_1 == 3U &&
                    latch.source_value_1 == 0xB0U,
                    taken
                        ? "taken branch target retains delay-slot RAW edge"
                        : "not-taken branch fallthrough retains delay-slot RAW edge"))
                return false;
        }
    }

    {
        // Indirect control transfers must preserve the observer's adjacency
        // relation across the architecturally resolved successor, without
        // predicting the target or fetching it speculatively.
        {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            constexpr std::uint32_t base = 0x80007000U;
            constexpr std::uint32_t target = base + 0x20U;
            constexpr std::uint32_t jalr = 0x00A0F809U; // JALR r31,r5
            constexpr std::uint32_t delay_consumer = 0x03E01821U; // ADDU r3,r31,r0
            constexpr std::uint32_t target_consumer = 0x00602021U; // ADDU r4,r3,r0
            if (!require(
                    memory.write32(base & 0x1FFFFFFFU, jalr) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32((base + 4U) & 0x1FFFFFFFU, delay_consumer) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32(target & 0x1FFFFFFFU, target_consumer) ==
                        nemesis::mips::MemoryAccess::success,
                    "shadow JALR RAW fixture setup"))
                return false;
            cpu.set_pc(base);
            cpu.set_next_pc(base + 4U);
            cpu.write_gpr(5U, target);
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.in_delay_slot() && cpu.delay_slot_branch_taken() &&
                    cpu.delay_slot_target_address() == target,
                    "JALR resolves indirect target and schedules delay slot"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.pc() == target && cpu.read_gpr(3U) == base + 8U,
                    "JALR delay slot consumes link register"))
                return false;
            const auto& delay_latch = cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::decode);
            if (!require(delay_latch.raw_dependency &&
                    delay_latch.raw_dependency_register_mask == (1U << 31U) &&
                    delay_latch.source_register_1 == 31U &&
                    delay_latch.source_value_1 == base + 8U,
                    "shadow observer detects JALR link-to-delay-slot RAW edge"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.read_gpr(4U) == base + 8U,
                    "JALR target consumes delay-slot result"))
                return false;
            const auto& target_latch = cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::decode);
            if (!require(target_latch.raw_dependency &&
                    target_latch.raw_dependency_register_mask == (1U << 3U) &&
                    target_latch.source_value_1 == base + 8U,
                    "shadow observer follows JALR-resolved successor"))
                return false;
        }

        {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            constexpr std::uint32_t base = 0x80007100U;
            constexpr std::uint32_t target = base + 0x20U;
            constexpr std::uint32_t jr = 0x00A00008U; // JR r5
            constexpr std::uint32_t delay_producer = 0x00C71821U; // ADDU r3,r6,r7
            constexpr std::uint32_t target_consumer = 0x00602021U; // ADDU r4,r3,r0
            if (!require(
                    memory.write32(base & 0x1FFFFFFFU, jr) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32((base + 4U) & 0x1FFFFFFFU, delay_producer) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32(target & 0x1FFFFFFFU, target_consumer) ==
                        nemesis::mips::MemoryAccess::success,
                    "shadow JR RAW fixture setup"))
                return false;
            cpu.set_pc(base);
            cpu.set_next_pc(base + 4U);
            cpu.write_gpr(5U, target);
            cpu.write_gpr(6U, 0x12U);
            cpu.write_gpr(7U, 0x34U);
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.in_delay_slot() && cpu.delay_slot_branch_taken() &&
                    cpu.delay_slot_target_address() == target,
                    "JR resolves indirect target and schedules delay slot"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.pc() == target && cpu.read_gpr(3U) == 0x46U,
                    "JR delay slot retires onto indirect target"))
                return false;
            if (!require(step_instruction(cpu, memory) == StepResult::executed &&
                    cpu.read_gpr(4U) == 0x46U,
                    "JR target consumes delay-slot result"))
                return false;
            const auto& target_latch = cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::decode);
            if (!require(target_latch.raw_dependency &&
                    target_latch.raw_dependency_register_mask == (1U << 3U) &&
                    target_latch.source_register_1 == 3U &&
                    target_latch.source_value_1 == 0x46U,
                    "shadow observer follows JR-resolved successor"))
                return false;
        }
    }

    {
        // PS1 COP0 condition is hardwired false: BC0F takes and BC0T falls
        // through. Verify the shadow RAW observer follows each resolved path.
        const auto verify_cop0_branch = [&](std::uint32_t branch_word,
                std::uint32_t base, bool expected_taken,
                std::uint32_t expected_successor) {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            constexpr std::uint32_t delay_producer = 0x00C71821U; // ADDU r3,r6,r7
            constexpr std::uint32_t successor_consumer = 0x00602021U; // ADDU r4,r3,r0
            if (memory.write32(base & 0x1FFFFFFFU, branch_word) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32((base + 4U) & 0x1FFFFFFFU, delay_producer) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(expected_successor & 0x1FFFFFFFU,
                    successor_consumer) != nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(base);
            cpu.set_next_pc(base + 4U);
            cpu.write_cop0(nemesis::mips::cop0_status, 1U << 28U); // CU0
            cpu.write_gpr(6U, 0x12U);
            cpu.write_gpr(7U, 0x34U);
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.in_delay_slot() ||
                cpu.delay_slot_branch_taken() != expected_taken)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.pc() != expected_successor || cpu.read_gpr(3U) != 0x46U)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(4U) != 0x46U)
                return false;
            const auto& latch = cpu.cpu_pipeline_state().stage(
                nemesis::mips::CpuPipelineStage::decode);
            return latch.raw_dependency &&
                latch.raw_dependency_register_mask == (1U << 3U) &&
                latch.source_register_1 == 3U && latch.source_value_1 == 0x46U;
        };
        constexpr std::uint32_t bc0f_base = 0x80007200U;
        constexpr std::uint32_t bc0f_target = bc0f_base + 16U;
        constexpr std::uint32_t bc0t_base = 0x80007300U;
        if (!require(verify_cop0_branch(0x41000003U, bc0f_base, true,
                    bc0f_target),
                "BC0F taken delay-slot RAW follows branch target") ||
            !require(verify_cop0_branch(0x41010003U, bc0t_base, false,
                    bc0t_base + 8U),
                "BC0T fall-through delay-slot RAW follows sequential successor"))
            return false;
    }

    {
        static CpuState exception_state{};
        exception_state = CpuState{};
        exception_state.set_pc(0x80012004U);
        exception_state.set_next_pc(0x80012008U);
        exception_state.set_in_delay_slot(true);
        exception_state.write_cop0(nemesis::mips::cop0_status, 0x00000015U);
        exception_state.write_cop0(nemesis::mips::cop0_cause, 0x0000A500U);
        exception_state.write_cop0(nemesis::mips::cop0_bad_vaddr, 0xDEADBEEFU);
        exception_state.schedule_load(8U, 0x12345678U);
        auto& exception_history = exception_state.cpu_pipeline_state()
            .last_completed_instruction();
        exception_history.valid = true;
        exception_history.successor_pc = 0x80012004U;
        exception_history.gpr_write_mask = 1U << 8U;
        exception_history.destination_register = 8U;
        exception_history.writeback_pending = true;
        auto& exception_fetch_latch = exception_state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::fetch);
        exception_fetch_latch.valid = true;
        auto& exception_decode_latch = exception_state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode);
        exception_decode_latch.valid = true;
        auto& exception_execute_latch = exception_state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::execute);
        exception_execute_latch.valid = true;
        auto& exception_memory_latch = exception_state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::memory);
        exception_memory_latch.valid = true;
        auto& exception_writeback_latch = exception_state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::writeback);
        exception_writeback_latch.valid = true;
        nemesis::mips::raise_exception(
            exception_state, nemesis::mips::ExceptionCode::address_error_load,
            0x00003003U, true);
        if (!require(exception_state.pc() == 0x80000080U &&
            exception_state.next_pc() == 0x80000084U &&
            exception_state.read_cop0(nemesis::mips::cop0_epc) == 0x80012000U &&
            (exception_state.read_cop0(nemesis::mips::cop0_cause) &
                nemesis::mips::cop0_cause_branch_delay) != 0U &&
            (exception_state.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) == 0x10U &&
            (exception_state.read_cop0(nemesis::mips::cop0_cause) & 0x0000FF00U) ==
                0x0000A500U &&
            exception_state.read_cop0(nemesis::mips::cop0_bad_vaddr) == 0x00003003U &&
            exception_state.read_cop0(nemesis::mips::cop0_status) ==
                ((0x15U & ~0x3FU) | ((0x15U << 2U) & 0x3FU)) &&
            !exception_state.has_pending_load() && !exception_state.in_delay_slot() &&
            !exception_history.valid && !exception_fetch_latch.valid &&
            !exception_decode_latch.valid && !exception_execute_latch.valid &&
            !exception_memory_latch.valid && !exception_writeback_latch.valid,
            "exception entry flushes all five shadow stages and adjacent RAW history"))
            return false;

        exception_state.set_pc(0x80013000U);
        exception_state.set_next_pc(0x80013004U);
        exception_state.set_in_delay_slot(false);
        exception_state.write_cop0(nemesis::mips::cop0_status,
            nemesis::mips::cop0_status_bev);
        nemesis::mips::raise_exception(
            exception_state, nemesis::mips::ExceptionCode::reserved_instruction);
        if (!require(exception_state.pc() == 0xBFC00180U &&
            exception_state.next_pc() == 0xBFC00184U &&
            exception_state.read_cop0(nemesis::mips::cop0_epc) == 0x80013000U &&
            (exception_state.read_cop0(nemesis::mips::cop0_cause) &
                nemesis::mips::cop0_cause_branch_delay) == 0U &&
            exception_state.read_cop0(nemesis::mips::cop0_bad_vaddr) == 0x00003003U,
            "BEV exception uses boot vector and preserves unrelated BadVAddr"))
            return false;
    }

    {
        // A reserved opcode is fetched and observed before exception
        // publication; exception entry must invalidate that exact record.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t pc = 0x80001500U;
        constexpr std::uint32_t reserved_word = 0xFFFFFFFFU;
        if (!require(memory.write32(pc & 0x1FFFFFFFU, reserved_word) ==
                nemesis::mips::MemoryAccess::success,
                "reserved-opcode fetch fixture setup"))
            return false;
        cpu.set_pc(pc);
        cpu.set_next_pc(pc + 4U);
        if (!require(step_instruction(cpu, memory) == StepResult::exception_taken &&
                ((cpu.read_cop0(nemesis::mips::cop0_cause) >> 2U) & 0x1FU) ==
                    static_cast<std::uint32_t>(
                        nemesis::mips::ExceptionCode::reserved_instruction) &&
                !cpu.cpu_pipeline_state().fetch_result().valid &&
                !cpu.cpu_pipeline_state().stage(
                    nemesis::mips::CpuPipelineStage::decode).valid,
                "reserved-instruction exception consumes fetch observation"))
            return false;
    }

    {
        // A trapping PC breakpoint occurs after the authoritative fetch and
        // RD snapshot, then debug exception entry must flush both records.
        GuestMemory memory{};
        static CpuState cpu{};
        cpu = CpuState{};
        constexpr std::uint32_t pc = 0x80001600U;
        constexpr std::uint32_t instruction = 0x24020001U; // ADDIU v0,r0,1
        if (!require(memory.write32(pc & 0x1FFFFFFFU, instruction) ==
                nemesis::mips::MemoryAccess::success,
                "debug-breakpoint fetch fixture setup"))
            return false;
        cpu.set_pc(pc);
        cpu.set_next_pc(pc + 4U);
        cpu.write_cop0(nemesis::mips::cop0_bpc, pc);
        cpu.write_cop0(nemesis::mips::cop0_bpcm, 0xFFFFFFFFU);
        cpu.write_cop0(nemesis::mips::cop0_dcic,
            nemesis::mips::cop0_dcic_de |
            nemesis::mips::cop0_dcic_pce |
            nemesis::mips::cop0_dcic_kd |
            nemesis::mips::cop0_dcic_tr);
        if (!require(step_instruction(cpu, memory) == StepResult::exception_taken &&
                !cpu.cpu_pipeline_state().fetch_result().valid &&
                !cpu.cpu_pipeline_state().stage(
                    nemesis::mips::CpuPipelineStage::decode).valid &&
                cpu.read_gpr(2U) == 0U,
                "debug breakpoint flushes fetched instruction before execution"))
            return false;
    }

    {
        // A failed authoritative fetch must not publish a decode observation
        // or retain a stale adjacent-instruction relationship.
        GuestMemory missing_instruction_memory{};
        static CpuState fetch_fault_state{};
        fetch_fault_state = CpuState{};
        constexpr std::uint32_t missing_pc = 0x80800000U;
        fetch_fault_state.set_pc(missing_pc);
        fetch_fault_state.set_next_pc(missing_pc + 4U);
        auto& pipeline = fetch_fault_state.cpu_pipeline_state();
        pipeline.last_completed_instruction().valid = true;
        pipeline.last_completed_instruction().successor_pc = missing_pc;
        pipeline.last_completed_instruction().gpr_write_mask = 1U << 6U;
        pipeline.fetch_result() = {
            true, missing_pc, 0x24060001U, 1U};
        for (std::size_t index = 0U;
             index < nemesis::mips::cpu_pipeline_stage_count; ++index) {
            auto& latch = pipeline.stages()[index];
            latch.valid = true;
            latch.instruction_pc = missing_pc + static_cast<std::uint32_t>(index * 4U);
            latch.instruction = 0x24060001U;
        }
        if (!require(step_instruction(fetch_fault_state, missing_instruction_memory) ==
                StepResult::exception_taken &&
                fetch_fault_state.pc() == 0x80000080U &&
                fetch_fault_state.read_cop0(nemesis::mips::cop0_cause) % 128U ==
                    (static_cast<std::uint32_t>(
                        nemesis::mips::ExceptionCode::instruction_bus_error) << 2U) &&
                !pipeline.last_completed_instruction().valid &&
                !pipeline.fetch_result().valid,
                "instruction fetch fault enters exception before decode publication"))
            return false;
        for (const auto& latch : pipeline.stages()) {
            if (!require(!latch.valid,
                    "instruction fetch fault leaves no stale shadow stage"))
                return false;
        }
    }

    {
        auto interrupt_bus = std::make_unique<PsxBus>();
        static CpuState interrupt_state{};
        interrupt_state = CpuState{};
        constexpr std::uint32_t interrupt_pc = 0x80014000U;
        if (!require(interrupt_bus->write32(interrupt_pc, 0x00C72821U) ==
                nemesis::mips::MemoryAccess::success,
                "interrupt RAW-history fixture setup"))
            return false;
        interrupt_state.set_pc(interrupt_pc);
        interrupt_state.set_next_pc(interrupt_pc + 4U);
        interrupt_state.write_cop0(nemesis::mips::cop0_status,
            1U | (1U << 10U));
        auto& interrupt_pipeline = interrupt_state.cpu_pipeline_state();
        auto& interrupt_history = interrupt_pipeline.last_completed_instruction();
        interrupt_history.valid = true;
        interrupt_history.successor_pc = interrupt_pc;
        interrupt_history.gpr_write_mask = 1U << 7U;
        interrupt_history.destination_register = 7U;
        interrupt_pipeline.fetch_result() = {
            true, interrupt_pc, 0x00C72821U, 1U};
        for (std::size_t index = 0U;
             index < nemesis::mips::cpu_pipeline_stage_count; ++index) {
            auto& latch = interrupt_pipeline.stages()[index];
            latch.valid = true;
            latch.instruction_pc = interrupt_pc + static_cast<std::uint32_t>(index * 4U);
            latch.instruction = 0x24070001U;
        }
        interrupt_bus->interrupts().request(1U << 3U);
        interrupt_bus->interrupts().write_mask(1U << 3U);
        if (!require(step_instruction(interrupt_state, *interrupt_bus) ==
                StepResult::exception_taken &&
                interrupt_state.read_cop0(nemesis::mips::cop0_epc) == interrupt_pc &&
                !interrupt_history.valid &&
                !interrupt_pipeline.stage(nemesis::mips::CpuPipelineStage::fetch).valid &&
                !interrupt_pipeline.stage(nemesis::mips::CpuPipelineStage::decode).valid &&
                !interrupt_pipeline.stage(nemesis::mips::CpuPipelineStage::execute).valid &&
                !interrupt_pipeline.stage(nemesis::mips::CpuPipelineStage::memory).valid &&
                !interrupt_pipeline.stage(nemesis::mips::CpuPipelineStage::writeback).valid &&
                !interrupt_pipeline.fetch_result().valid,
                "interrupt entry flushes observer stages before decode publication"))
            return false;
    }

    {
        // A data-bus fault in a real bus-backed branch delay slot must retain
        // the branch PC in EPC and set Cause.BD while entering the exception.
        auto bus = std::make_unique<PsxBus>();
        static CpuState bus_exception_state{};
        bus_exception_state = CpuState{};
        constexpr std::uint32_t branch_pc = 0x80010000U;
        constexpr std::uint32_t delay_slot_pc = branch_pc + 4U;
        if (!require(
                bus->write32(branch_pc, 0x1000003FU) ==
                    nemesis::mips::MemoryAccess::success &&
                bus->write32(delay_slot_pc, 0x8C220000U) ==
                    nemesis::mips::MemoryAccess::success,
                "bus-backed data-bus exception fixture setup"))
            return false;
        bus_exception_state.set_pc(branch_pc);
        bus_exception_state.set_next_pc(delay_slot_pc);
        bus_exception_state.write_gpr(1U, 0x1F800400U);
        if (!require(step_instruction(bus_exception_state, *bus) ==
                StepResult::executed &&
                bus_exception_state.pc() == delay_slot_pc &&
                bus_exception_state.in_delay_slot(),
                "branch schedules bus-backed load delay slot"))
            return false;
        if (!require(step_instruction(bus_exception_state, *bus) ==
                StepResult::exception_taken &&
                bus_exception_state.pc() == 0x80000080U &&
                bus_exception_state.next_pc() == 0x80000084U &&
                bus_exception_state.read_cop0(nemesis::mips::cop0_epc) == branch_pc &&
                (bus_exception_state.read_cop0(nemesis::mips::cop0_cause) &
                    nemesis::mips::cop0_cause_branch_delay) != 0U &&
                (bus_exception_state.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) ==
                    (static_cast<std::uint32_t>(
                        nemesis::mips::ExceptionCode::data_bus_error) << 2U) &&
                !bus_exception_state.in_delay_slot(),
                "bus-backed data-bus exception preserves delay-slot EPC and BD"))
            return false;
    }

    {
        // A misaligned SW in a real branch delay slot must report the
        // effective virtual address and preserve branch-delay exception state.
        GuestMemory alignment_memory{};
        static CpuState alignment_cpu{};
        alignment_cpu = CpuState{};
        constexpr std::uint32_t branch_pc = 0x80018000U;
        constexpr std::uint32_t delay_pc = branch_pc + 4U;
        constexpr std::uint32_t base_address = 0x00001000U;
        constexpr std::uint32_t sentinel = 0xA55AA55AU;
        if (!require(
                alignment_memory.write32(branch_pc, 0x10000002U) ==
                    nemesis::mips::MemoryAccess::success &&
                alignment_memory.write32(delay_pc, 0xAC220001U) ==
                    nemesis::mips::MemoryAccess::success &&
                alignment_memory.write32(base_address, sentinel) ==
                    nemesis::mips::MemoryAccess::success,
                "delay-slot address-error fixture setup"))
            return false;
        alignment_cpu.set_pc(branch_pc);
        alignment_cpu.set_next_pc(delay_pc);
        alignment_cpu.write_gpr(1U, base_address);
        alignment_cpu.write_gpr(2U, 0x12345678U);
        if (!require(step_instruction(alignment_cpu, alignment_memory) ==
                StepResult::executed &&
                alignment_cpu.pc() == delay_pc &&
                alignment_cpu.in_delay_slot(),
                "branch schedules misaligned store delay slot"))
            return false;
        if (!require(step_instruction(alignment_cpu, alignment_memory) ==
                StepResult::exception_taken &&
                alignment_cpu.pc() == 0x80000080U &&
                alignment_cpu.next_pc() == 0x80000084U &&
                alignment_cpu.read_cop0(nemesis::mips::cop0_epc) == branch_pc &&
                (alignment_cpu.read_cop0(nemesis::mips::cop0_cause) &
                    nemesis::mips::cop0_cause_branch_delay) != 0U &&
                (alignment_cpu.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) ==
                    (static_cast<std::uint32_t>(
                        nemesis::mips::ExceptionCode::address_error_store) << 2U) &&
                alignment_cpu.read_cop0(nemesis::mips::cop0_bad_vaddr) ==
                    base_address + 1U,
                "misaligned SW records AdES, effective BadVAddr, EPC and BD"))
            return false;
        std::uint32_t stored_value = 0U;
        if (!require(alignment_memory.read32(base_address, stored_value) ==
                nemesis::mips::MemoryAccess::success &&
                stored_value == sentinel,
                "misaligned delay-slot SW has no memory side effect"))
            return false;
    }

    {
        // AdEL/AdES must identify the exact effective address outside delay
        // slots as well; LH and SH are the aligned halfword operations.
        struct AlignmentCase final {
            std::uint32_t instruction;
            nemesis::mips::ExceptionCode exception;
            const char* label;
            bool store;
        };
        constexpr std::array<AlignmentCase, 2U> cases{{
            {0x84220001U, nemesis::mips::ExceptionCode::address_error_load,
                "misaligned LH records AdEL and BadVAddr", false},
            {0xA4220001U, nemesis::mips::ExceptionCode::address_error_store,
                "misaligned SH records AdES and BadVAddr", true}
        }};
        constexpr std::uint32_t instruction_pc = 0x80018100U;
        constexpr std::uint32_t physical_code = 0x00018100U;
        constexpr std::uint32_t base_address = 0x00001000U;
        constexpr std::uint32_t sentinel = 0x5AA55AA5U;
        for (const auto& test : cases) {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            if (!require(memory.write32(physical_code, test.instruction) ==
                    nemesis::mips::MemoryAccess::success &&
                    memory.write32(base_address, sentinel) ==
                    nemesis::mips::MemoryAccess::success,
                    "standalone halfword address-error fixture setup"))
                return false;
            cpu.set_pc(instruction_pc);
            cpu.set_next_pc(instruction_pc + 4U);
            cpu.write_gpr(1U, base_address);
            cpu.write_gpr(2U, 0x12345678U);
            if (!require(step_instruction(cpu, memory) == StepResult::exception_taken &&
                    cpu.pc() == 0x80000080U &&
                    cpu.read_cop0(nemesis::mips::cop0_epc) == instruction_pc &&
                    (cpu.read_cop0(nemesis::mips::cop0_cause) &
                        nemesis::mips::cop0_cause_branch_delay) == 0U &&
                    (cpu.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) ==
                        (static_cast<std::uint32_t>(test.exception) << 2U) &&
                    cpu.read_cop0(nemesis::mips::cop0_bad_vaddr) ==
                        base_address + 1U,
                    test.label))
                return false;
            std::uint32_t observed = 0U;
            if (!require(memory.read32(base_address, observed) ==
                    nemesis::mips::MemoryAccess::success &&
                    observed == sentinel,
                    test.store
                        ? "misaligned SH has no memory side effect"
                        : "misaligned LH has no memory side effect"))
                return false;
        }
    }

    static CpuState state{};

    state = CpuState{};
    state.set_pc(0x80010000U);
    state.set_next_pc(0x80010004U);

    if (!require(execute_instruction(state, decode(0x24080005U)) == StepResult::executed &&
        state.read_gpr(8U) == 5U && state.pc() == 0x80010004U &&
        state.next_pc() == 0x80010008U, "ADDIU")) return false;

    if (!require(execute_instruction(state, decode(0x01084821U)) == StepResult::executed &&
        state.read_gpr(9U) == 10U, "ADDU")) return false;

    // Keep the shift matrix isolated from the preceding arithmetic
    // sequence so each assertion starts from a known pipeline state.
    static CpuState shift_state{};
    shift_state = CpuState{};
    shift_state.set_pc(0x80011000U);
    shift_state.set_next_pc(0x80011004U);
    shift_state.write_gpr(8U, 0x80000001U);
    shift_state.write_gpr(9U, 33U);
    const auto sll = decode(0x000857C0U);
    if (!require(sll.operation == nemesis::mips::Operation::sll && sll.rs == 0U &&
            sll.rt == 8U && sll.rd == 10U && sll.shift_amount == 31U,
            "SLL decoder extracts rs, rt, rd and shamt")) return false;
    if (!require(execute_instruction(shift_state, sll) ==
            StepResult::executed && shift_state.read_gpr(10U) == 0x80000000U,
            "SLL immediate shift amount 31")) return false;
    if (!require(execute_instruction(shift_state, decode(0x00085FC2U)) ==
            StepResult::executed && shift_state.read_gpr(11U) == 1U,
            "SRL immediate shift amount 31")) return false;
    if (!require(execute_instruction(shift_state, decode(0x000867C3U)) ==
            StepResult::executed && shift_state.read_gpr(12U) == 0xFFFFFFFFU,
            "SRA immediate sign extension")) return false;

    if (!require(execute_instruction(shift_state, decode(0x01285004U)) ==
            StepResult::executed && shift_state.read_gpr(10U) == 2U,
            "SLLV masks shift count to five bits")) return false;
    if (!require(execute_instruction(shift_state, decode(0x01285806U)) ==
            StepResult::executed && shift_state.read_gpr(11U) == 0x40000000U,
            "SRLV masks shift count to five bits")) return false;
    if (!require(execute_instruction(shift_state, decode(0x01286007U)) ==
            StepResult::executed && shift_state.read_gpr(12U) == 0xC0000000U,
            "SRAV preserves sign with variable shift")) return false;

    shift_state.write_gpr(0U, 0xFFFFFFFFU);
    if (!require(execute_instruction(shift_state, decode(0x00004080U)) ==
            StepResult::executed && shift_state.read_gpr(0U) == 0U,
            "shift destination zero remains immutable")) return false;

    // Logical and comparison operations: exercise all R-format bitwise
    // operations, zero-extended logical immediates, and signed/unsigned
    // comparisons at the negative-value boundary.
    static CpuState logical_state{};
    logical_state = CpuState{};
    logical_state.set_pc(0x80011500U);
    logical_state.set_next_pc(0x80011504U);
    logical_state.write_gpr(8U, 0xFFFFFFFFU);
    logical_state.write_gpr(9U, 0x00000001U);
    if (!require(execute_instruction(logical_state, decode(0x01095024U)) ==
            StepResult::executed && logical_state.read_gpr(10U) == 1U,
            "AND computes bitwise intersection")) return false;
    if (!require(execute_instruction(logical_state, decode(0x01095825U)) ==
            StepResult::executed && logical_state.read_gpr(11U) == 0xFFFFFFFFU,
            "OR computes bitwise union")) return false;
    if (!require(execute_instruction(logical_state, decode(0x01096026U)) ==
            StepResult::executed && logical_state.read_gpr(12U) == 0xFFFFFFFEU,
            "XOR computes bitwise difference")) return false;
    if (!require(execute_instruction(logical_state, decode(0x01096827U)) ==
            StepResult::executed && logical_state.read_gpr(13U) == 0U,
            "NOR computes complemented bitwise union")) return false;
    if (!require(execute_instruction(logical_state, decode(0x310E0FF0U)) ==
            StepResult::executed && logical_state.read_gpr(14U) == 0x00000FF0U,
            "ANDI zero-extends its immediate")) return false;
    if (!require(execute_instruction(logical_state, decode(0x350F00F0U)) ==
            StepResult::executed && logical_state.read_gpr(15U) == 0xFFFFFFFFU,
            "ORI zero-extends its immediate")) return false;
    if (!require(execute_instruction(logical_state, decode(0x3910FFFFU)) ==
            StepResult::executed && logical_state.read_gpr(16U) == 0xFFFF0000U,
            "XORI zero-extends its immediate")) return false;
    if (!require(execute_instruction(logical_state, decode(0x0109882AU)) ==
            StepResult::executed && logical_state.read_gpr(17U) == 1U,
            "SLT compares signed negative and positive operands")) return false;
    if (!require(execute_instruction(logical_state, decode(0x0109902BU)) ==
            StepResult::executed && logical_state.read_gpr(18U) == 0U,
            "SLTU compares operands as unsigned")) return false;
    if (!require(execute_instruction(logical_state, decode(0x29110001U)) ==
            StepResult::executed && logical_state.read_gpr(17U) == 1U,
            "SLTI sign-extends and compares signed immediate")) return false;
    if (!require(execute_instruction(logical_state, decode(0x2D120001U)) ==
            StepResult::executed && logical_state.read_gpr(18U) == 0U,
            "SLTIU compares against sign-extended unsigned immediate")) return false;

    // Conditional branch matrix: signed boundaries, equality, target
    // calculation for positive/negative displacements, delay-slot state,
    // and unconditional REGIMM link semantics.
    {
        struct BranchCase final {
            std::uint32_t opcode;
            std::uint32_t rs;
            std::uint32_t rt;
            std::uint32_t rs_value;
            std::uint32_t rt_value;
            std::int16_t displacement;
            bool taken;
            bool link;
            const char* label;
        };
        constexpr std::array<BranchCase, 14U> cases{{
            {0x04U, 8U, 9U, 7U, 7U, 2, true, false, "BEQ equal operands"},
            {0x04U, 8U, 9U, 7U, 8U, 2, false, false, "BEQ unequal operands"},
            {0x05U, 8U, 9U, 7U, 8U, 2, true, false, "BNE unequal operands"},
            {0x05U, 8U, 9U, 7U, 7U, 2, false, false, "BNE equal operands"},
            {0x06U, 8U, 0U, 0U, 0U, 2, true, false, "BLEZ zero boundary"},
            {0x06U, 8U, 0U, 1U, 0U, 2, false, false, "BLEZ positive boundary"},
            {0x06U, 8U, 0U, 0x80000000U, 0U, 2, true, false, "BLEZ negative signed boundary"},
            {0x07U, 8U, 0U, 1U, 0U, 2, true, false, "BGTZ positive boundary"},
            {0x07U, 8U, 0U, 0U, 0U, 2, false, false, "BGTZ zero boundary"},
            {0x07U, 8U, 0U, 0x80000000U, 0U, 2, false, false, "BGTZ negative signed boundary"},
            {0x01U, 8U, 0U, 0x80000000U, 0U, -2, true, false, "BLTZ negative branch displacement"},
            {0x01U, 8U, 1U, 0U, 0U, 2, true, false, "BGEZ zero boundary"},
            {0x01U, 8U, 16U, 1U, 0U, 2, false, true, "BLTZAL not-taken still links"},
            {0x01U, 8U, 17U, 0U, 0U, 2, true, true, "BGEZAL taken links"}
        }};
        constexpr std::uint32_t branch_pc = 0x80011600U;
        for (const auto& test : cases) {
            static CpuState branch_state{};
            branch_state = CpuState{};
            branch_state.set_pc(branch_pc);
            branch_state.set_next_pc(branch_pc + 4U);
            branch_state.write_gpr(8U, test.rs_value);
            branch_state.write_gpr(9U, test.rt_value);
            branch_state.write_gpr(31U, 0xDEADBEEFU);
            const auto instruction_word = (test.opcode << 26U) |
                (test.rs << 21U) | (test.rt << 16U) |
                static_cast<std::uint16_t>(test.displacement);
            const auto result = execute_instruction(branch_state, decode(instruction_word));
            const auto expected_target = branch_pc + 4U +
                (static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(test.displacement)) << 2U);
            if (!require(result == StepResult::executed &&
                    branch_state.pc() == branch_pc + 4U &&
                    branch_state.next_pc() ==
                        (test.taken ? expected_target : branch_pc + 8U) &&
                    branch_state.in_delay_slot() &&
                    branch_state.read_gpr(31U) ==
                        (test.link ? branch_pc + 8U : 0xDEADBEEFU),
                    test.label))
                return false;
        }
    }

    // A branch immediately following a load consumes the old GPR value
    // under the R3000A load-delay rule, even though the load retires at the
    // end of that branch instruction.
    {
        constexpr std::uint32_t code = 0x00018300U;
        constexpr std::uint32_t data = 0x00002300U;
        constexpr std::uint32_t loaded_value = 1U;
        const auto verify_load_branch_dependency = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r1)
                memory.write32(code + 4U, 0x10400002U) !=
                    nemesis::mips::MemoryAccess::success || // BEQ r2, r0, +2
                memory.write32(code + 8U, 0x00000000U) !=
                    nemesis::mips::MemoryAccess::success || // delay-slot NOP
                memory.write32(data, loaded_value) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(0x80018300U);
            cpu.set_next_pc(0x80018304U);
            cpu.write_gpr(1U, data);
            cpu.write_gpr(2U, 0U);
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() || cpu.read_gpr(2U) != 0U)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.in_delay_slot() || cpu.pc() != 0x80018308U ||
                cpu.next_pc() != 0x80018310U ||
                cpu.read_gpr(2U) != loaded_value || cpu.has_pending_load())
                return false;
            return step_instruction(cpu, memory) == StepResult::executed &&
                !cpu.in_delay_slot() && cpu.pc() == 0x80018310U;
        };

        GuestMemory reference_memory{};
        auto bus_memory_heap_1 = std::make_unique<PsxBus>();
        auto& bus_memory = *bus_memory_heap_1;
        if (!require(verify_load_branch_dependency(reference_memory),
                "branch reads pre-load GPR in synchronous reference interpreter") ||
            !require(verify_load_branch_dependency(bus_memory),
                "branch reads pre-load GPR in deferred PsxBus interpreter"))
            return false;
    }

    // MFC0 uses the architectural load-delay slot just like memory loads.
    {
        static CpuState cop0_load_state{};
        cop0_load_state = CpuState{};
        constexpr std::uint32_t cop0_value = 0x12345678U;
        cop0_load_state.set_pc(0x80018400U);
        cop0_load_state.set_next_pc(0x80018404U);
        cop0_load_state.write_cop0(nemesis::mips::cop0_status, cop0_value);
        cop0_load_state.write_gpr(2U, 0xA5A5A5A5U);
        if (!require(execute_instruction(cop0_load_state, decode(0x40026000U)) ==
                StepResult::executed &&
                cop0_load_state.has_pending_load() &&
                cop0_load_state.read_gpr(2U) == 0xA5A5A5A5U,
                "MFC0 schedules a delayed GPR load"))
            return false;
        if (!require(execute_instruction(cop0_load_state, decode(0x00401821U)) ==
                StepResult::executed &&
                cop0_load_state.read_gpr(3U) == 0xA5A5A5A5U &&
                cop0_load_state.read_gpr(2U) == cop0_value &&
                !cop0_load_state.has_pending_load(),
                "instruction after MFC0 observes old GPR before load retirement"))
            return false;
        if (!require(execute_instruction(cop0_load_state, decode(0x00402021U)) ==
                StepResult::executed &&
                cop0_load_state.read_gpr(4U) == cop0_value,
                "subsequent instruction observes retired MFC0 value"))
            return false;
    }

    // MTC0 commits directly to COP0; RFE restores the low status stack.
    {
        static CpuState cop0_write_state{};
        cop0_write_state = CpuState{};
        constexpr std::uint32_t status_value = 0x0000002CU;
        cop0_write_state.set_pc(0x80018420U);
        cop0_write_state.set_next_pc(0x80018424U);
        cop0_write_state.write_gpr(10U, status_value);
        if (!require(execute_instruction(cop0_write_state, decode(0x408A6000U)) ==
                StepResult::executed &&
                cop0_write_state.read_cop0(nemesis::mips::cop0_status) == status_value &&
                !cop0_write_state.has_pending_load(),
                "MTC0 writes Status without a GPR load delay"))
            return false;

        constexpr std::uint32_t rfe_expected =
            (status_value & ~0x0FU) | ((status_value >> 2U) & 0x0FU);
        if (!require(execute_instruction(cop0_write_state, decode(0x42000010U)) ==
                StepResult::executed &&
                cop0_write_state.read_cop0(nemesis::mips::cop0_status) == rfe_expected,
                "RFE restores the previous four-level Status stack"))
            return false;

        static CpuState cause_write_state{};

        cause_write_state = CpuState{};
        cause_write_state.write_cop0(nemesis::mips::cop0_cause, 0x0000A500U);
        cause_write_state.write_gpr(10U, 0x00000300U);
        if (!require(execute_instruction(cause_write_state, decode(0x408A6800U)) ==
                StepResult::executed &&
                cause_write_state.read_cop0(nemesis::mips::cop0_cause) == 0x0000A700U,
                "MTC0 Cause changes only software interrupt pending bits"))
            return false;

        static CpuState read_only_cop0_state{};

        read_only_cop0_state = CpuState{};
        read_only_cop0_state.write_gpr(10U, 0xFFFFFFFFU);
        if (!require(execute_instruction(read_only_cop0_state, decode(0x408A4000U)) ==
                StepResult::executed &&
                execute_instruction(read_only_cop0_state, decode(0x408A7800U)) ==
                    StepResult::executed &&
                read_only_cop0_state.read_cop0(nemesis::mips::cop0_bad_vaddr) == 0U &&
                read_only_cop0_state.read_cop0(15U) == 0U,
                "MTC0 ignores writes to read-only BadVaddr and PRId registers"))
            return false;

        static CpuState user_mode_state{};

        user_mode_state = CpuState{};
        user_mode_state.write_cop0(
            nemesis::mips::cop0_status, nemesis::mips::cop0_status_ku_current);
        user_mode_state.write_gpr(10U, 0xFFFFFFFFU);
        if (!require(execute_instruction(user_mode_state, decode(0x408A6000U)) ==
                StepResult::coprocessor_unusable &&
                user_mode_state.read_cop0(nemesis::mips::cop0_status) ==
                    nemesis::mips::cop0_status_ku_current,
                "user mode cannot execute MTC0"))
            return false;
    }

    state.write_gpr(10U, 0x7FFFFFFFU);
    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    if (!require(execute_instruction(state, decode(0x214A0001U)) ==
            StepResult::arithmetic_overflow &&
        state.read_gpr(10U) == 0x7FFFFFFFU &&
        state.pc() == old_pc && state.next_pc() == old_next_pc, "ADDI overflow")) return false;

    if (!require(execute_instruction(state, decode(0x11080002U)) == StepResult::executed &&
        state.pc() == old_next_pc && state.next_pc() == old_next_pc + 8U &&
        state.in_delay_slot(), "taken BEQ")) return false;

    if (!require(execute_instruction(state, decode(0x240B0007U)) == StepResult::executed &&
        state.read_gpr(11U) == 7U && state.pc() == old_next_pc + 8U &&
        state.next_pc() == old_next_pc + 12U && !state.in_delay_slot(),
        "taken BEQ delay slot")) return false;

    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    state.set_in_delay_slot(true);
    if (!require(execute_instruction(state, decode(0x08000000U)) ==
            StepResult::control_transfer_in_delay_slot &&
        state.pc() == 0x80020000U && state.next_pc() == 0x80020004U,
        "control transfer in delay slot")) return false;

    state.set_in_delay_slot(false);
    state.set_pc(0x80030000U);
    state.set_next_pc(0x80030004U);
    if (!require(execute_instruction(state, decode(0x14000002U)) == StepResult::executed &&
        state.in_delay_slot() && state.next_pc() == 0x80030008U,
        "not-taken BNE")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) == StepResult::executed &&
        state.pc() == 0x80030008U && !state.in_delay_slot(),
        "not-taken BNE delay slot")) return false;

    // R3000A branch-and-link writes $ra even when the branch condition is
    // false. The source register is captured before the unconditional link.
    state.set_pc(0x80031000U);
    state.set_next_pc(0x80031004U);
    state.write_gpr(8U, 1U);
    state.write_gpr(31U, 0xDEADBEEFU);
    if (!require(execute_instruction(state, decode(0x05100002U)) ==
            StepResult::executed &&
        state.read_gpr(31U) == 0x80031008U &&
        state.pc() == 0x80031004U && state.next_pc() == 0x80031008U &&
        state.in_delay_slot(), "not-taken BLTZAL still writes link"))
        return false;

    state.set_in_delay_slot(false);
    state.set_pc(0x80031100U);
    state.set_next_pc(0x80031104U);
    state.write_gpr(8U, 0xFFFFFFFFU);
    state.write_gpr(31U, 0xDEADBEEFU);
    if (!require(execute_instruction(state, decode(0x05110002U)) ==
            StepResult::executed &&
        state.read_gpr(31U) == 0x80031108U &&
        state.pc() == 0x80031104U && state.next_pc() == 0x80031108U &&
        state.in_delay_slot(), "not-taken BGEZAL still writes link"))
        return false;

    // When rs is $ra, the branch condition uses its pre-link value.
    state.set_in_delay_slot(false);
    state.set_pc(0x80031200U);
    state.set_next_pc(0x80031204U);
    state.write_gpr(31U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x07F00002U)) ==
            StepResult::executed &&
        state.read_gpr(31U) == 0x80031208U &&
        state.next_pc() == 0x8003120CU && state.in_delay_slot(),
        "BLTZAL tests old $ra before writing link"))
        return false;
    state.set_in_delay_slot(false);
    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    if (!require(execute_instruction(state, decode(0x0C001234U)) == StepResult::executed &&
        state.read_gpr(31U) == 0x80020008U &&
        state.next_pc() == 0x800048D0U && state.in_delay_slot(), "JAL")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) == StepResult::executed &&
        state.pc() == 0x800048D0U && state.next_pc() == 0x800048D4U,
        "JAL delay slot")) return false;

    // JALR uses the encoded rd field and captures rs before writing the link.
    state.set_pc(0x80021000U);
    state.set_next_pc(0x80021004U);
    state.write_gpr(9U, 0x80051000U);
    state.write_gpr(10U, 0xDEADBEEFU);
    if (!require(execute_instruction(state, decode(0x01205009U)) ==
            StepResult::executed &&
        state.read_gpr(10U) == 0x80021008U &&
        state.next_pc() == 0x80051000U && state.in_delay_slot(),
        "JALR writes encoded rd and branches to captured rs")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) ==
            StepResult::executed &&
        state.pc() == 0x80051000U && !state.in_delay_slot(),
        "JALR delay slot")) return false;

    // When rd aliases rs, the branch target must remain the pre-link value.
    state.set_pc(0x80022000U);
    state.set_next_pc(0x80022004U);
    state.write_gpr(9U, 0x80052000U);
    if (!require(execute_instruction(state, decode(0x01204809U)) ==
            StepResult::executed &&
        state.read_gpr(9U) == 0x80022008U &&
        state.next_pc() == 0x80052000U && state.in_delay_slot(),
        "JALR rd equals rs preserves pre-link branch target")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) ==
            StepResult::executed &&
        state.pc() == 0x80052000U && !state.in_delay_slot(),
        "JALR rd-equals-rs delay slot")) return false;

    // A JALR to $zero still performs the jump but discards the link.
    state.set_pc(0x80023000U);
    state.set_next_pc(0x80023004U);
    state.write_gpr(9U, 0x80053000U);
    if (!require(execute_instruction(state, decode(0x01200009U)) ==
            StepResult::executed &&
        state.read_gpr(0U) == 0U &&
        state.next_pc() == 0x80053000U && state.in_delay_slot(),
        "JALR rd zero branches without changing zero register")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) ==
            StepResult::executed &&
        state.pc() == 0x80053000U && !state.in_delay_slot(),
        "JALR rd-zero delay slot")) return false;

    // JR transfers control without producing a link value.
    state.set_pc(0x80024000U);
    state.set_next_pc(0x80024004U);
    state.write_gpr(9U, 0x80054000U);
    state.write_gpr(31U, 0xCAFEBABEU);
    if (!require(execute_instruction(state, decode(0x01200008U)) ==
            StepResult::executed &&
        state.read_gpr(31U) == 0xCAFEBABEU &&
        state.next_pc() == 0x80054000U && state.in_delay_slot(),
        "JR branches without writing a link")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) ==
            StepResult::executed &&
        state.pc() == 0x80054000U && !state.in_delay_slot(),
        "JR delay slot")) return false;

    // R3000A signed/unsigned multiply and divide update HI/LO.
    state.set_pc(0x80040000U);
    state.set_next_pc(0x80040004U);
    state.write_gpr(8U, 0xFFFFFFF9U); // -7
    state.write_gpr(9U, 3U);
    if (!require(execute_instruction(state, decode(0x01090018U)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 0xFFFFFFEBU, "MULT signed")) return false;
    if (!require(execute_instruction(state, decode(0x01090019U)) ==
            StepResult::executed && state.hi() == 2U &&
            state.lo() == 0xFFFFFFEBU, "MULTU unsigned")) return false;
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 0xFFFFFFFEU, "DIV signed")) return false;
    if (!require(execute_instruction(state, decode(0x0109001BU)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0x55555553U, "DIVU unsigned")) return false;

    // Exercise signed-product boundaries and quotient/remainder sign rules.
    // These cases protect the 64-bit intermediate and truncation-toward-zero
    // behavior independently of the multiply/divide timing model.
    state.write_gpr(8U, 0x80000000U); // INT32_MIN
    state.write_gpr(9U, 0xFFFFFFFFU); // -1
    if (!require(execute_instruction(state, decode(0x01090018U)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0x80000000U, "MULT signed minimum times negative one"))
        return false;

    state.write_gpr(8U, 0x80000000U);
    state.write_gpr(9U, 0x80000000U);
    if (!require(execute_instruction(state, decode(0x01090018U)) ==
            StepResult::executed && state.hi() == 0x40000000U &&
            state.lo() == 0U, "MULT signed minimum squared"))
        return false;

    state.write_gpr(8U, 0xFFFFFFF9U); // -7
    state.write_gpr(9U, 3U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 0xFFFFFFFEU, "DIV signed negative dividend"))
        return false;

    state.write_gpr(8U, 7U);
    state.write_gpr(9U, 0xFFFFFFFCU); // -4
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 3U &&
            state.lo() == 0xFFFFFFFFU, "DIV signed negative divisor"))
        return false;

    state.write_gpr(8U, 0x80000000U); // INT32_MIN
    state.write_gpr(9U, 0xFFFFFFFFU); // -1
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0x80000000U, "DIV signed quotient overflow boundary"))
        return false;

    state.write_gpr(8U, 0xFFFFFFF9U); // -7
    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFF9U &&
            state.lo() == 1U, "DIV negative dividend by zero"))
        return false;

    state.write_gpr(8U, 7U);
    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 7U &&
            state.lo() == 0xFFFFFFFFU, "DIV positive dividend by zero"))
        return false;

    state.write_gpr(8U, 0x87654321U);
    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001BU)) ==
            StepResult::executed && state.hi() == 0x87654321U &&
            state.lo() == 0xFFFFFFFFU, "DIVU dividend by zero"))
        return false;

    state.write_gpr(8U, 0xFFFFFFFFU);
    state.write_gpr(9U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x01090019U)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFEU &&
            state.lo() == 1U, "MULTU maximum operands"))
        return false;

    // Complete the signed DIV sign matrix. The quotient truncates toward
    // zero and the remainder keeps the dividend's sign on R3000A.
    state.write_gpr(8U, 0xFFFFFFF9U); // -7
    state.write_gpr(9U, 0xFFFFFFFDU); // -3
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 2U, "DIV signed negative dividend and divisor"))
        return false;

    state.write_gpr(8U, 7U);
    state.write_gpr(9U, 3U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 1U &&
            state.lo() == 2U, "DIV signed positive dividend and divisor"))
        return false;

    state.write_gpr(8U, 0U);
    state.write_gpr(9U, 0xFFFFFFFDU); // -3
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0U, "DIV signed zero dividend"))
        return false;

    state.write_gpr(8U, 7U);
    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 7U &&
            state.lo() == 0xFFFFFFFFU, "DIV signed positive dividend by zero"))
        return false;

    state.write_gpr(8U, 0xFFFFFFF9U); // Restore -7 after boundary cases.
    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFF9U &&
            state.lo() == 1U, "DIV by zero signed")) return false;
    if (!require(execute_instruction(state, decode(0x0109001BU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFF9U &&
            state.lo() == 0xFFFFFFFFU, "DIVU by zero")) return false;

    state.write_gpr(8U, 0x80000000U);
    state.write_gpr(9U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0x80000000U, "DIV signed overflow")) return false;

    // Signed ADD/ADDI/SUB must trap on both positive and negative
    // overflow boundaries, while leaving the destination and PC untouched.
    state.set_pc(0x80040100U);
    state.set_next_pc(0x80040104U);
    state.write_gpr(1U, 0x7FFFFFFFU);
    state.write_gpr(2U, 1U);
    state.write_gpr(3U, 0xA5A5A5A5U);
    if (!require(execute_instruction(state, decode(0x00221820U)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U &&
            state.pc() == 0x80040100U &&
            state.next_pc() == 0x80040104U,
            "ADD positive signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x80000000U);
    state.write_gpr(2U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x00221820U)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U,
            "ADD negative signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x80000000U);
    state.write_gpr(2U, 1U);
    if (!require(execute_instruction(state, decode(0x00221822U)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U,
            "SUB negative signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x7FFFFFFFU);
    state.write_gpr(2U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x00221822U)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U,
            "SUB positive signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x7FFFFFFFU);
    if (!require(execute_instruction(state, decode(0x20230001U)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U &&
            state.pc() == 0x80040100U &&
            state.next_pc() == 0x80040104U,
            "ADDI positive signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x80000000U);
    if (!require(execute_instruction(state, decode(0x2023FFFFU)) ==
            StepResult::arithmetic_overflow &&
            state.read_gpr(3U) == 0xA5A5A5A5U,
            "ADDI negative signed overflow is non-committing"))
        return false;

    state.write_gpr(1U, 0x7FFFFFFFU);
    state.write_gpr(2U, 0U);
    if (!require(execute_instruction(state, decode(0x00221820U)) ==
            StepResult::executed &&
            state.read_gpr(3U) == 0x7FFFFFFFU,
            "ADD signed maximum boundary does not overflow"))
        return false;

    // Unsigned arithmetic is modulo 2^32 and must not raise the
    // signed-overflow result used by ADD/SUB/ADDI.
    state.write_gpr(1U, 0x7FFFFFFFU);
    state.write_gpr(2U, 1U);
    if (!require(execute_instruction(state, decode(0x00221821U)) ==
            StepResult::executed &&
            state.read_gpr(3U) == 0x80000000U,
            "ADDU wraps across the signed boundary"))
        return false;

    state.write_gpr(1U, 0x80000000U);
    state.write_gpr(2U, 1U);
    if (!require(execute_instruction(state, decode(0x00221823U)) ==
            StepResult::executed &&
            state.read_gpr(3U) == 0x7FFFFFFFU,
            "SUBU wraps across the signed boundary"))
        return false;

    state.write_gpr(1U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x24230001U)) ==
            StepResult::executed &&
            state.read_gpr(3U) == 0U,
            "ADDIU wraps at the unsigned boundary"))
        return false;

    const auto unsupported_pc = state.pc();
    const auto unsupported_next_pc = state.next_pc();
    if (!require(execute_instruction(state, decode(0x8FA80010U)) ==
            StepResult::unsupported_instruction &&
        state.pc() == unsupported_pc && state.next_pc() == unsupported_next_pc,
        "unimplemented load remains unsupported")) return false;

    // Timed execution models the multiply/divide unit running in parallel
    // with ordinary instructions. MFHI/MFLO interlock until the result is ready.
    static CpuState timed_state{};
    timed_state = CpuState{};
    nemesis::mips::GuestMemory timed_memory{};
    constexpr std::uint32_t timed_code = 0xA0020000U; // KSEG1, uncached fetch
    const auto put_instruction = [&timed_memory](std::uint32_t offset,
        std::uint32_t word) {
        return timed_memory.write32(0x00020000U + offset, word) ==
            nemesis::mips::MemoryAccess::success;
    };
    if (!require(put_instruction(0U, 0x01090019U),
        "timed MULTU program setup")) return false;
    for (std::uint32_t i = 0U; i < 6U; ++i) {
        if (!require(put_instruction(4U + i * 4U, 0x00000000U),
            "timed MULTU filler setup")) return false;
    }
    if (!require(put_instruction(28U, 0x00005012U),
        "timed MULTU MFLO setup")) return false;

    timed_state.write_gpr(8U, 0x00000123U);
    timed_state.write_gpr(9U, 0x12345678U);
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 6U,
            "MULTU fast latency class")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 5U,
            "multiply overlaps following instruction")) return false;
    for (std::uint32_t i = 1U; i < 6U; ++i) {
        if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
                StepResult::executed,
                "multiply overlap filler execution")) return false;
    }
    if (!require(timed_state.hilo_busy_cycles() == 0U &&
        nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed &&
        timed_state.read_gpr(10U) ==
            static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(0x12345678U) * 0x123U),
        "MFLO reads multiply result after six overlapping cycles")) return false;

    timed_state.reset();
    timed_state.write_gpr(8U, 0x00100000U);
    timed_state.write_gpr(9U, 3U);
    if (!require(put_instruction(0U, 0x01090018U) &&
        put_instruction(4U, 0x00005012U),
        "timed MULT program setup")) return false;
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 13U,
            "MULT slow signed latency class")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 0U &&
            timed_state.read_gpr(10U) == 0x00300000U,
            "MFLO stalls until slow multiply completes")) return false;

    // Signed MULT latency thresholds are sign-extended ranges, not
    // unsigned magnitude cutoffs. Exercise both sides of each boundary.
    {
        struct MultiplyLatencyCase final {
            std::uint32_t operand;
            std::uint32_t expected_cycles;
        };
        constexpr MultiplyLatencyCase signed_cases[] = {
            {0x000007FFU, 6U}, {0xFFFFF800U, 6U},
            {0x00000800U, 9U}, {0xFFFFF7FFU, 9U},
            {0x000FFFFFU, 9U}, {0xFFF00000U, 9U},
            {0x00100000U, 13U}, {0xFFEFFFFFU, 13U}
        };
        for (const auto& test : signed_cases) {
            timed_state.reset();
            timed_state.write_gpr(8U, test.operand);
            timed_state.write_gpr(9U, 3U);
            timed_state.set_pc(timed_code);
            timed_state.set_next_pc(timed_code + 4U);
            if (!require(put_instruction(0U, 0x01090018U) &&
                nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == test.expected_cycles,
                "signed MULT latency threshold"))
                return false;
        }
    }

    // MULTU uses unsigned thresholds and must not inherit signed sign-extension.
    {
        struct MultiplyLatencyCase final {
            std::uint32_t operand;
            std::uint32_t expected_cycles;
        };
        constexpr MultiplyLatencyCase unsigned_cases[] = {
            {0x000007FFU, 6U}, {0x00000800U, 9U},
            {0x000FFFFFU, 9U}, {0x00100000U, 13U}
        };
        for (const auto& test : unsigned_cases) {
            timed_state.reset();
            timed_state.write_gpr(8U, test.operand);
            timed_state.write_gpr(9U, 3U);
            timed_state.set_pc(timed_code);
            timed_state.set_next_pc(timed_code + 4U);
            if (!require(put_instruction(0U, 0x01090019U) &&
                nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == test.expected_cycles,
                "unsigned MULTU latency threshold"))
                return false;
        }
    }

    // Hardware timing measurements show multiply latency depends on RS,
    // not RT. Use opposite-sized operands to prevent accidental RT-based timing.
    {
        struct MultiplyOperandCase final {
            std::uint32_t instruction;
            std::uint32_t rs;
            std::uint32_t rt;
            std::uint32_t expected_cycles;
        };
        constexpr MultiplyOperandCase cases[] = {
            {0x01090018U, 5U, 0xFFFFFFFFU, 6U},
            {0x01090018U, 0x00100000U, 5U, 13U},
            {0x01090019U, 5U, 0xFFFFFFFFU, 6U},
            {0x01090019U, 0x80000000U, 5U, 13U}
        };
        for (const auto& test : cases) {
            timed_state.reset();
            timed_state.write_gpr(8U, test.rs);
            timed_state.write_gpr(9U, test.rt);
            timed_state.set_pc(timed_code);
            timed_state.set_next_pc(timed_code + 4U);
            if (!require(put_instruction(0U, test.instruction) &&
                nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == test.expected_cycles,
                "multiply latency depends on RS, not RT"))
                return false;
        }
    }

    // DIV/DIVU retain their fixed 36-cycle latency even for a zero divisor.
    {
        constexpr std::uint32_t divide_instructions[] = {
            0x0109001AU, 0x0109001BU
        };
        for (const auto instruction : divide_instructions) {
            timed_state.reset();
            timed_state.write_gpr(8U, 0x80000000U);
            timed_state.write_gpr(9U, 0U);
            timed_state.set_pc(timed_code);
            timed_state.set_next_pc(timed_code + 4U);
            if (!require(put_instruction(0U, instruction) &&
                nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == 36U,
                "divide-by-zero fixed latency"))
                return false;
        }
    }

    // Timed divide-by-zero must publish the architecturally modeled HI/LO
    // values only after the fixed-latency operation completes.
    {
        struct DivideZeroCase final {
            std::uint32_t instruction;
            std::uint32_t expected_hi;
            std::uint32_t expected_lo;
        };
        constexpr DivideZeroCase cases[] = {
            {0x0109001AU, 0xFFFFFFF9U, 1U},
            {0x0109001BU, 0xFFFFFFF9U, 0xFFFFFFFFU}
        };
        for (const auto& test : cases) {
            timed_state.reset();
            timed_state.write_gpr(8U, 0xFFFFFFF9U); // -7 / 0
            timed_state.write_gpr(9U, 0U);
            timed_state.set_pc(timed_code);
            timed_state.set_next_pc(timed_code + 4U);
            if (!require(put_instruction(0U, test.instruction) &&
                put_instruction(4U, 0x00005010U) && // MFHI r10
                put_instruction(8U, 0x00005812U) && // MFLO r11
                nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == 36U,
                "timed divide-by-zero operation starts"))
                return false;
            if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.hilo_busy_cycles() == 0U &&
                timed_state.read_gpr(10U) == test.expected_hi,
                "timed divide-by-zero HI result after interlock"))
                return false;
            if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
                    StepResult::executed &&
                timed_state.read_gpr(11U) == test.expected_lo,
                "timed divide-by-zero LO result after interlock"))
                return false;
        }
    }

    // Signed overflow is defined by the R3000A result convention and must
    // survive the timed HI/LO interlock as well as the untimed interpreter.
    timed_state.reset();
    timed_state.write_gpr(8U, 0x80000000U);
    timed_state.write_gpr(9U, 0xFFFFFFFFU);
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(put_instruction(0U, 0x0109001AU) &&
        put_instruction(4U, 0x00005010U) &&
        put_instruction(8U, 0x00005812U) &&
        nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed &&
        timed_state.hilo_busy_cycles() == 36U &&
        nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed &&
        timed_state.read_gpr(10U) == 0U &&
        nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed &&
        timed_state.read_gpr(11U) == 0x80000000U,
        "timed signed divide overflow result"))
        return false;

    // Mixed-sign signed division must publish both quotient and
    // remainder through the timed HI/LO interlock.
    timed_state.reset();
    timed_state.write_gpr(8U, 7U);
    timed_state.write_gpr(9U, 0xFFFFFFFCU); // -4
    if (!require(put_instruction(0U, 0x0109001AU) &&
        put_instruction(4U, 0x00005010U) && // MFHI r10
        put_instruction(8U, 0x00005812U),   // MFLO r11
        "timed signed division program setup")) return false;
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 36U,
            "timed signed division starts")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 0U &&
            timed_state.read_gpr(10U) == 3U,
            "timed signed division remainder")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed &&
            timed_state.read_gpr(11U) == 0xFFFFFFFFU,
            "timed signed division quotient")) return false;

    timed_state.reset();
    timed_state.write_gpr(8U, 100U);
    timed_state.write_gpr(9U, 7U);
    if (!require(put_instruction(0U, 0x0109001BU) &&
        put_instruction(4U, 0x00005012U),
        "timed DIVU program setup")) return false;
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 36U,
            "DIVU fixed latency")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 0U &&
            timed_state.read_gpr(10U) == 14U,
            "MFLO stalls until division completes")) return false;

    // A newer multiply/divide replaces an operation already in flight.
    timed_state.reset();
    timed_state.write_gpr(8U, 0x00000123U);
    timed_state.write_gpr(9U, 3U);
    if (!require(put_instruction(0U, 0x0109001BU) &&
        put_instruction(4U, 0x01090019U) &&
        put_instruction(8U, 0x00005012U),
        "HI/LO replacement program setup")) return false;
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 36U,
            "first divide starts")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 6U,
            "new multiply replaces busy divide")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.read_gpr(10U) == 0x00000369U &&
            timed_state.hilo_busy_cycles() == 0U,
            "MFLO waits for replacement multiply result")) return false;

    // MTHI/MTLO abort an in-flight operation; partial internal-result
    // side effects documented on hardware are not approximated here.
    timed_state.reset();
    timed_state.write_gpr(8U, 0x00000123U);
    if (!require(put_instruction(0U, 0x0109001BU) &&
        put_instruction(4U, 0x01000011U) &&
        put_instruction(8U, 0x01000013U),
        "HI/LO write-abort program setup")) return false;
    timed_state.write_gpr(9U, 7U);
    timed_state.set_pc(timed_code);
    timed_state.set_next_pc(timed_code + 4U);
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 36U,
            "divide starts before MTHI")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 0U &&
            timed_state.hi() == 0x00000123U,
            "MTHI aborts pending divide")) return false;
    if (!require(nemesis::mips::step_instruction(timed_state, timed_memory) ==
            StepResult::executed && timed_state.hilo_busy_cycles() == 0U &&
            timed_state.lo() == 0x00000123U,
            "MTLO writes LO without waiting")) return false;

    // The PS1 scratchpad is data-only and must not be used as an
    // instruction source through either KUSEG or KSEG0 aliases.
    nemesis::mips::GuestMemory scratchpad_memory{};
    if (!require(scratchpad_memory.write32(0x1F800000U, 0x00000000U) ==
            nemesis::mips::MemoryAccess::success,
            "scratchpad instruction test setup")) return false;
    static CpuState scratchpad_cpu{};
    scratchpad_cpu = CpuState{};
    scratchpad_cpu.set_pc(0x1F800000U);
    scratchpad_cpu.set_next_pc(0x1F800004U);
    if (!require(nemesis::mips::step_instruction(
            scratchpad_cpu, scratchpad_memory) == StepResult::exception_taken &&
        ((scratchpad_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 6U,
        "KUSEG scratchpad instruction fetch raises IBE")) return false;

    scratchpad_cpu.reset();
    scratchpad_cpu.set_pc(0x9F800000U);
    scratchpad_cpu.set_next_pc(0x9F800004U);
    if (!require(nemesis::mips::step_instruction(
            scratchpad_cpu, scratchpad_memory) == StepResult::exception_taken &&
        ((scratchpad_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 6U,
        "KSEG0 scratchpad instruction fetch raises IBE")) return false;

    // step_instruction uses the CPU-owned I-cache. Writes to backing RAM
    // do not snoop/invalidate it; an explicit invalidation exposes new code.
    static CpuState cached_state{};
    cached_state = CpuState{};
    nemesis::mips::GuestMemory cached_memory{};
    if (!require(cached_memory.write32(0x00010000U, 0x24080001U) ==
            nemesis::mips::MemoryAccess::success &&
        cached_memory.write32(0x00010004U, 0x24090002U) ==
            nemesis::mips::MemoryAccess::success &&
        cached_memory.write32(0x00010008U, 0x240A0003U) ==
            nemesis::mips::MemoryAccess::success,
        "instruction-cache integration setup")) return false;
    cached_state.set_pc(0x80010000U);
    cached_state.set_next_pc(0x80010004U);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(8U) == 1U,
            "cached instruction fetch")) return false;
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(9U) == 2U,
            "second instruction from filled cache line")) return false;
    if (!require(cached_memory.write32(0x00010008U, 0x240A0004U) ==
            nemesis::mips::MemoryAccess::success &&
        nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(10U) == 3U,
            "BIOS-normal IBLKSZ refills four words")) return false;
    cached_state.set_pc(0x80010008U);
    cached_state.set_next_pc(0x8001000CU);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(10U) == 3U,
            "four-word cache line retains stale instruction")) return false;
    cached_state.instruction_cache().invalidate(0x80010008U);
    cached_state.set_pc(0x80010008U);
    cached_state.set_next_pc(0x8001000CU);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(10U) == 4U,
            "explicit invalidation reloads modified fourth word")) return false;

    // A miss beginning at word two fills only words two and three.
    // Re-fetch word zero to establish a valid cached copy before testing
    // that a subsequent backing-RAM write does not snoop the I-cache.
    cached_state.set_pc(0x80010000U);
    cached_state.set_next_pc(0x80010004U);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(8U) == 1U,
            "refill first word before non-snooped write")) return false;
    if (!require(cached_memory.write32(0x00010000U, 0x24080003U) ==
            nemesis::mips::MemoryAccess::success,
            "modify cached instruction")) return false;
    cached_state.set_pc(0x80010000U);
    cached_state.set_next_pc(0x80010004U);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(8U) == 1U,
            "instruction cache is not bus-snooped")) return false;

    cached_state.instruction_cache().invalidate(0x80010000U);
    cached_state.set_pc(0x80010000U);
    cached_state.set_next_pc(0x80010004U);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(8U) == 3U,
            "explicit instruction-cache invalidation")) return false;

    if (!require(cached_memory.write32(0x00010000U, 0x24080004U) ==
            nemesis::mips::MemoryAccess::success,
            "modify uncached mirror instruction")) return false;
    cached_state.set_pc(0xA0010000U);
    cached_state.set_next_pc(0xA0010004U);
    if (!require(nemesis::mips::step_instruction(cached_state, cached_memory) ==
            StepResult::executed && cached_state.read_gpr(8U) == 4U,
            "KSEG1 instruction fetch bypasses cache")) return false;

    // The CPU fetch path consumes live BCC state from the PS1 bus.
    auto bcc_bus_heap_2 = std::make_unique<PsxBus>();
    auto& bcc_bus = *bcc_bus_heap_2;
    static CpuState bcc_cpu{};
    bcc_cpu = CpuState{};
    if (!require(bcc_bus.memory().write32(0x00020000U, 0x24080001U) ==
            nemesis::mips::MemoryAccess::success,
            "BCC integration memory setup")) return false;
    bcc_cpu.set_pc(0x80020000U);
    bcc_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(8U) == 1U,
            "BCC-enabled fetch populates I-cache")) return false;
    if (!require(bcc_bus.memory().write32(0x00020000U, 0x24080002U) ==
            nemesis::mips::MemoryAccess::success,
            "modify BCC-cached instruction")) return false;
    bcc_cpu.set_pc(0x80020000U);
    bcc_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(8U) == 1U,
            "BCC-enabled fetch retains cached instruction")) return false;
    std::uint32_t bcc_value = 0U;
    if (!require(bcc_bus.read32(0xFFFE0130U, bcc_value) ==
            nemesis::mips::MemoryAccess::success &&
        bcc_bus.write32(0xFFFE0130U, bcc_value & ~(1U << 11U)) ==
            nemesis::mips::MemoryAccess::success,
            "disable instruction cache through BCC.IS1")) return false;

    bcc_cpu.set_pc(0x80020000U);
    bcc_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(8U) == 2U,
            "BCC.IS1 disables instruction cache on CPU fetch")) return false;


    // The live PS1-bus path routes deferred instruction clocks through the
    // shared scheduler. A cache-miss refill precedes MULT and must not age
    // the newly-started operation; subsequent cached instructions do.
    auto timed_bus_heap_3 = std::make_unique<PsxBus>();
    auto& timed_bus = *timed_bus_heap_3;
    static CpuState timed_bus_cpu{};
    timed_bus_cpu = CpuState{};
    std::uint32_t timed_bus_bcc = 0U;
    if (!require(
            timed_bus.read32(0xFFFE0130U, timed_bus_bcc) ==
                nemesis::mips::MemoryAccess::success &&
            timed_bus.write32(0xFFFE0130U,
                (timed_bus_bcc | (1U << 11U) | (1U << 8U)) & ~(1U << 9U)) ==
                nemesis::mips::MemoryAccess::success,
            "shared-clock test configures four-word I-cache line")) return false;
    constexpr std::uint32_t timed_bus_code = 0x00030000U;
    if (!require(
            timed_bus.memory().write32(timed_bus_code, 0x01090018U) ==
                nemesis::mips::MemoryAccess::success &&
            timed_bus.memory().write32(timed_bus_code + 4U, 0x254A0001U) ==
                nemesis::mips::MemoryAccess::success &&
            timed_bus.memory().write32(timed_bus_code + 8U, 0x254A0001U) ==
                nemesis::mips::MemoryAccess::success &&
            timed_bus.memory().write32(timed_bus_code + 12U, 0x254A0001U) ==
                nemesis::mips::MemoryAccess::success &&
            timed_bus.memory().write32(timed_bus_code + 16U, 0x00005812U) ==
                nemesis::mips::MemoryAccess::success,
            "shared-clock HI/LO bus program setup")) return false;
    timed_bus_cpu.set_pc(0x80030000U);
    timed_bus_cpu.set_next_pc(0x80030004U);
    timed_bus_cpu.write_gpr(8U, 7U);
    timed_bus_cpu.write_gpr(9U, 9U);
    if (!require(
            nemesis::mips::step_instruction(timed_bus_cpu, timed_bus) ==
                StepResult::executed &&
            timed_bus_cpu.hilo_busy_cycles() == 6U,
            "shared clock does not age newly-started MULT during fetch refill"))
        return false;
    for (std::uint32_t i = 0U; i < 3U; ++i) {
        if (!require(
                nemesis::mips::step_instruction(timed_bus_cpu, timed_bus) ==
                    StepResult::executed &&
                timed_bus_cpu.hilo_busy_cycles() == 5U - i,
                "shared clock ages HI/LO on each following cached instruction"))
            return false;
    }
    if (!require(
            nemesis::mips::step_instruction(timed_bus_cpu, timed_bus) ==
                StepResult::executed,
            "shared clock MFLO instruction executes")) return false;
    if (!require(timed_bus_cpu.hilo_busy_cycles() == 0U,
            "shared clock HI/LO interlock reaches completion")) return false;
    if (!require(timed_bus_cpu.read_gpr(11U) == 63U,
            "shared clock MFLO observes completed multiply result")) return false;

    // Production interpreter integration: a cached LW suspends while DMA6
    // owns RAM, then resumes without refetching or committing the load early.
    {
        auto deferred_bus_heap_4 = std::make_unique<PsxBus>();
        auto& deferred_bus = *deferred_bus_heap_4;
        static CpuState deferred_cpu{};
        deferred_cpu = CpuState{};
        constexpr std::uint32_t code = 0x80040000U;
        constexpr std::uint32_t ram_address = 0x80000180U;
        constexpr std::uint32_t expected = 0xD00DFEEDU;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t otc_destination = 0x00003400U;
        if (!require(
                deferred_bus.memory().write32(code, 0x24080001U) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.memory().write32(code + 4U, 0x8C220000U) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.memory().write32(code + 8U, 0x24090007U) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.memory().write32(ram_address, expected) ==
                    nemesis::mips::MemoryAccess::success,
                "deferred interpreter RAM/DMA setup")) return false;
        deferred_cpu.set_pc(code);
        deferred_cpu.set_next_pc(code + 4U);
        deferred_cpu.write_gpr(1U, ram_address);
        deferred_cpu.write_gpr(2U, 0x11223344U);
        if (!require(
                nemesis::mips::step_instruction(deferred_cpu, deferred_bus) ==
                    StepResult::executed && deferred_cpu.pc() == code + 4U,
                "deferred interpreter primes instruction cache")) return false;
        constexpr std::uint32_t timer0 = nemesis::mips::TimerController::base_address;
        deferred_bus.interrupts().write_mask(
            nemesis::mips::TimerController::irq_line_base);
        if (!require(
                deferred_bus.write16(timer0 + 4U,
                    nemesis::mips::TimerController::mode_irq_target |
                    nemesis::mips::TimerController::mode_irq_repeat) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.write16(timer0 + 8U, 1U) ==
                    nemesis::mips::MemoryAccess::success,
                "deferred interpreter arms timer IRQ during DMA wait"))
            return false;

        if (!require(
                deferred_bus.write32(dma_madr, otc_destination) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.write32(dma_bcr, 3U) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.write32(dma_chcr, 0x11000000U) ==
                    nemesis::mips::MemoryAccess::success &&
                deferred_bus.write32(dma_dpcr, 0x08000000U) ==
                    nemesis::mips::MemoryAccess::success &&
                !deferred_bus.cpu_bus_available(),
                "deferred interpreter starts OTC DMA")) return false;

        const auto suspended_pc = deferred_cpu.pc();
        auto deferred_result = nemesis::mips::step_instruction(
            deferred_cpu, deferred_bus);
        std::uint32_t wait_returns = 0U;
        while (deferred_result == StepResult::waiting && wait_returns < 16U) {
            const auto& suspended_fetch =
                deferred_cpu.cpu_pipeline_state().fetch_result();
            if (!require(deferred_cpu.pc() == suspended_pc &&
                    deferred_cpu.read_gpr(2U) == 0x11223344U &&
                    !deferred_cpu.has_pending_load() &&
                    suspended_fetch.valid &&
                    suspended_fetch.instruction_pc == code + 4U &&
                    suspended_fetch.instruction_word == 0x8C220000U &&
                    (deferred_cpu.read_cop0(nemesis::mips::cop0_cause) &
                        (1U << 10U)) != 0U,
                    "suspended load preserves authoritative fetch and synchronizes timer IRQ"))
                return false;
            ++wait_returns;
            deferred_result = nemesis::mips::step_instruction(
                deferred_cpu, deferred_bus);
        }
        if (!require(deferred_result == StepResult::executed &&
                wait_returns != 0U && deferred_cpu.pc() == code + 8U &&
                deferred_cpu.has_pending_load() &&
                deferred_cpu.pending_load_register() == 2U &&
                deferred_cpu.pending_load_value() == expected &&
                deferred_cpu.read_gpr(2U) == 0x11223344U &&
                deferred_cpu.cpu_pipeline_state().fetch_result().valid &&
                deferred_cpu.cpu_pipeline_state().fetch_result().instruction_pc ==
                    code + 4U &&
                deferred_cpu.cpu_pipeline_state().fetch_result().instruction_word ==
                    0x8C220000U &&
                (deferred_cpu.read_cop0(nemesis::mips::cop0_cause) &
                    (1U << 10U)) != 0U,
                "deferred LW retires with timer IRQ synchronized"))
            return false;
        if (!require(nemesis::mips::step_instruction(deferred_cpu, deferred_bus) ==
                StepResult::executed && deferred_cpu.read_gpr(2U) == expected &&
                deferred_cpu.read_gpr(9U) == 7U,
                "deferred LW retires at the following instruction boundary"))
            return false;
    }

    // Merge loads must use the aligned RAM transaction for DMA arbitration,
    // retain their original byte offset, and publish the merged value only
    // after the DMA grant. The following instruction still observes the
    // architectural one-instruction load delay.
    {
        struct DmaMergeCase final {
            std::uint32_t instruction;
            std::uint32_t expected;
            const char* label;
        };
        constexpr std::array<DmaMergeCase, 2U> cases{{
            {0x88220001U, 0x3344CCDDU, "DMA-delayed LWL preserves untouched low lanes"},
            {0x98220002U, 0xAABB1122U, "DMA-delayed LWR preserves untouched high lanes"}
        }};
        constexpr std::uint32_t code = 0x80040800U;
        constexpr std::uint32_t data_address = 0x80000180U;
        constexpr std::uint32_t memory_word = 0x11223344U;
        constexpr std::uint32_t initial_value = 0xAABBCCDDU;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t otc_destination = 0x00003400U;
        for (const auto& test_case : cases) {
            auto dma_bus_heap_5 = std::make_unique<PsxBus>();
            auto& dma_bus = *dma_bus_heap_5;
            static CpuState dma_cpu{};
            dma_cpu = CpuState{};
            if (!require(
                    dma_bus.memory().write32(code, 0x24080001U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(code + 4U, test_case.instruction) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(code + 8U, 0x00401821U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(data_address, memory_word) ==
                        nemesis::mips::MemoryAccess::success,
                    "DMA merge-load fixture setup")) return false;
            dma_cpu.set_pc(code);
            dma_cpu.set_next_pc(code + 4U);
            dma_cpu.write_gpr(1U, data_address);
            dma_cpu.write_gpr(2U, initial_value);
            if (!require(
                    nemesis::mips::step_instruction(dma_cpu, dma_bus) ==
                        StepResult::executed &&
                    dma_cpu.pc() == code + 4U,
                    "DMA merge-load primes instruction cache")) return false;
            if (!require(
                    dma_bus.write32(dma_madr, otc_destination) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_bcr, 3U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_chcr, 0x11000000U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_dpcr, 0x08000000U) ==
                        nemesis::mips::MemoryAccess::success &&
                    !dma_bus.cpu_bus_available(),
                    "DMA merge-load starts OTC bus ownership")) return false;

            auto result = nemesis::mips::step_instruction(dma_cpu, dma_bus);
            std::uint32_t waits = 0U;
            while (result == StepResult::waiting && waits < 16U) {
                if (!require(dma_cpu.pc() == code + 4U &&
                        dma_cpu.read_gpr(2U) == initial_value &&
                        !dma_cpu.has_pending_load(),
                        "DMA-suspended merge load has no early architectural effect"))
                    return false;
                ++waits;
                result = nemesis::mips::step_instruction(dma_cpu, dma_bus);
            }
            if (!require(result == StepResult::executed && waits != 0U &&
                    dma_cpu.pc() == code + 8U &&
                    dma_cpu.has_pending_load() &&
                    dma_cpu.pending_load_register() == 2U &&
                    dma_cpu.pending_load_value() == test_case.expected &&
                    dma_cpu.read_gpr(2U) == initial_value,
                    test_case.label)) return false;
            if (!require(
                    nemesis::mips::step_instruction(dma_cpu, dma_bus) ==
                        StepResult::executed &&
                    dma_cpu.read_gpr(3U) == initial_value &&
                    dma_cpu.read_gpr(2U) == test_case.expected &&
                    !dma_cpu.has_pending_load(),
                    "DMA merge result retires at the following instruction boundary"))
                return false;
        }
    }

    // Cross-product: a merge load is suspended by DMA while a prior LW to
    // the same GPR is still in the R3000A load shadow. The suspended merge
    // must not retire or overwrite that shadow until its aligned RAM read is
    // granted; after resumption it must use the prior LW value as its merge
    // base and preserve the ordinary load-delay boundary.
    {
        struct DmaShadowMergeCase final {
            std::uint32_t instruction;
            std::uint32_t expected;
            const char* label;
        };
        constexpr std::array<DmaShadowMergeCase, 2U> cases{{
            {0x88A20001U, 0x3344CCDDU,
                "DMA-delayed LWL forwards the prior pending LW as merge base"},
            {0x98A20002U, 0xAABB1122U,
                "DMA-delayed LWR forwards the prior pending LW as merge base"}
        }};
        constexpr std::uint32_t code = 0x80040C00U;
        constexpr std::uint32_t prior_data = 0x800001C0U;
        constexpr std::uint32_t merge_data = 0x800001D0U;
        constexpr std::uint32_t prior_value = 0xAABBCCDDU;
        constexpr std::uint32_t merge_word = 0x11223344U;
        constexpr std::uint32_t initial_value = 0x55667788U;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t otc_destination = 0x00003600U;

        for (const auto& test_case : cases) {
            auto dma_bus_heap_6 = std::make_unique<PsxBus>();
            auto& dma_bus = *dma_bus_heap_6;
            static CpuState dma_cpu{};
            dma_cpu = CpuState{};
            if (!require(
                    dma_bus.memory().write32(code, 0x24080001U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(code + 4U, 0x8C220000U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(code + 8U, test_case.instruction) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(code + 12U, 0x00401821U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(prior_data, prior_value) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.memory().write32(merge_data, merge_word) ==
                        nemesis::mips::MemoryAccess::success,
                    "DMA load-shadow merge fixture setup")) return false;

            dma_cpu.set_pc(code);
            dma_cpu.set_next_pc(code + 4U);
            dma_cpu.write_gpr(1U, prior_data);
            dma_cpu.write_gpr(2U, initial_value);
            dma_cpu.write_gpr(5U, merge_data);
            if (!require(
                    nemesis::mips::step_instruction(dma_cpu, dma_bus) ==
                        StepResult::executed &&
                    dma_cpu.pc() == code + 4U,
                    "DMA load-shadow merge primes instruction cache")) return false;
            if (!require(
                    nemesis::mips::step_instruction(dma_cpu, dma_bus) ==
                        StepResult::executed &&
                    dma_cpu.pc() == code + 8U &&
                    dma_cpu.has_pending_load() &&
                    dma_cpu.pending_load_register() == 2U &&
                    dma_cpu.pending_load_value() == prior_value &&
                    dma_cpu.read_gpr(2U) == initial_value,
                    "prior LW is pending before DMA-delayed merge")) return false;

            if (!require(
                    dma_bus.write32(dma_madr, otc_destination) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_bcr, 3U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_chcr, 0x11000000U) ==
                        nemesis::mips::MemoryAccess::success &&
                    dma_bus.write32(dma_dpcr, 0x08000000U) ==
                        nemesis::mips::MemoryAccess::success &&
                    !dma_bus.cpu_bus_available(),
                    "DMA load-shadow merge starts OTC bus ownership")) return false;

            auto result = nemesis::mips::step_instruction(dma_cpu, dma_bus);
            std::uint32_t waits = 0U;
            while (result == StepResult::waiting && waits < 16U) {
                if (!require(dma_cpu.pc() == code + 8U &&
                        dma_cpu.read_gpr(2U) == initial_value &&
                        dma_cpu.has_pending_load() &&
                        dma_cpu.pending_load_register() == 2U &&
                        dma_cpu.pending_load_value() == prior_value,
                        "DMA wait preserves the older pending LW without early retirement"))
                    return false;
                ++waits;
                result = nemesis::mips::step_instruction(dma_cpu, dma_bus);
            }
            if (!require(result == StepResult::executed && waits != 0U &&
                    dma_cpu.pc() == code + 12U &&
                    dma_cpu.has_pending_load() &&
                    dma_cpu.pending_load_register() == 2U &&
                    dma_cpu.pending_load_value() == test_case.expected &&
                    dma_cpu.read_gpr(2U) == prior_value,
                    test_case.label)) return false;
            if (!require(
                    nemesis::mips::step_instruction(dma_cpu, dma_bus) ==
                        StepResult::executed &&
                    dma_cpu.read_gpr(3U) == prior_value &&
                    dma_cpu.read_gpr(2U) == test_case.expected &&
                    !dma_cpu.has_pending_load(),
                    "DMA-resumed merge preserves the following load-delay boundary"))
                return false;
        }
    }

    // Production deferred-load adapter must retire the FIFO prefix through
    // the newest store in the read's 64-byte region, including older stores
    // from intervening regions, while leaving later unrelated stores queued.
    {
        auto ordered_bus_heap_7 = std::make_unique<PsxBus>();
        auto& ordered_bus = *ordered_bus_heap_7;
        static CpuState ordered_cpu{};
        ordered_cpu = CpuState{};
        constexpr std::uint32_t code = 0x80041000U;
        constexpr std::uint32_t target = 0x80000180U;
        constexpr std::uint32_t queued_value = 0xD00DFEEDU;
        constexpr std::uint32_t same_region_address = 0x000001A0U;
        constexpr std::uint32_t intervening_address = 0x00000300U;
        constexpr std::uint32_t trailing_address = 0x00000400U;
        constexpr std::uint32_t same_region_value = 0xA1B2C3D4U;
        constexpr std::uint32_t intervening_value = 0x55667788U;
        constexpr std::uint32_t trailing_value = 0xCAFEBABEU;
        if (!require(
                ordered_bus.memory().write32(code, 0x8C220000U) ==
                    nemesis::mips::MemoryAccess::success &&
                ordered_bus.memory().write32(target, 0x11223344U) ==
                    nemesis::mips::MemoryAccess::success,
                "production W-buffer read-ordering fixture setup")) return false;
        ordered_cpu.set_pc(code);
        ordered_cpu.set_next_pc(code + 4U);
        ordered_cpu.write_gpr(1U, target);
        if (!require(
                ordered_cpu.write_queue().enqueue(0x00000180U, queued_value) &&
                ordered_cpu.write_queue().enqueue(
                    intervening_address, intervening_value) &&
                ordered_cpu.write_queue().enqueue(
                    same_region_address, same_region_value) &&
                ordered_cpu.write_queue().enqueue(
                    trailing_address, trailing_value) &&
                ordered_cpu.write_queue().size() == 4U,
                "production W-buffer FIFO-prefix fixture")) return false;
        if (!require(
                nemesis::mips::step_instruction(ordered_cpu, ordered_bus) ==
                    StepResult::executed,
                "production RAM load completes after W-buffer ordering")) return false;
        std::uint32_t committed_value = 0U;
        std::uint32_t intervening_committed = 0U;
        std::uint32_t same_region_committed = 0U;
        const auto* remaining = ordered_cpu.write_queue().front();
        if (!require(
                ordered_bus.read32(target, committed_value) ==
                    nemesis::mips::MemoryAccess::success &&
                ordered_bus.read32(intervening_address, intervening_committed) ==
                    nemesis::mips::MemoryAccess::success &&
                ordered_bus.read32(same_region_address, same_region_committed) ==
                    nemesis::mips::MemoryAccess::success &&
                committed_value == queued_value &&
                intervening_committed == intervening_value &&
                same_region_committed == same_region_value &&
                ordered_cpu.has_pending_load() &&
                ordered_cpu.pending_load_register() == 2U &&
                ordered_cpu.pending_load_value() == queued_value &&
                ordered_cpu.write_queue().size() == 1U &&
                remaining != nullptr &&
                remaining->address == trailing_address,
                "production W-buffer retires exact FIFO prefix through region"))
            return false;
    }

    // KSEG1 reads bypass the selective 64-byte ordering rule and must
    // retire the complete four-entry CPU W-buffer before the RAM sample.
    {
        auto uncached_bus_heap_8 = std::make_unique<PsxBus>();
        auto& uncached_bus = *uncached_bus_heap_8;
        static CpuState uncached_cpu{};
        uncached_cpu = CpuState{};
        constexpr std::uint32_t code = 0x80041100U;
        constexpr std::uint32_t target = 0xA0000180U;
        constexpr std::uint32_t expected = 0x76543210U;
        constexpr std::array<std::array<std::uint32_t, 2U>, 4U> queued{{
            {{0x00000180U, 0x11111111U}},
            {{0x00000300U, 0x22222222U}},
            {{0x000001A0U, 0x33333333U}},
            {{0x00000400U, 0x44444444U}}
        }};
        if (!require(
                uncached_bus.memory().write32(code, 0x8C220000U) ==
                    nemesis::mips::MemoryAccess::success &&
                uncached_bus.memory().write32(0x00000180U, expected) ==
                    nemesis::mips::MemoryAccess::success,
                "production KSEG1 W-buffer fixture setup")) return false;
        uncached_cpu.set_pc(code);
        uncached_cpu.set_next_pc(code + 4U);
        uncached_cpu.write_gpr(1U, target);
        for (const auto& entry : queued) {
            if (!require(uncached_cpu.write_queue().enqueue(
                    entry[0], entry[1]),
                    "production KSEG1 W-buffer enqueue")) return false;
        }
        if (!require(
                uncached_cpu.write_queue().size() == 4U &&
                nemesis::mips::step_instruction(uncached_cpu, uncached_bus) ==
                    StepResult::executed,
                "production KSEG1 LW completes after full W-buffer drain"))
            return false;
        std::uint32_t sampled = 0U;
        const auto& ledger = uncached_cpu.cpu_shared_clock_scheduler().ledger();
        if (!require(
                uncached_bus.read32(0x00000180U, sampled) ==
                    nemesis::mips::MemoryAccess::success &&
                sampled == queued[0][1] &&
                uncached_cpu.write_queue().empty() &&
                uncached_cpu.has_pending_load() &&
                uncached_cpu.pending_load_register() == 2U &&
                uncached_cpu.pending_load_value() == queued[0][1] &&
                ledger.total_cycles >= 5U,
                "production KSEG1 read drains all four FIFO entries before sampling"))
            return false;
    }

    // Every implemented load opcode also traverses the production
    // bus-backed interpreter path. Compare its immediate retirement against
    // the synchronous reference, including a prior delayed load and a delay
    // slot case; LWR uses the KSEG0 scratchpad alias.
    {
        struct ProductionLoadCase final {
            std::uint32_t instruction{};
            std::uint32_t expected_offset{};
            bool delay_slot{};
        };
        constexpr std::array<ProductionLoadCase, 7U> cases{{
            {0x80220000U, 0U, false}, // LB
            {0x90220000U, 0U, false}, // LBU
            {0x84220000U, 0U, false}, // LH
            {0x94220000U, 0U, false}, // LHU
            {0x8C220000U, 0U, false}, // LW
            {0x88220001U, 1U, false}, // LWL
            {0x98220002U, 2U, true}   // LWR + delay slot
        }};
        constexpr std::uint32_t code = 0xA0009000U;
        constexpr std::uint32_t word = 0x80F1FEEDU;
        constexpr std::uint32_t prior_load = 0xAABBCCDDU;
        constexpr std::uint32_t destination_before = 0x55667788U;
        for (const auto& test_case : cases) {
            // Exercise every load encoding against both main RAM and scratchpad.
            // Run each load encoding against both the main-RAM and scratchpad aliases.
            constexpr std::array<std::uint32_t, 2U> bases{
                0x80000200U, 0x9F800100U};
            for (std::size_t base_index = 0U; base_index < bases.size(); ++base_index) {
                if (base_index != 0U && bases[base_index] == bases[0U])
                    continue;
                const auto base = bases[base_index];
                auto scheduled_bus_heap_9 = std::make_unique<PsxBus>();
                auto& scheduled_bus = *scheduled_bus_heap_9;
                auto reference_bus_heap_10 = std::make_unique<PsxBus>();
                auto& reference_bus = *reference_bus_heap_10;
                static CpuState scheduled_cpu{};
                scheduled_cpu = CpuState{};
                static CpuState reference_cpu{};
                reference_cpu = CpuState{};
                const auto address = base + test_case.expected_offset;
                const auto next_pc = test_case.delay_slot ? 0x8000A000U : code + 4U;
                if (!require(
                        scheduled_bus.write32(code, test_case.instruction) ==
                            nemesis::mips::MemoryAccess::success &&
                        reference_bus.write32(code, test_case.instruction) ==
                            nemesis::mips::MemoryAccess::success &&
                        scheduled_bus.write32(base, word) ==
                            nemesis::mips::MemoryAccess::success &&
                        reference_bus.write32(base, word) ==
                            nemesis::mips::MemoryAccess::success,
                        "production load opcode fixture setup")) return false;
                for (auto* cpu : {&scheduled_cpu, &reference_cpu}) {
                    cpu->set_pc(code);
                    cpu->set_next_pc(next_pc);
                    cpu->set_in_delay_slot(test_case.delay_slot);
                    cpu->write_gpr(1U, base);
                    cpu->write_gpr(2U, destination_before);
                    cpu->schedule_load(7U, prior_load);
                }
                const auto decoded = decode(test_case.instruction);
                if (!require(
                        nemesis::mips::step_instruction(scheduled_cpu, scheduled_bus) ==
                            StepResult::executed &&
                        execute_instruction(reference_cpu, decoded, reference_bus) ==
                            StepResult::executed,
                        "production load opcode executes")) return false;
                const auto expected_cycles = reference_bus.cpu_load_cycles(address);
                reference_bus.advance_cpu_cycles(expected_cycles);
                if (!require(
                        scheduled_cpu.pc() == reference_cpu.pc() &&
                        scheduled_cpu.next_pc() == reference_cpu.next_pc() &&
                        scheduled_cpu.in_delay_slot() == reference_cpu.in_delay_slot() &&
                        scheduled_cpu.has_pending_load() == reference_cpu.has_pending_load() &&
                        scheduled_cpu.pending_load_register() ==
                            reference_cpu.pending_load_register() &&
                        scheduled_cpu.pending_load_value() == reference_cpu.pending_load_value() &&
                        scheduled_cpu.read_gpr(7U) == prior_load &&
                        scheduled_cpu.pending_load_register() == 2U &&
                        scheduled_cpu.cpu_internal_memory_load_execution().instruction.phase ==
                            nemesis::mips::CpuInstructionContinuationPhase::idle &&
                        scheduled_cpu.cpu_shared_clock_scheduler().ledger().total_cycles ==
                            expected_cycles,
                        "production load retirement matches synchronous pipeline"))
                    return false;
                for (std::uint32_t reg = 0U; reg < 32U; ++reg) {
                    if (!require(scheduled_cpu.read_gpr(reg) == reference_cpu.read_gpr(reg),
                            "production load GPR differential")) return false;
                }
                std::uint16_t scheduled_timer = 0U;
                std::uint16_t reference_timer = 0U;
                if (!require(
                        scheduled_bus.read16(0x1F801100U, scheduled_timer) ==
                            nemesis::mips::MemoryAccess::success &&
                        reference_bus.read16(0x1F801100U, reference_timer) ==
                            nemesis::mips::MemoryAccess::success &&
                        scheduled_timer == reference_timer,
                        "production load shared-clock differential")) return false;
            }
        }
    }

    // LOCK and INV are cache-maintenance controls only while IsC is set.
    // With normal execution they must not disturb a resident I-cache line.
    if (!require(bcc_bus.write32(0xFFFE0130U, bcc_value | 0x3U) ==
            nemesis::mips::MemoryAccess::success,
            "set BCC LOCK/INV outside cache isolation")) return false;
    if (!require(bcc_bus.memory().write32(0x00020000U, 0x24080005U) ==
            nemesis::mips::MemoryAccess::success,
            "modify instruction while LOCK/INV are set")) return false;
    bcc_cpu.set_pc(0x80020000U);
    bcc_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(8U) == 1U,
            "LOCK/INV are inert outside cache isolation")) return false;
    if (!require(bcc_bus.write32(0xFFFE0130U, bcc_value) ==
            nemesis::mips::MemoryAccess::success,
            "restore BCC after LOCK/INV check")) return false;
    if (!require(bcc_bus.memory().write32(0x00020000U, 0x24080002U) ==
            nemesis::mips::MemoryAccess::success,
            "restore backing instruction after LOCK/INV check")) return false;

    // IBLKSZ=0 limits a word-zero miss to two words; a later
    // access to word two fills the remaining pair rather than using stale RAM.
    if (!require(bcc_bus.write32(0xFFFE0130U,
            (bcc_value | (1U << 11U)) & ~(3U << 8U)) ==
            nemesis::mips::MemoryAccess::success,
            "enable BCC with two-word refill")) return false;
    if (!require(bcc_bus.memory().write32(0x00020010U, 0x24090001U) ==
            nemesis::mips::MemoryAccess::success &&
        bcc_bus.memory().write32(0x00020014U, 0x240A0002U) ==
            nemesis::mips::MemoryAccess::success &&
        bcc_bus.memory().write32(0x00020018U, 0x240B0003U) ==
            nemesis::mips::MemoryAccess::success,
        "two-word BCC refill memory setup")) return false;
    bcc_cpu.set_pc(0x80020010U);
    bcc_cpu.set_next_pc(0x80020014U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(9U) == 1U,
            "two-word BCC first instruction")) return false;
    if (!require(bcc_bus.memory().write32(0x00020018U, 0x240B0004U) ==
            nemesis::mips::MemoryAccess::success,
            "modify instruction outside two-word refill")) return false;
    bcc_cpu.set_pc(0x80020018U);
    bcc_cpu.set_next_pc(0x8002001CU);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(11U) == 4U,
            "BCC two-word refill fetches missing second pair")) return false;


    // BIOS-style cache maintenance uses Status.IsC and BCC.TAG through SW.
    if (!require(bcc_bus.write32(0xFFFE0130U, bcc_value | (1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
            "enable BCC.TAG for isolated cache maintenance")) return false;
    if (!require(bcc_bus.memory().write32(0x00020030U, 0xAD200000U) ==
            nemesis::mips::MemoryAccess::success,
            "isolated cache maintenance SW setup")) return false;
    bcc_cpu.write_gpr(9U, 0x00020000U);
    bcc_cpu.write_cop0(12U, 1U << 16U);
    bcc_cpu.set_pc(0xA0020030U);
    bcc_cpu.set_next_pc(0xA0020034U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed,
            "SW routes to I-cache tag storage while isolated")) return false;
    std::uint32_t isolated_tag_state = 0U;
    if (!require(bcc_cpu.instruction_cache().isolated_read(
            0x00020000U, true, isolated_tag_state) &&
            (isolated_tag_state & 0x0FU) == 0U,
            "isolated SW clears instruction-cache valid bits")) return false;
    bcc_cpu.write_cop0(12U, 0U);
    if (!require(bcc_bus.write32(0xFFFE0130U, bcc_value & ~(1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
            "disable BCC.TAG after isolated tag write")) return false;
    bcc_cpu.set_pc(0x80020000U);
    bcc_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(bcc_cpu, bcc_bus) ==
            StepResult::executed && bcc_cpu.read_gpr(8U) == 2U,
            "isolated TAG write invalidates cached instruction")) return false;

    // DMA writes to RAM do not snoop the CPU I-cache. A BIOS-style
    // isolated TAG write is required before newly transferred code is visible.
    auto dma_cache_bus_heap_11 = std::make_unique<PsxBus>();
    auto& dma_cache_bus = *dma_cache_bus_heap_11;
    static CpuState dma_cache_cpu{};
    dma_cache_cpu = CpuState{};
    if (!require(dma_cache_bus.memory().write32(0x00040000U, 0x24080001U) ==
            nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.memory().write32(0x00040030U, 0xAD200000U) ==
            nemesis::mips::MemoryAccess::success,
        "DMA/I-cache coherence test setup")) return false;
    dma_cache_cpu.set_pc(0x80040000U);
    dma_cache_cpu.set_next_pc(0x80040004U);
    if (!require(nemesis::mips::step_instruction(dma_cache_cpu, dma_cache_bus) ==
            StepResult::executed && dma_cache_cpu.read_gpr(8U) == 1U,
            "DMA/I-cache test primes cached instruction")) return false;

    std::uint32_t dma_dpcr = 0U;
    if (!require(dma_cache_bus.read32(nemesis::mips::DmaController::dpcr_address,
            dma_dpcr) == nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.write32(nemesis::mips::DmaController::dpcr_address,
            dma_dpcr | (1U << 27U)) == nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.write32(nemesis::mips::DmaController::channel_base + 0x60U,
            0x00040000U) == nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.write32(nemesis::mips::DmaController::channel_base + 0x64U,
            1U) == nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.write32(nemesis::mips::DmaController::channel_base + 0x68U,
            (1U << 24U) | (1U << 28U)) == nemesis::mips::MemoryAccess::success,
        "OTC DMA starts over cached instruction")) return false;
    dma_cache_bus.advance_cpu_cycles(4U); // Three startup clocks, then the first OTC word grant.
    std::uint32_t dma_written_instruction = 0U;
    if (!require(dma_cache_bus.memory().read32(0x00040000U,
            dma_written_instruction) == nemesis::mips::MemoryAccess::success &&
        dma_written_instruction == 0x00FFFFFFU,
        "OTC DMA updates instruction backing RAM")) return false;
    dma_cache_cpu.set_pc(0x80040000U);
    dma_cache_cpu.set_next_pc(0x80040004U);
    if (!require(nemesis::mips::step_instruction(dma_cache_cpu, dma_cache_bus) ==
            StepResult::executed && dma_cache_cpu.read_gpr(8U) == 1U,
            "DMA write leaves resident I-cache line stale")) return false;

    std::uint32_t dma_bcc = 0U;
    if (!require(dma_cache_bus.read32(0xFFFE0130U, dma_bcc) ==
            nemesis::mips::MemoryAccess::success &&
        dma_cache_bus.write32(0xFFFE0130U, dma_bcc | (1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
        "DMA/I-cache test enables TAG mode")) return false;
    dma_cache_cpu.write_cop0(12U, 1U << 16U);
    dma_cache_cpu.write_gpr(9U, 0x00040000U);
    dma_cache_cpu.set_pc(0xA0040030U);
    dma_cache_cpu.set_next_pc(0xA0040034U);
    if (!require(nemesis::mips::step_instruction(dma_cache_cpu, dma_cache_bus) ==
            StepResult::executed,
            "BIOS isolated store invalidates DMA-updated cache line")) return false;
    dma_cache_cpu.write_cop0(12U, 0U);
    if (!require(dma_cache_bus.write32(0xFFFE0130U, dma_bcc & ~(1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
        "DMA/I-cache test disables TAG mode")) return false;
    dma_cache_cpu.set_pc(0x80040000U);
    dma_cache_cpu.set_next_pc(0x80040004U);
    if (!require(nemesis::mips::step_instruction(dma_cache_cpu, dma_cache_bus) ==
            StepResult::exception_taken &&
        ((dma_cache_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 10U,
        "invalidated cache fetch observes DMA-written reserved instruction")) return false;

    // Exercise the complete BIOS-style I-cache flush through real interpreted SW
    // instructions: first clear all 256 TAG entries, then clear all 1024 code words.
    auto flush_bus_heap_12 = std::make_unique<PsxBus>();
    auto& flush_bus = *flush_bus_heap_12;
    static CpuState flush_cpu{};
    flush_cpu = CpuState{};
    constexpr std::uint32_t flush_code = 0xA0030030U; // KSEG1: never fetched from I-cache
    if (!require(flush_bus.memory().write32(0x00030000U, 0x24080001U) ==
            nemesis::mips::MemoryAccess::success &&
        flush_bus.memory().write32(0x00030030U, 0xAD200000U) ==
            nemesis::mips::MemoryAccess::success,
        "BIOS flush interpreter program setup")) return false;
    flush_cpu.set_pc(0x80030000U);
    flush_cpu.set_next_pc(0x80030004U);
    if (!require(nemesis::mips::step_instruction(flush_cpu, flush_bus) ==
            StepResult::executed && flush_cpu.read_gpr(8U) == 1U,
            "BIOS flush test primes I-cache")) return false;
    if (!require(flush_bus.memory().write32(0x00030000U, 0x24080002U) ==
            nemesis::mips::MemoryAccess::success,
        "BIOS flush test modifies backing RAM")) return false;
    flush_cpu.set_pc(0x80030000U);
    flush_cpu.set_next_pc(0x80030004U);
    if (!require(nemesis::mips::step_instruction(flush_cpu, flush_bus) ==
            StepResult::executed && flush_cpu.read_gpr(8U) == 1U,
            "BIOS flush test confirms stale cached instruction")) return false;

    std::uint32_t flush_bcc = 0U;
    if (!require(flush_bus.read32(0xFFFE0130U, flush_bcc) ==
            nemesis::mips::MemoryAccess::success &&
        flush_bus.write32(0xFFFE0130U, flush_bcc | (1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
        "BIOS flush enables TAG mode")) return false;
    flush_cpu.write_cop0(12U, 1U << 16U); // Status.IsC
    for (std::uint32_t address = 0U; address < 0x1000U; address += 16U) {
        flush_cpu.write_gpr(9U, address);
        flush_cpu.set_pc(flush_code);
        flush_cpu.set_next_pc(flush_code + 4U);
        if (nemesis::mips::step_instruction(flush_cpu, flush_bus) !=
                StepResult::executed) {
            std::cerr << "[FAIL] MIPS interpreter: BIOS TAG sweep at 0x"
                << std::hex << address << std::dec << std::endl;
            return false;
        }
    }

    if (!require(flush_bus.write32(0xFFFE0130U, flush_bcc & ~(1U << 2U)) ==
            nemesis::mips::MemoryAccess::success,
            "BIOS flush switches from TAG to code SRAM")) return false;
    for (std::uint32_t address = 0U; address < 0x1000U; address += 4U) {
        flush_cpu.write_gpr(9U, address);
        flush_cpu.set_pc(flush_code);
        flush_cpu.set_next_pc(flush_code + 4U);
        if (nemesis::mips::step_instruction(flush_cpu, flush_bus) !=
                StepResult::executed) {
            std::cerr << "[FAIL] MIPS interpreter: BIOS code sweep at 0x"
                << std::hex << address << std::dec << std::endl;
            return false;
        }
    }
    std::uint32_t cleared_code_word = 1U;
    if (!require(flush_cpu.instruction_cache().isolated_read(
            0x00030000U, false, cleared_code_word) && cleared_code_word == 0U,
            "BIOS code sweep clears isolated code SRAM")) return false;
    flush_cpu.write_cop0(12U, 0U);
    flush_cpu.set_pc(0x80030000U);
    flush_cpu.set_next_pc(0x80030004U);
    if (!require(nemesis::mips::step_instruction(flush_cpu, flush_bus) ==
            StepResult::executed && flush_cpu.read_gpr(8U) == 2U,
            "interpreted BIOS flush reloads modified RAM instruction")) return false;

    // User mode may execute and access data only in KUSEG. KSEG0
    // instruction fetch and KSEG2 BCC loads/stores raise address errors.
    static CpuState user_cpu{};
    user_cpu = CpuState{};
    user_cpu.write_cop0(12U, 1U << 1U);
    user_cpu.set_pc(0x80020000U);
    user_cpu.set_next_pc(0x80020004U);
    if (!require(nemesis::mips::step_instruction(user_cpu, bcc_bus) ==
            StepResult::exception_taken &&
        ((user_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 4U &&
        user_cpu.read_cop0(8U) == 0x80020000U,
        "user-mode KSEG0 instruction fetch raises AdEL")) return false;

    if (!require(bcc_bus.memory().write32(0x00020020U, 0x8D280000U) ==
            nemesis::mips::MemoryAccess::success &&
        bcc_bus.memory().write32(0x00020024U, 0xAD280000U) ==
            nemesis::mips::MemoryAccess::success,
            "user-mode KSEG2 access test setup")) return false;
    user_cpu.reset();
    user_cpu.write_cop0(12U, 1U << 1U);
    user_cpu.write_gpr(9U, 0xFFFE0130U);
    user_cpu.set_pc(0x00020020U);
    user_cpu.set_next_pc(0x00020024U);
    if (!require(nemesis::mips::step_instruction(user_cpu, bcc_bus) ==
            StepResult::exception_taken &&
        ((user_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 4U &&
        user_cpu.read_cop0(8U) == 0xFFFE0130U,
        "user-mode BCC load raises AdEL")) return false;

    user_cpu.reset();
    user_cpu.write_cop0(12U, 1U << 1U);
    user_cpu.write_gpr(9U, 0xFFFE0130U);
    user_cpu.set_pc(0x00020024U);
    user_cpu.set_next_pc(0x00020028U);
    if (!require(nemesis::mips::step_instruction(user_cpu, bcc_bus) ==
            StepResult::exception_taken &&
        ((user_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 5U &&
        user_cpu.read_cop0(8U) == 0xFFFE0130U,
        "user-mode BCC store raises AdES")) return false;

    // Persistent continuation captures decoded instruction identity and
    // operand snapshots without changing the live synchronous interpreter.
    {
        static CpuState continuation_cpu{};
        continuation_cpu = CpuState{};
        auto& continuation = continuation_cpu.instruction_continuation();
        const auto load_instruction = decode(0x8D280004U); // LW t0, 4(t1)
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                load_instruction, 0x80041000U, 0x80041004U, true,
                0x00002000U, 0xAABBCCDDU, continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::captured &&
            continuation.instruction_pc == 0x80041000U &&
            continuation.next_pc == 0x80041004U &&
            continuation.in_delay_slot &&
            continuation.rs_value == 0x00002000U &&
            continuation.rt_value == 0xAABBCCDDU &&
            continuation.destination_register == 8U &&
            continuation.destination_value_before == 0xAABBCCDDU,
            "continuation captures instruction, PC, delay slot and operands"))
            return false;
        if (!require(nemesis::mips::suspend_cpu_instruction_continuation(
                continuation, 0x00002004U) &&
            continuation.effective_address_valid &&
            continuation.effective_address == 0x00002004U,
            "continuation captures effective address before suspension"))
            return false;
        if (!require(nemesis::mips::sample_cpu_instruction_continuation(
                0x12345678U, continuation) &&
            !nemesis::mips::sample_cpu_instruction_continuation(
                0x87654321U, continuation) &&
            continuation.sample_valid &&
            continuation.sampled_value == 0x12345678U &&
            !nemesis::mips::cancel_cpu_instruction_continuation(continuation) &&
            continuation.sample_valid &&
            continuation.sampled_value == 0x12345678U,
            "sampled continuation cannot be cancelled or retried"))
            return false;
        nemesis::mips::CpuInstructionContinuationEffects committed_effects{};
        if (!require(nemesis::mips::prepare_cpu_instruction_resume(
                0x12345678U, continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::ready_to_resume &&
            continuation.result_value == 0x12345678U &&
            nemesis::mips::stage_cpu_instruction_gpr_write(
                8U, continuation.result_value, continuation) &&
            !nemesis::mips::stage_cpu_instruction_gpr_write(
                8U, 0x87654321U, continuation) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041004U, 0x80041008U, false, continuation) &&
            !nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041008U, 0x8004100CU, false, continuation),
            "continuation stages one GPR and one PC effect"))
            return false;
        if (!require(nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, continuation) &&
            committed_effects.gpr_write_valid &&
            committed_effects.gpr_destination == 8U &&
            committed_effects.gpr_value == 0x12345678U &&
            committed_effects.pc_update_valid &&
            committed_effects.pc_value == 0x80041004U &&
            committed_effects.next_pc_value == 0x80041008U &&
            !committed_effects.delay_slot_after &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::idle &&
            !nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, continuation),
            "continuation publishes staged effects exactly once"))
            return false;

        // LWL/LWR and narrow loads transform the sampled bus word before
        // staging the architectural GPR value; the continuation must not
        // incorrectly require result_value == sampled_value.
        auto& transformed = continuation;
        const auto lwl = decode(0x89280001U); // LWL t0, 1(t1)
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                lwl, 0x80041800U, 0x80041804U, false,
                0x2000U, 0xAABBCCDDU, transformed) &&
            nemesis::mips::suspend_cpu_instruction_continuation(
                transformed, 0x2001U) &&
            nemesis::mips::sample_cpu_instruction_continuation(
                0x11223344U, transformed) &&
            nemesis::mips::prepare_cpu_instruction_resume(
                0xAABB1122U, transformed) &&
            nemesis::mips::stage_cpu_instruction_gpr_write(
                8U, 0xAABB1122U, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041804U, 0x80041808U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.gpr_value == 0xAABB1122U,
            "continuation accepts transformed LWL result"))
            return false;

        // Stores complete without a sampled read value or GPR write.
        const auto sw = decode(0xAD280004U); // SW t0, 4(t1)
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                sw, 0x80041C00U, 0x80041C04U, false,
                0x2000U, 0xCAFEBABEU, transformed) &&
            nemesis::mips::suspend_cpu_instruction_continuation(
                transformed, 0x2004U) &&
            nemesis::mips::prepare_cpu_instruction_resume(
                0U, transformed) &&
            !nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            nemesis::mips::stage_cpu_instruction_memory_write(
                0x2004U, 0xCAFEBABEU, 0x0FU, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041C04U, 0x80041C08U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.memory_write_valid &&
            committed_effects.memory_write_address == 0x2004U &&
            committed_effects.memory_write_value == 0xCAFEBABEU &&
            committed_effects.memory_write_byte_enable == 0x0FU &&
            !committed_effects.gpr_write_valid,
            "store continuation retires without read sample or GPR write"))
            return false;

        // HI/LO and COP0 effects use the same staged hand-off without
        // entering a fake memory-suspension phase.
        const auto mult = decode(0x01090018U); // MULT t0, t1
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                mult, 0x80041E00U, 0x80041E04U, false,
                3U, 7U, transformed) &&
            nemesis::mips::prepare_cpu_non_memory_instruction_resume(
                0U, transformed) &&
            nemesis::mips::stage_cpu_instruction_hilo_write(
                true, 0U, true, 21U, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041E04U, 0x80041E08U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.hi_write_valid &&
            committed_effects.lo_write_valid &&
            committed_effects.hi_value == 0U &&
            committed_effects.lo_value == 21U,
            "non-memory MULT stages HI/LO effects"))
            return false;

        const auto mtc0 = decode(0x408A6000U); // MTC0 t2, Status
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                mtc0, 0x80041F00U, 0x80041F04U, false,
                0U, 0x12345678U, transformed) &&
            nemesis::mips::prepare_cpu_non_memory_instruction_resume(
                0U, transformed) &&
            nemesis::mips::stage_cpu_instruction_cop0_write(
                12U, 0x12345678U, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041F04U, 0x80041F08U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.cop0_write_valid &&
            committed_effects.cop0_destination == 12U &&
            committed_effects.cop0_value == 0x12345678U,
            "non-memory MTC0 stages COP0 effect"))
            return false;

        const auto rfe = decode(0x42000010U);
        constexpr std::uint32_t rfe_status_before = 0x0000002DU;
        constexpr std::uint32_t rfe_status_after =
            (rfe_status_before & ~0x0FU) | ((rfe_status_before >> 2U) & 0x0FU);
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                rfe, 0x80041F80U, 0x80041F84U, false,
                0U, 0U, transformed) &&
            nemesis::mips::prepare_cpu_non_memory_instruction_resume(
                rfe_status_after, transformed) &&
            nemesis::mips::stage_cpu_instruction_cop0_write(
                12U, rfe_status_after, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041F84U, 0x80041F88U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.cop0_write_valid &&
            committed_effects.cop0_destination == 12U &&
            committed_effects.cop0_value == rfe_status_after,
            "non-memory RFE stages COP0 status-stack restoration"))
            return false;

        const auto swl = decode(0xA9280002U); // SWL t0, 2(t1)
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                swl, 0x80041C40U, 0x80041C44U, false,
                0x2000U, 0xAABBCCDDU, transformed) &&
            nemesis::mips::suspend_cpu_instruction_continuation(
                transformed, 0x2002U) &&
            nemesis::mips::prepare_cpu_instruction_resume(0U, transformed) &&
            !nemesis::mips::stage_cpu_instruction_memory_write(
                0x2000U, 0x00AABBCCU, 0x03U, transformed) &&
            !nemesis::mips::stage_cpu_instruction_memory_write(
                0x2000U, 0x00AABB00U, 0x07U, transformed) &&
            nemesis::mips::stage_cpu_instruction_memory_write(
                0x2000U, 0x00AABBCCU, 0x07U, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041C44U, 0x80041C48U, false, transformed) &&
            nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, transformed) &&
            committed_effects.memory_write_operation ==
                nemesis::mips::Operation::swl &&
            committed_effects.memory_write_byte_enable == 0x07U,
            "SWL continuation validates aligned address and lane mask"))
            return false;

        const auto sw_discard_guard = decode(0xAD280008U);
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                sw_discard_guard, 0x80041C80U, 0x80041C84U, false,
                0x2000U, 0xCAFEBABEU, transformed) &&
            nemesis::mips::suspend_cpu_instruction_continuation(
                transformed, 0x2008U) &&
            nemesis::mips::prepare_cpu_instruction_resume(0U, transformed) &&
            !nemesis::mips::consume_cpu_instruction_continuation(transformed) &&
            nemesis::mips::stage_cpu_instruction_memory_write(
                0x2008U, 0xCAFEBABEU, 0x0FU, transformed) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041C84U, 0x80041C88U, false, transformed) &&
            nemesis::mips::consume_cpu_instruction_continuation(transformed) &&
            transformed.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::idle,
            "legacy consume cannot bypass required store effects"))
            return false;

        nemesis::mips::CpuInstructionException staged_exception{};
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                decode(0x24080001U), 0x80041FF0U, 0x80041FF4U, false,
                0U, 0U, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                0U, false, 0U, 0U, 0U, false, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                3U, false, 0U, 0U, 0U, false, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                10U, true, 0U, 0U, 0U, false, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                10U, false, 0U, 0U, 0x1234U, true, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                0U, true, 0U, 0x00000400U, 0U, false, continuation) &&
            !nemesis::mips::stage_cpu_instruction_exception(
                0U, true, 1U, 0U, 0U, false, continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::captured &&
            nemesis::mips::cancel_cpu_instruction_continuation(continuation),
            "exception staging rejects invalid code, type and BadVAddr updates"))
            return false;

        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                decode(0x24080001U), 0x80041FE0U, 0x80041FE4U, false,
                0U, 0U, continuation) &&
            nemesis::mips::prepare_cpu_non_memory_instruction_resume(
                1U, continuation) &&
            nemesis::mips::stage_cpu_instruction_gpr_write(
                8U, 1U, continuation) &&
            nemesis::mips::stage_cpu_instruction_pc_update(
                0x80041FE4U, 0x80041FE8U, false, continuation) &&
            nemesis::mips::stage_cpu_instruction_exception(
                10U, false, 0U, 0U, 0U, false, continuation) &&
            !continuation.effects.gpr_write_valid &&
            !continuation.effects.pc_update_valid &&
            !nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, continuation) &&
            nemesis::mips::take_cpu_instruction_exception(
                staged_exception, continuation) &&
            staged_exception.code == 10U,
            "synchronous exception discards already staged GPR and PC effects"))
            return false;

        const auto interrupted_store = decode(0xAD280010U);
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                interrupted_store, 0x80042004U, 0x80042008U, true,
                0x2000U, 0xCAFEBABEU, continuation) &&
            nemesis::mips::suspend_cpu_instruction_continuation(
                continuation, 0x2010U) &&
            nemesis::mips::stage_cpu_instruction_exception(
                5U, false, 0x00000015U, 0x0000A500U,
                0x2011U, true, continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::exception_pending &&
            !continuation.effects.memory_write_valid &&
            !nemesis::mips::cancel_cpu_instruction_continuation(continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::exception_pending &&
            !nemesis::mips::take_cpu_instruction_continuation_effects(
                committed_effects, continuation),
            "store exception supersedes normal staged instruction effects"))
            return false;
        if (!require(nemesis::mips::take_cpu_instruction_exception(
                staged_exception, continuation) &&
            staged_exception.valid && !staged_exception.interrupt &&
            staged_exception.code == 5U &&
            staged_exception.epc == 0x80042000U &&
            staged_exception.branch_delay &&
            staged_exception.bad_vaddr_valid &&
            staged_exception.bad_vaddr == 0x2011U &&
            staged_exception.cause ==
                (0x0000A500U | 0x80000000U | (5U << 2U)) &&
            staged_exception.status ==
                ((0x15U & ~0x3FU) | ((0x15U << 2U) & 0x3FU)) &&
            staged_exception.vector_pc == 0x80000080U &&
            staged_exception.vector_next_pc == 0x80000084U &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::idle &&
            !nemesis::mips::take_cpu_instruction_exception(
                staged_exception, continuation),
            "exception outcome preserves delay-slot metadata and publishes once"))
            return false;

        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                decode(0x24080001U), 0x80043000U, 0x80043004U, false,
                0U, 0U, continuation) &&
            nemesis::mips::stage_cpu_instruction_exception(
                0U, true, 0x00400401U, 0x00000400U,
                0U, false, continuation) &&
            nemesis::mips::take_cpu_instruction_exception(
                staged_exception, continuation) &&
            staged_exception.interrupt && staged_exception.code == 0U &&
            staged_exception.epc == 0x80043000U &&
            !staged_exception.branch_delay &&
            staged_exception.cause == 0x00000400U &&
            staged_exception.vector_pc == 0xBFC00180U,
            "interrupt outcome is distinct and selects BEV vector"))
            return false;

        const auto addiu = decode(0x24080001U);
        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                addiu, 0x80042000U, 0x80042004U, false,
                7U, 0U, continuation) &&
            !nemesis::mips::suspend_cpu_instruction_continuation(
                continuation, 0x00002000U) &&
            nemesis::mips::cancel_cpu_instruction_continuation(continuation) &&
            continuation.phase ==
                nemesis::mips::CpuInstructionContinuationPhase::idle,
            "non-memory continuation cannot suspend and can be cancelled"))
            return false;

        if (!require(nemesis::mips::capture_cpu_instruction_continuation(
                load_instruction, 0x80043000U, 0x80043004U, false,
                0x2000U, 0U, continuation),
            "CPU state stores a new continuation"))
            return false;
        continuation_cpu.reset();
        if (!require(continuation_cpu.instruction_continuation().phase ==
                nemesis::mips::CpuInstructionContinuationPhase::idle,
            "CPU reset clears persistent instruction continuation"))
            return false;
    }


    // Differential architectural oracle: execute the same RAM-only program
    // through the synchronous GuestMemory path and the live PsxBus scheduler
    // path. Timing may differ, but architecturally visible CPU state must not.
    {
        GuestMemory reference_memory{};
        auto scheduled_bus_heap_13 = std::make_unique<PsxBus>();
        auto& scheduled_bus = *scheduled_bus_heap_13;
        static CpuState reference_cpu{};
        reference_cpu = CpuState{};
        static CpuState scheduled_cpu{};
        scheduled_cpu = CpuState{};
        constexpr std::uint32_t reference_code = 0x00010000U;
        constexpr std::uint32_t scheduled_code = 0xA0010000U;
        constexpr std::array<std::uint32_t, 12U> program{{
            0x24080005U, // ADDIU r8, r0, 5
            0x24090007U, // ADDIU r9, r0, 7
            0x01095021U, // ADDU r10, r8, r9
            0x8C0B0100U, // LW r11, 0x100(r0)
            0x01686021U, // ADDU r12, r11, r8 (load-delay slot)
            0x01686821U, // ADDU r13, r11, r8
            0x11AD0001U, // BEQ r13, r13, +1
            0x00000000U, // branch delay-slot NOP
            0x01090019U, // MULTU r8, r9
            0x00007012U, // MFLO r14 (HI/LO interlock)
            0x0128001BU, // DIVU r9, r8
            0x00007812U  // MFLO r15 (HI/LO interlock)
        }};
        if (reference_memory.write32(0x100U, 0x11223344U) !=
                nemesis::mips::MemoryAccess::success ||
            scheduled_bus.write32(0x100U, 0x11223344U) !=
                nemesis::mips::MemoryAccess::success)
            return false;
        for (std::size_t index = 0U; index < program.size(); ++index) {
            if (reference_memory.write32(reference_code +
                    static_cast<std::uint32_t>(index * 4U), program[index]) !=
                    nemesis::mips::MemoryAccess::success ||
                scheduled_bus.write32(scheduled_code +
                    static_cast<std::uint32_t>(index * 4U), program[index]) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
        }
        reference_cpu.set_pc(scheduled_code);
        reference_cpu.set_next_pc(scheduled_code + 4U);
        scheduled_cpu.set_pc(scheduled_code);
        scheduled_cpu.set_next_pc(scheduled_code + 4U);
        reference_cpu.write_gpr(11U, 3U);
        scheduled_cpu.write_gpr(11U, 3U);

        const auto same_architectural_state = [&]() noexcept {
            if (reference_cpu.pc() != scheduled_cpu.pc() ||
                reference_cpu.next_pc() != scheduled_cpu.next_pc() ||
                reference_cpu.hi() != scheduled_cpu.hi() ||
                reference_cpu.lo() != scheduled_cpu.lo() ||
                reference_cpu.hilo_busy_cycles() != scheduled_cpu.hilo_busy_cycles() ||
                reference_cpu.in_delay_slot() != scheduled_cpu.in_delay_slot() ||
                reference_cpu.has_pending_load() != scheduled_cpu.has_pending_load())
                return false;
            for (std::uint32_t reg = 0U; reg < 32U; ++reg) {
                if (reference_cpu.read_gpr(reg) != scheduled_cpu.read_gpr(reg) ||
                    reference_cpu.read_cop0(reg) != scheduled_cpu.read_cop0(reg))
                    return false;
            }
            if (reference_cpu.has_pending_load() &&
                (reference_cpu.pending_load_register() !=
                    scheduled_cpu.pending_load_register() ||
                 reference_cpu.pending_load_value() !=
                    scheduled_cpu.pending_load_value()))
                return false;
            return true;
        };

        for (std::size_t index = 0U; index < program.size(); ++index) {
            const auto reference_result = nemesis::mips::step_instruction(
                reference_cpu, reference_memory);
            const auto scheduled_result = nemesis::mips::step_instruction(
                scheduled_cpu, scheduled_bus);
            if (!require(reference_result == scheduled_result &&
                    same_architectural_state(),
                    "GuestMemory/PsxBus differential CPU snapshot"))
                return false;
        }
        std::uint32_t reference_data = 0U;
        std::uint32_t scheduled_data = 0U;
        if (!require(reference_memory.read32(0x100U, reference_data) ==
                nemesis::mips::MemoryAccess::success &&
                scheduled_bus.read32(0x100U, scheduled_data) ==
                    nemesis::mips::MemoryAccess::success &&
                reference_data == scheduled_data &&
                scheduled_cpu.read_gpr(10U) == 12U &&
                scheduled_cpu.read_gpr(12U) == 8U &&
                scheduled_cpu.read_gpr(13U) == 0x11223349U &&
                scheduled_cpu.read_gpr(14U) == 35U &&
                scheduled_cpu.read_gpr(15U) == 1U &&
                scheduled_cpu.hi() == 2U && scheduled_cpu.lo() == 1U,
                "differential RAM result and R3000A load/branch delays"))
            return false;
    }


    // Differential exception oracle: the same unaligned LW must publish
    // identical AdEL state through GuestMemory and the live PsxBus path.
    {
        GuestMemory reference_memory{};
        auto scheduled_bus_heap_14 = std::make_unique<PsxBus>();
        auto& scheduled_bus = *scheduled_bus_heap_14;
        static CpuState reference_cpu{};
        reference_cpu = CpuState{};
        static CpuState scheduled_cpu{};
        scheduled_cpu = CpuState{};
        constexpr std::uint32_t code = 0x00022000U;
        constexpr std::array<std::uint32_t, 2U> program{{
            0x24080101U, // ADDIU r8, r0, 0x101 (unaligned word address)
            0x8D090000U  // LW r9, 0(r8) -> AdEL
        }};
        for (std::size_t index = 0U; index < program.size(); ++index) {
            const auto address = code +
                static_cast<std::uint32_t>(index * 4U);
            if (reference_memory.write32(address, program[index]) !=
                    nemesis::mips::MemoryAccess::success ||
                scheduled_bus.memory().write32(address, program[index]) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
        }
        constexpr std::uint32_t virtual_code = 0x80022000U;
        reference_cpu.set_pc(virtual_code);
        reference_cpu.set_next_pc(virtual_code + 4U);
        scheduled_cpu.set_pc(virtual_code);
        scheduled_cpu.set_next_pc(virtual_code + 4U);

        const auto first_reference = nemesis::mips::step_instruction(
            reference_cpu, reference_memory);
        const auto first_scheduled = nemesis::mips::step_instruction(
            scheduled_cpu, scheduled_bus);
        if (!require(first_reference == StepResult::executed &&
                first_scheduled == first_reference &&
                reference_cpu.read_gpr(8U) == scheduled_cpu.read_gpr(8U) &&
                reference_cpu.pc() == scheduled_cpu.pc() &&
                reference_cpu.next_pc() == scheduled_cpu.next_pc(),
                "differential exception setup instruction"))
            return false;

        const auto reference_exception = nemesis::mips::step_instruction(
            reference_cpu, reference_memory);
        const auto scheduled_exception = nemesis::mips::step_instruction(
            scheduled_cpu, scheduled_bus);
        if (!require(reference_exception == StepResult::exception_taken &&
                scheduled_exception == reference_exception &&
                reference_cpu.pc() == scheduled_cpu.pc() &&
                reference_cpu.next_pc() == scheduled_cpu.next_pc() &&
                reference_cpu.read_cop0(8U) == scheduled_cpu.read_cop0(8U) &&
                reference_cpu.read_cop0(12U) == scheduled_cpu.read_cop0(12U) &&
                reference_cpu.read_cop0(13U) == scheduled_cpu.read_cop0(13U) &&
                reference_cpu.read_cop0(14U) == scheduled_cpu.read_cop0(14U) &&
                reference_cpu.read_cop0(8U) == 0x00000101U &&
                ((reference_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 4U,
                "differential AdEL exception state"))
            return false;
    }

    // Differential delay-slot exception oracle: AdEL raised by the LW in
    // a taken branch delay slot must preserve EPC and Cause.BD identically.
    {
        GuestMemory reference_memory{};
        auto scheduled_bus_heap_15 = std::make_unique<PsxBus>();
        auto& scheduled_bus = *scheduled_bus_heap_15;
        static CpuState reference_cpu{};
        reference_cpu = CpuState{};
        static CpuState scheduled_cpu{};
        scheduled_cpu = CpuState{};
        constexpr std::uint32_t code = 0x00023000U;
        constexpr std::array<std::uint32_t, 3U> program{{
            0x24080101U, // ADDIU r8, r0, 0x101
            0x10000001U, // BEQ r0, r0, +1
            0x8D090000U  // delay-slot LW r9, 0(r8) -> AdEL
        }};
        for (std::size_t index = 0U; index < program.size(); ++index) {
            const auto address = code +
                static_cast<std::uint32_t>(index * 4U);
            if (reference_memory.write32(address, program[index]) !=
                    nemesis::mips::MemoryAccess::success ||
                scheduled_bus.memory().write32(address, program[index]) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
        }
        constexpr std::uint32_t virtual_code = 0x80023000U;
        reference_cpu.set_pc(virtual_code);
        reference_cpu.set_next_pc(virtual_code + 4U);
        scheduled_cpu.set_pc(virtual_code);
        scheduled_cpu.set_next_pc(virtual_code + 4U);

        for (std::uint32_t instruction = 0U; instruction < 3U; ++instruction) {
            const auto reference_result = nemesis::mips::step_instruction(
                reference_cpu, reference_memory);
            const auto scheduled_result = nemesis::mips::step_instruction(
                scheduled_cpu, scheduled_bus);
            const auto expected = instruction == 2U
                ? StepResult::exception_taken : StepResult::executed;
            if (!require(reference_result == expected &&
                    scheduled_result == reference_result &&
                    reference_cpu.pc() == scheduled_cpu.pc() &&
                    reference_cpu.next_pc() == scheduled_cpu.next_pc() &&
                    reference_cpu.read_cop0(8U) == scheduled_cpu.read_cop0(8U) &&
                    reference_cpu.read_cop0(12U) == scheduled_cpu.read_cop0(12U) &&
                    reference_cpu.read_cop0(13U) == scheduled_cpu.read_cop0(13U) &&
                    reference_cpu.read_cop0(14U) == scheduled_cpu.read_cop0(14U),
                    "differential branch-delay exception state"))
                return false;
        }
        if (!require(reference_cpu.read_cop0(14U) == virtual_code + 4U &&
                (reference_cpu.read_cop0(13U) &
                    nemesis::mips::cop0_cause_branch_delay) != 0U &&
                ((reference_cpu.read_cop0(13U) >> 2U) & 0x1FU) == 4U &&
                reference_cpu.read_cop0(8U) == 0x00000101U,
                "AdEL in branch delay slot records branch EPC and Cause.BD"))
            return false;
    }


    // Instruction-cache differential timing contract: a cold line fetch
    // reads the configured words and reports miss latency; subsequent words
    // and KUSEG/KSEG0 aliases hit, while KSEG1 bypasses the cache.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t physical_base = 0x00010000U;
        constexpr std::array<std::uint32_t, 4U> source_words{{
            0x24080001U, 0x24090002U, 0x240A0003U, 0x240B0004U
        }};
        std::uint32_t reader_calls = 0U;
        const auto reader = [&source_words, &reader_calls](
            std::uint32_t address, std::uint32_t& value) noexcept {
            if (address < physical_base ||
                address >= physical_base + 16U || (address & 3U) != 0U)
                return false;
            ++reader_calls;
            value = source_words[(address - physical_base) / 4U];
            return true;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[0] && elapsed_cycles == 4U &&
                reader_calls == 4U,
                "I-cache cold four-word refill latency and read count"))
            return false;
        if (!require(cache.fetch(0x80010004U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[1] && elapsed_cycles == 1U &&
                reader_calls == 4U,
                "I-cache resident word hit has no backing reads"))
            return false;
        if (!require(cache.fetch(0x00010008U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[2] && elapsed_cycles == 1U &&
                reader_calls == 4U,
                "KUSEG and KSEG0 instruction aliases share cache line"))
            return false;
        if (!require(cache.fetch(0xA0010000U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[0] && elapsed_cycles == 1U &&
                reader_calls == 5U,
                "KSEG1 instruction fetch bypasses I-cache"))
            return false;

        cache.reset();
        reader_calls = 0U;
        if (!require(cache.fetch(0x80010008U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[2] && elapsed_cycles == 4U &&
                reader_calls == 2U,
                "I-cache miss from word two fills only remaining words"))
            return false;
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == source_words[0] && elapsed_cycles == 4U &&
                reader_calls == 6U,
                "I-cache word-zero miss refills configured full line"))
            return false;
    }


    // Direct-mapped I-cache index conflicts and virtual-alias invalidation.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t first_line = 0x00010000U;
        constexpr std::uint32_t conflict_line =
            first_line + static_cast<std::uint32_t>(
                nemesis::mips::InstructionCache::capacity_bytes);
        constexpr std::array<std::uint32_t, 4U> first_words{{
            0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U
        }};
        constexpr std::array<std::uint32_t, 4U> conflict_words{{
            0xAAAAAAAAU, 0xBBBBBBBBU, 0xCCCCCCCCU, 0xDDDDDDDDU
        }};
        std::uint32_t reader_calls = 0U;
        const auto reader = [&](
            std::uint32_t address, std::uint32_t& value) noexcept {
            ++reader_calls;
            if (address >= first_line && address < first_line + 16U) {
                value = first_words[(address - first_line) / 4U];
                return true;
            }
            if (address >= conflict_line && address < conflict_line + 16U) {
                value = conflict_words[(address - conflict_line) / 4U];
                return true;
            }
            return false;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles) && instruction == first_words[0] &&
                reader_calls == 4U,
                "I-cache first direct-mapped line fill"))
            return false;
        if (!require(cache.fetch(0x00010000U, reader, instruction,
                    elapsed_cycles) && instruction == first_words[0] &&
                elapsed_cycles == 1U && reader_calls == 4U,
                "I-cache KUSEG alias hits KSEG0 resident line"))
            return false;
        cache.invalidate(0x00010000U);
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles) && instruction == first_words[0] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 8U,
                "I-cache invalidation through virtual alias forces refill"))
            return false;
        if (!require(cache.fetch(0x80011000U, reader, instruction,
                    elapsed_cycles) && instruction == conflict_words[0] &&
                reader_calls == 12U,
                "I-cache same-index line replaces prior physical tag"))
            return false;
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles) && instruction == first_words[0] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 16U,
                "I-cache conflict eviction forces original line refill"))
            return false;
        cache.reset();
        if (!require(cache.fetch(0x80010000U, reader, instruction,
                    elapsed_cycles) && instruction == first_words[0] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 20U,
                "I-cache reset invalidates all resident lines"))
            return false;
    }


    // A failed refill keeps only successfully fetched words valid. A retry
    // can consume that word, then refill the missing suffix independently.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t base = 0x00018000U;
        constexpr std::array<std::uint32_t, 4U> words{{
            0x01020304U, 0x11121314U, 0x21222324U, 0x31323334U
        }};
        std::uint32_t reader_calls = 0U;
        const auto interrupted_reader = [&](
            std::uint32_t address, std::uint32_t& value) noexcept {
            ++reader_calls;
            if (address == base + 8U) return false;
            const auto offset = address - base;
            if (address < base || address >= base + 16U || (offset & 3U) != 0U)
                return false;
            value = words[offset / 4U];
            return true;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(!cache.fetch(0x80018000U, interrupted_reader,
                    instruction, elapsed_cycles) && reader_calls == 3U,
                "I-cache interrupted refill reports backing read failure"))
            return false;
        const auto complete_reader = [&](
            std::uint32_t address, std::uint32_t& value) noexcept {
            ++reader_calls;
            if (address < base || address >= base + 16U ||
                ((address - base) & 3U) != 0U) return false;
            value = words[(address - base) / 4U];
            return true;
        };
        if (!require(cache.fetch(0x80018000U, complete_reader,
                    instruction, elapsed_cycles) && instruction == words[0] &&
                elapsed_cycles == 1U && reader_calls == 3U,
                "I-cache preserves successfully fetched word after refill failure"))
            return false;
        if (!require(cache.fetch(0x80018008U, complete_reader,
                    instruction, elapsed_cycles) && instruction == words[2] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 5U,
                "I-cache retry refills only invalid suffix words"))
            return false;
    }


    // IBLKSZ limits a refill that starts at word zero; a later miss
    // starts at its requested word and fills the remaining suffix.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t base = 0x0001E000U;
        constexpr std::array<std::uint32_t, 4U> words{{
            0x31000001U, 0x31000002U, 0x31000003U, 0x31000004U
        }};
        std::uint32_t reader_calls = 0U;
        const auto reader = [&](std::uint32_t address,
                                std::uint32_t& value) noexcept {
            if (address < base || address >= base + 16U ||
                ((address - base) & 3U) != 0U) return false;
            ++reader_calls;
            value = words[(address - base) / 4U];
            return true;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(cache.fetch(0x8001E000U, reader, instruction,
                    elapsed_cycles, 2U) && instruction == words[0] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 2U,
                "IBLKSZ two-word setting limits word-zero refill"))
            return false;
        if (!require(cache.fetch(0x8001E004U, reader, instruction,
                    elapsed_cycles, 2U) && instruction == words[1] &&
                elapsed_cycles == 1U && reader_calls == 2U,
                "IBLKSZ-limited second word is resident"))
            return false;
        if (!require(cache.fetch(0x8001E008U, reader, instruction,
                    elapsed_cycles, 2U) && instruction == words[2] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 4U,
                "nonzero-word miss fills remaining suffix beyond IBLKSZ"))
            return false;
        if (!require(cache.fetch(0x8001E00CU, reader, instruction,
                    elapsed_cycles, 2U) && instruction == words[3] &&
                elapsed_cycles == 1U && reader_calls == 4U,
                "suffix refill makes final line word resident"))
            return false;

        cache.reset();
        reader_calls = 0U;
        if (!require(cache.fetch(0x8001E000U, reader, instruction,
                    elapsed_cycles, 0U) && instruction == words[0] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 1U,
                "zero IBLKSZ encoding is normalized to one word"))
            return false;
        if (!require(cache.fetch(0x8001E004U, reader, instruction,
                    elapsed_cycles, 0U) && instruction == words[1] &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 4U,
                "nonzero-word miss fills suffix with one-word IBLKSZ"))
            return false;
    }

    // Cache disable bypasses line allocation and observes every backing read.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t base = 0x0001F000U;
        std::uint32_t backing_word = 0x24080001U;
        std::uint32_t reader_calls = 0U;
        const auto reader = [&](std::uint32_t address,
                                std::uint32_t& value) noexcept {
            if (address < base || address >= base + 16U ||
                ((address - base) & 3U) != 0U) return false;
            ++reader_calls;
            value = backing_word;
            return true;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(cache.fetch(0x8001F000U, reader, instruction,
                    elapsed_cycles, 4U, false) &&
                instruction == 0x24080001U && elapsed_cycles == 1U &&
                reader_calls == 1U,
                "disabled I-cache performs one-cycle backing read"))
            return false;
        backing_word = 0x24080009U;
        if (!require(cache.fetch(0x8001F000U, reader, instruction,
                    elapsed_cycles, 4U, false) &&
                instruction == 0x24080009U && elapsed_cycles == 1U &&
                reader_calls == 2U,
                "disabled I-cache never returns stale resident data"))
            return false;
        if (!require(cache.fetch(0x8001F000U, reader, instruction,
                    elapsed_cycles, 4U, true) &&
                instruction == 0x24080009U &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 6U,
                "re-enabling I-cache performs a fresh line refill"))
            return false;
    }

    // An uncached KSEG1 fetch reads current backing RAM without replacing or
    // invalidating a resident cached KSEG0 line.
    {
        nemesis::mips::InstructionCache cache{};
        constexpr std::uint32_t base = 0x0001C000U;
        std::array<std::uint32_t, 4U> backing_words{{
            0x24080001U, 0x24090002U, 0x240A0003U, 0x240B0004U
        }};
        std::uint32_t reader_calls = 0U;
        const auto reader = [&](std::uint32_t address,
                                std::uint32_t& value) noexcept {
            if (address < base || address >= base + 16U ||
                ((address - base) & 3U) != 0U) return false;
            ++reader_calls;
            value = backing_words[(address - base) / 4U];
            return true;
        };
        std::uint32_t instruction = 0U;
        std::uint32_t elapsed_cycles = 0U;
        if (!require(cache.fetch(0x8001C000U, reader, instruction,
                    elapsed_cycles) && instruction == 0x24080001U &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 4U,
                "I-cache KSEG0 primes resident line before uncached bypass"))
            return false;
        backing_words[0] = 0x24080007U;
        if (!require(cache.fetch(0xA001C000U, reader, instruction,
                    elapsed_cycles) && instruction == 0x24080007U &&
                elapsed_cycles == 1U && reader_calls == 5U,
                "KSEG1 bypass observes latest backing memory value"))
            return false;
        if (!require(cache.fetch(0x8001C000U, reader, instruction,
                    elapsed_cycles) && instruction == 0x24080001U &&
                elapsed_cycles == 1U && reader_calls == 5U,
                "KSEG1 bypass neither updates nor invalidates cached KSEG0 line"))
            return false;
        cache.invalidate(0x0001C000U);
        if (!require(cache.fetch(0x8001C000U, reader, instruction,
                    elapsed_cycles) && instruction == 0x24080007U &&
                elapsed_cycles == nemesis::mips::InstructionCache::miss_cycles &&
                reader_calls == 9U,
                "explicit invalidation exposes latest backing memory to KSEG0"))
            return false;
    }

    // Exhaustive byte-lane oracle for the four little-endian MIPS-I
    // unaligned merge operations. Exercise the real interpreter, not only
    // the pure transformation helper or continuation staging.
    {
        struct MergeCase final {
            std::uint32_t opcode;
            std::uint32_t offset;
            std::uint32_t expected;
            bool load;
            const char* label;
        };
        constexpr std::uint32_t instruction_pc = 0x80018000U;
        constexpr std::uint32_t code_address = 0x00018000U;
        constexpr std::uint32_t data_address = 0x00001000U;
        constexpr std::uint32_t source = 0xAABBCCDDU;
        constexpr std::uint32_t initial = 0x11223344U;
        constexpr std::array<MergeCase, 16U> cases{{
            {0x22U, 0U, 0x44BBCCDDU, true, "LWL offset 0"},
            {0x22U, 1U, 0x3344CCDDU, true, "LWL offset 1"},
            {0x22U, 2U, 0x223344DDU, true, "LWL offset 2"},
            {0x22U, 3U, 0x11223344U, true, "LWL offset 3"},
            {0x26U, 0U, 0x11223344U, true, "LWR offset 0"},
            {0x26U, 1U, 0xAA112233U, true, "LWR offset 1"},
            {0x26U, 2U, 0xAABB1122U, true, "LWR offset 2"},
            {0x26U, 3U, 0xAABBCC11U, true, "LWR offset 3"},
            {0x2AU, 0U, 0x112233AAU, false, "SWL offset 0"},
            {0x2AU, 1U, 0x1122AABBU, false, "SWL offset 1"},
            {0x2AU, 2U, 0x11AABBCCU, false, "SWL offset 2"},
            {0x2AU, 3U, 0xAABBCCDDU, false, "SWL offset 3"},
            {0x2EU, 0U, 0xAABBCCDDU, false, "SWR offset 0"},
            {0x2EU, 1U, 0xBBCCDD44U, false, "SWR offset 1"},
            {0x2EU, 2U, 0xCCDD3344U, false, "SWR offset 2"},
            {0x2EU, 3U, 0xDD223344U, false, "SWR offset 3"}
        }};
        for (const auto& test_case : cases) {
            GuestMemory memory{};
            static CpuState cpu{};
            cpu = CpuState{};
            const auto instruction = (test_case.opcode << 26U) |
                (1U << 21U) | (2U << 16U) | test_case.offset;
            if (!require(
                    memory.write32(code_address, instruction) ==
                        nemesis::mips::MemoryAccess::success &&
                    memory.write32(data_address, initial) ==
                        nemesis::mips::MemoryAccess::success,
                    "unaligned merge fixture setup"))
                return false;
            cpu.set_pc(instruction_pc);
            cpu.set_next_pc(instruction_pc + 4U);
            cpu.write_gpr(1U, data_address);
            cpu.write_gpr(2U, source);
            const auto result = step_instruction(cpu, memory);
            if (!require(result == StepResult::executed &&
                    cpu.pc() == instruction_pc + 4U,
                    test_case.label))
                return false;
            std::uint32_t observed = 0U;
            if (test_case.load) {
                if (!require(cpu.has_pending_load() &&
                        cpu.pending_load_register() == 2U &&
                        cpu.pending_load_value() == test_case.expected,
                        test_case.label))
                    return false;
            } else if (!require(
                    memory.read32(data_address, observed) ==
                        nemesis::mips::MemoryAccess::success &&
                    observed == test_case.expected,
                    test_case.label)) {
                return false;
            }
        }
    }

    // R3000A load-delay semantics: the instruction immediately after a
    // load reads the old GPR value, then the loaded value becomes visible.
    // Exercise both the synchronous reference memory and production PsxBus
    // internal-RAM continuation path with identical instruction sequences.
    {
        constexpr std::uint32_t code = 0x00018000U;
        constexpr std::uint32_t data = 0x00002000U;
        constexpr std::uint32_t old_value = 0x11223344U;
        constexpr std::uint32_t loaded_value = 0xA1B2C3D4U;
        const auto verify_load_delay = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r1)
                memory.write32(code + 4U, 0x00401821U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r3, r2, r0
                memory.write32(code + 8U, 0x00402021U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r4, r2, r0
                memory.write32(data, loaded_value) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(0x80018000U);
            cpu.set_next_pc(0x80018004U);
            cpu.write_gpr(1U, data);
            cpu.write_gpr(2U, old_value);
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != loaded_value ||
                cpu.read_gpr(2U) != old_value)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(3U) != old_value ||
                cpu.read_gpr(2U) != loaded_value ||
                cpu.has_pending_load())
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(4U) != loaded_value)
                return false;

            // A write by the delay-slot instruction wins over the retiring
            // load to the same destination register.
            static CpuState overwrite_cpu{};
            overwrite_cpu = CpuState{};
            if (memory.write32(code, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(code + 4U, 0x24020007U) !=
                    nemesis::mips::MemoryAccess::success) // ADDIU r2, r0, 7
                return false;
            overwrite_cpu.set_pc(0x80018000U);
            overwrite_cpu.set_next_pc(0x80018004U);
            overwrite_cpu.write_gpr(1U, data);
            overwrite_cpu.write_gpr(2U, old_value);
            return step_instruction(overwrite_cpu, memory) == StepResult::executed &&
                step_instruction(overwrite_cpu, memory) == StepResult::executed &&
                overwrite_cpu.read_gpr(2U) == 7U &&
                !overwrite_cpu.has_pending_load();
        };

        GuestMemory reference_memory{};
        auto bus_memory_heap_16 = std::make_unique<PsxBus>();
        auto& bus_memory = *bus_memory_heap_16;
        if (!require(verify_load_delay(reference_memory),
                "load delay is preserved in synchronous reference interpreter") ||
            !require(verify_load_delay(bus_memory),
                "load delay is preserved in production PsxBus interpreter"))
            return false;
    }

    // A load in a branch delay slot still has its own one-instruction load
    // delay: the branch target instruction observes the pre-load GPR value.
    {
        constexpr std::uint32_t code = 0x00018100U;
        constexpr std::uint32_t data = 0x00002100U;
        constexpr std::uint32_t old_value = 0x55667788U;
        constexpr std::uint32_t loaded_value = 0xCAFEBABEU;
        const auto verify_branch_slot_load = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x10000002U) !=
                    nemesis::mips::MemoryAccess::success || // BEQ r0, r0, +2
                memory.write32(code + 4U, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success || // delay-slot LW r2, 0(r1)
                memory.write32(code + 12U, 0x00401821U) !=
                    nemesis::mips::MemoryAccess::success || // target: ADDU r3, r2, r0
                memory.write32(data, loaded_value) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(0x80018100U);
            cpu.set_next_pc(0x80018104U);
            cpu.write_gpr(1U, data);
            cpu.write_gpr(2U, old_value);
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.in_delay_slot() || cpu.pc() != 0x80018104U ||
                cpu.next_pc() != 0x8001810CU)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.in_delay_slot() || cpu.pc() != 0x8001810CU ||
                !cpu.has_pending_load() || cpu.read_gpr(2U) != old_value)
                return false;
            return step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(3U) == old_value &&
                cpu.read_gpr(2U) == loaded_value &&
                !cpu.has_pending_load();
        };

        GuestMemory reference_memory{};
        auto bus_memory_heap_17 = std::make_unique<PsxBus>();
        auto& bus_memory = *bus_memory_heap_17;
        if (!require(verify_branch_slot_load(reference_memory),
                "branch-delay-slot load delay is correct in reference interpreter") ||
            !require(verify_branch_slot_load(bus_memory),
                "branch-delay-slot load delay is correct in production PsxBus path"))
            return false;
    }

    // Consecutive loads to the same GPR retire in pipeline order: the
    // first result becomes visible while the second remains pending.
    // Register zero must never retain a pending load or accept a write.
    {
        constexpr std::uint32_t code = 0x00018200U;
        constexpr std::uint32_t first_data = 0x00002200U;
        constexpr std::uint32_t second_data = 0x00002204U;
        constexpr std::uint32_t initial = 0x13572468U;
        constexpr std::uint32_t first_value = 0x24681357U;
        constexpr std::uint32_t second_value = 0x89ABCDEFU;
        const auto verify_consecutive_loads = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r1)
                memory.write32(code + 4U, 0x8CA20000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r5)
                memory.write32(code + 8U, 0x00401821U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r3, r2, r0
                memory.write32(code + 12U, 0x00402021U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r4, r2, r0
                memory.write32(first_data, first_value) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(second_data, second_value) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(0x80018200U);
            cpu.set_next_pc(0x80018204U);
            cpu.write_gpr(1U, first_data);
            cpu.write_gpr(5U, second_data);
            cpu.write_gpr(2U, initial);
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != first_value ||
                cpu.read_gpr(2U) != initial)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != second_value ||
                cpu.read_gpr(2U) != first_value)
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(3U) != first_value ||
                cpu.read_gpr(2U) != second_value ||
                cpu.has_pending_load())
                return false;
            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(4U) != second_value ||
                cpu.has_pending_load())
                return false;
            return true;
        };

        const auto verify_zero_register_load = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8C200000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r0, 0(r1)
                memory.write32(first_data, first_value) !=
                    nemesis::mips::MemoryAccess::success)
                return false;
            cpu.set_pc(0x80018200U);
            cpu.set_next_pc(0x80018204U);
            cpu.write_gpr(1U, first_data);
            return step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(0U) == 0U && !cpu.has_pending_load();
        };

        GuestMemory reference_memory{};
        auto bus_memory_heap_18 = std::make_unique<PsxBus>();
        auto& bus_memory = *bus_memory_heap_18;
        if (!require(verify_consecutive_loads(reference_memory),
                "consecutive same-register loads retire in order in reference interpreter") ||
            !require(verify_consecutive_loads(bus_memory),
                "consecutive same-register loads retire in order in production PsxBus path") ||
            !require(verify_zero_register_load(reference_memory),
                "load to GPR zero does not create pending state in reference interpreter") ||
            !require(verify_zero_register_load(bus_memory),
                "load to GPR zero does not create pending state in production PsxBus path"))
            return false;
    }


    // PS1 R3000A special load-shadow forwarding: an immediately preceding
    // delayed LW to rt is the merge base for LWL/LWR to that same rt. The
    // ordinary GPR read remains old until retirement, and the merged result
    // itself remains delayed for the following instruction.
    {
        constexpr std::uint32_t code = 0x00018300U;
        constexpr std::uint32_t prior_data = 0x00002300U;
        constexpr std::uint32_t merge_data = 0x00002310U;
        constexpr std::uint32_t prior_value = 0xAABBCCDDU;
        constexpr std::uint32_t merge_word = 0x11223344U;
        struct MergeShadowCase final {
            std::uint32_t instruction;
            std::uint32_t expected;
            const char* label;
        };
        const std::array<MergeShadowCase, 2U> cases{{
            {0x88A20001U, 0x3344CCDDU, "LWL forwards prior delayed load as merge base"},
            {0x98A20002U, 0xAABB1122U, "LWR forwards prior delayed load as merge base"}
        }};
        const auto verify_merge_shadow = [&](auto& memory,
                const MergeShadowCase& test_case) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8C220000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r1)
                memory.write32(code + 4U, test_case.instruction) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(code + 8U, 0x00401821U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r3, r2, r0
                memory.write32(code + 12U, 0x00402021U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r4, r2, r0
                memory.write32(prior_data, prior_value) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(merge_data, merge_word) !=
                    nemesis::mips::MemoryAccess::success)
                return false;

            cpu.set_pc(0x80018300U);
            cpu.set_next_pc(0x80018304U);
            cpu.write_gpr(1U, prior_data);
            cpu.write_gpr(2U, 0x55667788U);
            cpu.write_gpr(5U, merge_data);

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != prior_value ||
                cpu.read_gpr(2U) != 0x55667788U)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != test_case.expected ||
                cpu.read_gpr(2U) != prior_value)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(3U) != prior_value ||
                cpu.read_gpr(2U) != test_case.expected ||
                cpu.has_pending_load())
                return false;

            return step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(4U) == test_case.expected &&
                !cpu.has_pending_load();
        };

        for (const auto& test_case : cases) {
            GuestMemory reference_memory{};
            auto bus_memory_heap_19 = std::make_unique<PsxBus>();
            auto& bus_memory = *bus_memory_heap_19;
            if (!require(verify_merge_shadow(reference_memory, test_case),
                    test_case.label) ||
                !require(verify_merge_shadow(bus_memory, test_case),
                    "load-shadow merge is preserved by production PsxBus continuation"))
                return false;
        }
    }


    // Consecutive LWL/LWR instructions to the same GPR must merge through
    // the load shadow, in either instruction order. The first partial value
    // retires while the second merged value remains pending for one more
    // instruction.
    {
        constexpr std::uint32_t code = 0x00018400U;
        constexpr std::uint32_t data = 0x00002400U;
        constexpr std::uint32_t memory_word = 0x11223344U;
        constexpr std::uint32_t initial_value = 0xAABBCCDDU;
        struct MergePairCase final {
            std::uint32_t first;
            std::uint32_t second;
            std::uint32_t intermediate;
            const char* label;
        };
        constexpr std::array<MergePairCase, 2U> cases{{
            {0x88A20001U, 0x98A20002U, 0x3344CCDDU,
                "consecutive LWL then LWR forwards partial load shadow"},
            {0x98A20002U, 0x88A20001U, 0xAABB1122U,
                "consecutive LWR then LWL forwards partial load shadow"}
        }};
        const auto verify_merge_pair = [&](auto& memory,
                const MergePairCase& test_case) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, test_case.first) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(code + 4U, test_case.second) !=
                    nemesis::mips::MemoryAccess::success ||
                memory.write32(code + 8U, 0x00401821U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r3, r2, r0
                memory.write32(code + 12U, 0x00402021U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r4, r2, r0
                memory.write32(data, memory_word) !=
                    nemesis::mips::MemoryAccess::success)
                return false;

            cpu.set_pc(0x80018400U);
            cpu.set_next_pc(0x80018404U);
            cpu.write_gpr(2U, initial_value);
            cpu.write_gpr(5U, data);

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.read_gpr(2U) != initial_value)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.pending_load_value() != 0x33441122U ||
                cpu.read_gpr(2U) != test_case.intermediate)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                cpu.read_gpr(3U) != test_case.intermediate ||
                cpu.read_gpr(2U) != 0x33441122U ||
                cpu.has_pending_load())
                return false;

            return step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(4U) == 0x33441122U &&
                !cpu.has_pending_load();
        };

        for (const auto& test_case : cases) {
            GuestMemory reference_memory{};
            auto bus_memory_heap_20 = std::make_unique<PsxBus>();
            auto& bus_memory = *bus_memory_heap_20;
            if (!require(verify_merge_pair(reference_memory, test_case),
                    test_case.label) ||
                !require(verify_merge_pair(bus_memory, test_case),
                    "consecutive merge forwarding survives production PsxBus path"))
                return false;
        }
    }


    // A pending load to a different GPR must not become the merge base for
    // LWL/LWR. The merge pair must instead forward its own destination shadow.
    {
        constexpr std::uint32_t code = 0x00018500U;
        constexpr std::uint32_t data = 0x00002500U;
        constexpr std::uint32_t initial_merge_value = 0xAABBCCDDU;
        constexpr std::uint32_t sampled_word = 0x11223344U;
        const auto verify_distinct_destinations = [&](auto& memory) {
            static CpuState cpu{};
            cpu = CpuState{};
            if (memory.write32(code, 0x8CA20000U) !=
                    nemesis::mips::MemoryAccess::success || // LW r2, 0(r5)
                memory.write32(code + 4U, 0x88A30001U) !=
                    nemesis::mips::MemoryAccess::success || // LWL r3, 1(r5)
                memory.write32(code + 8U, 0x98A30002U) !=
                    nemesis::mips::MemoryAccess::success || // LWR r3, 2(r5)
                memory.write32(code + 12U, 0x00602021U) !=
                    nemesis::mips::MemoryAccess::success || // ADDU r4, r3, r0
                memory.write32(data, sampled_word) !=
                    nemesis::mips::MemoryAccess::success)
                return false;

            cpu.set_pc(0x80018500U);
            cpu.set_next_pc(0x80018504U);
            cpu.write_gpr(2U, 0x55667788U);
            cpu.write_gpr(3U, initial_merge_value);
            cpu.write_gpr(5U, data);

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 2U ||
                cpu.read_gpr(2U) != 0x55667788U)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 3U ||
                cpu.pending_load_value() != 0x3344CCDDU ||
                cpu.read_gpr(2U) != sampled_word ||
                cpu.read_gpr(3U) != initial_merge_value)
                return false;

            if (step_instruction(cpu, memory) != StepResult::executed ||
                !cpu.has_pending_load() ||
                cpu.pending_load_register() != 3U ||
                cpu.pending_load_value() != 0x33441122U ||
                cpu.read_gpr(3U) != 0x3344CCDDU)
                return false;

            return step_instruction(cpu, memory) == StepResult::executed &&
                cpu.read_gpr(4U) == 0x3344CCDDU &&
                cpu.read_gpr(3U) == 0x33441122U &&
                !cpu.has_pending_load();
        };

        GuestMemory reference_memory{};
        auto bus_memory_heap_21 = std::make_unique<PsxBus>();
        auto& bus_memory = *bus_memory_heap_21;
        if (!require(verify_distinct_destinations(reference_memory),
                "merge forwarding stays isolated from a different pending-load GPR") ||
            !require(verify_distinct_destinations(bus_memory),
                "distinct-destination merge forwarding survives production PsxBus path"))
            return false;
    }

    // DCIC store-discard must stop every ordinary CPU store before the
    // timed PsxBus adapter can enqueue it in the CPU W-buffer.
    {
        constexpr std::uint32_t code = 0x80018600U;
        constexpr std::uint32_t data = 0x80002600U;
        constexpr std::uint32_t initial = 0x11223344U;
        constexpr std::uint32_t replacement = 0xAABBCCDDU;
        constexpr std::array<std::uint32_t, 5U> stores{{
            0xA0220000U, // SB r2, 0(r1)
            0xA4220002U, // SH r2, 2(r1)
            0xAC220000U, // SW r2, 0(r1)
            0xA8220001U, // SWL r2, 1(r1)
            0xB8220002U  // SWR r2, 2(r1)
        }};
        auto bus_heap_22 = std::make_unique<PsxBus>();
        auto& bus = *bus_heap_22;
        if (!require(bus.write32(data, initial) ==
                nemesis::mips::MemoryAccess::success,
                "DCIC W-buffer regression data setup"))
            return false;

        for (std::size_t index = 0U; index < stores.size(); ++index) {
            const auto instruction_address = code +
                static_cast<std::uint32_t>(index * 4U);
            if (!require(bus.write32(instruction_address, stores[index]) ==
                    nemesis::mips::MemoryAccess::success,
                    "DCIC W-buffer regression instruction setup"))
                return false;

            static CpuState discarded{};

            discarded = CpuState{};
            discarded.set_pc(instruction_address);
            discarded.set_next_pc(instruction_address + 4U);
            discarded.write_gpr(1U, data);
            discarded.write_gpr(2U, replacement);
            discarded.write_cop0(nemesis::mips::cop0_dcic, 1U << 12U);
            std::uint32_t observed = 0U;
            const auto store_result = step_instruction(discarded, bus);
            const auto read_result = bus.read32(data, observed);
            if (store_result != StepResult::executed ||
                !discarded.write_queue().empty() ||
                read_result != nemesis::mips::MemoryAccess::success ||
                observed != initial) {
                std::cerr << "[FAIL] DCIC W-buffer store index=" << index
                    << " opcode=0x" << std::hex << stores[index]
                    << " result=" << static_cast<unsigned>(store_result)
                    << " queue=" << std::dec << discarded.write_queue().size()
                    << " read=0x" << std::hex << observed << std::dec << '\n';
                return false;
            }
        }

        static CpuState normal{};

        normal = CpuState{};
        normal.set_pc(code + 0x40U);
        normal.set_next_pc(code + 0x44U);
        normal.write_gpr(1U, data);
        normal.write_gpr(2U, replacement);
        if (!require(bus.write32(code + 0x40U, 0xAC220000U) ==
                nemesis::mips::MemoryAccess::success &&
                step_instruction(normal, bus) == StepResult::executed &&
                normal.write_queue().size() == 1U &&
                normal.write_queue().front() != nullptr &&
                normal.write_queue().front()->value == replacement,
                "ordinary SW still enters CPU W-buffer when DCIC discard is clear"))
            return false;
    }

    return true;
}
