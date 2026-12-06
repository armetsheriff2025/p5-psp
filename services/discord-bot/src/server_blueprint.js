import { ChannelType, EmbedBuilder, PermissionFlagsBits } from 'discord.js';

const ROLE_BLUEPRINT = [
  { name: 'Founder', color: 0x3a72ff, hoist: true, permissions: [PermissionFlagsBits.Administrator] },
  { name: 'Admin', color: 0x60a5fa, hoist: true, permissions: [PermissionFlagsBits.Administrator] },
  {
    name: 'Moderator',
    color: 0x34d399,
    hoist: true,
    permissions: [
      PermissionFlagsBits.KickMembers,
      PermissionFlagsBits.BanMembers,
      PermissionFlagsBits.ModerateMembers,
      PermissionFlagsBits.ManageMessages,
      PermissionFlagsBits.ManageChannels,
    ],
  },
  { name: 'Developer', color: 0xa78bfa, hoist: true, permissions: [] },
  { name: 'Beta Tester', color: 0xfbbf24, hoist: true, permissions: [] },
  { name: 'PS5 Player', color: 0x38bdf8, hoist: false, permissions: [] },
  { name: 'Muted', color: 0x64748b, hoist: false, permissions: [] },
];

const CATEGORY_BLUEPRINT = [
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

export async function provisionP5PspServer(guild) {
  const createdRoles = [];
  const createdChannels = [];

  await guild.roles.fetch();
  await guild.channels.fetch();

  const roleMap = new Map();
  for (const spec of ROLE_BLUEPRINT) {
    let role = guild.roles.cache.find((r) => r.name.toLowerCase() === spec.name.toLowerCase());
    if (!role) {
      role = await guild.roles.create({
        name: spec.name,
        color: spec.color,
        hoist: spec.hoist,
        permissions: spec.permissions,
        reason: 'P5PSP Official Server Blueprint Provisioning',
      });
      createdRoles.push(role.name);
    }
    roleMap.set(spec.name, role);
  }

  const everyoneId = guild.roles.everyone.id;
  const modRole = roleMap.get('Moderator');
  const adminRole = roleMap.get('Admin');
  const founderRole = roleMap.get('Founder');

  for (const catSpec of CATEGORY_BLUEPRINT) {
    let category = guild.channels.cache.find(
      (c) => c.type === ChannelType.GuildCategory && c.name.toUpperCase() === catSpec.name.toUpperCase()
    );

    const catOverwrites = [];
    if (catSpec.staffOnly) {
      catOverwrites.push({ id: everyoneId, deny: [PermissionFlagsBits.ViewChannel] });
      if (modRole) catOverwrites.push({ id: modRole.id, allow: [PermissionFlagsBits.ViewChannel, PermissionFlagsBits.SendMessages] });
      if (adminRole) catOverwrites.push({ id: adminRole.id, allow: [PermissionFlagsBits.ViewChannel, PermissionFlagsBits.SendMessages] });
      if (founderRole) catOverwrites.push({ id: founderRole.id, allow: [PermissionFlagsBits.ViewChannel, PermissionFlagsBits.SendMessages] });
    }

    if (!category) {
      category = await guild.channels.create({
        name: catSpec.name,
        type: ChannelType.GuildCategory,
        permissionOverwrites: catOverwrites,
      });
      createdChannels.push(`Category: ${category.name}`);
    }

    for (const chSpec of catSpec.channels) {
      const existing = guild.channels.cache.find(
        (c) => c.parentId === category.id && c.name.toLowerCase() === chSpec.name.toLowerCase()
      );
      if (existing) continue;

      const overwrites = [...catOverwrites];
      if (chSpec.readOnly && !catSpec.staffOnly) {
        overwrites.push({ id: everyoneId, deny: [PermissionFlagsBits.SendMessages] });
        if (modRole) overwrites.push({ id: modRole.id, allow: [PermissionFlagsBits.SendMessages] });
        if (adminRole) overwrites.push({ id: adminRole.id, allow: [PermissionFlagsBits.SendMessages] });
      }

      const ch = await guild.channels.create({
        name: chSpec.name,
        type: chSpec.type,
        parent: category.id,
        topic: chSpec.topic,
        permissionOverwrites: overwrites,
      });
      createdChannels.push(chSpec.type === ChannelType.GuildVoice ? `Voice: ${ch.name}` : `#${ch.name}`);
    }
  }

  // Post official rules embed if #rules is empty
  const rulesCh = guild.channels.cache.find((c) => c.type === ChannelType.GuildText && c.name === 'rules');
  if (rulesCh) {
    const msgs = await rulesCh.messages.fetch({ limit: 3 }).catch(() => null);
    if (msgs && msgs.size === 0) {
      const embed = new EmbedBuilder()
        .setTitle('P5PSP Official Community Rules')
        .setColor(0x3a72ff)
        .setDescription('Welcome to the official **P5PSP** server — native PSP emulation & Online Ad-Hoc multiplayer on PlayStation 5.')
        .addFields(
          { name: '1. No Piracy or Copyrighted ROMs/ISOs', value: 'Do not share, request, or link to commercial PSP ISOs, BIOS dumps, or copyrighted keys. Use backups of discs you legally own.' },
          { name: '2. Respect Fellow Players', value: 'Zero tolerance for harassment, hate speech, doxxing, or toxicity in text or voice channels.' },
          { name: '3. No Spam, Scams, or Unauthorized Invites', value: 'Auto-Mod enforces burst spam, mention flood, and unsolicited invite link protection with automatic strike escalation.' },
          { name: '4. Keep Channels On-Topic', value: 'Use `#looking-for-group` for Ad-Hoc matches, `#link-your-ps5` for `/link-ps5`, and `#bug-reports` for emulator issues.' }
        )
        .setFooter({ text: 'P5PSP Moderation & Online Hub System' });
      await rulesCh.send({ embeds: [embed] });
    }
  }

  // Post official Welcome & Quick Start embed if #welcome is empty
  const welcomeCh = guild.channels.cache.find((c) => c.type === ChannelType.GuildText && c.name === 'welcome');
  if (welcomeCh) {
    const msgs = await welcomeCh.messages.fetch({ limit: 3 }).catch(() => null);
    if (msgs && msgs.size === 0) {
      const embed = new EmbedBuilder()
        .setTitle('Welcome to P5PSP — PlayStation Portable on PS5')
        .setColor(0x3a72ff)
        .setDescription(
          'Native clean-room PSP emulation for PlayStation 5 (FW 13.60) with bare-metal Oberon RDNA2 HD 4X compute shaders, Console OS UI, Instant Save States, and live Online Ad-Hoc Multiplayer.'
        )
        .addFields(
          { name: 'Link Your PS5 Console', value: 'Open **P5PSP -> Network -> Player Profile** on your PS5 to read your 6-char code, then run `/link-ps5 <CODE>` in `#link-your-ps5` to unlock the **PS5 Player** role.' },
          { name: 'Live Multiplayer Lobbies', value: 'Check `#live-lobbies` or run `/lobbies` anytime to see open PS5 Ad-Hoc rooms in real time.' },
          { name: 'Check Game Compatibility', value: 'Run `/compat <game>` or browse `#game-compatibility` for tested FPS & multiplayer notes.' },
          { name: 'Hub Status', value: 'Run `/status` to see live online PS5 consoles, active rooms, and relayed packets.' }
        )
        .setFooter({ text: 'P5PSP Official Community & Multiplayer Hub' });
      await welcomeCh.send({ embeds: [embed] });
    }
  }

  return { createdRoles, createdChannels };
}
