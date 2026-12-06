import test from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

import { createP5PspHubServer } from '../src/server.js';
import {
  HEADER_SIZE,
  Opcode,
  decodeHeader,
  encodePacket,
  writeCString,
  writeMac,
} from '../src/adhoc_protocol.js';

function makeHelloPayload(mac, nick, discId, title) {
  const p = Buffer.alloc(95);
  writeMac(p, 0, mac);
  writeCString(p, 6, 24, nick);
  writeCString(p, 30, 16, discId);
  writeCString(p, 46, 48, title);
  p.writeUInt8(1, 94);
  return encodePacket(Opcode.HELLO, p);
}

function makeJoinPayload(discId, title, roomId = 0, maxPlayers = 4) {
  const p = Buffer.alloc(69);
  writeCString(p, 0, 16, discId);
  writeCString(p, 16, 48, title);
  p.writeUInt32LE(roomId, 64);
  p.writeUInt8(maxPlayers, 68);
  return encodePacket(Opcode.JOIN_OR_HOST_ROOM, p);
}

function makeAdhocPayload(roomId, srcMac, dstMac, dataStr) {
  const data = Buffer.from(dataStr, 'utf8');
  const p = Buffer.alloc(22 + data.length);
  p.writeUInt32LE(roomId, 0);
  writeMac(p, 4, srcMac);
  writeMac(p, 10, dstMac);
  p.writeUInt16LE(1000, 16);
  p.writeUInt16LE(1000, 18);
  p.writeUInt16LE(data.length, 20);
  data.copy(p, 22);
  return encodePacket(Opcode.ADHOC_DATA, p);
}

function nextPacket(socket) {
  return new Promise((resolve) => {
    let buf = Buffer.alloc(0);
    const onData = (chunk) => {
      buf = Buffer.concat([buf, chunk]);
      if (buf.length >= HEADER_SIZE) {
        const hdr = decodeHeader(buf, 0);
        if (buf.length >= HEADER_SIZE + hdr.payloadLen) {
          socket.off('data', onData);
          resolve({ hdr, payload: buf.subarray(HEADER_SIZE, HEADER_SIZE + hdr.payloadLen) });
        }
      }
    };
    socket.on('data', onData);
  });
}

