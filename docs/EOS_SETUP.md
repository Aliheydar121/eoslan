# EOS setup for EOSLAN

EOSLAN uses Epic Online Services as its P2P transport and anonymous Device ID authentication. This
source repository contains no Epic credentials; release builds embed the EOS application's client
credentials so players who install the finished jar need no Epic accounts or setup. To build your
own release, create an EOS application as described below.

## 1. Create the EOS product

1. Sign in to the [Epic Games Developer Portal](https://dev.epicgames.com/portal) with an Epic
   Games account.
2. Create an organization if needed, then create an **Epic Online Services** product.
3. Open the product and go to **Product Settings**.
4. Make sure you have a **Live** sandbox and a deployment in it. Anonymous Device ID login is
   rejected in Dev and Stage environments, so EOSLAN needs a Live sandbox/deployment. (You can use
   a separate Live deployment for development builds.)
5. Under **Clients**, create or edit a client. Its **Client Policy** must allow:
   - Connect / Device ID login (anonymous device login),
   - P2P networking (including relays).
   The `Peer2Peer` client policy preset (or an equivalent custom policy with Connect + P2P enabled)
   works. Disable features you do not use.
6. On the **SDK Download & Credentials** / Product Settings page, copy:
   - Product ID
   - Sandbox ID
   - Deployment ID
   - Client ID
   - Client Secret

The client secret for an EOS client application is embedded in every EOS client; access is
constrained by the client policy rather than by keeping the secret out of the client binary. Never
commit `eoslan.local.properties` to source control; it is listed in `.gitignore`.

## 2. Give the credentials to EOSLAN

### Release / distribution jar

Create `eoslan.local.properties` in the project root (it is git-ignored):

```properties
product_id=...
sandbox_id=...
deployment_id=...
client_id=...
client_secret=...
```

Then build with `gradlew build`. The file is embedded in the jar as
`eoslan-credentials.properties`, and players need no configuration.

### Development / local testing

Create `config/eoslan/credentials.properties` in the Minecraft game directory (for a Fabric dev run
that is `run/config/eoslan/credentials.properties`) with the same keys. JVM properties
`-Deoslan.productId=...` etc. override the file.

## 3. Verify

Open a singleplayer world, press **Esc → EOSLAN**, and press **Start Hosting**. The screen should
briefly show “Connecting to Epic Online Services...” and then a join code. On the second machine,
open **Multiplayer → EOSLAN**, paste the code, and connect.

The native log is written to `config/eoslan/eoslan.log`. It contains EOS SDK warnings/errors, the
tunnel handshake, and connection route information (Direct/Relayed) and is safe to inspect while
the game is running.

## Troubleshooting

| Symptom | Likely cause |
| --- | --- |
| `EOSLAN is not configured` | No embedded resource and no `config/eoslan/credentials.properties`. |
| `EOS login failed: EOS_InvalidCredentials` | Wrong client ID/secret or wrong product/sandbox; check the credentials page. |
| `EOS login failed: EOS_InvalidUser` / `EOS_AccessDenied` | Using a Dev/Stage sandbox, or Device ID login / Connect permission is not allowed by the client policy. Use a Live sandbox and check the client policy. |
| `Could not reach host` | The code is mistyped/expired, hosting was stopped, or UDP traffic is completely blocked on both sides. Verify the host still shows “Hosting this world”. |
| Joining fails in Minecraft with an authentication error | The guest must use a normal online-mode Minecraft account. EOSLAN does not disable the integrated server's authentication. |
| EOSLAN button is missing from the pause menu | The pause-menu button only appears in singleplayer worlds (EOSLAN hosts the integrated singleplayer server). |
| `EOSLAN supports ... only` / unsupported OS message | The OS/CPU has no bundled native build. Supported: Windows x64, Linux x64/arm64, macOS x64/arm64. Windows arm64 is not supported yet. |
| Linux `GLIBC_2.28 not found` / loader error | The Linux native bridge needs glibc 2.28 or newer (CI baseline; EOS SDK itself needs 2.17). Use a newer distribution or build from source against an older toolchain. |
| Windows SmartScreen / anti-virus warning | The jar contains unsigned Windows native DLLs (`EOSSDK-Win64-Shipping.dll`, `eoslan_native.dll`, VC runtime). Build from source or verify the release checksum. |
| macOS Gatekeeper warning | The bridge dylib is ad-hoc signed, the EOS SDK dylib keeps Epic's signature. If macOS quarantines an extracted file, check `codesign --verify --verbose <path>` and report the exact message. |

EOS SDK documentation and API reference: <https://dev.epicgames.com/docs/api-ref>.
