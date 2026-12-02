# P5PSP — Clean-Room PSP Emulator for PlayStation 5 (FW 13.60) & Host

**P5PSP** is a clean-room PlayStation Portable (PSP) emulator written from scratch in **C++20** (zero third-party emulator code, zero copyrighted Sony binaries/keys in-repo).

It targets two platforms from a single core codebase:
1. **PlayStation 5 (Firmware 13.60 jailbreak)** — standalone home-screen title (`PPSA99201`), deployable via FTP to `/data/homebrew/PPSA99201/` (`kstuff-ng` / `etaHEN` / `ShadowMountPlus`) and packageable as `.ffpfsc`.
2. **macOS / Linux Host** — fast local unit testing (`47/47` tests), retail game headless benchmarking, and visual frame-dump verification.

---

## Current Status & Live PS5 Hardware Benchmark

**Latest verified retail title on PS5 hardware:** *Naruto Shippuden: Ultimate Ninja Impact (USA)* (`ULUS10582`) — boots from ISO, plays menus, World Map, and **3D Mission 1 gameplay** with full audio (BGM + character voices + SFX) and crisp **2× HD (`960×544` RGBA8888 + bilinear textures)** rendering.

### What Is Working Today
- **Allegrex MIPS32r2 CPU + COP1 FPU + VFPU:** Full interpreter + **4-way set-associative threaded block cache** (`8,192 × 4 = 32,768` slots) with fastmem page tables, block chaining, inline COP1 FPU/BC1*/`LV.S`/`SV.S`/`VfpuOp`, and D-cache non-flushing.
- **Retail Loaders & Crypto:** ISO9660 + CSO (clean-room DEFLATE), PBP + `PARAM.SFO`, relocatable PSP PRX/ELF loader, clean-room **KIRK Engine** (AES-CBC/CMAC/SHA-1), `~PSP` encrypted PRX decryptor (`sce`/`sce_lbn`), and transparent `PGD` (`PSP_O_ENCRYPT`) streaming decryption.
- **PSP HLE Kernel:** Cooperative thread scheduler, semaphores, event flags, mutexes/lwmutexes, callbacks, alarms, VBlank/GE finish callbacks, `$k0` TLS, `umd0:` raw sector I/O, `disc0:`/`ms0:` file I/O, `sceCtrl` DualSense mapping, and 232+ NID bindings.
- **Graphics Engine (GE) & Multi-Scale Parallel HD Renderer:** Full 2D + 3D transform/lighting/skinning/clipping/Z-buffer/CLUT/DXT1-3-5/alpha-test/alpha-blend/TRXKICK pipeline + **16-strip parallel deferred rasterizer** supporting runtime **`1.5×` (`720×408`, PS5 default)**, **`2×` (`960×544`)**, and **`1×` (`480×272`)** scales with SWAR 4-tap bilinear texture filtering (`TFLT 0xC6`), exact convex scanline clipping, 8-pixel perspective-subdivided 3D spans, fast direct-format (`RGBA5551`) fullscreen bloom/post-processing, and lossless HD `TRXKICK` save/restore.
- **Audio Pipeline (48 kHz S16 Stereo via `libSceAudioOut`):** Clean-room **`sceSasCore`** (32-voice VAG ADPCM + PCM + ADSR) AND clean-room **`sceAtrac3plus`** (Sony ATRAC3+ stereo/mono BGM & voice decoder, verified `+1.000000` Pearson correlation vs FFmpeg reference WAVs), mixed + resampled (`44.1 kHz → 48 kHz`) into a lock-free ring drained by a dedicated `P5PSP_Audio` thread.
- **PS5 Multi-Core Runtime:** 6 Zen 2 worker lanes (`1` main + `5` workers via `scePthreadCreate` + `scePthreadMutex*`/`scePthreadCond*`) driving both GE rasterization and parallel RDNA2 tiled blitting (`960×544 → 1920×1080` and `960×544 → 1440×816`) + parallel `clflush`.

