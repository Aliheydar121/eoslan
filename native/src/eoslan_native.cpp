// EOSLAN native bridge: Epic Online Services Connect/P2P + local TCP tunnel.
//
// Design notes:
//  * Every EOS SDK call runs on one pump thread. The JVM thread only enqueues commands and reads
//    status/events under a small mutex.
//  * The EOS SDK DLL is loaded explicitly at runtime with LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR so its
//    bundled vcruntime dependencies beside it are found without touching the process DLL path.
//  * Wire protocol: EOS P2P socket name and HMAC key are derived from the 64-bit session token.
//    Control channel 0 carries HELLO/CHALLENGE/AUTH/OK/DENY and keepalives. Channel 1 carries a
//    reliable-ordered stream of DATA/CLOSE (and the initial START frame).
//  * TCP half-close is preserved so Minecraft's final disconnect packet is delivered cleanly.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <mmsystem.h>
#include <jni.h>

#include "eos_sdk.h"
#include "eos_init.h"
#include "eos_connect.h"
#include "eos_p2p.h"
#include "eos_logging.h"

#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <share.h>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winmm.lib")

namespace {

// ---------------------------------------------------------------------------------------------
// EOS functions (loaded dynamically so the SDK DLL can live beside this DLL)
// ---------------------------------------------------------------------------------------------

#define EOS_FUNCTIONS(X) \
    X(EOS_Initialize) \
    X(EOS_Shutdown) \
    X(EOS_Platform_Create) \
    X(EOS_Platform_Release) \
    X(EOS_Platform_Tick) \
    X(EOS_Platform_GetConnectInterface) \
    X(EOS_Platform_GetP2PInterface) \
    X(EOS_EResult_ToString) \
    X(EOS_ProductUserId_ToString) \
    X(EOS_ProductUserId_FromString) \
    X(EOS_Logging_SetCallback) \
    X(EOS_Logging_SetLogLevel) \
    X(EOS_Connect_CreateDeviceId) \
    X(EOS_Connect_Login) \
    X(EOS_Connect_CreateUser) \
    X(EOS_Connect_AddNotifyAuthExpiration) \
    X(EOS_P2P_SendPacket) \
    X(EOS_P2P_GetNextReceivedPacketSize) \
    X(EOS_P2P_ReceivePacket) \
    X(EOS_P2P_AcceptConnection) \
    X(EOS_P2P_CloseConnection) \
    X(EOS_P2P_CloseConnections) \
    X(EOS_P2P_AddNotifyPeerConnectionRequest) \
    X(EOS_P2P_AddNotifyPeerConnectionEstablished) \
    X(EOS_P2P_AddNotifyPeerConnectionInterrupted) \
    X(EOS_P2P_AddNotifyPeerConnectionClosed) \
    X(EOS_P2P_SetRelayControl) \
    X(EOS_P2P_SetPacketQueueSize) \
    X(EOS_P2P_GetPacketQueueInfo)

#define DECLARE_EOS_PFN(name) static decltype(&name) p##name = nullptr;
EOS_FUNCTIONS(DECLARE_EOS_PFN)
#undef DECLARE_EOS_PFN

HMODULE g_eosModule = nullptr;

bool ResolveEosFunctions() {
    std::string missing;
#define RESOLVE_EOS_PFN(name) \
    p##name = reinterpret_cast<decltype(&name)>(GetProcAddress(g_eosModule, #name)); \
    if (!p##name && missing.empty()) missing = #name;
    EOS_FUNCTIONS(RESOLVE_EOS_PFN)
#undef RESOLVE_EOS_PFN
    if (!missing.empty()) {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------

std::wstring JStringToWString(JNIEnv* env, jstring value) {
    if (!value) return {};
    const jsize len = env->GetStringLength(value);
    const jchar* chars = env->GetStringChars(value, nullptr);
    if (!chars) return {};
    std::wstring out(reinterpret_cast<const wchar_t*>(chars), static_cast<size_t>(len));
    env->ReleaseStringChars(value, chars);
    return out;
}

std::string JStringToUtf8(JNIEnv* env, jstring value) {
    std::wstring wide = JStringToWString(env, value);
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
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

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string SanitizeLine(std::string s) {
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}

std::string TruncateUtf8(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
        cut--;
    }
    return s.substr(0, cut);
}

std::string GetEnvUtf8(const char* name) {
    char buf[512];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return {};
    return std::string(buf, n);
}

double NowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool RandomBytes(void* out, size_t len) {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), static_cast<ULONG>(len),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

// ---------------------------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------------------------

std::mutex g_logMx;
FILE* g_logFile = nullptr;

void LogMsg(const char* fmt, ...) {
    char text[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    using namespace std::chrono;
    auto now = system_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &t);
    char stamp[32];
    snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec,
             static_cast<int>(ms.count()));

    std::lock_guard<std::mutex> lock(g_logMx);
    if (g_logFile) {
        fprintf(g_logFile, "%s %s\n", stamp, text);
        fflush(g_logFile);
    }
}

void OpenLogFile(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(g_logMx);
    if (g_logFile) {
        fclose(g_logFile);
        g_logFile = nullptr;
    }
    if (path.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) &&
        info.nFileSizeHigh == 0 && info.nFileSizeLow > 5u * 1024u * 1024u) {
        g_logFile = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
    } else {
        g_logFile = _wfsopen(path.c_str(), L"ab", _SH_DENYWR);
    }
}

void CloseLogFile() {
    std::lock_guard<std::mutex> lock(g_logMx);
    if (g_logFile) {
        fclose(g_logFile);
        g_logFile = nullptr;
    }
}

// ---------------------------------------------------------------------------------------------
// Shared status / event queue (read by JVM, written on the pump thread)
// ---------------------------------------------------------------------------------------------

std::mutex g_stateMx;
std::deque<std::string> g_events;

// Login state: 0 idle, 1 starting, 2 logging in, 3 online, 4 error
int g_statusLoginState = 0;
std::string g_statusSelfPuid;
std::string g_statusLoginError;
int g_statusRetrySeconds = 0;

bool g_statusHosting = false;
int g_statusHostPeers = 0;

// Client state: 0 idle, 1 connecting, 2 ready, 3 active, 4 failed, 5 closed
int g_statusClientState = 0;
int g_statusClientPort = 0;
std::string g_statusClientError;
std::string g_statusRoute;

void PushEvent(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_events.push_back(line);
}

void SetLoginStatus(int state, const std::string& error) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusLoginState = state;
    g_statusLoginError = SanitizeLine(error);
    if (state != 4) g_statusRetrySeconds = 0;
}

void SetSelfPuid(const std::string& puid) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusSelfPuid = puid;
}

void SetHostingStatus(bool hosting, int peers) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusHosting = hosting;
    g_statusHostPeers = peers;
}

void SetClientStatus(int state, int port, const std::string& error, const std::string& route) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusClientState = state;
    g_statusClientPort = port;
    g_statusClientError = SanitizeLine(error);
    g_statusRoute = SanitizeLine(route);
}

void SetClientRoute(const std::string& route) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusRoute = SanitizeLine(route);
}

void SetRetrySeconds(int seconds) {
    std::lock_guard<std::mutex> lock(g_stateMx);
    g_statusRetrySeconds = seconds;
}

// ---------------------------------------------------------------------------------------------
// Configuration passed from Java
// ---------------------------------------------------------------------------------------------

std::string g_productName = "EOSLAN";
std::string g_productVersion = "0.1.0";
std::string g_productId;
std::string g_sandboxId;
std::string g_deploymentId;
std::string g_clientId;
std::string g_clientSecret;
std::string g_displayName = "Player";
std::string g_cacheDir;
std::wstring g_logPath;

// ---------------------------------------------------------------------------------------------
// Pump-thread-owned state
// ---------------------------------------------------------------------------------------------

std::atomic<bool> g_running{false};
std::atomic<bool> g_stopRequested{false};
std::thread g_pumpThread;
bool g_wsaStarted = false;

// Developer test transport (enabled only by EOSLAN_TEST_TRANSPORT env var). It replaces the EOS
// P2P packet transport with one loopback TCP link so the tunnel protocol and Minecraft integration
// can be exercised end-to-end without EOS credentials. Production users never set these variables.
bool g_testTransport = false;
bool g_testHostMode = false;
bool g_eosInitialized = false;
std::string g_testSelfPuid = "11111111111111111111111111111111";
std::string g_testPeerPuid = "22222222222222222222222222222222";
int g_testListenPort = 0;
int g_testConnectPort = 0;
SOCKET g_testListenSock = INVALID_SOCKET;
SOCKET g_testSock = INVALID_SOCKET;
std::vector<uint8_t> g_testRecvBuf;
const EOS_ProductUserId kTestPeerHandle = reinterpret_cast<EOS_ProductUserId>(static_cast<uintptr_t>(0x1));

struct Command {
    enum class Type { StartHost, StopHost, Connect, CancelConnect };
    Type type;
    int port = 0;
    std::array<uint8_t, 8> token{};
    std::string puid;
};

std::mutex g_cmdMx;
std::deque<Command> g_commands;

EOS_HPlatform g_platform = nullptr;
EOS_HConnect g_connect = nullptr;
EOS_HP2P g_p2p = nullptr;
EOS_ProductUserId g_self = nullptr;
std::string g_selfPuid;

bool g_loginInFlight = false;
bool g_deviceReady = false;
double g_nextLoginRetry = 0;
double g_retryDelay = 5.0;
bool g_notificationsRegistered = false;

// Host session
bool g_hostActive = false;
int g_hostPort = 0;
std::array<uint8_t, 8> g_hostToken{};
EOS_P2P_SocketId g_hostSocket{};
std::string g_hostSocketName;

// Client session
enum class ClientPhase { Idle, Connecting, Ready, Active, Failed };
ClientPhase g_clientPhase = ClientPhase::Idle;
std::string g_clientHostPuid;
EOS_ProductUserId g_clientHostId = nullptr;
std::array<uint8_t, 8> g_clientToken{};
std::array<uint8_t, 16> g_clientNonce{};
std::array<uint8_t, 16> g_clientHostNonce{};
EOS_P2P_SocketId g_clientSocket{};
std::string g_clientSocketName;
bool g_clientGotChallenge = false;
double g_clientStartTime = 0;
double g_clientLastHello = 0;
double g_clientLastAuth = 0;
double g_clientReadyAt = 0;
SOCKET g_clientListenSock = INVALID_SOCKET;
int g_clientListenPort = 0;

struct DelayedClose {
    double at;
    EOS_ProductUserId peerId;
    std::string peer;
    EOS_P2P_SocketId socket;
};
std::vector<DelayedClose> g_delayedCloses;

// ---------------------------------------------------------------------------------------------
// Tunnel
// ---------------------------------------------------------------------------------------------

