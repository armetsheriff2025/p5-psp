#!/usr/bin/env bash
# Package P5PSP into a standalone PS5 home-screen title folder (dist/PPSA99201/)
# and optional .ffpfsc / .ffpkg containers compatible with ShadowMountPlus,
# etaHEN, and kstuff-ng on PS5 Firmware 13.60.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FORMAT="${1:-folder}"
FORMAT="$(printf '%s' "$FORMAT" | tr '[:upper:]' '[:lower:]')"
case "$FORMAT" in
    folder|ffpfsc|ffpkg|all) ;;
    *)
        echo "usage: $0 [folder|ffpfsc|ffpkg|all]" >&2
        exit 2
        ;;
esac

DEPS_DIR="$ROOT_DIR/.deps"
BOILERPLATE_DIR="$DEPS_DIR/boilerplate"
BOILERPLATE_REV="470695e0c557f99ff2df0e36e4df713c5e636526"
SDK_DIR="$DEPS_DIR/ps5-payload-sdk"
ZLIB_DIR="$DEPS_DIR/zlib"
ZLIB_VER="1.3.2"
ZLIB_SHA256="bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16"

bootstrap_host_downloads() {
    mkdir -p "$DEPS_DIR"
    if [[ ! -d "$SDK_DIR/target/lib" ]]; then
        echo "==> [deps] Downloading ps5-payload-sdk v0.50..."
        curl -fsSL "https://github.com/ps5-payload-dev/sdk/releases/download/v0.50/ps5-payload-sdk.zip" \
            -o "$DEPS_DIR/ps5-payload-sdk.zip"
        unzip -q -o "$DEPS_DIR/ps5-payload-sdk.zip" -d "$DEPS_DIR"
    fi

    if [[ ! -d "$BOILERPLATE_DIR/.git" ]]; then
        echo "==> [deps] Fetching pinned PS5 FSELF/libc.prx tooling ($BOILERPLATE_REV)..."
        mkdir -p "$BOILERPLATE_DIR"
        git -C "$BOILERPLATE_DIR" init --quiet
        git -C "$BOILERPLATE_DIR" remote add origin "https://github.com/drakmor/ps5-native-app-boilerplate.git"
        git -C "$BOILERPLATE_DIR" fetch --quiet --depth 1 origin "$BOILERPLATE_REV"
        git -C "$BOILERPLATE_DIR" checkout --quiet --detach FETCH_HEAD
    fi

    if [[ ! -f "$ZLIB_DIR/zlib-$ZLIB_VER.tar.gz" ]]; then
        echo "==> [deps] Downloading zlib $ZLIB_VER..."
        mkdir -p "$ZLIB_DIR"
        curl -fsSL "https://zlib.net/fossils/zlib-$ZLIB_VER.tar.gz" -o "$ZLIB_DIR/zlib-$ZLIB_VER.tar.gz"
    fi

    local actual_sha=""
    if command -v shasum >/dev/null 2>&1; then
        actual_sha="$(shasum -a 256 "$ZLIB_DIR/zlib-$ZLIB_VER.tar.gz" | awk '{print $1}')"
    else
        actual_sha="$(sha256sum "$ZLIB_DIR/zlib-$ZLIB_VER.tar.gz" | awk '{print $1}')"
    fi
    if [[ "$actual_sha" != "$ZLIB_SHA256" ]]; then
        echo "Error: zlib sha256 mismatch ($actual_sha != $ZLIB_SHA256)" >&2
        exit 2
    fi

    python3 "$ROOT_DIR/ps5/tools/validate_param.py" "$ROOT_DIR/ps5/sce_sys/param.json"
    if [[ ! -f "$ROOT_DIR/ps5/sce_sys/icon0.png" ]]; then
        python3 "$ROOT_DIR/ps5/tools/generate_icon.py" "$ROOT_DIR/ps5/sce_sys/icon0.png"
    fi
    local p5brew_pbp="$ROOT_DIR/ps5/memstick/PSP/GAME/P5BREW/EBOOT.PBP"
    if [[ ! -f "$p5brew_pbp" || "$ROOT_DIR/ps5/samples/p5brew/main.c" -nt "$p5brew_pbp" || "$ROOT_DIR/ps5/samples/p5brew/psp.ld" -nt "$p5brew_pbp" || "$ROOT_DIR/ps5/tools/build_p5brew.py" -nt "$p5brew_pbp" ]]; then
        echo "==> [sample] Building bundled PSP homebrew P5BREW (Neon Pong)..."
        python3 "$ROOT_DIR/ps5/tools/build_p5brew.py"
    fi

    if [[ "$FORMAT" == "ffpfsc" || "$FORMAT" == "all" ]]; then
        local mkpfs_dir="$DEPS_DIR/MkPFS"
        if [[ ! -f "$mkpfs_dir/mkpfs/__init__.py" && ! -f "$mkpfs_dir/src/mkpfs/__init__.py" && ! -f "$mkpfs_dir/pyproject.toml" ]]; then
            echo "==> [deps] Fetching MkPFS..."
            rm -rf "$mkpfs_dir"
            mkdir -p "$mkpfs_dir"
            git -C "$mkpfs_dir" init --quiet
            git -C "$mkpfs_dir" remote add origin "https://github.com/PSBrew/MkPFS.git"
            git -C "$mkpfs_dir" fetch --quiet --depth 1 origin "6cb8313dfe0c988ac52617794553f343243d3a56"
            git -C "$mkpfs_dir" checkout --quiet --detach FETCH_HEAD
        fi
        local mkpfs_venv="$mkpfs_dir/.venv-host"
        if [[ ! -x "$mkpfs_venv/bin/mkpfs" && ! -f "$mkpfs_venv/.ready" ]]; then
            echo "==> [deps] Installing MkPFS Python dependencies into .deps/MkPFS/.venv-host..."
            rm -rf "$mkpfs_venv"
            python3 -m venv "$mkpfs_venv"
            "$mkpfs_venv/bin/pip" install --disable-pip-version-check --quiet "$mkpfs_dir"
            touch "$mkpfs_venv/.ready"
        fi
    fi

    if [[ "$FORMAT" == "ffpkg" || "$FORMAT" == "all" ]]; then
        local ufs2_dir="$DEPS_DIR/UFS2Tool"
        if [[ ! -f "$ufs2_dir/UFS2Tool.csproj" ]]; then
            echo "==> [deps] Fetching UFS2Tool..."
            rm -rf "$ufs2_dir"
            mkdir -p "$ufs2_dir"
            git -C "$ufs2_dir" init --quiet
            git -C "$ufs2_dir" remote add origin "https://github.com/SvenGDK/UFS2Tool.git"
            git -C "$ufs2_dir" fetch --quiet --depth 1 origin "b5307a60d5b4e3a68ba680e0e33cfadf05017c77"
            git -C "$ufs2_dir" checkout --quiet --detach FETCH_HEAD
        fi
    fi
}

