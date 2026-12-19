#!/usr/bin/env sh
# Builds the EOSLAN native bridge for the host Linux or macOS platform.
# Usage: JAVA_HOME=/path/to/jdk25 bash scripts/build-native.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
: "${JAVA_HOME:?Set JAVA_HOME to a JDK 25 installation}"

OS=$(uname -s)
ARCH=$(uname -m)
case "$OS" in
    Linux)
        case "$ARCH" in
            x86_64|amd64) PLATFORM=linux-x64 ;;
            aarch64|arm64) PLATFORM=linux-arm64 ;;
            *) echo "Unsupported Linux architecture: $ARCH" >&2; exit 1 ;;
        esac
        ;;
    Darwin)
        case "$ARCH" in
            x86_64) PLATFORM=macos-x64 ;;
            arm64) PLATFORM=macos-arm64 ;;
            *) echo "Unsupported macOS architecture: $ARCH" >&2; exit 1 ;;
        esac
        ;;
    *)
        echo "Unsupported OS: $OS (use scripts/build-native.bat on Windows)" >&2
        exit 1
        ;;
esac

OUT="$ROOT/native/out/$PLATFORM"
mkdir -p "$OUT"
COMMON_FLAGS="-std=c++20 -O2 -fPIC -I$ROOT/third_party/eos-sdk/include"
SRCS="$ROOT/native/src/eoslan_native.cpp $ROOT/native/src/platform_posix.cpp"

if [ "$OS" = "Darwin" ]; then
    CXX=${CXX:-clang++}
    # shellcheck disable=SC2086
    "$CXX" $COMMON_FLAGS -arch "$ARCH" -mmacosx-version-min=11.0 \
        -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/darwin" \
        -dynamiclib -undefined dynamic_lookup \
        -install_name @rpath/libeoslan_native.dylib \
        $SRCS -o "$OUT/libeoslan_native.dylib"
    strip -x "$OUT/libeoslan_native.dylib"
    codesign --force --sign - "$OUT/libeoslan_native.dylib"
    EXT=dylib
else
    CXX=${CXX:-c++}
    # shellcheck disable=SC2086
    "$CXX" $COMMON_FLAGS -pthread \
        -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
        -shared -s -static-libstdc++ -static-libgcc \
        -Wl,-soname,libeoslan_native.so -Wl,--no-undefined -Wl,-rpath,'$ORIGIN' \
        $SRCS -ldl -o "$OUT/libeoslan_native.so"
    EXT=so
fi

echo "Built $OUT/libeoslan_native.$EXT"