constexpr uint8_t kChannelControl = 0;
constexpr uint8_t kChannelData = 1;
constexpr uint8_t kFrameData = 1;
constexpr uint8_t kFrameClose = 2;
constexpr uint8_t kFrameStart = 3;
constexpr uint8_t kProtoVersion = 1;

constexpr uint8_t kCtrlHello = 1;
constexpr uint8_t kCtrlChallenge = 2;
constexpr uint8_t kCtrlAuth = 3;
constexpr uint8_t kCtrlOk = 4;
constexpr uint8_t kCtrlDeny = 5;
constexpr uint8_t kCtrlPing = 6;
constexpr uint8_t kCtrlPong = 7;

constexpr uint8_t kDenyAuth = 1;
constexpr uint8_t kDenyNotHosting = 2;
constexpr uint8_t kDenyServerUnavailable = 3;
constexpr uint8_t kDenyBusy = 4;
constexpr uint8_t kDenyRateLimited = 5;

constexpr int kMaxDataPayload = EOS_P2P_MAX_PACKET_SIZE - 1;  // 1169 data bytes per EOS packet
constexpr size_t kOutQueueMax = 8u << 20;
constexpr size_t kInQueueMax = 16u << 20;
constexpr uint64_t kEosOutQueueHigh = 4u << 20;
constexpr double kHandshakeTimeout = 45.0;
constexpr double kReadyTimeout = 30.0;
constexpr double kHostPendingTimeout = 15.0;
constexpr double kTunnelIdleTimeout = 120.0;
constexpr double kPingInterval = 5.0;
constexpr size_t kMaxHostPeers = 16;

struct Tunnel {
    std::string peer;
    EOS_ProductUserId peerId = nullptr;
    bool hostSide = false;
    bool awaitingStart = false;
    bool notifiedJoined = false;
    SOCKET sock = INVALID_SOCKET;
    std::thread reader;
    std::thread writer;
    bool threadsStarted = false;
    std::mutex mx;
    std::condition_variable cv;
    std::deque<std::vector<uint8_t>> outQ;
    size_t outBytes = 0;
    std::deque<std::vector<uint8_t>> inQ;
    size_t inBytes = 0;
    bool localReadClosed = false;
    bool closeFrameSent = false;
    bool remoteCloseReceived = false;
    bool localSendShutdown = false;
    bool closing = false;
    bool forceClose = false;
    double createdAt = 0;
    double lastRecv = 0;
    double lastPing = 0;
};

struct HostPending {
    std::string peer;
    EOS_ProductUserId peerId = nullptr;
    std::array<uint8_t, 16> clientNonce{};
    std::array<uint8_t, 16> hostNonce{};
    double createdAt = 0;
};

std::map<std::string, std::shared_ptr<Tunnel>> g_hostTunnels;
std::map<std::string, HostPending> g_hostPending;
std::map<std::string, std::pair<int, double>> g_authFailures;
std::shared_ptr<Tunnel> g_clientTunnel;

// ---------------------------------------------------------------------------------------------
// EOS helpers
// ---------------------------------------------------------------------------------------------

std::string ResultToString(EOS_EResult result) {
    if (pEOS_EResult_ToString) {
        const char* text = pEOS_EResult_ToString(result);
        if (text) return text;
    }
    return "EOS_Unknown";
}

std::string PuidToString(EOS_ProductUserId id) {
    if (!id || !pEOS_ProductUserId_ToString) return {};
    char buf[128];
    std::memset(buf, 0, sizeof(buf));
    int32_t len = static_cast<int32_t>(sizeof(buf));
    if (pEOS_ProductUserId_ToString(id, buf, &len) != EOS_EResult::EOS_Success) return {};
    return std::string(buf, strnlen(buf, sizeof(buf)));
}

EOS_P2P_SocketId MakeSocketId(const std::string& name) {
    EOS_P2P_SocketId socket{};
    socket.ApiVersion = EOS_P2P_SOCKETID_API_LATEST;
    strncpy_s(socket.SocketName, sizeof(socket.SocketName), name.c_str(), _TRUNCATE);
    return socket;
}

std::string DeriveSocketName(const uint8_t token[8]) {
    eoslan::Sha256 sha;
    static const char prefix[] = "EOSLAN-SOCKET-v1";
    sha.update(prefix, sizeof(prefix) - 1);
    sha.update(token, 8);
    auto digest = sha.final();
    return "eoslan-" + eoslan::hexLower(digest.data(), 12);
}

std::vector<uint8_t> BuildAuthData(const std::string& hostPuidLower, const std::string& clientPuidLower,
                                   const uint8_t* clientNonce, const uint8_t* hostNonce) {
    static const char prefix[] = "EOSLAN-AUTH-v1";
    std::vector<uint8_t> data;
    data.reserve(sizeof(prefix) + hostPuidLower.size() + clientPuidLower.size() + 36);
    data.insert(data.end(), prefix, prefix + sizeof(prefix) - 1);
    data.push_back(0);
    data.insert(data.end(), hostPuidLower.begin(), hostPuidLower.end());
    data.push_back(0);
    data.insert(data.end(), clientPuidLower.begin(), clientPuidLower.end());
    data.push_back(0);
    data.insert(data.end(), clientNonce, clientNonce + 16);
    data.insert(data.end(), hostNonce, hostNonce + 16);
    data.push_back(kProtoVersion);
    return data;
}

std::array<uint8_t, 32> ComputeAuthMac(const uint8_t token[8], const std::string& hostPuidLower,
                                       const std::string& clientPuidLower, const uint8_t* clientNonce,
                                       const uint8_t* hostNonce) {
    auto data = BuildAuthData(hostPuidLower, clientPuidLower, clientNonce, hostNonce);
    return eoslan::hmacSha256(token, 8, data.data(), data.size());
}

EOS_P2P_SendPacketOptions MakeSendOptions(EOS_ProductUserId remoteId, const EOS_P2P_SocketId* socket,
                                          uint8_t channel, const void* data, uint32_t len,
                                          EOS_EPacketReliability reliability, bool allowDelayed) {
    EOS_P2P_SendPacketOptions o{};
    o.ApiVersion = EOS_P2P_SENDPACKET_API_LATEST;
    o.LocalUserId = g_self;
    o.RemoteUserId = remoteId;
    o.SocketId = socket;
    o.Channel = channel;
    o.DataLengthBytes = len;
    o.Data = data;
    o.bAllowDelayedDelivery = allowDelayed ? EOS_TRUE : EOS_FALSE;
    o.Reliability = reliability;
    o.bDisableAutoAcceptConnection = EOS_FALSE;
    return o;
}

EOS_EResult TestSendFrame(uint8_t channel, const void* data, uint32_t len) {
    if (g_testSock == INVALID_SOCKET) return EOS_EResult::EOS_NoConnection;
    uint8_t header[5];
    header[0] = static_cast<uint8_t>(len >> 24);
    header[1] = static_cast<uint8_t>(len >> 16);
    header[2] = static_cast<uint8_t>(len >> 8);
    header[3] = static_cast<uint8_t>(len);
    header[4] = channel;
    auto sendAll = [&](const uint8_t* ptr, size_t count) {
        size_t off = 0;
        while (off < count) {
            int n = send(g_testSock, reinterpret_cast<const char*>(ptr + off), static_cast<int>(count - off), 0);
            if (n <= 0) return false;
            off += static_cast<size_t>(n);
        }
        return true;
    };
    if (!sendAll(header, sizeof(header))) return EOS_EResult::EOS_UnexpectedError;
    if (len > 0 && !sendAll(static_cast<const uint8_t*>(data), len)) return EOS_EResult::EOS_UnexpectedError;
    return EOS_EResult::EOS_Success;
}

EOS_EResult SendReliable(bool hostSide, EOS_ProductUserId peerId, uint8_t channel, const void* data, uint32_t len) {
    if (g_testTransport) return TestSendFrame(channel, data, len);
    if (!g_p2p || !g_self || !peerId) return EOS_EResult::EOS_InvalidParameters;
    const EOS_P2P_SocketId* socket = hostSide ? &g_hostSocket : &g_clientSocket;
    auto o = MakeSendOptions(peerId, socket, channel, data, len, EOS_EPacketReliability::EOS_PR_ReliableOrdered, true);
    return pEOS_P2P_SendPacket(g_p2p, &o);
}

EOS_EResult SendUnreliable(bool hostSide, EOS_ProductUserId peerId, uint8_t channel, const void* data, uint32_t len) {
    if (g_testTransport) return TestSendFrame(channel, data, len);
    if (!g_p2p || !g_self || !peerId) return EOS_EResult::EOS_InvalidParameters;
    const EOS_P2P_SocketId* socket = hostSide ? &g_hostSocket : &g_clientSocket;
    auto o = MakeSendOptions(peerId, socket, channel, data, len, EOS_EPacketReliability::EOS_PR_UnreliableUnordered, false);
    return pEOS_P2P_SendPacket(g_p2p, &o);
}

EOS_EResult SendControlLogged(bool hostSide, EOS_ProductUserId peerId, const void* data, uint32_t len, const char* what) {
    EOS_EResult result = SendReliable(hostSide, peerId, kChannelControl, data, len);
    if (result != EOS_EResult::EOS_Success) {
        LogMsg("P2P control send failed (%s): %s", what, ResultToString(result).c_str());
    }
    return result;
}

bool EosOutQueueHigh() {
    if (g_testTransport || !g_p2p) return false;
    EOS_P2P_GetPacketQueueInfoOptions o{};
    o.ApiVersion = EOS_P2P_GETPACKETQUEUEINFO_API_LATEST;
    EOS_P2P_PacketQueueInfo info{};
    if (pEOS_P2P_GetPacketQueueInfo(g_p2p, &o, &info) != EOS_EResult::EOS_Success) return false;
    return info.OutgoingPacketQueueCurrentSizeBytes > kEosOutQueueHigh;
}

void ScheduleCloseConnection(EOS_ProductUserId peerId, const std::string& socketName, double delaySec) {
    if (g_testTransport || !peerId || socketName.empty()) return;
    DelayedClose d{};
    d.at = NowSec() + delaySec;
    d.peerId = peerId;
    d.socket = MakeSocketId(socketName);
    g_delayedCloses.push_back(d);
}

