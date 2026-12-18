// POSIX (Linux / macOS) implementation of the EOSLAN platform helpers.
#include "platform.h"

#include <poll.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

namespace eoslan {

bool PlatformInit() {
    struct sigaction action {};
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGPIPE, &action, nullptr);
    return true;
}

void PlatformShutdown() {
}

void PlatformBeginTiming() {
}

void PlatformEndTiming() {
}

const char* DeviceModelName() {
#if defined(__APPLE__)
    return "Mac";
#else
    return "PC Linux";
#endif
}

void* LoadLibraryFile(const PathString& path) {
    return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
}

void* GetLibrarySymbol(void* handle, const char* name) {
    if (!handle) return nullptr;
    return dlsym(handle, name);
}

std::string LastLibraryError() {
    const char* error = dlerror();
    return error ? error : "unknown dynamic loader error";
}

std::string JStringToUtf8(JNIEnv* env, jstring value) {
    if (!value) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

jstring Utf8ToJString(JNIEnv* env, const std::string& value) {
    return env->NewStringUTF(value.c_str());
}

PathString JStringToPath(JNIEnv* env, jstring value) {
    return JStringToUtf8(env, value);
}

std::string PathToUtf8(const PathString& path) {
    return path;
}

std::string GetEnvUtf8(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

bool RandomBytes(void* out, size_t len) {
    int fd;
    do {
        fd = open("/dev/urandom", O_RDONLY);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;

    uint8_t* p = static_cast<uint8_t*>(out);
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) {
            close(fd);
            return false;
        }
        done += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

bool LocalTime(std::time_t t, std::tm& out) {
    return localtime_r(&t, &out) != nullptr;
}

std::FILE* OpenLogFileStream(const PathString& path) {
    struct stat st {};
    const char* mode = "ab";
    if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
        static_cast<uint64_t>(st.st_size) > 5u * 1024u * 1024u) {
        mode = "wb";
    }
    return std::fopen(path.c_str(), mode);
}

void ConfigureSocket(SocketHandle s) {
    int nodelay = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
#if defined(SO_NOSIGPIPE)
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

void CloseSocket(SocketHandle s) {
    close(s);
}

void ShutdownSocket(SocketHandle s, ShutdownMode mode) {
    shutdown(s, mode == ShutdownMode::Both ? SHUT_RDWR : SHUT_WR);
}

bool SetNonBlocking(SocketHandle s, bool nonBlocking) {
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    if (nonBlocking) {
        flags |= O_NONBLOCK;
    } else {
        flags &= ~O_NONBLOCK;
    }
    return fcntl(s, F_SETFL, flags) == 0;
}

int SocketSend(SocketHandle s, const void* data, int len) {
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    int n;
    do {
        n = static_cast<int>(send(s, data, static_cast<size_t>(len), flags));
    } while (n < 0 && errno == EINTR);
    return n;
}

int SocketRecv(SocketHandle s, void* data, int len) {
    int n;
    do {
        n = static_cast<int>(recv(s, data, static_cast<size_t>(len), 0));
    } while (n < 0 && errno == EINTR);
    return n;
}

SocketHandle AcceptSocket(SocketHandle s) {
    for (;;) {
        SocketHandle accepted = accept(s, nullptr, nullptr);
        if (accepted < 0 && errno == EINTR) continue;
        return accepted;
    }
}

int LastSocketError() {
    return errno;
}

bool IsWouldBlockError(int err) {
    return err == EAGAIN || err == EWOULDBLOCK;
}

bool IsSocketReadable(SocketHandle s) {
    pollfd pfd{};
    pfd.fd = s;
    pfd.events = POLLIN;
    for (;;) {
        int ready = poll(&pfd, 1, 0);
        if (ready < 0 && errno == EINTR) continue;
        return ready > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
    }
}

SocketHandle ConnectLoopback(int port, int timeoutMs) {
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) return kInvalidSocket;
    if (!SetNonBlocking(s, true)) {
        CloseSocket(s);
        return kInvalidSocket;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    if (rc < 0) {
        pollfd pfd{};
        pfd.fd = s;
        pfd.events = POLLOUT;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        int ready = 0;
        for (;;) {
            auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) {
                CloseSocket(s);
                return kInvalidSocket;
            }
            ready = poll(&pfd, 1, static_cast<int>(remaining));
            if (ready < 0 && errno == EINTR) continue;
            break;
        }
        if (ready <= 0) {
            CloseSocket(s);
            return kInvalidSocket;
        }
        int soError = 0;
        socklen_t soLen = sizeof(soError);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soError, &soLen) != 0 || soError != 0) {
            CloseSocket(s);
            return kInvalidSocket;
        }
    }

    SetNonBlocking(s, false);
    ConfigureSocket(s);
    return s;
}

SocketHandle CreateLoopbackListener(int requestedPort, bool nonBlocking, int* outPort) {
    SocketHandle s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) return kInvalidSocket;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(requestedPort));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    if (listen(s, 2) != 0) {
        CloseSocket(s);
        return kInvalidSocket;
    }
    if (outPort) {
        sockaddr_in bound{};
        socklen_t boundLen = sizeof(bound);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) != 0) {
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