### Latest Measured PS5 Hardware Telemetry (Mission 1 — `4X/HD2X`)
From real PS5 FW 13.60 klog (`PPSA99201`, `-O3 -march=znver2`):
```text
[P5PSP] Runtime: worker_lanes=6 hd2x=1 (9964 KiB)
[P5PSP] Perf @13500F (4X/HD2X): emu=13474us blit=241us cyc/f=8573 aud=10788800 sas=9912320 blocks=50659
[P5PSP] Perf @16500F (4X/HD2X): emu=13530us blit=240us cyc/f=8573 aud=13188800 sas=12117504 blocks=50659
```
- **Blitter:** `240 us` (**0.24 ms**, down from `2.50 ms` — **10.4× faster**).
- **Block cache:** `blocks=50659` completely **flat (`+0/frame`)** — zero cache thrashing.
- **Why Mission 1 is still slightly choppy (exact diagnosis — see Next Priorities below):**
  - *Naruto* is a 30 fps game that alternates **EVEN frames** (`~390k` CPU cycles, `0` GE lists, **~1.5 ms** on PS5) and **ODD frames** (`~8.6k` CPU cycles, `1` GE list with `~2,810` 3D prims + 5 fullscreen bloom passes, **~25.5 ms** in software 2× HD on PS5).
  - The smoothed average is `(1.5 + 25.5) / 2 ≈ 13.5 ms`, **but** because the ODD software-GE frame (`~25.5 ms`) exceeds a single `16.67 ms` VBlank (`sceVideoOutWaitVblank`), the cadence slips from `1+1 = 2` VBlanks (**30 fps**) to `1+2 = 3` VBlanks (**20 fps uneven judder**).
  - Visual sharpness/pixelation in Mission 1 is fixed (`HD2X` `960×544` + bilinear); the remaining goal is getting that ODD GE frame under `16.67 ms` on PS5 (or offloading GE to the PS5 RDNA2 GPU).

---

## Immediate Next Priorities (Pickup Guide for Developers & AI)

Pick up directly from here to eliminate the remaining Mission 1 choppiness and expand compatibility:

1. **P0 — Drop ODD 3D GE Frame Below `16.67 ms` on PS5 (Locked 30/60 fps)**
   - **Done (`M1`) — Zero-Wait UMD (`DiscCache`):** Demand-paged full-ISO PS5 Direct Memory cache (up to 1.5 GiB, 64 KiB chunks) with automatic 64 MiB 4-way LRU fallback (`src/core/loader/disc_cache.{hpp,cpp}`).
   - **Done (`M1`) — Async GE Worker Pool + Adaptive 2-VBlank Frame Pacing:** `parallel_for_async`/`parallel_wait` overlap GE rasterization with guest CPU work, and adaptive 2-VBlank catch-up locks 30 fps games (`ODD + EVEN <= 33.33 ms`) to exact 2-VBlank cadence without tearing.
   - **Done (`M1`) — Zen 2 AVX2 SIMD Rasterizer Kernels:** `#if defined(__AVX2__)` 8-pixel clear rects, 4-pixel standard/additive bloom sprites, and 8-pixel early-Z rejection for 3D spans in `src/core/gpu/psp_ge.cpp`.
   - **Done (`M1`) — Parallel `1.5×` (`720×408`) & Parallel `1×` (`480×272`) Deferred Modes:** Implemented via `PspGe::set_hd_scale(num, den)` + parallel 16-strip RDNA2 tiled blitters (`HD 1.5X` is now the PS5 default; cycle `HD 1.5X -> HD 2X -> 1X PARALLEL` with `Circle` in launcher or `L3` in-game). Ready to measure on PS5 hardware.
   - **Next (`M5`) — PS5 RDNA2 GPU Hardware GE Backend:** Probe `libSceGLSlimVSH.so` / `libSceAgc.so` on FW 13.60 to unlock native `1080p`/`4K` (`< 1 ms` frames).
2. **Done (`M2`) — Save Data Persistence (`sceUtilitySavedata`), Host-Backed `ms0:` & Per-Game Configs**
   - Atomic `/download0` storage (`write_file_atomic` via temp + `sceKernelFsync` + `sceKernelRename`), host-backed `ms0:/` file & directory I/O with path-traversal protection, full `sceUtilitySavedata` lifecycle (`LOAD`, `SAVE`, `AUTOLOAD`, `AUTOSAVE`, `LIST*`, `FILES`, `SIZES`, `DELETE`), versioned CRC32-validated per-game configs (`config/<DISC_ID>.cfg`), and launcher **L1 Export / R1 Import** backup to `/mnt/usb0/P5PSP_BACKUP/` (or memstick fallback).
