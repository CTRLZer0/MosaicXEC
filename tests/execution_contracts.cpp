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
#include <mosaic/exec/XECTraceMaterializer.h>
#include <mosaic/exec/XECWorkload.h>
#if MOSAICXEC_HAS_DBT
#include <mosaic/dbt/TranslationEngine.h>
#endif
using namespace mosaic::exec;
namespace {
XIRInstruction op(XIROpcode code,uint32_t dst=0,uint32_t a=0,uint32_t b=0,uint64_t imm=0){return{static_cast<uint32_t>(code),dst,a,b,imm};}
#if MOSAICXEC_HAS_DBT
class Decoder final:public mosaic::dbt::GuestBlockDecoder{public:mosaic::dbt::DBTStatus decodeBlock(uint64_t,std::span<const std::byte>,std::vector<XIRInstruction>&out)override{out={op(XIROpcode::Nop)};return mosaic::dbt::DBTStatus::ok();}};
#endif
}
int main(){
    const std::array cpuProgram={op(XIROpcode::MoveImmediate,0,0,0,2),op(XIROpcode::MoveImmediate,1,0,0,3),op(XIROpcode::Add,2,0,1),op(XIROpcode::Halt)};
    XECCompiledProgram compiled;std::string diagnostic;assert(XECCompiler::compile(cpuProgram,compiled,diagnostic));assert(compiled.superinstructionCount==1);std::array<std::byte,64> memory{};XECMachineState state{};XECCPUExecutor cpu;auto result=cpu.execute(compiled,memory,state,16);assert(result.status==XECStatus::Halted);assert(state.registers[2]==5);assert(state.steps==4);

    XECProfiler profiler;const XECBlockKey block{0x1000,1};assert(profiler.registerBlock(block,cpuProgram));const XECWorkloadKey traceKey=XECWorkloadKey::trace(0x12345678);assert(profiler.registerWorkload(traceKey,cpuProgram));assert(profiler.workloadCount()==2);assert(profiler.recordExecution(block,false,4,1,false));assert(profiler.recordExecution(traceKey,true,4,8,true));assert(profiler.snapshot(block)->cpuExecutions==1);assert(profiler.snapshot(traceKey)->metalExecutions==1);

    XECAdaptiveScheduler scheduler({.costModel={.explorationAfterExecutions=1,.minimumSamplesForWinner=1}});assert(scheduler.registerBlock(block,cpuProgram));assert(scheduler.registerWorkload(traceKey,cpuProgram));XECAdaptiveExecutionSample cpuSample{.variant=XECBackendVariant::CPU,.submissionBackend=XECSubmissionBackend::CPU,.contextCount=1,.executedInstructions=4,.readyContexts=1,.timing={.endToEndNanoseconds=100}};assert(scheduler.recordExecution(block,cpuSample));assert(scheduler.recordExecution(traceKey,cpuSample));assert(scheduler.recordCompilation(traceKey,XECBackendVariant::MetalHot,25));assert(!scheduler.estimate(block,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());assert(!scheduler.estimate(traceKey,XECBackendVariant::MetalHot,XECSubmissionBackend::ClassicMetal,1).has_value());assert(scheduler.telemetry(block)->executionCount==1);assert(scheduler.telemetry(traceKey)->executionCount==1);

    XECTranslationCache cache;const std::array a={op(XIROpcode::Nop)};const std::array b={op(XIROpcode::MoveImmediate,3,0,0,9)};assert(cache.insert({0x2000,1},a,diagnostic,{.fallthroughGuestAddress=0x2010}));assert(cache.insert({0x2010,1},b,diagnostic));XECTraceProfiler edges({.minimumEdgeSamples=2,.minimumConfidence=.75,.maximumTraceBlocks=4});assert(edges.recordTransition({0x2000,1},{0x2010,1},4));auto trace=selectAndMaterializeXECTrace(edges,{0x2000,1},cache);assert(trace.succeeded());assert(trace.plan.boundaries.size()==2);assert(trace.plan.program.size()==2);assert(trace.plan.fingerprint!=0);

    XECVirtualJITRegistry registry;XECVirtualJITMutation mutation;assert(registry.registerRegion(0x100000,4096,XECGuestProtection::Read|XECGuestProtection::Write,mutation,diagnostic));const auto firstGeneration=mutation.generation;assert(registry.protectRange(0x100000,4096,XECGuestProtection::Read|XECGuestProtection::Execute,mutation,diagnostic));assert(mutation.generation>firstGeneration);auto region=registry.lookup(0x100100);assert(region&&region->logicallyExecutable()&&!region->logicallyWritable());assert((MosaicXECJITHostProtection(MOSAIC_XEC_GUEST_PROT_EXEC)&MOSAIC_XEC_GUEST_PROT_EXEC)==0);

    uint32_t encoded=0;assert(encodeXECARM64GatewayBranch(0x4000,0x5000,false,encoded));auto indirect=decodeXECARM64IndirectBranch(0xd61f0200U);assert(indirect.supported()&&indirect.targetRegister==16);

#if MOSAICXEC_HAS_DBT
    mosaic::dbt::TranslationEngine engine;Decoder decoder;std::array<std::byte,4> bytes{};mosaic::dbt::XIRTranslatedBlock translated;assert(engine.translateToXIR({.guestPC=0x3000,.generation=7,.guestCode=bytes,.fallthroughGuestAddress=0x3010},decoder,cache,translated));assert(translated.translation);assert(translated.translation->metadata.fallthroughGuestAddress==0x3010);
#endif
    return 0;
}
