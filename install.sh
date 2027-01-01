#!/bin/sh
# install.sh — Install rapid, build local SDK images, and install the agent skill.
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/Compiler-Inc/rapid/main/install.sh | sh
#   sh install.sh [--no-sdk]
#
# Optional environment variables:
#   RAPID_VERSION    Release version to install (default: 1.0.0)
#   RAPID_BIN_DIR    Where to install the rapid binary (default: ~/.local/bin)
#   RAPID_SKILL_DIR  Where to install SKILL.md (default: ~/.agents/skills/rapid)
#   RAPID_LOCAL_SRC  Use an existing local source directory instead of downloading
set -eu

RAPID_VERSION="${RAPID_VERSION:-1.0.0}"
RAPID_BIN_DIR="${RAPID_BIN_DIR:-$HOME/.local/bin}"
RAPID_SKILL_DIR="${RAPID_SKILL_DIR:-$HOME/.agents/skills/rapid}"
RAPID_LOCAL_SRC="${RAPID_LOCAL_SRC:-}"
SKIP_SDK=0

for arg in "$@"; do
    case "$arg" in
        --no-sdk) SKIP_SDK=1 ;;
        -h|--help)
            sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "install.sh: unknown option '$arg'" >&2
            exit 2
            ;;
    esac
done

# 1. Verify platform and required build tools.
OS="$(uname -s)"
ARCH="$(uname -m)"
if [ "$OS" != "Darwin" ] || [ "$ARCH" != "arm64" ]; then
    echo "install.sh: rapid 1.0.0 requires macOS on Apple Silicon (arm64); detected ${OS}/${ARCH}." >&2
    exit 1
fi

for tool in clang make xcrun; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "install.sh: missing required tool '$tool'. Install Xcode Command Line Tools first (xcode-select --install)." >&2
        exit 1
    fi
done

# 2. Obtain source in a clean temp directory.
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/rapid-install.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT INT TERM

SRC_DIR=""
if [ -n "$RAPID_LOCAL_SRC" ]; then
    if [ ! -f "$RAPID_LOCAL_SRC/Makefile" ] || [ ! -f "$RAPID_LOCAL_SRC/skills/rapid/SKILL.md" ]; then
        echo "install.sh: RAPID_LOCAL_SRC does not look like a rapid checkout: $RAPID_LOCAL_SRC" >&2
        exit 1
    fi
    SRC_DIR="$TMP_DIR/src"
    mkdir -p "$SRC_DIR"
    tar -C "$RAPID_LOCAL_SRC" --exclude='.git' --exclude='dist' --exclude='build' -cf - . | tar -C "$SRC_DIR" -xf -
    rm -f "$SRC_DIR/rapid"
elif [ -f "./Makefile" ] && [ -f "./skills/rapid/SKILL.md" ] && grep -q '^rapid:' "./Makefile" 2>/dev/null; then
    SRC_DIR="$TMP_DIR/src"
    mkdir -p "$SRC_DIR"
    tar --exclude='.git' --exclude='dist' --exclude='build' -cf - . | tar -C "$SRC_DIR" -xf -
    rm -f "$SRC_DIR/rapid"
else
    TARBALL_URL="https://github.com/Compiler-Inc/rapid/releases/download/v${RAPID_VERSION}/rapid-${RAPID_VERSION}-macos-arm64.tar.gz"
    TARBALL="$TMP_DIR/rapid.tar.gz"
    echo "[1/3] Downloading rapid ${RAPID_VERSION} ..."
    if command -v curl >/dev/null 2>&1 && curl -fsSL "$TARBALL_URL" -o "$TARBALL"; then
        tar -xzf "$TARBALL" -C "$TMP_DIR"
        SRC_DIR="$TMP_DIR/rapid-${RAPID_VERSION}"
    else
        echo "      Release tarball unavailable; cloning repository ..."
        if ! command -v git >/dev/null 2>&1; then
            echo "install.sh: curl download failed and git is not installed." >&2
            exit 1
        fi
        git clone --depth 1 https://github.com/Compiler-Inc/rapid.git "$TMP_DIR/repo"
        SRC_DIR="$TMP_DIR/repo"
    fi
fi

# 3. Build and install binary + skill.
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
echo "[2/3] Building rapid with make -j${JOBS} (~16 seconds) ..."
make -C "$SRC_DIR" -j"$JOBS" rapid

mkdir -p "$RAPID_BIN_DIR" "$RAPID_SKILL_DIR"
cp "$SRC_DIR/rapid" "$RAPID_BIN_DIR/rapid"
chmod 755 "$RAPID_BIN_DIR/rapid"
cp "$SRC_DIR/skills/rapid/SKILL.md" "$RAPID_SKILL_DIR/SKILL.md"

# 4. Initialize local SDK images (one time).
if [ "$SKIP_SDK" -eq 0 ]; then
    CACHE_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/rapid"
    echo "[3/3] Initializing local SDK images in ${CACHE_DIR} ..."
    if [ ! -f "$CACHE_DIR/sdk-macos-format6.img" ]; then
        "$RAPID_BIN_DIR/rapid" sdk init --platform macos
    fi
    if xcrun --sdk iphonesimulator --show-sdk-path >/dev/null 2>&1 && [ ! -f "$CACHE_DIR/sdk-ios-format6.img" ]; then
        "$RAPID_BIN_DIR/rapid" sdk init --platform ios-simulator
    fi
else
    echo "[3/3] Skipping SDK image initialization (--no-sdk)."
fi

VERSION="$("$RAPID_BIN_DIR/rapid" --version)"
echo ""
echo "Installed ${VERSION}"
echo "  binary: ${RAPID_BIN_DIR}/rapid"
echo "  skill:  ${RAPID_SKILL_DIR}/SKILL.md"

case ":${PATH}:" in
    *":${RAPID_BIN_DIR}:"*) ;;
    *)
        echo ""
        echo "Note: add ${RAPID_BIN_DIR} to your PATH:"
        echo "  export PATH=\"${RAPID_BIN_DIR}:\$PATH\""
        ;;
esac