3. **Done (`M3`) — DualSense Pro Controls, Haptics, Lightbar & Touchpad Quick Pause Overlay**
   - Right-stick camera remapping (`Off`, `D-Pad Camera`, `Face Camera`, `Swap Sticks`) + left-stick deadzone rescaling, audio-driven DualSense rumble (`scePadSetVibration`) & state lightbar (`scePadSetLightBar`: Blue launcher, Emerald in-game with SFX hit pulses, Purple pause overlay), and in-game **Touchpad** quick pause overlay (`L2 + Options` sends PSP `Select`).
4. **Done (`M6`) — PS5-Native Cover-Art Launcher & Audio Polish**
   - Clean-room zero-heap PNG decoder ([src/core/loader/png_decoder.{hpp,cpp}](src/core/loader/png_decoder.cpp)) extracting `ICON0.PNG` (`144×80`) and `PIC1.PNG` (`480×272`) from ISOs and PBPs; 16-strip parallel bilinear `1920×1080` `PIC1.PNG` backdrops with translucent glass cards, `2×` cover showcase, and `[SAVE]`/`[CFG]`/`[PIC1]` badges; **4-tap Catmull-Rom cubic SRC** (`44.1 → 48 kHz`), C1-smooth fixed-point **soft-clip limiter**, and optional **Cubic + Wide** M/S stereo widening selectable live in the Touchpad Pro Menu.
5. **Next (`M4` / `M5` / `M7`) — Save States + Rewind + CWCheat (`M4`), PS5 RDNA2 GPU Probe & Backend (`M5`), Retail Media & Compat Harness (`M7`)**
   - Instant save states & 256 MiB live rewind ring, CWCheat / 60 FPS patch engine, isolated FW 13.60 `libSceGLSlimVSH`/`libSceAgc` GPU probe for native `1080p`/`4K`, and `sceMp3`/`sceMpeg` FMV + `--compat-report`.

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
Current suite: **47/47 tests passing** (`p5psp_unit_tests` + `p5psp_ps5_param_validation`).

### 2. PS5 Cross-Build & Packaging (requires OrbStack Ubuntu VM + `.deps/ps5-payload-sdk`)
```bash
./ps5/tools/build_ps5.sh
./ps5/tools/package_ps5.sh ffpfsc
```
Outputs:
- Standalone title folder: `dist/PPSA99201/` (`eboot.bin`, `sce_sys/param.json`, `sce_sys/icon0.png`, `sce_module/libc.prx`, built-in `memstick/PSP/GAME/P5BREW/EBOOT.PBP`)
- Compressed PS5 image: `dist/PPSA99201.ffpfsc`
- Intermediate linked ELF (for symbol auditing): `build-ps5-pkg/llvm-pie.elf`

### 3. Mandatory PS5 Symbol Audit (Verify 0 `libm` Symbols!)
PS5 `eboot.bin` does **not** link `libm` — any accidental `sinf`/`cosf`/`sqrtf`/`floorf`/`ceilf`/`powf` import will crash on PS5 startup. Always audit after changes:
```bash
orb -m ubuntu nm -Du build-ps5-pkg/llvm-pie.elf
```
Confirm only sanctioned `libc.prx`, `libkernel` (`sceKernel*`, `scePthread*`), `ScePad`, `SceUserService`, `SceAudioOut`, `SceVideoOut`, and `SceSystemService` symbols appear — **zero math library symbols**.

### 4. Deploy to PS5 over FTP & Capture Live klog
```bash
# Deploy updated PPSA99201 (preserves /data/homebrew/PPSA99201/memstick/ISO/)
./ps5/tools/deploy.sh --host 192.168.12.173

# Optional: push a PSP ISO/CSO/PBP into the console's memstick directory
./ps5/tools/push_game.sh --host 192.168.12.173 "/path/to/game.iso"

# Stream live PS5 kernel + [P5PSP] logs (klogsrv TCP port 3232)
./ps5/tools/klog.sh 192.168.12.173
```
See [docs/PS5_NETWORK_SETUP.md](docs/PS5_NETWORK_SETUP.md) for the full PS5 FW 13.60 payload boot chain (`Relapse` → `elfldr:9021` → `kstuff-ng` + `ShadowMountPlus:10101` + `ftpsrv:2121` + `klogsrv:3232` + optional `ps5debug-NG:744/755`).