void ProcessDelayedCloses() {
    if (g_testTransport || g_delayedCloses.empty() || !g_p2p || !g_self) return;
    double now = NowSec();
    for (auto it = g_delayedCloses.begin(); it != g_delayedCloses.end();) {
        if (now >= it->at) {
            EOS_P2P_CloseConnectionOptions o{};
            o.ApiVersion = EOS_P2P_CLOSECONNECTION_API_LATEST;
            o.LocalUserId = g_self;
            o.RemoteUserId = it->peerId;
            o.SocketId = &it->socket;
            pEOS_P2P_CloseConnection(g_p2p, &o);
            it = g_delayedCloses.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Local sockets
// ---------------------------------------------------------------------------------------------

void ConfigureSocket(SOCKET s) {
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
}

SOCKET ConnectLoopback(int port, int timeoutMs) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            closesocket(s);
            return INVALID_SOCKET;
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
        closesocket(s);
        return INVALID_SOCKET;
    }
    int soError = 0;
    int soLen = sizeof(soError);
    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soLen);
    if (soError != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    nonBlocking = 0;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    ConfigureSocket(s);
    return s;
}

SOCKET CreateClientListener(int* outPort) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    if (listen(s, 2) == SOCKET_ERROR) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    sockaddr_in bound{};
    int boundLen = sizeof(bound);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) == SOCKET_ERROR) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    *outPort = ntohs(bound.sin_port);
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    return s;
}

void CloseClientListener() {
    if (g_clientListenSock != INVALID_SOCKET) {
        closesocket(g_clientListenSock);
        g_clientListenSock = INVALID_SOCKET;
    }
    g_clientListenPort = 0;
}

// ---------------------------------------------------------------------------------------------
// Tunnel threads and lifecycle
// ---------------------------------------------------------------------------------------------

void ReaderLoop(std::shared_ptr<Tunnel> t) {
    std::vector<uint8_t> buf(kMaxDataPayload);
    while (true) {
        {
            std::unique_lock<std::mutex> lock(t->mx);
            t->cv.wait(lock, [&] { return t->closing || t->outBytes < kOutQueueMax; });
            if (t->closing) return;
        }
        int n = recv(t->sock, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0);
        if (n > 0) {
            std::lock_guard<std::mutex> lock(t->mx);
            if (t->closing) return;
            t->outQ.emplace_back(buf.begin(), buf.begin() + n);
            t->outBytes += static_cast<size_t>(n);
        } else if (n == 0) {
            std::lock_guard<std::mutex> lock(t->mx);
            t->localReadClosed = true;
            return;
        } else {
            std::lock_guard<std::mutex> lock(t->mx);
            if (!t->closing) {
                t->localReadClosed = true;
                t->forceClose = true;
            }
            return;
        }
    }
}

void WriterLoop(std::shared_ptr<Tunnel> t) {
    while (true) {
        std::vector<uint8_t> item;
        {
            std::unique_lock<std::mutex> lock(t->mx);
            t->cv.wait(lock, [&] {
                return t->closing || !t->inQ.empty() || (t->remoteCloseReceived && !t->localSendShutdown);
            });
            if (t->closing) return;
            if (!t->inQ.empty()) {
                item = std::move(t->inQ.front());
                t->inQ.pop_front();
                t->inBytes -= item.size();
            } else if (t->remoteCloseReceived && !t->localSendShutdown) {
                t->localSendShutdown = true;
                shutdown(t->sock, SD_SEND);
                t->cv.notify_all();
                continue;
            } else {
                continue;
            }
        }
        size_t offset = 0;
        bool ok = true;
        while (offset < item.size()) {
            int n = send(t->sock, reinterpret_cast<const char*>(item.data() + offset),
                         static_cast<int>(item.size() - offset), 0);
            if (n <= 0) {
                ok = false;
                break;
            }
            offset += static_cast<size_t>(n);
        }
        if (!ok) {
            std::lock_guard<std::mutex> lock(t->mx);
            if (!t->closing) t->forceClose = true;
            return;
        }
    }
}

void StartTunnelThreads(const std::shared_ptr<Tunnel>& t) {
    if (t->threadsStarted) return;
    t->threadsStarted = true;
    t->reader = std::thread(ReaderLoop, t);
    t->writer = std::thread(WriterLoop, t);
}

int CountHostPeers() {
    int count = 0;
    for (const auto& entry : g_hostTunnels) {
        if (entry.second->threadsStarted) count++;
    }
    return count;
}

void UpdateHostPeerStatus() {
    SetHostingStatus(g_hostActive, CountHostPeers());
}

void CloseTunnel(const std::shared_ptr<Tunnel>& t, bool sendClose, const std::string& reason, bool emitClientEvent) {
    if (!t) return;
    if (sendClose && !t->closeFrameSent && t->peerId) {
        uint8_t frame = kFrameClose;
        SendReliable(t->hostSide, t->peerId, kChannelData, &frame, 1);
        t->closeFrameSent = true;
    }

    {
        std::lock_guard<std::mutex> lock(t->mx);
        t->closing = true;
        if (t->sock != INVALID_SOCKET) {
            shutdown(t->sock, SD_BOTH);
        }
    }
    t->cv.notify_all();

    if (t->reader.joinable()) t->reader.join();
    if (t->writer.joinable()) t->writer.join();
    if (t->sock != INVALID_SOCKET) {
        closesocket(t->sock);
        t->sock = INVALID_SOCKET;
    }

    bool wasHost = t->hostSide;
    if (wasHost) {
        g_hostTunnels.erase(t->peer);
        if (t->notifiedJoined) {
            PushEvent("HOST_PEER_LEFT\t" + t->peer);
            LogMsg("Host tunnel closed: peer=%s reason=%s", t->peer.substr(0, 8).c_str(), reason.c_str());
        } else {
            LogMsg("Host tunnel closed before start: peer=%s reason=%s", t->peer.substr(0, 8).c_str(), reason.c_str());
        }
        UpdateHostPeerStatus();
    } else {
        bool wasCurrent = g_clientTunnel == t;
        if (wasCurrent) {
            g_clientTunnel.reset();
            CloseClientListener();
            g_clientPhase = (reason == "cancelled") ? ClientPhase::Idle : ClientPhase::Idle;
            if (g_clientHostId) {
                ScheduleCloseConnection(g_clientHostId, g_clientSocketName, 0.3);
            }
            SetClientStatus(5, 0, reason, "");
            if (emitClientEvent) {
                PushEvent("CONNECT_CLOSED\t" + SanitizeLine(reason));
            }
        }
        LogMsg("Client tunnel closed: peer=%s reason=%s", t->peer.substr(0, 8).c_str(), reason.c_str());
    }
}

void ForceCloseHostTunnels(const std::string& reason) {
    std::vector<std::shared_ptr<Tunnel>> list;
    for (auto& entry : g_hostTunnels) list.push_back(entry.second);
    for (auto& t : list) {
        CloseTunnel(t, true, reason, false);
        ScheduleCloseConnection(t->peerId, g_hostSocketName, 0.6);
    }
    g_hostTunnels.clear();
    UpdateHostPeerStatus();
}

void CloseTestTransport() {
    if (g_testListenSock != INVALID_SOCKET) {
        closesocket(g_testListenSock);
        g_testListenSock = INVALID_SOCKET;
    }
    if (g_testSock != INVALID_SOCKET) {
        shutdown(g_testSock, SD_BOTH);
        closesocket(g_testSock);
        g_testSock = INVALID_SOCKET;
    }
    g_testRecvBuf.clear();
}

void ResetClientSession(bool closeEosConnection) {
    CloseClientListener();
    if (g_testTransport) {
        CloseTestTransport();
    }
    auto t = g_clientTunnel;
    g_clientTunnel.reset();
    if (t) {
        CloseTunnel(t, true, "cancelled", false);
    }
    if (closeEosConnection && g_clientHostId && !g_clientSocketName.empty()) {
        ScheduleCloseConnection(g_clientHostId, g_clientSocketName, 0.3);
    }
    g_clientPhase = ClientPhase::Idle;
    g_clientHostPuid.clear();
    g_clientHostId = nullptr;
    g_clientToken.fill(0);
    g_clientNonce.fill(0);
    g_clientHostNonce.fill(0);
    g_clientSocketName.clear();
    g_clientGotChallenge = false;
    SetClientStatus(0, 0, "", "");
}

void FailClientHandshake(const std::string& message) {
    CloseClientListener();
    auto t = g_clientTunnel;
    g_clientTunnel.reset();
    if (t) CloseTunnel(t, true, message, false);
    if (g_clientHostId && !g_clientSocketName.empty()) {
        ScheduleCloseConnection(g_clientHostId, g_clientSocketName, 0.3);
    }
    g_clientPhase = ClientPhase::Failed;
    SetClientStatus(4, 0, message, "");
    PushEvent("CONNECT_FAILED\t" + SanitizeLine(message));
    LogMsg("Client failed: %s", message.c_str());
}

// ---------------------------------------------------------------------------------------------
// EOS login
// ---------------------------------------------------------------------------------------------

void BeginConnectLogin();

void HandleLoginFailure(EOS_EResult result) {
    g_loginInFlight = false;
    std::string error = std::string("EOS login failed: ") + ResultToString(result);
    if (result == EOS_EResult::EOS_InvalidCredentials || result == EOS_EResult::EOS_AccessDenied ||
        result == EOS_EResult::EOS_InvalidUser) {
        error += " (check that the app is in a Live sandbox and allows Device ID login)";
    }
    SetLoginStatus(4, error);
    SetRetrySeconds(static_cast<int>(g_retryDelay));
    g_nextLoginRetry = NowSec() + g_retryDelay;
    g_retryDelay = std::min(30.0, g_retryDelay * 2.0);
    LogMsg("Login failure: %s", error.c_str());
}

void FinishLogin(EOS_ProductUserId id);

void EOS_CALL OnCreateUser(const EOS_Connect_CreateUserCallbackInfo* data) {
    if (data->ResultCode == EOS_EResult::EOS_Success && data->LocalUserId) {
        FinishLogin(data->LocalUserId);
    } else {
        HandleLoginFailure(data->ResultCode);
    }
}

void RegisterP2PNotifications();

void FinishLogin(EOS_ProductUserId id) {
    g_loginInFlight = false;
    g_self = id;
    g_selfPuid = PuidToString(g_self);
    SetSelfPuid(g_selfPuid);
    SetLoginStatus(3, "");
    g_retryDelay = 5.0;
    g_nextLoginRetry = 0;
    LogMsg("EOS Connect login succeeded: %s", g_selfPuid.c_str());
    if (!g_notificationsRegistered) {
        EOS_P2P_SetRelayControlOptions relayOptions{};
        relayOptions.ApiVersion = EOS_P2P_SETRELAYCONTROL_API_LATEST;
        relayOptions.RelayControl = EOS_ERelayControl::EOS_RC_AllowRelays;
        EOS_EResult relayResult = pEOS_P2P_SetRelayControl(g_p2p, &relayOptions);
        LogMsg("SetRelayControl(AllowRelays) result=%s", ResultToString(relayResult).c_str());
        RegisterP2PNotifications();
        g_notificationsRegistered = true;
    }
}

