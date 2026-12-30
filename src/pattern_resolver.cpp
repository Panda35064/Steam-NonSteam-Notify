#include "pattern_resolver.h"

#include "config_log.h"

#include <bcrypt.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr const char* kTargetSection = "[0x82428E37]";
constexpr const char* kFallbackSig =
    "48 8B C4 55 48 8D 68 A1 48 81 EC C0 00 00 00 48 89 70 18 49 8B F0 48 89";

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

std::string UnquoteTomlString(const std::string& s) {
    std::string t = Trim(s);
    if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\''))) {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

bool ReadWholeFile(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (2 * 1024 * 1024)) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD total = 0;
    while (total < static_cast<DWORD>(sz.QuadPart)) {
        DWORD readNow = 0;
        if (!ReadFile(h, &out[total], static_cast<DWORD>(sz.QuadPart) - total, &readNow, nullptr) || readNow == 0) {
            CloseHandle(h);
            out.clear();
            return false;
        }
        total += readNow;
    }
    CloseHandle(h);
    return true;
}

void CreateDirectoriesRecursive(const std::wstring& dir) {
    if (dir.empty()) return;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return;
    }
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos && pos > 2) {
        CreateDirectoriesRecursive(dir.substr(0, pos));
    }
    CreateDirectoryW(dir.c_str(), nullptr);
}

bool WriteWholeFile(const std::wstring& path, const std::string& data) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        CreateDirectoriesRecursive(path.substr(0, pos));
    }
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    CloseHandle(h);
    return ok && written == static_cast<DWORD>(data.size());
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), needed);
    return w;
}

bool HttpGetWinHttp(const std::string& urlUtf8, std::string& outBody) {
    outBody.clear();
    std::wstring url = Utf8ToWide(urlUtf8);
    if (url.empty()) return false;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        return false;
    }

    HINTERNET hSession = WinHttpOpen(
        L"SteamNonSteam480/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    bool ok = false;
    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            DWORD avail = 0;
            ok = true;
            while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                if (outBody.size() + avail > 1024 * 1024) {
                    ok = false;
                    break;
                }
                size_t oldLen = outBody.size();
                outBody.resize(oldLen + avail);
                DWORD downloaded = 0;
                if (!WinHttpReadData(hRequest, &outBody[oldLen], avail, &downloaded)) {
                    ok = false;
                    break;
                }
                outBody.resize(oldLen + downloaded);
            }
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    if (!ok) outBody.clear();
    return ok;
}

bool HttpGetCurlFallback(const std::string& urlUtf8, std::string& outBody) {
    outBody.clear();
    wchar_t sysDir[MAX_PATH]{};
    if (!GetSystemDirectoryW(sysDir, MAX_PATH)) {
        return false;
    }
    std::wstring curlPath = std::wstring(sysDir) + L"\\curl.exe";
    if (GetFileAttributesW(curlPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + curlPath + L"\" -fsSL --max-time 5 \"" + Utf8ToWide(urlUtf8) + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = nullptr;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    BOOL created = CreateProcessW(
        curlPath.c_str(),
        cmdBuf.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    CloseHandle(hWrite);

    if (!created) {
        CloseHandle(hRead);
        return false;
    }

    char chunk[4096];
    DWORD readNow = 0;
    while (ReadFile(hRead, chunk, sizeof(chunk), &readNow, nullptr) && readNow > 0) {
        if (outBody.size() + readNow > 1024 * 1024) {
            break;
        }
        outBody.append(chunk, readNow);
    }
    CloseHandle(hRead);

    WaitForSingleObject(pi.hProcess, 7000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exitCode != 0 || outBody.empty()) {
        outBody.clear();
        return false;
    }
    return true;
}

uint32_t GetModuleSizeOfImage(HMODULE mod) {
    if (!mod) return 0;
    auto* base = reinterpret_cast<const uint8_t*>(mod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

bool IsExecutableAddress(const void* addr, size_t len) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(addr, &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) return false;
    constexpr DWORD kExecMask =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kExecMask) == 0) return false;
    auto start = reinterpret_cast<uintptr_t>(addr);
    auto regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return start + len <= regionEnd;
}

bool MatchBytesAt(const uint8_t* ptr, const std::string& bytes, const std::string& mask) {
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (mask[i] == 'x' && ptr[i] != static_cast<uint8_t>(bytes[i])) {
            return false;
        }
    }
    return true;
}

bool LooksLikeHookStub(const uint8_t* p) {
    // E9 rel32 (jmp), EB rel8 (short jmp), FF 25 rel32 (jmp [rip+disp32]), 48 B8 ... FF E0 (mov rax, imm64; jmp rax)
    if (p[0] == 0xE9 || p[0] == 0xEB) return true;
    if (p[0] == 0xFF && p[1] == 0x25) return true;
    if (p[0] == 0x48 && p[1] == 0xB8 && p[10] == 0xFF && p[11] == 0xE0) return true;
    return false;
}

void* ScanModuleForSignature(HMODULE mod, const std::string& sigText) {
    std::string bytes;
    std::string mask;
    if (!ParseSignaturePattern(sigText, bytes, mask)) {
        return nullptr;
    }
    uint32_t sizeOfImage = GetModuleSizeOfImage(mod);
    if (sizeOfImage == 0) return nullptr;

    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto* sec = IMAGE_FIRST_SECTION(nt);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if ((sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
            continue;
        }
        uint32_t va = sec[i].VirtualAddress;
        uint32_t rawLen = sec[i].Misc.VirtualSize;
        if (rawLen == 0) rawLen = sec[i].SizeOfRawData;
        if (va >= sizeOfImage || rawLen < bytes.size()) continue;
        uint32_t maxEnd = (va + rawLen <= sizeOfImage) ? (va + rawLen) : sizeOfImage;
        if (maxEnd - va < bytes.size()) continue;

        uint8_t* start = base + va;
        size_t limit = static_cast<size_t>(maxEnd - va) - bytes.size();
        for (size_t off = 0; off <= limit; ++off) {
            if (MatchBytesAt(start + off, bytes, mask)) {
                return start + off;
            }
        }
    }
    return nullptr;
}

} // namespace

