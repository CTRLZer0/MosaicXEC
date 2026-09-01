#include <mosaic/exec/XIRDataflow.h>
#include <mosaic/exec/XIRAnalysis.h>
#include <algorithm>
#include <array>
#include <exception>
namespace mosaic::exec {
namespace { constexpr int64_t kNoWave = -1; void dependAfter(int64_t priorWave, uint32_t& wave) noexcept { if (priorWave < 0) return; const auto candidate = static_cast<uint64_t>(priorWave) + 1; wave = static_cast<uint32_t>(std::max<uint64_t>(wave, candidate)); } }
XIRDataflowBuildResult buildRegisterDataflowPlan(std::span<const XIRInstruction> program) {
    XIRDataflowBuildResult result; const auto validation = validateXIR(program);
    if (!validation.valid()) { result.error = XIRDataflowError::InvalidXIR; result.diagnostic = "register dataflow scheduling requires structurally valid XIR"; return result; }
    for (const auto& instruction : program) if (!xirInstructionAccess(instruction).dataflowEligible) { result.error = XIRDataflowError::UnsupportedSideEffect; result.diagnostic = "register dataflow scheduling rejects memory/control-flow/terminal XIR"; return result; }
    std::array<int64_t, 32> lastRegisterWrite; std::array<int64_t, 32> lastRegisterRead; lastRegisterWrite.fill(kNoWave); lastRegisterRead.fill(kNoWave); int64_t lastPredicateWrite = kNoWave;
    try {
        result.plan.instructionCount = program.size(); result.plan.waveByInstruction.resize(program.size()); uint32_t maximumWave = 0;
        for (size_t index = 0; index < program.size(); ++index) {
            const auto access = xirInstructionAccess(program[index]); uint32_t wave = 0;
            for (uint32_t reg = 0; reg < 32; ++reg) { const uint32_t bit = uint32_t{1} << reg; if ((access.readRegisterMask & bit) != 0) dependAfter(lastRegisterWrite[reg], wave); }
            for (uint32_t reg = 0; reg < 32; ++reg) { const uint32_t bit = uint32_t{1} << reg; if ((access.writeRegisterMask & bit) == 0) continue; dependAfter(lastRegisterWrite[reg], wave); dependAfter(lastRegisterRead[reg], wave); }
            if (access.readsPredicate) dependAfter(lastPredicateWrite, wave); if (access.writesPredicate) { dependAfter(lastPredicateWrite, wave); result.plan.writesPredicate = true; }
            result.plan.waveByInstruction[index] = wave; maximumWave = std::max(maximumWave, wave);
            for (uint32_t reg = 0; reg < 32; ++reg) { const uint32_t bit = uint32_t{1} << reg; if ((access.readRegisterMask & bit) != 0) lastRegisterRead[reg] = std::max<int64_t>(lastRegisterRead[reg], wave); }
            for (uint32_t reg = 0; reg < 32; ++reg) { const uint32_t bit = uint32_t{1} << reg; if ((access.writeRegisterMask & bit) == 0) continue; lastRegisterWrite[reg] = wave; lastRegisterRead[reg] = kNoWave; }
            if (access.writesPredicate) lastPredicateWrite = wave;
        }
        result.plan.waves.resize(static_cast<size_t>(maximumWave) + 1);
        for (size_t index = 0; index < result.plan.waveByInstruction.size(); ++index) result.plan.waves[result.plan.waveByInstruction[index]].instructionIndices.push_back(static_cast<uint32_t>(index));
        for (const auto& wave : result.plan.waves) result.plan.maximumParallelWidth = std::max(result.plan.maximumParallelWidth, wave.instructionIndices.size());
    } catch (const std::exception&) { result.error = XIRDataflowError::EmptyPlan; result.plan = {}; result.diagnostic = "failed to allocate XIR dataflow schedule"; return result; }
    if (result.plan.waves.empty()) { result.error = XIRDataflowError::EmptyPlan; result.diagnostic = "XIR dataflow scheduler produced no waves"; }
    return result;
}
}  // namespace mosaic::exec
