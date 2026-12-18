// Windows implementation of the EOSLAN platform helpers.
#include "platform.h"

#include <bcrypt.h>
#include <mmsystem.h>
#include <share.h>

#include <algorithm>
#include <cstring>
#include <string>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winmm.lib")

namespace eoslan {

namespace {

bool g_wsaStarted = false;

std::wstring JStringToWString(JNIEnv* env, jstring value) {
    if (!value) return {};
    const jsize len = env->GetStringLength(value);
    const jchar* chars = env->GetStringChars(value, nullptr);
    if (!chars) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(chars), static_cast<size_t>(len));
    env->ReleaseStringChars(value, chars);
    return out;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
                                     nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr,
                        nullptr);
    return out;
}

}  // namespace

bool PlatformInit() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        g_wsaStarted = true;
        return true;
    }
    return false;
}

void PlatformShutdown() {
    if (g_wsaStarted) {
        WSACleanup();
        g_wsaStarted = false;
    }
}

void PlatformBeginTiming() {
    timeBeginPeriod(1);
}

void PlatformEndTiming() {
    timeEndPeriod(1);
}

const char* DeviceModelName() {
    return "PC Windows";
}

void* LoadLibraryFile(const PathString& path) {
    HMODULE module = LoadLibraryExW(path.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) {
        module = LoadLibraryW(path.c_str());
    }
    return reinterpret_cast<void*>(module);
}

void* GetLibrarySymbol(void* handle, const char* name) {
    if (!handle) return nullptr;
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), name));
}

std::string LastLibraryError() {
    return "LoadLibrary error " + std::to_string(GetLastError());
}

std::string JStringToUtf8(JNIEnv* env, jstring value) {
    return WideToUtf8(JStringToWString(env, value));
}

jstring Utf8ToJString(JNIEnv* env, const std::string& value) {
    if (value.empty()) {
        return env->NewStringUTF("");
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (needed <= 0) {
        return env->NewStringUTF("");
    }
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), wide.data(), needed);
    return env->NewString(reinterpret_cast<const jchar*>(wide.data()), static_cast<jsize>(wide.size()));
}

PathString JStringToPath(JNIEnv* env, jstring value) {
    return JStringToWString(env, value);
}

std::string PathToUtf8(const PathString& path) {
    return WideToUtf8(path);
}

std::string GetEnvUtf8(const char* name) {
    char buf[512];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return {};
    return std::string(buf, n);
}

bool RandomBytes(void* out, size_t len) {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(len),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

bool LocalTime(std::time_t t, std::tm& out) {
    return localtime_s(&out, &t) == 0;
}

std::FILE* OpenLogFileStream(const PathString& path) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    const wchar_t* mode = L"ab";
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) &&
        info.nFileSizeHigh == 0 && info.nFileSizeLow > 5u * 1024u * 1024u) {
        mode = L"wb";
    }
    return _wfsopen(path.c_str(), mode, _SH_DENYWR);
}

void ConfigureSocket(SocketHandle s) {
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
}

void CloseSocket(SocketHandle s) {
    closesocket(s);
}

void ShutdownSocket(SocketHandle s, ShutdownMode mode) {
    shutdown(s, mode == ShutdownMode::Both ? SD_BOTH : SD_SEND);
}

bool SetNonBlocking(SocketHandle s, bool nonBlocking) {
    u_long value = nonBlocking ? 1 : 0;
    return ioctlsocket(s, FIONBIO, &value) == 0;
}

int SocketSend(SocketHandle s, const void* data, int len) {
    return send(s, static_cast<const char*>(data), len, 0);
}

int SocketRecv(SocketHandle s, void* data, int len) {
    return recv(s, static_cast<char*>(data), len, 0);
}

SocketHandle AcceptSocket(SocketHandle s) {
    return accept(s, nullptr, nullptr);
}

int LastSocketError() {
    return WSAGetLastError();
}

bool IsWouldBlockError(int err) {
    return err == WSAEWOULDBLOCK;
}

bool IsSocketReadable(SocketHandle s) {
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(s, &readSet);
    timeval tv{};
    int ready = select(0, &readSet, nullptr, nullptr, &tv);
    return ready > 0 && FD_ISSET(s, &readSet);
}

SocketHandle ConnectLoopback(int port, int timeoutMs) {
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalidSocket) return kInvalidSocket;

    SetNonBlocking(s, true);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            CloseSocket(s);
            return kInvalidSocket;
        }
    }

    fd_set writeSet;
    FD_ZERO(&writeSet);
    FD_SET(s, &writeSet);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    int ready = select(0, nullptr, &writeSet, nullptr, &tv);
    if (ready <= 0 || !FD_ISSET(s, &writeSet)) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    int soError = 0;
    int soLen = sizeof(soError);
    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soLen);
    if (soError != 0) {
        CloseSocket(s);
        return kInvalidSocket;
    }

    SetNonBlocking(s, false);
    ConfigureSocket(s);
    return s;
}

SocketHandle CreateLoopbackListener(int requestedPort, bool nonBlocking, int* outPort) {
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalidSocket) return kInvalidSocket;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(requestedPort));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    if (listen(s, 2) == SOCKET_ERROR) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    if (outPort) {
        sockaddr_in bound{};
        int boundLen = sizeof(bound);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) == SOCKET_ERROR) {
            CloseSocket(s);
            return kInvalidSocket;
        }
        *outPort = ntohs(bound.sin_port);
    }
    if (nonBlocking) {
        SetNonBlocking(s, true);
    }
    return s;
}

}  // namespace eoslan
