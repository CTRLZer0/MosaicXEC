#include <mosaic/exec/XIRLiveness.h>
#include <exception>
#include <mosaic/exec/XIRAnalysis.h>
namespace mosaic::exec {
namespace {
[[nodiscard]] bool isPreciseObservationBarrier(const XIRInstruction& instruction) noexcept {
    const XIREffect effects = effectsForInstruction(instruction);
    return hasEffect(effects, XIREffect::ReadsMemory) || hasEffect(effects, XIREffect::WritesMemory) || hasEffect(effects, XIREffect::ControlFlow) || hasEffect(effects, XIREffect::Terminal);
}
}
bool xirInstructionIsDeadPureWrite(const XIRInstruction& instruction, XIRLiveState liveAfter) noexcept {
    const auto access = xirInstructionAccess(instruction); if (!access.validOpcode || !access.validRegisters) return false;
    switch (static_cast<XIROpcode>(instruction.opcode)) {
        case XIROpcode::Nop: return true;
        case XIROpcode::MoveImmediate: case XIROpcode::Move: case XIROpcode::Add: case XIROpcode::Subtract: case XIROpcode::BitAnd: case XIROpcode::BitOr: case XIROpcode::BitXor: case XIROpcode::ShiftLeft: case XIROpcode::ShiftRight:
            return access.writeRegisterMask != 0 && (access.writeRegisterMask & liveAfter.registerMask) == 0;
        case XIROpcode::CompareEqual: return access.writesPredicate && !liveAfter.predicate;
        case XIROpcode::Load64: case XIROpcode::Store64: case XIROpcode::BranchIf: case XIROpcode::Halt: return false;
    }
    return false;
}
XIRLivenessBuildResult buildXIRLivenessPlan(std::span<const XIRInstruction> program, XIRLivenessOptions options) {
    XIRLivenessBuildResult result;
    if (!validateXIR(program).valid()) { result.error = XIRLivenessError::InvalidXIR; result.diagnostic = "XIR liveness analysis requires structurally valid XIR"; return result; }
    try {
        result.plan.liveAfter.resize(program.size()); std::vector<XIRLiveState> writtenBefore(program.size()); uint32_t writtenRegisters = 0; bool predicateWritten = false;
        for (size_t index = 0; index < program.size(); ++index) { writtenBefore[index] = {.registerMask = writtenRegisters, .predicate = predicateWritten}; const auto access = xirInstructionAccess(program[index]); writtenRegisters |= access.writeRegisterMask; if (access.writesPredicate) predicateWritten = true; }
        uint32_t liveRegisters = options.liveOutRegisterMask; bool predicateLive = options.predicateLiveOut;
        for (size_t index = program.size(); index-- > 0;) {
            result.plan.liveAfter[index] = {.registerMask = liveRegisters, .predicate = predicateLive}; const auto access = xirInstructionAccess(program[index]); liveRegisters &= ~access.writeRegisterMask; liveRegisters |= access.readRegisterMask; if (access.writesPredicate) predicateLive = false; if (access.readsPredicate) predicateLive = true;
            if (options.preservePreciseObservationState && isPreciseObservationBarrier(program[index])) { liveRegisters |= writtenBefore[index].registerMask; predicateLive = predicateLive || writtenBefore[index].predicate; }
        }
        result.plan.liveInRegisterMask = liveRegisters; result.plan.predicateLiveIn = predicateLive;
        for (size_t index = 0; index < program.size(); ++index) if (xirInstructionIsDeadPureWrite(program[index], result.plan.liveAfter[index])) ++result.plan.deadPureInstructionCount;
        return result;
    } catch (const std::exception&) { result.plan = {}; result.error = XIRLivenessError::AllocationFailure; result.diagnostic = "XIR liveness analysis could not allocate bounded metadata"; return result; }
}
}  // namespace mosaic::exec
