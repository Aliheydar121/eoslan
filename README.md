# EOSLAN

EOSLAN is a lightweight client-side Fabric mod for Minecraft Java Edition that lets you host your
singleplayer world and join friends' worlds over the internet using **Epic Online Services (EOS)
P2P**. It needs no port forwarding, VPN, dedicated server, or separately operated backend.

The host opens a singleplayer world, presses **Esc → EOSLAN → Start Hosting**, and shares the
generated join code. Friends press **Multiplayer → EOSLAN**, paste the code, and connect. Minecraft
sees an ordinary connection to the host's normal integrated server.

## Requirements

- Windows 10/11 **x64** (the bundled native bridge and EOS SDK are Windows x64 binaries).
- Minecraft Java Edition **26.1 – 26.4.x** (tested on 26.4.1 and 26.1.2; compiled on 26.4, 26.3 and
  26.2 as well). Minecraft 26.x requires Java 25, which is what the mod targets.
- [Fabric Loader](https://fabricmc.net/use/installer/) **0.20.1 or newer**.
- No Fabric API is required; only Fabric Loader and EOSLAN.
- A normal (online-mode) Minecraft account. EOSLAN keeps the integrated server's normal
  authentication enabled, so players join with their regular Minecraft accounts and keep their
  skins and UUIDs.

## Installation

Put the EOSLAN jar into your Minecraft instance's `mods` folder. Hosts and guests install the same
mod; nothing else is needed.

A release jar must contain EOS application credentials (see [EOS setup](docs/EOS_SETUP.md)). For
local development you can instead create `config/eoslan/credentials.properties` in the game
directory. Credentials are loaded from, in order of increasing priority:

1. `/eoslan-credentials.properties` embedded in the jar (created from `eoslan.local.properties` at
   build time),
2. `config/eoslan/credentials.properties` in the Minecraft game directory,
3. `-Deoslan.productId=...`, `-Deoslan.sandboxId=...`, `-Deoslan.deploymentId=...`,
   `-Deoslan.clientId=...`, `-Deoslan.clientSecret=...` JVM properties.

## Hosting

1. Open your singleplayer world.
2. Press **Esc → EOSLAN**.
3. Press **Start Hosting**. EOSLAN publishes the integrated server on a local port, starts the EOS
   P2P session, and shows a join code.
4. Press **Copy Code** and send it to your friends.

Closing the EOSLAN screen keeps hosting active; open it again from the pause menu to copy the code
or stop hosting. Leaving the world or pressing **Stop Hosting** ends the session. If the world was
already opened with vanilla *Open to LAN*, EOSLAN reuses that port and leaves the LAN publication
alone when you stop.

## Joining

1. Open **Multiplayer → EOSLAN** (the EOSLAN button is at the bottom, below Refresh/Back).
2. Paste the host's join code and press **Connect**.
3. EOSLAN authenticates the tunnel, opens a temporary localhost listener, and starts Minecraft's
   normal connecting screen. You then join the host's world like any multiplayer server.

Join codes are self-contained (host EOS Product User ID + random per-session secret, encoded with
Crockford Base32 and a CRC-16). They are about 44 characters long and are intended to be copied and
pasted. A code is only valid while that hosting session is active.

## How it works

- **Authentication:** EOS Connect with Device ID authentication. Players do not need Epic accounts
  or any login screen. The EOS SDK stores the device identity in `config/eoslan/eos-cache`.
- **Connectivity:** EOS P2P with automatic NAT traversal and relay fallback (`AllowRelays`), using
  EOS SDK **1.20.1.3** (including the updated dcSCTP transport).
- **Minecraft integration:** the host publishes the integrated singleplayer server on a local TCP
  port. A native bridge tunnels that TCP connection over EOS P2P. On the guest, a localhost TCP
  listener is created and Minecraft connects to it normally, so vanilla login, encryption, skins,
  chat, and world traffic all work unchanged. TCP half-close is preserved so the server's final
  disconnect packet is delivered.
- **Security:** the join code contains a 64-bit random session secret. The EOS socket name and an
  HMAC-SHA256 challenge-response handshake are derived from it, so a peer cannot open a Minecraft
  tunnel without the code. Failed attempts are rate-limited; pending handshakes and tunnels are
  bounded and time out. Guest traffic never leaves the localhost interface unencrypted outside the
  EOS tunnel.
- **Resilience:** EOS reliable-ordered delivery handles retransmission; brief EOS interruptions are
  left to EOS reconnect logic instead of tearing down the tunnel, and a long idle timeout cleans
  up dead peers. Queue limits provide backpressure without unbounded memory use.
- **Performance:** everything network-related runs on one native pump thread plus two small socket
  threads per active connection. Idle CPU usage is low because EOS is only initialised when an
  EOSLAN screen is first opened.

## Project layout

- `src/main/java/org/eoslan/` – Fabric client logic, join-code format, configuration.
- `src/main/java/org/eoslan/ui/` – native-feeling Minecraft screens and integrated-server
  publishing compatibility code.
- `src/main/java/org/eoslan/mixin/` – minimal client mixins for the pause menu, Multiplayer screen
  and client tick/shutdown.
- `native/src/` – Windows native bridge (EOS Connect/P2P, tunnel, TCP sockets, SHA-256/HMAC).
- `third_party/` – bundled EOS SDK 1.20.1.3 headers/binaries and Visual C++ runtime DLLs.
- `docs/` – EOS setup and development/testing notes.

## Building

Requires JDK 25 and (for rebuilding the native DLL) Visual Studio 2022/2026 with the C++ x64
toolset.

```bat
set JAVA_HOME=C:\Program Files\Eclipse Adoptium\jdk-25.0.1.8-hotspot
gradlew.bat build
```

The mod jar is written to `build/libs/`. To embed EOS credentials in the jar, copy
`eoslan.local.properties.example` to `eoslan.local.properties`, fill it in, and run the build.
The checked-in `native/out/eoslan_native.dll` matches `native/src/`; rebuild it with
`scripts\build-native.bat` after editing the native code.

## Testing status

- Join-code encoding/decoding, CRC validation and typo rejection have JUnit tests
  (`gradlew test`).
- Native SHA-256/HMAC were checked against standard test vectors.
- The native bridge was loaded and initialised against the real EOS SDK and live Epic backend; an
  invalid-credentials login fails cleanly and retries with backoff, and a Live-sandbox Device ID
  login was verified successfully.
- The full hosting/joining flow was verified in two real Minecraft 26.4.1 clients over a loopback
  test transport standing in for the EOS P2P packet transport: the host published its singleplayer
  world, the guest redeemed the code, authenticated the tunnel, connected to the integrated server,
  and was disconnected cleanly when hosting stopped. The same host screen/hosting path was verified
  in Minecraft 26.1.2.
- The source repository contains no EOS application credentials. Release jars embed the EOS
  client credentials at build time so players need no configuration (see [EOS setup](docs/EOS_SETUP.md)).
- Real EOS P2P was verified between two distinct EOS Product User IDs using the real JoinCode
  format, in both **Direct** and **Relayed** (forced relay) modes, including the HMAC handshake and
  a 100 KB bidirectional echo.

## Limitations

- Windows x64 only for now (the architecture is portable; the EOS binaries and native build need
  equivalent files for other platforms).
- Host and guest must use compatible Minecraft versions; the join code version is checked, and
  Minecraft itself enforces the game protocol version.
- Requires an EOS application in a Live sandbox. Dev/Stage sandboxes reject Device ID login.
- No offline/cracked-account mode. The integrated server keeps its normal online-mode
  authentication.

## License

EOSLAN is MIT licensed. Bundled third-party components and their notices are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Minecraft is a trademark of Mojang Synergies AB;
EOSLAN is not affiliated with or endorsed by Mojang or Epic Games.
