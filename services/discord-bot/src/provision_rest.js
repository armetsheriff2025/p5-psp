import fs from 'node:fs';
import tls from 'node:tls';
import { ChannelType, PermissionFlagsBits, REST, Routes } from 'discord.js';
import { ProxyAgent } from 'undici';
import { SLASH_COMMANDS } from './commands.js';

const DISCORD_TOKEN = process.env.DISCORD_TOKEN || '';
const DISCORD_CLIENT_ID = process.env.DISCORD_CLIENT_ID || '';

if (!DISCORD_TOKEN || !DISCORD_CLIENT_ID) {
  console.error('Missing DISCORD_TOKEN or DISCORD_CLIENT_ID');
  process.exit(1);
}

const PROXY_URL = process.env.HTTPS_PROXY || process.env.https_proxy || '';
const extraCaPath = process.env.NODE_EXTRA_CA_CERTS || '';
const caBundle = extraCaPath && fs.existsSync(extraCaPath)
  ? [...tls.rootCertificates, fs.readFileSync(extraCaPath, 'utf8')]
  : undefined;
const agent = PROXY_URL
  ? new ProxyAgent({ uri: PROXY_URL, ...(caBundle ? { requestTls: { ca: caBundle } } : {}) })
  : undefined;

const rest = new REST({ version: '10', ...(agent ? { agent } : {}) }).setToken(DISCORD_TOKEN);

const perm = (...bits) => bits.reduce((acc, b) => acc | BigInt(b), 0n).toString();

const ROLES = [
  { name: 'Founder', color: 0x3a72ff, hoist: true, permissions: perm(PermissionFlagsBits.Administrator) },
  { name: 'Admin', color: 0x60a5fa, hoist: true, permissions: perm(PermissionFlagsBits.Administrator) },
  {
    name: 'Moderator',
    color: 0x34d399,
    hoist: true,
    permissions: perm(
      PermissionFlagsBits.KickMembers,
      PermissionFlagsBits.BanMembers,
      PermissionFlagsBits.ModerateMembers,
      PermissionFlagsBits.ManageMessages,
      PermissionFlagsBits.ManageChannels
    ),
  },
  { name: 'Developer', color: 0xa78bfa, hoist: true, permissions: '0' },
  { name: 'Beta Tester', color: 0xfbbf24, hoist: true, permissions: '0' },
  { name: 'PS5 Player', color: 0x38bdf8, hoist: false, permissions: '0' },
  { name: 'Muted', color: 0x64748b, hoist: false, permissions: '0' },
];

const CATEGORIES = [
  {
    name: 'INFORMATION',
    staffOnly: false,
    channels: [
      { name: 'welcome', type: ChannelType.GuildText, readOnly: true, topic: 'Welcome to the official P5PSP PlayStation 5 PSP Emulator community!' },
      { name: 'rules', type: ChannelType.GuildText, readOnly: true, topic: 'Server rules & community guidelines.' },
      { name: 'announcements', type: ChannelType.GuildText, readOnly: true, topic: 'Official P5PSP updates, FW 13.60 news, and milestones.' },
      { name: 'releases', type: ChannelType.GuildText, readOnly: true, topic: 'New PPSA99201.ffpfsc builds & changelogs.' },
    ],
  },
  {
    name: 'P5PSP COMMUNITY',
    staffOnly: false,
    channels: [
      { name: 'general', type: ChannelType.GuildText, topic: 'General chat about P5PSP, PSP classics, and PS5 homebrew.' },
      { name: 'screenshots-and-covers', type: ChannelType.GuildText, topic: 'Share 4K screenshots, custom 384x384 square cover art, and avatars.' },
      { name: 'game-compatibility', type: ChannelType.GuildText, topic: 'Report game performance and use /compat <game> to query status.' },
      { name: 'support-and-help', type: ChannelType.GuildText, topic: 'Setup help for ShadowMountPlus, etaHEN, covers, save states, and networking.' },
    ],
  },
  {
    name: 'MULTIPLAYER HUB',
    staffOnly: false,
    channels: [
      { name: 'live-lobbies', type: ChannelType.GuildText, readOnly: true, topic: 'Live feed of open PS5 Online Ad-Hoc rooms synced directly from P5PSP Hub.' },
      { name: 'looking-for-group', type: ChannelType.GuildText, topic: 'Organize Monster Hunter, Naruto, DBZ, and PSP Ad-Hoc sessions!' },
      { name: 'link-your-ps5', type: ChannelType.GuildText, topic: 'Run /link-ps5 <6-char code> from PS5 Network -> Player Profile to get the PS5 Player role.' },
      { name: 'Ad-Hoc Squad 1', type: ChannelType.GuildVoice },
      { name: 'Ad-Hoc Squad 2', type: ChannelType.GuildVoice },
    ],
  },
  {
    name: 'DEVELOPMENT',
    staffOnly: false,
    channels: [
      { name: 'dev-updates', type: ChannelType.GuildText, readOnly: true, topic: 'Oberon RDNA2 gfx1013 compute shader & MIPS JIT/HLE progress.' },
      { name: 'bug-reports', type: ChannelType.GuildText, topic: 'Submit emulator bugs with Disc ID, steps to reproduce, and logs.' },
      { name: 'shader-and-core', type: ChannelType.GuildText, topic: 'Technical discussion on PSP GE/HLE, RDNA2 shaders, and protocol P5NH.' },
    ],
  },
  {
    name: 'MODERATION',
    staffOnly: true,
    channels: [
      { name: 'mod-logs', type: ChannelType.GuildText, readOnly: true, topic: 'Automated audit log for Auto-Mod and staff moderation actions.' },
      { name: 'staff-chat', type: ChannelType.GuildText, topic: 'Private staff coordination channel.' },
    ],
  },
];

