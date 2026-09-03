#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <mosaic/exec/XECAdaptiveScheduler.h>
#include <mosaic/exec/XECBatchGeometry.h>
#include <mosaic/exec/XECScalarFP.h>
#include <mosaic/exec/XIRAnalysis.h>
#include <mosaic/exec/XIRDataflow.h>
#include <mosaic/exec/XIRLiveness.h>
#include <mosaic/exec/XIRMemoryFootprint.h>
#include <mosaic/exec/XIRRegisterUsage.h>

using namespace mosaic::exec;

static XIRInstruction op(XIROpcode code, uint32_t dst = 0, uint32_t s0 = 0, uint32_t s1 = 0, uint64_t imm = 0) {
    return {static_cast<uint32_t>(code), dst, s0, s1, imm};
}

int main() {
    const std::vector<XIRInstruction> arithmetic{
        op(XIROpcode::MoveImmediate, 0, 0, 0, 4),
        op(XIROpcode::MoveImmediate, 1, 0, 0, 8),
        op(XIROpcode::Add, 2, 0, 1),
    };
    assert(validateXIR(arithmetic).valid());
    assert(hashXIRContent(arithmetic) != 0);
    const auto usage = analyzeXIRRegisterUsage(arithmetic);
    assert(usage.writesRegister(2));
    const auto dataflow = buildRegisterDataflowPlan(arithmetic);
    assert(dataflow.succeeded());
    assert(dataflow.plan.maximumParallelWidth >= 2);

    const std::vector<XIRInstruction> scalarFP{
        op(XIROpcode::FPAdd32, 2, 0, 1),
        op(XIROpcode::FPMul32, 3, 2, 1),
        op(XIROpcode::FPDiv64, 4, 5, 6),
    };
    assert(validateXIR(scalarFP).valid());
    const auto fpAccess = xirInstructionAccess(scalarFP[0]);
    assert(fpAccess.validOpcode && fpAccess.validRegisters);
    assert(fpAccess.readRegisterMask == ((uint32_t{1} << 0U) | (uint32_t{1} << 1U)));
    assert(fpAccess.writeRegisterMask == (uint32_t{1} << 2U));
    const auto fpProfile = analyzeXIR(scalarFP);
    assert(fpProfile.arithmeticOps == scalarFP.size());
    assert(fpProfile.invalidOpcodes == 0U);

    const std::vector<XIRInstruction> invalidFPImmediate{
        op(XIROpcode::FPAdd32, 2, 0, 1, 1U),
    };
    const auto invalidFP = validateXIR(invalidFPImmediate);
    assert(invalidFP.error == XIRValidationError::InvalidImmediate);
    assert(invalidFP.instructionIndex == 0U);

    // Default-profile scalar FP is specified in raw IEEE-754 bits. These
    // contracts deliberately avoid guest-specific status flags/rounding modes.
    assert(XECScalarFP::add32(0x3FC00000U, 0x40100000U) == 0x40700000U); // 1.5 + 2.25 = 3.75
    assert(XECScalarFP::sub32(0x3FC00000U, 0x40100000U) == 0xBF400000U); // -0.75
    assert(XECScalarFP::mul32(0x3FC00000U, 0x40100000U) == 0x40580000U); // 3.375
    assert(XECScalarFP::div32(0x3FC00000U, 0x40100000U) == 0x3F2AAAABU);
    assert(XECScalarFP::mul32(0x80000000U, 0x40000000U) == 0x80000000U); // -0 * 2 = -0
    assert(XECScalarFP::add32(0x7FA12345U, 0x3F800000U) == XECScalarFP::kCanonicalNaN32);
    assert(XECScalarFP::sub32(0x7F800000U, 0x7F800000U) == XECScalarFP::kCanonicalNaN32);
    assert(XECScalarFP::div32(0x00000000U, 0x00000000U) == XECScalarFP::kCanonicalNaN32);

    assert(XECScalarFP::add64(0x3FF8000000000000ULL, 0x4002000000000000ULL) == 0x400E000000000000ULL);
    assert(XECScalarFP::sub64(0x3FF8000000000000ULL, 0x4002000000000000ULL) == 0xBFE8000000000000ULL);
    assert(XECScalarFP::mul64(0x3FF8000000000000ULL, 0x4002000000000000ULL) == 0x400B000000000000ULL);
    assert(XECScalarFP::div64(0x3FF8000000000000ULL, 0x4002000000000000ULL) == 0x3FE5555555555555ULL);
    assert(XECScalarFP::add64(0x7FF0000000000001ULL, 0x3FF0000000000000ULL) == XECScalarFP::kCanonicalNaN64);
    assert(XECScalarFP::div64(0x0000000000000000ULL, 0x0000000000000000ULL) == XECScalarFP::kCanonicalNaN64);

    const std::vector<XIRInstruction> deadWrite{
        op(XIROpcode::MoveImmediate, 0, 0, 0, 1),
        op(XIROpcode::MoveImmediate, 0, 0, 0, 2),
        op(XIROpcode::Move, 1, 0),
    };
    const auto live = buildXIRLivenessPlan(deadWrite, {.liveOutRegisterMask = uint32_t{1} << 1});
    assert(live.succeeded());
    assert(live.plan.deadPureInstructionCount >= 1);

    const std::vector<XIRInstruction> memoryA{
        op(XIROpcode::MoveImmediate, 0, 0, 0, 64),
        op(XIROpcode::Store64, 0, 0, 1, 0),
    };
    const std::vector<XIRInstruction> memoryB{
        op(XIROpcode::MoveImmediate, 0, 0, 0, 128),
        op(XIROpcode::Load64, 2, 0, 0, 0),
    };
    const auto footprintA = analyzeXIRMemoryFootprint(memoryA);
    const auto footprintB = analyzeXIRMemoryFootprint(memoryB);
    assert(footprintA.writesMemory());
    assert(footprintB.readsMemory());
    assert(!xirMemoryFootprintsConflict(footprintA, footprintB));

    const auto batch0 = xecCPUVectorBatchGeometry(0);
    assert(!batch0.vectorized() && batch0.scalarTailContexts == 0);
    const auto batch1 = xecCPUVectorBatchGeometry(1);
    assert(!batch1.vectorized() && batch1.scalarTailContexts == 1);
    const auto batch5 = xecCPUVectorBatchGeometry(5);
    assert(batch5.vectorizedContexts == 4 && batch5.vectorCount == 2 &&
           batch5.scalarTailContexts == 1);
    const auto batch8 = xecCPUVectorBatchGeometry(8);
    assert(batch8.vectorizedContexts == 8 && batch8.vectorCount == 4 &&
           batch8.scalarTailContexts == 0);
    const auto batch12 = xecCPUVectorBatchGeometry(12);
    assert(batch12.vectorizedContexts == 8 && batch12.vectorCount == 4 &&
           batch12.scalarTailContexts == 4);

    XECAdaptiveScheduler scheduler({
        .costModel = {
            .explorationAfterExecutions = 1,
            .minimumSamplesForWinner = 1,
        },
    });
    const XECWorkloadKey workload = XECWorkloadKey::trace(0x4350555348415045ULL);
    assert(scheduler.registerWorkload(workload, arithmetic));

    const XECCPUExecutionShape vectorX3{
        .topology = XECCPUX8Topology::Vector4,
        .macroWidth = 3,
    };
    const XECCPUExecutionShape hybridX3{
        .topology = XECCPUX8Topology::HybridVector3Scalar2,
        .macroWidth = 3,
    };
    const XECCPUExecutionShape vectorX4{
        .topology = XECCPUX8Topology::Vector4,
        .macroWidth = 4,
    };

    assert(scheduler.recordCPUExecutionShape(workload, {
        .shape = vectorX3,
        .batchDepth = 32,
        .dynamicInstructions = 196608,
        .elapsedNanoseconds = 4625,
    }));
    assert(scheduler.recordCPUExecutionShape(workload, {
        .shape = hybridX3,
        .batchDepth = 32,
        .dynamicInstructions = 196608,
        .elapsedNanoseconds = 4292,
    }));
    assert(scheduler.recordCPUExecutionShape(workload, {
        .shape = vectorX4,
        .batchDepth = 32,
        .dynamicInstructions = 262144,
        .elapsedNanoseconds = 9792,
    }));

    const auto shapeDecision = scheduler.decideCPUExecutionShape(workload, 32, 32);
    assert(shapeDecision.has_value());
    assert(shapeDecision->reason == XECCPUExecutionShapeDecisionReason::MeasuredWinner);
    assert(shapeDecision->shape == hybridX3);
    assert(shapeDecision->estimatedNanosecondsPerXIR > 0.0);

    const auto singleWaveDecision = scheduler.decideCPUExecutionShape(workload, 32, 1);
    assert(singleWaveDecision.has_value());
    assert(singleWaveDecision->reason == XECCPUExecutionShapeDecisionReason::SafeDefault);
    assert(singleWaveDecision->shape.topology == XECCPUX8Topology::Vector4);
    assert(singleWaveDecision->shape.macroWidth == 1);

    return 0;
}