### Dev Environment & Retail Test Setup
- **Host machine:** macOS (Apple Silicon) with **OrbStack Ubuntu VM** (`orb -m ubuntu`) running `llvm-18` / `cmake` / `gmake` for `.deps/ps5-payload-sdk` and `.deps/boilerplate` (FSELF/FFPKG packaging + `imports.txt` symbol whitelist).
- **Test PS5 console:** Firmware `13.60`, LAN IP `192.168.12.173` (FTP `:2121`, klog `:3232`, elfldr `:9021`).
- **Retail test ISO (not in repo):**
  - Host path: `/Users/armet/Documents/psp-games/Naruto Shippuden - Ultimate Ninja Impact (USA) (En,Fr,Es).iso` (`ULUS10582`).
  - Console path: `/data/homebrew/PPSA99201/memstick/ISO/` (already uploaded; `deploy.sh` leaves `memstick/ISO/` intact).

---

## PS5 Controls & Game Paths

### Console OS Launcher (`P5PSP PRO` — PS5 + PSP XMB Fusion)
- **L1 / R1:** Switch Console Hubs (**`GAMES`** ↔ **`SAVES & STATES`** ↔ **`MULTIPLAYER`** ↔ **`SYSTEM`**) with stereo-panned audio whoosh and dynamic DualSense lightbar tint.
- **D-Pad / Left Stick:** Glide across the `ICON0.PNG` game carousel (cross-fades full-bleed `PIC1.PNG` backdrops + streams live `SND0.AT3` hover theme music!) or drop `Down` to the Hero Action Bar (`PLAY GAME`, `SETTINGS`, `FAVORITE`, `RESCAN`).
- **Cross (`X`):** Launch selected game (or activate focused button/setting).
- **Options:** Open the slide-in **Per-Game Settings Drawer** (`Resolution`, `Display Zoom`, `Right Stick Camera`, `DualSense SFX Rumble`, `Audio Filter` — auto-saved per `DISC_ID`).
- **Square:** Toggle Favorite (`GAMES`) or quick Export Saves (`SAVES & STATES`).
- **Triangle:** Rescan game directories (`GAMES`) or quick Import Saves (`SAVES & STATES`).

### In-Game Controls
- **DualSense → PSP:** Standard mapping (D-Pad, Left Stick with deadzone rescaling, Cross/Circle/Square/Triangle, L1/L2 → L, R1/R2 → R, Options → Start, **`L2 + Options` → Select**).
- **Right Stick:** Configurable per-game in the Touchpad menu (`Off`, `D-Pad Camera`, `Face Camera`, `Swap Sticks`).
- **Touchpad:** Open **PSP Pro Quick Pause Overlay** (live-change Resolution, Zoom, Right-Stick Camera, DualSense Rumble %, Audio Filter `Standard / Cubic SRC / Cubic + Wide`, Export Saves & Configs, or Return to Launcher).
- **R3:** Toggle `4X Fullscreen (1920×1080)` ↔ `3X Centered + Performance HUD` (auto-saved per game).
- **L3:** Cycle render mode (`HD 1.5X 720×408` → `HD 2X 960×544` → `1X PARALLEL 480×272`, auto-saved per game).
- **L3 + R3** or **L1 + R1 + Options:** Instant return to P5PSP launcher menu.

---

## Hard Engineering Constraints (Read Before Editing!)