void EOS_CALL OnConnectLogin(const EOS_Connect_LoginCallbackInfo* data) {
    if (data->ResultCode == EOS_EResult::EOS_Success && data->LocalUserId) {
        FinishLogin(data->LocalUserId);
    } else if (data->ResultCode == EOS_EResult::EOS_InvalidUser && data->ContinuanceToken) {
        EOS_Connect_CreateUserOptions o{};
        o.ApiVersion = EOS_CONNECT_CREATEUSER_API_LATEST;
        o.ContinuanceToken = data->ContinuanceToken;
        pEOS_Connect_CreateUser(g_connect, &o, nullptr, OnCreateUser);
    } else {
        HandleLoginFailure(data->ResultCode);
    }
}

void BeginConnectLogin() {
    if (g_loginInFlight || !g_connect) return;
    g_loginInFlight = true;
    EOS_Connect_Credentials credentials{};
    credentials.ApiVersion = EOS_CONNECT_CREDENTIALS_API_LATEST;
    credentials.Token = nullptr;
    credentials.Type = EOS_EExternalCredentialType::EOS_ECT_DEVICEID_ACCESS_TOKEN;

    EOS_Connect_UserLoginInfo loginInfo{};
    loginInfo.ApiVersion = EOS_CONNECT_USERLOGININFO_API_LATEST;
    loginInfo.DisplayName = g_displayName.c_str();
    loginInfo.NsaIdToken = nullptr;

    EOS_Connect_LoginOptions o{};
    o.ApiVersion = EOS_CONNECT_LOGIN_API_LATEST;
    o.Credentials = &credentials;
    o.UserLoginInfo = &loginInfo;
    pEOS_Connect_Login(g_connect, &o, nullptr, OnConnectLogin);
}

void EOS_CALL OnCreateDeviceId(const EOS_Connect_CreateDeviceIdCallbackInfo* data) {
    if (data->ResultCode == EOS_EResult::EOS_Success ||
        data->ResultCode == EOS_EResult::EOS_DuplicateNotAllowed) {
        g_deviceReady = true;
        g_loginInFlight = false;
        BeginConnectLogin();
    } else {
        HandleLoginFailure(data->ResultCode);
    }
}

void StartDeviceLogin() {
    if (g_loginInFlight || !g_connect) return;
    g_loginInFlight = true;
    EOS_Connect_CreateDeviceIdOptions o{};
    o.ApiVersion = EOS_CONNECT_CREATEDEVICEID_API_LATEST;
    o.DeviceModel = "PC Windows";
    pEOS_Connect_CreateDeviceId(g_connect, &o, nullptr, OnCreateDeviceId);
}

void EOS_CALL OnAuthExpiration(const EOS_Connect_AuthExpirationCallbackInfo*) {
    LogMsg("EOS Connect auth expiring; refreshing");
    if (g_loginInFlight) return;
    SetLoginStatus(2, "");
    BeginConnectLogin();
}

void EOS_CALL OnEosLog(const EOS_LogMessage* message) {
    if (!message) return;
    LogMsg("[eos:%s] %s", message->Category ? message->Category : "?", message->Message ? message->Message : "");
}

// ---------------------------------------------------------------------------------------------
// P2P notifications
// ---------------------------------------------------------------------------------------------

void EOS_CALL OnIncomingConnectionRequest(const EOS_P2P_OnIncomingConnectionRequestInfo* data) {
    if (!data || !data->SocketId || !data->RemoteUserId) return;
    std::string socketName(data->SocketId->SocketName, strnlen(data->SocketId->SocketName, EOS_P2P_SOCKETID_SOCKETNAME_SIZE));
    std::string peer = PuidToString(data->RemoteUserId);
    bool accept = false;
    if (g_hostActive && socketName == g_hostSocketName) {
        accept = true;
    } else if (g_clientPhase != ClientPhase::Idle && socketName == g_clientSocketName &&
               !g_clientHostPuid.empty() && ToLowerAscii(peer) == g_clientHostPuid) {
        accept = true;
    }
    if (accept) {
        EOS_P2P_AcceptConnectionOptions o{};
        o.ApiVersion = EOS_P2P_ACCEPTCONNECTION_API_LATEST;
        o.LocalUserId = g_self;
        o.RemoteUserId = data->RemoteUserId;
        o.SocketId = (g_hostActive && socketName == g_hostSocketName) ? &g_hostSocket : &g_clientSocket;
        EOS_EResult result = pEOS_P2P_AcceptConnection(g_p2p, &o);
        LogMsg("P2P incoming request accepted: peer=%s socket=%s result=%s", peer.substr(0, 8).c_str(),
               socketName.c_str(), ResultToString(result).c_str());
    } else {
        LogMsg("P2P incoming request ignored: peer=%s socket=%s (hostActive=%d clientActive=%d)", peer.substr(0, 8).c_str(),
               socketName.c_str(), g_hostActive ? 1 : 0, g_clientPhase != ClientPhase::Idle ? 1 : 0);
    }
}

void EOS_CALL OnPeerConnectionEstablished(const EOS_P2P_OnPeerConnectionEstablishedInfo* data) {
    if (!data || !data->SocketId || !data->RemoteUserId) return;
    std::string peer = PuidToString(data->RemoteUserId);
    std::string route = data->NetworkType == EOS_ENetworkConnectionType::EOS_NCT_DirectConnection ? "Direct"
                        : data->NetworkType == EOS_ENetworkConnectionType::EOS_NCT_RelayedConnection ? "Relayed"
                        : "Unknown";
    LogMsg("P2P established: peer=%s route=%s %s", peer.substr(0, 8).c_str(), route.c_str(),
           data->ConnectionType == EOS_EConnectionEstablishedType::EOS_CET_Reconnection ? "(reconnected)" : "(new)");
    if (g_clientPhase != ClientPhase::Idle && ToLowerAscii(peer) == g_clientHostPuid) {
        SetClientRoute(route);
    }
}

void EOS_CALL OnPeerConnectionInterrupted(const EOS_P2P_OnPeerConnectionInterruptedInfo* data) {
    if (!data || !data->RemoteUserId) return;
    std::string peer = PuidToString(data->RemoteUserId);
    LogMsg("P2P interrupted: peer=%s (waiting for EOS reconnect)", peer.substr(0, 8).c_str());
    if (g_clientPhase != ClientPhase::Idle && ToLowerAscii(peer) == g_clientHostPuid) {
        SetClientRoute("Connection interrupted, reconnecting...");
    }
}

std::string ClosedReasonToString(EOS_EConnectionClosedReason reason) {
    switch (reason) {
        case EOS_EConnectionClosedReason::EOS_CCR_ClosedByPeer:
            return "Host closed the connection";
        case EOS_EConnectionClosedReason::EOS_CCR_ClosedByLocalUser:
            return "Connection closed";
        case EOS_EConnectionClosedReason::EOS_CCR_TimedOut:
            return "Connection timed out";
        case EOS_EConnectionClosedReason::EOS_CCR_TooManyConnections:
            return "Too many connections";
        case EOS_EConnectionClosedReason::EOS_CCR_InvalidMessage:
        case EOS_EConnectionClosedReason::EOS_CCR_InvalidData:
            return "Connection error";
        default:
            return "Connection to host was lost";
    }
}

void EOS_CALL OnPeerConnectionClosed(const EOS_P2P_OnRemoteConnectionClosedInfo* data) {
    if (!data || !data->RemoteUserId) return;
    std::string peer = PuidToString(data->RemoteUserId);
    std::string reason = ClosedReasonToString(data->Reason);
    LogMsg("P2P closed: peer=%s reason=%s (%d)", peer.substr(0, 8).c_str(), reason.c_str(), static_cast<int>(data->Reason));

    std::string socketName;
    if (data->SocketId) {
        socketName.assign(data->SocketId->SocketName, strnlen(data->SocketId->SocketName, EOS_P2P_SOCKETID_SOCKETNAME_SIZE));
    }

    if (g_hostActive && (socketName.empty() || socketName == g_hostSocketName)) {
        g_hostPending.erase(peer);
        auto it = g_hostTunnels.find(peer);
        if (it != g_hostTunnels.end()) {
            auto t = it->second;
            CloseTunnel(t, false, reason, false);
        }
    }

    if ((g_clientPhase == ClientPhase::Connecting || g_clientPhase == ClientPhase::Ready ||
         g_clientPhase == ClientPhase::Active) &&
        (socketName.empty() || socketName == g_clientSocketName) &&
        ToLowerAscii(peer) == g_clientHostPuid) {
        if (g_clientPhase == ClientPhase::Connecting) {
            FailClientHandshake(reason);
        } else {
            auto t = g_clientTunnel;
            g_clientTunnel.reset();
            if (t) {
                CloseTunnel(t, false, reason, false);
            }
            CloseClientListener();
            g_clientPhase = ClientPhase::Idle;
            SetClientStatus(5, 0, reason, "");
            PushEvent("CONNECT_CLOSED\t" + SanitizeLine(reason));
        }
    }
}

void RegisterP2PNotifications() {
    EOS_P2P_AddNotifyPeerConnectionRequestOptions requestOptions{};
    requestOptions.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONREQUEST_API_LATEST;
    requestOptions.LocalUserId = g_self;
    requestOptions.SocketId = nullptr;
    pEOS_P2P_AddNotifyPeerConnectionRequest(g_p2p, &requestOptions, nullptr, OnIncomingConnectionRequest);

    EOS_P2P_AddNotifyPeerConnectionEstablishedOptions establishedOptions{};
    establishedOptions.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONESTABLISHED_API_LATEST;
    establishedOptions.LocalUserId = g_self;
    establishedOptions.SocketId = nullptr;
    pEOS_P2P_AddNotifyPeerConnectionEstablished(g_p2p, &establishedOptions, nullptr, OnPeerConnectionEstablished);

    EOS_P2P_AddNotifyPeerConnectionInterruptedOptions interruptedOptions{};
    interruptedOptions.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONINTERRUPTED_API_LATEST;
    interruptedOptions.LocalUserId = g_self;
    interruptedOptions.SocketId = nullptr;
    pEOS_P2P_AddNotifyPeerConnectionInterrupted(g_p2p, &interruptedOptions, nullptr, OnPeerConnectionInterrupted);

    EOS_P2P_AddNotifyPeerConnectionClosedOptions closedOptions{};
    closedOptions.ApiVersion = EOS_P2P_ADDNOTIFYPEERCONNECTIONCLOSED_API_LATEST;
    closedOptions.LocalUserId = g_self;
    closedOptions.SocketId = nullptr;
    pEOS_P2P_AddNotifyPeerConnectionClosed(g_p2p, &closedOptions, nullptr, OnPeerConnectionClosed);

}

// ---------------------------------------------------------------------------------------------
// Protocol handling
// ---------------------------------------------------------------------------------------------

