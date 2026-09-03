/* MosaicXEC guest-neutral scalar primitive contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include <mosaic/exec/XECExecutionEngine.h>
#include <mosaic/exec/XECExecutor.h>
#include <mosaic/exec/XECScalarFP.h>

using namespace mosaic::exec;

namespace {

XIRInstruction op(XIROpcode code,
                  uint32_t dst = 0,
                  uint32_t a = 0,
                  uint32_t b = 0,
                  uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, a, b, imm};
}

struct RunResult {
    XECMachineState state{};
    std::array<std::byte, 64> memory{};
    XECStatus status = XECStatus::BackendFailure;
};

RunResult runBaseline(std::span<const XIRInstruction> program) {
    RunResult out;
    XECCompiledProgram compiled;
    std::string diagnostic;
    assert(XECCompiler::compile(program, compiled, diagnostic));
    XECCPUExecutor executor;
    const auto result = executor.execute(compiled, out.memory, out.state, 256);
    out.status = result.status;
    return out;
}

RunResult runPrepared(std::span<const XIRInstruction> program,
                      XECPreparedExecutionTelemetry& telemetry) {
    RunResult out;
    XECExecutionEngine engine;
    XECPreparedProgram prepared;
    std::string diagnostic;
    assert(engine.prepare(program, prepared, diagnostic));
    const auto result = engine.execute(prepared, out.memory, out.state, 256, &telemetry);
    out.status = result.status;
    return out;
}

void assertSame(const RunResult& lhs, const RunResult& rhs) {
    assert(lhs.status == rhs.status);
    assert(lhs.state.programCounter == rhs.state.programCounter);
    assert(lhs.state.steps == rhs.state.steps);
    assert(lhs.state.predicate == rhs.state.predicate);
    assert(lhs.state.status == rhs.state.status);
    for (size_t i = 0; i < 32; ++i)
        assert(lhs.state.registers[i] == rhs.state.registers[i]);
    assert(lhs.memory == rhs.memory);
}

}  // namespace

int main() {
    const std::array program = {
        op(XIROpcode::MoveImmediate, 0, 0, 0, 8),
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0x1122334455667788ULL),
        op(XIROpcode::Store8, 0, 0, 1, 0),
        op(XIROpcode::Store16, 0, 0, 1, 2),
        op(XIROpcode::Store32, 0, 0, 1, 4),
        op(XIROpcode::Load8, 2, 0, 0, 0),
        op(XIROpcode::Load16, 3, 0, 0, 2),
        op(XIROpcode::Load32, 4, 0, 0, 4),

        op(XIROpcode::MoveImmediate, 5, 0, 0, 0x80),
        op(XIROpcode::Store8, 0, 0, 5, 12),
        op(XIROpcode::Load8Signed, 6, 0, 0, 12),
        op(XIROpcode::MoveImmediate, 7, 0, 0, 0x8001),
        op(XIROpcode::Store16, 0, 0, 7, 14),
        op(XIROpcode::Load16Signed, 8, 0, 0, 14),

        op(XIROpcode::MoveImmediate, 9, 0, 0, 2),
        op(XIROpcode::Multiply, 10, 2, 9),
        op(XIROpcode::MoveImmediate, 11, 0, 0, 0xfffffffffffffff0ULL),
        op(XIROpcode::ShiftRightArithmetic, 12, 11, 9),
        op(XIROpcode::MoveImmediate, 13, 0, 0, 0x12345678),
        op(XIROpcode::MoveImmediate, 14, 0, 0, 8),
        op(XIROpcode::RotateRight32, 15, 13, 14),

        op(XIROpcode::SetEqual, 16, 2, 2),
        op(XIROpcode::SetNotEqual, 17, 2, 3),
        op(XIROpcode::SetLessUnsigned, 18, 2, 3),
        op(XIROpcode::MoveImmediate, 19, 0, 0, 0xffffffffffffffffULL),
        op(XIROpcode::MoveImmediate, 20, 0, 0, 1),
        op(XIROpcode::SetLessSigned, 21, 19, 20),
        op(XIROpcode::Halt),
    };

    const auto baseline = runBaseline(program);
    assert(baseline.status == XECStatus::Halted);
    assert(baseline.state.registers[2] == 0x88U);
    assert(baseline.state.registers[3] == 0x7788U);
    assert(baseline.state.registers[4] == 0x55667788U);
    assert(baseline.state.registers[6] == 0xffffffffffffff80ULL);
    assert(baseline.state.registers[8] == 0xffffffffffff8001ULL);
    assert(baseline.state.registers[10] == 0x110U);
    assert(baseline.state.registers[12] == 0xfffffffffffffffcULL);
    assert(baseline.state.registers[15] == 0x78123456U);
    assert(baseline.state.registers[16] == 1U);
    assert(baseline.state.registers[17] == 1U);
    assert(baseline.state.registers[18] == 1U);
    assert(baseline.state.registers[21] == 1U);

    XECPreparedExecutionTelemetry telemetry{};
    const auto prepared = runPrepared(program, telemetry);
    assertSame(baseline, prepared);
    assert(telemetry.fallbackInstructions != 0);

    const std::array fpProgram = {
        op(XIROpcode::MoveImmediate, 0, 0, 0, 0x3FC00000U),       // 1.5f
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0x40100000U),       // 2.25f
        op(XIROpcode::FPAdd32, 2, 0, 1),                          // 3.75f
        op(XIROpcode::FPSub32, 3, 1, 0),                          // 0.75f
        op(XIROpcode::FPMul32, 4, 0, 1),                          // 3.375f
        op(XIROpcode::FPDiv32, 5, 1, 0),                          // 1.5f
        op(XIROpcode::MoveImmediate, 6, 0, 0, 0x3FF8000000000000ULL), // 1.5
        op(XIROpcode::MoveImmediate, 7, 0, 0, 0x4000000000000000ULL), // 2.0
        op(XIROpcode::FPAdd64, 8, 6, 7),                          // 3.5
        op(XIROpcode::FPSub64, 9, 7, 6),                          // 0.5
        op(XIROpcode::FPMul64, 10, 6, 7),                         // 3.0
        op(XIROpcode::FPDiv64, 11, 7, 6),                         // 4/3
        op(XIROpcode::MoveImmediate, 12, 0, 0, 0x7FC01234U),
        op(XIROpcode::FPAdd32, 13, 12, 0),
        op(XIROpcode::Halt),
    };

    const auto fpBaseline = runBaseline(fpProgram);
    assert(fpBaseline.status == XECStatus::Halted);
    assert(fpBaseline.state.registers[2] == 0x40700000U);
    assert(fpBaseline.state.registers[3] == 0x3F400000U);
    assert(fpBaseline.state.registers[4] == 0x40580000U);
    assert(fpBaseline.state.registers[5] == 0x3FC00000U);
    assert(fpBaseline.state.registers[8] == 0x400C000000000000ULL);
    assert(fpBaseline.state.registers[9] == 0x3FE0000000000000ULL);
    assert(fpBaseline.state.registers[10] == 0x4008000000000000ULL);
    assert(fpBaseline.state.registers[11] == XECScalarFP::div64(
        0x4000000000000000ULL, 0x3FF8000000000000ULL));
    assert(fpBaseline.state.registers[13] == XECScalarFP::kCanonicalNaN32);

    XECPreparedExecutionTelemetry fpTelemetry{};
    const auto fpPrepared = runPrepared(fpProgram, fpTelemetry);
    assertSame(fpBaseline, fpPrepared);
    assert(fpTelemetry.fallbackInstructions >= 9U);

    constexpr uint32_t kStatusRegister = 20U;
    const std::array checkedFP = {
        op(XIROpcode::MoveImmediate, kStatusRegister, 0, 0, 0U),
        op(XIROpcode::MoveImmediate, 0, 0, 0, 0x3F800000U),       // 1.0
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0x33000000U),       // 2^-25
        op(XIROpcode::FPAdd32Checked, 2, 0, 1, kStatusRegister),
        op(XIROpcode::MoveImmediate, 3, 0, 0, 0x7F800000U),       // +inf
        op(XIROpcode::MoveImmediate, 4, 0, 0, 0xFF800000U),       // -inf
        op(XIROpcode::FPAdd32Checked, 5, 3, 4, kStatusRegister),
        op(XIROpcode::MoveImmediate, 6, 0, 0, 0x7FC12345U),       // qNaN payload
        op(XIROpcode::FPAdd32Checked, 7, 6, 0, kStatusRegister),
        op(XIROpcode::MoveImmediate, 8, 0, 0, 0x7F812345U),       // sNaN payload
        op(XIROpcode::FPAdd32Checked, 9, 8, 0, kStatusRegister),
        op(XIROpcode::MoveImmediate, 10, 0, 0, 0x7F7FFFFFU),      // max finite
        op(XIROpcode::FPAdd32Checked, 11, 10, 10, kStatusRegister),
        op(XIROpcode::Halt),
    };

    const auto checkedBaseline = runBaseline(checkedFP);
    assert(checkedBaseline.status == XECStatus::Halted);
    assert(checkedBaseline.state.registers[2] == 0x3F800000U);
    assert(checkedBaseline.state.registers[5] == XECScalarFP::kCanonicalNaN32);
    assert(checkedBaseline.state.registers[7] == 0x7FC12345U);
    assert(checkedBaseline.state.registers[9] == 0x7FC12345U);
    assert(checkedBaseline.state.registers[11] == 0x7F800000U);

    const uint32_t expectedSticky =
        static_cast<uint32_t>(XECFPException::Invalid) |
        static_cast<uint32_t>(XECFPException::Overflow) |
        static_cast<uint32_t>(XECFPException::Inexact);
    assert(checkedBaseline.state.registers[kStatusRegister] == expectedSticky);

    XECPreparedExecutionTelemetry checkedTelemetry{};
    const auto checkedPrepared = runPrepared(checkedFP, checkedTelemetry);
    assertSame(checkedBaseline, checkedPrepared);
    assert(checkedTelemetry.fallbackInstructions >= 6U);

    // Workload checked operations share one sticky register. This sequence
    // mirrors what a VMLA lowering needs: checked multiply feeds checked add in
    // the same prepared program. Division also proves the distinct DZ status.
    const std::array checkedWorkload = {
        op(XIROpcode::MoveImmediate, kStatusRegister, 0, 0, 0U),
        op(XIROpcode::MoveImmediate, 0, 0, 0, 0x3FC00000U),       // 1.5
        op(XIROpcode::MoveImmediate, 1, 0, 0, 0x40000000U),       // 2.0
        op(XIROpcode::FPMul32Checked, 2, 0, 1, kStatusRegister),  // 3.0
        op(XIROpcode::FPSub32Checked, 3, 2, 0, kStatusRegister),  // 1.5
        op(XIROpcode::FPAdd32Checked, 4, 3, 0, kStatusRegister),  // 3.0
        op(XIROpcode::FPDiv32Checked, 5, 2, 1, kStatusRegister),  // 1.5
        op(XIROpcode::MoveImmediate, 6, 0, 0, 0U),
        op(XIROpcode::FPDiv32Checked, 7, 0, 6, kStatusRegister),  // +inf, DZ
        op(XIROpcode::MoveImmediate, 8, 0, 0, 0x7F800000U),
        op(XIROpcode::FPMul32Checked, 9, 6, 8, kStatusRegister),  // 0*inf -> Invalid
        op(XIROpcode::Halt),
    };

    const auto workloadBaseline = runBaseline(checkedWorkload);
    assert(workloadBaseline.status == XECStatus::Halted);
    assert(workloadBaseline.state.registers[2] == 0x40400000U);
    assert(workloadBaseline.state.registers[3] == 0x3FC00000U);
    assert(workloadBaseline.state.registers[4] == 0x40400000U);
    assert(workloadBaseline.state.registers[5] == 0x3FC00000U);
    assert(workloadBaseline.state.registers[7] == 0x7F800000U);
    assert(workloadBaseline.state.registers[9] == XECScalarFP::kCanonicalNaN32);
    const uint32_t workloadSticky =
        static_cast<uint32_t>(XECFPException::Invalid) |
        static_cast<uint32_t>(XECFPException::DivideByZero);
    assert(workloadBaseline.state.registers[kStatusRegister] == workloadSticky);

    XECPreparedExecutionTelemetry workloadTelemetry{};
    const auto workloadPrepared = runPrepared(checkedWorkload, workloadTelemetry);
    assertSame(workloadBaseline, workloadPrepared);
    assert(workloadTelemetry.fallbackInstructions >= 6U);

    const std::array invalidCheckedImmediate = {
        op(XIROpcode::FPMul32Checked, 2, 0, 1, uint64_t{1} << 8U),
        op(XIROpcode::Halt),
    };
    assert(!validateXIR(invalidCheckedImmediate).valid());

    const std::array outOfBounds = {
        op(XIROpcode::MoveImmediate, 0, 0, 0, 63),
        op(XIROpcode::Load16, 1, 0, 0, 0),
        op(XIROpcode::Halt),
    };
    const auto rejected = runBaseline(outOfBounds);
    assert(rejected.status == XECStatus::InvalidMemoryAccess);
    assert(rejected.state.steps == 2);

    return 0;
}
