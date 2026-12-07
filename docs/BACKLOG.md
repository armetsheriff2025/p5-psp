# P5PSP Tracked Engineering Backlog

Current status, production-verified milestones, and prioritized next steps for **P5PSP** (native PS5 FW 13.60 PSP Emulator + Public Online Hub).

---

## 1. Completed & Production-Verified Milestones

### A. Public \$0/Month Infrastructure & Hardened Backend (LIVE)
- **Official Public Website:** `https://p5psp.dpdns.org` (and `www.p5psp.dpdns.org`) via Cloudflare Universal SSL (`Always Use HTTPS`) + `p5psp-cloudflared` tunnel -> Ubuntu 26.04 LTS (`192.168.12.171`) Caddy 2 -> `p5psp-hub`.
  - Real emulator favicon & hero icon (`services/website/icon.png` synced from `ps5/sce_sys/icon0.png`).
  - Zero website accounts/login (`POST /api/auth/login` -> `403`), zero global chat (`GET /api/chat?channel=global` -> `403`), zero exposed server IPs, download counters, console link forms, or peer MACs on public endpoints.
  - Serves `PPSA99201.ffpfsc` directly (`/downloads/PPSA99201.ffpfsc`) and auto-merges verified compatibility titles & `v0.9.5-ps5` release notes on startup.
- **Public Ad-Hoc Multiplayer Relay (Playit.gg Free UDP):** `play.p5psp.dpdns.org:46999` (`147.185.221.218:46999`) -> Ubuntu `playitd` -> `p5psp-hub:27312`.
  - Full `P5NH` v1 Hub protocol (auth, live Discord link push, rooms, peer lists, friends, Room Chat, Friend DMs, and low-latency Ad-Hoc relay) works natively over a single UDP socket alongside LAN TCP.
  - Stale duplicate MAC sessions automatically evicted on `HELLO` reconnect; SSE `/api/events` timeout disabled with 25s keepalive heartbeats.
- **Discord Server Membership Gate & Bot (`P5PSP#2203`):**
  - All online rooms, friend requests, and chat require a linked account verified as a current member of the official P5PSP Discord server (`REQUIRE_DISCORD_LINK=true`).
  - `/link-ps5` supports platform selection (`PS5`, `Linux`, `Windows`, `macOS`) and pushes live `AUTH_RESULT` straight to connected consoles; 5-minute guild sync + `guildMemberRemove` immediately revokes access on server leave.
- **Private LAN Ubuntu Server Management Dashboard:** `http://192.168.12.171:9090` (`p5psp-admin`, HTTP Basic Auth, UFW-restricted to `192.168.0.0/16`, never routed via Cloudflare Tunnel). Live host CPU/RAM/NVMe telemetry, Docker container restart & log viewer, account verify/kick/ban, and active room management.

### B. Real In-Game PSP Multiplayer on PS5 (VERIFIED LIVE)
- **Full `sceNetAdhocMatching` + `sceNetAdhocctl` + `sceNetAdhocPdp` HLE Engine** (`src/core/hle/psp_hle.cpp`):
  - Implemented `Create`, `Start`, `Stop`, `Delete`, `SelectTarget`, `CancelTarget`, `SendData`, `SetHelloOpt`, `GetHelloOpt`, `GetMembers`, periodic `HELLO` broadcasts, deferred callback dispatch (`HELLO=1`, `JOIN=2`, `LEFT=3`, `REJECT=4`, `ACCEPT=6`, `COMPLETE=7`, `DATA=11`, `DATA_CONFIRM=12`), and `sceNetAdhocctl` state handlers (`AddHandler`, `DelHandler`, `Connect`/`Create`, `Disconnect`, `GetState`, `GetPeerList`, `GetNameByAddr`, `GetParameter`).
  - **Live Hardware Proof:** Verified end-to-end on PS5 FW 13.60 in **Naruto Shippuden: Ultimate Ninja Impact (`ULUS10582`)** over Playit.gg Free UDP (`147.185.221.218:46999`): Room Chat both ways, full `HELLO -> JOIN -> ACCEPT ("AAAAAAAA") -> COMPLETE (7)` handshake, and **8,817 bidirectional in-game `sceNetAdhocPdp` port `777` packets** relayed cleanly.