void DrainTunnelOut(const std::shared_ptr<Tunnel>& t) {
    if (EosOutQueueHigh()) return;
    for (int sent = 0; sent < 32; sent++) {
        std::vector<uint8_t> payload;
        {
            std::lock_guard<std::mutex> lock(t->mx);
            if (t->closing || t->forceClose || t->outQ.empty()) return;
            payload = t->outQ.front();
        }
        std::vector<uint8_t> frame(payload.size() + 1);
        frame[0] = kFrameData;
        std::memcpy(frame.data() + 1, payload.data(), payload.size());
        EOS_EResult result = SendReliable(t->hostSide, t->peerId, kChannelData, frame.data(),
                                          static_cast<uint32_t>(frame.size()));
        if (result == EOS_EResult::EOS_Success) {
            std::lock_guard<std::mutex> lock(t->mx);
            if (!t->outQ.empty()) {
                t->outBytes -= t->outQ.front().size();
                t->outQ.pop_front();
            }
            t->cv.notify_all();
        } else if (result == EOS_EResult::EOS_LimitExceeded) {
            return;
        } else {
            LogMsg("P2P send failed (%s); closing tunnel", ResultToString(result).c_str());
            std::lock_guard<std::mutex> lock(t->mx);
            t->forceClose = true;
            return;
        }
    }
}

void ProcessTunnel(const std::shared_ptr<Tunnel>& t) {
    double now = NowSec();
    {
        std::lock_guard<std::mutex> lock(t->mx);
        if (t->closing) return;
    }

    if (t->forceClose) {
        CloseTunnel(t, true, "connection error", !t->hostSide);
        return;
    }

    if (t->awaitingStart) {
        if (now - t->createdAt > 30.0) {
            CloseTunnel(t, true, "client did not start the data stream", false);
        }
        return;
    }

    DrainTunnelOut(t);

    bool finalize = false;
    size_t outBytes = 0;
    bool localReadClosed = false;
    bool closeSent = false;
    bool remoteClosed = false;
    bool sendShutdown = false;
    size_t inBytes = 0;
    {
        std::lock_guard<std::mutex> lock(t->mx);
        if (!t->closing && t->localReadClosed && !t->closeFrameSent && t->outBytes == 0) {
            uint8_t frame = kFrameClose;
            SendReliable(t->hostSide, t->peerId, kChannelData, &frame, 1);
            t->closeFrameSent = true;
        }
        outBytes = t->outBytes;
        localReadClosed = t->localReadClosed;
        closeSent = t->closeFrameSent;
        remoteClosed = t->remoteCloseReceived;
        sendShutdown = t->localSendShutdown;
        inBytes = t->inBytes;
        if (localReadClosed && closeSent && remoteClosed && sendShutdown && inBytes == 0) {
            finalize = true;
        }
    }

    if (finalize) {
        CloseTunnel(t, false, "closed", !t->hostSide);
        return;
    }

    if (now - t->lastRecv > kTunnelIdleTimeout) {
        LogMsg("Tunnel timed out: peer=%s", t->peer.substr(0, 8).c_str());
        CloseTunnel(t, true, "Connection timed out", !t->hostSide);
        return;
    }
    if (now - t->lastPing > kPingInterval) {
        t->lastPing = now;
        uint8_t ping = kCtrlPing;
        SendUnreliable(t->hostSide, t->peerId, kChannelControl, &ping, 1);
    }
}

void ProcessAllTunnels() {
    std::vector<std::shared_ptr<Tunnel>> list;
    list.reserve(g_hostTunnels.size() + 1);
    for (auto& entry : g_hostTunnels) list.push_back(entry.second);
    if (g_clientTunnel) list.push_back(g_clientTunnel);
    for (auto& t : list) {
        ProcessTunnel(t);
    }
}

void HandleHostControl(EOS_ProductUserId peerId, const std::string& peer, const uint8_t* data, size_t len) {
    if (len == 0) return;
    uint8_t type = data[0];
    double now = NowSec();
    if (type == kCtrlHello) {
        if (!g_hostActive) return;
        if (len < 18 || data[1] != kProtoVersion) return;
        if (g_hostTunnels.find(peer) != g_hostTunnels.end()) {
            uint8_t deny[2] = {kCtrlDeny, kDenyBusy};
            SendControlLogged(true, peerId, deny, 2, "DENY(busy)");
            return;
        }
        auto existing = g_hostPending.find(peer);
        if (existing == g_hostPending.end() && g_hostPending.size() >= 64) return;
        HostPending& pending = g_hostPending[peer];
        pending.peer = peer;
        pending.peerId = peerId;
        if (existing != g_hostPending.end() &&
            std::memcmp(pending.clientNonce.data(), data + 2, 16) == 0) {
            // Duplicate HELLO after a lost CHALLENGE: resend the same challenge.
        } else {
            std::memcpy(pending.clientNonce.data(), data + 2, 16);
            if (!RandomBytes(pending.hostNonce.data(), 16)) {
                g_hostPending.erase(peer);
                return;
            }
            pending.createdAt = now;
        }
        uint8_t challenge[34];
        challenge[0] = kCtrlChallenge;
        challenge[1] = kProtoVersion;
        std::memcpy(challenge + 2, pending.clientNonce.data(), 16);
        std::memcpy(challenge + 18, pending.hostNonce.data(), 16);
        SendControlLogged(true, peerId, challenge, sizeof(challenge), "CHALLENGE");
        LogMsg("Host got HELLO from %s; sent challenge", peer.substr(0, 8).c_str());
        return;
    }
    if (type == kCtrlAuth) {
        if (!g_hostActive || len < 33) return;
        auto it = g_hostPending.find(peer);
        if (it == g_hostPending.end()) {
            uint8_t deny[2] = {kCtrlDeny, kDenyAuth};
            SendControlLogged(true, peerId, deny, 2, "DENY(auth)");
            return;
        }
        HostPending pending = it->second;
        g_hostPending.erase(it);

        auto failIt = g_authFailures.find(peer);
        if (failIt != g_authFailures.end() && failIt->second.first >= 5 && now - failIt->second.second < 30.0) {
            uint8_t deny[2] = {kCtrlDeny, kDenyRateLimited};
            SendControlLogged(true, peerId, deny, 2, "DENY(rate)");
            return;
        }

        std::string selfLower = ToLowerAscii(g_selfPuid);
        std::string peerLower = ToLowerAscii(peer);
        auto expected = ComputeAuthMac(g_hostToken.data(), selfLower, peerLower,
                                       pending.clientNonce.data(), pending.hostNonce.data());
        if (!eoslan::constantTimeEqual(expected.data(), data + 1, 32)) {
            auto& entry = g_authFailures[peer];
            if (entry.first == 0 || now - entry.second > 60.0) entry.first = 0;
            entry.first++;
            entry.second = now;
            LogMsg("Host rejected AUTH from %s (bad token)", peer.substr(0, 8).c_str());
            uint8_t deny[2] = {kCtrlDeny, kDenyAuth};
            SendControlLogged(true, peerId, deny, 2, "DENY(auth-bad)");
            ScheduleCloseConnection(peerId, g_hostSocketName, 0.3);
            return;
        }

        if (g_hostTunnels.find(peer) != g_hostTunnels.end() || g_hostTunnels.size() >= kMaxHostPeers) {
            uint8_t deny[2] = {kCtrlDeny, kDenyBusy};
            SendControlLogged(true, peerId, deny, 2, "DENY(full)");
            return;
        }

        SOCKET local = ConnectLoopback(g_hostPort, 3000);
        if (local == INVALID_SOCKET) {
            LogMsg("Host could not connect to local Minecraft server on port %d", g_hostPort);
            uint8_t deny[2] = {kCtrlDeny, kDenyServerUnavailable};
            SendControlLogged(true, peerId, deny, 2, "DENY(server)");
            ScheduleCloseConnection(peerId, g_hostSocketName, 0.3);
            return;
        }

        auto tunnel = std::make_shared<Tunnel>();
        tunnel->peer = peer;
        tunnel->peerId = peerId;
        tunnel->hostSide = true;
        tunnel->awaitingStart = true;
        tunnel->sock = local;
        tunnel->createdAt = now;
        tunnel->lastRecv = now;
        tunnel->lastPing = now;
        g_hostTunnels[peer] = tunnel;
        UpdateHostPeerStatus();

        uint8_t ok[2] = {kCtrlOk, kProtoVersion};
        SendControlLogged(true, peerId, ok, 2, "OK");
        LogMsg("Host authenticated %s; tunnel ready", peer.substr(0, 8).c_str());
        return;
    }
    if (type == kCtrlPing) {
        uint8_t pong = kCtrlPong;
        SendUnreliable(true, peerId, kChannelControl, &pong, 1);
        auto tunnelIt = g_hostTunnels.find(peer);
        if (tunnelIt != g_hostTunnels.end()) tunnelIt->second->lastRecv = now;
        return;
    }
    if (type == kCtrlPong) {
        auto tunnelIt = g_hostTunnels.find(peer);
        if (tunnelIt != g_hostTunnels.end()) tunnelIt->second->lastRecv = now;
        return;
    }
}

void HandleClientControl(EOS_ProductUserId peerId, const std::string& peer, const uint8_t* data, size_t len) {
    if (len == 0 || ToLowerAscii(peer) != g_clientHostPuid) return;
    uint8_t type = data[0];
    double now = NowSec();
    if (type == kCtrlChallenge) {
        if (g_clientPhase != ClientPhase::Connecting || len < 34 || data[1] != kProtoVersion) return;
        if (std::memcmp(g_clientNonce.data(), data + 2, 16) != 0) return;
        g_clientGotChallenge = true;
        std::memcpy(g_clientHostNonce.data(), data + 18, 16);
        LogMsg("Client got CHALLENGE from host");

        auto mac = ComputeAuthMac(g_clientToken.data(), g_clientHostPuid, ToLowerAscii(g_selfPuid),
                                  g_clientNonce.data(), g_clientHostNonce.data());
        uint8_t auth[33];
        auth[0] = kCtrlAuth;
        std::memcpy(auth + 1, mac.data(), 32);
        SendControlLogged(false, peerId, auth, sizeof(auth), "AUTH");
        g_clientLastAuth = now;
        return;
    }
    if (type == kCtrlOk) {
        if (g_clientPhase != ClientPhase::Connecting || !g_clientGotChallenge) return;
        LogMsg("Client got OK from host");
        CloseClientListener();
        int port = 0;
        SOCKET listener = CreateClientListener(&port);
        if (listener == INVALID_SOCKET) {
            FailClientHandshake("Could not open a local network listener");
            return;
        }
        g_clientListenSock = listener;
        g_clientListenPort = port;
        g_clientPhase = ClientPhase::Ready;
        g_clientReadyAt = now;
        SetClientStatus(2, port, "", "");
        PushEvent("CONNECT_READY\t" + std::to_string(port));
        LogMsg("Client authenticated; listening on 127.0.0.1:%d", port);
        return;
    }
    if (type == kCtrlDeny) {
        if (g_clientPhase == ClientPhase::Connecting) {
            uint8_t reason = len >= 2 ? data[1] : 0;
            std::string message;
            switch (reason) {
                case kDenyAuth: message = "The host rejected the join code"; break;
                case kDenyNotHosting: message = "The host is no longer hosting"; break;
                case kDenyServerUnavailable: message = "The host's world is not available"; break;
                case kDenyBusy: message = "The host is full or busy"; break;
                case kDenyRateLimited: message = "Too many attempts; try again later"; break;
                default: message = "The host rejected the connection"; break;
            }
            FailClientHandshake(message);
        }
        return;
    }
    if (type == kCtrlPing) {
        uint8_t pong = kCtrlPong;
        SendUnreliable(false, peerId, kChannelControl, &pong, 1);
        if (g_clientTunnel) g_clientTunnel->lastRecv = now;
        return;
    }
    if (type == kCtrlPong) {
        if (g_clientTunnel) g_clientTunnel->lastRecv = now;
        return;
    }
}