bool ComputeFileSha256Hex(const std::wstring& filePath, std::string& outHex) {
    outHex.clear();
    HANDLE hFile = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) >= 0) {
            std::vector<uint8_t> buf(65536);
            DWORD readNow = 0;
            bool hashOk = true;
            while (ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &readNow, nullptr) && readNow > 0) {
                if (BCryptHashData(hHash, buf.data(), readNow, 0) < 0) {
                    hashOk = false;
                    break;
                }
            }
            if (hashOk) {
                uint8_t digest[32]{};
                if (BCryptFinishHash(hHash, digest, sizeof(digest), 0) >= 0) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    outHex.resize(64);
                    for (int i = 0; i < 32; ++i) {
                        outHex[static_cast<size_t>(i * 2)] = kHex[(digest[i] >> 4) & 0xFu];
                        outHex[static_cast<size_t>(i * 2 + 1)] = kHex[digest[i] & 0xFu];
                    }
                    ok = true;
                }
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    CloseHandle(hFile);
    return ok;
}

bool ParseTargetFromToml(const std::string& tomlText, uint32_t& outRva, std::string& outSig) {
    outRva = 0;
    outSig.clear();

    bool inSection = false;
    size_t lineStart = 0;
    while (lineStart < tomlText.size()) {
        size_t lineEnd = tomlText.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = tomlText.size();
        std::string line = Trim(tomlText.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;

        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            if (inSection) break;
            inSection = (line == kTargetSection);
            continue;
        }
        if (!inSection) continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = UnquoteTomlString(line.substr(eq + 1));

        if (key == "rva") {
            char* endPtr = nullptr;
            unsigned long parsed = std::strtoul(val.c_str(), &endPtr, 0);
            if (endPtr && endPtr != val.c_str()) {
                outRva = static_cast<uint32_t>(parsed);
            }
        } else if (key == "sig") {
            outSig = val;
        }
    }

    return outRva != 0 || !outSig.empty();
}

bool ParseSignaturePattern(
    const std::string& sigText,
    std::string& outBytes,
    std::string& outMask) {
    outBytes.clear();
    outMask.clear();

    size_t i = 0;
    while (i < sigText.size()) {
        while (i < sigText.size() && (sigText[i] == ' ' || sigText[i] == '\t')) ++i;
        if (i >= sigText.size()) break;
        size_t j = i;
        while (j < sigText.size() && sigText[j] != ' ' && sigText[j] != '\t') ++j;
        std::string tok = sigText.substr(i, j - i);
        i = j;

        if (tok == "?" || tok == "??") {
            outBytes.push_back('\0');
            outMask.push_back('?');
        } else if (tok.size() == 2) {
            char* endPtr = nullptr;
            unsigned long val = std::strtoul(tok.c_str(), &endPtr, 16);
            if (!endPtr || *endPtr != '\0' || val > 0xFF) {
                return false;
            }
            outBytes.push_back(static_cast<char>(val));
            outMask.push_back('x');
        } else {
            return false;
        }
    }
    return !outBytes.empty();
}

