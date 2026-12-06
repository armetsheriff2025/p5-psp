# P5PSP — Clean-Room PlayStation Portable Emulator for PlayStation 5 (FW 13.60) & Host

[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](#build-test-package--deploy)
[![Target](https://img.shields.io/badge/PS5-FW%2013.60%20RDNA2%20gfx1013-00439C.svg)](#ps5-rdna2-gfx1013-hardware-gpu-backend)
[![Tests](https://img.shields.io/badge/Host%20Tests-48%2F48%20Passing-brightgreen.svg)](#1-host-build--unit-tests-macos--linux)
[![Clean-Room](https://img.shields.io/badge/License%20%26%20IP-100%25%20Clean--Room-success.svg)](#clean-room--legal-notice)

**P5PSP** is a clean-room PlayStation Portable (PSP) emulator written entirely from scratch in **C++20** — zero third-party emulator code, zero copyrighted Sony binaries or keys, and zero external math/runtime dependencies on PS5.

From a single unified codebase, P5PSP targets:
1. **PlayStation 5 (Firmware 13.60 jailbreak)** — a standalone native PS5 Home Screen application (`PPSA99201`) featuring a **bare-metal Oberon RDNA2 (`gfx1013`) Wave32 compute GPU backend**, 6-lane Zen 2 worker pool, 60 fps PS5 + PSP XMB Console OS launcher, DualSense haptics/lightbar, and `.ffpfsc` packaging.
2. **macOS / Linux Host** — fast local development, **48/48** automated unit/integration tests (`ctest`), headless retail game profiling, and frame-dump verification.

---

## Highlights & Live PS5 Hardware Benchmarks

### Real PS5 FW 13.60 Performance — Native 4× (`1920×1088`) RDNA2 GPU vs. CPU
Measured directly from live PS5 FW 13.60 `/dev/klog` (`PPSA99201`, `-O3 -march=znver2`, RDNA2 `2230 MHz`) running 3D gameplay in *Naruto Shippuden: Ultimate Ninja Impact (USA)* (`ULUS10582`):

| Backend / Resolution | GE Raster Time | Total Emu Frame | Presenter / Blit | Experience on PS5 |
| :--- | :---: | :---: | :---: | :--- |
| **Previous: 2× CPU (`960×544`, 6 Zen 2 lanes)** | `~25.5 ms` (ODD) | `13.5 ms` avg | `0.24 ms` (CPU tiled) | Uneven 20 fps judder on heavy 3D frames |
| **Current: 4× RDNA2 GPU (`1920×1088` Native 1080p)** | **`0.41–1.61 ms`** | **`7.6–10.2 ms`** | **`0.35–0.96 ms`** (GPU zero-copy) | **Locked, stutter-free native 1080p + full audio** |

Live PS5 klog capture (`ULUS10582` 3D gameplay at `4X/HD4X`):
```text
[P5PSP] GPU Probe Summary: RDNA2 AGC:OK  CP:OK  GFX1013_CS:LIVE! (222us)
[P5PSP] RDNA2 GPU (M5.3): LIVE! arena=12 MiB va=200200000 kernels=4 (gfx1013 Wave32 + HW GE)
[P5PSP] Runtime: worker_lanes=6 hd2x=1 (25264 KiB) art=1 (3789 KiB) os=10153 KiB
[P5PSP] DiscCache: mode=FULL_RAM cache=1013 MiB iso=1013 MiB
[P5PSP] Perf @6300F (4X/HD4X): emu=5753us blit=331us ge_gpu=20435(426us) cyc/f=5907 aud=5028800 sas=4620288 blocks=32185
[P5PSP] Perf @8400F (4X/HD4X): emu=7603us blit=345us ge_gpu=25907(410us) cyc/f=9004 aud=6708800 sas=6163968 blocks=42747
[P5PSP] Perf @9600F (4X/HD4X): emu=7837us blit=962us ge_gpu=28907(1612us) cyc/f=8971 aud=7668800 sas=7045888 blocks=45335
```

### Verified Compatibility on Real PS5 Hardware

| Title | Disc ID | Status | Notes |
| :--- | :--- | :--- | :--- |
| **Naruto Shippuden: Ultimate Ninja Impact (USA)** | `ULUS10582` | **Playable (Native 4× 1080p)** | Full ISO boot, menus, save data load/save, World Map, and 3D Mission 1 gameplay with full ATRAC3+ BGM/voices + SAS SFX, bilinear filtering, alpha-test/blend, and bloom `TRXKICK` at locked framerate. |
| **God of War: Ghost of Sparta (USA)** | `UCUS98737` | **Boots / In-Progress** | Multi-section PRX relocs, FPL pools, `sceIoChdir`, and `disc0:` dir enumeration working; boots cleanly with 0 faults (`FLT=0`). Next target for full-speed optimization (`DiscCache` 2 GiB cap + per-frame flush reduction). |
| **P5BREW (Built-In Clean-Room Homebrew Demo)** | `P5BREW` | **100% Working** | Bundled clean-room MIPS32 PSP `EBOOT.PBP` verifying CPU, GE, display, input, and HLE end-to-end. |

---

## System Architecture

```mermaid
flowchart TB
    subgraph Shell["Console OS Launcher (60 fps PS5 + PSP XMB Fusion)"]
        UI["UiShell + AA Vector Font + Procedural SFX + SND0.AT3 Hover Music"]
        CFG["Per-Game Configs + sceUtilitySavedata + USB Backup/Import"]
    end

    subgraph Core["Clean-Room PSP Core (C++20, Zero Heap Hot Paths)"]
        LDR["ISO9660 / CSO (DEFLATE) / PBP / PRX + KIRK AES/CMAC/SHA-1 + ~PSP/PGD + DiscCache"]
        CPU["Allegrex MIPS32r2 + COP1 FPU + VFPU<br/>4-Way Set-Associative Threaded Block Cache (32,768 Slots) + Fastmem"]
        HLE["PSP HLE Kernel (232+ NIDs)<br/>Threads, Semas, EventFlags, FPL/VPL, Callbacks, umd0:/disc0:/ms0:"]
        GE["PSP Graphics Engine (GE)<br/>3D Transform/Lighting/Skinning/Clipping + Deferred Primitive Queue"]
        AUD["Clean-Room Audio<br/>sceSasCore (32-Voice VAG ADPCM/ADSR) + sceAtrac3plus (MDCT/QMF)"]
    end

    subgraph PS5["PS5 FW 13.60 Hardware Runtime (Zen 2 + Oberon RDNA2 gfx1013)"]
        GPU["Bare-Metal RDNA2 Compute Runtime (AGC DCB + 4 Wave32 Kernels)<br/>HW GE Tile Rasterizer (1x/1.5x/2x/4x) + 1080p XMB Backdrop + Zero-Copy Presenter"]
        POOL["6-Lane Zen 2 Worker Pool (scePthread + Parallel clflushopt)"]
        VOUT["libSceVideoOut (1920x1080 RGBA8 4x4 RDNA2 Macro-Tiled)"]
        AOUT["libSceAudioOut (48 kHz S16 Stereo, 4-Tap Catmull-Rom Cubic SRC + Limiter)"]
        PAD["libScePad (DualSense Mapping, Right-Stick Remap, SFX Haptics, Dynamic Lightbar)"]
    end

    Shell --> Core
    LDR --> CPU
    CPU <--> HLE
    HLE --> GE
    HLE --> AUD
    GE --> GPU
    GE -. "Host / Fallback (AVX2 16-Strip)" .-> POOL
    GPU --> VOUT
    AUD --> AOUT
    PAD --> HLE
    PAD --> Shell
```

---

## Subsystems Implemented

### 1. Allegrex MIPS32r2 CPU, COP1 FPU & VFPU
- Full Allegrex interpreter paired with a **4-way set-associative threaded block cache** (`8,192 × 4 = 32,768` slots, Fibonacci hashing) featuring direct block chaining (`link_taken` / `link_fallthrough`), fastmem page-table dispatch, and inline execution of hot COP1 FPU ops, `BC1*` branches, `LV.S`/`SV.S`, and VFPU ops (`0x12/18/19/1B/34/35/36/37/3C/3D/3E`).
- Accurate VFPU vector/matrix/prefix engine (`VTFM`, `VSQRT`, `VSUB`, unaligned `LVL.Q`/`LVR.Q`/`SVL.Q`/`SVR.Q`) verified by unit tests and 3D camera transforms.
- Clean-room `libm`-free math library ([float_math.hpp](src/core/cpu/float_math.hpp)) so PS5 `eboot.bin` has **zero** external math library imports.

### 2. Retail Loaders, Clean-Room KIRK Crypto & Zero-Wait `DiscCache`
- **Loaders:** ISO9660, CSO (clean-room RFC 1951 DEFLATE), EBOOT.PBP, `PARAM.SFO`, static ELF, and multi-section relocatable PSP PRX (Type-A/B) with stub patching.
- **Crypto:** Clean-room KIRK engine (AES-CBC, CMAC, SHA-1), `~PSP` encrypted PRX decryptor (`sce`/`sce_lbn`), and transparent streaming `PGD` (`PSP_O_ENCRYPT`) decryption.
- **Storage:** Demand-paged full-ISO `DiscCache` in PS5 Direct Memory (up to 1.5 GiB, 64 KiB chunks) with automatic 64 MiB 4-way LRU cache fallback for larger UMDs.

### 3. PSP HLE Kernel & Save Data Persistence (`M2`)
- Cooperative thread scheduler, semaphores, event flags, mutexes/lwmutexes, FPL/VPL memory pools, callbacks, alarms, VBlank & GE finish callbacks, `$k0` TLS, `umd0:` raw sectors, `disc0:` directory enumeration + `sceIoChdir`, and **232+ bound NIDs**.
- Host-backed `ms0:/` storage under PS5 `/download0` with atomic writes (`temp + sceKernelFsync + sceKernelRename`) and path-traversal protection.
- Full `sceUtilitySavedata` lifecycle (`LOAD`, `SAVE`, `AUTOLOAD`, `AUTOSAVE`, `LIST*`, `FILES`, `SIZES`, `DELETE`), versioned CRC32-validated per-game configs (`config/<DISC_ID>.cfg`), and USB/memstick save export & import.

### 4. PS5 RDNA2 (`gfx1013`) Hardware GPU Backend (`M5.1`–`M5.3b`)
- Direct bare-metal AGC command-buffer (`sceAgcInit` / `sceAgcDriverSubmitDcb` / `sceAgcSuspendPoint`) compute runtime with 8-dword GFX10 `IT_RELEASE_MEM` EOP fences and unified-memory (`WB_ONION` / `kProtCpuGpuRw`) zero-copy access to PSP textures, CLUT snapshots, and framebuffers.
- **4 offline-compiled LLVM 21 `amdgcn-amd-amdhsa -mcpu=gfx1013` Wave32 compute kernels** ([p5psp_rdna2_kernels.cl](ps5/shaders/p5psp_rdna2_kernels.cl) → [build_shaders.py](ps5/tools/build_shaders.py)):
  1. `xmb_backdrop_1080p` — 1080p crossfading `PIC1.PNG` + vignette + animated PSP XMB silk waves (`~0.45 ms`).
  2. `blit_linear_to_ps5_tiled` — 1080p linear RGBA8888 → PS5 VideoOut 4×4 RDNA2 macro-tiled blitter (`~0.32 ms`).
  3. `psp_present_upscale_tiled` — Zero-copy PSP HD framebuffer → 1080p VideoOut presenter with optional bilinear filtering, CRT scanlines, and 3× viewport-only HUD mode.
  4. `ge_rasterize_hd_tiles` — Full 8×8 LDS-binned hardware PSP GE rasterizer supporting **1× (`480×272`), 1.5× (`720×408`), 2× (`960×544`), and native 4× (`1920×1088`)** with full-frame batching, T4/T8/T16/T32 CLUT, RGB565/RGBA5551/RGBA4444/RGBA8888, DXT1/3/5, swizzled/linear addressing, bilinear filtering, perspective-correct 3D triangles, Z-test, alpha-test, all PSP blend equations, and lossless HD `TRXKICK` bloom save/restore.
- Automated build-time **GFX1013 alignment audit** in [build_shaders.py](ps5/tools/build_shaders.py) guaranteeing zero unaligned 16/32-bit loads.
- Fallback **16-strip parallel AVX2 software HD rasterizer** for macOS/Linux host testing and verification.

### 5. Clean-Room Audio Engine (`sceSasCore` + `sceAtrac3plus`)
- **`sceSasCore`:** 32-voice VAG ADPCM (with exact loop/end flag handling) + raw PCM + ADSR envelopes + SWAR bilinear pitch resampling.
- **`sceAtrac3plus`:** Full clean-room Sony ATRAC3+ decoder (RIFF/WAV + `fact`/`smpl` loop tags, resident + circular streaming buffer refill, joint-stereo, tonal synthesis, IMDCT, QMF filterbank) verified at **`+1.000000` Pearson correlation** against FFmpeg reference WAVs.
- **Output Polish (`M6`):** Lock-free stereo ring drained by a dedicated `P5PSP_Audio` thread into `libSceAudioOut` (`48 kHz` S16 stereo, grain `256`) with **4-tap Catmull-Rom cubic SRC** (`44.1 → 48 kHz`), C1-smooth fixed-point **soft-clip limiter**, and optional **Cubic + Wide** M/S stereo widening.

### 6. Console OS Launcher (`P5PSP PRO`) & DualSense Pro Integration (`M3`, `M6`, `UI-1`–`3`)
- Clean-room 60 fps PS5 + PSP XMB Fusion Home Shell ([ui_shell.cpp](src/ui/ui_shell.cpp)) with anti-aliased proportional vector font, clean-room zero-heap PNG decoder extracting `ICON0.PNG` (`144×80`) and `PIC1.PNG` (`480×272`) from ISOs/PBPs, procedural stereo-panned UI soundscape, and live `SND0.AT3` hover theme music.
- Four Console Hubs (`GAMES`, `SAVES & STATES`, `MULTIPLAYER`, `SYSTEM`), per-game slide-in settings drawer, right-stick camera remapping (`Off`, `D-Pad Camera`, `Face Camera`, `Swap Sticks`), left-stick deadzone rescaling, audio-driven DualSense haptics (`scePadSetVibration`), dynamic DualSense lightbar (`scePadSetLightBar`), and in-game **Touchpad** quick pause overlay.

---

## PS5 Controls

### Console OS Launcher (`P5PSP PRO`)
- **L1 / R1:** Switch Console Hubs (**`GAMES`** ↔ **`SAVES & STATES`** ↔ **`MULTIPLAYER`** ↔ **`SYSTEM`**).
- **D-Pad / Left Stick:** Browse the `ICON0.PNG` game carousel (crossfades `PIC1.PNG` backdrops + streams `SND0.AT3` hover music) or move down to the action bar (`PLAY GAME`, `SETTINGS`, `FAVORITE`, `RESCAN`).
- **Cross (`X`):** Launch selected game or activate focused control.
- **Options:** Open the per-game Settings Drawer (`Resolution`, `Display Zoom`, `Right Stick Camera`, `DualSense SFX Rumble`, `Audio Filter` — auto-saved per `DISC_ID`).
- **Square / Triangle:** Toggle Favorite / Rescan (`GAMES`), or Export / Import Saves (`SAVES & STATES`).

### In-Game Controls
- **Standard PSP Mapping:** D-Pad, Left Stick (deadzone-rescaled), Cross/Circle/Square/Triangle, L1/L2 → L, R1/R2 → R, Options → Start, **`L2 + Options` → Select**.
- **Right Stick:** Configurable per-game (`Off`, `D-Pad Camera`, `Face Camera`, `Swap Sticks`).
- **Touchpad:** Open **PSP Pro Quick Pause Overlay** (live-switch Resolution, Display Zoom, Right-Stick Camera, Rumble %, Audio Filter, Export Saves, or Return to Launcher).
- **R3:** Toggle `4× Fullscreen (1920×1080)` ↔ `3× Centered + Performance HUD` (auto-saved per game).
- **L3:** Cycle render resolution (`HD 1.5X` → `HD 2X` → `HD 4X 1080p` → `1X PARALLEL`, auto-saved per game).
- **L3 + R3** or **L1 + R1 + Options:** Instant return to the P5PSP Console OS launcher.

---

## Build, Test, Package & Deploy

### 1. Host Build & Unit Tests (macOS / Linux)
Always configure host builds with **`-DCMAKE_BUILD_TYPE=Release`** (unoptimized `-O0` builds are ~10× slower and misleading for profiling):
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/p5psp_tests
ctest --test-dir build --output-on-failure
```
Current suite: **48/48 unit tests passing** (`p5psp_unit_tests` + `p5psp_ps5_param_validation`).

Headless CLI runner (for local game boot testing & PPM frame dumps):
```bash
./build/p5psp_cli "/path/to/game.iso" 300 frame300.ppm
```

### 2. Recompiling PS5 RDNA2 Compute Shaders (when editing `.cl` kernels)
Requires OrbStack Ubuntu VM (`orb -m ubuntu`) with LLVM 21 AMDGPU target:
```bash
python3 ps5/tools/build_shaders.py
```
Compiles [p5psp_rdna2_kernels.cl](ps5/shaders/p5psp_rdna2_kernels.cl) to `gfx1013` Wave32 ISA, runs the automatic unaligned-access audit, and regenerates [ps5_rdna2_shaders.hpp](src/platform/ps5/ps5_rdna2_shaders.hpp).

### 3. PS5 Cross-Build & Packaging
Requires OrbStack Ubuntu VM + local `.deps/ps5-payload-sdk` and `.deps/boilerplate` (excluded from git):
```bash
./ps5/tools/build_ps5.sh
./ps5/tools/package_ps5.sh ffpfsc
```
Outputs (all git-ignored):
- Standalone PS5 title folder: `dist/PPSA99201/` (`eboot.bin`, `sce_sys/param.json`, `sce_sys/icon0.png`, `sce_module/libc.prx`, built-in `memstick/PSP/GAME/P5BREW/EBOOT.PBP`)
- Compressed PS5 PFS image: `dist/PPSA99201.ffpfsc`
- Intermediate PIE ELF (for symbol auditing): `build-ps5-pkg/llvm-pie.elf`

### 4. Mandatory PS5 Symbol Audit (Verify 0 `libm` Symbols)
PS5 `eboot.bin` does **not** link `libm` — any accidental `sinf`/`cosf`/`sqrtf`/`floorf`/`ceilf`/`powf` import will crash on startup:
```bash
orb -m ubuntu nm -Du build-ps5-pkg/llvm-pie.elf
```
Confirm only sanctioned `libc.prx`, `libkernel`, `SceAgcDriver`, `ScePad`, `SceUserService`, `SceAudioOut`, `SceVideoOut`, and `SceSystemService` symbols appear — **zero math library symbols**.

### 5. Deploy to PS5 Over FTP & Stream Live klog
```bash
# Deploy updated PPSA99201 (preserves /data/homebrew/PPSA99201/memstick/ISO/)
./ps5/tools/deploy.sh --host <PS5_IP>

# Upload a PSP ISO / CSO / PBP into the console's memstick directory
./ps5/tools/push_game.sh --host <PS5_IP> "/path/to/game.iso"

# Stream live PS5 kernel + [P5PSP] telemetry (klogsrv TCP port 3232)
./ps5/tools/klog.sh <PS5_IP>
```
See [docs/PS5_NETWORK_SETUP.md](docs/PS5_NETWORK_SETUP.md) for the complete PS5 FW 13.60 payload chain (`Relapse` → `elfldr:9021` → `kstuff-ng` + `ShadowMountPlus:10101` + `ftpsrv:2121` + `klogsrv:3232` + optional `ps5debug-NG:744/755`).

---

## Hard PS5 Engineering Constraints & Technical Notes

Read these before modifying any hot subsystem so already-solved hardware quirks are never reintroduced:

1. **Zero `libm` imports on PS5:** Never call `<cmath>` functions that lower to external `libm` symbols inside `src/`. Use [src/core/cpu/float_math.hpp](src/core/cpu/float_math.hpp) (`p5psp::core::fmath::*`).
2. **Strict compiler flags:** All targets build with `-std=c++20 -Wall -Wextra -Wpedantic -Werror`. PS5 builds additionally enforce `-O3 -march=znver2 -fno-exceptions -fno-rtti`.
3. **Zero dynamic heap in core/PS5 hot paths:** Allocate large structures in BSS or via `p5psp::platform::allocate_guest_memory()` (CPU-cached `WB_ONION` direct memory mapped with `0x33` CPU+GPU RW permissions).
4. **Trivially destructible global BSS objects:** Clean-room `libc.prx` does not export `__cxa_atexit`. Keep global/file-scope BSS types trivially destructible and clean up via explicit `close()` or local RAII guards.
5. **PS5 JIT is sandbox-blocked:** `sceKernelJitCreateSharedMemory` returns `0x80020001` under the native BigApp sandbox on FW 13.60; CPU performance relies on the 4-way threaded block cache + fastmem + inline FPU/VFPU execution.
6. **PS5 RDNA2 (`gfx1013`) strict load alignment:** `global_load_ushort` / `global_load_dword` silently mask low address bits if issued at misaligned offsets. Keep `GpuHdPrim` metadata packed in 4-byte-aligned `u32` words (`meta0`, `meta1`, `clear_z_and_tl`) — enforced automatically by [build_shaders.py](ps5/tools/build_shaders.py).
7. **PS5 VideoOut 1080p 4×4 macro-tiling:** `ps5_tiled_dword_offset(x, y)` matches the exact 64 KiB macro-tile XOR swizzle (`y_xor` bitmask `0x70 / 0xF00 / 0x1000 / 0x4000`).
8. **D-cache vs. I-cache (`CACHE` opcode `0x2F`):** Only I-cache invalidations (`rt == 0x04 / 0x08 / 0x0A`) flush the block cache; D-cache ops compile to `MicroOp::Nop` to prevent block-cache thrashing.
9. **Lossless HD `TRXKICK` bloom pattern:** `execute_trx_kick()` automatically box-downsamples HD→RAM copies (so games reading back framebuffer tiles for bloom see real pixels) and caches up to 2 small (`≤64×64` PSP) blocks for lossless HD restoration on RAM→HD writes.

---

## Repository Map

```text
CMakeLists.txt                               # Unified Host & PS5 CMake build (-O3 -march=znver2 on PS5)
docs/
  PS5_NETWORK_SETUP.md                       # PS5 FW 13.60 payload chain, FTP, klog & ShadowMountPlus guide
ps5/
  memstick/PSP/GAME/P5BREW/EBOOT.PBP         # Built-in clean-room PSP homebrew test binary
  samples/p5brew/                            # Clean-room MIPS32 source & linker script for P5BREW
  sce_sys/{param.json,icon0.png}             # PPSA99201 title metadata & icon
  shaders/p5psp_rdna2_kernels.cl             # 4 clean-room OpenCL C kernels for PS5 RDNA2 (gfx1013)
  tools/
    build_shaders.py                         # Compiles .cl -> gfx1013 Wave32 ISA + alignment audit
    build_ps5.sh                             # Cross-compiles core + platform via OrbStack + ps5-payload-sdk
    package_ps5.sh                           # Links standalone PS5 eboot.bin & packages .ffpfsc
    deploy.sh                                # Atomic FTP deploy to /data/homebrew/PPSA99201/
    push_game.sh                             # Uploads PSP ISO/CSO/PBP to PS5 memstick
    klog.sh                                  # Live PS5 kernel & [P5PSP] telemetry viewer
    build_p5brew.py                          # Rebuilds built-in P5BREW clean-room EBOOT.PBP
    generate_icon.py                         # Generates clean-room PPSA99201 icon0.png
    send_payload.py                          # Sends PS5 .elf payloads over TCP :9021
    validate_param.py                        # Validates ps5/sce_sys/param.json (run in ctest)
    ps5-pie.ld                               # Custom PIE linker script for PS5 eboot.bin
src/
  app/main.cpp                               # Host CLI runner & frame-dump harness
  core/
    memory/psp_memory.{hpp,cpp}              # 32/64 MB PSP RAM, VRAM, scratchpad, mirrors, fastmem table
    cpu/
      cpu_state.hpp                          # Allegrex GPR/FPR/VFPU/COP0 state
      float_math.hpp                         # Clean-room libm-free math (sqrt, sin, cos, floor, ceil, etc.)
      allegrex.{hpp,cpp}                     # Allegrex MIPS32r2 + COP1 FPU + 4-way threaded block cache
      vfpu.cpp                               # PSP VFPU vector/matrix/prefix/unaligned quad-load/store unit
    crypto/kirk_engine.{hpp,cpp}             # Clean-room KIRK (AES-CBC, CMAC, SHA-1)
    config/game_config.{hpp,cpp}             # Versioned CRC32 per-game configs
    loader/
      deflate.{hpp,cpp}                      # Clean-room RFC 1951 DEFLATE (CSO & gzipped PRX)
      disc_cache.{hpp,cpp}                   # Full-ISO DMEM / 64 MiB LRU zero-wait UMD cache
      prx_decryptor.{hpp,cpp}                # ~PSP encrypted PRX & PGD streaming decryptor
      pbp_loader.{hpp,cpp}                   # EBOOT.PBP + PARAM.SFO parser
      png_decoder.{hpp,cpp}                  # Clean-room zero-heap PNG decoder (ICON0/PIC1)
      elf_loader.{hpp,cpp}                   # Static ELF & multi-section PSP PRX loader + stub patcher
      iso_loader.{hpp,cpp}                   # ISO9660 & CSO reader + directory enumeration
    gpu/psp_ge.{hpp,cpp}                     # PSP GE command processor, deferred queue & AVX2 HD fallback
    audio/
      psp_sas.{hpp,cpp}                      # sceSasCore 32-voice VAG ADPCM + PCM + ADSR synthesizer
      psp_atrac3plus.{hpp,cpp}               # Clean-room Sony ATRAC3+ bitstream/IMDCT/QMF decoder
      psp_atrac3plus_tables.hpp              # ATRAC3+ VLC/dequant/window lookup tables
    hle/psp_hle.{hpp,cpp}                    # PSP HLE kernel (threads, sync, FPL, IO, GE, display, audio, savedata)
  ui/
    ui_anim.hpp                              # Smooth spring/ease animation primitives
    ui_canvas.{hpp,cpp}                      # Clean-room 2D GUI canvas & XMB waves
    ui_font.{hpp,cpp}                        # Anti-aliased proportional vector font atlas
    ui_sfx.{hpp,cpp}                         # Procedural UI soundscape & SND0.AT3 hover music
    ui_shell.{hpp,cpp}                       # 60 fps PS5 + PSP XMB Console OS launcher
  platform/
    pal.{hpp,cpp}                            # Host/PS5 PAL: DMEM, files, pad, 48 kHz audio ring, worker pool
    ps5/
      ps5_gpu_probe.{hpp,cpp}                # PS5 FW 13.60 RDNA2 AGC/CP/CS64 bring-up probe
      ps5_rdna2_gpu.{hpp,cpp}                # Persistent RDNA2 gfx1013 Wave32 compute GPU runtime
      ps5_rdna2_shaders.hpp                  # Auto-generated gfx1013 Wave32 ISA + AMDHSA descriptors
      ps5_video_smoke.cpp                    # PS5 standalone launcher, live HLE loop & VideoOut presenter
tests/
  test_main.cpp                              # Zero-dependency test runner (48 tests)
  test_harness.hpp                           # Assertion macros
  test_memory.cpp                            # Memory map, mirrors, 32/64 MB bounds
  test_allegrex.cpp                          # ALU, branches, FPU, 4-way block cache, FPU/VFPU equivalence
  test_vfpu.cpp                              # VFPU vectors, matrices, prefixes, trig, quad loads/stores
  test_loaders.cpp                           # PBP, SFO, ELF/PRX, ISO/CSO, KIRK, PGD, PRX, PNG decryption
  test_hle.cpp                               # HLE kernel, P5BREW EBOOT, audio/SAS/ATRAC3+, worker pool, HD GE
  test_ui.cpp                                # UI font atlas, procedural SFX, Console OS shell, RDNA2 shader meta
```

---

## Roadmap

### Completed
- [x] **Phase 1–4:** Core Allegrex + VFPU + 4-way block cache, KIRK/`~PSP`/`PGD` decryption, `sceSasCore` + `sceAtrac3plus` audio, 6-lane Zen 2 worker pool, and 3D gameplay verification.
- [x] **M1:** Zero-wait `DiscCache`, async GE pool, adaptive 2-VBlank pacing, AVX2 raster kernels, multi-scale HD (`1×`/`1.5×`/`2×`).
- [x] **M2:** Atomic `/download0` storage, host-backed `ms0:/`, full `sceUtilitySavedata`, CRC32 per-game configs, USB export/import.
- [x] **M3:** DualSense right-stick camera remap, audio-driven haptics, dynamic lightbar, Touchpad Pro Pause Overlay.
- [x] **M5.1–M5.3b:** PS5 FW 13.60 bare-metal RDNA2 (`gfx1013`) Wave32 compute runtime, 1080p XMB backdrop, zero-copy presenter, full-frame hardware GE tile rasterizer, native **4× (`1920×1088`) 1080p**, and GFX1013 alignment audit.
- [x] **M6 & Console OS UI-1–3:** Clean-room PNG cover art (`ICON0`/`PIC1`), 60 fps PS5 + XMB Home Shell, procedural UI SFX + `SND0.AT3` hover music, 4-tap Catmull-Rom cubic SRC, soft-clip limiter, and M/S stereo widening.

### Next Up
- [ ] **God of War: Ghost of Sparta Full-Speed Optimization:** Bump PS5 `DiscCache` full-RAM cap to 2 GiB (covers `1666 MiB` UMDs), reduce mid-frame GE flushes, and profile boot/render CPU hotspots.
- [ ] **M4 — Save States, Live Rewind & CWCheat:** Instant save states, 256 MiB live rewind ring buffer, and CWCheat / 60 fps patch engine.
- [ ] **M7 — Retail Media & Compatibility Harness:** Clean-room `sceMp3` / `sceMpeg` FMV video playback and automated `--compat-report` suite.

---

## Clean-Room & Legal Notice

P5PSP is an independent, clean-room research and preservation project. This repository contains **zero** Sony proprietary code, firmware dumps, BIOS files, cryptographic keys, or retail game images. Users must supply their own legally obtained PSP homebrew or UMD backups.
