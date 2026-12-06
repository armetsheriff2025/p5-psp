import fs from 'node:fs';
import https from 'node:https';
import tls from 'node:tls';
import {
  ChannelType,
  Client,
  EmbedBuilder,
  GatewayIntentBits,
  PermissionFlagsBits,
  REST,
  Routes,
} from 'discord.js';
import { ProxyAgent, setGlobalDispatcher } from 'undici';
import { HttpsProxyAgent } from 'https-proxy-agent';
import { AutoModEngine } from './automod.js';
import { SLASH_COMMANDS, handleSlashCommand, logModAction } from './commands.js';
import { provisionP5PspServer } from './server_blueprint.js';

const DISCORD_TOKEN = process.env.DISCORD_TOKEN || '';
const DISCORD_CLIENT_ID = process.env.DISCORD_CLIENT_ID || '';
const DISCORD_GUILD_ID = process.env.DISCORD_GUILD_ID || '';
const AUTO_SETUP_ON_START = (process.env.AUTO_SETUP_ON_START || 'true').toLowerCase() !== 'false';
const HUB_URL = (process.env.HUB_URL || 'http://127.0.0.1:8080').replace(/\/$/, '');
const HUB_API_SECRET = process.env.HUB_API_SECRET || 'p5psp-dev-secret';
const PROXY_URL = process.env.HTTPS_PROXY || process.env.https_proxy || '';
const extraCaPath = process.env.NODE_EXTRA_CA_CERTS || '';
const caBundle = extraCaPath && fs.existsSync(extraCaPath)
  ? [...tls.rootCertificates, fs.readFileSync(extraCaPath, 'utf8')]
  : undefined;
const restProxyAgent = PROXY_URL
  ? new ProxyAgent({ uri: PROXY_URL, ...(caBundle ? { requestTls: { ca: caBundle } } : {}) })
  : undefined;
if (restProxyAgent) {
  setGlobalDispatcher(restProxyAgent);
}
class CaHttpsProxyAgent extends HttpsProxyAgent {
  connect(req, opts) {
    return super.connect(req, caBundle ? { ...opts, ca: caBundle } : opts);
  }
}

const wsProxyAgent = PROXY_URL
  ? new CaHttpsProxyAgent(PROXY_URL)
  : undefined;
if (wsProxyAgent) {
  https.globalAgent = wsProxyAgent;
}
const EXTRA_WORDS = (process.env.AUTOMOD_BLOCKED_WORDS || '')
  .split(',')
  .map((w) => w.trim())
  .filter(Boolean);

if (!DISCORD_TOKEN || !DISCORD_CLIENT_ID) {
  console.error('[P5PSP Bot] Missing DISCORD_TOKEN or DISCORD_CLIENT_ID in environment.');
  console.error('[P5PSP Bot] Copy services/.env.example to services/.env and fill in your bot credentials.');
  process.exit(1);
}

const autoMod = new AutoModEngine({
  blockedWords: EXTRA_WORDS.length > 0 ? EXTRA_WORDS : undefined,
});

