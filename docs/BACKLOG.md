# P5PSP Tracked Engineering Backlog

Active items noted during live PS5 FW 13.60 testing and infrastructure planning.

## 1. Visual & Emulation Core Backlog (Photo-Verified on PS5)

### A. Global 2D/UI & Framebuffer Artifacts (Affects Multiple Games)
- **Dashed Horizontal Line / "Tear" Artifact on Screen** *(observed on Naruto `Now Loading...` screen directly above the yellow progress bar)*:
  - Distinct 1px dashed horizontal scanline stretching across the screen (not standard HDMI VSync tearing).
  - Likely causes to verify: RDNA2 L2/cache-line (64-byte) coherency boundary during tiled VideoOut present, stale scanline in `hd_ctx_->color`, or `TRXKICK` / 2D sprite boundary wrap.
- **2D Text & UI Texture Atlas Edge Bleed** *(observed around yellow `"hest"` text as faint dotted/striped marks and between glyphs in `"'t find an"` as faint 1px vertical box seams)*:
  - Classic HD 4X bilinear filtering bleeding 0.5 texels outside each sprite/glyph's `[u0, u1] x [v0, v1]` sub-rectangle inside packed PSP font/UI texture atlases.
  - Fix plan: clamp bilinear UV coordinates for `through`-mode 2D sprites/quads strictly to `[min_u + 0.5, max_u - 0.5]` / `[min_v + 0.5, max_v - 0.5]` (and test nearest-neighbor vs clamped-bilinear on 2D UI text).

### B. Naruto Shippuden: Ultimate Ninja Impact (`ULUS10582`)
- **Empty `Executor` Box on Mission View Screen** *(observed on `"A Test of Strength"` `2/3` — golden `Executor` portrait frame renders cleanly, but the playable character inside is completely missing)*:
  - Inspect exact GE command list, bone skinning / viewport / scissor, or offscreen VRAM Render-to-Texture pass used for the `Executor` character portrait via live PS5 klog (`192.168.12.173:3232`).
- **In-Game "Load Game" Menu (Inside Naruto's Own Title/Home Screen):**
  - Verify exact `sceUtilitySavedata` mode/flags invoked when selecting **Load Game** inside Naruto itself (check `LIST` + `LOAD` vs `LISTLOAD` / `SINGLELOAD` and expected `saveNameList` / `PARAM.SFO` fields so all saved slots show inside Naruto's own load menu).

### C. God of War: Ghost of Sparta (`UCUS98737`)
- **Stuck on First Screen:**
  - Pull live PS5 klog diagnostics during boot to identify the exact stall point (thread wait state, `sceMpeg` / video decode, unresolved NID, or `sceGeListSync` / VBlank pacing).

## 2. Graphics & Resolution Roadmap (4K Native / 8K Supersampling Upgrade)

- **Native 4K (3840×2160) PS5 VideoOut + 8K-Class RDNA2 Supersampling Upgrade (Future Milestone):**
  - Upgrade PS5 `libSceVideoOut` presentation from 1080p (`1920×1080`) to native 4K (`3840×2160`, 8× PSP `480×272` internal resolution!).
  - Explore tile-based on-chip RDNA2 (`gfx1013`) 8K-class supersampling (evaluating 2×2 sub-samples per 4K output pixel inside LDS/registers without requiring a giant uncompressed 8K VRAM backing buffer) + crisp edge-clamped 2D UI upscaling.

## 3. Dedicated Ubuntu Server Infrastructure

- **Target Hardware (User's Dedicated Linux Server PC):**
  - **OS:** Ubuntu Server (developed & verified locally in OrbStack Ubuntu on Mac, then deployed directly to the PC)
  - **Specs:** 8-core CPU, 8 GB RAM, 246 GB storage
- **Planned Stack:**
  - P5PSP Unified Hub Server (`P5NH` v1 TCP/UDP port `27312` + REST API + live SSE)
  - Official P5PSP Website + automatic HTTPS reverse proxy (Caddy/Nginx)
  - Direct `.ffpfsc` release hosting + compatibility DB
  - Official P5PSP Discord Moderation & Live Hub Bot (`services/discord-bot/`)
  - 1-command Ubuntu deployment script (`systemd` + Docker Compose + UFW firewall rules)

## 4. Discord Server & Automated Provisioning

- One-click server structure provisioning via `/setup-server` (`services/discord-bot/src/server_blueprint.js`) creating all roles, categories, channels, permissions, Auto-Mod rules, and live `#live-lobbies` SSE sync.
- Optional auto-provision hook on `guildCreate` once the Discord Developer Portal bot token is added to `services/.env`.
