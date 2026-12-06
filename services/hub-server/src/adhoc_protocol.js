// Clean-room P5PSP Binary Ad-Hoc Hub Protocol ("P5NH" v1)
// Shared wire format with C++ PS5 client (src/core/net/adhoc_hub.hpp/.cpp).

export const MAGIC = 0x484e3550; // "P5NH" little-endian
export const VERSION = 1;
export const HEADER_SIZE = 16;

export const Opcode = {
  HELLO: 0x01,
  HELLO_ACK: 0x02,
  LIST_ROOMS: 0x03,
  ROOM_LIST: 0x04,
  JOIN_OR_HOST_ROOM: 0x05,
  ROOM_JOINED: 0x06,
  LEAVE_ROOM: 0x07,
  ADHOC_DATA: 0x10,
  LAN_BEACON: 0x20,
  AUTH_REGISTER: 0x30,
  AUTH_LOGIN: 0x31,
  AUTH_TOKEN: 0x32,
  AUTH_LOGOUT: 0x33,
  AUTH_RESULT: 0x34,
  CHAT_SEND: 0x35,
  CHAT_MSG: 0x36,
  SOCIAL_SYNC: 0x37,
  SOCIAL_STATE: 0x38,
  FRIEND_ACTION: 0x39,
};

export function readCString(buf, offset, maxLen) {
  let end = offset;
  const limit = Math.min(buf.length, offset + maxLen);
  while (end < limit && buf[end] !== 0) end++;
  return buf.subarray(offset, end).toString('utf8').trim();
}

export function writeCString(buf, offset, maxLen, str) {
  buf.fill(0, offset, offset + maxLen);
  if (!str) return;
  const bytes = Buffer.from(String(str), 'utf8');
  bytes.copy(buf, offset, 0, Math.min(bytes.length, maxLen - 1));
}

export function formatMac(buf, offset = 0) {
  const parts = [];
  for (let i = 0; i < 6; i++) {
    parts.push((buf[offset + i] ?? 0).toString(16).padStart(2, '0').toUpperCase());
  }
  return parts.join(':');
}

export function writeMac(buf, offset, macStr) {
  const parts = String(macStr || '02:P5:50:13:60:01').split(':');
  for (let i = 0; i < 6; i++) {
    const v = parseInt(parts[i], 16);
    buf[offset + i] = Number.isFinite(v) ? (v & 0xff) : 0;
  }
}

export function encodePacket(opcode, payload = Buffer.alloc(0), seq = 0) {
  const out = Buffer.alloc(HEADER_SIZE + payload.length);
  out.writeUInt32LE(MAGIC, 0);
  out.writeUInt8(VERSION, 4);
  out.writeUInt8(opcode, 5);
  out.writeUInt16LE(payload.length, 6);
  out.writeUInt32LE(seq >>> 0, 8);
  out.writeUInt32LE(0, 12);
  if (payload.length > 0) payload.copy(out, HEADER_SIZE);
  return out;
}

export function decodeHeader(buf, offset = 0) {
  if (buf.length - offset < HEADER_SIZE) return null;
  const magic = buf.readUInt32LE(offset);
  if (magic !== MAGIC) return { invalid: true };
  return {
    invalid: false,
    version: buf.readUInt8(offset + 4),
    opcode: buf.readUInt8(offset + 5),
    payloadLen: buf.readUInt16LE(offset + 6),
    seq: buf.readUInt32LE(offset + 8),
  };
}

export function decodeHello(payload) {
  if (payload.length < 95) return null;
  return {
    macBytes: Buffer.from(payload.subarray(0, 6)),
    mac: formatMac(payload, 0),
    nickname: readCString(payload, 6, 24) || 'Player',
    discId: readCString(payload, 30, 16),
    gameTitle: readCString(payload, 46, 48),
    flags: payload.readUInt8(94),
  };
}

