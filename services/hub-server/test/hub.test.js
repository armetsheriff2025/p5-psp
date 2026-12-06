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
