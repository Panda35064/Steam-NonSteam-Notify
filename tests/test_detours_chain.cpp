#include "detours_chain.h"

#include <MinHook.h>
#include <windows.h>

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

namespace {

struct DetourTrampolineX64 {
    uint8_t rbCode[30];
    uint8_t cbCode;
    uint8_t cbCodeBreak;
    uint8_t rbRestore[30];
    uint8_t cbRestore;
    uint8_t cbRestoreBreak;
    uint8_t rAlign[8];
    uint8_t* pbRemain;
    uint8_t* pbDetour;
    uint8_t rbCodeIn[8];
};

static_assert(sizeof(DetourTrampolineX64) == 96);

using TestFn_t = int(__fastcall*)(int a, int b);

std::string g_trace;
TestFn_t g_ostOrig = nullptr;
TestFn_t g_ourOrig = nullptr;

int __fastcall FakeOstDetour(int a, int b) {
    g_trace += "OST->";
    // Simulate OST rewriting input before passing to oBBuildAndAsyncSendFrame.
    return g_ostOrig(a + 100, b);
}

int __fastcall OurHookDetour(int a, int b) {
    g_trace += "OUR->";
    // Verify we run AFTER OST and see OST's rewritten argument (10 + 100 = 110).
    assert(a == 110);
    return g_ourOrig(a + 480, b);
}

void WriteI32LE(uint8_t* p, int32_t v) {
    std::memcpy(p, &v, sizeof(v));
}

void WriteU64LE(uint8_t* p, uint64_t v) {
    std::memcpy(p, &v, sizeof(v));
}

} // namespace