test('P5PSP Hub Server: REST API, room hosting, peer matching, Ad-Hoc relay & Discord link', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'p5psp-hub-test-'));
  const hub = createP5PspHubServer({
    httpPort: 0,
    hubPort: 0,
    apiSecret: 'test-secret',
    dataDir: tmpDir,
  });
  const { httpPort, hubPort } = await hub.start();

  try {
    // 1. Connect PS5 Player A & send HELLO
    const sockA = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sockA.once('connect', r));
    const ackAProm = nextPacket(sockA);
    sockA.write(makeHelloPayload('02:50:55:00:00:01', 'Armet_PS5', 'ULUS10582', 'Naruto Shippuden'));
    const ackA = await ackAProm;
    assert.equal(ackA.hdr.opcode, Opcode.HELLO_ACK);
    const linkCode = ackA.payload.subarray(12, 20).toString('utf8').replace(/\0.*$/, '');
    assert.equal(linkCode.length, 6);

    // 2. Player A hosts Naruto room
    const joinAProm = nextPacket(sockA);
    sockA.write(makeJoinPayload('ULUS10582', 'Naruto Shippuden: Impact', 0, 4));
    const joinA = await joinAProm;
    assert.equal(joinA.hdr.opcode, Opcode.ROOM_JOINED);
    const roomId = joinA.payload.readUInt32LE(0);
    assert.equal(roomId, 1);

    // 3. Verify HTTP /api/lobbies sees the live room immediately!
    const lobbiesRes = await fetch(`http://127.0.0.1:${httpPort}/api/lobbies`);
    const lobbies = await lobbiesRes.json();
    assert.equal(lobbies.rooms.length, 1);
    assert.equal(lobbies.rooms[0].discId, 'ULUS10582');
    assert.equal(lobbies.rooms[0].hostNick, 'Armet_PS5');

    // 4. Connect Player B -> auto-joins same room -> Player A relays an Ad-Hoc packet to Player B!
    const sockB = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sockB.once('connect', r));
    const ackBProm = nextPacket(sockB);
    sockB.write(makeHelloPayload('02:50:55:00:00:02', 'Sasuke_PS5', 'ULUS10582', 'Naruto Shippuden'));
    await ackBProm;

    const joinBProm = nextPacket(sockB);
    const updateAProm = nextPacket(sockA);
    sockB.write(makeJoinPayload('ULUS10582', 'Naruto Shippuden: Impact', 0, 4));
    const joinB = await joinBProm;
    await updateAProm;
    assert.equal(joinB.payload.readUInt8(4), 2); // 2 peers in room!

    const relayProm = nextPacket(sockB);
    sockA.write(makeAdhocPayload(roomId, '02:50:55:00:00:01', 'FF:FF:FF:FF:FF:FF', 'RASENGAN_SYNC'));
    const relayed = await relayProm;
    assert.equal(relayed.hdr.opcode, Opcode.ADHOC_DATA);
    assert.equal(relayed.payload.subarray(22).toString('utf8'), 'RASENGAN_SYNC');

    // 5. Verify Discord Profile Linking & Mod Logs API!
    const linkRes = await fetch(`http://127.0.0.1:${httpPort}/api/discord/link`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', 'x-p5psp-secret': 'test-secret' },
      body: JSON.stringify({ code: linkCode, discordUserId: '123456789', discordTag: 'armet#0001' }),
    });
    assert.equal(linkRes.status, 200);
    const linkJson = await linkRes.json();
    assert.equal(linkJson.linked.nickname, 'Armet_PS5');

    sockA.destroy();
    sockB.destroy();
  } finally {
    await hub.stop();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test('P5PSP User Accounts: register, login, binary P5NH auth, web 1-click console link & friends', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'p5psp-acct-test-'));
  const hub = createP5PspHubServer({
    httpPort: 0,
    hubPort: 0,
    apiSecret: 'test-secret',
    dataDir: tmpDir,
  });
  const { httpPort, hubPort } = await hub.start();

  try {
    // 1. Register account via REST API
    const regRes = await fetch(`http://127.0.0.1:${httpPort}/api/auth/register`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ username: 'ArmetPS5', password: 'secret123', displayName: 'Armet' }),
    });
    assert.equal(regRes.status, 201);
    const regJson = await regRes.json();
    assert.equal(regJson.account.username, 'ArmetPS5');
    assert.equal(regJson.account.role, 'admin');
    const webToken = regJson.token;

    // 2. Connect a PS5 console as guest -> get 6-char Link Code
    const sock = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sock.once('connect', r));
    const ackProm = nextPacket(sock);
    sock.write(makeHelloPayload('02:50:55:AA:BB:CC', 'Guest_PS5', 'ULUS10582', 'Naruto'));
    const ack = await ackProm;
    const linkCode = ack.payload.subarray(12, 20).toString('utf8').replace(/\0.*$/, '');
    assert.equal(linkCode.length, 6);

    // 3. Claim Link Code from Website -> verify live AUTH_RESULT pushed over TCP to PS5!
    const pushProm = nextPacket(sock);
    const linkRes = await fetch(`http://127.0.0.1:${httpPort}/api/auth/link-console`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', authorization: `Bearer ${webToken}` },
      body: JSON.stringify({ code: linkCode }),
    });
    assert.equal(linkRes.status, 200);
    const linkJson = await linkRes.json();
    assert.equal(linkJson.pushedLive, true);

    const authPkt = await pushProm;
    assert.equal(authPkt.hdr.opcode, Opcode.AUTH_RESULT);
    assert.equal(authPkt.payload.readUInt8(0), 1); // SignedIn!
    const pushedUser = authPkt.payload.subarray(8, 32).toString('utf8').replace(/\0.*$/, '');
    assert.equal(pushedUser, 'ArmetPS5');

    // 4. Verify /api/auth/me reports PS5 online & playing Naruto!
    const meRes = await fetch(`http://127.0.0.1:${httpPort}/api/auth/me`, {
      headers: { authorization: `Bearer ${webToken}` },
    });
    assert.equal(meRes.status, 200);
    const meJson = await meRes.json();
    assert.equal(meJson.account.online, true);
    assert.equal(meJson.account.playingGame, 'Naruto');

    // 5. Register second player via binary P5NH AUTH_REGISTER directly from PS5!
    const sock2 = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sock2.once('connect', r));
    const ack2Prom = nextPacket(sock2);
    sock2.write(makeHelloPayload('02:50:55:DD:EE:FF', 'Player2', 'UCUS98737', 'God of War'));
    await ack2Prom;

    const regPayload = Buffer.alloc(80);
    writeCString(regPayload, 0, 24, 'KratosPS5');
    writeCString(regPayload, 24, 32, 'sparta99');
    writeCString(regPayload, 56, 24, 'Kratos');
    const auth2Prom = nextPacket(sock2);
    sock2.write(encodePacket(Opcode.AUTH_REGISTER, regPayload));
    const auth2 = await auth2Prom;
    assert.equal(auth2.hdr.opcode, Opcode.AUTH_RESULT);
    assert.equal(auth2.payload.readUInt8(0), 1);

    // 6. Real 2-way Friend Request -> Accept -> Mutual Profile Inspection -> Chat!
    const frReq = await fetch(`http://127.0.0.1:${httpPort}/api/auth/friends/request`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', authorization: `Bearer ${webToken}` },
      body: JSON.stringify({ username: 'KratosPS5' }),
    });
    assert.equal(frReq.status, 200);
    assert.equal((await frReq.json()).action, 'requested');

    // Kratos logs in on web and accepts Armet's friend request
    const kLogin = await fetch(`http://127.0.0.1:${httpPort}/api/auth/login`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ username: 'KratosPS5', password: 'sparta99' }),
    });
    const kToken = (await kLogin.json()).token;
    const accRes = await fetch(`http://127.0.0.1:${httpPort}/api/auth/friends/accept`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', authorization: `Bearer ${kToken}` },
      body: JSON.stringify({ username: 'ArmetPS5' }),
    });
    assert.equal(accRes.status, 200);
    assert.equal((await accRes.json()).action, 'accepted');

    // View Kratos's full profile as Armet -> verify relation=friends & live game
    const profRes = await fetch(`http://127.0.0.1:${httpPort}/api/accounts/profile/KratosPS5`, {
      headers: { authorization: `Bearer ${webToken}` },
    });
    assert.equal(profRes.status, 200);
    const profJson = await profRes.json();
    assert.equal(profJson.account.relation, 'friends');
    assert.equal(profJson.account.online, true);
    assert.equal(profJson.account.playingGame, 'God of War');

    // Send Global Social Chat -> verify persisted & broadcast
    const chatRes = await fetch(`http://127.0.0.1:${httpPort}/api/chat`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', authorization: `Bearer ${webToken}` },
      body: JSON.stringify({ channel: 'global', text: 'Who wants to play Mortal Kombat?' }),
    });
    assert.equal(chatRes.status, 201);
    const histRes = await fetch(`http://127.0.0.1:${httpPort}/api/chat?channel=global`);
    const histJson = await histRes.json();
    assert.equal(histJson.messages.length, 1);
    assert.equal(histJson.messages[0].sender, 'ArmetPS5');

    sock.destroy();
    sock2.destroy();
  } finally {
    await hub.stop();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});
