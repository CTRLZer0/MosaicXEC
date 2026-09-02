/* MosaicXEC portable execution integration contracts. SPDX-License-Identifier: AGPL-3.0-only */
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <mosaic/exec/XECARM64Gateway.h>
#include <mosaic/exec/XECAdaptiveScheduler.h>
#include <mosaic/exec/XECExecutor.h>
#include <mosaic/exec/XECJITBridge.h>
#include <mosaic/exec/XECVirtualJIT.h>
#include <mosaic/exec/XECPersistentState.h>
#include <mosaic/exec/XECTraceMaterializer.h>
#include <mosaic/exec/XECWorkload.h>
using namespace mosaic::exec;
namespace {
XIRInstruction op(XIROpcode code,uint32_t dst=0,uint32_t a=0,uint32_t b=0,uint64_t imm=0){return{static_cast<uint32_t>(code),dst,a,b,imm};}
}
int main(){
    const std::array cpuProgram={op(XIROpcode::MoveImmediate,0,0,0,2),op(XIROpcode::MoveImmediate,1,0,0,3),op(XIROpcode::Add,2,0,1),op(XIROpcode::Halt)};
    XECCompiledProgram compiled;std::string diagnostic;assert(XECCompiler::compile(cpuProgram,compiled,diagnostic));assert(compiled.superinstructionCount==1);std::array<std::byte,64> memory{};XECMachineState state{};XECCPUExecutor cpu;auto result=cpu.execute(compiled,memory,state,16);assert(result.status==XECStatus::Halted);assert(state.registers[2]==5);assert(state.steps==4);

    XECProfiler profiler;const XECBlockKey block{0x1000,1};assert(profiler.registerBlock(block,cpuProgram));const XECWorkloadKey traceKey=XECWorkloadKey::trace(0x12345678);assert(profiler.registerWorkload(traceKey,cpuProgram));assert(profiler.workloadCount()==2);assert(profiler.recordExecution(block,false,4,1,false));assert(profiler.recordExecution(traceKey,true,4,8,true));assert(profiler.snapshot(block)->cpuExecutions==1);assert(profiler.snapshot(traceKey)->metalExecutions==1);

    XECAdaptiveScheduler scheduler({.costModel={.explorationAfterExecutions=1,.minimumSamplesForWinner=1}});assert(scheduler.registerBlock(block,cpuProgram));assert(scheduler.registerWorkload(traceKey,cpuProgram));XECAdaptiveExecutionSample cpuSample{.variant=XECBackendVariant::CPU,.submissionBackend=XECSubmissionBackend::CPU,.contextCount=1,.executedInstructions=4,.readyContexts=1,.timing={.endToEndNanoseconds=100}};assert(scheduler.recordExecution(block,cpuSample));assert(scheduler.recordExecution(traceKey,cpuSample));assert(scheduler.recordCompilation(traceKey,XECBackendVariant::MetalHot,25));assert(!scheduler.estimate(block,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());assert(!scheduler.estimate(traceKey,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());assert(scheduler.telemetry(block)->executionCount==1);assert(scheduler.telemetry(traceKey)->executionCount==1);

    XECTranslationCache cache;const std::array a={op(XIROpcode::Nop)};const std::array b={op(XIROpcode::MoveImmediate,3,0,0,9)};assert(cache.insert({0x2000,1},a,diagnostic,{.fallthroughGuestAddress=0x2010}));assert(cache.insert({0x2010,1},b,diagnostic));XECTraceProfiler edges({.minimumEdgeSamples=2,.minimumConfidence=.75,.maximumTraceBlocks=4});assert(edges.recordTransition({0x2000,1},{0x2010,1},4));auto trace=selectAndMaterializeXECTrace(edges,{0x2000,1},cache);assert(trace.succeeded());assert(trace.plan.boundaries.size()==2);assert(trace.plan.program.size()==2);assert(trace.plan.fingerprint!=0);assert(edges.snapshotEdges().size()==1);

    XECVirtualJITRegistry registry;XECVirtualJITMutation mutation;assert(registry.registerRegion(0x100000,4096,XECGuestProtection::Read|XECGuestProtection::Write,mutation,diagnostic));const auto firstGeneration=mutation.generation;assert(registry.protectRange(0x100000,4096,XECGuestProtection::Read|XECGuestProtection::Execute,mutation,diagnostic));assert(mutation.generation>firstGeneration);auto region=registry.lookup(0x100100);assert(region&&region->logicallyExecutable()&&!region->logicallyWritable());assert((MosaicXECJITHostProtection(MOSAIC_XEC_GUEST_PROT_EXEC)&MOSAIC_XEC_GUEST_PROT_EXEC)==0);

    uint32_t encoded=0;assert(encodeXECARM64GatewayBranch(0x4000,0x5000,false,encoded));auto indirect=decodeXECARM64IndirectBranch(0xd61f0200U);assert(indirect.supported()&&indirect.targetRegister==16);

    // Persistent adaptive knowledge is keyed by stable source identity + XIR
    // content/domain rather than runtime guest address, allowing ASLR or emulator
    // remapping without collapsing unrelated blocks that happen to lower alike.
    const XECBlockKey oldMapping{0x500000,3};
    XECAdaptiveScheduler learned({.costModel={.explorationAfterExecutions=1,.minimumSamplesForWinner=1}});
    assert(learned.registerBlock(oldMapping,cpuProgram));
    assert(learned.recordExecution(oldMapping,cpuSample));
    XECAdaptiveExecutionSample metalSample{.variant=XECBackendVariant::MetalHot,.submissionBackend=XECSubmissionBackend::ClassicMetal,.contextCount=1,.executedInstructions=4,.readyContexts=1,.resident=true,.timing={.endToEndNanoseconds=40,.submissionNanoseconds=4,.queueNanoseconds=3,.gpuNanoseconds=25}};
    assert(learned.recordExecution(oldMapping,metalSample));
    assert(learned.recordCompilation(oldMapping,XECBackendVariant::MetalHot,20));

    constexpr uint64_t domain=0x5845432d44425431ULL;
    constexpr uint64_t environment=0x4150504c452d4d31ULL;
    const auto persistentIdentity=makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,cpuProgram,domain,2,0x5000);
    const auto persistentA=makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,a,domain,2,0x2000);
    const auto persistentB=makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,b,domain,2,0x2010);
    assert(persistentIdentity.valid()&&persistentA.valid()&&persistentB.valid());
    assert(persistentIdentity==makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,cpuProgram,domain,2,0x5000));
    assert(!(persistentIdentity==makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,cpuProgram,domain+1,2,0x5000)));
    const auto identicalXIRDifferentSource=makeXECPersistentWorkloadIdentity(XECWorkloadKind::Block,a,domain,2,0x3000);
    assert(!(persistentA==identicalXIRDifferentSource));

    XECPersistentState knowledge;
    assert(knowledge.capture(persistentIdentity,xecWorkloadKey(oldMapping),learned,environment,diagnostic));
    const std::array oldBindings={XECPersistentBlockBinding{persistentA,{0x2000,1}},XECPersistentBlockBinding{persistentB,{0x2010,1}}};
    assert(knowledge.captureTransitions(oldBindings,edges,diagnostic));
    assert(knowledge.snapshot().recordCount==1);
    assert(knowledge.snapshot().transitionCount==1);
    std::vector<std::byte> blob;
    assert(knowledge.serialize(blob,diagnostic));
    assert(!blob.empty());

    XECPersistentState decoded;
    assert(XECPersistentState::deserialize(blob,decoded,diagnostic));
    std::vector<std::byte> deterministic;
    assert(decoded.serialize(deterministic,diagnostic));
    assert(deterministic==blob);

    const XECBlockKey newMapping{0x7f001000,19};
    XECAdaptiveScheduler warm({.costModel={.explorationAfterExecutions=1,.minimumSamplesForWinner=1}});
    assert(warm.registerBlock(newMapping,cpuProgram));
    assert(decoded.restore(persistentIdentity,xecWorkloadKey(newMapping),warm,environment,{},diagnostic));
    assert(warm.telemetry(newMapping)->executionCount==2);
    assert(warm.estimate(newMapping,XECBackendVariant::CPU,XECSubmissionBackend::CPU,1).has_value());
    assert(warm.estimate(newMapping,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());
    XECVariantAvailability availability;availability.classicMetal={.submission=true,.metalHot=true,.metalHotResident=true};
    const auto warmDecision=warm.decide(newMapping,1,128,availability);
    assert(warmDecision.has_value());
    assert(warmDecision->variant==XECBackendVariant::MetalHot);
    assert(warmDecision->reason==XECAdaptiveDecisionReason::MeasuredWinner);

    // Trace topology is also stable-source addressed. The same A -> B transition
    // can seed a new process even when both blocks receive unrelated addresses
    // and generations.
    const XECBlockKey remappedA{0x710000,7};
    const XECBlockKey remappedB{0x930000,11};
    const std::array newBindings={XECPersistentBlockBinding{persistentA,remappedA},XECPersistentBlockBinding{persistentB,remappedB}};
    XECTraceProfiler warmEdges({.minimumEdgeSamples=2,.minimumConfidence=.75,.maximumTraceBlocks=4});
    assert(decoded.restoreTransitions(newBindings,warmEdges,diagnostic)==1);
    const auto successor=warmEdges.dominantSuccessor(remappedA);
    assert(successor.has_value());
    assert(successor->key.to==remappedB);
    assert(successor->executions==4);

    // Behavioral hotness may survive an environment change, but measured costs
    // are not reused unless the embedding host explicitly opts in.
    XECAdaptiveScheduler moved({.costModel={.explorationAfterExecutions=1,.minimumSamplesForWinner=1}});
    assert(moved.registerBlock(newMapping,cpuProgram));
    assert(decoded.restore(persistentIdentity,xecWorkloadKey(newMapping),moved,environment+1,{},diagnostic));
    assert(moved.telemetry(newMapping)->executionCount==2);
    assert(!moved.estimate(newMapping,XECBackendVariant::CPU,XECSubmissionBackend::CPU,1).has_value());
    assert(!moved.estimate(newMapping,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());

    // Corruption must fail closed rather than seeding the scheduler with bad
    // timing, hotness or trace data.
    auto corrupted=blob;corrupted[corrupted.size()/2]^=std::byte{0x01};
    XECPersistentState rejected;
    assert(!XECPersistentState::deserialize(corrupted,rejected,diagnostic));
    return 0;
}
