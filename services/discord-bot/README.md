# P5PSP Official Discord Bot

Official moderation, server-provisioning, and live PS5 multiplayer hub bot for **P5PSP**.

## Features
- **`/setup-server`**: Idempotently creates all official P5PSP roles (`Founder`, `Admin`, `Moderator`, `Developer`, `Beta Tester`, `PS5 Player`, `Muted`), categories (`INFORMATION`, `P5PSP COMMUNITY`, `MULTIPLAYER HUB`, `DEVELOPMENT`, `MODERATION`), channels, permissions, and pinned rules.
- **Auto-Mod Engine**: Spam burst detection, mention-flood blocking, unauthorized invite blocking (staff bypass), scam phrase filter, and automatic strike escalation (Warn -> 10m Timeout -> 1h Timeout -> Kick).
- **Moderation Suite**: `/warn`, `/warnings`, `/clearwarns`, `/timeout`, `/kick`, `/ban`, `/unban`, `/purge`, `/lock`, `/unlock`, `/slowmode`, `/modlog` (synced to `#mod-logs` and persisted on the Hub Server).
- **Live PS5 Hub Sync**: `/lobbies`, `/status`, `/compat <query>`, `/link-ps5 <code>` (links a PS5 console and grants the `PS5 Player` role), plus live SSE alerts posted into `#live-lobbies` whenever a PS5 console opens a room.

## Quick Setup (3 Steps)
1. Create an application & bot in the [Discord Developer Portal](https://discord.com/developers/applications).
2. Enable **Server Members Intent** and **Message Content Intent** under **Bot -> Privileged Gateway Intents**, and invite the bot with `bot` + `applications.commands` scopes and `Administrator` permission.
3. Copy `services/.env.example` to `services/.env`, fill in `DISCORD_TOKEN`, `DISCORD_CLIENT_ID`, and `DISCORD_GUILD_ID`, then run `npm start` (or `docker compose up -d` from `services/`). Run `/setup-server` in your new Discord server!