void DeliverData(const std::shared_ptr<Tunnel>& t, const uint8_t* payload, size_t len) {
    std::lock_guard<std::mutex> lock(t->mx);
    if (t->closing) return;
    if (t->inBytes + len > kInQueueMax) {
        t->forceClose = true;
        return;
    }
    t->inQ.emplace_back(payload, payload + len);
    t->inBytes += len;
    t->cv.notify_all();
}

void MarkRemoteClose(const std::shared_ptr<Tunnel>& t) {
    std::lock_guard<std::mutex> lock(t->mx);
    t->remoteCloseReceived = true;
    t->cv.notify_all();
}

void HandleDataPacket(bool fromHostSide, EOS_ProductUserId peerId, const std::string& peer,
                      const uint8_t* data, size_t len) {
    if (len == 0) return;
    if (fromHostSide) {
        // Packet arrived on the host socket => sent by a client.
        auto it = g_hostTunnels.find(peer);
        if (it == g_hostTunnels.end()) return;
        auto tunnel = it->second;
        if (tunnel->awaitingStart) {
            if (len >= 2 && data[0] == kFrameStart && data[1] == kProtoVersion) {
                tunnel->awaitingStart = false;
                tunnel->lastRecv = NowSec();
                StartTunnelThreads(tunnel);
                tunnel->notifiedJoined = true;
                UpdateHostPeerStatus();
                PushEvent("HOST_PEER_JOINED\t" + peer);
                LogMsg("Client %s started data stream", peer.substr(0, 8).c_str());
            }
            return;
        }
        if (data[0] == kFrameData) {
            tunnel->lastRecv = NowSec();
            DeliverData(tunnel, data + 1, len - 1);
        } else if (data[0] == kFrameClose) {
            tunnel->lastRecv = NowSec();
            MarkRemoteClose(tunnel);
        }
    } else {
        auto tunnel = g_clientTunnel;
        if (!tunnel) return;
        if (data[0] == kFrameData) {
            tunnel->lastRecv = NowSec();
            DeliverData(tunnel, data + 1, len - 1);
        } else if (data[0] == kFrameClose) {
            tunnel->lastRecv = NowSec();
            MarkRemoteClose(tunnel);
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Pump loop: commands, packets, timeouts
// ---------------------------------------------------------------------------------------------

bool SocketMatches(const std::string& name) {
    if (g_hostActive && name == g_hostSocketName) return true;
    if (g_clientPhase != ClientPhase::Idle && name == g_clientSocketName) return true;
    return false;
}

void OnTestTransportClosed() {
    if (g_testSock != INVALID_SOCKET) {
        closesocket(g_testSock);
        g_testSock = INVALID_SOCKET;
    }
    g_testRecvBuf.clear();
    LogMsg("Test transport closed");
    if (g_testHostMode) {
        const std::string& peer = g_testPeerPuid;
        g_hostPending.erase(peer);
        auto it = g_hostTunnels.find(peer);
        if (it != g_hostTunnels.end()) {
            auto t = it->second;
            CloseTunnel(t, false, "test connection closed", false);
        }
    } else {
        if (g_clientPhase == ClientPhase::Connecting) {
            FailClientHandshake("Connection closed");
        } else if (g_clientPhase == ClientPhase::Ready) {
            CloseClientListener();
            g_clientPhase = ClientPhase::Idle;
            SetClientStatus(5, 0, "Connection closed", "");
            PushEvent("CONNECT_CLOSED\tConnection closed");
        } else if (g_clientTunnel) {
            auto t = g_clientTunnel;
            g_clientTunnel.reset();
            CloseTunnel(t, false, "Connection closed", false);
            CloseClientListener();
            g_clientPhase = ClientPhase::Idle;
            SetClientStatus(5, 0, "Connection closed", "");
            PushEvent("CONNECT_CLOSED\tConnection closed");
        }
    }
}

void ProcessTestPackets() {
    if (g_testHostMode) {
        if (g_testSock == INVALID_SOCKET && g_testListenSock != INVALID_SOCKET) {
            SOCKET accepted = accept(g_testListenSock, nullptr, nullptr);
            if (accepted != INVALID_SOCKET) {
                ConfigureSocket(accepted);
                g_testSock = accepted;
                g_testRecvBuf.clear();
                LogMsg("Test transport accepted client");
            }
        }
    }
    if (g_testSock == INVALID_SOCKET) return;

    uint8_t chunk[8192];
    for (;;) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(g_testSock, &readSet);
        timeval tv{};
        int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready <= 0 || !FD_ISSET(g_testSock, &readSet)) break;
        int n = recv(g_testSock, reinterpret_cast<char*>(chunk), sizeof(chunk), 0);
        if (n <= 0) {
            OnTestTransportClosed();
            return;
        }
        g_testRecvBuf.insert(g_testRecvBuf.end(), chunk, chunk + n);
    }

    std::vector<std::vector<uint8_t>> frames;
    size_t offset = 0;
    while (g_testRecvBuf.size() - offset >= 5) {
        uint32_t len = (static_cast<uint32_t>(g_testRecvBuf[offset]) << 24) |
                       (static_cast<uint32_t>(g_testRecvBuf[offset + 1]) << 16) |
                       (static_cast<uint32_t>(g_testRecvBuf[offset + 2]) << 8) |
                       static_cast<uint32_t>(g_testRecvBuf[offset + 3]);
        if (len > EOS_P2P_MAX_PACKET_SIZE + 16) {
            LogMsg("Test transport frame too large; closing");
            OnTestTransportClosed();
            return;
        }
        if (g_testRecvBuf.size() - offset < 5 + len) break;
        std::vector<uint8_t> frame;
        frame.push_back(g_testRecvBuf[offset + 4]);
        frame.insert(frame.end(), g_testRecvBuf.begin() + offset + 5, g_testRecvBuf.begin() + offset + 5 + len);
        frames.push_back(std::move(frame));
        offset += 5 + len;
    }
    if (offset > 0) {
        g_testRecvBuf.erase(g_testRecvBuf.begin(), g_testRecvBuf.begin() + offset);
    }

    for (auto& frame : frames) {
        if (frame.empty()) continue;
        uint8_t channel = frame[0];
        const uint8_t* payload = frame.data() + 1;
        size_t len = frame.size() - 1;
        std::string peer = g_testHostMode ? g_testPeerPuid : g_clientHostPuid;
        if (peer.empty()) continue;
        if (g_testHostMode) {
            if (channel == kChannelControl) HandleHostControl(kTestPeerHandle, peer, payload, len);
            else if (channel == kChannelData) HandleDataPacket(true, kTestPeerHandle, peer, payload, len);
        } else {
            if (channel == kChannelControl) HandleClientControl(kTestPeerHandle, peer, payload, len);
            else if (channel == kChannelData) HandleDataPacket(false, kTestPeerHandle, peer, payload, len);
        }
    }
}

void ProcessReceivedPackets() {
    if (g_testTransport) {
        ProcessTestPackets();
        return;
    }
    if (!g_p2p || !g_self) return;
    uint8_t buffer[EOS_P2P_MAX_PACKET_SIZE + 16];
    for (int i = 0; i < 512; i++) {
        EOS_P2P_GetNextReceivedPacketSizeOptions sizeOptions{};
        sizeOptions.ApiVersion = EOS_P2P_GETNEXTRECEIVEDPACKETSIZE_API_LATEST;
        sizeOptions.LocalUserId = g_self;
        sizeOptions.RequestedChannel = nullptr;
        uint32_t size = 0;
        if (pEOS_P2P_GetNextReceivedPacketSize(g_p2p, &sizeOptions, &size) != EOS_EResult::EOS_Success) {
            break;
        }
        EOS_ProductUserId peerId = nullptr;
        EOS_P2P_SocketId socket{};
        uint8_t channel = 0;
        uint32_t written = 0;
        EOS_P2P_ReceivePacketOptions receiveOptions{};
        receiveOptions.ApiVersion = EOS_P2P_RECEIVEPACKET_API_LATEST;
        receiveOptions.LocalUserId = g_self;
        receiveOptions.MaxDataSizeBytes = sizeof(buffer);
        receiveOptions.RequestedChannel = nullptr;
        EOS_EResult result = pEOS_P2P_ReceivePacket(g_p2p, &receiveOptions, &peerId, &socket, &channel,
                                                    buffer, &written);
        if (result != EOS_EResult::EOS_Success) {
            break;
        }
        if (!peerId || written == 0) continue;
        std::string peer = PuidToString(peerId);
        if (peer.empty()) continue;
        std::string socketName(socket.SocketName, strnlen(socket.SocketName, EOS_P2P_SOCKETID_SOCKETNAME_SIZE));
        bool hostSocket = g_hostActive && socketName == g_hostSocketName;
        bool clientSocket = g_clientPhase != ClientPhase::Idle && socketName == g_clientSocketName;
        if (!hostSocket && !clientSocket) continue;

        EOS_ProductUserId persistentPeer = pEOS_ProductUserId_FromString(peer.c_str());
        if (!persistentPeer) continue;

        if (channel == kChannelControl) {
            if (hostSocket) {
                HandleHostControl(persistentPeer, peer, buffer, written);
            } else if (clientSocket) {
                HandleClientControl(persistentPeer, peer, buffer, written);
            }
        } else if (channel == kChannelData) {
            if (hostSocket) {
                HandleDataPacket(true, persistentPeer, peer, buffer, written);
            } else if (clientSocket) {
                HandleDataPacket(false, persistentPeer, peer, buffer, written);
            }
        }
    }
}

void ForceClientTunnelClose(const std::string& reason);

void ProcessClientListener() {
    if (g_clientPhase != ClientPhase::Ready || g_clientListenSock == INVALID_SOCKET) return;
    SOCKET accepted = accept(g_clientListenSock, nullptr, nullptr);
    if (accepted == INVALID_SOCKET) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            FailClientHandshake("Local listener failed");
        }
        return;
    }
    CloseClientListener();
    u_long nonBlocking = 0;
    ioctlsocket(accepted, FIONBIO, &nonBlocking);
    ConfigureSocket(accepted);

    auto tunnel = std::make_shared<Tunnel>();
    tunnel->peer = g_clientHostPuid;
    tunnel->peerId = g_clientHostId;
    tunnel->hostSide = false;
    tunnel->sock = accepted;
    tunnel->createdAt = NowSec();
    tunnel->lastRecv = NowSec();
    tunnel->lastPing = NowSec();
    g_clientTunnel = tunnel;
    g_clientPhase = ClientPhase::Active;
    SetClientStatus(3, 0, "", g_statusRoute);

    uint8_t start[2] = {kFrameStart, kProtoVersion};
    EOS_EResult result = SendReliable(false, g_clientHostId, kChannelData, start, sizeof(start));
    if (result != EOS_EResult::EOS_Success) {
        LogMsg("Client failed to send START frame: %s", ResultToString(result).c_str());
        ForceClientTunnelClose("Connection closed");
        return;
    }
    StartTunnelThreads(tunnel);
    LogMsg("Client local Minecraft connected; tunnel active");
}

