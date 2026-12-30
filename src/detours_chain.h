#pragma once

// Detects if funcAddr has been hooked by Microsoft Detours (x64 _DETOUR_TRAMPOLINE, 96 bytes),
// such as OpenSteamTool's hook on BBuildAndAsyncSendFrame.
//
// If valid, returns a pointer to tramp->rbCode (i.e. oBBuildAndAsyncSendFrame) so a secondary
// hook can be placed AFTER Detours (Steam -> OST -> OurHook -> Orig), and optionally stores
// tramp->pbDetour into *outDetourFn.
//
// Returns nullptr if funcAddr is not hooked by a recognized Detours x64 trampoline or if any
// safety invariant check fails.
void* ResolveDetoursTrampolineTarget(void* funcAddr, void** outDetourFn = nullptr);