export function encodeHelloAck({ onlinePlayers, activeRooms, uptimeSec, linkCode }) {
  const p = Buffer.alloc(20);
  p.writeUInt32LE(onlinePlayers >>> 0, 0);
  p.writeUInt32LE(activeRooms >>> 0, 4);
  p.writeUInt32LE(uptimeSec >>> 0, 8);
  writeCString(p, 12, 8, linkCode || '');
  return encodePacket(Opcode.HELLO_ACK, p);
}

// Room entry: 96 bytes
// [0..3] room_id, [4..19] disc_id[16], [20..67] game_title[48], [68..91] host_nick[24],
// [92] players, [93] max_players, [94] mode (1=Online), [95] reserved
export function encodeRoomList(rooms) {
  const count = Math.min(rooms.length, 32);
  const p = Buffer.alloc(2 + count * 96);
  p.writeUInt16LE(count, 0);
  for (let i = 0; i < count; i++) {
    const r = rooms[i];
    const base = 2 + i * 96;
    p.writeUInt32LE(r.id >>> 0, base + 0);
    writeCString(p, base + 4, 16, r.discId);
    writeCString(p, base + 20, 48, r.gameTitle);
    writeCString(p, base + 68, 24, r.hostNick);
    p.writeUInt8(Math.min(255, r.players.length), base + 92);
    p.writeUInt8(Math.min(255, r.maxPlayers || 4), base + 93);
    p.writeUInt8(1, base + 94);
    p.writeUInt8(r.allowCheats ? 1 : 0, base + 95);
  }
  return encodePacket(Opcode.ROOM_LIST, p);
}

export function decodeJoinOrHost(payload) {
  if (payload.length < 69) return null;
  const rawMax = payload.readUInt8(68);
  const allowCheats = (rawMax & 0x80) !== 0;
  const maxPlayers = Math.max(2, Math.min(8, (rawMax & 0x7f) || 4));
  return {
    discId: readCString(payload, 0, 16) || 'GENERIC',
    gameTitle: readCString(payload, 16, 48) || 'PSP Game',
    roomId: payload.readUInt32LE(64),
    maxPlayers,
    allowCheats,
  };
}

export function encodeRoomJoined(room) {
  const peers = room.players.slice(0, 8);
  const p = Buffer.alloc(5 + peers.length * 30);
  p.writeUInt32LE(room.id >>> 0, 0);
  p.writeUInt8(peers.length, 4);
  for (let i = 0; i < peers.length; i++) {
    const base = 5 + i * 30;
    if (peers[i].macBytes && peers[i].macBytes.length === 6) {
      peers[i].macBytes.copy(p, base);
    } else {
      writeMac(p, base, peers[i].mac);
    }
    writeCString(p, base + 6, 24, peers[i].nickname);
  }
  return encodePacket(Opcode.ROOM_JOINED, p);
}

export function decodeAdhocData(payload) {
  if (payload.length < 22) return null;
  const dataLen = payload.readUInt16LE(20);
  if (payload.length < 22 + dataLen) return null;
  return {
    roomId: payload.readUInt32LE(0),
    srcMac: formatMac(payload, 4),
    dstMac: formatMac(payload, 10),
    sport: payload.readUInt16LE(16),
    dport: payload.readUInt16LE(18),
    dataLen,
    data: payload.subarray(22, 22 + dataLen),
  };
}

// Account Auth binary wire codecs (P5NH v1)
// AUTH_REGISTER (0x30): username[24] + password[32] + displayName[24] = 80 bytes
export function decodeAuthRegister(payload) {
  if (payload.length < 56) return null;
  return {
    username: readCString(payload, 0, 24),
    password: readCString(payload, 24, 32),
    displayName: payload.length >= 80 ? readCString(payload, 56, 24) : '',
  };
}

// AUTH_LOGIN (0x31): username[24] + password[32] = 56 bytes
export function decodeAuthLogin(payload) {
  if (payload.length < 56) return null;
  return {
    username: readCString(payload, 0, 24),
    password: readCString(payload, 24, 32),
  };
}