### C. PS5 Console OS UI, Cheats & Display Pipeline
- Native 4K (`3840×2160`) VideoOut + 8K-class on-chip Oberon RDNA2 (`gfx1013`) 2×2 RGSS supersampling, 64-game library cap, Library-only filter, delete-game confirmation, CWCheats persistence & multiplayer cheat room flag, built-in `P5BREW` demo removed, Global Chat removed (Room Chat + Friend DMs only), and default public Hub endpoint set to `147.185.221.218:46999`.

### D. Retail Media & Compatibility Harness + Core HLE & GE Performance Pass (59/59 C++ Tests Passing)
- Added parallel headless harness (`tools/retail_compat_harness.py`) and 48-entry HLE syscall trace ring (`--diag`).
- Fixed 8 major retail HLE & performance bottlenecks (with regression tests in `tests/test_hle.cpp`):
  - **GE Direct-Texture & Blending Fast Path (`src/core/gpu/psp_ge.cpp`) + Batched PS5 RDNA2 Texture Flush (`src/platform/ps5/ps5_rdna2_gpu.cpp`):** Added inline `fast_direct` texel fetch for `5650/5551/4444/8888`, inline `REPLACE`/`MODULATE` bypass, inline SWAR `RGBA8888` alpha blending, precomputed `hx_lut` in `resolve_hd_slot_to_vram`, masked uncached GE stall address comparisons, and coalesced up to 512 per-texture GPU cache flushes into 1 parallel `sfence -> parallel_for -> mfence` batch. **Benchmark (600 frames):** *God of War: Ghost of Sparta* `6.39 -> 3.92 ms/f` (**1.63x faster / -39%**), *Mortal Kombat: Unchained* `1.13 -> 0.97 ms/f` (**+17% faster**).
  - **Anti-Starvation Scheduler Quantum (`kAntiStarveQuantum = 500000` cycles) + `sceLibFont` Layout Fixes (`src/core/hle/psp_hle.cpp`):** Prevents spinning high-priority audio threads (`CRI Wave out`, prio 16) from starving `user_main` -> **Dragon Ball Z: Shin Budokai 2 (`ULES00789`)** promoted to **`RENDERING`** (`0` faults, `0.5 ms/f`, `130,560` visible pixels) and cut *GTA: Vice City Stories* bus faults by 4x (`20.7M -> 5.18M`).
  - `sceRtcConvertUtcToLocalTime` (`0x42842C77`) 16-byte stack overwrite -> **Prince of Persia: The Forgotten Sands** fixed (0 faults, rendering).
  - `sceMpegQueryAtracEsSize` & `sceMpegAvcQueryYCbCrSize` -> **Manhunt 2** launch exit fixed (0 faults, rendering).
  - `sceKernelAllocMemoryBlock`/`GetMemoryBlockAddr`/`FreeMemoryBlock`, `sceCtrl` VBlank pacing, `sceUmdGetDiscInfo`/`ReplaceProhibit`, `sceMp3`, `sceHprm` -> **Gran Turismo** fixed (0 unresolved, 0 faults, rendering).
  - `sceKernelReferEventFlagStatus`, `sceKernelSysClock2USec`, `sceKernelSuspendThread`/`ResumeThread`, `sceKernelSetAlarm`, and case-insensitive UMD path normalization.
- **Current 16-ISO Retail Harness Baseline (240 frames):**
  - **16/16 titles:** `0` unresolved NIDs.
  - **12/16 `RENDERING` (`0` faults):** Dead to Rights: Reckoning, Dragon Ball Z: Shin Budokai 2, Ghost Rider, God of War: Chains of Olympus, God of War: Ghost of Sparta, Gran Turismo, Manhunt 2, Mortal Kombat: Unchained, Naruto Shippuden: Ultimate Ninja Impact, Prince of Persia: The Forgotten Sands, Spider-Man: Web of Shadows, Spider-Man 3.

