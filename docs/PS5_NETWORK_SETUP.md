# PS5 13.60 Network Testing, Payloads & Debug Setup Guide

This guide lists the exact payloads, load order, and TCP ports to keep active on your jailbroken **PS5 13.60** so we can deploy, launch, and live-debug **P5PSP (`PPSA99201`)** directly over your local network from this Mac.

---

## 1. Required Boot Chain & Active Payloads on PS5 13.60

Run these in order after turning on the PS5 (do **not** run two `kstuff` instances at the same time):

### Step 1 — Initial Jailbreak & Resident ELF Loader
* **Exploit:** Run **`Relapse`** (via `WOBKOT` WebKit/User's Guide DNS host, or `Y2JB` YouTube `relapse-y2jb`).
* **Result:** Opens the ELF loader on **TCP port `9021`** (`ps5-payload-dev/elfldr` stays resident in `SceRedisServer` across game launches and rest mode).

### Step 2 — Choose ONE Home-Screen / FPKG Enabler Path (Avoid Double-Loading `kstuff`!)
* **Path A (Modular — Recommended for Dev/Debug):**
  1. **`kstuff-ng`** (`EchoStretch/kstuff-ng`, 13.60-compatible build with ShellCore launch fix `aaf921e`) — enables FSELF / `eboot.bin` / FPKG launching.
  2. **`ShadowMountPlus`** (`drakmor/ShadowMountPlus`, `v1.7 beta2+`, web status UI on **port `10101`**) — automatically watches `/data/homebrew/` and mounts `PPSA99201` onto the PS5 Home Screen.
* **Path B (All-In-One `etaHEN`):**
  * Use a community 13.60-compatible **`etaHEN` (`2.5B+`)** build that bundles updated `kstuff` + FTP (**port `1337`**) + Toolbox.
  * **Important:** If your `etaHEN` build already embeds `kstuff`, do **not** send standalone `kstuff-ng.elf` separately or the overlapping debug-register/IDT hooks will kernel panic.

### Step 3 — Network File Transfer, Live Kernel Logs & Debugger Payloads
Send these `.elf` payloads to `<PS5_IP>:9021` (using `python3 ps5/tools/send_payload.py <PS5_IP> <file.elf>`) if not already started by your host menu:

| Payload | Repository | TCP Port(s) | Purpose During P5PSP Development |
| :--- | :--- | :--- | :--- |
| **`ftpsrv.elf`** | `ps5-payload-dev/ftpsrv` | **`2121`** | Fast atomic deployment of `/data/homebrew/PPSA99201/` from Mac (`deploy.sh`). *(Note: `etaHEN` uses port `1337` if built-in FTP is enabled instead.)* |
| **`klogsrv.elf`** | `ps5-payload-dev/klogsrv` | **`3232`** | Streams `/dev/klog` + P5PSP `[P5PSP]` stdout/crash logs live to your Mac (`klog.sh`). |
| **`ps5debug.elf` (`ps5debug-NG`)** | `Pharaoh2k/ps5debug-NG` | **`744`** (cmd), **`755`** (async) | Attaches to running `eboot.bin` processes in `SceShellCore` for memory reads/writes, breakpoints, and crash inspection (supports FW `13.60`). |

*(Note: You do **not** need `Byepervisor-Reborn` active for P5PSP testing; `Relapse` + `kstuff-ng` + `ShadowMountPlus` + `ftpsrv` + `klogsrv` + optional `ps5debug-NG` are sufficient.)*

---

## 2. Build, Deploy & Test Workflow From This Mac

### 1. Build & Package `dist/PPSA99201/`
```bash
./ps5/tools/package_ps5.sh
```
*(Or pass `ffpfsc` to also emit `dist/PPSA99201.ffpfsc`.)*

### 2. Stream Live Console Logs (Terminal 1)
```bash
./ps5/tools/klog.sh <PS5_IP>
```

### 3. Deploy to `/data/homebrew/PPSA99201/` (Terminal 2)
```bash
./ps5/tools/deploy.sh --host <PS5_IP>
# If using etaHEN's built-in FTP instead of ftpsrv:
./ps5/tools/deploy.sh --host <PS5_IP> --port 1337
```

### 4. Launch on PS5
`ShadowMountPlus` automatically mounts `/data/homebrew/PPSA99201/` onto the PS5 Home Screen. Select **P5PSP Emulator**, launch it, and verify:
1. Splash screen hides immediately and the **launcher dashboard** appears at `1920x1080`:
   - Header: **`P5PSP CLEAN-ROOM EMULATOR`** / `PPSA99201  FW 13.60  PHASE 4: HLE + GE + LIVE AUDIO`.
   - Self-test line: `SELF-TEST: DMEM=OK MIR=OK CPU=OK VFPU=OK LDR=OK GE=OK [PASS]`.
   - Status line: `PAD:OK  AUD:48KHZ ...` plus the game library list (built-in `P5BREW` demo + any ISO/CSO/PBP found).
2. Top-left PS5 toast notification reads **`P5PSP Ready (Audio 48kHz)`** (or `P5PSP Ready (No Audio)` / `P5PSP Self-Test Issue`).
3. Terminal 1 (`klogsrv`) logs `[P5PSP] Self-test: ready=1 mir=1 cpu=1 vfpu=1 ldr=1 ge=1 ...` and `[P5PSP] Runtime: worker_lanes=6 hd2x=1 (... KiB)`.
4. Select a title with D-Pad and press **Cross** to launch; in-game `Perf @<N>F (...)` lines appear in klog every 300 frames.
