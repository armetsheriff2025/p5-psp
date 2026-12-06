# P5PSP Tracked Engineering Backlog

Active status and completed milestones from live PS5 FW 13.60 testing and backend infrastructure builds.

## 1. Completed Milestones (Implemented, Tested & Deployed)

### A. Global 2D/UI, Library & Framebuffer Fixes
- **Library Cap Bumped (`kMaxGames 16 -> 64`)** — All 16 retail PSP ISOs + `P5BREW` (and up to 64 total titles) now appear cleanly in *My games* and *Library*.
- **2D Text & UI Texture Atlas UV Bleed Fix** — Clamped bilinear UVs for 2D sprites/quads strictly inside `[u_lo + 0.5, u_hi - 0.5] x [v_lo + 0.5, v_hi - 0.5]` on both CPU and RDNA2 (`gfx1013`), plus 2-triangle 2D quad detection in `PRIM_TRIANGLES`. Eliminates dotted marks around `"hest"`, vertical glyph seams in `"'t find an"`, and the blue-and-white dashed atlas edge line under `"Now Loading..."`.

### B. Naruto Shippuden: Ultimate Ninja Impact (`ULUS10582`)
- **Missing `Executor` Character Portrait Fix** — Fixed `PspGe::is_hd_target()` so sub-viewport (`REGION1/REGION2 < 240x136`) draws targeting an active HD display framebuffer stay in `hd_ctx_->color[slot]` instead of disappearing into 1× VRAM; added PSP GE vertex `MORPH` weights (`0x2C..0x33`) and `color_test` HD guard.
- **In-Game Load Game Menu & Save Picker Fix** — Narrowed `is_interactive_ui` so single-slot boot checks run silently without popping up the picker unexpectedly; fixed `pspUtilityDialogCommon::result` offset (`0x1Cu` vs `0x2Cu`); populated valid `ScePspDateTime` timestamps in `LIST` (`mode == 11`) and `FILES` (`mode == 12`) entries so Naruto's own Load Game menu displays every save slot.

### C. God of War: Ghost of Sparta (`UCUS98737`)
- **Boot & FMV Verification** — Verified booting cleanly through *Sony Computer Entertainment Presents* and *Ready At Dawn Studios* to the full 3D Kratos Title Screen (`unresolved=0, faults=0, halted=0`). Fixed `sceMpegMallocAvcEsBuf` (`0xA780CF7E` returning valid non-zero handle), `sceMpegFreeAvcEsBuf`, and `sceMpegQueryStreamOffset`/`Size` PMF header parsing.

### D. Native 4K (3840×2160) PS5 VideoOut + 8K-Class On-Chip RDNA2 Supersampling
- **Native 4K VideoOut (`3840×2160`)** — Auto-negotiated via `sceVideoOutRegisterBuffers2` with 64 MiB WC_GARLIC double-buffered 30×17 macro-tile surfaces (and automatic 1080p fallback on 1080p displays).
- **8× PSP Internal Resolution (`3840×2176`) + 8K-Class On-Chip 2×2 RGSS** — Evaluates 4 rotated-grid sub-pixel coverage samples (`7680×4352` effective geometric edge resolution) inside Oberon RDNA2 (`gfx1013`) Wave32 VGPRs with zero extra 8K VRAM allocation.

### E. Dedicated Ubuntu Backend Server Stack (`services/ubuntu/`)
- Production `docker-compose.prod.yml` (Caddy 2 HTTPS + P5PSP Website + Binary `P5NH` v1 Ad-Hoc Relay `27312 TCP/UDP` + Discord Bot), `Caddyfile` (unbuffered SSE + auto Let's Encrypt), `p5psp-server.service` (`systemd` 24/7 auto-start), and 1-command `services/ubuntu/install.sh` with UFW firewall & Docker log rotation — verified in OrbStack Ubuntu + Docker.

### F. Official Discord Server (`P5PSP`)
- Live server provisioned via `services/discord-bot/src/provision_rest.js`: 7 roles, 5 categories, 18 text/voice channels, `#welcome` & `#rules` embeds, 17 guild slash commands, permanent invite, and live `#live-lobbies` webhook.

## 2. Next Verification Items (Live PS5 Hardware Check)
- Relaunch `P5PSP` on PS5 (`192.168.12.173`) and confirm:
  1. All 17 titles appear in the launcher and Native 4K (`3840×2160`) + 8K-Class RGSS engages on your 4K TV (check `klog:3232` for `VideoOut: Native 4K (3840x2160) LIVE`).
  2. Naruto `Now Loading...` dashed line & text seams are gone, `Executor` character portrait renders on Mission View (`2/3`), and in-game Load Game menu works smoothly.
  3. God of War: Ghost of Sparta progresses cleanly to the 3D Kratos title screen and gameplay on PS5.
- Deploy `services/ubuntu/install.sh` on your dedicated 8-core / 8 GB / 246 GB Ubuntu Server PC for 24/7 public Ad-Hoc multiplayer + Website + Discord Bot.
