#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

// Computes lowercase 64-character SHA-256 hex digest of a file using bcrypt.dll.
bool ComputeFileSha256Hex(const std::wstring& filePath, std::string& outHex);

// Extracts rva and sig from section [0x82428E37] in a steam-monitor TOML string.
bool ParseTargetFromToml(const std::string& tomlText, uint32_t& outRva, std::string& outSig);

// Parses an IDA-style space-separated hex byte signature ("48 8B ?? C4 ...").
// Returns false if empty or invalid.
bool ParseSignaturePattern(
    const std::string& sigText,
    std::string& outBytes,
    std::string& outMask);

// Downloads pattern TOML from steam-monitor (gh-proxy then raw.githubusercontent.com).
bool FetchRemoteToml(const std::string& sha256Hex, std::string& outToml);

// Resolves BBuildAndAsyncSendFrame address inside targetMod using:
// 1) <Steam>\opensteamtool\pattern\steamclient\{sha256}.toml (waits up to 8s if OST loaded)
// 2) remote fetch (and caches to the same path)
// 3) targetMod + rva (validated against PE SizeOfImage and executable memory)
// 4) TOML sig scan
// 5) built-in fallback signature scan
void* ResolveBBuildAndAsyncSendFrame(
    HMODULE targetMod,
    const std::wstring& steamDir,
    bool ostLoaded,
    std::string& outMethod);