---

## 2. Active Next-Up Engineering Backlog (Prioritized)

### P0 — Speed & 60 FPS Performance on PS5 (Mortal Kombat, God of War: Ghost of Sparta & Chains of Olympus)
- [x] **GE Direct-Texture/Blend Fast Paths & Batched PS5 RDNA2 Texture Flush:** Landed 1.63x faster GE rasterization on *God of War: Ghost of Sparta*, +17% on *Mortal Kombat: Unchained*, and single batched parallel `clflushopt` for PS5 RDNA2 texture lists.
- [ ] **Live PS5 Frame Profiler (`klogsrv:3232`):** Measure per-frame time split (`Allegrex CPU` vs `GE list/software` vs `RDNA2 compute dispatch` vs `tiled VideoOut upload`) while running *Mortal Kombat: Unchained* and *God of War: Ghost of Sparta* on PS5 FW 13.60.
- [ ] **Allegrex CPU Acceleration:** Optimize hot interpreter/block-cache loops, add Zen 2 x86-64 SIMD/AVX2 acceleration for VFPU vector/matrix ops, and evaluate an x86-64 JIT backend for PS5 Prospero.

### P1 — Push Retail Compatibility from 12/16 -> 16/16 Games
- [x] **Dragon Ball Z: Shin Budokai 2 (`ULES00789`)** — **FIXED (`RENDERING`, `0` faults, `0.5 ms/f`)** via anti-starvation scheduler quantum.
- [ ] **Call of Duty: Roads to Victory (`ULUS10218`)** — `0` faults, `0` unresolved; cleanly advance past its async `sceMpegRingbufferPut` intro PMF loop (and/or decode FMV).
- [ ] **Grand Theft Auto: Vice City Stories (`ULUS10160`)** — `0` unresolved; faults reduced 4x (`20.7M -> 5.18M`, frame 5 first fault `0x00000000`), trace first NULL deref after `sceKernelVolatileMemTryLock`/`AllocateFpl`.
- [ ] **Dante's Inferno (`ULUS10469`)** — `0` unresolved; frame 5 first fault `0x0000000C` (456 -> 1,192 faults) around uncached GE list `0x48F98180`, trace first faulting instruction/GE read.
- [ ] **Assassin's Creed: Bloodlines (`ULUS10455`)** — `0` unresolved; frame 29 first fault `0x00000002` at `0x0890A15C` right after `sceFontGetFontList`, implement full `sceLibFont` alloc callback / PGF glyph atlas support.

### P2 — FMV Cutscenes & In-Game Graphics/Audio Accuracy
- [ ] **M7.2 PMF / H.264 & ATRAC3+ Cutscene Decoder:** Real intro movie and story cutscene video+audio playback instead of EOF skip.
- [ ] **GE 3D Hardware Accuracy Pass:** Audit shadow/stencil, mipmaps, morph/skinning, and VRAM-to-VRAM framebuffer transfer edge cases across *Naruto*, *God of War*, *Gran Turismo*, *Mortal Kombat*, and *Manhunt 2*.

### P3 — Cross-Platform Desktop Builds & Hub Polish
- [ ] **Windowed Desktop P5PSP Releases (macOS / Linux / Windows):** Add SDL2/windowed presentation + gamepad input so PC/Mac players can download from `https://p5psp.dpdns.org` and play cross-platform with PS5 players over `play.p5psp.dpdns.org:46999`.
- [ ] **PS5 In-App Update Checker:** Query `https://p5psp.dpdns.org/api/releases` on boot to notify players when a newer `.ffpfsc` build is available.
- [ ] **Minor Hub Telemetry Polish:** Increment per-account `stats.packetsRelayed` on relayed Ad-Hoc packets, expand `playingGame` buffer beyond 48 chars so long titles don't clip `[DISC_ID]`, and add optional custom `ADMIN_DASHBOARD_PASSWORD` helper in Ubuntu docs.