1. **Zero `libm` calls on PS5:** Never use `<cmath>` functions that lower to external `libm` calls (`sinf`, `cosf`, `sqrtf`, `floorf`, `ceilf`, `powf`, `expf`, `logf`, `atan2f`, etc.) inside `src/`. Use the clean-room header [src/core/cpu/float_math.hpp](src/core/cpu/float_math.hpp) (`p5psp::core::fmath::*`).
2. **Compiler flags:** All targets build with `-std=c++20 -Wall -Wextra -Wpedantic -Werror`. PS5 builds additionally enforce **`-O3 -march=znver2 -fno-exceptions -fno-rtti`**.
3. **Zero dynamic heap in core / PS5 hot paths:** Allocate large structures in BSS or via `p5psp::platform::allocate_guest_memory()` (which maps CPU-cached WB_ONION direct memory on PS5).
4. **PS5 JIT is sandbox-blocked:** `sceKernelJitCreateSharedMemory` returns `0x80020001` under the native BigApp sandbox on FW 13.60. Do not rely on RWX JIT code generation; optimize the threaded block cache and SIMD/GPU pipelines instead.
5. **PS5 `libkernel` pthread ABI:** `pthread_t`, `pthread_mutex_t`, and `pthread_cond_t` are opaque `void*` handles on Prospero (`scePthreadMutexInit(&ptr, nullptr, name)` etc.).
6. **Trivially destructible global BSS objects on PS5:** Clean-room `libc.prx` does not export `__cxa_atexit`. Keep global/file-scope BSS types (`PspHleKernel`, `PspGe`, `DiscCache`, etc.) trivially destructible and clean up via explicit `close()` or local RAII scope guards.
7. **Clean-room & IP hygiene:** Never commit or copy Sony proprietary files, BIOS dumps, or retail ISOs into this repository or `dist/PPSA99201/`.

---

## Repository Map

```text
CMakeLists.txt                           # Unified Host & PS5 CMake build (-O3 -march=znver2 on PS5)
docs/
  PS5_NETWORK_SETUP.md                   # PS5 FTP, klog, and ShadowMountPlus workflow
ps5/
  sce_sys/param.json                     # PPSA99201 title metadata
  tools/
    build_ps5.sh                         # Cross-compile core + platform via OrbStack + ps5-payload-sdk
    package_ps5.sh                       # Compile standalone PS5 eboot.bin & package .ffpfsc
    deploy.sh                            # FTP deploy dist/PPSA99201 -> PS5 (preserves memstick/ISO/)
    push_game.sh                         # Upload PSP ISO/CSO/PBP to PS5 memstick
    klog.sh                              # Tail live PS5 kernel & [P5PSP] debug logs
    build_p5brew.py                      # Generates clean-room built-in PSP homebrew demo (P5BREW)
    validate_param.py                    # Validates ps5/sce_sys/param.json (run in ctest)
    ps5-pie.ld                           # Custom PIE linker script for PS5 eboot.bin
src/
  app/
    main.cpp                             # Host CLI runner
  core/
    memory/psp_memory.{hpp,cpp}          # 32/64 MB PSP RAM, VRAM, scratchpad, mirrors, fastmem page table
    cpu/
      cpu_state.hpp                      # Allegrex GPR/FPR/VFPU/COP0 register state
      float_math.hpp                     # Clean-room libm-free math (sqrt, sin, cos, floor, ceil, etc.)
      allegrex.{hpp,cpp}                 # Allegrex MIPS32r2 + COP1 FPU + 4-way threaded block cache
      vfpu.cpp                           # PSP VFPU vector/matrix/prefix/unaligned quad-load/store unit
    crypto/kirk_engine.{hpp,cpp}         # Clean-room KIRK (AES-CBC, CMAC, SHA-1, key vault)
    loader/
      deflate.{hpp,cpp}                  # Clean-room RFC 1951 DEFLATE (for CSO & gzipped PRX)
      prx_decryptor.{hpp,cpp}            # ~PSP encrypted PRX & PGD streaming decryptor
      pbp_loader.{hpp,cpp}               # EBOOT.PBP + PARAM.SFO parser
      elf_loader.{hpp,cpp}               # Static ELF & relocatable PSP PRX Type-A/B loader + stub patcher
      iso_loader.{hpp,cpp}               # ISO9660 & CSO reader
    gpu/psp_ge.{hpp,cpp}                 # PSP GE command processor, 1x & 2x HD (960x544) parallel rasterizer
    audio/
      psp_sas.{hpp,cpp}                  # sceSasCore 32-voice VAG ADPCM + PCM + ADSR synthesizer
      psp_atrac3plus.{hpp,cpp}           # Clean-room Sony ATRAC3+ bitstream/IMDCT/QMF BGM & voice decoder
      psp_atrac3plus_tables.hpp          # ATRAC3+ VLC/dequant/window lookup tables
    hle/psp_hle.{hpp,cpp}                # PSP kernel HLE (threads, sync, IO, GE, display, audio, SAS, ATRAC)
  platform/
    pal.{hpp,cpp}                        # Host/PS5 PAL: DMEM, files, pad, 48kHz audio ring, worker pool
    ps5/ps5_video_smoke.cpp              # PS5 standalone launcher, live HLE loop, RDNA2 tiled blitters
tests/
  test_main.cpp                          # Clean-room test runner (33 unit & integration tests)
  test_harness.hpp                       # Zero-dependency assertion macros
  test_memory.cpp                        # Memory map, mirrors, 32MB/64MB bounds
  test_allegrex.cpp                      # ALU, branches, FPU, 4-way block cache, FPU/VFPU equivalence
  test_vfpu.cpp                          # VFPU vectors, matrices, prefixes, trig, quad loads/stores
  test_loaders.cpp                       # PBP, SFO, ELF/PRX, ISO/CSO, KIRK, PGD, PRX decryption
  test_hle.cpp                           # HLE kernel, P5BREW EBOOT, audio/SAS/ATRAC3+, worker pool, 2x HD GE
```

