# Third-party notices

EOSLAN bundles the following third-party components for the supported platforms:

- **Epic Online Services SDK v1.20.1.3** (all platform libraries are stored xz-compressed in the
  repository and jar):
  - Windows x64: `EOSSDK-Win64-Shipping.dll` and the optional `xaudio2_9redist.dll` audio component.
  - Linux x64: `libEOSSDK-Linux-Shipping.so`.
  - Linux arm64: `libEOSSDK-LinuxArm64-Shipping.so`.
  - macOS x64/arm64: `libEOSSDK-Mac-Shipping.dylib`, packaged as separate signed x86_64 and arm64
    slices extracted from the official universal dylib.
  Copyright Epic Games, Inc. Use of the EOS SDK is governed by the Epic Online Services license
  terms: https://dev.epicgames.com/licensing . The SDK's third-party software notice is included in
  the mod jar as `META-INF/ThirdPartySoftwareNotice.txt`.
- **Microsoft Visual C++ runtime** (Windows x64 only, xz-compressed: `vcruntime140.dll`,
  `vcruntime140_1.dll`), redistributed app-locally so the EOS SDK loads on machines without the
  Visual C++ Redistributable installed. Redistribution is covered by the Microsoft Visual Studio
  license terms.
- **XZ for Java 1.10** (`org.tukaani:xz`, https://tukaani.org/xz/java.html), licensed under 0BSD.
  The classes are shaded into the mod jar and used only to decompress the bundled native libraries
  at extraction time. Copyright The XZ for Java authors and contributors.
- **EOSLAN native bridge** (`eoslan_native.dll`, `libeoslan_native.so`, `libeoslan_native.dylib`) is
  built from the source in `native/src/` and is part of this project (MIT). The macOS bridge
  binaries are ad-hoc signed so arm64 systems can load them; the bundled EOS SDK dylib slices
  retain Epic's signature.

Minecraft is a trademark of Mojang Synergies AB. EOSLAN is not affiliated with or endorsed by
Mojang or Epic Games.
