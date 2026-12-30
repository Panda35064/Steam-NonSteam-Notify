#include <windows.h>

#include <cstdint>
#include <string>

namespace {

using getsockopt_t = int(WINAPI*)(uintptr_t s, int level, int optname, char* optval, int* optlen);
using recv_t = int(WINAPI*)(uintptr_t s, char* buf, int len, int flags);
using recvfrom_t = int(WINAPI*)(uintptr_t s, char* buf, int len, int flags, void* from, int* fromlen);
using setsockopt_t = int(WINAPI*)(uintptr_t s, int level, int optname, const char* optval, int optlen);

INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;
HMODULE g_realWsock32 = nullptr;
getsockopt_t g_getsockopt = nullptr;
recv_t g_recv = nullptr;
recvfrom_t g_recvfrom = nullptr;
setsockopt_t g_setsockopt = nullptr;

template <typename Fn>
Fn LoadExport(HMODULE mod, const char* name) {
    FARPROC proc = GetProcAddress(mod, name);
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(proc));
}

BOOL CALLBACK InitRealWsock32(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t sysDir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return TRUE;
    }
    std::wstring path(sysDir, n);
    if (!path.empty() && path.back() != L'\\') {
        path.push_back(L'\\');
    }
    path += L"wsock32.dll";

    g_realWsock32 = LoadLibraryW(path.c_str());
    if (g_realWsock32) {
        g_getsockopt = LoadExport<getsockopt_t>(g_realWsock32, "getsockopt");
        g_recv = LoadExport<recv_t>(g_realWsock32, "recv");
        g_recvfrom = LoadExport<recvfrom_t>(g_realWsock32, "recvfrom");
        g_setsockopt = LoadExport<setsockopt_t>(g_realWsock32, "setsockopt");
    }
    return TRUE;
}

void EnsureLoaded() {
    InitOnceExecuteOnce(&g_initOnce, InitRealWsock32, nullptr, nullptr);
}

} // namespace

extern "C" {

int WINAPI proxy_getsockopt(uintptr_t s, int level, int optname, char* optval, int* optlen) {
    EnsureLoaded();
    return g_getsockopt ? g_getsockopt(s, level, optname, optval, optlen) : -1;
}

int WINAPI proxy_recv(uintptr_t s, char* buf, int len, int flags) {
    EnsureLoaded();
    return g_recv ? g_recv(s, buf, len, flags) : -1;
}

int WINAPI proxy_recvfrom(uintptr_t s, char* buf, int len, int flags, void* from, int* fromlen) {
    EnsureLoaded();
    return g_recvfrom ? g_recvfrom(s, buf, len, flags, from, fromlen) : -1;
}

int WINAPI proxy_setsockopt(uintptr_t s, int level, int optname, const char* optval, int optlen) {
    EnsureLoaded();
    return g_setsockopt ? g_setsockopt(s, level, optname, optval, optlen) : -1;
}

} // extern "C"
