const DEFAULT_BLOCKED_WORDS = [
  'discord-nitro-free',
  'free-nitro-claim',
  'steam-gift-claim',
  'crypto-airdrop-scam',
];

const INVITE_REGEX = /(?:https?:\/\/)?(?:www\.)?(?:discord\.gg|discord(?:app)?\.com\/invite)\/[a-zA-Z0-9-]+/i;

export class AutoModEngine {
  constructor(options = {}) {
    this.spamWindowMs = options.spamWindowMs ?? 5000;
    this.spamThreshold = options.spamThreshold ?? 5;
    this.mentionLimit = options.mentionLimit ?? 6;
    this.blockInvites = options.blockInvites ?? true;
    this.blockedWords = (options.blockedWords ?? DEFAULT_BLOCKED_WORDS)
      .map((w) => String(w).trim().toLowerCase())
      .filter(Boolean);

    this.messageHistory = new Map(); // userId -> [timestamps]
    this.strikes = new Map(); // userId -> count
  }

  evaluate({ userId, content = '', mentionCount = 0, isStaff = false, now = Date.now() }) {
    if (isStaff) {
      return { triggered: false };
    }

    const text = String(content || '');
    const lower = text.toLowerCase();
    const reasons = [];

    // 1. Spam burst check (5+ messages within 5s)
    const history = (this.messageHistory.get(userId) || []).filter((ts) => now - ts <= this.spamWindowMs);
    history.push(now);
    this.messageHistory.set(userId, history);
    if (history.length >= this.spamThreshold) {
      reasons.push(`Spam burst (${history.length} messages in ${Math.round(this.spamWindowMs / 1000)}s)`);
    }

    // 2. Mention flood check
    if (mentionCount >= this.mentionLimit) {
      reasons.push(`Mention flood (${mentionCount} mentions in one message)`);
    }

    // 3. Unauthorized Discord invite check
    if (this.blockInvites && INVITE_REGEX.test(text)) {
      reasons.push('Unauthorized Discord server invite link');
    }

    // 4. Blocked phrase / scam link filter
    for (const word of this.blockedWords) {
      if (lower.includes(word)) {
        reasons.push(`Blocked phrase detected (${word})`);
        break;
      }
    }

    if (reasons.length === 0) {
      return { triggered: false };
    }

    const strikeCount = (this.strikes.get(userId) || 0) + 1;
    this.strikes.set(userId, strikeCount);

    let penalty = 'warn';
    let timeoutMs = 0;
    if (strikeCount === 3) {
      penalty = 'timeout';
      timeoutMs = 10 * 60 * 1000; // 10 minutes
    } else if (strikeCount === 4) {
      penalty = 'timeout';
      timeoutMs = 60 * 60 * 1000; // 1 hour
    } else if (strikeCount >= 5) {
      penalty = 'kick';
    }

    return {
      triggered: true,
      reasons,
      strikeCount,
      penalty,
      timeoutMs,
      shouldDelete: true,
    };
  }

  resetUser(userId) {
    this.strikes.delete(userId);
    this.messageHistory.delete(userId);
  }
}