---

## Completed Milestones Log

1. **Phase 1 — Core Foundation:** PSP memory map (32/64 MB + mirrors + fastmem), Allegrex CPU + COP1 FPU + VFPU, PBP/SFO/ELF/PRX/ISO/CSO loaders, PS5 standalone launcher (`PPSA99201`) with RDNA2 tiled `sceVideoOut` and DualSense input.
2. **Phase 2 — Retail Boot & Crypto:** Clean-room KIRK crypto, `~PSP` encrypted PRX decryption, `PGD` (`PSP_O_ENCRYPT`) transparent streaming decryption, `umd0:` sector I/O, cooperative HLE multithreading, GE finish callbacks, and built-in `P5BREW` homebrew demo.
3. **Phase 3 — Live Audio (SAS + ATRAC3+):** 48 kHz `libSceAudioOut` ring + SRC resampler, clean-room `sceSasCore` (VAG ADPCM + ADSR), and full clean-room `sceAtrac3plus` decoder (stereo BGM + mono character voices, `+1.000000` correlation vs FFmpeg).
4. **Phase 4 — 3D Mission 1 Fixes & Performance/HD Upgrade:**
   - Fixed 3D upside-down viewport/backface culling, VFPU `VTFM`/matrix math, and D-cache/block-cache thrashing.
   - Upgraded to `-O3 -march=znver2`, 4-way block cache with inline COP1 FPU/BC1*/VFPU ops (7× faster Mission 1 CPU frames, `0` block evictions/frame).
   - Built 6-lane Zen 2 worker pool (`scePthreadMutex*`/`scePthreadCond*`), parallel 16-strip **2× HD (`960×544` RGBA8888 + bilinear)** GE renderer with lossless HD `TRXKICK` save/restore & fast direct-color bloom sprites, and `0.24 ms` parallel PS5 2×→1080p blitter.

---

## Deep Technical Reference & Already-Solved Quirks (AI / Developer Handoff)

Read this before modifying any hot subsystem so solved bugs are never reintroduced:

