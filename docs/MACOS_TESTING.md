# macOS manual test checklist

Short checklist for testing the macOS build by hand. No credentials are stored in this repository.

## Setup

1. Check the machine and Java architecture:
   ```sh
   sw_vers
   uname -m
   java -version
   java -XshowSettings:properties -version 2>&1 | grep 'os.arch'
   ```
   Use a Java 25 that matches the JVM you will test: `aarch64` for Apple Silicon, `x86_64` for
   Intel or for the Rosetta check.
2. Install Fabric Loader 0.20.1+ and Minecraft 26.4.x (or 26.1.2–26.4.x), with Java 25 selected in
   the launcher.
3. Put the EOSLAN jar (built by CI or locally) into the instance's `mods/` folder.
4. Provide EOS credentials either in the release jar or in
   `~/Library/Application Support/minecraft/config/eoslan/credentials.properties` using the keys
   from `eoslan.local.properties.example`.

## Checks

1. Launch the game and open a singleplayer world. Press **Esc → EOSLAN**. The screen should show
   EOS connecting and then a join code, without a native-library error.
2. Open `~/Library/Application Support/minecraft/config/eoslan/eoslan.log` and confirm:
   - `Loaded EOSLAN native bridge for macOS arm64` (or `macOS x64`, or
     `macOS x64 (Rosetta on Apple Silicon)`),
   - `Loaded EOS SDK 1.20.1.3`,
   - `EOS Connect login succeeded: <PUID>`.
3. Confirm the extracted files exist under
   `~/Library/Application Support/minecraft/config/eoslan/natives/eos-1.20.1.3-<version>-macos-*/`
   and contain `libEOSSDK-Mac-Shipping.dylib` and `libeoslan_native.dylib` (decompressed from the
   jar's `.xz` resources).
4. Check both signatures (paths to the extracted files):
   ```sh
   DIR=$(echo "$HOME/Library/Application Support/minecraft/config/eoslan/natives"/eos-1.20.1.3-*-macos-*)
   codesign --verify --verbose "$DIR/libeoslan_native.dylib"
   codesign --verify --verbose "$DIR/libEOSSDK-Mac-Shipping.dylib"
   ```
5. Press **Start Hosting**, copy the join code, and join from a second machine/player (Windows,
   Linux, or another Mac). Verify:
   - the world loads for the guest,
   - blocks/chunks/chat/inventory work in both directions,
   - stopping hosting disconnects the guest cleanly (no JVM crash),
   - a guest leaving and rejoining works,
   - abruptly closing the guest connection/network does not crash the host JVM.
6. If testing both architectures, repeat on an arm64 JVM and (if available) an x64 JVM under Rosetta.
   Under Rosetta the log should mention Rosetta and still load the x64 natives successfully.

## Report back

Please send:

- macOS version, `uname -m`, and Java `os.arch` (and whether Rosetta was used),
- whether the log reached `EOS Connect login succeeded`,
- which hosting/join/Direct or Relayed cases passed or failed,
- the exact error text and relevant `eoslan.log` lines if anything failed; remove any credentials
  before sharing.