async function provisionGuild(guild) {
  console.log(`\n==> Provisioning server "${guild.name}" (${guild.id})...`);
  const existingRoles = await rest.get(Routes.guildRoles(guild.id));
  const roleMap = new Map();
  for (const r of existingRoles) roleMap.set(r.name.toLowerCase(), r);

  let createdRoles = 0;
  for (const spec of ROLES) {
    if (!roleMap.has(spec.name.toLowerCase())) {
      const created = await rest.post(Routes.guildRoles(guild.id), { body: spec });
      roleMap.set(spec.name.toLowerCase(), created);
      createdRoles++;
      console.log(`  + Role: ${spec.name}`);
    }
  }

  const everyoneId = guild.id; // @everyone role id == guild id
  const modRole = roleMap.get('moderator');
  const adminRole = roleMap.get('admin');
  const founderRole = roleMap.get('founder');

  const existingChannels = await rest.get(Routes.guildChannels(guild.id));
  let createdChannels = 0;
  const channelByName = new Map();
  for (const ch of existingChannels) channelByName.set(`${ch.parent_id || ''}:${ch.name.toLowerCase()}`, ch);

  for (const catSpec of CATEGORIES) {
    let cat = existingChannels.find(
      (c) => c.type === ChannelType.GuildCategory && c.name.toUpperCase() === catSpec.name.toUpperCase()
    );
    const catOverwrites = [];
    if (catSpec.staffOnly) {
      catOverwrites.push({ id: everyoneId, type: 0, deny: perm(PermissionFlagsBits.ViewChannel) });
      for (const sr of [modRole, adminRole, founderRole]) {
        if (sr) catOverwrites.push({ id: sr.id, type: 0, allow: perm(PermissionFlagsBits.ViewChannel, PermissionFlagsBits.SendMessages) });
      }
    }
    if (!cat) {
      cat = await rest.post(Routes.guildChannels(guild.id), {
        body: { name: catSpec.name, type: ChannelType.GuildCategory, permission_overwrites: catOverwrites },
      });
      createdChannels++;
      console.log(`  + Category: ${cat.name}`);
    }

    for (const chSpec of catSpec.channels) {
      const key = `${cat.id}:${chSpec.name.toLowerCase()}`;
      let ch = channelByName.get(key);
      if (!ch) {
        const overwrites = [...catOverwrites];
        if (chSpec.readOnly && !catSpec.staffOnly) {
          overwrites.push({ id: everyoneId, type: 0, deny: perm(PermissionFlagsBits.SendMessages) });
          for (const sr of [modRole, adminRole, founderRole]) {
            if (sr) overwrites.push({ id: sr.id, type: 0, allow: perm(PermissionFlagsBits.SendMessages) });
          }
        }
        ch = await rest.post(Routes.guildChannels(guild.id), {
          body: {
            name: chSpec.name,
            type: chSpec.type,
            parent_id: cat.id,
            topic: chSpec.topic,
            permission_overwrites: overwrites,
          },
        });
        channelByName.set(key, ch);
        createdChannels++;
        console.log(`  + Channel: ${chSpec.type === ChannelType.GuildVoice ? '[Voice] ' : '#'}${ch.name}`);
      }
    }
  }

  // Post Rules & Welcome embeds if channels are empty
  const refreshed = await rest.get(Routes.guildChannels(guild.id));
  const rulesCh = refreshed.find((c) => c.type === ChannelType.GuildText && c.name === 'rules');
  if (rulesCh) {
    const msgs = await rest.get(Routes.channelMessages(rulesCh.id), { query: new URLSearchParams({ limit: '3' }) });
    if (msgs.length === 0) {
      await rest.post(Routes.channelMessages(rulesCh.id), {
        body: {
          embeds: [{
            title: 'P5PSP Official Community Rules',
            color: 0x3a72ff,
            description: 'Welcome to the official **P5PSP** server — native PSP emulation & Online Ad-Hoc multiplayer on PlayStation 5.',
            fields: [
              { name: '1. No Piracy or Copyrighted ROMs/ISOs', value: 'Do not share, request, or link to commercial PSP ISOs, BIOS dumps, or copyrighted keys. Use backups of discs you legally own.' },
              { name: '2. Respect Fellow Players', value: 'Zero tolerance for harassment, hate speech, doxxing, or toxicity in text or voice channels.' },
              { name: '3. No Spam, Scams, or Unauthorized Invites', value: 'Auto-Mod enforces burst spam, mention flood, and unsolicited invite link protection with automatic strike escalation.' },
              { name: '4. Keep Channels On-Topic', value: 'Use `#looking-for-group` for Ad-Hoc matches, `#link-your-ps5` for `/link-ps5`, and `#bug-reports` for emulator issues.' },
            ],
            footer: { text: 'P5PSP Moderation & Online Hub System' },
          }],
        },
      });
      console.log('  + Posted Rules embed in #rules');
    }
  }

  const welcomeCh = refreshed.find((c) => c.type === ChannelType.GuildText && c.name === 'welcome');
  if (welcomeCh) {
    const msgs = await rest.get(Routes.channelMessages(welcomeCh.id), { query: new URLSearchParams({ limit: '3' }) });
    if (msgs.length === 0) {
      await rest.post(Routes.channelMessages(welcomeCh.id), {
        body: {
          embeds: [{
            title: 'Welcome to P5PSP — PlayStation Portable on PS5',
            color: 0x3a72ff,
            description: 'Native clean-room PSP emulation for PlayStation 5 (FW 13.60) with bare-metal Oberon RDNA2 HD 4X compute shaders, Console OS UI, Instant Save States, and live Online Ad-Hoc Multiplayer.',
            fields: [
              { name: 'Link Your PS5 Console', value: 'Open **P5PSP -> Network -> Player Profile** on your PS5 to read your 6-char code, then run `/link-ps5 <CODE>` in `#link-your-ps5` to unlock the **PS5 Player** role.' },
              { name: 'Live Multiplayer Lobbies', value: 'Check `#live-lobbies` or run `/lobbies` anytime to see open PS5 Ad-Hoc rooms in real time.' },
              { name: 'Check Game Compatibility', value: 'Run `/compat <game>` or browse `#game-compatibility` for tested FPS & multiplayer notes.' },
              { name: 'Hub Status', value: 'Run `/status` to see live online PS5 consoles, active rooms, and relayed packets.' },
            ],
            footer: { text: 'P5PSP Official Community & Multiplayer Hub' },
          }],
        },
      });
      console.log('  + Posted Welcome embed in #welcome');
    }
  }

  // Register all 17 slash commands directly on the guild (instant availability!)
  await rest.put(Routes.applicationGuildCommands(DISCORD_CLIENT_ID, guild.id), { body: SLASH_COMMANDS });
  console.log(`  + Registered ${SLASH_COMMANDS.length} slash commands on "${guild.name}"`);
  console.log(`DONE: +${createdRoles} roles, +${createdChannels} categories/channels created!`);
}

const guilds = await rest.get(Routes.userGuilds());
if (guilds.length === 0) {
  console.log('Bot is authenticated, but has not been invited to any server yet!');
  console.log(`Open your invite URL to add the bot to your empty P5PSP server, then re-run this script.`);
  process.exit(0);
}

for (const g of guilds) {
  await provisionGuild(g);
}