async function hubApi(endpoint, { method = 'GET', body } = {}) {
  const res = await fetch(`${HUB_URL}${endpoint}`, {
    method,
    headers: {
      'content-type': 'application/json',
      'x-p5psp-secret': HUB_API_SECRET,
    },
    body: body ? JSON.stringify(body) : undefined,
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    throw new Error(data.error || `Hub HTTP ${res.status}`);
  }
  return data;
}

async function registerCommandsForGuild(guildId) {
  const rest = new REST({ version: '10', ...(restProxyAgent ? { agent: restProxyAgent } : {}) }).setToken(DISCORD_TOKEN);
  await rest.put(Routes.applicationGuildCommands(DISCORD_CLIENT_ID, guildId), { body: SLASH_COMMANDS });
  console.log(`[P5PSP Bot] Registered ${SLASH_COMMANDS.length} guild slash commands for ${guildId}`);
}

async function registerCommands() {
  const rest = new REST({ version: '10', ...(restProxyAgent ? { agent: restProxyAgent } : {}) }).setToken(DISCORD_TOKEN);
  if (DISCORD_GUILD_ID) {
    await registerCommandsForGuild(DISCORD_GUILD_ID);
  } else {
    for (const guild of client.guilds.cache.values()) {
      await registerCommandsForGuild(guild.id).catch((err) =>
        console.error(`[P5PSP Bot] Guild command registration failed (${guild.id}):`, err.message)
      );
    }
    await rest.put(Routes.applicationCommands(DISCORD_CLIENT_ID), { body: SLASH_COMMANDS });
    console.log(`[P5PSP Bot] Registered ${SLASH_COMMANDS.length} global slash commands`);
  }
}

async function autoProvisionGuild(guild) {
  if (!AUTO_SETUP_ON_START) return;
  try {
    const res = await provisionP5PspServer(guild);
    console.log(
      `[P5PSP Bot] Provisioned "${guild.name}" (${guild.id}): +${res.createdRoles.length} roles, +${res.createdChannels.length} channels`
    );
  } catch (err) {
    console.error(`[P5PSP Bot] Auto-provision failed for "${guild.name}":`, err.message);
  }
}

const client = new Client({
  intents: [
    GatewayIntentBits.Guilds,
    GatewayIntentBits.GuildMembers,
    GatewayIntentBits.GuildMessages,
    GatewayIntentBits.MessageContent,
  ],
  ...(restProxyAgent ? { rest: { agent: restProxyAgent } } : {}),
  ...(wsProxyAgent ? { ws: { agent: wsProxyAgent } } : {}),
});

// Live Hub SSE Listener -> Broadcasts newly opened PS5 Ad-Hoc rooms into #live-lobbies
async function startHubSseListener() {
  const connect = async () => {
    try {
      const res = await fetch(`${HUB_URL}/api/events`, {
        headers: { accept: 'text/event-stream' },
      });
      if (!res.ok || !res.body) throw new Error(`HTTP ${res.status}`);
      console.log(`[P5PSP Bot] Connected to Hub SSE stream at ${HUB_URL}/api/events`);

      const decoder = new TextDecoder();
      let buf = '';
      let eventName = 'message';

      for await (const chunk of res.body) {
        buf += decoder.decode(chunk, { stream: true });
        let nl;
        while ((nl = buf.indexOf('\n')) >= 0) {
          const line = buf.slice(0, nl).trimEnd();
          buf = buf.slice(nl + 1);
          if (line.startsWith('event:')) {
            eventName = line.slice(6).trim();
          } else if (line.startsWith('data:')) {
            const raw = line.slice(5).trim();
            if (eventName === 'room_created') {
              try {
                const room = JSON.parse(raw);
                await broadcastNewLobbyToDiscord(room);
              } catch {}
            }
          } else if (line === '') {
            eventName = 'message';
          }
        }
      }
    } catch (err) {
      console.warn(`[P5PSP Bot] Hub SSE disconnected (${err.message}), retrying in 5s...`);
    }
    setTimeout(connect, 5000);
  };
  void connect();
}

async function broadcastNewLobbyToDiscord(room) {
  const embed = new EmbedBuilder()
    .setTitle(`New PS5 Lobby Open — ${room.gameTitle}`)
    .setColor(0x3a72ff)
    .addFields(
      { name: 'Disc ID', value: `\`${room.discId}\``, inline: true },
      { name: 'Host', value: room.hostNick || 'PS5_Player', inline: true },
      { name: 'Players', value: `${room.playerCount}/${room.maxPlayers}`, inline: true }
    )
    .setDescription('Launch **P5PSP -> Network -> Online Hub** on your PS5 to join this room!')
    .setTimestamp();

  for (const guild of client.guilds.cache.values()) {
    const lobbyCh = guild.channels.cache.find((c) => c.type === ChannelType.GuildText && c.name === 'live-lobbies');
    if (lobbyCh) {
      await lobbyCh.send({ embeds: [embed] }).catch(() => {});
    }
  }
}

async function syncGuildMembersToHub() {
  const memberIds = [];
  for (const guild of client.guilds.cache.values()) {
    try {
      const members = await guild.members.fetch();
      for (const m of members.values()) memberIds.push(m.id);
    } catch (err) {
      console.warn(`[P5PSP Bot] Member sync fetch failed for ${guild.id}: ${err.message}`);
    }
  }
  if (memberIds.length > 0) {
    await hubApi('/api/admin/discord-members', {
      method: 'POST',
      body: { memberIds },
    }).catch((err) => console.warn(`[P5PSP Bot] Hub member sync failed: ${err.message}`));
  }
}

client.once('ready', async () => {
  console.log(`[P5PSP Bot] Logged in as ${client.user.tag} (in ${client.guilds.cache.size} server(s))`);
  await registerCommands().catch((err) => console.error('[P5PSP Bot] Slash command registration failed:', err.message));
  for (const guild of client.guilds.cache.values()) {
    await autoProvisionGuild(guild);
  }
  await syncGuildMembersToHub();
  setInterval(() => { void syncGuildMembersToHub(); }, 5 * 60 * 1000).unref();
  void startHubSseListener();
});

client.on('guildMemberRemove', async (member) => {
  await hubApi('/api/admin/discord-membership', {
    method: 'POST',
    body: { discordUserId: member.id, inServer: false },
  }).catch(() => {});
});

client.on('guildMemberAdd', async (member) => {
  await hubApi('/api/admin/discord-membership', {
    method: 'POST',
    body: { discordUserId: member.id, inServer: true },
  }).catch(() => {});
});

client.on('guildCreate', async (guild) => {
  console.log(`[P5PSP Bot] Joined new server "${guild.name}" (${guild.id}) — running blueprint setup...`);
  await registerCommandsForGuild(guild.id).catch(() => {});
  await autoProvisionGuild(guild);
});

// Auto-Mod message watcher
client.on('messageCreate', async (message) => {
  if (!message.guild || message.author.bot) return;
  const member = message.member;
  const isStaff = Boolean(
    member?.permissions.has(PermissionFlagsBits.ModerateMembers) ||
    member?.permissions.has(PermissionFlagsBits.Administrator)
  );

  const verdict = autoMod.evaluate({
    userId: message.author.id,
    content: message.content,
    mentionCount: message.mentions.users.size + message.mentions.roles.size,
    isStaff,
  });

  if (!verdict.triggered) return;

  if (verdict.shouldDelete) {
    await message.delete().catch(() => {});
  }

  const reason = `Auto-Mod (Strike ${verdict.strikeCount}): ${verdict.reasons.join('; ')}`;
  if (verdict.penalty === 'timeout' && member?.moderatable) {
    await member.timeout(verdict.timeoutMs, reason).catch(() => {});
  } else if (verdict.penalty === 'kick' && member?.kickable) {
    await member.kick(reason).catch(() => {});
  }

  await message.channel
    .send(`${message.author}, message removed by **P5PSP Auto-Mod** (${verdict.reasons[0]}). Strike **${verdict.strikeCount}**.`)
    .then((m) => setTimeout(() => m.delete().catch(() => {}), 8000))
    .catch(() => {});

  await logModAction({
    guild: message.guild,
    hubApi,
    action: verdict.penalty === 'warn' ? 'warn' : verdict.penalty,
    targetId: message.author.id,
    targetTag: message.author.tag,
    moderatorTag: 'P5PSP Auto-Mod',
    reason,
  });
});

// Slash command router
client.on('interactionCreate', async (interaction) => {
  if (!interaction.isChatInputCommand()) return;
  try {
    await handleSlashCommand(interaction, { hubApi, autoMod });
  } catch (err) {
    console.error(`[P5PSP Bot] Command /${interaction.commandName} error:`, err);
    const msg = `Error executing /${interaction.commandName}: ${err.message}`;
    if (interaction.deferred || interaction.replied) {
      await interaction.editReply({ content: msg }).catch(() => {});
    } else {
      await interaction.reply({ content: msg, ephemeral: true }).catch(() => {});
    }
  }
});

void client.login(DISCORD_TOKEN);
