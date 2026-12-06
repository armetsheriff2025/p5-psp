import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';

const DEFAULT_COMPAT = [
  {
    discId: 'ULUS10582',
    title: 'Naruto Shippuden: Ultimate Ninja Impact',
    region: 'USA',
    status: 'Playable',
    fps: '30–60 FPS (HD 4X)',
    notes: 'Boots cleanly on PS5 RDNA2 HD 4X. Active core pass fixing HUD bar refresh & savedata dialog.',
    multiplayer: 'Ad-Hoc Tag Missions',
    updatedAt: '2026-12-06',
  },
  {
    discId: 'UCUS98737',
    title: 'God of War: Ghost of Sparta',
    region: 'USA',
    status: 'In-Game',
    fps: '30–60 FPS (HD 4X)',
    notes: 'Full PIC1/SND0 launcher integration and RDNA2 GE compute pipeline verified on FW 13.60.',
    multiplayer: 'Single-Player',
    updatedAt: '2026-12-06',
  },
  {
    discId: 'P5BREW',
    title: 'P5BREW Neon Pong (Bundled Homebrew)',
    region: 'BREW',
    status: 'Perfect',
    fps: '60 FPS (HD 4X)',
    notes: 'Bundled clean-room ELF32+VFPU verification title running locked 60 FPS.',
    multiplayer: 'Local 2P',
    updatedAt: '2026-12-06',
  },
  {
    discId: 'ULUS10391',
    title: 'Monster Hunter Freedom Unite',
    region: 'USA',
    status: 'Target',
    fps: '30 FPS Target',
    notes: 'Primary Ad-Hoc Online Hub flagship target for 4-player PS5 hunting rooms.',
    multiplayer: '4P Ad-Hoc Online Hub',
    updatedAt: '2026-12-06',
  },
  {
    discId: 'ULUS10566',
    title: 'Dragon Ball Z: Tenkaichi Tag Team',
    region: 'USA',
    status: 'Target',
    fps: '60 FPS Target',
    notes: '2v2 Ad-Hoc multiplayer target with low-latency UDP packet relay.',
    multiplayer: '4P Ad-Hoc Online Hub',
    updatedAt: '2026-12-06',
  },
];

const DEFAULT_RELEASES = [
  {
    version: 'v0.9.0-ps5',
    date: '2026-12-06',
    firmware: 'PS5 FW 13.60 (ShadowMountPlus / etaHEN / kstuff-ng)',
    format: 'PPSA99201.ffpfsc (1.3 MB)',
    highlights: [
      'Native TrueType multi-weight filled typography + 5-tab PS5 Console OS UI',
      'Instant 5-slot Save States with embedded 160x90 thumbnails',
      'Live PS5 Profile, Custom Avatar PNG, Dynamic Wi-Fi & DualSense Battery HUD',
      'P5PSP Online Hub & Local LAN Ad-Hoc Lobby integration',
      'Bare-metal Oberon RDNA2 (gfx1013) HD 4X Fullscreen compute rasterizer',
    ],
  },
];

export class HubStore {
  constructor(dataDir) {
    this.dataDir = dataDir;
    fs.mkdirSync(dataDir, { recursive: true });
    this.stateFile = path.join(dataDir, 'hub_state.json');

    this.compat = [...DEFAULT_COMPAT];
    this.releases = [...DEFAULT_RELEASES];
    this.modLogs = [];
    this.warnings = {}; // userId -> [{ id, reason, moderator, timestamp }]
    this.linkedProfiles = {}; // discordUserId -> { nickname, mac, linkedAt }
    this.pendingLinkCodes = new Map(); // code -> { nickname, mac, expiresAt }
    this.downloadCount = 128;

    this.load();
  }

  load() {
    try {
      if (!fs.existsSync(this.stateFile)) return;
      const raw = JSON.parse(fs.readFileSync(this.stateFile, 'utf8'));
      if (Array.isArray(raw.compat) && raw.compat.length > 0) this.compat = raw.compat;
      if (Array.isArray(raw.releases) && raw.releases.length > 0) this.releases = raw.releases;
      if (Array.isArray(raw.modLogs)) this.modLogs = raw.modLogs.slice(-200);
      if (raw.warnings && typeof raw.warnings === 'object') this.warnings = raw.warnings;
      if (raw.linkedProfiles && typeof raw.linkedProfiles === 'object') this.linkedProfiles = raw.linkedProfiles;
      if (typeof raw.downloadCount === 'number') this.downloadCount = raw.downloadCount;
    } catch {
      // Keep clean defaults if file was corrupted or absent
    }
  }

  save() {
    const tmp = `${this.stateFile}.tmp`;
    const payload = JSON.stringify({
      compat: this.compat,
      releases: this.releases,
      modLogs: this.modLogs.slice(-200),
      warnings: this.warnings,
      linkedProfiles: this.linkedProfiles,
      downloadCount: this.downloadCount,
    }, null, 2);
    fs.writeFileSync(tmp, payload, 'utf8');
    fs.renameSync(tmp, this.stateFile);
  }

  issueLinkCode(nickname, mac) {
    const code = crypto.randomBytes(3).toString('hex').toUpperCase(); // 6 hex chars, e.g. "A3F91C"
    this.pendingLinkCodes.set(code, {
      nickname,
      mac,
      expiresAt: Date.now() + 15 * 60 * 1000,
    });
    return code;
  }

  claimLinkCode(code, discordUserId, discordTag) {
    const key = String(code || '').trim().toUpperCase();
    const entry = this.pendingLinkCodes.get(key);
    if (!entry || entry.expiresAt < Date.now()) {
      this.pendingLinkCodes.delete(key);
      return null;
    }
    this.pendingLinkCodes.delete(key);
    const linked = {
      discordUserId,
      discordTag,
      nickname: entry.nickname,
      mac: entry.mac,
      linkedAt: new Date().toISOString(),
    };
    this.linkedProfiles[discordUserId] = linked;
    this.save();
    return linked;
  }

  addModLog(entry) {
    const record = {
      id: crypto.randomUUID(),
      timestamp: new Date().toISOString(),
      ...entry,
    };
    this.modLogs.push(record);
    if (this.modLogs.length > 200) this.modLogs.shift();
    if (entry.action === 'warn' && entry.targetId) {
      if (!this.warnings[entry.targetId]) this.warnings[entry.targetId] = [];
      this.warnings[entry.targetId].push(record);
    }
    this.save();
    return record;
  }

  getWarnings(userId) {
    return this.warnings[userId] || [];
  }

  clearWarnings(userId) {
    const count = (this.warnings[userId] || []).length;
    delete this.warnings[userId];
    this.save();
    return count;
  }

  upsertCompat(entry) {
    const id = String(entry.discId || '').toUpperCase().trim();
    if (!id) return null;
    const idx = this.compat.findIndex((c) => c.discId.toUpperCase() === id);
    const clean = {
      discId: id,
      title: String(entry.title || id).slice(0, 80),
      region: String(entry.region || 'USA').slice(0, 8),
      status: String(entry.status || 'In-Game').slice(0, 24),
      fps: String(entry.fps || '60 FPS').slice(0, 32),
      notes: String(entry.notes || '').slice(0, 240),
      multiplayer: String(entry.multiplayer || 'Single-Player').slice(0, 40),
      updatedAt: new Date().toISOString().slice(0, 10),
    };
    if (idx >= 0) this.compat[idx] = clean;
    else this.compat.unshift(clean);
    this.save();
    return clean;
  }
}
