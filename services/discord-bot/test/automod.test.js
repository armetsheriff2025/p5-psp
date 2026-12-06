import test from 'node:test';
import assert from 'node:assert/strict';
import { AutoModEngine } from '../src/automod.js';

test('AutoModEngine enforces invites, mention floods, spam bursts, staff bypass & strike escalation', () => {
  const mod = new AutoModEngine({ spamWindowMs: 5000, spamThreshold: 5, mentionLimit: 6 });

  // Staff bypasses all checks
  const staff = mod.evaluate({
    userId: 'mod1',
    content: 'Join discord.gg/official-partner',
    mentionCount: 10,
    isStaff: true,
    now: 1000,
  });
  assert.equal(staff.triggered, false);

  // Strike 1: Discord invite link -> warn
  const s1 = mod.evaluate({ userId: 'u1', content: 'hey check discord.gg/spam123', now: 1000 });
  assert.equal(s1.triggered, true);
  assert.equal(s1.strikeCount, 1);
  assert.equal(s1.penalty, 'warn');

  // Strike 2: Mention flood -> warn
  const s2 = mod.evaluate({ userId: 'u1', content: 'hello everyone', mentionCount: 7, now: 2000 });
  assert.equal(s2.triggered, true);
  assert.equal(s2.strikeCount, 2);
  assert.equal(s2.penalty, 'warn');

  // Strike 3: Blocked scam phrase -> 10m timeout
  const s3 = mod.evaluate({ userId: 'u1', content: 'claim your discord-nitro-free now!', now: 8000 });
  assert.equal(s3.triggered, true);
  assert.equal(s3.strikeCount, 3);
  assert.equal(s3.penalty, 'timeout');
  assert.equal(s3.timeoutMs, 10 * 60 * 1000);

  // Strike 4 -> 1h timeout
  const s4 = mod.evaluate({ userId: 'u1', content: 'discord.gg/another', now: 15000 });
  assert.equal(s4.strikeCount, 4);
  assert.equal(s4.penalty, 'timeout');
  assert.equal(s4.timeoutMs, 60 * 60 * 1000);

  // Strike 5 -> kick
  const s5 = mod.evaluate({ userId: 'u1', content: 'discord.gg/final', now: 22000 });
  assert.equal(s5.strikeCount, 5);
  assert.equal(s5.penalty, 'kick');

  // Spam burst test (5 rapid messages within 5s)
  for (let i = 0; i < 4; i++) {
    const ok = mod.evaluate({ userId: 'u2', content: `msg ${i}`, now: 50000 + i * 300 });
    assert.equal(ok.triggered, false);
  }
  const burst = mod.evaluate({ userId: 'u2', content: 'msg 4', now: 51200 });
  assert.equal(burst.triggered, true);
  assert.match(burst.reasons[0], /Spam burst/);
});
