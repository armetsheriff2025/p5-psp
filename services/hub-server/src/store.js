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
    this.linkedProfiles = {}; // discordUserId -> { nickname, mac, linkedAt, username }
    this.pendingLinkCodes = new Map(); // code -> { nickname, mac, clientId, expiresAt }
    this.accounts = {}; // canonicalUsername -> { id, username, displayName, passwordHash, bio, avatarColor, role, privacy, presenceStatus, allowFriendRequests, createdAt, lastLoginAt, linkedMacs, discordUserId, discordTag, friends, incomingRequests, outgoingRequests, gamesPlayed, stats }
    this.sessions = {}; // token -> { username, source, createdAt, expiresAt }
    this.chatHistory = { global: [], rooms: {}, dms: {} }; // persistent recent social chat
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
      if (raw.accounts && typeof raw.accounts === 'object') {
        this.accounts = raw.accounts;
        for (const acc of Object.values(this.accounts)) {
          if (!Array.isArray(acc.friends)) acc.friends = [];
          if (!Array.isArray(acc.incomingRequests)) acc.incomingRequests = [];
          if (!Array.isArray(acc.outgoingRequests)) acc.outgoingRequests = [];
          if (!Array.isArray(acc.gamesPlayed)) acc.gamesPlayed = [];
          if (!acc.privacy) acc.privacy = 'public';
          if (!acc.presenceStatus) acc.presenceStatus = 'online';
          if (typeof acc.allowFriendRequests !== 'boolean') acc.allowFriendRequests = true;
          if (!acc.stats) acc.stats = { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0, totalMinutes: 0 };
        }
      }
      if (raw.chatHistory && typeof raw.chatHistory === 'object') {
        this.chatHistory = {
          global: Array.isArray(raw.chatHistory.global) ? raw.chatHistory.global.slice(-60) : [],
          rooms: raw.chatHistory.rooms || {},
          dms: raw.chatHistory.dms || {},
        };
      }
      if (raw.sessions && typeof raw.sessions === 'object') {
        const now = Date.now();
        for (const [tok, sess] of Object.entries(raw.sessions)) {
          if (sess && sess.expiresAt > now && this.accounts[sess.username]) {
            this.sessions[tok] = sess;
          }
        }
      }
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
      accounts: this.accounts,
      sessions: this.sessions,
      chatHistory: {
        global: (this.chatHistory.global || []).slice(-60),
        rooms: {},
        dms: this.chatHistory.dms || {},
      },
      downloadCount: this.downloadCount,
    }, null, 2);
    fs.writeFileSync(tmp, payload, 'utf8');
    fs.renameSync(tmp, this.stateFile);
  }

  static normalizeUsername(raw) {
    return String(raw || '').trim().toLowerCase();
  }

  static isValidUsername(raw) {
    return /^[a-zA-Z0-9_-]{3,20}$/.test(String(raw || '').trim());
  }

  static hashPassword(password) {
    const salt = crypto.randomBytes(16).toString('hex');
    const derived = crypto.scryptSync(String(password), salt, 32).toString('hex');
    return `${salt}:${derived}`;
  }

  static verifyPassword(password, storedHash) {
    const parts = String(storedHash || '').split(':');
    if (parts.length !== 2) return false;
    const [salt, expectedHex] = parts;
    const derived = crypto.scryptSync(String(password), salt, 32);
    const expected = Buffer.from(expectedHex, 'hex');
    if (derived.length !== expected.length) return false;
    return crypto.timingSafeEqual(derived, expected);
  }

  publicAccount(acc, onlineMap = null, viewerCanon = null) {
    if (!acc) return null;
    const canon = HubStore.normalizeUsername(acc.username);
    const live = onlineMap ? onlineMap.get(canon) : null;
    const isSelf = viewerCanon === canon;
    const viewerAcc = viewerCanon ? this.accounts[viewerCanon] : null;
    const isFriend = Boolean(viewerAcc && (viewerAcc.friends || []).some((f) => HubStore.normalizeUsername(f) === canon));
    const privacy = acc.privacy || 'public';
    const canSeeDetails = isSelf || privacy === 'public' || (privacy === 'friends' && isFriend);
    const visibleOnline = Boolean(live) && (isSelf || acc.presenceStatus !== 'invisible');

    let mutualFriends = [];
    if (viewerAcc && !isSelf) {
      const vSet = new Set((viewerAcc.friends || []).map((f) => HubStore.normalizeUsername(f)));
      mutualFriends = (acc.friends || []).filter((f) => vSet.has(HubStore.normalizeUsername(f)));
    }

    let relation = 'none';
    if (isSelf) relation = 'self';
    else if (isFriend) relation = 'friends';
    else if (viewerAcc && (viewerAcc.incomingRequests || []).some((u) => HubStore.normalizeUsername(u) === canon)) relation = 'incoming';
    else if (viewerAcc && (viewerAcc.outgoingRequests || []).some((u) => HubStore.normalizeUsername(u) === canon)) relation = 'outgoing';

    return {
      id: acc.id,
      username: acc.username,
      displayName: acc.displayName || acc.username,
      bio: canSeeDetails ? (acc.bio || '') : 'Private profile',
      avatarColor: acc.avatarColor || '#3a72ff',
      role: acc.role || 'player',
      privacy,
      presenceStatus: acc.presenceStatus || 'online',
      allowFriendRequests: acc.allowFriendRequests !== false,
      createdAt: acc.createdAt,
      lastLoginAt: canSeeDetails ? acc.lastLoginAt : null,
      linkedMacs: isSelf ? (acc.linkedMacs || []) : [],
      linkedConsoleCount: (acc.linkedMacs || []).length,
      discordTag: canSeeDetails ? (acc.discordTag || null) : null,
      friends: canSeeDetails ? (acc.friends || []) : [],
      friendCount: (acc.friends || []).length,
      incomingRequests: isSelf ? (acc.incomingRequests || []) : [],
      outgoingRequests: isSelf ? (acc.outgoingRequests || []) : [],
      mutualFriends,
      relation,
      gamesPlayed: canSeeDetails ? (acc.gamesPlayed || []).slice(0, 20) : [],
      stats: canSeeDetails ? (acc.stats || { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0, totalMinutes: 0 }) : { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0, totalMinutes: 0 },
      online: visibleOnline,
      playingGame: visibleOnline && canSeeDetails ? (live?.gameTitle || '') : '',
      playingDiscId: visibleOnline && canSeeDetails ? (live?.discId || '') : '',
      inRoomId: visibleOnline && canSeeDetails ? (live?.roomId || 0) : 0,
    };
  }

  createSession(canonicalUsername, source = 'web') {
    const token = crypto.randomBytes(24).toString('hex'); // 48 hex chars (fits comfortably in 64B wire field)
    const now = Date.now();
    this.sessions[token] = {
      username: canonicalUsername,
      source,
      createdAt: new Date(now).toISOString(),
      expiresAt: now + 30 * 24 * 60 * 60 * 1000,
    };
    this.save();
    return token;
  }

  getAccountByToken(token) {
    const t = String(token || '').trim();
    if (!t) return null;
    const sess = this.sessions[t];
    if (!sess) return null;
    if (sess.expiresAt < Date.now()) {
      delete this.sessions[t];
      this.save();
      return null;
    }
    return this.accounts[sess.username] || null;
  }

  revokeSession(token) {
    const t = String(token || '').trim();
    if (t && this.sessions[t]) {
      delete this.sessions[t];
      this.save();
      return true;
    }
    return false;
  }

  registerAccount({ username, password, displayName, source = 'web', mac = null }) {
    const rawUser = String(username || '').trim();
    const pass = String(password || '');
    if (!HubStore.isValidUsername(rawUser)) {
      return { error: 'Username must be 3-20 chars (letters, numbers, _ or -)' };
    }
    if (pass.length < 4 || pass.length > 64) {
      return { error: 'Password must be 4-64 characters' };
    }
    const canon = HubStore.normalizeUsername(rawUser);
    if (this.accounts[canon]) {
      return { error: 'Username is already taken' };
    }
    const nowIso = new Date().toISOString();
    const isFirstAccount = Object.keys(this.accounts).length === 0;
    const palette = ['#3a72ff', '#10b981', '#8b5cf6', '#f59e0b', '#ec4899', '#06b6d4'];
    const acc = {
      id: crypto.randomUUID(),
      username: rawUser,
      displayName: String(displayName || rawUser).trim().slice(0, 23) || rawUser,
      passwordHash: HubStore.hashPassword(pass),
      bio: 'PS5 P5PSP Online Player',
      avatarColor: palette[Object.keys(this.accounts).length % palette.length],
      role: isFirstAccount ? 'admin' : 'player',
      privacy: 'public',
      presenceStatus: 'online',
      allowFriendRequests: true,
      createdAt: nowIso,
      lastLoginAt: nowIso,
      linkedMacs: mac ? [mac] : [],
      discordUserId: null,
      discordTag: null,
      friends: [],
      incomingRequests: [],
      outgoingRequests: [],
      gamesPlayed: [],
      stats: { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0, totalMinutes: 0 },
    };
    this.accounts[canon] = acc;
    const token = this.createSession(canon, source);
    return { account: acc, token };
  }

  loginAccount({ username, password, source = 'web', mac = null }) {
    const canon = HubStore.normalizeUsername(username);
    const acc = this.accounts[canon];
    if (!acc || !HubStore.verifyPassword(password, acc.passwordHash)) {
      return { error: 'Invalid username or password' };
    }
    acc.lastLoginAt = new Date().toISOString();
    if (mac && !acc.linkedMacs.includes(mac)) {
      acc.linkedMacs.push(mac);
      if (acc.linkedMacs.length > 6) acc.linkedMacs.shift();
    }
    const token = this.createSession(canon, source);
    return { account: acc, token };
  }

  updateAccountProfile(canonicalUsername, { displayName, bio, avatarColor, privacy, presenceStatus, allowFriendRequests, currentPassword, newPassword }) {
    const acc = this.accounts[canonicalUsername];
    if (!acc) return { error: 'Account not found' };
    if (typeof displayName === 'string' && displayName.trim()) {
      acc.displayName = displayName.trim().slice(0, 23);
    }
    if (typeof bio === 'string') {
      acc.bio = bio.trim().slice(0, 120);
    }
    if (typeof avatarColor === 'string' && /^#[0-9a-fA-F]{6}$/.test(avatarColor.trim())) {
      acc.avatarColor = avatarColor.trim();
    }
    if (typeof privacy === 'string' && ['public', 'friends', 'private'].includes(privacy)) {
      acc.privacy = privacy;
    }
    if (typeof presenceStatus === 'string' && ['online', 'away', 'invisible'].includes(presenceStatus)) {
      acc.presenceStatus = presenceStatus;
    }
    if (typeof allowFriendRequests === 'boolean') {
      acc.allowFriendRequests = allowFriendRequests;
    }
    if (typeof newPassword === 'string' && newPassword.length > 0) {
      if (!currentPassword || !HubStore.verifyPassword(currentPassword, acc.passwordHash)) {
        return { error: 'Current password is incorrect' };
      }
      if (newPassword.length < 4 || newPassword.length > 64) {
        return { error: 'New password must be 4-64 characters' };
      }
      acc.passwordHash = HubStore.hashPassword(newPassword);
    }
    this.save();
    return { account: acc };
  }

  sendFriendRequest(fromCanon, targetUsername) {
    const from = this.accounts[fromCanon];
    const toCanon = HubStore.normalizeUsername(targetUsername);
    const to = this.accounts[toCanon];
    if (!from || !to) return { error: 'Player account not found' };
    if (fromCanon === toCanon) return { error: 'Cannot add yourself as a friend' };
    if (to.allowFriendRequests === false) return { error: 'This player is not accepting friend requests' };
    if ((from.friends || []).some((u) => HubStore.normalizeUsername(u) === toCanon)) {
      return { error: `Already friends with @${to.username}` };
    }
    // If target already sent us a request, accept immediately!
    if ((from.incomingRequests || []).some((u) => HubStore.normalizeUsername(u) === toCanon)) {
      return this.acceptFriendRequest(fromCanon, to.username);
    }
    if (!(from.outgoingRequests || []).some((u) => HubStore.normalizeUsername(u) === toCanon)) {
      from.outgoingRequests.push(to.username);
    }
    if (!(to.incomingRequests || []).some((u) => HubStore.normalizeUsername(u) === fromCanon)) {
      to.incomingRequests.push(from.username);
    }
    this.save();
    return { action: 'requested', targetUsername: to.username };
  }

  acceptFriendRequest(meCanon, senderUsername) {
    const me = this.accounts[meCanon];
    const sCanon = HubStore.normalizeUsername(senderUsername);
    const sender = this.accounts[sCanon];
    if (!me || !sender) return { error: 'Player account not found' };
    me.incomingRequests = (me.incomingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== sCanon);
    sender.outgoingRequests = (sender.outgoingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== meCanon);
    if (!(me.friends || []).some((u) => HubStore.normalizeUsername(u) === sCanon)) me.friends.push(sender.username);
    if (!(sender.friends || []).some((u) => HubStore.normalizeUsername(u) === meCanon)) sender.friends.push(me.username);
    this.save();
    return { action: 'accepted', targetUsername: sender.username };
  }

  declineFriendRequest(meCanon, otherUsername) {
    const me = this.accounts[meCanon];
    const oCanon = HubStore.normalizeUsername(otherUsername);
    const other = this.accounts[oCanon];
    if (!me) return { error: 'Account not found' };
    me.incomingRequests = (me.incomingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== oCanon);
    me.outgoingRequests = (me.outgoingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== oCanon);
    if (other) {
      other.incomingRequests = (other.incomingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== meCanon);
      other.outgoingRequests = (other.outgoingRequests || []).filter((u) => HubStore.normalizeUsername(u) !== meCanon);
    }
    this.save();
    return { action: 'declined', targetUsername: other?.username || otherUsername };
  }

  removeFriend(meCanon, targetUsername) {
    const me = this.accounts[meCanon];
    const tCanon = HubStore.normalizeUsername(targetUsername);
    const target = this.accounts[tCanon];
    if (!me) return { error: 'Account not found' };
    me.friends = (me.friends || []).filter((u) => HubStore.normalizeUsername(u) !== tCanon);
    if (target) {
      target.friends = (target.friends || []).filter((u) => HubStore.normalizeUsername(u) !== meCanon);
    }
    this.save();
    return { action: 'removed', targetUsername: target?.username || targetUsername };
  }

  toggleFriend(canonicalUsername, targetUsername) {
    const acc = this.accounts[canonicalUsername];
    const targetCanon = HubStore.normalizeUsername(targetUsername);
    const target = this.accounts[targetCanon];
    if (!acc || !target) return { error: 'Player account not found' };
    if ((acc.friends || []).some((u) => HubStore.normalizeUsername(u) === targetCanon)) {
      const r = this.removeFriend(canonicalUsername, target.username);
      return { ...r, friends: acc.friends };
    }
    const r = this.sendFriendRequest(canonicalUsername, target.username);
    return { ...r, friends: acc.friends };
  }

  recordGamePlaytime(canonicalUsername, discId, title, addMinutes = 1) {
    const acc = this.accounts[canonicalUsername];
    if (!acc || !discId) return;
    if (!Array.isArray(acc.gamesPlayed)) acc.gamesPlayed = [];
    const did = String(discId).toUpperCase().trim().slice(0, 16);
    const cleanTitle = String(title || did).trim().slice(0, 64);
    const mins = Math.max(0, Math.min(600, Number(addMinutes) || 0));
    let entry = acc.gamesPlayed.find((g) => g.discId === did);
    if (!entry) {
      entry = { discId: did, title: cleanTitle, minutes: 0, lastPlayedAt: new Date().toISOString() };
      acc.gamesPlayed.unshift(entry);
    }
    entry.title = cleanTitle;
    entry.minutes += mins;
    entry.lastPlayedAt = new Date().toISOString();
    acc.gamesPlayed.sort((a, b) => b.minutes - a.minutes);
    if (acc.gamesPlayed.length > 32) acc.gamesPlayed.length = 32;
    if (!acc.stats) acc.stats = { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0, totalMinutes: 0 };
    acc.stats.totalMinutes = (acc.stats.totalMinutes || 0) + mins;
    this.save();
  }

  addChatMessage(channel, senderUsername, senderDisplayName, text) {
    const cleanText = String(text || '').replace(/[\r\n\t]+/g, ' ').trim().slice(0, 200);
    if (!cleanText) return null;
    const msg = {
      id: crypto.randomUUID(),
      channel,
      sender: senderUsername,
      displayName: senderDisplayName || senderUsername,
      text: cleanText,
      timestamp: new Date().toISOString(),
    };
    if (channel === 'global') {
      this.chatHistory.global.push(msg);
      if (this.chatHistory.global.length > 60) this.chatHistory.global.shift();
      this.save();
    } else if (channel.startsWith('room:')) {
      if (!this.chatHistory.rooms[channel]) this.chatHistory.rooms[channel] = [];
      this.chatHistory.rooms[channel].push(msg);
      if (this.chatHistory.rooms[channel].length > 50) this.chatHistory.rooms[channel].shift();
    } else if (channel.startsWith('dm:')) {
      if (!this.chatHistory.dms[channel]) this.chatHistory.dms[channel] = [];
      this.chatHistory.dms[channel].push(msg);
      if (this.chatHistory.dms[channel].length > 50) this.chatHistory.dms[channel].shift();
      this.save();
    }
    return msg;
  }

  getChatMessages(channel) {
    if (channel === 'global') return this.chatHistory.global || [];
    if (channel.startsWith('room:')) return this.chatHistory.rooms[channel] || [];
    if (channel.startsWith('dm:')) return this.chatHistory.dms[channel] || [];
    return [];
  }

  recordRoomStat(canonicalUsername, field) {
    const acc = this.accounts[canonicalUsername];
    if (!acc) return;
    if (!acc.stats) acc.stats = { roomsHosted: 0, roomsJoined: 0, packetsRelayed: 0 };
    acc.stats[field] = (acc.stats[field] || 0) + 1;
    this.save();
  }

  issueLinkCode(nickname, mac, clientId = 0) {
    const code = crypto.randomBytes(3).toString('hex').toUpperCase(); // 6 hex chars, e.g. "A3F91C"
    this.pendingLinkCodes.set(code, {
      nickname,
      mac,
      clientId,
      expiresAt: Date.now() + 15 * 60 * 1000,
    });
    return code;
  }

  claimLinkCodeForAccount(code, canonicalUsername) {
    const key = String(code || '').trim().toUpperCase();
    const entry = this.pendingLinkCodes.get(key);
    const acc = this.accounts[canonicalUsername];
    if (!acc || !entry || entry.expiresAt < Date.now()) {
      if (entry && entry.expiresAt < Date.now()) this.pendingLinkCodes.delete(key);
      return null;
    }
    this.pendingLinkCodes.delete(key);
    if (entry.mac && !acc.linkedMacs.includes(entry.mac)) {
      acc.linkedMacs.push(entry.mac);
      if (acc.linkedMacs.length > 6) acc.linkedMacs.shift();
    }
    const token = this.createSession(canonicalUsername, 'ps5');
    return { account: acc, token, entry };
  }

  claimLinkCode(code, discordUserId, discordTag, accountUsername = null) {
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
      username: accountUsername || null,
      linkedAt: new Date().toISOString(),
    };
    this.linkedProfiles[discordUserId] = linked;
    if (accountUsername) {
      const acc = this.accounts[HubStore.normalizeUsername(accountUsername)];
      if (acc) {
        acc.discordUserId = discordUserId;
        acc.discordTag = discordTag;
      }
    }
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
