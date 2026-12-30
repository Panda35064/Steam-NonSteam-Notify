#include "config_log.h"
#include "detours_chain.h"
#include "pattern_resolver.h"
#include "protobuf_rewriter.h"

#include <MinHook.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

constexpr uint32_t kWebSocketOpCodeBinary = 2u;
constexpr size_t kRingSlots = 8;
constexpr size_t kSlotSize = 65536;
constexpr int kMaxHookSlots = 2;

using BBuildAndAsyncSendFrame_t = bool(__fastcall*)(
    void* pObject,
    uint32_t eWebSocketOpCode,
    uint8_t* pubData,
    uint32_t cubData);

struct HookSlot {
    std::atomic<HMODULE> mod{nullptr};
    void* target = nullptr;
    std::atomic<BBuildAndAsyncSendFrame_t> orig{nullptr};
};

HookSlot g_slots[kMaxHookSlots];
uint8_t g_ringBuf[kRingSlots][kSlotSize];
std::atomic<uint32_t> g_ringIndex{0};
std::wstring g_steamDir;

bool DispatchSend(
    int slotIdx,
    void* pObject,
    uint32_t eWebSocketOpCode,
    uint8_t* pubData,
    uint32_t cubData) {
    BBuildAndAsyncSendFrame_t orig = g_slots[slotIdx].orig.load(std::memory_order_acquire);
    if (!orig) {
        return false;
    }

    if (eWebSocketOpCode == kWebSocketOpCodeBinary && pubData && cubData >= 8) {
        std::string desc;
        if (DescribeGamesPlayedFrame(pubData, cubData, desc)) {
            LogInfoF("Observed ClientGamesPlayed [slot=%d, len=%u]: %s",
                     slotIdx, cubData, desc.c_str());
        }

        if (cubData <= kSlotSize) {
            RuntimeConfig cfg = GetRuntimeConfig();
            if (cfg.enabled) {
                uint32_t bufIdx = g_ringIndex.fetch_add(1, std::memory_order_relaxed) % kRingSlots;
                uint8_t* outBuf = g_ringBuf[bufIdx];
                std::string summary;
                if (RewriteGamesPlayedFrame(pubData, cubData, cfg.targetAppId, outBuf, kSlotSize, summary)) {
                    LogInfoF("Rewrote non-Steam shortcut -> AppID=%llu: %s",
                             static_cast<unsigned long long>(cfg.targetAppId),
                             summary.c_str());
                    return orig(pObject, eWebSocketOpCode, outBuf, cubData);
                }
            }
        }
    }

    return orig(pObject, eWebSocketOpCode, pubData, cubData);
}

bool __fastcall hkSendSlot0(void* pObject, uint32_t opCode, uint8_t* pubData, uint32_t cubData) {
    return DispatchSend(0, pObject, opCode, pubData, cubData);
}

bool __fastcall hkSendSlot1(void* pObject, uint32_t opCode, uint8_t* pubData, uint32_t cubData) {
    return DispatchSend(1, pObject, opCode, pubData, cubData);
}

bool IsModuleAlreadyHooked(HMODULE mod) {
    for (int i = 0; i < kMaxHookSlots; ++i) {
        if (g_slots[i].mod.load(std::memory_order_acquire) == mod) {
            return true;
        }
    }
    return false;
}

int AllocateHookSlot() {
    for (int i = 0; i < kMaxHookSlots; ++i) {
        if (g_slots[i].mod.load(std::memory_order_acquire) == nullptr) {
            return i;
        }
    }
    return -1;
}

HMODULE FindActiveSteamClientModule() {
    if (HMODULE diversion = GetModuleHandleW(L"diversion64.dll")) {
        return diversion;
    }
    return GetModuleHandleW(L"steamclient64.dll");
}

bool InstallHookOnModule(HMODULE targetMod, bool ostLoaded, void* preResolvedTarget = nullptr, const std::string& preResolvedMethod = {}) {
    if (!targetMod || IsModuleAlreadyHooked(targetMod)) {
        return false;
    }

    int slotIdx = AllocateHookSlot();
    if (slotIdx < 0) {
        LogInfo("No free hook slots remaining.");
        return false;
    }

    wchar_t modPath[MAX_PATH]{};
    GetModuleFileNameW(targetMod, modPath, MAX_PATH);
    char modPathUtf8[MAX_PATH * 3]{};
    WideCharToMultiByte(CP_UTF8, 0, modPath, -1, modPathUtf8, sizeof(modPathUtf8), nullptr, nullptr);

    std::string method = preResolvedMethod;
    void* target = preResolvedTarget;
    if (!target) {
        target = ResolveBBuildAndAsyncSendFrame(targetMod, g_steamDir, ostLoaded, method);
    }
    if (!target) {
        LogInfoF("Failed to resolve BBuildAndAsyncSendFrame in %s (0x%p)", modPathUtf8, targetMod);
        return false;
    }

    void* ostDetour = nullptr;
    void* hookTarget = target;
    if (void* trampRbCode = ResolveDetoursTrampolineTarget(target, &ostDetour)) {
        hookTarget = trampRbCode;
        LogInfoF("Chaining after OST Detours hook: func=0x%p -> rbCode=0x%p (ostDetour=0x%p)",
                 target, trampRbCode, ostDetour);
    } else {
        LogInfoF("No Detours x64 trampoline detected at 0x%p; installing direct hook.", target);
    }

    void* detour = (slotIdx == 0)
        ? reinterpret_cast<void*>(&hkSendSlot0)
        : reinterpret_cast<void*>(&hkSendSlot1);
    void* origPtr = nullptr;

    MH_STATUS st = MH_CreateHook(hookTarget, detour, &origPtr);
    if (st != MH_OK) {
        LogInfoF("MH_CreateHook failed (%d) at 0x%p in %s", static_cast<int>(st), hookTarget, modPathUtf8);
        return false;
    }

    g_slots[slotIdx].target = hookTarget;
    g_slots[slotIdx].orig.store(reinterpret_cast<BBuildAndAsyncSendFrame_t>(origPtr), std::memory_order_release);
    g_slots[slotIdx].mod.store(targetMod, std::memory_order_release);

    st = MH_EnableHook(hookTarget);
    if (st != MH_OK) {
        LogInfoF("MH_EnableHook failed (%d) at 0x%p", static_cast<int>(st), hookTarget);
        return false;
    }

    auto rva = static_cast<uintptr_t>(
        reinterpret_cast<uint8_t*>(target) - reinterpret_cast<uint8_t*>(targetMod));
    LogInfoF("Hooked BBuildAndAsyncSendFrame [slot=%d, method=%s, rva=0x%llX, chain=%s] in %s (base=0x%p)",
             slotIdx,
             method.c_str(),
             static_cast<unsigned long long>(rva),
             (hookTarget != target) ? "after-ost" : "direct",
             modPathUtf8,
             targetMod);
    return true;
}