### 1. Allegrex CPU & Threaded Block Cache (`src/core/cpu/allegrex.cpp`, `vfpu.cpp`)
- **Block cache geometry:** 4-way set-associative (`8,192` sets × 4 ways = `32,768` slots, Fibonacci hash `((pc >> 2) * 2654435761u) >> 19`), direct block chaining (`link_taken` / `link_fallthrough` guarded by `generation`), and fastmem page-table dispatch (`memory_.fast_page_table()`).
- **D-cache vs I-cache (`CACHE` opcode `0x2F`):** Only I-cache operations (`rt == 0x04 / 0x08 / 0x0A`) invalidate the block cache; all D-cache ops compile to `MicroOp::Nop`. Flushing on D-cache ops causes catastrophic `+85..500 blocks/frame` thrashing in retail games.
- **Inline FPU & VFPU:** All hot COP1 FPU ops (`ADD.S`, `SUB.S`, `MUL.S`, `DIV.S`, `SQRT.S`, `ABS.S`, `MOV.S`, `NEG.S`, `ROUND/TRUNC/CEIL/FLOOR/CVT`, `C.cond.S`, `MFC1`/`MTC1`/`CFC1`/`CTC1`), chained `BC1F`/`BC1T`/`BC1FL`/`BC1TL`, fastmem `LV.S`/`SV.S`, and inline `VfpuOp` (`0x12/18/19/1B/34/35/36/37/3C/3D/3E`) run inside compiled blocks without exiting to `step()`.
- **VFPU correctness:** `VTFM` matrix-vector multiply, `VSQRT`/`VSUB`, `LVL.Q`/`LVR.Q`/`SVL.Q`/`SVR.Q` unaligned quad loads/stores, and prefix-clear rules are verified both by unit tests (`tests/test_vfpu.cpp`) and Naruto's 3D camera/lookAt math.

### 2. PSP GE & 2× HD Parallel Renderer (`src/core/gpu/psp_ge.hpp`, `psp_ge.cpp`)
- **Backing memory (`HdRenderContext`, `9,964 KiB`):** Caller-owned (allocated via `platform::allocate_guest_memory` WB_ONION DMEM in `ps5_video_smoke.cpp`), containing double-buffered `color[2][960×544]`, `zbuf[960×544]`, `cluts[512][512]`, `trx_save[2][256×256]`, and `prims[16384]`.
- **3D Coordinate & Culling Convention:** PSP uses negative `vp_yscale` (`-136.0f`) with screen-space area winding; `cull_enable_` + `front_face_` (`0=CW`, `1=CCW`) and `CLIP` near-plane clipping are verified upright on Mission 1.
- **Critical `TRXKICK` FB Save/Restore & Bloom Pattern (Naruto Mission 1):**
  - Every 3D frame, Naruto copies `(0,0)-(63,63)` of FB `0x04000000` → RAM `0x09C36140` (`TRXKICK`), renders a 64×64 bloom buffer into `(0,0)-(63,63)` of `0x04000000`, copies it → RAM `0x09C34120`, restores `(0,0)-(63,63)` from `0x09C36140` → `0x04000000`, and draws 5 fullscreen additive/alpha-blended `fmt=1` (`RGBA5551`, linear) sprites sampling `0x09C34120` (`2.61M` HD pixels total).
  - `execute_trx_kick()` automatically downsamples `2×2` from the active HD slot into guest RAM on HD→RAM transfers (so bloom gets real pixels instead of black VRAM) AND caches up to 2 small (`≤128×128` PSP) blocks in `hd_ctx_->trx_save[2]` for **lossless 2× HD restoration** on RAM→HD restore.
- **Rasterizer hot paths (`hd_strip_worker`):**
  - 16 horizontal strips (`34` rows/strip) executed in parallel via `platform::parallel_for(16u, ...)`.
  - Exact convex scanline clipping removes edge equations from the `x` inner loop.
  - 8-pixel perspective-subdivided spans (`1/w` once per 8 pixels) + templated `sample_hd_fast_clut_bilerp/nearest<Swizzled, T4>` + SWAR `bilerp_abgr8`.
  - Linear direct-color (`fmt 0/1/2/3`) and CLUT sprites (`kind == 1`) use fixed-point `u_fp` + `last_tx0` vertical pre-lerp caching (15× fewer texture fetches on 64→960 bloom passes).
  - **Host profiling baseline on Mission 1 ODD frame (`F15439`, `2,810` prims, `6.2M` HD bbox px):**
    - `1X (1 thread)`: `18.7 ms` | `HD2X (1 thread)`: `27.1 ms` | `HD2X (5 lanes)`: `8.0 ms` | `HD2X (7 lanes)`: `7.1 ms`.
    - Amdahl decomposition: `~3.5 ms` serial (`decode_vertex_3d` + `enqueue_hd_*` + `TRXKICK`) + `~23.6 ms` parallel (`hd_strip_worker`). On PS5 Zen 2 (`3.2 GHz`, 6 lanes), this measures `~25.5 ms` on ODD frames (`~1.5 ms` on EVEN frames → `13.5 ms` average).

