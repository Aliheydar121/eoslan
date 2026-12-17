# Development notes

## Architecture

```
Minecraft client (Java 25, Fabric Loader)
  ├─ mixins: PauseScreen / JoinMultiplayerScreen buttons, Minecraft tick + shutdown
  ├─ EosLanClient: UI state machine, join codes, config, integrated-server publication
  ├─ NativeLoader: extracts bundled DLLs to config/eoslan/natives/<sdk>-<modversion>/
  └─ NativeBridge (JNI)
        └─ eoslan_native.dll (C++20, MSVC)
              ├─ EOS SDK 1.20.1.3 (loaded explicitly from the same directory)
              │     Connect (Device ID login) + P2P (reliable ordered, relays allowed)
              ├─ auth handshake (token-derived socket name + HMAC-SHA256 challenge/response)
              ├─ tunnel: TCP <-> EOS P2P, 1 frame per 1170-byte packet, half-close aware
              └─ one pump thread (all EOS calls), reader/writer threads per tunnel
```

The native bridge never calls EOS from JVM threads. Java enqueues commands (`StartHost`, `StopHost`,
`Connect`, `CancelConnect`) and polls a status string plus an event queue. All callbacks
(`EOS_Platform_Tick`) therefore run on the pump thread, which avoids EOS thread-safety problems.

### Wire protocol

- EOS P2P socket name: `eoslan-` + 24 hex chars of `SHA-256("EOSLAN-SOCKET-v1" || token)`.
- Control channel `0` (reliable ordered, keepalive unreliable):
  `HELLO(1)`, `CHALLENGE(2)`, `AUTH(3)`, `OK(4)`, `DENY(5)`, `PING(6)`, `PONG(7)`.
- Auth MAC: `HMAC-SHA256(token, "EOSLAN-AUTH-v1" || 0 || hostPuid || 0 || clientPuid || 0 ||
  clientNonce(16) || hostNonce(16) || proto=1)`.
- Data channel `1` (reliable ordered): each packet is `[type][payload]`, where type `1` = DATA
  (up to 1169 bytes), `2` = CLOSE, `3` = START (client sends it first after Minecraft connects).
- Host pending handshakes expire after 15 s; client handshake timeout is 25 s; listeners wait up to
  30 s for Minecraft; idle tunnels time out after 120 s with 5 s keepalives.

### Integrated server publication

Singleplayer keeps the host player on an in-memory Netty channel and does not start a TCP listener
until the world is published. `IntegratedServerPublisher` opens the listener without the vanilla
Open to LAN screen:

- Minecraft 26.1: `IntegratedServer.publishServer(GameType, boolean, int)`; no
  `unpublishServer()` exists, so `stopTcpChannelAndPinger()` closes only the TCP Netty channel,
  stops the LAN pinger and resets `publishedPort` via reflection, leaving the host's memory channel
  untouched.
- Minecraft 26.2: supports `publishServer(MultiplayerScope, ...)` and `unpublishServer()`.
- Minecraft 26.3/26.4: `publishServer(MultiplayerScope, int)` and `unpublishServer()`.

If the world was already published with vanilla Open to LAN, EOSLAN uses the existing port and does
not unpublish it when hosting stops.

## Building

```bat
set JAVA_HOME=C:\Program Files\Eclipse Adoptium\jdk-25.0.1.8-hotspot
gradlew.bat build
gradlew.bat test
```

Supported source targets: compile with `-Pminecraft_version=26.4.1` (default), `26.4`, `26.3`,
`26.2`, or `26.1.2`.

Rebuild the native bridge after changing `native/src/`:

```bat
set JAVA_HOME=C:\Program Files\Eclipse Adoptium\jdk-25.0.1.8-hotspot
scripts\build-native.bat
```

The script uses Visual Studio's x64 environment (edit the `vcvars64.bat` path if your Visual Studio
version/location differs) and writes `native/out/eoslan_native.dll`. The bridge links the C runtime
statically (`/MT`) and resolves EOS exports via `LoadLibraryExW` + `GetProcAddress`, so no EOS import
library is needed.

## Testing

### Unit tests

`gradlew test` covers join-code round trips, normalization, CRC typo rejection and invalid input.

### Native crypto vector check

`native/src/sha256.hpp` was checked against the standard SHA-256("abc") and RFC 4231 HMAC-SHA256
test vector.

### EOS SDK initialisation check

The native bridge was loaded with the real `EOSSDK-Win64-Shipping.dll` (1.20.1.3) and started with
placeholder credentials. EOS initialised, contacted the live Epic backend, returned
`EOS_InvalidCredentials` from the token grant, entered the retry path with countdown, and shut down
cleanly. The same path was then run with a valid Live-sandbox Device ID login and reached the
`Online` state with a Product User ID. This verifies DLL dependency loading, JNI, EOS initialisation,
the login state machine and the Connect Device ID flow.

### Loopback developer transport

To exercise the complete tunnel/Minecraft integration without EOS credentials, the native bridge
has a developer-only packet transport selected by environment variables. It is never enabled by
normal gameplay or the UI.

Host process environment:

```
EOSLAN_TEST_TRANSPORT=host
EOSLAN_TEST_SELF_PUID=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
EOSLAN_TEST_PEER_PUID=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
EOSLAN_TEST_LISTEN=45678
```

Client process environment:

```
EOSLAN_TEST_TRANSPORT=client
EOSLAN_TEST_SELF_PUID=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb
EOSLAN_TEST_CONNECT=45678
```

In this mode the EOS SDK is still loaded but no login is attempted; a single loopback TCP link
carries the exact same framed packets that EOS P2P would carry. The host's EOS Product User ID is
the fake host PUID, so the generated join code is only valid for the test link.

With this transport, a standalone Java harness tested handshake, HMAC authentication, a 200 KB
bidirectional echo and clean close. Two Minecraft 26.4.1 dev clients were also connected end to
end (temporary developer-only bypass of Minecraft's online-mode auth for the fake dev account):
the host published its integrated server on port 59642, the guest redeemed the generated code,
joined the world as `Player85`, and was disconnected cleanly when hosting stopped. The host
screen, join-code display, copy button, 26.1.2 publish fallback and unpublish were separately
verified on Minecraft 26.1.2.

For real EOS P2P verification between two machines, provide valid Live EOS credentials as described
in [EOS_SETUP.md](EOS_SETUP.md). The developer transport is not a substitute for testing EOS
relay/NAT behaviour, which depends on the two networks and the actual EOS backend.
