#include "detours_chain.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <windows.h>

namespace {

// Exact upstream Microsoft Detours x64 trampoline layout (src/detours.cpp).
struct DetourTrampolineX64 {
    uint8_t rbCode[30];     // offset 0:  relocated target prologue + jmp to pbRemain
    uint8_t cbCode;         // offset 30: size of relocated target code
    uint8_t cbCodeBreak;    // offset 31: padding
    uint8_t rbRestore[30];  // offset 32: original target code
    uint8_t cbRestore;      // offset 62: size of original target code
    uint8_t cbRestoreBreak; // offset 63: padding
    uint8_t rAlign[8];      // offset 64: _DETOUR_ALIGN rAlign[8]
    uint8_t* pbRemain;      // offset 72: first instruction after moved code
    uint8_t* pbDetour;      // offset 80: detour function address
    uint8_t rbCodeIn[8];    // offset 88: FF 25 F2 FF FF FF (jmp qword ptr [rip - 14])
};

static_assert(sizeof(DetourTrampolineX64) == 96, "DetourTrampolineX64 must be 96 bytes");
static_assert(offsetof(DetourTrampolineX64, cbCode) == 30, "cbCode offset mismatch");
static_assert(offsetof(DetourTrampolineX64, rbRestore) == 32, "rbRestore offset mismatch");
static_assert(offsetof(DetourTrampolineX64, cbRestore) == 62, "cbRestore offset mismatch");
static_assert(offsetof(DetourTrampolineX64, pbRemain) == 72, "pbRemain offset mismatch");
static_assert(offsetof(DetourTrampolineX64, pbDetour) == 80, "pbDetour offset mismatch");
static_assert(offsetof(DetourTrampolineX64, rbCodeIn) == 88, "rbCodeIn offset mismatch");

constexpr uint8_t kRbCodeInStub[6] = {0xFF, 0x25, 0xF2, 0xFF, 0xFF, 0xFF};

bool IsCommittedExecRange(const void* addr, size_t len) {
    if (!addr || len == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(addr, &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kExecMask) == 0) {
        return false;
    }
    auto start = reinterpret_cast<uintptr_t>(addr);
    auto regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return start + len >= start && start + len <= regionEnd;
}

inline int32_t ReadI32LE(const uint8_t* p) {
    uint32_t v = static_cast<uint32_t>(p[0])
               | (static_cast<uint32_t>(p[1]) << 8)
               | (static_cast<uint32_t>(p[2]) << 16)
               | (static_cast<uint32_t>(p[3]) << 24);
    int32_t out = 0;
    std::memcpy(&out, &v, sizeof(out));
    return out;
}

DetourTrampolineX64* TryResolveFromE9(const uint8_t* site) {
    if (!IsCommittedExecRange(site, 5) || site[0] != 0xE9) {
        return nullptr;
    }
    int32_t rel32 = ReadI32LE(site + 1);
    const uint8_t* stub = site + 5 + static_cast<intptr_t>(rel32);
    if (!IsCommittedExecRange(stub, 6)) {
        return nullptr;
    }
    if (std::memcmp(stub, kRbCodeInStub, sizeof(kRbCodeInStub)) != 0) {
        return nullptr;
    }
    auto* tramp = reinterpret_cast<DetourTrampolineX64*>(
        const_cast<uint8_t*>(stub - offsetof(DetourTrampolineX64, rbCodeIn)));
    return tramp;
}

} // namespace

void* ResolveDetoursTrampolineTarget(void* funcAddr, void** outDetourFn) {
    if (outDetourFn) {
        *outDetourFn = nullptr;
    }
    auto* func = static_cast<const uint8_t*>(funcAddr);
    if (!IsCommittedExecRange(func, 6)) {
        return nullptr;
    }

    DetourTrampolineX64* tramp = nullptr;

    if (func[0] == 0xE9) {
        // Case 1: direct 5-byte relative jmp to tramp->rbCodeIn
        tramp = TryResolveFromE9(func);
    } else if (func[0] == 0xEB) {
        // Case 2: 2-byte short jmp (e.g. hotpatch) to an E9 jmp -> tramp->rbCodeIn
        int8_t rel8 = static_cast<int8_t>(func[1]);
        const uint8_t* func2 = func + 2 + static_cast<intptr_t>(rel8);
        tramp = TryResolveFromE9(func2);
    } else if (func[0] == 0xFF && func[1] == 0x25) {
        // Case 3: direct indirect jmp [rip + disp32] to &tramp->pbDetour
        int32_t disp32 = ReadI32LE(func + 2);
        const uint8_t* detourPtrAddr = func + 6 + static_cast<intptr_t>(disp32);
        tramp = reinterpret_cast<DetourTrampolineX64*>(
            const_cast<uint8_t*>(detourPtrAddr - offsetof(DetourTrampolineX64, pbDetour)));
    } else {
        return nullptr;
    }

    if (!tramp || !IsCommittedExecRange(tramp, sizeof(DetourTrampolineX64))) {
        return nullptr;
    }

    if (tramp->cbCode < 5 || tramp->cbCode > 24) {
        return nullptr;
    }
    if (tramp->cbRestore < 5 || tramp->cbRestore > 30) {
        return nullptr;
    }
    if (tramp->pbRemain != func + tramp->cbRestore) {
        return nullptr;
    }
    if (!tramp->pbDetour || !IsCommittedExecRange(tramp->pbDetour, 1)) {
        return nullptr;
    }

    // Verify trailing jump at rbCode + cbCode targets pbRemain (either E9 rel32 or FF 25 disp32).
    const uint8_t* tail = tramp->rbCode + tramp->cbCode;
    bool tailOk = false;
    if (tail[0] == 0xE9 && (static_cast<size_t>(tramp->cbCode) + 5) <= sizeof(tramp->rbCode)) {
        int32_t rel32 = ReadI32LE(tail + 1);
        const uint8_t* dest = tail + 5 + static_cast<intptr_t>(rel32);
        tailOk = (dest == tramp->pbRemain);
    } else if (tail[0] == 0xFF && tail[1] == 0x25 && (static_cast<size_t>(tramp->cbCode) + 6) <= sizeof(tramp->rbCode)) {
        int32_t disp32 = ReadI32LE(tail + 2);
        const uint8_t* indirectAddr = tail + 6 + static_cast<intptr_t>(disp32);
        tailOk = (indirectAddr == reinterpret_cast<const uint8_t*>(&tramp->pbRemain));
    }

    if (!tailOk) {
        return nullptr;
    }

    if (outDetourFn) {
        *outDetourFn = tramp->pbDetour;
    }
    return tramp->rbCode;
}
