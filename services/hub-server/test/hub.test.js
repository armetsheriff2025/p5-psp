import test from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';
import dgram from 'node:dgram';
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

function makeJoinPayload(discId, title, roomId = 0, maxPlayers = 4, allowCheats = false) {
  const p = Buffer.alloc(69);
  writeCString(p, 0, 16, discId);
  writeCString(p, 16, 48, title);
  p.writeUInt32LE(roomId, 64);
  p.writeUInt8((maxPlayers & 0x7f) | (allowCheats ? 0x80 : 0), 68);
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

test('P5PSP Hub Server: Discord membership gate, platform link, Ad-Hoc relay & clean public status', async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'p5psp-hub-test-'));
  const hub = createP5PspHubServer({
    httpPort: 0,
    hubPort: 0,
    apiSecret: 'test-secret',
    dataDir: tmpDir,
    requireDiscordGate: true,
    disableWebAccounts: true,
  });
  const { httpPort, hubPort } = await hub.start();

  try {
    // 1. Public website login/accounts/global chat must be blocked (403)!
    const blockedWeb = await fetch(`http://127.0.0.1:${httpPort}/api/auth/login`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ username: 'test', password: 'pw' }),
    });
    assert.equal(blockedWeb.status, 403);

    const blockedGlobal = await fetch(`http://127.0.0.1:${httpPort}/api/chat?channel=global`, {
      headers: { 'x-p5psp-secret': 'test-secret' },
    });
    assert.equal(blockedGlobal.status, 403);

    // 2. Public /api/status must NOT leak downloads, hubPort, IPs, or internal counters!
    const pubStatus = await (await fetch(`http://127.0.0.1:${httpPort}/api/status`)).json();
    assert.equal(pubStatus.downloads, undefined);
    assert.equal(pubStatus.hubPort, undefined);
    assert.equal(pubStatus.publicDomain, undefined);

    // 3. Connect PS5 Player A (unlinked) -> hosting room MUST be rejected until Discord-linked!
    const sockA = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sockA.once('connect', r));
    const ackAProm = nextPacket(sockA);
    sockA.write(makeHelloPayload('02:50:55:00:00:01', 'Armet_PS5', 'ULUS10582', 'Naruto Shippuden'));
    const ackA = await ackAProm;
    assert.equal(ackA.hdr.opcode, Opcode.HELLO_ACK);
    const linkCodeA = ackA.payload.subarray(12, 20).toString('utf8').replace(/\0.*$/, '');
    assert.equal(linkCodeA.length, 6);

    const rejectProm = nextPacket(sockA);
    sockA.write(makeJoinPayload('ULUS10582', 'Naruto Shippuden', 0, 4, true));
    const rejectPkt = await rejectProm;
    assert.equal(rejectPkt.hdr.opcode, Opcode.AUTH_RESULT);
    assert.equal(rejectPkt.payload.readUInt8(0), 2); // Error: Join Discord & run /link-ps5!

    // 4. Link Player A via Discord /link-ps5 (PS5 platform) -> live AUTH_RESULT pushed & now allowed to host!
    const authAProm = nextPacket(sockA);
    const linkA = await fetch(`http://127.0.0.1:${httpPort}/api/discord/link`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', 'x-p5psp-secret': 'test-secret' },
      body: JSON.stringify({ code: linkCodeA, platform: 'PS5', discordUserId: '111111', discordTag: 'armet' }),
    });
    assert.equal(linkA.status, 200);
    const linkAJson = await linkA.json();
    assert.equal(linkAJson.pushedLive, true);
    assert.equal(linkAJson.linked.platform, 'PS5');
    const authAPkt = await authAProm;
    assert.equal(authAPkt.hdr.opcode, Opcode.AUTH_RESULT);
    assert.equal(authAPkt.payload.readUInt8(0), 1);

    // Wait briefly for SOCIAL_STATE packet to drain, then host room with Cheats Allowed!
    await new Promise((r) => setTimeout(r, 30));
    const joinAProm = nextPacket(sockA);
    sockA.write(makeJoinPayload('ULUS10582', 'Naruto Shippuden: Impact', 0, 4, true));
    const joinA = await joinAProm;
    assert.equal(joinA.hdr.opcode, Opcode.ROOM_JOINED);
    const roomId = joinA.payload.readUInt32LE(0);
    assert.equal(roomId, 1);

    // 5. Connect & link Player B -> joins room -> Ad-Hoc packet relayed!
    const sockB = net.createConnection({ port: hubPort, host: '127.0.0.1' });
    await new Promise((r) => sockB.once('connect', r));
    const ackBProm = nextPacket(sockB);
    sockB.write(makeHelloPayload('02:50:55:00:00:02', 'Sasuke_PS5', 'ULUS10582', 'Naruto Shippuden'));
    const ackB = await ackBProm;
    const linkCodeB = ackB.payload.subarray(12, 20).toString('utf8').replace(/\0.*$/, '');
    await fetch(`http://127.0.0.1:${httpPort}/api/discord/link`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', 'x-p5psp-secret': 'test-secret' },
      body: JSON.stringify({ code: linkCodeB, platform: 'PS5', discordUserId: '222222', discordTag: 'sasuke' }),
    });
    await new Promise((r) => setTimeout(r, 30));

    const joinBProm = nextPacket(sockB);
    const updateAProm = nextPacket(sockA);
    sockB.write(makeJoinPayload('ULUS10582', 'Naruto Shippuden: Impact', 0, 4, false));
    const joinB = await joinBProm;
    await updateAProm;
    assert.equal(joinB.payload.readUInt8(4), 2);

    const relayProm = nextPacket(sockB);
    sockA.write(makeAdhocPayload(roomId, '02:50:55:00:00:01', 'FF:FF:FF:FF:FF:FF', 'RASENGAN_SYNC'));
    const relayed = await relayProm;
    assert.equal(relayed.hdr.opcode, Opcode.ADHOC_DATA);
    assert.equal(relayed.payload.subarray(22).toString('utf8'), 'RASENGAN_SYNC');

    // 6. Player B leaves Discord server -> immediately unverified & removed from active room!
    const leaveRes = await fetch(`http://127.0.0.1:${httpPort}/api/admin/discord-membership`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', 'x-p5psp-secret': 'test-secret' },
      body: JSON.stringify({ discordUserId: '222222', inServer: false }),
    });
    assert.equal(leaveRes.status, 200);
    const adminOverview = await (await fetch(`http://127.0.0.1:${httpPort}/api/admin/overview`, {
      headers: { 'x-p5psp-secret': 'test-secret' },
    })).json();
    assert.equal(adminOverview.rooms[0].playerCount, 1);

    // 7. Full UDP-only Hub Transport (Playit.gg Free UDP): HELLO -> Discord link push -> JOIN_OR_HOST -> ADHOC_DATA
    const udpC = dgram.createSocket('udp4');
    await new Promise((r) => udpC.bind(0, '127.0.0.1', r));
    const nextUdpPacket = (expectedOp) => new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`Timeout waiting for UDP opcode ${expectedOp}`)), 3000);
      const onMsg = (buf) => {
        const hdr = decodeHeader(buf, 0);
        if (!hdr || hdr.invalid) return;
        if (expectedOp === undefined || hdr.opcode === expectedOp) {
          clearTimeout(timer);
          udpC.off('message', onMsg);
          resolve({ hdr, payload: buf.subarray(HEADER_SIZE, HEADER_SIZE + hdr.payloadLen) });
        }
      };
      udpC.on('message', onMsg);
    });

    const udpAckProm = nextUdpPacket(Opcode.HELLO_ACK);
    udpC.send(makeHelloPayload('02:50:55:00:00:03', 'Kakashi_UDP', 'ULUS10582', 'Naruto Shippuden'), hubPort, '127.0.0.1');
    const udpAck = await udpAckProm;
    const linkCodeC = udpAck.payload.subarray(12, 20).toString('utf8').replace(/\0.*$/, '');
    assert.equal(linkCodeC.length, 6);

    const udpAuthProm = nextUdpPacket(Opcode.AUTH_RESULT);
    const linkCRes = await fetch(`http://127.0.0.1:${httpPort}/api/discord/link`, {
      method: 'POST',
      headers: { 'content-type': 'application/json', 'x-p5psp-secret': 'test-secret' },
      body: JSON.stringify({ code: linkCodeC, platform: 'PS5', discordUserId: '333333', discordTag: 'kakashi' }),
    });
    assert.equal(linkCRes.status, 200);
    const udpAuth = await udpAuthProm;
    assert.equal(udpAuth.payload.readUInt8(0), 1);

    const udpJoinProm = nextUdpPacket(Opcode.ROOM_JOINED);
    udpC.send(makeJoinPayload('ULUS10582', 'Naruto Shippuden: Impact', roomId, 4, false), hubPort, '127.0.0.1');
    const udpJoin = await udpJoinProm;
    assert.equal(udpJoin.payload.readUInt32LE(0), roomId);
    assert.equal(udpJoin.payload.readUInt8(4), 2);

    const udpRelayProm = nextUdpPacket(Opcode.ADHOC_DATA);
    sockA.write(makeAdhocPayload(roomId, '02:50:55:00:00:01', 'FF:FF:FF:FF:FF:FF', 'CHIDORI_UDP'));
    const udpRelayed = await udpRelayProm;
    assert.equal(udpRelayed.payload.subarray(22).toString('utf8'), 'CHIDORI_UDP');

    udpC.close();
    sockA.destroy();
    sockB.destroy();
  } finally {
    await hub.stop();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});
