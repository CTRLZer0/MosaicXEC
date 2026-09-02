#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <mosaic/exec/XECBatchGeometry.h>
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
    return 0;
}