void ForceClientTunnelClose(const std::string& reason) {
    auto t = g_clientTunnel;
    g_clientTunnel.reset();
    if (t) CloseTunnel(t, true, reason, false);
    if (g_clientHostId && !g_clientSocketName.empty()) {
        ScheduleCloseConnection(g_clientHostId, g_clientSocketName, 0.3);
    }
    g_clientPhase = ClientPhase::Idle;
    SetClientStatus(5, 0, reason, "");
    PushEvent("CONNECT_CLOSED\t" + SanitizeLine(reason));
}

void ProcessClientTimers() {
    double now = NowSec();
    if (g_clientPhase == ClientPhase::Connecting) {
        if (now - g_clientStartTime > kHandshakeTimeout) {
            FailClientHandshake("Could not reach host. Check the code and that the host is still hosting.");
            return;
        }
        if (!g_clientGotChallenge && now - g_clientLastHello > 2.0) {
            g_clientLastHello = now;
            uint8_t hello[18];
            hello[0] = kCtrlHello;
            hello[1] = kProtoVersion;
            std::memcpy(hello + 2, g_clientNonce.data(), 16);
            SendControlLogged(false, g_clientHostId, hello, sizeof(hello), "HELLO-retry");
        } else if (g_clientGotChallenge && now - g_clientLastAuth > 1.5) {
            g_clientLastAuth = now;
            auto mac = ComputeAuthMac(g_clientToken.data(), g_clientHostPuid, ToLowerAscii(g_selfPuid),
                                      g_clientNonce.data(), g_clientHostNonce.data());
            uint8_t auth[33];
            auth[0] = kCtrlAuth;
            std::memcpy(auth + 1, mac.data(), 32);
            SendControlLogged(false, g_clientHostId, auth, sizeof(auth), "AUTH-retry");
        }
    } else if (g_clientPhase == ClientPhase::Ready) {
        if (now - g_clientReadyAt > kReadyTimeout) {
            FailClientHandshake("Minecraft did not connect to the local tunnel");
        }
    }
}

void ProcessHostPendingTimeouts() {
    double now = NowSec();
    for (auto it = g_hostPending.begin(); it != g_hostPending.end();) {
        if (now - it->second.createdAt > kHostPendingTimeout) {
            it = g_hostPending.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = g_authFailures.begin(); it != g_authFailures.end();) {
        if (now - it->second.second > 120.0) {
            it = g_authFailures.erase(it);
        } else {
            ++it;
        }
    }
}

void ProcessCommand(const Command& cmd) {
    switch (cmd.type) {
        case Command::Type::StartHost: {
            if (g_clientPhase != ClientPhase::Idle) {
                LogMsg("Ignoring StartHost while a client session is active");
                return;
            }
            if (g_hostActive) {
                ForceCloseHostTunnels("Host restarted");
                g_hostPending.clear();
            }
            g_hostToken = cmd.token;
            g_hostSocketName = DeriveSocketName(g_hostToken.data());
            g_hostSocket = MakeSocketId(g_hostSocketName);
            g_hostPort = cmd.port;
            g_hostActive = true;
            g_hostPending.clear();
            UpdateHostPeerStatus();
            if (g_testTransport && g_testHostMode) {
                CloseTestTransport();
                SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                sockaddr_in addr{};
                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                addr.sin_port = htons(static_cast<u_short>(g_testListenPort));
                if (listener != INVALID_SOCKET &&
                    (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
                     listen(listener, 2) != 0)) {
                    closesocket(listener);
                    listener = INVALID_SOCKET;
                }
                if (listener != INVALID_SOCKET) {
                    u_long nonBlocking = 1;
                    ioctlsocket(listener, FIONBIO, &nonBlocking);
                    g_testListenSock = listener;
                    LogMsg("Test transport listening on 127.0.0.1:%d", g_testListenPort);
                } else {
                    LogMsg("Test transport could not listen on port %d", g_testListenPort);
                }
            }
            LogMsg("Hosting session started on local port %d (socket %s)", g_hostPort, g_hostSocketName.c_str());
            break;
        }
        case Command::Type::StopHost: {
            if (!g_hostActive) return;
            LogMsg("Stopping hosting session");
            ForceCloseHostTunnels("Host stopped hosting");
            g_hostPending.clear();
            g_hostActive = false;
            g_hostSocketName.clear();
            g_hostToken.fill(0);
            if (g_testTransport && g_testHostMode) {
                CloseTestTransport();
            }
            UpdateHostPeerStatus();
            break;
        }
        case Command::Type::Connect: {
            if (g_hostActive) {
                LogMsg("Ignoring Connect while hosting");
                return;
            }
            ResetClientSession(true);
            EOS_ProductUserId hostId = nullptr;
            if (g_testTransport) {
                hostId = kTestPeerHandle;
                g_clientHostPuid = ToLowerAscii(cmd.puid);
                g_testSock = ConnectLoopback(g_testConnectPort, 3000);
                if (g_testSock == INVALID_SOCKET) {
                    FailClientHandshake("Test transport: could not connect to host");
                    return;
                }
                g_testRecvBuf.clear();
            } else {
                // EOS signaling topics are case-sensitive: always use the canonical lowercase PUID.
                std::string canonicalPuid = ToLowerAscii(cmd.puid);
                hostId = pEOS_ProductUserId_FromString(canonicalPuid.c_str());
                if (!hostId) {
                    FailClientHandshake("Invalid host ID in join code");
                    return;
                }
                g_clientHostPuid = ToLowerAscii(PuidToString(hostId));
            }
            g_clientHostId = hostId;
            g_clientToken = cmd.token;
            g_clientSocketName = DeriveSocketName(g_clientToken.data());
            g_clientSocket = MakeSocketId(g_clientSocketName);
            if (!RandomBytes(g_clientNonce.data(), 16)) {
                FailClientHandshake("Could not generate a secure nonce");
                return;
            }
            g_clientHostNonce.fill(0);
            g_clientGotChallenge = false;
            g_clientPhase = ClientPhase::Connecting;
            g_clientStartTime = NowSec();
            g_clientLastHello = g_clientStartTime;
            g_clientLastAuth = 0;
            SetClientStatus(1, 0, "", "");

            uint8_t hello[18];
            hello[0] = kCtrlHello;
            hello[1] = kProtoVersion;
            std::memcpy(hello + 2, g_clientNonce.data(), 16);
            EOS_EResult result = SendControlLogged(false, g_clientHostId, hello, sizeof(hello), "HELLO");
            LogMsg("Connecting to host %s (socket %s) send=%s", g_clientHostPuid.substr(0, 8).c_str(),
                   g_clientSocketName.c_str(), ResultToString(result).c_str());
            break;
        }
        case Command::Type::CancelConnect: {
            ResetClientSession(true);
            LogMsg("Client session cancelled");
            break;
        }
    }
}

void ProcessCommands() {
    for (;;) {
        Command cmd;
        {
            std::lock_guard<std::mutex> lock(g_cmdMx);
            if (g_commands.empty()) return;
            cmd = g_commands.front();
        }
        bool needsOnline = cmd.type == Command::Type::StartHost || cmd.type == Command::Type::Connect;
        bool online = g_self != nullptr && g_statusLoginState == 3;
        if (needsOnline && !online) {
            // Keep the command queued until login finishes (or fail if login is retrying).
            if (g_statusLoginState == 4) {
                std::lock_guard<std::mutex> lock(g_cmdMx);
                g_commands.pop_front();
                if (cmd.type == Command::Type::Connect) {
                    FailClientHandshake(g_statusLoginError.empty() ? "EOS login failed" : g_statusLoginError);
                } else {
                    LogMsg("StartHost dropped: EOS login failed");
                }
            }
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_cmdMx);
            g_commands.pop_front();
        }
        ProcessCommand(cmd);
    }
}

void UpdateRetryCountdown() {
    if (g_statusLoginState != 4) return;
    double remaining = g_nextLoginRetry - NowSec();
    int secs = remaining > 0 ? static_cast<int>(remaining + 0.999) : 0;
    SetRetrySeconds(secs);
}

