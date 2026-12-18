// Small platform abstraction for the EOSLAN native bridge.
// Everything OS-specific lives in platform_win.cpp / platform_posix.cpp; the bridge core only
// uses the helpers declared here.
#pragma once

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <dlfcn.h>
#endif

namespace eoslan {

#if defined(_WIN32)
using SocketHandle = SOCKET;
inline constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
using PathString = std::wstring;
#else
using SocketHandle = int;
inline constexpr SocketHandle kInvalidSocket = -1;
using PathString = std::string;
#endif

enum class ShutdownMode { Both, Write };

// Process / library lifecycle.
bool PlatformInit();
void PlatformShutdown();
void PlatformBeginTiming();
void PlatformEndTiming();
const char* DeviceModelName();

// Dynamic libraries.
void* LoadLibraryFile(const PathString& path);
void* GetLibrarySymbol(void* handle, const char* name);
std::string LastLibraryError();

// Strings, paths and environment.
std::string JStringToUtf8(JNIEnv* env, jstring value);
jstring Utf8ToJString(JNIEnv* env, const std::string& value);
PathString JStringToPath(JNIEnv* env, jstring value);
std::string PathToUtf8(const PathString& path);
std::string GetEnvUtf8(const char* name);

// Misc utilities.
bool RandomBytes(void* out, size_t len);
bool LocalTime(std::time_t t, std::tm& out);
std::FILE* OpenLogFileStream(const PathString& path);

// Local TCP sockets.
void ConfigureSocket(SocketHandle s);
void CloseSocket(SocketHandle s);
void ShutdownSocket(SocketHandle s, ShutdownMode mode);
bool SetNonBlocking(SocketHandle s, bool nonBlocking);
int SocketSend(SocketHandle s, const void* data, int len);
int SocketRecv(SocketHandle s, void* data, int len);
SocketHandle AcceptSocket(SocketHandle s);
int LastSocketError();
bool IsWouldBlockError(int err);
bool IsSocketReadable(SocketHandle s);
SocketHandle ConnectLoopback(int port, int timeoutMs);
SocketHandle CreateLoopbackListener(int requestedPort, bool nonBlocking, int* outPort);

}  // namespace eoslan
