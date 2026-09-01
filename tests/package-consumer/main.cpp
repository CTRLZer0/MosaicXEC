#include <cassert>
#include <vector>

#include <mosaic/exec/XIRAnalysis.h>
#include <mosaic/exec/XECHostServices.h>

int main() {
    using namespace mosaic::exec;

    const std::vector<XIRInstruction> program{
        {static_cast<uint32_t>(XIROpcode::MoveImmediate), 0, 0, 0, 42},
        {static_cast<uint32_t>(XIROpcode::Halt), 0, 0, 0, 0},
    };

    assert(validateXIR(program).valid());
    assert(hashXIRContent(program) != 0);
    setXECHostServices({});
    assert(xecHostMetalDevice() == nullptr);
    return 0;
}