void PumpInitializeEos() {
    std::string testMode = ToLowerAscii(GetEnvUtf8("EOSLAN_TEST_TRANSPORT"));
    if (testMode == "host" || testMode == "client") {
        g_testTransport = true;
        g_testHostMode = (testMode == "host");
        g_testSelfPuid = ToLowerAscii(GetEnvUtf8("EOSLAN_TEST_SELF_PUID"));
        if (g_testSelfPuid.size() != 32) g_testSelfPuid = g_testHostMode ? "11111111111111111111111111111111" : "22222222222222222222222222222222";
        g_testPeerPuid = ToLowerAscii(GetEnvUtf8("EOSLAN_TEST_PEER_PUID"));
        if (g_testPeerPuid.size() != 32) g_testPeerPuid = "22222222222222222222222222222222";
        g_testListenPort = atoi(GetEnvUtf8("EOSLAN_TEST_LISTEN").c_str());
        g_testConnectPort = atoi(GetEnvUtf8("EOSLAN_TEST_CONNECT").c_str());
        g_self = reinterpret_cast<EOS_ProductUserId>(static_cast<uintptr_t>(0x2));
        g_selfPuid = g_testSelfPuid;
        SetSelfPuid(g_selfPuid);
        SetLoginStatus(3, "");
        LogMsg("TEST TRANSPORT enabled mode=%s self=%s listen=%d connect=%d", testMode.c_str(),
               g_selfPuid.c_str(), g_testListenPort, g_testConnectPort);
        return;
    }

    SetLoginStatus(1, "");
    EOS_InitializeOptions initOptions{};
    initOptions.ApiVersion = EOS_INITIALIZE_API_LATEST;
    initOptions.ProductName = g_productName.c_str();
    initOptions.ProductVersion = g_productVersion.c_str();
    EOS_EResult result = pEOS_Initialize(&initOptions);
    if (result != EOS_EResult::EOS_Success && result != EOS_EResult::EOS_AlreadyConfigured) {
        SetLoginStatus(4, std::string("EOS_Initialize failed: ") + ResultToString(result));
        LogMsg("EOS_Initialize failed: %s", ResultToString(result).c_str());
        return;
    }
    g_eosInitialized = true;
    pEOS_Logging_SetCallback(OnEosLog);
    pEOS_Logging_SetLogLevel(EOS_ELogCategory::EOS_LC_ALL_CATEGORIES, EOS_ELogLevel::EOS_LOG_Warning);

    EOS_Platform_Options options{};
    options.ApiVersion = EOS_PLATFORM_OPTIONS_API_LATEST;
    options.ProductId = g_productId.c_str();
    options.SandboxId = g_sandboxId.c_str();
    options.DeploymentId = g_deploymentId.c_str();
    options.ClientCredentials.ClientId = g_clientId.c_str();
    options.ClientCredentials.ClientSecret = g_clientSecret.c_str();
    options.bIsServer = EOS_FALSE;
    options.Flags = EOS_PF_DISABLE_OVERLAY | EOS_PF_DISABLE_SOCIAL_OVERLAY;
    options.CacheDirectory = g_cacheDir.c_str();
    options.TickBudgetInMilliseconds = 0;
    options.RTCOptions = nullptr;

    g_platform = pEOS_Platform_Create(&options);
    if (!g_platform) {
        SetLoginStatus(4, "EOS_Platform_Create failed (check the EOS credentials)");
        LogMsg("EOS_Platform_Create failed");
        return;
    }
    g_connect = pEOS_Platform_GetConnectInterface(g_platform);
    g_p2p = pEOS_Platform_GetP2PInterface(g_platform);
    if (!g_connect || !g_p2p) {
        SetLoginStatus(4, "EOS interfaces unavailable");
        return;
    }

    EOS_P2P_SetPacketQueueSizeOptions queueOptions{};
    queueOptions.ApiVersion = EOS_P2P_SETPACKETQUEUESIZE_API_LATEST;
    queueOptions.IncomingPacketQueueMaxSizeBytes = 16u << 20;
    queueOptions.OutgoingPacketQueueMaxSizeBytes = 16u << 20;
    pEOS_P2P_SetPacketQueueSize(g_p2p, &queueOptions);

    EOS_Connect_AddNotifyAuthExpirationOptions authOptions{};
    authOptions.ApiVersion = EOS_CONNECT_ADDNOTIFYAUTHEXPIRATION_API_LATEST;
    pEOS_Connect_AddNotifyAuthExpiration(g_connect, &authOptions, nullptr, OnAuthExpiration);

    SetLoginStatus(2, "");
    StartDeviceLogin();
}

void PumpCleanup() {
    LogMsg("Native bridge shutting down");
    CloseClientListener();
    ForceCloseHostTunnels("EOSLAN shutting down");
    g_hostPending.clear();
    if (g_clientTunnel) {
        CloseTunnel(g_clientTunnel, false, "shutdown", false);
        g_clientTunnel.reset();
    }
    if (g_testTransport) {
        CloseTestTransport();
    }
    g_delayedCloses.clear();
    if (g_platform) {
        pEOS_Platform_Release(g_platform);
        g_platform = nullptr;
    }
    if (g_eosInitialized && pEOS_Shutdown) {
        pEOS_Shutdown();
        g_eosInitialized = false;
    }
    CloseLogFile();
}

void PumpMain() {
    timeBeginPeriod(1);
    PumpInitializeEos();

    while (!g_stopRequested.load()) {
        ProcessCommands();
        if (g_platform) {
            pEOS_Platform_Tick(g_platform);
        }

        if (g_testTransport || (g_self && g_p2p)) {
            ProcessReceivedPackets();
            ProcessClientListener();
            ProcessAllTunnels();
            ProcessClientTimers();
            ProcessHostPendingTimeouts();
            ProcessDelayedCloses();
        }

        if (g_platform && g_statusLoginState == 4 && !g_loginInFlight &&
            g_nextLoginRetry > 0 && NowSec() >= g_nextLoginRetry) {
            SetLoginStatus(2, "");
            if (g_deviceReady) {
                BeginConnectLogin();
            } else {
                StartDeviceLogin();
            }
        }
        UpdateRetryCountdown();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    PumpCleanup();
    g_running = false;
    timeEndPeriod(1);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// JNI entry points
// ---------------------------------------------------------------------------------------------

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
        g_wsaStarted = true;
    }
    return JNI_VERSION_1_8;
}

JNIEXPORT jboolean JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeLoadEos(JNIEnv* env, jclass, jstring path) {
    std::wstring widePath = JStringToWString(env, path);
    if (widePath.empty()) return JNI_FALSE;
    if (g_eosModule) return JNI_TRUE;

    HMODULE module = LoadLibraryExW(widePath.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module) {
        module = LoadLibraryW(widePath.c_str());
    }
    if (!module) {
        LogMsg("LoadLibrary failed for EOS SDK (error %lu)", GetLastError());
        return JNI_FALSE;
    }
    g_eosModule = module;
    if (!ResolveEosFunctions()) {
        LogMsg("EOS SDK is missing an expected export");
        g_eosModule = nullptr;
        return JNI_FALSE;
    }
    LogMsg("Loaded EOS SDK 1.20.1.3");
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeStart(
        JNIEnv* env, jclass, jstring cacheDir, jstring logPath, jstring productName, jstring productVersion,
        jstring productId, jstring sandboxId, jstring deploymentId, jstring clientId, jstring clientSecret,
        jstring displayName) {
    if (!g_eosModule) return JNI_FALSE;
    if (g_running.load()) return JNI_TRUE;

    g_cacheDir = JStringToUtf8(env, cacheDir);
    g_logPath = JStringToWString(env, logPath);
    OpenLogFile(g_logPath);

    g_productName = JStringToUtf8(env, productName);
    g_productVersion = JStringToUtf8(env, productVersion);
    g_productId = JStringToUtf8(env, productId);
    g_sandboxId = JStringToUtf8(env, sandboxId);
    g_deploymentId = JStringToUtf8(env, deploymentId);
    g_clientId = JStringToUtf8(env, clientId);
    g_clientSecret = JStringToUtf8(env, clientSecret);
    g_displayName = TruncateUtf8(JStringToUtf8(env, displayName), 32);
    if (g_displayName.empty()) g_displayName = "Player";

    g_stopRequested.store(false);
    g_commands.clear();
    g_events.clear();

    g_running.store(true);
    g_pumpThread = std::thread(PumpMain);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeStartHost(
        JNIEnv* env, jclass, jint port, jbyteArray token) {
    if (!g_running.load() || !token || env->GetArrayLength(token) != 8) return;
    Command cmd{};
    cmd.type = Command::Type::StartHost;
    cmd.port = static_cast<int>(port);
    env->GetByteArrayRegion(token, 0, 8, reinterpret_cast<jbyte*>(cmd.token.data()));
    std::lock_guard<std::mutex> lock(g_cmdMx);
    g_commands.push_back(cmd);
}

JNIEXPORT void JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeStopHost(JNIEnv*, jclass) {
    if (!g_running.load()) return;
    Command cmd{};
    cmd.type = Command::Type::StopHost;
    std::lock_guard<std::mutex> lock(g_cmdMx);
    g_commands.push_back(cmd);
}

JNIEXPORT void JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeConnect(
        JNIEnv* env, jclass, jstring hostPuid, jbyteArray token) {
    if (!g_running.load() || !hostPuid || !token || env->GetArrayLength(token) != 8) return;
    Command cmd{};
    cmd.type = Command::Type::Connect;
    cmd.puid = JStringToUtf8(env, hostPuid);
    env->GetByteArrayRegion(token, 0, 8, reinterpret_cast<jbyte*>(cmd.token.data()));
    std::lock_guard<std::mutex> lock(g_cmdMx);
    g_commands.push_back(cmd);
}

JNIEXPORT void JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeCancelConnect(JNIEnv*, jclass) {
    if (!g_running.load()) return;
    Command cmd{};
    cmd.type = Command::Type::CancelConnect;
    std::lock_guard<std::mutex> lock(g_cmdMx);
    g_commands.push_back(cmd);
}

JNIEXPORT jstring JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeGetStatus(JNIEnv* env, jclass) {
    int loginState;
    std::string selfPuid;
    std::string loginError;
    int retrySeconds;
    bool hosting;
    int hostPeers;
    int clientState;
    int clientPort;
    std::string clientError;
    std::string route;
    {
        std::lock_guard<std::mutex> lock(g_stateMx);
        loginState = g_statusLoginState;
        selfPuid = g_statusSelfPuid;
        loginError = g_statusLoginError;
        retrySeconds = g_statusRetrySeconds;
        hosting = g_statusHosting;
        hostPeers = g_statusHostPeers;
        clientState = g_statusClientState;
        clientPort = g_statusClientPort;
        clientError = g_statusClientError;
        route = g_statusRoute;
    }
    std::string status = std::to_string(loginState) + "\t" + SanitizeLine(selfPuid) + "\t" +
                         SanitizeLine(loginError) + "\t" + (hosting ? "1" : "0") + "\t" +
                         std::to_string(hostPeers) + "\t" + std::to_string(clientState) + "\t" +
                         std::to_string(clientPort) + "\t" + SanitizeLine(clientError) + "\t" +
                         SanitizeLine(route) + "\t" + std::to_string(retrySeconds);
    return Utf8ToJString(env, status);
}

JNIEXPORT jstring JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativePollEvent(JNIEnv* env, jclass) {
    std::string event;
    {
        std::lock_guard<std::mutex> lock(g_stateMx);
        if (g_events.empty()) return nullptr;
        event = g_events.front();
        g_events.pop_front();
    }
    return Utf8ToJString(env, event);
}

JNIEXPORT void JNICALL Java_org_eoslan_nativebridge_NativeBridge_nativeShutdown(JNIEnv*, jclass) {
    g_stopRequested.store(true);
    if (g_pumpThread.joinable()) {
        g_pumpThread.join();
    }
    if (g_wsaStarted) {
        WSACleanup();
        g_wsaStarted = false;
    }
    CloseLogFile();
}

}  // extern "C"