// AUTH_TOKEN (0x32): token[64] = 64 bytes
export function decodeAuthToken(payload) {
  if (payload.length < 16) return null;
  return {
    token: readCString(payload, 0, Math.min(64, payload.length)),
  };
}

// AUTH_RESULT (0x34): 168 bytes
// [0] status (0=Guest/LoggedOut, 1=SignedIn, 2=Error)
// [1] role (0=player, 1=mod, 2=admin)
// [2..3] roomsHosted (u16), [4..5] roomsJoined (u16), [6..7] friendsOnline (u16)
// [8..31] username[24], [32..55] displayName[24], [56..119] token[64], [120..167] message[48]
export function encodeAuthResult({
  status = 0,
  role = 'player',
  roomsHosted = 0,
  roomsJoined = 0,
  friendsOnline = 0,
  username = '',
  displayName = '',
  token = '',
  message = '',
}) {
  const p = Buffer.alloc(168);
  const roleCode = role === 'admin' ? 2 : role === 'mod' ? 1 : 0;
  p.writeUInt8(status & 0xff, 0);
  p.writeUInt8(roleCode, 1);
  p.writeUInt16LE(Math.min(65535, roomsHosted >>> 0), 2);
  p.writeUInt16LE(Math.min(65535, roomsJoined >>> 0), 4);
  p.writeUInt16LE(Math.min(65535, friendsOnline >>> 0), 6);
  writeCString(p, 8, 24, username);
  writeCString(p, 32, 24, displayName);
  writeCString(p, 56, 64, token);
  writeCString(p, 120, 48, message);
  return encodePacket(Opcode.AUTH_RESULT, p);
}

// CHAT_SEND (0x35): channelType(u8: 0=Global, 1=Room, 2=DM) + target[24] + text[120] = 145 bytes
export function decodeChatSend(payload) {
  if (payload.length < 26) return null;
  return {
    channelType: payload.readUInt8(0),
    target: readCString(payload, 1, 24),
    text: readCString(payload, 25, Math.min(120, payload.length - 25)),
  };
}

// CHAT_MSG (0x36): channelType(u8) + sender[24] + text[120] = 145 bytes
export function encodeChatMsg({ channelType = 0, sender = '', text = '' }) {
  const p = Buffer.alloc(145);
  p.writeUInt8(channelType & 0xff, 0);
  writeCString(p, 1, 24, sender);
  writeCString(p, 25, 120, text);
  return encodePacket(Opcode.CHAT_MSG, p);
}

// SOCIAL_STATE (0x38): friendCount(u8) + reqCount(u8) + entries[N * 57]
// Entry: username[24] + status(u8: 0=Offline, 1=Online, 2=InGame, 3=IncomingReq) + playing[32]
export function encodeSocialState(entries) {
  const list = (entries || []).slice(0, 16);
  const p = Buffer.alloc(2 + list.length * 57);
  const friendCount = list.filter((e) => e.status !== 3).length;
  const reqCount = list.filter((e) => e.status === 3).length;
  p.writeUInt8(friendCount, 0);
  p.writeUInt8(reqCount, 1);
  for (let i = 0; i < list.length; i++) {
    const base = 2 + i * 57;
    writeCString(p, base, 24, list[i].username);
    p.writeUInt8(list[i].status & 0xff, base + 24);
    writeCString(p, base + 25, 32, list[i].playing || '');
  }
  return encodePacket(Opcode.SOCIAL_STATE, p);
}

// FRIEND_ACTION (0x39): action(u8: 0=Request, 1=Accept, 2=Decline, 3=Remove) + username[24] = 25 bytes
export function decodeFriendAction(payload) {
  if (payload.length < 25) return null;
  return {
    action: payload.readUInt8(0),
    username: readCString(payload, 1, 24),
  };
}