### 3. Audio Pipeline (`src/core/audio/`, `src/platform/pal.cpp`)
- **`sceSasCore` (`psp_sas.cpp`):** 32-voice VAG ADPCM (with proper flag-bit loop/end handling so SFX stop cleanly) + raw PCM + ADSR envelope + SWAR bilinear pitch resampling.
- **`sceAtrac3plus` (`psp_atrac3plus.cpp`, `psp_atrac3plus_tables.hpp`):** Full clean-room Sony ATRAC3+ bitstream decoder (RIFF/WAV header + `fact`/`smpl` loop tags, resident + streaming circular buffer refill, mono→stereo expansion, joint-stereo/tonal/MDCT/QMF filterbank), validated at `+1.000000` Pearson correlation vs FFmpeg on Naruto's BGM and voice tracks.
- **PS5 Output (`pal.cpp`):** Lock-free stereo ring (`44.1 kHz → 48 kHz` linear SRC) drained continuously by `P5PSP_Audio` thread into `libSceAudioOut` (`handle`, `48000 Hz`, S16 stereo, grain `256`).

### 4. PS5 Worker Pool & RDNA2 Tiled VideoOut (`src/platform/pal.cpp`, `ps5_video_smoke.cpp`)
- **Worker Pool (`pal.cpp`):** Spins `4096` `cpu_relax()` iterations for zero-syscall back-to-back dispatches (e.g., GE flush → Blit → Flush), then parks via Dekker `seq_cst`-guarded `scePthreadMutex*`/`scePthreadCond*` (`std::mutex`/`std::condition_variable` on Host). Completion uses per-worker cache-line-aligned `WorkerSlot::done_epoch` to prevent ABA races.
- **RDNA2 4×4 Cache-Line Tiling (`ps5_video_smoke.cpp`):** Inside every aligned `4×4` tile of the `1920×1080` `kPixelFormatRgba8Srgb` (`kMemTypeWcGarlic`) framebuffer, `block[dy*4 + dx]` is exact row-major within one 64-byte cache line. `blit_hd_2x_to_1080p_parallel` writes 16 dwords per tile across 16 parallel strips + `flush_range_parallel`, taking **`~240 us` (0.24 ms)** on PS5 hardware.

### 5. Concrete Blueprint for Next Performance Sprint (Eliminating Remaining Choppiness)
To bring Mission 1 ODD frames from `~25.5 ms` down below `16.67 ms` on PS5:
1. **Immediate win #1 — Decouple VBlank / Async 2-VBlank GE Overlap (`ps5_video_smoke.cpp` + `psp_hle.cpp`):** Naruto's total CPU + 2× HD GE work per 30 fps game frame (`2` VBlanks = `33.33 ms`) is only `~27 ms` (`1.5 ms` EVEN + `25.5 ms` ODD). Allowing GE rasterization to run asynchronously on the worker pool while the main thread advances the next VBlank / EVEN CPU frame (synchronizing only on `sceGeListSync`/`sceGeDrawSync` or before blitting that slot) removes the single-VBlank `16.67 ms` cliff.
2. **Immediate win #2 — Parallel 1× / 1.5× (`720×408`) Deferred Mode (`psp_ge.cpp`):** Add `hd_scale` (`1×`, `1.5×`, `2×`) inside the same 16-strip parallel deferred queue (`hd_strip_worker`). At `1.5×` (`720×408`, 56% of `2×` pixel area) with bilinear filtering, ODD GE drops immediately to **`~14 ms`** (`< 16.67 ms` = locked 30 fps!) while still looking vastly sharper than 1× nearest.
3. **Medium-term win — AVX2/FMA3 SIMD `hd_strip_worker` (`psp_ge.cpp`):** Process 4 pixels at once with `_mm256_*` / `_mm_*` (`-march=znver2` is already enabled!) in `run_fast_clut_span` and `bilerp_abgr8` to cut `2×` HD GE time in half (`~12 ms` on PS5).
4. **Long-term win — PS5 RDNA2 GPU Backend:** Translate GE display lists to PS5 GPU draw calls (`Agc` / `PS5_Vulkan` RADV) for `< 1 ms` frames at native `1080p`/`4K`.