bool GetCurrentExeDirAndName(std::wstring& outDir, std::wstring& outName) {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    std::wstring full(buf, len);
    size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return false;
    }
    outDir = full.substr(0, slash + 1);
    outName = full.substr(slash + 1);
    return true;
}

DWORD WINAPI InitWorker(LPVOID) {
    InitLogAndConfig(g_steamDir);
    RuntimeConfig initCfg = GetRuntimeConfig();
    LogInfoF("SteamNonSteam480 wsock32.dll proxy loaded (enabled=%d, target_appid=%llu)",
             initCfg.enabled ? 1 : 0,
             static_cast<unsigned long long>(initCfg.targetAppId));

    // Wait up to 30s for diversion64.dll or steamclient64.dll.
    HMODULE steamClient = nullptr;
    for (int i = 0; i < 60; ++i) {
        steamClient = FindActiveSteamClientModule();
        if (steamClient) {
            break;
        }
        Sleep(500);
    }

    if (!steamClient) {
        LogInfo("Timed out waiting for diversion64.dll / steamclient64.dll (30s).");
        return 0;
    }

    bool ostLoaded = (GetModuleHandleW(L"OpenSteamTool.dll") != nullptr);
    void* preTarget = nullptr;
    std::string preMethod;

    if (ostLoaded) {
        LogInfo("Detected OpenSteamTool.dll; waiting up to 10s for OST Detours hook on BBuildAndAsyncSendFrame...");
        // Poll every 250ms up to 10s until OST installs its Detours trampoline (and track
        // diversion64.dll adoption if it happens during startup).
        for (int i = 0; i < 40; ++i) {
            HMODULE active = FindActiveSteamClientModule();
            if (active && active != steamClient) {
                steamClient = active;
                preTarget = nullptr;
                preMethod.clear();
            }
            if (!preTarget && steamClient) {
                preTarget = ResolveBBuildAndAsyncSendFrame(steamClient, g_steamDir, true, preMethod);
            }
            if (preTarget && ResolveDetoursTrampolineTarget(preTarget) != nullptr) {
                LogInfoF("Detected OST Detours trampoline after %dms.", i * 250);
                break;
            }
            Sleep(250);
        }
    }

    MH_STATUS initSt = MH_Initialize();
    if (initSt != MH_OK && initSt != MH_ERROR_ALREADY_INITIALIZED) {
        LogInfoF("MH_Initialize failed (%d)", static_cast<int>(initSt));
        return 0;
    }

    InstallHookOnModule(steamClient, ostLoaded, preTarget, preMethod);

    // Poll every 1s for 20s to catch both diversion64.dll adoption and any fallback
    // back to the original steamclient64.dll handle.
    for (int i = 0; i < 20; ++i) {
        Sleep(1000);
        HMODULE candidates[2] = {
            GetModuleHandleW(L"diversion64.dll"),
            GetModuleHandleW(L"steamclient64.dll"),
        };
        for (HMODULE candidate : candidates) {
            if (candidate && !IsModuleAlreadyHooked(candidate)) {
                LogInfoF("Detected new client module handle 0x%p; installing hook...", candidate);
                InstallHookOnModule(candidate, ostLoaded);
            }
        }
    }

    LogInfo("InitWorker finished watching diversion64.dll / steamclient64.dll handles.");
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        std::wstring exeDir;
        std::wstring exeName;
        if (GetCurrentExeDirAndName(exeDir, exeName) && _wcsicmp(exeName.c_str(), L"steam.exe") == 0) {
            g_steamDir = std::move(exeDir);
            HANDLE hThread = CreateThread(nullptr, 0, InitWorker, nullptr, 0, nullptr);
            if (hThread) {
                CloseHandle(hThread);
            }
        }
    }
    return TRUE;
}
