#!/usr/bin/env bash
# Build P5PSP for PlayStation 5 (Prospero x86_64) via OrbStack Ubuntu or Linux host.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SDK_DIR="$ROOT_DIR/.deps/ps5-payload-sdk"

if [[ ! -d "$SDK_DIR" ]]; then
    echo "Missing $SDK_DIR; downloading ps5-payload-sdk..."
    mkdir -p "$ROOT_DIR/.deps"
    curl -fsSL "https://github.com/ps5-payload-dev/sdk/releases/download/v0.50/ps5-payload-sdk.zip" \
        -o "$ROOT_DIR/.deps/ps5-payload-sdk.zip"
    unzip -q "$ROOT_DIR/.deps/ps5-payload-sdk.zip" -d "$ROOT_DIR/.deps"
fi

run_linux_build() {
    local llvm_cfg=""
    for candidate in llvm-config-21 llvm-config-18 llvm-config; do
        if command -v "$candidate" >/dev/null 2>&1; then
            llvm_cfg="$(command -v "$candidate")"
            break
        fi
    done
    if [[ -z "$llvm_cfg" ]]; then
        echo "Error: llvm-config not found in Linux environment" >&2
        exit 1
    fi

    local llvm_bin
    llvm_bin="$("$llvm_cfg" --bindir)"
    export LLVM_CONFIG="$llvm_cfg"

    "$SDK_DIR/bin/prospero-cmake" \
        -S "$ROOT_DIR" \
        -B "$ROOT_DIR/build-ps5" \
        -DP5PSP_TARGET_PS5=ON \
        -DCMAKE_AR="$llvm_bin/llvm-ar" \
        -DCMAKE_RANLIB="$llvm_bin/llvm-ranlib"

    cmake --build "$ROOT_DIR/build-ps5"
}

if [[ "$(uname -s)" == "Darwin" ]]; then
    exec orb -m ubuntu bash -lc "cd '$ROOT_DIR' && bash '$ROOT_DIR/ps5/tools/build_ps5.sh'"
else
    run_linux_build
fi
