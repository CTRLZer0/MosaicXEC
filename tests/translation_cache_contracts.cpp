#include <mosaic/exec/XECTranslationCache.h>
#include <mosaic/exec/XECTranslationImage.h>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using namespace mosaic::exec;

namespace {

XIRInstruction op(XIROpcode opcode, uint64_t immediate = 0) {
    return {
        .opcode = static_cast<uint32_t>(opcode),
        .immediate = immediate,
    };
}

}  // namespace

int main() {
    const std::array program = {
        op(XIROpcode::MoveImmediate, 9),
        op(XIROpcode::Store64),
        op(XIROpcode::Halt),
    };
    auto changed = program;
    changed[0].immediate = 10;

    const uint64_t hash = XECTranslationCache::hashXIR(program);
    assert(hash == XECTranslationCache::hashXIR(program));
    assert(hash != XECTranslationCache::hashXIR(changed));

    XECTranslationCache cache({.maxBlocks = 3, .maxInstructions = 8});
    std::string diagnostic;
    const XECBlockKey generation1{.guestAddress = 0x4000, .generation = 1};
    const XECBlockKey generation2{.guestAddress = 0x4000, .generation = 2};

    assert(cache.insert(
        generation1,
        program,
        diagnostic,
        {.fallthroughGuestAddress = 0x4010}));
    assert(diagnostic.empty());
    assert(!cache.insert(generation1, changed, diagnostic));

    const auto first = cache.find(generation1);
    assert(first != nullptr);
    assert(first->key == generation1);
    assert(first->contentHash == hash);
    assert(first->profile.writesMemory());
    assert(first->instructions[0].immediate == 9);
    assert(first->metadata.fallthroughGuestAddress == 0x4010);

    assert(cache.insert(generation2, changed, diagnostic));
    assert(cache.find(generation1) != nullptr);
    assert(cache.find(generation2) != nullptr);
    assert(cache.find(generation2)->metadata.fallthroughGuestAddress == 0);

    const auto beforeCapacityFailure = cache.snapshot();
    assert(beforeCapacityFailure.blockCount == 2);
    assert(beforeCapacityFailure.instructionCount == 6);

    const std::array tooManyInstructions = {
        op(XIROpcode::Nop), op(XIROpcode::Nop), op(XIROpcode::Nop),
    };
    assert(!cache.insert(
        {.guestAddress = 0x5000, .generation = 1},
        tooManyInstructions,
        diagnostic));
    const auto afterCapacityFailure = cache.snapshot();
    assert(afterCapacityFailure.blockCount == beforeCapacityFailure.blockCount);
    assert(afterCapacityFailure.instructionCount == beforeCapacityFailure.instructionCount);

    assert(cache.eraseAddress(0x4000) == 2);
    assert(cache.find(generation1) == nullptr);
    assert(cache.find(generation2) == nullptr);
    assert(cache.snapshot().instructionCount == 0);

    // Persistent translation images retain canonical XIR but rebind every
    // runtime address and generation. This removes repeat decode/lowering work
    // for unchanged blocks without persisting executable host code.
    const std::array blockA = {op(XIROpcode::Nop)};
    const std::array blockB = {op(XIROpcode::Halt)};
    const XECBlockKey oldA{.guestAddress = 0x1000, .generation = 4};
    const XECBlockKey oldB{.guestAddress = 0x1010, .generation = 4};
    XECTranslationCache source({.maxBlocks = 4, .maxInstructions = 16});
    assert(source.insert(oldA, blockA, diagnostic,
                         {.fallthroughGuestAddress = oldB.guestAddress}));
    assert(source.insert(oldB, blockB, diagnostic));

    constexpr uint64_t domain = 0x5845432d5452414eULL;
    const auto identityA = makeXECPersistentWorkloadIdentity(
        XECWorkloadKind::Block, blockA, domain, 1, 0xA001);
    const auto identityB = makeXECPersistentWorkloadIdentity(
        XECWorkloadKind::Block, blockB, domain, 1, 0xB001);
    const std::array oldBindings = {
        XECPersistentBlockBinding{identityA, oldA},
        XECPersistentBlockBinding{identityB, oldB},
    };

    XECTranslationImage image;
    assert(image.capture(oldBindings, source, diagnostic));
    assert(image.snapshot().blockCount == 2);
    assert(image.snapshot().instructionCount == 2);

    std::vector<std::byte> imageBlob;
    assert(image.serialize(imageBlob, diagnostic));
    XECTranslationImage decoded;
    assert(XECTranslationImage::deserialize(imageBlob, decoded, diagnostic));
    std::vector<std::byte> deterministic;
    assert(decoded.serialize(deterministic, diagnostic));
    assert(deterministic == imageBlob);

    const XECBlockKey newA{.guestAddress = 0x710000, .generation = 19};
    const XECBlockKey newB{.guestAddress = 0x930000, .generation = 19};
    const std::array newBindings = {
        XECPersistentBlockBinding{identityA, newA},
        XECPersistentBlockBinding{identityB, newB},
    };
    XECTranslationCache restored({.maxBlocks = 4, .maxInstructions = 16});
    assert(decoded.restore(newBindings, restored, diagnostic) == 2);
    assert(restored.find(newA) != nullptr);
    assert(restored.find(newB) != nullptr);
    assert(restored.find(newA)->contentHash == identityA.contentHash);
    assert(restored.find(newA)->metadata.fallthroughGuestAddress == newB.guestAddress);

    // Restore is intentionally transactional into a fresh cache.
    assert(decoded.restore(newBindings, restored, diagnostic) == 0);

    auto corruptedImage = imageBlob;
    corruptedImage[corruptedImage.size() / 2] ^= std::byte{0x01};
    XECTranslationImage rejected;
    assert(!XECTranslationImage::deserialize(corruptedImage, rejected, diagnostic));

    XECTranslationCache sanitized({.maxBlocks = 0, .maxInstructions = 0});
    assert(sanitized.limits().maxBlocks == 1);
    assert(sanitized.limits().maxInstructions == 1);
    return 0;
}
