import http from 'node:http';
import net from 'node:net';
import dgram from 'node:dgram';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { HubStore } from './store.js';
import {
  HEADER_SIZE,
  Opcode,
  decodeAdhocData,
  decodeAuthLogin,
  decodeAuthRegister,
  decodeAuthToken,
  decodeChatSend,
  decodeFriendAction,
  decodeHeader,
  decodeHello,
  decodeJoinOrHost,
  encodeAuthResult,
  encodeChatMsg,
  encodeHelloAck,
  encodeRoomJoined,
  encodeRoomList,
  encodeSocialState,
} from './adhoc_protocol.js';

const __dirname = path.dirname(fileURLToPath(import.meta.url));

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.png': 'image/png',
  '.svg': 'image/svg+xml',
  '.ico': 'image/x-icon',
  '.ffpfsc': 'application/octet-stream',
};

export function createP5PspHubServer(options = {}) {
  const httpPort = options.httpPort ?? Number(process.env.PORT || 8080);
  const hubPort = options.hubPort ?? Number(process.env.HUB_PORT || 27312);
  const host = options.host ?? (process.env.BIND_HOST || '0.0.0.0');
  const apiSecret = options.apiSecret ?? (process.env.HUB_API_SECRET || 'p5psp-dev-secret');
  const publicDomain = options.publicDomain ?? (process.env.PUBLIC_DOMAIN || 'p5psp.net');
  const discordInviteUrl = options.discordInviteUrl ?? (process.env.DISCORD_INVITE_URL || 'https://discord.gg/p5psp');
  const discordWebhookUrl = options.discordWebhookUrl ?? (process.env.DISCORD_LOBBY_WEBHOOK_URL || '');
  const websiteDir = options.websiteDir ?? (process.env.WEBSITE_DIR || path.resolve(__dirname, '../../website'));
  const distDir = options.distDir ?? (process.env.DIST_DIR || path.resolve(__dirname, '../../../dist'));
  const dataDir = options.dataDir ?? (process.env.DATA_DIR || path.resolve(__dirname, '../data'));
  const requireDiscordGate = options.requireDiscordGate ?? (process.env.REQUIRE_DISCORD_LINK !== 'false');
  const disableWebAccounts = options.disableWebAccounts ?? (process.env.DISABLE_WEB_ACCOUNTS !== 'false');

  const store = new HubStore(dataDir);
  const startedAt = Date.now();

  // Active PS5 / Emulator TCP clients and Multiplayer Rooms
  const clients = new Map(); // clientId -> { id, socket, mac, macBytes, nickname, discId, gameTitle, roomId, linkCode, udpEndpoint, lastSeen }
  const rooms = new Map(); // roomId -> { id, discId, gameTitle, hostNick, maxPlayers, createdAt, players: [client] }
  const sseClients = new Set();
  const rateBuckets = new Map(); // key -> { count, resetAt }
  const failedLogins = new Map(); // canonicalUsername -> { count, lockedUntil }
  let nextClientId = 1;
  let nextRoomId = 1;
  let totalRelayedPackets = 0;
  let blockedRateLimitCount = 0;

  function checkRateLimit(key, maxPerWindow, windowMs = 60000) {
    const now = Date.now();
    let b = rateBuckets.get(key);
    if (!b || b.resetAt <= now) {
      b = { count: 0, resetAt: now + windowMs };
      rateBuckets.set(key, b);
    }
    b.count++;
    if (b.count > maxPerWindow) {
      blockedRateLimitCount++;
      return false;
    }
    return true;
  }

  function isLoginLocked(username) {
    const key = HubStore.normalizeUsername(username);
    const rec = failedLogins.get(key);
    if (!rec) return false;
    if (rec.lockedUntil && rec.lockedUntil > Date.now()) return true;
    if (rec.lockedUntil && rec.lockedUntil <= Date.now()) failedLogins.delete(key);
    return false;
  }

  function recordLoginFailure(username) {
    const key = HubStore.normalizeUsername(username);
    const rec = failedLogins.get(key) || { count: 0, lockedUntil: 0 };
    rec.count++;
    if (rec.count >= 5) {
      rec.lockedUntil = Date.now() + 2 * 60 * 1000; // 2-minute brute-force lockout
    }
    failedLogins.set(key, rec);
  }

  function clearLoginFailures(username) {
    failedLogins.delete(HubStore.normalizeUsername(username));
  }

  function makeDmChannelKey(u1, u2) {
    const a = HubStore.normalizeUsername(u1);
    const b = HubStore.normalizeUsername(u2);
    return a < b ? `dm:${a}:${b}` : `dm:${b}:${a}`;
  }

  function pushSocialStateToClient(client) {
    if (!client || client.socket.destroyed || !client.accountUsername) return;
    const canon = HubStore.normalizeUsername(client.accountUsername);
    const acc = store.accounts[canon];
    if (!acc) return;
    const onlineMap = getOnlineAccountMap();
    const entries = [];
    for (const reqUser of (acc.incomingRequests || [])) {
      entries.push({ username: reqUser, status: 3, playing: 'Friend Request' });
    }
    for (const fUser of (acc.friends || [])) {
      const fCanon = HubStore.normalizeUsername(fUser);
      const fAcc = store.accounts[fCanon];
      const live = onlineMap.get(fCanon);
      const visible = Boolean(live) && fAcc?.presenceStatus !== 'invisible';
      const status = visible ? (live?.gameTitle ? 2 : 1) : 0;
      entries.push({
        username: fUser,
        status,
        playing: visible ? (live?.gameTitle || 'Online on PS5') : 'Offline',
      });
    }
    client.socket.write(encodeSocialState(entries));
  }

  function pushSocialUpdateForUsername(username) {
    const canon = HubStore.normalizeUsername(username);
    for (const c of clients.values()) {
      if (c.accountUsername && HubStore.normalizeUsername(c.accountUsername) === canon) {
        pushSocialStateToClient(c);
      }
    }
  }

  function isClientDiscordVerified(client) {
    if (!requireDiscordGate) return true;
    if (!client || !client.accountUsername) return false;
    const acc = store.accounts[HubStore.normalizeUsername(client.accountUsername)];
    return Boolean(acc && acc.discordVerified && acc.discordUserId && !acc.banned);
  }

  function kickClientsForUsername(username, reason = 'Discord server membership required') {
    const canon = HubStore.normalizeUsername(username);
    for (const c of clients.values()) {
      if (c.accountUsername && HubStore.normalizeUsername(c.accountUsername) === canon) {
        leaveCurrentRoom(c);
        applyAccountToClient(c, null, '', reason);
      }
    }
  }

  function dispatchChatBroadcast(channel, msg) {
    if (channel.startsWith('room:')) {
      const rid = Number(channel.slice(5));
      const room = rooms.get(rid);
      if (room) {
        const pkt = encodeChatMsg({ channelType: 1, sender: msg.sender, text: msg.text });
        for (const p of room.players) {
          if (!p.socket.destroyed) p.socket.write(pkt);
        }
      }
    } else if (channel.startsWith('dm:')) {
      const [, u1, u2] = channel.split(':');
      const pkt = encodeChatMsg({ channelType: 2, sender: msg.sender, text: msg.text });
      for (const c of clients.values()) {
        const cc = c.accountUsername ? HubStore.normalizeUsername(c.accountUsername) : '';
        if ((cc === u1 || cc === u2) && !c.socket.destroyed) c.socket.write(pkt);
      }
    }
  }

  function getOnlineAccountMap() {
    const map = new Map();
    for (const c of clients.values()) {
      if (c.accountUsername) {
        map.set(HubStore.normalizeUsername(c.accountUsername), c);
      }
    }
    return map;
  }

  function countOnlineFriends(acc) {
    if (!acc || !Array.isArray(acc.friends) || acc.friends.length === 0) return 0;
    const onlineMap = getOnlineAccountMap();
    let count = 0;
    for (const f of acc.friends) {
      if (onlineMap.has(HubStore.normalizeUsername(f))) count++;
    }
    return count;
  }

  function applyAccountToClient(client, acc, token, message = 'Signed in!') {
    client.accountUsername = acc ? acc.username : null;
    client.sessionToken = token || null;
    if (acc && acc.displayName) {
      client.nickname = acc.displayName;
    }
    if (!client.socket.destroyed) {
      client.socket.write(encodeAuthResult({
        status: acc ? 1 : 0,
        role: acc?.role || 'player',
        roomsHosted: acc?.stats?.roomsHosted || 0,
        roomsJoined: acc?.stats?.roomsJoined || 0,
        friendsOnline: countOnlineFriends(acc),
        username: acc?.username || '',
        displayName: acc?.displayName || client.nickname || '',
        token: token || '',
        message,
      }));
      if (acc) {
        pushSocialStateToClient(client);
      }
    }
    broadcastSse('status', getStatusSnapshot());
  }

  function publicRoomSummary(room) {
    return {
      id: room.id,
      discId: room.discId,
      gameTitle: room.gameTitle,
      hostNick: room.hostNick,
      hostUsername: room.players[0]?.accountUsername || null,
      allowCheats: Boolean(room.allowCheats),
      playerCount: room.players.length,
      maxPlayers: room.maxPlayers,
      players: room.players.map((p) => ({
        nickname: p.nickname,
        username: p.accountUsername || null,
      })),
      createdAt: room.createdAt,
    };
  }

  function getStatusSnapshot() {
    // Public status payload — strictly minimal (no IPs, ports, downloads, MACs, or internal counters)
    return {
      service: 'P5PSP Online Hub',
      version: '2.1.0',
      onlinePlayers: clients.size,
      activeRooms: rooms.size,
      discordInviteUrl,
      rooms: Array.from(rooms.values()).map(publicRoomSummary),
    };
  }

  function getAdminOverview() {
    let signedInPlayers = 0;
    const onlineMap = getOnlineAccountMap();
    for (const c of clients.values()) {
      if (c.accountUsername) signedInPlayers++;
    }
    const accounts = Object.values(store.accounts).map((acc) => ({
      username: acc.username,
      displayName: acc.displayName,
      role: acc.role || 'player',
      platform: acc.platform || 'PS5',
      discordTag: acc.discordTag || null,
      discordUserId: acc.discordUserId || null,
      discordVerified: Boolean(acc.discordVerified && acc.discordUserId),
      banned: Boolean(acc.banned),
      online: onlineMap.has(HubStore.normalizeUsername(acc.username)),
      playingGame: onlineMap.get(HubStore.normalizeUsername(acc.username))?.gameTitle || '',
      linkedConsoles: (acc.linkedMacs || []).length,
      friendsCount: (acc.friends || []).length,
      stats: acc.stats || { roomsHosted: 0, roomsJoined: 0, totalMinutes: 0 },
      lastLoginAt: acc.lastLoginAt,
    }));
    const activeClients = Array.from(clients.values()).map((c) => ({
      id: c.id,
      nickname: c.nickname,
      username: c.accountUsername || null,
      discordVerified: isClientDiscordVerified(c),
      discId: c.discId || '',
      gameTitle: c.gameTitle || '',
      roomId: c.roomId || 0,
      linkCode: c.linkCode || '',
    }));
    return {
      service: 'P5PSP Online Hub',
      version: '2.1.0',
      publicDomain,
      uptimeSec: Math.floor((Date.now() - startedAt) / 1000),
      hubPort,
      requireDiscordGate,
      disableWebAccounts,
      onlinePlayers: clients.size,
      signedInPlayers,
      registeredAccounts: Object.keys(store.accounts).length,
      verifiedAccounts: accounts.filter((a) => a.discordVerified && !a.banned).length,
      activeRooms: rooms.size,
      totalRelayedPackets,
      blockedRateLimitCount,
      linkedDiscordUsers: Object.keys(store.linkedProfiles).length,
      downloads: store.downloadCount,
      discordInviteUrl,
      rooms: Array.from(rooms.values()).map(publicRoomSummary),
      accounts,
      activeClients,
      recentModLogs: store.modLogs.slice(-20).reverse(),
    };
  }

  function broadcastSse(eventName, payload) {
    const frame = `event: ${eventName}\ndata: ${JSON.stringify(payload)}\n\n`;
    for (const res of sseClients) {
      try {
        res.write(frame);
      } catch {
        sseClients.delete(res);
      }
    }
  }

  async function postDiscordWebhook(title, description, color = 0x3a72ff) {
    if (!discordWebhookUrl) return;
    try {
      await fetch(discordWebhookUrl, {
        method: 'POST',
        headers: { 'content-type': 'application/json' },
        body: JSON.stringify({
          embeds: [{
            title,
            description,
            color,
            timestamp: new Date().toISOString(),
            footer: { text: 'P5PSP Live Multiplayer Hub' },
          }],
        }),
      });
    } catch {
      // Non-fatal if Discord webhook is unreachable
    }
  }

  function leaveCurrentRoom(client) {
    if (!client.roomId) return;
    const room = rooms.get(client.roomId);
    client.roomId = 0;
    if (!room) return;
    room.players = room.players.filter((p) => p.id !== client.id);
    if (room.players.length === 0) {
      rooms.delete(room.id);
      broadcastSse('room_closed', { roomId: room.id, discId: room.discId });
    } else {
      room.hostNick = room.players[0].nickname;
      const pkt = encodeRoomJoined(room);
      for (const peer of room.players) {
        if (!peer.socket.destroyed) peer.socket.write(pkt);
      }
      broadcastSse('room_updated', publicRoomSummary(room));
    }
    broadcastSse('status', getStatusSnapshot());
  }

  function handleClientPacket(client, opcode, payload) {
    client.lastSeen = Date.now();

    if (opcode === Opcode.HELLO) {
      const hello = decodeHello(payload);
      if (!hello) return;
      // Evict any stale duplicate session from the same console MAC (e.g. after app restart / UDP port remap)
      for (const other of clients.values()) {
        if (other.id !== client.id && other.mac === hello.mac) {
          other.socket.destroy();
        }
      }
      client.mac = hello.mac;
      client.macBytes = hello.macBytes;
      if (!client.accountUsername) {
        client.nickname = hello.nickname;
      }
      client.discId = hello.discId;
      client.gameTitle = hello.gameTitle;
      if (client.accountUsername && client.discId && client.discId !== 'P5BREW') {
        const now = Date.now();
        if (!client.lastPlaytimeAt || now - client.lastPlaytimeAt >= 60000) {
          store.recordGamePlaytime(HubStore.normalizeUsername(client.accountUsername), client.discId, client.gameTitle, 1);
          client.lastPlaytimeAt = now;
        }
      }
      if (!client.linkCode) {
        client.linkCode = store.issueLinkCode(client.nickname, client.mac, client.id);
      }
      client.socket.write(encodeHelloAck({
        onlinePlayers: clients.size,
        activeRooms: rooms.size,
        uptimeSec: Math.floor((Date.now() - startedAt) / 1000),
        linkCode: client.linkCode,
      }));
      broadcastSse('status', getStatusSnapshot());
      return;
    }

    if (opcode === Opcode.LIST_ROOMS) {
      const filter = payload.length >= 16
        ? payload.subarray(0, 16).toString('utf8').replace(/\0.*$/, '').trim().toUpperCase()
        : '';
      const matched = Array.from(rooms.values()).filter((r) => !filter || r.discId.toUpperCase() === filter);
      client.socket.write(encodeRoomList(matched));
      return;
    }

    if (opcode === Opcode.JOIN_OR_HOST_ROOM) {
      const req = decodeJoinOrHost(payload);
      if (!req) return;
      if (!isClientDiscordVerified(client)) {
        if (!client.socket.destroyed) {
          client.socket.write(encodeAuthResult({
            status: 2,
            message: `Join Discord & run /link-ps5 ${client.linkCode || ''}`.trim(),
          }));
        }
        return;
      }
      leaveCurrentRoom(client);

      let room = null;
      if (req.roomId > 0 && rooms.has(req.roomId)) {
        const candidate = rooms.get(req.roomId);
        if (candidate.players.length < candidate.maxPlayers) room = candidate;
      }
      if (!room) {
        // Auto-match existing open room for same Disc ID if roomId == 0 and one has space
        for (const r of rooms.values()) {
          if (r.discId.toUpperCase() === req.discId.toUpperCase() && r.players.length < r.maxPlayers) {
            room = r;
            break;
          }
        }
      }
      const created = !room;
      if (!room) {
        if (rooms.size >= 64) return;
        room = {
          id: nextRoomId++,
          discId: req.discId,
          gameTitle: req.gameTitle,
          hostNick: client.nickname || 'Player',
          allowCheats: Boolean(req.allowCheats),
          maxPlayers: req.maxPlayers || 4,
          createdAt: new Date().toISOString(),
          players: [],
        };
        rooms.set(room.id, room);
      }

      room.players.push(client);
      client.roomId = room.id;
      if (client.accountUsername) {
        store.recordRoomStat(HubStore.normalizeUsername(client.accountUsername), created ? 'roomsHosted' : 'roomsJoined');
      }

      const joinedPkt = encodeRoomJoined(room);
      for (const peer of room.players) {
        if (!peer.socket.destroyed) peer.socket.write(joinedPkt);
      }

      const summary = publicRoomSummary(room);
      broadcastSse(created ? 'room_created' : 'room_updated', summary);
      broadcastSse('status', getStatusSnapshot());
      if (created) {
        const modeTag = room.allowCheats ? 'Cheats Allowed' : 'Fair Play';
        void postDiscordWebhook(
          `New PS5 Lobby Open — ${room.gameTitle}`,
          `**Host:** ${room.hostNick}${client.accountUsername ? ` (\`@${client.accountUsername}\`)` : ''}\n**Disc ID:** \`${room.discId}\`\n**Mode:** ${modeTag}\n**Players:** ${room.players.length}/${room.maxPlayers}\nLaunch **P5PSP → Network → Online Hub** to join!`
        );
      }
      return;
    }

    if (opcode === Opcode.LEAVE_ROOM) {
      leaveCurrentRoom(client);
      return;
    }

    if (opcode === Opcode.AUTH_REGISTER) {
      const req = decodeAuthRegister(payload);
      if (!req) return;
      const res = store.registerAccount({
        username: req.username,
        password: req.password,
        displayName: req.displayName || client.nickname,
        source: 'ps5',
        mac: client.mac,
      });
      if (res.error) {
        if (!client.socket.destroyed) {
          client.socket.write(encodeAuthResult({ status: 2, message: res.error }));
        }
        return;
      }
      applyAccountToClient(client, res.account, res.token, 'Account created!');
      return;
    }

    if (opcode === Opcode.AUTH_LOGIN) {
      const req = decodeAuthLogin(payload);
      if (!req) return;
      const res = store.loginAccount({
        username: req.username,
        password: req.password,
        source: 'ps5',
        mac: client.mac,
      });
      if (res.error) {
        if (!client.socket.destroyed) {
          client.socket.write(encodeAuthResult({ status: 2, message: res.error }));
        }
        return;
      }
      applyAccountToClient(client, res.account, res.token, 'Welcome back!');
      return;
    }

    if (opcode === Opcode.AUTH_TOKEN) {
      const req = decodeAuthToken(payload);
      if (!req) return;
      const acc = store.getAccountByToken(req.token);
      if (!acc) {
        if (!client.socket.destroyed) {
          client.socket.write(encodeAuthResult({ status: 0, message: 'Session expired' }));
        }
        return;
      }
      if (client.mac && !acc.linkedMacs.includes(client.mac)) {
        acc.linkedMacs.push(client.mac);
        store.save();
      }
      applyAccountToClient(client, acc, req.token, 'Auto signed in');
      return;
    }

    if (opcode === Opcode.AUTH_LOGOUT) {
      if (client.sessionToken) {
        store.revokeSession(client.sessionToken);
      }
      applyAccountToClient(client, null, '', 'Signed out');
      return;
    }

    if (opcode === Opcode.SOCIAL_SYNC) {
      pushSocialStateToClient(client);
      // Global chat is disabled: only replay Room Chat if currently inside a room!
      if (client.roomId) {
        for (const m of store.getChatMessages(`room:${client.roomId}`).slice(-6)) {
          if (!client.socket.destroyed) {
            client.socket.write(encodeChatMsg({ channelType: 1, sender: m.sender, text: m.text }));
          }
        }
      }
      return;
    }

    if (opcode === Opcode.CHAT_SEND) {
      const req = decodeChatSend(payload);
      if (!req || !req.text) return;
      if (!isClientDiscordVerified(client)) return;
      const now = Date.now();
      if (client.lastChatAt && now - client.lastChatAt < 750) return; // anti-spam cooldown
      client.lastChatAt = now;
      const sender = client.accountUsername || client.nickname || 'Player';
      let channel = null;
      if (req.channelType === 1 && client.roomId) {
        channel = `room:${client.roomId}`;
      } else if (req.channelType === 2 && client.accountUsername && req.target) {
        // Direct Messages only allowed between accepted friends!
        const me = store.accounts[HubStore.normalizeUsername(client.accountUsername)];
        const targetCanon = HubStore.normalizeUsername(req.target);
        const isFriend = Boolean(me && (me.friends || []).some((f) => HubStore.normalizeUsername(f) === targetCanon));
        if (!isFriend) return;
        channel = makeDmChannelKey(client.accountUsername, req.target);
      } else {
        return; // Global chat disabled!
      }
      const saved = store.addChatMessage(channel, sender, client.nickname || sender, req.text);
      if (saved) dispatchChatBroadcast(channel, saved);
      return;
    }

    if (opcode === Opcode.FRIEND_ACTION) {
      const req = decodeFriendAction(payload);
      if (!req || !client.accountUsername || !req.username) return;
      if (!isClientDiscordVerified(client)) {
        if (!client.socket.destroyed) {
          client.socket.write(encodeAuthResult({
            status: 2,
            message: `Join Discord & run /link-ps5 ${client.linkCode || ''}`.trim(),
          }));
        }
        return;
      }
      const me = HubStore.normalizeUsername(client.accountUsername);
      let res = null;
      if (req.action === 0) res = store.sendFriendRequest(me, req.username);
      else if (req.action === 1) res = store.acceptFriendRequest(me, req.username);
      else if (req.action === 2) res = store.declineFriendRequest(me, req.username);
      else if (req.action === 3) res = store.removeFriend(me, req.username);
      pushSocialStateToClient(client);
      if (res && !res.error && res.targetUsername) {
        pushSocialUpdateForUsername(res.targetUsername);
      }
      return;
    }

    if (opcode === Opcode.ADHOC_DATA) {
      const nowSec = Math.floor(Date.now() / 1000);
      if (client.pktSec !== nowSec) {
        client.pktSec = nowSec;
        client.pktCountSec = 0;
      }
      if (++client.pktCountSec > 600) return; // anti-flood rate guard (600 pkt/s cap)
      const frame = decodeAdhocData(payload);
      if (!frame) return;
      const room = rooms.get(frame.roomId || client.roomId);
      if (!room) return;
      const isBroadcast = frame.dstMac === 'FF:FF:FF:FF:FF:FF';
      const rawPacket = Buffer.alloc(HEADER_SIZE + payload.length);
      rawPacket.writeUInt32LE(0x484e3550, 0);
      rawPacket.writeUInt8(1, 4);
      rawPacket.writeUInt8(Opcode.ADHOC_DATA, 5);
      rawPacket.writeUInt16LE(payload.length, 6);
      payload.copy(rawPacket, HEADER_SIZE);

      for (const peer of room.players) {
        if (peer.id === client.id) continue;
        if (!isBroadcast && peer.mac !== frame.dstMac) continue;
        if (peer.udpEndpoint) {
          udpServer.send(rawPacket, peer.udpEndpoint.port, peer.udpEndpoint.address);
        } else if (!peer.socket.destroyed) {
          peer.socket.write(rawPacket);
        }
        totalRelayedPackets++;
      }
    }
  }

  // 1. TCP Control & Lobby Server (port 27312)
  const tcpServer = net.createServer((socket) => {
    socket.setNoDelay(true);
    const client = {
      id: nextClientId++,
      socket,
      mac: `02:P5:50:00:00:${(nextClientId & 0xff).toString(16).padStart(2, '0').toUpperCase()}`,
      macBytes: Buffer.from([0x02, 0x50, 0x55, 0x00, 0x00, nextClientId & 0xff]),
      nickname: 'PS5_Player',
      discId: '',
      gameTitle: '',
      roomId: 0,
      linkCode: null,
      accountUsername: null,
      sessionToken: null,
      udpEndpoint: null,
      lastSeen: Date.now(),
      rxBuf: Buffer.alloc(0),
    };
    clients.set(client.id, client);

    socket.on('data', (chunk) => {
      client.rxBuf = Buffer.concat([client.rxBuf, chunk]);
      while (client.rxBuf.length >= HEADER_SIZE) {
        const hdr = decodeHeader(client.rxBuf, 0);
        if (!hdr || hdr.invalid || hdr.payloadLen > 8192) {
          socket.destroy();
          return;
        }
        const total = HEADER_SIZE + hdr.payloadLen;
        if (client.rxBuf.length < total) break;
        const payload = client.rxBuf.subarray(HEADER_SIZE, total);
        client.rxBuf = client.rxBuf.subarray(total);
        handleClientPacket(client, hdr.opcode, payload);
      }
    });

    const cleanup = () => {
      leaveCurrentRoom(client);
      clients.delete(client.id);
      broadcastSse('status', getStatusSnapshot());
    };
    socket.on('close', cleanup);
    socket.on('error', cleanup);
  });

  // 2. UDP Full Hub Transport + Low-Latency Ad-Hoc Frame Relay (port 27312 — powers Playit.gg Free UDP!)
  const udpClients = new Map(); // "ip:port" -> client
  const udpServer = dgram.createSocket('udp4');

  function createUdpClient(rinfo) {
    const endpointKey = `${rinfo.address}:${rinfo.port}`;
    const id = nextClientId++;
    const client = {
      id,
      transport: 'udp',
      udpKey: endpointKey,
      socket: {
        destroyed: false,
        write(buf) {
          if (this.destroyed || !client.udpEndpoint) return false;
          try {
            udpServer.send(buf, client.udpEndpoint.port, client.udpEndpoint.address);
            return true;
          } catch {
            return false;
          }
        },
        destroy() {
          if (this.destroyed) return;
          this.destroyed = true;
          if (client.udpKey && udpClients.get(client.udpKey) === client) {
            udpClients.delete(client.udpKey);
          }
          leaveCurrentRoom(client);
          clients.delete(client.id);
          broadcastSse('status', getStatusSnapshot());
        },
      },
      mac: `02:50:55:00:00:${(id & 0xff).toString(16).padStart(2, '0').toUpperCase()}`,
      macBytes: Buffer.from([0x02, 0x50, 0x55, 0x00, 0x00, id & 0xff]),
      nickname: 'PS5_Player',
      discId: '',
      gameTitle: '',
      roomId: 0,
      linkCode: null,
      accountUsername: null,
      sessionToken: null,
      udpEndpoint: { address: rinfo.address, port: rinfo.port },
      lastSeen: Date.now(),
      rxBuf: Buffer.alloc(0),
    };
    clients.set(client.id, client);
    udpClients.set(endpointKey, client);
    return client;
  }

  udpServer.on('message', (msg, rinfo) => {
    const hdr = decodeHeader(msg, 0);
    if (!hdr || hdr.invalid || msg.length < HEADER_SIZE + hdr.payloadLen) return;
    const payload = msg.subarray(HEADER_SIZE, HEADER_SIZE + hdr.payloadLen);
    const endpointKey = `${rinfo.address}:${rinfo.port}`;

    if (hdr.opcode === Opcode.ADHOC_DATA) {
      const frame = decodeAdhocData(payload);
      if (!frame) return;
      // Associate sender's UDP endpoint by MAC (supports both TCP+UDP LAN and UDP-only Playit clients)
      for (const c of clients.values()) {
        if (c.mac === frame.srcMac) {
          c.udpEndpoint = { address: rinfo.address, port: rinfo.port };
          c.lastSeen = Date.now();
          break;
        }
      }
      const room = rooms.get(frame.roomId);
      if (!room) return;
      const isBroadcast = frame.dstMac === 'FF:FF:FF:FF:FF:FF';
      for (const peer of room.players) {
        if (peer.mac === frame.srcMac) continue;
        if (!isBroadcast && peer.mac !== frame.dstMac) continue;
        if (peer.udpEndpoint) {
          udpServer.send(msg, peer.udpEndpoint.port, peer.udpEndpoint.address);
          totalRelayedPackets++;
        } else if (!peer.socket.destroyed) {
          peer.socket.write(msg);
          totalRelayedPackets++;
        }
      }
      return;
    }

    // Full Hub Control Plane over UDP (HELLO, LIST_ROOMS, JOIN_OR_HOST, AUTH_*, SOCIAL_SYNC, CHAT_SEND, FRIEND_ACTION, LEAVE_ROOM)
    let client = udpClients.get(endpointKey);
    if (!client || client.socket.destroyed) {
      if (hdr.opcode !== Opcode.HELLO) return; // Require HELLO to establish a UDP client session
      client = createUdpClient(rinfo);
    }
    client.udpEndpoint = { address: rinfo.address, port: rinfo.port };
    client.lastSeen = Date.now();
    handleClientPacket(client, hdr.opcode, payload);
  });

  // 3. HTTP REST API + Live SSE Stream + Official Website Server (port 8080)
  function sendJson(res, status, data) {
    const body = JSON.stringify(data);
    res.writeHead(status, {
      'content-type': 'application/json; charset=utf-8',
      'access-control-allow-origin': '*',
      'cache-control': 'no-store',
    });
    res.end(body);
  }

  function readJsonBody(req) {
    return new Promise((resolve, reject) => {
      let raw = '';
      req.on('data', (chunk) => {
        raw += chunk;
        if (raw.length > 65536) {
          reject(new Error('Body too large'));
          req.destroy();
        }
      });
      req.on('end', () => {
        try {
          resolve(raw ? JSON.parse(raw) : {});
        } catch (err) {
          reject(err);
        }
      });
      req.on('error', reject);
    });
  }

  function checkAuth(req) {
    const tok = req.headers['x-p5psp-secret'] || '';
    return tok === apiSecret;
  }

  function extractBearerToken(req) {
    const h = String(req.headers.authorization || '');
    if (h.toLowerCase().startsWith('bearer ')) return h.slice(7).trim();
    return String(req.headers['x-p5psp-token'] || '').trim();
  }

  function getAuthAccount(req) {
    const tok = extractBearerToken(req);
    if (!tok) return null;
    const acc = store.getAccountByToken(tok);
    return acc ? { account: acc, token: tok } : null;
  }

  const httpServer = http.createServer(async (req, res) => {
    const urlObj = new URL(req.url || '/', `http://${req.headers.host || 'localhost'}`);
    const pathname = urlObj.pathname;

    if (req.method === 'OPTIONS') {
      res.writeHead(204, {
        'access-control-allow-origin': '*',
        'access-control-allow-methods': 'GET, POST, DELETE, OPTIONS',
        'access-control-allow-headers': 'content-type, authorization, x-p5psp-secret, x-p5psp-token',
      });
      res.end();
      return;
    }

    const clientIp = String(req.headers['x-real-ip'] || req.headers['cf-connecting-ip'] || req.socket.remoteAddress || 'unknown');

    // --- Private Admin & Discord Sync Endpoints (strictly x-p5psp-secret) ---
    if (pathname === '/api/admin/overview' && req.method === 'GET') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      return sendJson(res, 200, getAdminOverview());
    }

    if (pathname === '/api/admin/discord-membership' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        const affected = store.setDiscordMembership(body.discordUserId, Boolean(body.inServer));
        if (!body.inServer) {
          for (const uname of affected) kickClientsForUsername(uname, 'Left P5PSP Discord Server');
        }
        return sendJson(res, 200, { ok: true, affected });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/admin/discord-members' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        const revoked = store.syncDiscordMembers(Array.isArray(body.memberIds) ? body.memberIds : []);
        for (const uname of revoked) kickClientsForUsername(uname, 'Join P5PSP Discord Server');
        return sendJson(res, 200, { ok: true, revoked });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/admin/account-action' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        if (body.action === 'kick') {
          kickClientsForUsername(body.username, 'Disconnected by server admin');
          return sendJson(res, 200, { ok: true });
        }
        const r = store.applyAdminAccountAction(body.username, body.action);
        if (r.error) return sendJson(res, 404, { error: r.error });
        if (['ban', 'unverify', 'delete'].includes(body.action)) {
          kickClientsForUsername(body.username, body.action === 'ban' ? 'Account suspended' : 'Verification revoked');
        }
        return sendJson(res, 200, { ok: true });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/admin/close-room' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        const room = rooms.get(Number(body.roomId));
        if (!room) return sendJson(res, 404, { error: 'Room not found' });
        for (const p of [...room.players]) leaveCurrentRoom(p);
        return sendJson(res, 200, { ok: true });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    // --- Web Accounts Disabled Gate (Accounts & Linking happen via PS5 + Discord only) ---
    if (disableWebAccounts && !checkAuth(req) &&
        (pathname.startsWith('/api/auth/') || pathname === '/api/chat' || pathname.startsWith('/api/accounts'))) {
      return sendJson(res, 403, { error: 'Web accounts are disabled — join Discord and link directly from your console.' });
    }

    // --- P5PSP User Accounts, Social, Chat & Security REST API ---
    if (pathname === '/api/auth/register' && req.method === 'POST') {
      if (!checkRateLimit(`auth:${clientIp}`, 15, 60000)) {
        return sendJson(res, 429, { error: 'Too many requests — please wait a minute' });
      }
      try {
        const body = await readJsonBody(req);
        const result = store.registerAccount({
          username: body.username,
          password: body.password,
          displayName: body.displayName,
          source: 'web',
        });
        if (result.error) return sendJson(res, 400, { error: result.error });
        broadcastSse('status', getStatusSnapshot());
        return sendJson(res, 201, {
          ok: true,
          token: result.token,
          account: store.publicAccount(result.account, getOnlineAccountMap(), HubStore.normalizeUsername(result.account.username)),
        });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/auth/login' && req.method === 'POST') {
      if (!checkRateLimit(`auth:${clientIp}`, 15, 60000)) {
        return sendJson(res, 429, { error: 'Too many login attempts — please wait a minute' });
      }
      try {
        const body = await readJsonBody(req);
        if (isLoginLocked(body.username)) {
          return sendJson(res, 429, { error: 'Account temporarily locked after failed attempts (wait 2 min)' });
        }
        const result = store.loginAccount({
          username: body.username,
          password: body.password,
          source: 'web',
        });
        if (result.error) {
          recordLoginFailure(body.username);
          return sendJson(res, 401, { error: result.error });
        }
        clearLoginFailures(body.username);
        return sendJson(res, 200, {
          ok: true,
          token: result.token,
          account: store.publicAccount(result.account, getOnlineAccountMap(), HubStore.normalizeUsername(result.account.username)),
        });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/auth/logout' && req.method === 'POST') {
      const tok = extractBearerToken(req);
      if (tok) store.revokeSession(tok);
      return sendJson(res, 200, { ok: true });
    }

    if (pathname === '/api/auth/me' && req.method === 'GET') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Not signed in' });
      const canon = HubStore.normalizeUsername(auth.account.username);
      const onlineMap = getOnlineAccountMap();
      const pub = store.publicAccount(auth.account, onlineMap, canon);
      const friendProfiles = (auth.account.friends || [])
        .map((uname) => store.accounts[HubStore.normalizeUsername(uname)])
        .filter(Boolean)
        .map((f) => store.publicAccount(f, onlineMap, canon));
      const incomingProfiles = (auth.account.incomingRequests || [])
        .map((uname) => store.accounts[HubStore.normalizeUsername(uname)])
        .filter(Boolean)
        .map((f) => store.publicAccount(f, onlineMap, canon));
      const outgoingProfiles = (auth.account.outgoingRequests || [])
        .map((uname) => store.accounts[HubStore.normalizeUsername(uname)])
        .filter(Boolean)
        .map((f) => store.publicAccount(f, onlineMap, canon));
      return sendJson(res, 200, { ok: true, account: pub, friendProfiles, incomingProfiles, outgoingProfiles });
    }

    if (pathname === '/api/auth/profile' && req.method === 'POST') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Not signed in' });
      try {
        const body = await readJsonBody(req);
        const canon = HubStore.normalizeUsername(auth.account.username);
        const updated = store.updateAccountProfile(canon, body);
        if (updated.error) return sendJson(res, 400, { error: updated.error });
        for (const c of clients.values()) {
          if (c.accountUsername && HubStore.normalizeUsername(c.accountUsername) === canon) {
            applyAccountToClient(c, updated.account, c.sessionToken, 'Profile updated');
          }
        }
        return sendJson(res, 200, { ok: true, account: store.publicAccount(updated.account, getOnlineAccountMap(), canon) });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/auth/playtime' && req.method === 'POST') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Not signed in' });
      try {
        const body = await readJsonBody(req);
        const canon = HubStore.normalizeUsername(auth.account.username);
        store.recordGamePlaytime(canon, body.discId, body.title, body.minutes || 1);
        return sendJson(res, 200, { ok: true, account: store.publicAccount(auth.account, getOnlineAccountMap(), canon) });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/auth/link-console' && req.method === 'POST') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Not signed in' });
      try {
        const body = await readJsonBody(req);
        const canon = HubStore.normalizeUsername(auth.account.username);
        const claimed = store.claimLinkCodeForAccount(body.code, canon);
        if (!claimed) return sendJson(res, 404, { error: 'Invalid or expired 6-char PS5 Link Code' });
        let pushedLive = false;
        for (const c of clients.values()) {
          if ((claimed.entry.clientId && c.id === claimed.entry.clientId) || c.mac === claimed.entry.mac) {
            applyAccountToClient(c, claimed.account, claimed.token, 'Linked from Web!');
            pushedLive = true;
          }
        }
        return sendJson(res, 200, {
          ok: true,
          pushedLive,
          mac: claimed.entry.mac,
          account: store.publicAccount(claimed.account, getOnlineAccountMap(), canon),
        });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if ((pathname === '/api/auth/friends' ||
         pathname === '/api/auth/friends/request' ||
         pathname === '/api/auth/friends/accept' ||
         pathname === '/api/auth/friends/decline' ||
         pathname === '/api/auth/friends/remove') && req.method === 'POST') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Not signed in' });
      if (!checkRateLimit(`social:${clientIp}`, 60, 60000)) {
        return sendJson(res, 429, { error: 'Rate limit exceeded' });
      }
      try {
        const body = await readJsonBody(req);
        const canon = HubStore.normalizeUsername(auth.account.username);
        let result;
        if (pathname === '/api/auth/friends/request') result = store.sendFriendRequest(canon, body.username);
        else if (pathname === '/api/auth/friends/accept') result = store.acceptFriendRequest(canon, body.username);
        else if (pathname === '/api/auth/friends/decline') result = store.declineFriendRequest(canon, body.username);
        else if (pathname === '/api/auth/friends/remove') result = store.removeFriend(canon, body.username);
        else result = store.toggleFriend(canon, body.username);
        if (result.error) return sendJson(res, 400, { error: result.error });
        pushSocialUpdateForUsername(auth.account.username);
        if (result.targetUsername) pushSocialUpdateForUsername(result.targetUsername);
        const onlineMap = getOnlineAccountMap();
        const friendProfiles = (auth.account.friends || [])
          .map((uname) => store.accounts[HubStore.normalizeUsername(uname)])
          .filter(Boolean)
          .map((f) => store.publicAccount(f, onlineMap, canon));
        return sendJson(res, 200, { ok: true, ...result, friendProfiles });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname === '/api/chat' && req.method === 'GET') {
      const ch = String(urlObj.searchParams.get('channel') || '');
      if (!ch.startsWith('room:') && !ch.startsWith('dm:')) {
        return sendJson(res, 403, { error: 'Global chat is disabled — use Room Chat or Friend DMs' });
      }
      if (ch.startsWith('dm:')) {
        const auth = getAuthAccount(req);
        if (!auth) return sendJson(res, 401, { error: 'Sign in required for Direct Messages' });
        const target = ch.slice(3);
        const key = makeDmChannelKey(auth.account.username, target);
        return sendJson(res, 200, { channel: key, messages: store.getChatMessages(key) });
      }
      return sendJson(res, 200, { channel: ch, messages: store.getChatMessages(ch) });
    }

    if (pathname === '/api/chat' && req.method === 'POST') {
      const auth = getAuthAccount(req);
      if (!auth) return sendJson(res, 401, { error: 'Sign in required to send messages' });
      if (!checkRateLimit(`chat:${auth.account.username}`, 30, 60000)) {
        return sendJson(res, 429, { error: 'Slow down — chat rate limit reached' });
      }
      try {
        const body = await readJsonBody(req);
        let channel = String(body.channel || '');
        if (!channel.startsWith('room:') && !channel.startsWith('dm:')) {
          return sendJson(res, 403, { error: 'Global chat is disabled — use Room Chat or Friend DMs' });
        }
        if (channel.startsWith('dm:')) {
          const target = channel.slice(3).replace(/^@/, '');
          if (!store.accounts[HubStore.normalizeUsername(target)]) {
            return sendJson(res, 404, { error: 'Recipient not found' });
          }
          channel = makeDmChannelKey(auth.account.username, target);
        }
        const saved = store.addChatMessage(channel, auth.account.username, auth.account.displayName, body.text);
        if (!saved) return sendJson(res, 400, { error: 'Empty message' });
        dispatchChatBroadcast(channel, saved);
        return sendJson(res, 201, { ok: true, message: saved });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }

    if (pathname.startsWith('/api/accounts/profile/') && req.method === 'GET') {
      const targetUser = decodeURIComponent(pathname.slice('/api/accounts/profile/'.length)).replace(/^@/, '');
      const acc = store.accounts[HubStore.normalizeUsername(targetUser)];
      if (!acc) return sendJson(res, 404, { error: 'Player profile not found' });
      const auth = getAuthAccount(req);
      const viewerCanon = auth ? HubStore.normalizeUsername(auth.account.username) : null;
      return sendJson(res, 200, { account: store.publicAccount(acc, getOnlineAccountMap(), viewerCanon) });
    }

    if (pathname === '/api/accounts' && req.method === 'GET') {
      const auth = getAuthAccount(req);
      const viewerCanon = auth ? HubStore.normalizeUsername(auth.account.username) : null;
      const onlineMap = getOnlineAccountMap();
      const qUser = (urlObj.searchParams.get('username') || '').trim();
      const qDiscord = (urlObj.searchParams.get('discordUserId') || '').trim();
      if (qUser) {
        const acc = store.accounts[HubStore.normalizeUsername(qUser)];
        if (!acc) return sendJson(res, 404, { error: 'Account not found' });
        return sendJson(res, 200, { account: store.publicAccount(acc, onlineMap, viewerCanon) });
      }
      if (qDiscord) {
        const acc = Object.values(store.accounts).find((a) => a.discordUserId === qDiscord);
        const linked = store.linkedProfiles[qDiscord] || null;
        if (!acc && !linked) return sendJson(res, 404, { error: 'No linked P5PSP account found' });
        return sendJson(res, 200, {
          account: acc ? store.publicAccount(acc, onlineMap, viewerCanon) : null,
          linked,
        });
      }
      const list = Object.values(store.accounts)
        .filter((a) => a.privacy !== 'private' || HubStore.normalizeUsername(a.username) === viewerCanon)
        .map((a) => store.publicAccount(a, onlineMap, viewerCanon))
        .sort((a, b) => (b.online - a.online) || ((b.stats?.totalMinutes || 0) - (a.stats?.totalMinutes || 0)))
        .slice(0, 50);
      return sendJson(res, 200, { total: Object.keys(store.accounts).length, accounts: list });
    }

    // REST API Endpoints
    if (pathname === '/api/status' && req.method === 'GET') {
      return sendJson(res, 200, getStatusSnapshot());
    }
    if (pathname === '/api/lobbies' && req.method === 'GET') {
      return sendJson(res, 200, {
        rooms: Array.from(rooms.values()).map(publicRoomSummary),
        onlinePlayers: clients.size,
      });
    }
    if (pathname === '/api/compat' && req.method === 'GET') {
      const q = (urlObj.searchParams.get('q') || '').trim().toLowerCase();
      const status = (urlObj.searchParams.get('status') || '').trim().toLowerCase();
      const filtered = store.compat.filter((g) => {
        const matchQ = !q || g.title.toLowerCase().includes(q) || g.discId.toLowerCase().includes(q);
        const matchS = !status || status === 'all' || g.status.toLowerCase() === status;
        return matchQ && matchS;
      });
      return sendJson(res, 200, { total: filtered.length, games: filtered });
    }
    if (pathname === '/api/compat' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        const saved = store.upsertCompat(body);
        if (!saved) return sendJson(res, 400, { error: 'discId required' });
        broadcastSse('compat_updated', saved);
        return sendJson(res, 200, saved);
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }
    if (pathname === '/api/releases' && req.method === 'GET') {
      const hasPkg = fs.existsSync(path.join(distDir, 'PPSA99201.ffpfsc'));
      return sendJson(res, 200, {
        packageAvailable: hasPkg,
        downloadUrl: '/downloads/PPSA99201.ffpfsc',
        releases: store.releases,
      });
    }
    if (pathname === '/api/discord/link' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        const key = String(body.code || '').trim().toUpperCase();
        const pending = store.pendingLinkCodes.get(key);
        let acctUser = null;
        if (pending) {
          for (const c of clients.values()) {
            if ((pending.clientId && c.id === pending.clientId) || c.mac === pending.mac) {
              acctUser = c.accountUsername || null;
              break;
            }
          }
        }
        const result = store.claimLinkCode(body.code, body.discordUserId, body.discordTag, acctUser, body.platform || 'PS5');
        if (!result) return sendJson(res, 404, { error: 'Invalid or expired console link code' });
        let pushedLive = false;
        if (result.account && result.token) {
          for (const c of clients.values()) {
            if ((result.linked.clientId && c.id === result.linked.clientId) || c.mac === result.linked.mac) {
              applyAccountToClient(c, result.account, result.token, `Verified via Discord (${result.linked.platform})`);
              pushedLive = true;
            }
          }
        }
        broadcastSse('status', getStatusSnapshot());
        return sendJson(res, 200, { ok: true, pushedLive, linked: result.linked });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }
    if (pathname === '/api/modlogs' && req.method === 'GET') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      const userId = urlObj.searchParams.get('userId');
      if (userId) return sendJson(res, 200, { warnings: store.getWarnings(userId) });
      return sendJson(res, 200, { logs: store.modLogs.slice(-50).reverse() });
    }
    if (pathname === '/api/modlogs' && req.method === 'POST') {
      if (!checkAuth(req)) return sendJson(res, 401, { error: 'Unauthorized' });
      try {
        const body = await readJsonBody(req);
        if (body.action === 'clearwarns' && body.targetId) {
          const cleared = store.clearWarnings(body.targetId);
          return sendJson(res, 200, { ok: true, cleared });
        }
        const rec = store.addModLog(body);
        return sendJson(res, 200, { ok: true, record: rec, totalWarnings: store.getWarnings(body.targetId).length });
      } catch {
        return sendJson(res, 400, { error: 'Invalid JSON' });
      }
    }
    if (pathname === '/api/events' && req.method === 'GET') {
      req.setTimeout(0);
      res.setTimeout(0);
      res.writeHead(200, {
        'content-type': 'text/event-stream; charset=utf-8',
        'cache-control': 'no-cache',
        connection: 'keep-alive',
        'access-control-allow-origin': '*',
      });
      res.write(`event: status\ndata: ${JSON.stringify(getStatusSnapshot())}\n\n`);
      sseClients.add(res);
      const keepAlive = setInterval(() => {
        if (!res.writableEnded) {
          try {
            res.write(': keepalive\n\n');
          } catch {}
        }
      }, 25000);
      keepAlive.unref();
      req.on('close', () => {
        clearInterval(keepAlive);
        sseClients.delete(res);
      });
      return;
    }

    // Serve latest built PS5 .ffpfsc package directly from Website Download button!
    if (pathname === '/downloads/PPSA99201.ffpfsc' && req.method === 'GET') {
      const pkgPath = path.join(distDir, 'PPSA99201.ffpfsc');
      if (!fs.existsSync(pkgPath)) {
        return sendJson(res, 404, { error: 'PPSA99201.ffpfsc not built yet (run bash ps5/tools/package_ps5.sh ffpfsc)' });
      }
      store.downloadCount++;
      store.save();
      const stat = fs.statSync(pkgPath);
      res.writeHead(200, {
        'content-type': 'application/octet-stream',
        'content-length': stat.size,
        'content-disposition': 'attachment; filename="PPSA99201.ffpfsc"',
      });
      fs.createReadStream(pkgPath).pipe(res);
      return;
    }

    // Static Website Files
    const relPath = pathname === '/' ? '/index.html' : pathname;
    const resolved = path.resolve(websiteDir, '.' + relPath);
    if (!resolved.startsWith(path.resolve(websiteDir))) {
      res.writeHead(403);
      res.end('Forbidden');
      return;
    }
    if (fs.existsSync(resolved) && fs.statSync(resolved).isFile()) {
      const ext = path.extname(resolved).toLowerCase();
      res.writeHead(200, { 'content-type': MIME_TYPES[ext] || 'application/octet-stream' });
      fs.createReadStream(resolved).pipe(res);
      return;
    }
    res.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' });
    res.end('Not found');
  });

  // Periodic stale client pruning (90s idle timeout)
  const pruneTimer = setInterval(() => {
    const cutoff = Date.now() - 90000;
    for (const c of clients.values()) {
      if (c.lastSeen < cutoff) c.socket.destroy();
    }
  }, 30000);
  pruneTimer.unref();

  httpServer.requestTimeout = 0;

  return {
    store,
    async start() {
      await new Promise((resolve) => tcpServer.listen(hubPort, host, resolve));
      const boundHubPort = tcpServer.address().port;
      await new Promise((resolve) => udpServer.bind(boundHubPort, host, resolve));
      await new Promise((resolve) => httpServer.listen(httpPort, host, resolve));
      return {
        httpPort: httpServer.address().port,
        hubPort: boundHubPort,
      };
    },
    async stop() {
      clearInterval(pruneTimer);
      for (const res of sseClients) res.end();
      sseClients.clear();
      for (const c of clients.values()) c.socket.destroy();
      await Promise.all([
        new Promise((r) => httpServer.close(r)),
        new Promise((r) => tcpServer.close(r)),
        new Promise((r) => udpServer.close(r)),
      ]);
    },
  };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const srv = createP5PspHubServer();
  srv.start().then(({ httpPort, hubPort }) => {
    console.log(`[P5PSP Hub] Website & API listening on http://0.0.0.0:${httpPort}`);
    console.log(`[P5PSP Hub] Binary Ad-Hoc TCP + UDP Relay listening on 0.0.0.0:${hubPort}`);
  });
}