int main() {
    // Allocate a single RWX page holding both the synthetic target function and Detours trampoline
    // (guarantees E9 rel32 reaches cleanly in 64-bit space).
    uint8_t* page = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(page != nullptr);
    std::memset(page, 0xCC, 4096);

    // Original function (offset 0x00):
    //   48 83 EC 28        sub rsp, 0x28        (4B)
    //   89 C8              mov eax, ecx         (2B) -> cbRestore = cbCode = 6
    //   01 D0              add eax, edx         (2B)
    //   48 83 C4 28        add rsp, 0x28        (4B)
    //   C3                 ret                  (1B)
    uint8_t* func = page;
    static constexpr uint8_t kOrigCode[] = {
        0x48, 0x83, 0xEC, 0x28,
        0x89, 0xC8,
        0x01, 0xD0,
        0x48, 0x83, 0xC4, 0x28,
        0xC3,
    };
    std::memcpy(func, kOrigCode, sizeof(kOrigCode));

    // Unhooked function must return nullptr.
    void* detectedDetour = reinterpret_cast<void*>(0x1);
    assert(ResolveDetoursTrampolineTarget(func, &detectedDetour) == nullptr);
    assert(detectedDetour == nullptr);
    std::cout << "[PASS] Unhooked function returns nullptr\n";

    // Build a valid upstream Microsoft Detours x64 trampoline at offset 0x100.
    auto* tramp = reinterpret_cast<DetourTrampolineX64*>(page + 0x100);
    std::memset(tramp, 0, sizeof(*tramp));

    tramp->cbCode = 6;
    tramp->cbRestore = 6;
    std::memcpy(tramp->rbCode, kOrigCode, 6);
    std::memcpy(tramp->rbRestore, kOrigCode, 6);
    tramp->pbRemain = func + 6;
    tramp->pbDetour = reinterpret_cast<uint8_t*>(&FakeOstDetour);

    // rbCode + 6: FF 25 disp32 -> &tramp->pbRemain
    tramp->rbCode[6] = 0xFF;
    tramp->rbCode[7] = 0x25;
    int32_t dispRemain = static_cast<int32_t>(
        reinterpret_cast<uint8_t*>(&tramp->pbRemain) - (tramp->rbCode + 6 + 6));
    WriteI32LE(tramp->rbCode + 8, dispRemain);

    // rbCodeIn: FF 25 F2 FF FF FF (jmp [rip - 14] -> &tramp->pbDetour)
    static constexpr uint8_t kStub[6] = {0xFF, 0x25, 0xF2, 0xFF, 0xFF, 0xFF};
    std::memcpy(tramp->rbCodeIn, kStub, sizeof(kStub));

    // Patch func[0..4] = E9 rel32 -> tramp->rbCodeIn
    func[0] = 0xE9;
    int32_t relToStub = static_cast<int32_t>(tramp->rbCodeIn - (func + 5));
    WriteI32LE(func + 1, relToStub);
    func[5] = 0x90;

    // 1. Validate resolver detects trampoline & detour pointer.
    void* rbCodeTarget = ResolveDetoursTrampolineTarget(func, &detectedDetour);
    assert(rbCodeTarget == tramp->rbCode);
    assert(detectedDetour == reinterpret_cast<void*>(&FakeOstDetour));
    std::cout << "[PASS] Resolved Detours x64 trampoline rbCode & pbDetour\n";

    // 2. Corrupted pbRemain must be rejected safely.
    uint8_t* savedRemain = tramp->pbRemain;
    tramp->pbRemain = savedRemain + 1;
    assert(ResolveDetoursTrampolineTarget(func) == nullptr);
    tramp->pbRemain = savedRemain;
    std::cout << "[PASS] Corrupted pbRemain safely rejected\n";

    // 3. Install MinHook on tramp->rbCode and verify call order: OST -> OUR -> ORIG.
    g_ostOrig = reinterpret_cast<TestFn_t>(tramp->rbCode);

    MH_STATUS st = MH_Initialize();
    assert(st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED);

    void* origPtr = nullptr;
    st = MH_CreateHook(rbCodeTarget, reinterpret_cast<void*>(&OurHookDetour), &origPtr);
    assert(st == MH_OK);
    g_ourOrig = reinterpret_cast<TestFn_t>(origPtr);

    st = MH_EnableHook(rbCodeTarget);
    assert(st == MH_OK);

    // Execute through func(10, 20):
    //   FakeOstDetour: 10 -> 110, appends "OST->"
    //   OurHookDetour: asserts 110, 110 -> 590, appends "OUR->"
    //   Orig: 590 + 20 = 610
    g_trace.clear();
    auto fn = reinterpret_cast<TestFn_t>(func);
    int res = fn(10, 20);
    assert(res == 610);
    assert(g_trace == "OST->OUR->");
    std::cout << "[PASS] Call chain verified: " << g_trace << "ORIG (result=" << res << ")\n";

    // Also test FF 25 direct-indirect form pointing at &tramp->pbDetour (no E9 stub).
    uint8_t* func2 = page + 0x200;
    std::memcpy(func2, kOrigCode, sizeof(kOrigCode));
    tramp->pbRemain = func2 + 6;
    func2[0] = 0xFF;
    func2[1] = 0x25;
    int32_t dispDetour = static_cast<int32_t>(
        reinterpret_cast<uint8_t*>(&tramp->pbDetour) - (func2 + 6));
    WriteI32LE(func2 + 2, dispDetour);
    // Test resolver recognizes this encoding too (cbCode is patched by MinHook right now,
    // so check before expecting unchanged rbCode; just re-disable MinHook first).
    MH_DisableHook(rbCodeTarget);
    MH_RemoveHook(rbCodeTarget);
    MH_Uninitialize();
    void* rbCodeTarget2 = ResolveDetoursTrampolineTarget(func2, &detectedDetour);
    assert(rbCodeTarget2 == tramp->rbCode);
    assert(detectedDetour == reinterpret_cast<void*>(&FakeOstDetour));
    std::cout << "[PASS] Resolved FF 25 indirect-jmp Detours form\n";

    (void)WriteU64LE;
    VirtualFree(page, 0, MEM_RELEASE);
    std::cout << "ALL DETOURS CHAIN TESTS PASSED.\n";
    return 0;
}
