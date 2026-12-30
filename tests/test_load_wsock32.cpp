#include <windows.h>

#include <cassert>
#include <cstdint>
#include <iostream>

int main() {
    static const char* kExports[75] = {
        "AcceptEx",
        "EnumProtocolsA",
        "EnumProtocolsW",
        "GetAcceptExSockaddrs",
        "GetAddressByNameA",
        "GetAddressByNameW",
        "GetNameByTypeA",
        "GetNameByTypeW",
        "GetServiceA",
        "GetServiceW",
        "GetTypeByNameA",
        "GetTypeByNameW",
        "MigrateWinsockConfiguration",
        "NPLoadNameSpaces",
        "SetServiceA",
        "SetServiceW",
        "TransmitFile",
        "WEP",
        "WSAAsyncGetHostByAddr",
        "WSAAsyncGetHostByName",
        "WSAAsyncGetProtoByName",
        "WSAAsyncGetProtoByNumber",
        "WSAAsyncGetServByName",
        "WSAAsyncGetServByPort",
        "WSAAsyncSelect",
        "WSACancelAsyncRequest",
        "WSACancelBlockingCall",
        "WSACleanup",
        "WSAGetLastError",
        "WSAIsBlocking",
        "WSARecvEx",
        "WSASetBlockingHook",
        "WSASetLastError",
        "WSAStartup",
        "WSAUnhookBlockingHook",
        "WSApSetPostRoutine",
        "__WSAFDIsSet",
        "accept",
        "bind",
        "closesocket",
        "connect",
        "dn_expand",
        "gethostbyaddr",
        "gethostbyname",
        "gethostname",
        "getnetbyname",
        "getpeername",
        "getprotobyname",
        "getprotobynumber",
        "getservbyname",
        "getservbyport",
        "getsockname",
        "getsockopt",
        "htonl",
        "htons",
        "inet_addr",
        "inet_network",
        "inet_ntoa",
        "ioctlsocket",
        "listen",
        "ntohl",
        "ntohs",
        "rcmd",
        "recv",
        "recvfrom",
        "rexec",
        "rresvport",
        "s_perror",
        "select",
        "send",
        "sendto",
        "sethostname",
        "setsockopt",
        "shutdown",
        "socket",
    };

    static const WORD kCheckOrdinals[] = {7, 16, 17, 21, 1141, 1142};

    HMODULE h = LoadLibraryW(L"dist\\wsock32.dll");
    if (!h) {
        std::cerr << "LoadLibraryW(dist\\wsock32.dll) failed, err=" << GetLastError() << "\n";
        return 1;
    }

    for (const char* name : kExports) {
        FARPROC p = GetProcAddress(h, name);
        if (!p) {
            std::cerr << "Missing export by name: " << name << "\n";
            FreeLibrary(h);
            return 2;
        }
    }

    for (WORD ord : kCheckOrdinals) {
        FARPROC p = GetProcAddress(h, MAKEINTRESOURCEA(ord));
        if (!p) {
            std::cerr << "Missing export by ordinal: " << ord << "\n";
            FreeLibrary(h);
            return 3;
        }
    }

    // Verify PE forwarder (ws2_32.htons)
    using htons_t = uint16_t(WINAPI*)(uint16_t);
    auto fnHtons = reinterpret_cast<htons_t>(reinterpret_cast<void*>(GetProcAddress(h, "htons")));
    assert(fnHtons != nullptr);
    uint16_t swapped = fnHtons(0x1234u);
    assert(swapped == 0x3412u);

    // Verify runtime proxy (System32\wsock32.dll recv)
    using recv_t = int(WINAPI*)(uintptr_t, char*, int, int);
    auto fnRecv = reinterpret_cast<recv_t>(reinterpret_cast<void*>(GetProcAddress(h, "recv")));
    assert(fnRecv != nullptr);
    char buf[4]{};
    int rc = fnRecv(static_cast<uintptr_t>(-1), buf, 1, 0);
    assert(rc == -1);

    std::cout << "[PASS] Loaded dist\\wsock32.dll, 75/75 named exports + ordinals resolved, "
              << "htons(0x1234)=0x" << std::hex << swapped << std::dec
              << ", recv(-1)=" << rc << ".\n";
    FreeLibrary(h);
    return 0;
}
