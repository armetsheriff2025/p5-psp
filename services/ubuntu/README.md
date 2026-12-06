# P5PSP Dedicated Ubuntu Backend Server

Production deployment stack tailored for a dedicated Ubuntu Server PC (e.g. **8-core CPU / 8 GB RAM / 246 GB storage**) running **24/7** as the official backend for the **P5PSP PlayStation 5 Emulator**.

## What Runs on This Server
| Service | Ports | Purpose | RAM Limit |
| :--- | :--- | :--- | :--- |
| **Caddy 2 (`p5psp-caddy`)** | `80/tcp`, `443/tcp+udp` | Automatic Let's Encrypt HTTPS, HTTP/3, Gzip/Zstd, unbuffered SSE proxy | `512 MB` |
| **P5PSP Hub & Website (`p5psp-hub`)** | `27312/tcp+udp`, `127.0.0.1:8080` | `P5NH` v1 binary Ad-Hoc PSP multiplayer relay, REST API, live SSE lobbies, `.ffpfsc` downloads | `2 GB` |
| **P5PSP Discord Bot (`p5psp-discord-bot`)** | Outbound only | 17 slash commands, Auto-Mod, real-time `#live-lobbies` SSE sync | `1 GB` |

## 1-Command Ubuntu Server Install
```bash
git clone https://github.com/armetsheriff2025/p5-psp.git /opt/p5-psp
cd /opt/p5-psp
sudo bash services/ubuntu/install.sh
```

Then add your Discord bot credentials (and optional domain for automatic HTTPS) to `/opt/p5-psp/services/.env`:
```bash
sudo nano /opt/p5-psp/services/.env
sudo systemctl restart p5psp-server
```

## Ports to Forward on Your Router (For Public Internet Play)
- `80/tcp` & `443/tcp+udp` — Official Website + automatic HTTPS certificates (set `SITE_DOMAIN=p5psp.yourdomain.com` in `services/.env`)
- `27312/tcp` & `27312/udp` — P5PSP Online Ad-Hoc Multiplayer Relay (point PS5 Network Tab -> Hub Server to your server's IP or domain)

## Everyday Management
```bash
sudo systemctl status p5psp-server
docker compose --env-file services/.env -f services/ubuntu/docker-compose.prod.yml ps
docker compose --env-file services/.env -f services/ubuntu/docker-compose.prod.yml logs -f
```
