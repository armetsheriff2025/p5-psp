# P5PSP Tracked Engineering Backlog

Active items noted during live PS5 FW 13.60 testing and infrastructure planning.

## 1. Emulation Core & Game Compatibility

### Naruto Shippuden: Ultimate Ninja Impact (`ULUS10582`)
- **Mission View 3D Character ("Executor") Not Rendering:**
  - Investigate exact GE command stream, matrix stack, viewport/scissor, or offscreen VRAM render target used on the Mission View screen (fetch live PS5 klog trace from `192.168.12.173:3232`).
- **In-Game "Load Game" Menu (Inside Naruto Home Screen):**
  - Verify exact `sceUtilitySavedata` mode/flags invoked when selecting **Load Game** from Naruto's own in-game title/home menu (check whether Naruto calls `LIST` + `LOAD` vs `LISTLOAD` / `SINGLELOAD` or expects specific `saveNameList` / `PARAM.SFO` fields so all saved slots appear inside Naruto's own UI as well as the emulator overlay).

### God of War: Ghost of Sparta (`UCUS98737`)
- **Stuck on First Screen:**
  - Pull live PS5 klog diagnostics during boot to identify the exact stall point (thread wait state, `sceMpeg` / video decode, unresolved NID, or `sceGeListSync` / VBlank pacing).

## 2. Dedicated Ubuntu Server Infrastructure

- **Target Hardware (User's Dedicated Linux Server PC):**
  - **OS:** Ubuntu Server (developed & verified locally in OrbStack Ubuntu on Mac, then deployed directly to the PC)
  - **Specs:** 8-core CPU, 8 GB RAM, 246 GB storage
- **Planned Stack:**
  - P5PSP Unified Hub Server (`P5NH` v1 TCP/UDP port `27312` + REST API + live SSE)
  - Official P5PSP Website + automatic HTTPS reverse proxy (Caddy/Nginx)
  - Direct `.ffpfsc` release hosting + compatibility DB
  - Official P5PSP Discord Moderation & Live Hub Bot (`services/discord-bot/`)
  - 1-command Ubuntu deployment script (`systemd` + Docker Compose + UFW firewall rules)

## 3. Discord Server & Automated Provisioning

- One-click server structure provisioning via `/setup-server` (`services/discord-bot/src/server_blueprint.js`) creating all roles, categories, channels, permissions, Auto-Mod rules, and live `#live-lobbies` SSE sync.
- Optional auto-provision hook on `guildCreate` once the Discord Developer Portal bot token is added to `services/.env`.