build_inside_linux() {
    local llvm_cfg=""
    for candidate in llvm-config-21 llvm-config-18 llvm-config; do
        if command -v "$candidate" >/dev/null 2>&1; then
            llvm_cfg="$(command -v "$candidate")"
            break
        fi
    done
    [[ -n "$llvm_cfg" ]] || { echo "Error: llvm-config not found in Linux container" >&2; exit 2; }
    local llvm_bin
    llvm_bin="$("$llvm_cfg" --bindir)"
    local clang_bin="$llvm_bin/clang"
    local clangxx_bin="$llvm_bin/clang++"
    local ar_bin="$llvm_bin/llvm-ar"
    local ranlib_bin="$llvm_bin/llvm-ranlib"
    local lld_bin="$llvm_bin/ld.lld"

    export LLVM_CONFIG="$llvm_cfg"

    local zlib_root="$ZLIB_DIR/root"
    local zlib_src="$ZLIB_DIR/zlib-$ZLIB_VER"
    local zlib_lib="$zlib_root/usr/lib/libz.a"
    if [[ ! -f "$zlib_lib" ]]; then
        echo "==> [deps] Building static zlib $ZLIB_VER..."
        rm -rf "$zlib_src" "$zlib_root"
        tar -xzf "$ZLIB_DIR/zlib-$ZLIB_VER.tar.gz" -C "$ZLIB_DIR"
        mkdir -p "$zlib_root"
        (
            cd "$zlib_src"
            CC="$clang_bin" AR="$ar_bin" RANLIB="$ranlib_bin" ./configure --static --prefix=/usr >/dev/null
            make -j"$(nproc)" CC="$clang_bin" AR="$ar_bin" RANLIB="$ranlib_bin" >/dev/null
            make DESTDIR="$zlib_root" install >/dev/null
        )
    fi

    local native_dir="$BOILERPLATE_DIR/tooling/native"
    local work_dir="$ROOT_DIR/build-ps5-pkg"
    local obj_dir="$work_dir/obj"
    mkdir -p "$work_dir/host" "$obj_dir" "$ROOT_DIR/dist"

    local native_tool="$work_dir/host/ps5-native-tool"
    local libc_builder="$work_dir/host/libc-builder"
    if [[ ! -x "$native_tool" ]]; then
        echo "==> [tool] Building ps5-native-tool..."
        "$clangxx_bin" -std=c++20 -O2 -Wall -Wextra -Werror \
            -I "$zlib_root/usr/include" \
            "$native_dir/native_app_builder.cpp" \
            "$native_dir/self_container.cpp" \
            "$native_dir/elf_object.cpp" \
            "$native_dir/sce_module_writer.cpp" \
            "$zlib_lib" -o "$native_tool"
    fi
    if [[ ! -x "$libc_builder" ]]; then
        echo "==> [tool] Building clean-room libc-builder..."
        "$clangxx_bin" -std=c++20 -O2 -Wall -Wextra -Werror \
            "$native_dir/libc_builder.cpp" -o "$libc_builder"
    fi

    local libc_prx="$work_dir/libc.prx"
    if [[ ! -f "$libc_prx" ]]; then
        echo "==> [runtime] Generating deterministic clean-room libc.prx..."
        "$libc_builder" "$native_dir/runtime/api-surface.txt" "$native_dir/runtime/imports.txt" "$work_dir/libc.raw.elf"
        "$native_tool" self --sign --in "$work_dir/libc.raw.elf" --out "$libc_prx"
    fi

    local target_flags=(
        -target x86_64-sie-ps5
        -fvisibility-nodllstorageclass=default
        -isysroot "$SDK_DIR"
        -isystem "$SDK_DIR/target/include/c++/v1"
        -isystem "$SDK_DIR/target/include"
        -fno-stack-protector -fno-plt -femulated-tls
        -std=c++20 -O3 -march=znver2 -Wall -Wextra -Wpedantic -Werror
        -fno-exceptions -fno-rtti
        -ffunction-sections -fdata-sections
        -DP5PSP_PLATFORM_PS5=1
        -I "$ROOT_DIR/src"
    )

    echo "==> [compile] Compiling P5PSP standalone PS5 title objects..."
    "$clangxx_bin" "${target_flags[@]}" -c "$native_dir/app_crt.cpp" -o "$obj_dir/app_crt.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$native_dir/app_cpp_runtime.cpp" -o "$obj_dir/app_cpp_runtime.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/config/game_config.cpp" -o "$obj_dir/game_config.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/state/save_state.cpp" -o "$obj_dir/save_state.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/net/adhoc_hub.cpp" -o "$obj_dir/adhoc_hub.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/memory/psp_memory.cpp" -o "$obj_dir/psp_memory.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/cpu/allegrex.cpp" -o "$obj_dir/allegrex.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/cpu/vfpu.cpp" -o "$obj_dir/vfpu.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/crypto/kirk_engine.cpp" -o "$obj_dir/kirk_engine.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/deflate.cpp" -o "$obj_dir/deflate.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/png_decoder.cpp" -o "$obj_dir/png_decoder.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/png_encoder.cpp" -o "$obj_dir/png_encoder.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/prx_decryptor.cpp" -o "$obj_dir/prx_decryptor.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/pbp_loader.cpp" -o "$obj_dir/pbp_loader.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/elf_loader.cpp" -o "$obj_dir/elf_loader.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/iso_loader.cpp" -o "$obj_dir/iso_loader.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/loader/disc_cache.cpp" -o "$obj_dir/disc_cache.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/gpu/psp_ge.cpp" -o "$obj_dir/psp_ge.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/audio/psp_atrac3plus.cpp" -o "$obj_dir/psp_atrac3plus.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/audio/psp_sas.cpp" -o "$obj_dir/psp_sas.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/core/hle/psp_hle.cpp" -o "$obj_dir/psp_hle.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/ui/ui_canvas.cpp" -o "$obj_dir/ui_canvas.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/ui/ui_font.cpp" -o "$obj_dir/ui_font.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/ui/ui_sfx.cpp" -o "$obj_dir/ui_sfx.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/ui/ui_shell.cpp" -o "$obj_dir/ui_shell.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/ui/ui_control_center.cpp" -o "$obj_dir/ui_control_center.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/platform/pal.cpp" -o "$obj_dir/pal.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/platform/ps5/ps5_gpu_probe.cpp" -o "$obj_dir/ps5_gpu_probe.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/platform/ps5/ps5_rdna2_gpu.cpp" -o "$obj_dir/ps5_rdna2_gpu.o"
    "$clangxx_bin" "${target_flags[@]}" -c "$ROOT_DIR/src/platform/ps5/ps5_video_smoke.cpp" -o "$obj_dir/ps5_video_smoke.o"

    echo "==> [link] Linking PIE ELF and building eboot.bin FSELF..."
    "$lld_bin" -m elf_x86_64 -pie --eh-frame-hdr \
        -z max-page-size=0x4000 -mllvm -emulated-tls \
        -T "$ROOT_DIR/ps5/tools/ps5-pie.ld" \
        --version-script "$native_dir/app-symbols.map" \
        -e _start \
        -o "$work_dir/llvm-pie.elf" \
        "$obj_dir/app_crt.o" \
        "$obj_dir/app_cpp_runtime.o" \
        "$obj_dir/game_config.o" \
        "$obj_dir/save_state.o" \
        "$obj_dir/adhoc_hub.o" \
        "$obj_dir/psp_memory.o" \
        "$obj_dir/allegrex.o" \
        "$obj_dir/vfpu.o" \
        "$obj_dir/kirk_engine.o" \
        "$obj_dir/deflate.o" \
        "$obj_dir/png_decoder.o" \
        "$obj_dir/png_encoder.o" \
        "$obj_dir/prx_decryptor.o" \
        "$obj_dir/pbp_loader.o" \
        "$obj_dir/elf_loader.o" \
        "$obj_dir/iso_loader.o" \
        "$obj_dir/disc_cache.o" \
        "$obj_dir/psp_ge.o" \
        "$obj_dir/psp_atrac3plus.o" \
        "$obj_dir/psp_sas.o" \
        "$obj_dir/psp_hle.o" \
        "$obj_dir/ui_canvas.o" \
        "$obj_dir/ui_font.o" \
        "$obj_dir/ui_sfx.o" \
        "$obj_dir/ui_shell.o" \
        "$obj_dir/ui_control_center.o" \
        "$obj_dir/pal.o" \
        "$obj_dir/ps5_gpu_probe.o" \
        "$obj_dir/ps5_rdna2_gpu.o" \
        "$obj_dir/ps5_video_smoke.o" \
        --as-needed "$SDK_DIR"/target/lib/*.so \
        --hash-style=gnu

    "$native_tool" link \
        --in "$work_dir/llvm-pie.elf" \
        --out "$work_dir/eboot.elf" \
        --stub-dir "$SDK_DIR/target/lib" \
        --module-sdk 0x02000009 \
        --companion-sdk 0x08050001 \
        --file-name eboot.elf

    # Enforce PS5 rtld 16 KiB (0x4000) page-alignment on every PT_LOAD segment before FSELF signing.
    python3 - "$work_dir/eboot.elf" <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
e_phoff, e_phentsize, e_phnum = struct.unpack_from("<Q4xHH", data, 32)
e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
for idx in range(e_phnum):
    off = e_phoff + idx * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", data, off)
    if p_type == 1:
        align = max(p_align, 0x4000)
        if (p_offset % align) != (p_vaddr % align) or (p_offset % 0x4000) != (p_vaddr % 0x4000):
            raise SystemExit(
                f"FATAL: PT_LOAD segment #{idx} violates PS5 16 KiB page alignment: "
                f"va=0x{p_vaddr:x} offset=0x{p_offset:x} align=0x{p_align:x}"
            )
print(f"OK: verified {e_phnum} program headers satisfy PS5 16 KiB PT_LOAD alignment")
PY

    local title_id
    title_id="$(python3 -c 'import json; print(json.load(open("ps5/sce_sys/param.json"))["titleId"])')"
    local app_dir="$ROOT_DIR/dist/$title_id"
    rm -rf "$app_dir"
    mkdir -p "$app_dir/sce_sys" "$app_dir/sce_module" "$app_dir/memstick/PSP/GAME"

    "$native_tool" self --sign --in "$work_dir/eboot.elf" --out "$app_dir/eboot.bin" --magic 0x1D3D154F
    "$native_tool" self --inspect --file "$app_dir/eboot.bin"

    cp "$libc_prx" "$app_dir/sce_module/libc.prx"
    cp "$ROOT_DIR/ps5/sce_sys/param.json" "$app_dir/sce_sys/param.json"
    cp "$ROOT_DIR/ps5/sce_sys/icon0.png" "$app_dir/sce_sys/icon0.png"
    if [[ -d "$ROOT_DIR/ps5/memstick" ]]; then
        cp -R "$ROOT_DIR/ps5/memstick/." "$app_dir/memstick/"
    fi

    if [[ "$FORMAT" == "ffpkg" || "$FORMAT" == "all" ]]; then
        if ! command -v dotnet >/dev/null 2>&1; then
            echo "Warning: dotnet 8+ not installed inside Linux container; skipping .ffpkg (folder output ready at $app_dir)" >&2
        else
            local ufs2_dir="$DEPS_DIR/UFS2Tool"
            dotnet build "$ufs2_dir/UFS2Tool.csproj" --configuration Release --output "$ufs2_dir/.build-linux" --nologo --verbosity quiet
            DOTNET_ROLL_FORWARD=Major dotnet "$ufs2_dir/.build-linux/UFS2Tool.dll" create "$app_dir" "$ROOT_DIR/dist/$title_id.ffpkg"
        fi
    fi

    echo "==> [done] Packaged standalone PS5 title at: $app_dir"
    ls -lh "$app_dir/eboot.bin" "$app_dir/sce_module/libc.prx" "$app_dir/sce_sys/param.json" "$app_dir/sce_sys/icon0.png"
    if [[ -f "$app_dir/memstick/PSP/GAME/P5BREW/EBOOT.PBP" ]]; then
        ls -lh "$app_dir/memstick/PSP/GAME/P5BREW/EBOOT.PBP"
    fi
}

package_ffpfsc_host() {
    local title_id
    title_id="$(python3 -c 'import json; print(json.load(open("'"$ROOT_DIR"'/ps5/sce_sys/param.json"))["titleId"])')"
    local app_dir="$ROOT_DIR/dist/$title_id"
    local mkpfs_py="$DEPS_DIR/MkPFS/.venv-host/bin/python"
    echo "==> [pkg] Building .ffpfsc via MkPFS..."
    rm -f "$ROOT_DIR/dist/$title_id.ffpfsc"
    "$mkpfs_py" -m mkpfs pack folder --version PS5 --require-game-files --verify "$app_dir" "$ROOT_DIR/dist/$title_id.ffpfsc"
    ls -lh "$ROOT_DIR/dist/$title_id.ffpfsc"
}

if [[ "$(uname -s)" == "Darwin" ]]; then
    bootstrap_host_downloads
    orb -m ubuntu bash -lc "cd '$ROOT_DIR' && P5PSP_IN_LINUX=1 bash '$ROOT_DIR/ps5/tools/package_ps5.sh' '$FORMAT'"
    if [[ "$FORMAT" == "ffpfsc" || "$FORMAT" == "all" ]]; then
        package_ffpfsc_host
    fi
else
    if [[ "${P5PSP_IN_LINUX:-0}" != "1" ]]; then
        bootstrap_host_downloads
    fi
    build_inside_linux
    if [[ "${P5PSP_IN_LINUX:-0}" != "1" && ("$FORMAT" == "ffpfsc" || "$FORMAT" == "all") ]]; then
        package_ffpfsc_host
    fi
fi