bool FetchRemoteToml(const std::string& sha256Hex, std::string& outToml) {
    const std::string urls[2] = {
        "https://gh-proxy.com/https://raw.githubusercontent.com/huanyuejue/steam-monitor/main/pattern/steamclient/" +
            sha256Hex + ".toml",
        "https://raw.githubusercontent.com/huanyuejue/steam-monitor/main/pattern/steamclient/" +
            sha256Hex + ".toml",
    };

    for (const auto& url : urls) {
        std::string body;
        if ((HttpGetWinHttp(url, body) || HttpGetCurlFallback(url, body)) &&
            body.find(kTargetSection) != std::string::npos) {
            outToml = std::move(body);
            return true;
        }
    }
    return false;
}

void* ResolveBBuildAndAsyncSendFrame(
    HMODULE targetMod,
    const std::wstring& steamDir,
    bool ostLoaded,
    std::string& outMethod) {
    outMethod.clear();
    if (!targetMod) return nullptr;

    std::wstring base = steamDir;
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base.push_back(L'\\');
    }

    std::wstring steamClientPath = base + L"steamclient64.dll";
    std::string sha256;
    uint32_t rva = 0;
    std::string sig;
    bool haveToml = false;

    if (ComputeFileSha256Hex(steamClientPath, sha256)) {
        std::wstring cachePath =
            base + L"opensteamtool\\pattern\\steamclient\\" + Utf8ToWide(sha256) + L".toml";
        std::string tomlText;

        if (ReadWholeFile(cachePath, tomlText) && ParseTargetFromToml(tomlText, rva, sig)) {
            haveToml = true;
            outMethod = "cache-toml";
        } else if (ostLoaded) {
            // Give OpenSteamTool up to 8s to download the TOML itself first.
            for (int wait = 0; wait < 16; ++wait) {
                Sleep(500);
                if (ReadWholeFile(cachePath, tomlText) && ParseTargetFromToml(tomlText, rva, sig)) {
                    haveToml = true;
                    outMethod = "cache-toml(waited)";
                    break;
                }
            }
        }

        if (!haveToml) {
            LogInfo("Local pattern TOML missing for " + sha256 + ", fetching from steam-monitor...");
            if (FetchRemoteToml(sha256, tomlText) && ParseTargetFromToml(tomlText, rva, sig)) {
                WriteWholeFile(cachePath, tomlText);
                haveToml = true;
                outMethod = "remote-toml";
            }
        }
    } else {
        LogInfo("Warning: failed to compute SHA-256 of steamclient64.dll");
    }

    uint32_t sizeOfImage = GetModuleSizeOfImage(targetMod);
    auto* modBase = reinterpret_cast<uint8_t*>(targetMod);

    if (haveToml && rva != 0 && rva < sizeOfImage && (sizeOfImage - rva) >= 16) {
        uint8_t* candidate = modBase + rva;
        if (IsExecutableAddress(candidate, 16)) {
            std::string sigBytes;
            std::string sigMask;
            if (!sig.empty() && ParseSignaturePattern(sig, sigBytes, sigMask) &&
                (sizeOfImage - rva) >= sigBytes.size() &&
                MatchBytesAt(candidate, sigBytes, sigMask)) {
                outMethod += "+rva-sig-verified";
                return candidate;
            }
            if (LooksLikeHookStub(candidate)) {
                outMethod += "+rva-already-hooked";
                return candidate;
            }
            // If TOML matched SHA-256 exactly and address is executable, accept RVA as last resort before sig scan.
            if (sig.empty()) {
                outMethod += "+rva";
                return candidate;
            }
        }
    }

    if (!sig.empty()) {
        if (void* hit = ScanModuleForSignature(targetMod, sig)) {
            outMethod += "+sig-scan";
            return hit;
        }
    }

    if (void* hit = ScanModuleForSignature(targetMod, kFallbackSig)) {
        outMethod = "builtin-fallback-sig";
        return hit;
    }

    return nullptr;
}
