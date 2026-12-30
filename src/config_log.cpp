#include "config_log.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

CRITICAL_SECTION g_logLock;
std::atomic<bool> g_lockReady{false};
std::wstring g_logPath;
std::wstring g_iniPath;

std::atomic<bool> g_enabled{true};
std::atomic<uint64_t> g_targetAppId{480};
std::atomic<ULONGLONG> g_lastConfigCheckTick{0};
FILETIME g_lastIniWriteTime{};
bool g_hasIniWriteTime = false;
CRITICAL_SECTION g_cfgLock;

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

void ReloadIniLocked() {
    HANDLE h = CreateFileW(
        g_iniPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        g_enabled.store(true, std::memory_order_relaxed);
        g_targetAppId.store(480, std::memory_order_relaxed);
        return;
    }

    char buf[4096];
    DWORD bytesRead = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &bytesRead, nullptr);
    CloseHandle(h);
    if (!ok) {
        return;
    }
    buf[bytesRead] = '\0';

    bool enabled = true;
    uint64_t targetAppId = 480;

    std::string content(buf, bytesRead);
    size_t lineStart = 0;
    while (lineStart < content.size()) {
        size_t lineEnd = content.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = content.size();
        std::string line = TrimAscii(content.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;

        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') {
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = ToLowerAscii(TrimAscii(line.substr(0, eq)));
        std::string val = TrimAscii(line.substr(eq + 1));
        std::string valLower = ToLowerAscii(val);

        if (key == "enabled") {
            if (valLower == "0" || valLower == "false" || valLower == "off" || valLower == "no") {
                enabled = false;
            } else if (valLower == "1" || valLower == "true" || valLower == "on" || valLower == "yes") {
                enabled = true;
            }
        } else if (key == "target_appid") {
            char* endPtr = nullptr;
            unsigned long long parsed = std::strtoull(val.c_str(), &endPtr, 10);
            if (endPtr && endPtr != val.c_str() && parsed > 0) {
                targetAppId = static_cast<uint64_t>(parsed);
            }
        }
    }

    g_enabled.store(enabled, std::memory_order_relaxed);
    g_targetAppId.store(targetAppId, std::memory_order_relaxed);
}

void MaybeReloadConfig() {
    if (!g_lockReady.load(std::memory_order_acquire)) {
        return;
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG prev = g_lastConfigCheckTick.load(std::memory_order_relaxed);
    if (prev != 0 && (now - prev) < 2000ULL) {
        return;
    }
    if (!g_lastConfigCheckTick.compare_exchange_strong(prev, now, std::memory_order_relaxed)) {
        return;
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(g_iniPath.c_str(), GetFileExInfoStandard, &fad)) {
        EnterCriticalSection(&g_cfgLock);
        if (g_hasIniWriteTime) {
            g_hasIniWriteTime = false;
            g_enabled.store(true, std::memory_order_relaxed);
            g_targetAppId.store(480, std::memory_order_relaxed);
        }
        LeaveCriticalSection(&g_cfgLock);
        return;
    }

    EnterCriticalSection(&g_cfgLock);
    if (!g_hasIniWriteTime || CompareFileTime(&g_lastIniWriteTime, &fad.ftLastWriteTime) != 0) {
        g_lastIniWriteTime = fad.ftLastWriteTime;
        g_hasIniWriteTime = true;
        ReloadIniLocked();
    }
    LeaveCriticalSection(&g_cfgLock);
}

} // namespace

void InitLogAndConfig(const std::wstring& steamDir) {
    InitializeCriticalSection(&g_logLock);
    InitializeCriticalSection(&g_cfgLock);

    std::wstring base = steamDir;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base.push_back(L'\\');
    }
    g_logPath = base + L"spacewar_broadcast.log";
    g_iniPath = base + L"spacewar_broadcast.ini";

    // Truncate log on Steam startup
    HANDLE h = CreateFileW(
        g_logPath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
    }

    g_lockReady.store(true, std::memory_order_release);

    // Load initial config immediately
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(g_iniPath.c_str(), GetFileExInfoStandard, &fad)) {
        g_lastIniWriteTime = fad.ftLastWriteTime;
        g_hasIniWriteTime = true;
        ReloadIniLocked();
    }
    g_lastConfigCheckTick.store(GetTickCount64(), std::memory_order_relaxed);
}

void LogInfo(const std::string& message) {
    if (!g_lockReady.load(std::memory_order_acquire)) {
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char prefix[32];
    int prefixLen = std::snprintf(
        prefix, sizeof(prefix), "[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    if (prefixLen < 0) prefixLen = 0;

    std::string line;
    line.reserve(static_cast<size_t>(prefixLen) + message.size() + 2);
    line.append(prefix, static_cast<size_t>(prefixLen));
    line.append(message);
    line.append("\r\n");

    EnterCriticalSection(&g_logLock);
    HANDLE h = CreateFileW(
        g_logPath.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_logLock);
}

void LogInfoF(const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    LogInfo(buf);
}

RuntimeConfig GetRuntimeConfig() {
    MaybeReloadConfig();
    RuntimeConfig cfg;
    cfg.enabled = g_enabled.load(std::memory_order_relaxed);
    cfg.targetAppId = g_targetAppId.load(std::memory_order_relaxed);
    return cfg;
}
