#pragma once

#include <cstdint>
#include <string>

struct RuntimeConfig {
    bool enabled = true;
    uint64_t targetAppId = 480;
};

void InitLogAndConfig(const std::wstring& steamDir);
void LogInfo(const std::string& message);
void LogInfoF(const char* fmt, ...);

// Checks spacewar_broadcast.ini modification time at most once every 2 seconds
// and returns the active config values lock-free.
RuntimeConfig GetRuntimeConfig();
