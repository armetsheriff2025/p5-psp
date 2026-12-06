import {
  ChannelType,
  EmbedBuilder,
  PermissionFlagsBits,
  SlashCommandBuilder,
} from 'discord.js';
import { provisionP5PspServer } from './server_blueprint.js';

export const SLASH_COMMANDS = [
  // --- Hub & Community ---
  new SlashCommandBuilder()
    .setName('lobbies')
    .setDescription('List all live PS5 Ad-Hoc multiplayer rooms on the P5PSP Hub'),

  new SlashCommandBuilder()
    .setName('status')
    .setDescription('Check P5PSP Online Hub status, online players, and relayed packet telemetry'),

  new SlashCommandBuilder()
    .setName('compat')
    .setDescription('Search the P5PSP Game Compatibility database')
    .addStringOption((opt) => opt.setName('query').setDescription('Game title or Disc ID (e.g. ULUS10582)').setRequired(true)),

  new SlashCommandBuilder()
    .setName('link-ps5')
    .setDescription('Link & verify your console account (required for Online Multiplayer & Friends)')
    .addStringOption((opt) => opt.setName('code').setDescription('6-character Link Code shown in P5PSP -> Network -> Player Profile').setRequired(true))
    .addStringOption((opt) =>
      opt.setName('platform')
        .setDescription('Platform you are playing P5PSP on')
        .setRequired(false)
        .addChoices(
          { name: 'PlayStation 5 (PS5)', value: 'PS5' },
          { name: 'Linux / Steam Deck', value: 'Linux' },
          { name: 'Windows PC', value: 'Windows' },
          { name: 'macOS', value: 'macOS' }
        )
    ),

  new SlashCommandBuilder()
    .setName('profile')
    .setDescription('Inspect a P5PSP Online Account profile, stats, games played, and live PS5 presence')
    .addStringOption((opt) => opt.setName('username').setDescription('P5PSP @username (leave blank to check your linked Discord account)').setRequired(false)),

  new SlashCommandBuilder()
    .setName('leaderboard')
    .setDescription('View the top P5PSP players by playtime and multiplayer rooms hosted'),

  new SlashCommandBuilder()
    .setName('cheats')
    .setDescription('Learn how to enable persistent CWCheats & cheat-enabled multiplayer rooms on PS5'),

  new SlashCommandBuilder()
    .setName('setup-server')
    .setDescription('Provision all official P5PSP roles, categories, channels, permissions, and rules')
    .setDefaultMemberPermissions(PermissionFlagsBits.Administrator),

  // --- Moderation Suite ---
  new SlashCommandBuilder()
    .setName('warn')
    .setDescription('Issue a logged warning to a member')
    .setDefaultMemberPermissions(PermissionFlagsBits.ModerateMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to warn').setRequired(true))
    .addStringOption((opt) => opt.setName('reason').setDescription('Reason for warning').setRequired(true)),

  new SlashCommandBuilder()
    .setName('warnings')
    .setDescription('View logged warnings for a member')
    .setDefaultMemberPermissions(PermissionFlagsBits.ModerateMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to inspect').setRequired(true)),

  new SlashCommandBuilder()
    .setName('clearwarns')
    .setDescription('Clear all warnings for a member')
    .setDefaultMemberPermissions(PermissionFlagsBits.ModerateMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to clear').setRequired(true)),

  new SlashCommandBuilder()
    .setName('timeout')
    .setDescription('Timeout (mute) a member for a number of minutes')
    .setDefaultMemberPermissions(PermissionFlagsBits.ModerateMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to timeout').setRequired(true))
    .addIntegerOption((opt) => opt.setName('minutes').setDescription('Duration in minutes (1-40320)').setMinValue(1).setMaxValue(40320).setRequired(true))
    .addStringOption((opt) => opt.setName('reason').setDescription('Reason for timeout').setRequired(false)),

  new SlashCommandBuilder()
    .setName('kick')
    .setDescription('Kick a member from the server')
    .setDefaultMemberPermissions(PermissionFlagsBits.KickMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to kick').setRequired(true))
    .addStringOption((opt) => opt.setName('reason').setDescription('Reason for kick').setRequired(false)),

  new SlashCommandBuilder()
    .setName('ban')
    .setDescription('Ban a member from the server')
    .setDefaultMemberPermissions(PermissionFlagsBits.BanMembers)
    .addUserOption((opt) => opt.setName('user').setDescription('Member to ban').setRequired(true))
    .addStringOption((opt) => opt.setName('reason').setDescription('Reason for ban').setRequired(false)),

  new SlashCommandBuilder()
    .setName('unban')
    .setDescription('Unban a user by Discord User ID')
    .setDefaultMemberPermissions(PermissionFlagsBits.BanMembers)
    .addStringOption((opt) => opt.setName('userid').setDescription('Discord User ID to unban').setRequired(true)),

  new SlashCommandBuilder()
    .setName('purge')
    .setDescription('Bulk-delete recent messages in this channel (1-100)')
    .setDefaultMemberPermissions(PermissionFlagsBits.ManageMessages)
    .addIntegerOption((opt) => opt.setName('count').setDescription('Number of messages to delete').setMinValue(1).setMaxValue(100).setRequired(true)),

  new SlashCommandBuilder()
    .setName('lock')
    .setDescription('Lock the current text channel for @everyone')
    .setDefaultMemberPermissions(PermissionFlagsBits.ManageChannels),

  new SlashCommandBuilder()
    .setName('unlock')
    .setDescription('Unlock the current text channel for @everyone')
    .setDefaultMemberPermissions(PermissionFlagsBits.ManageChannels),

  new SlashCommandBuilder()
    .setName('slowmode')
    .setDescription('Set channel slowmode in seconds (0 to disable)')
    .setDefaultMemberPermissions(PermissionFlagsBits.ManageChannels)
    .addIntegerOption((opt) => opt.setName('seconds').setDescription('Slowmode interval (0-21600)').setMinValue(0).setMaxValue(21600).setRequired(true)),

  new SlashCommandBuilder()
    .setName('modlog')
    .setDescription('Show recent moderation audit log entries from the Hub')
    .setDefaultMemberPermissions(PermissionFlagsBits.ModerateMembers),
].map((cmd) => cmd.toJSON());

export async function logModAction({ guild, hubApi, action, targetId, targetTag, moderatorTag, reason }) {
  await hubApi('/api/modlogs', {
    method: 'POST',
    body: { action, targetId, targetTag, moderator: moderatorTag, reason },
  }).catch(() => {});

  if (!guild) return;
  const modCh = guild.channels.cache.find((c) => c.type === ChannelType.GuildText && c.name === 'mod-logs');
  if (!modCh) return;

  const embed = new EmbedBuilder()
    .setTitle(`Moderation: ${action.toUpperCase()}`)
    .setColor(action === 'ban' ? 0xef4444 : action === 'kick' ? 0xf97316 : action === 'timeout' ? 0xfbbf24 : 0x3a72ff)
    .addFields(
      { name: 'Target', value: targetTag ? `${targetTag} (\`${targetId || 'n/a'}\`)` : `\`${targetId || 'channel'}\``, inline: true },
      { name: 'Moderator', value: moderatorTag || 'Auto-Mod', inline: true },
      { name: 'Reason', value: reason || 'No reason provided' }
    )
    .setTimestamp();

  await modCh.send({ embeds: [embed] }).catch(() => {});
}

export async function handleSlashCommand(interaction, { hubApi, autoMod }) {
  const { commandName, guild } = interaction;

  // --- Hub & Community ---
  if (commandName === 'lobbies') {
    await interaction.deferReply();
    const data = await hubApi('/api/lobbies');
    const rooms = data.rooms || [];
    const embed = new EmbedBuilder()
      .setTitle('P5PSP Live Ad-Hoc Lobbies')
      .setColor(0x3a72ff)
      .setDescription(
        rooms.length === 0
          ? `No active rooms right now (${data.onlinePlayers || 0} PS5 consoles connected).\nOpen **P5PSP -> Network -> Online Hub** to host one!`
          : `**${rooms.length} Active Room(s)** | **${data.onlinePlayers || 0} PS5 Consoles Online**`
      )
      .setTimestamp();

    for (const r of rooms.slice(0, 10)) {
      const players = (r.players || []).map((p) => (p.username ? `${p.nickname} (@${p.username})` : p.nickname)).join(', ') || r.hostNick;
      const modeTag = r.allowCheats ? 'Cheats Allowed' : 'Fair Play';
      embed.addFields({
        name: `${r.gameTitle} [${r.discId}] — ${r.playerCount}/${r.maxPlayers} (${modeTag})`,
        value: `Host: **${r.hostNick}** | Room #${r.id}\nPlayers: ${players}`,
      });
    }
    return interaction.editReply({ embeds: [embed] });
  }

  if (commandName === 'status') {
    await interaction.deferReply();
    const s = await hubApi('/api/admin/overview');
    const embed = new EmbedBuilder()
      .setTitle('P5PSP Online Hub Telemetry')
      .setColor(0x34d399)
      .addFields(
        { name: 'Online Consoles', value: String(s.onlinePlayers ?? 0), inline: true },
        { name: 'Active Rooms', value: String(s.activeRooms ?? 0), inline: true },
        { name: 'Verified Accounts', value: String(s.verifiedAccounts ?? 0), inline: true },
        { name: 'Relayed Packets', value: String(s.totalRelayedPackets ?? 0), inline: true },
        { name: 'Linked Discord Users', value: String(s.linkedDiscordUsers ?? 0), inline: true },
        { name: 'Discord Gate', value: s.requireDiscordGate ? 'Enforced' : 'Open', inline: true }
      )
      .setFooter({ text: `Uptime: ${s.uptimeSec ?? 0}s | Protocol P5NH v1` })
      .setTimestamp();
    return interaction.editReply({ embeds: [embed] });
  }

  if (commandName === 'compat') {
    await interaction.deferReply();
    const q = interaction.options.getString('query', true);
    const data = await hubApi(`/api/compat?q=${encodeURIComponent(q)}`);
    const games = data.games || [];
    if (games.length === 0) {
      return interaction.editReply(`No compatibility entries matched \`${q}\`.`);
    }
    const embed = new EmbedBuilder()
      .setTitle(`Compatibility Results for "${q}"`)
      .setColor(0x3a72ff);
    for (const g of games.slice(0, 6)) {
      embed.addFields({
        name: `${g.title} (\`${g.discId}\`) — ${g.status}`,
        value: `**FPS:** ${g.fps} | **Multiplayer:** ${g.multiplayer}\n${g.notes}`,
      });
    }
    return interaction.editReply({ embeds: [embed] });
  }

  if (commandName === 'link-ps5') {
    await interaction.deferReply({ ephemeral: true });
    if (!guild) {
      return interaction.editReply('You must run `/link-ps5` inside the official **P5PSP Discord server** to verify your account.');
    }
    const code = interaction.options.getString('code', true).trim().toUpperCase();
    const platform = interaction.options.getString('platform') || 'PS5';
    try {
      const res = await hubApi('/api/discord/link', {
        method: 'POST',
        body: {
          code,
          platform,
          discordUserId: interaction.user.id,
          discordTag: interaction.user.tag,
        },
      });
      // Grant PS5 Player role if present
      if (guild && interaction.member) {
        const role = guild.roles.cache.find((r) => r.name.toLowerCase() === 'ps5 player');
        if (role && 'roles' in interaction.member) {
          await interaction.member.roles.add(role).catch(() => {});
        }
      }
      return interaction.editReply(
        `Console linked & verified on **${res.linked.platform}**! Profile **${res.linked.nickname}**${res.linked.username ? ` (\`@${res.linked.username}\`)` : ''} is now active${res.pushedLive ? ' and signed in live on your console' : ''}. Stay in the Discord server to keep Online Multiplayer & Friends unlocked.`
      );
    } catch (err) {
      return interaction.editReply(`Link failed: ${err.message}. Check your 6-char code in **P5PSP -> Network -> Player Profile**.`);
    }
  }

  if (commandName === 'profile') {
    await interaction.deferReply();
    const uname = interaction.options.getString('username')?.trim();
    try {
      const qs = uname
        ? `username=${encodeURIComponent(uname.replace(/^@/, ''))}`
        : `discordUserId=${encodeURIComponent(interaction.user.id)}`;
      const data = await hubApi(`/api/accounts?${qs}`);
      const acc = data.account;
      if (!acc) {
        const l = data.linked;
        return interaction.editReply(
          `Linked PS5 Console: **${l.nickname}** (\`${l.mac}\`). Create or sign in to a **P5PSP Account** on the website or PS5 to unlock full stats & friends!`
        );
      }
      const topGames = (acc.gamesPlayed || []).slice(0, 4).map((g) => `• **${g.title}** (\`${g.discId}\`) — ${g.minutes}m`).join('\n');
      const embed = new EmbedBuilder()
        .setTitle(`${acc.displayName} (@${acc.username})`)
        .setColor(acc.online ? 0x34d399 : 0x3a72ff)
        .setDescription(acc.bio || 'P5PSP Online Player')
        .addFields(
          { name: 'Status', value: acc.online ? (acc.playingGame ? `Playing **${acc.playingGame}**` : 'Online on PS5') : 'Offline', inline: true },
          { name: 'Playtime', value: `${acc.stats?.totalMinutes ?? 0} min`, inline: true },
          { name: 'Rooms Hosted / Joined', value: `${acc.stats?.roomsHosted ?? 0} / ${acc.stats?.roomsJoined ?? 0}`, inline: true },
          { name: 'Friends', value: String(acc.friendCount ?? (acc.friends || []).length), inline: true },
          { name: 'Linked PS5s', value: String(acc.linkedConsoleCount ?? (acc.linkedMacs || []).length), inline: true },
          { name: 'Privacy', value: acc.privacy || 'public', inline: true },
          ...(topGames ? [{ name: 'Top Played Games', value: topGames }] : [])
        )
        .setFooter({ text: 'P5PSP Online Network' })
        .setTimestamp();
      return interaction.editReply({ embeds: [embed] });
    } catch {
      return interaction.editReply(
        uname
          ? `No P5PSP account found for \`@${uname.replace(/^@/, '')}\`.`
          : 'You have not linked a P5PSP account yet. Sign in on the P5PSP website or PS5, then run `/link-ps5 <code>`!'
      );
    }
  }

  if (commandName === 'leaderboard') {
    await interaction.deferReply();
    const data = await hubApi('/api/accounts');
    const accs = (data.accounts || []).slice(0, 10);
    const embed = new EmbedBuilder()
      .setTitle('P5PSP Online Leaderboard')
      .setColor(0xf59e0b)
      .setDescription(
        accs.length === 0
          ? 'No registered players yet — sign in on the website or PS5 to claim #1!'
          : accs.map((a, i) => `**#${i + 1}** **${a.displayName}** (\`@${a.username}\`) — ${a.stats?.totalMinutes ?? 0}m playtime · ${a.stats?.roomsHosted ?? 0} hosted ${a.online ? '🟢' : ''}`).join('\n')
      )
      .setTimestamp();
    return interaction.editReply({ embeds: [embed] });
  }

  if (commandName === 'cheats') {
    const embed = new EmbedBuilder()
      .setTitle('P5PSP CWCheats & Multiplayer Cheat Rooms')
      .setColor(0x8b5cf6)
      .setDescription(
        'P5PSP supports persistent **CWCheat** `.ini` files per game:\n' +
        '1. Upload `<DISC_ID>.ini` to `/download0/cheats/<DISC_ID>.ini` on your PS5 (standard `_C0` / `_C1` / `_L` format).\n' +
        '2. Toggle cheats live in **Per-Game Hub → Cheats** or in-game via **Touchpad → Cheats** — selections persist automatically!\n' +
        '3. For **Multiplayer Cheats**, toggle **Allow Cheats: ON** when hosting an Ad-Hoc room (rooms clearly display `Cheats Allowed` vs `Fair Play`).'
      );
    return interaction.reply({ embeds: [embed] });
  }

  if (commandName === 'setup-server') {
    if (!guild) return interaction.reply({ content: 'Run this inside a Discord server.', ephemeral: true });
    await interaction.deferReply({ ephemeral: true });
    const result = await provisionP5PspServer(guild);
    return interaction.editReply(
      `P5PSP Server Blueprint applied!\n**Roles created (${result.createdRoles.length}):** ${result.createdRoles.join(', ') || 'All already existed'}\n**Channels created (${result.createdChannels.length}):** ${result.createdChannels.join(', ') || 'All already existed'}`
    );
  }

  // --- Moderation Suite ---
  if (commandName === 'warn') {
    const user = interaction.options.getUser('user', true);
    const reason = interaction.options.getString('reason', true);
    const res = await hubApi('/api/modlogs', {
      method: 'POST',
      body: {
        action: 'warn',
        targetId: user.id,
        targetTag: user.tag,
        moderator: interaction.user.tag,
        reason,
      },
    });
    await logModAction({
      guild,
      hubApi: async () => {},
      action: 'warn',
      targetId: user.id,
      targetTag: user.tag,
      moderatorTag: interaction.user.tag,
      reason,
    });
    return interaction.reply({ content: `Warned **${user.tag}** (Total warnings: **${res.totalWarnings}**). Reason: ${reason}` });
  }

  if (commandName === 'warnings') {
    const user = interaction.options.getUser('user', true);
    const data = await hubApi(`/api/modlogs?userId=${encodeURIComponent(user.id)}`);
    const warns = data.warnings || [];
    if (warns.length === 0) return interaction.reply({ content: `**${user.tag}** has 0 warnings.`, ephemeral: true });
    const lines = warns.slice(-10).map((w, i) => `${i + 1}. **${w.reason}** — by ${w.moderator} (${w.timestamp.slice(0, 10)})`);
    return interaction.reply({ content: `Warnings for **${user.tag}** (${warns.length}):\n${lines.join('\n')}`, ephemeral: true });
  }

  if (commandName === 'clearwarns') {
    const user = interaction.options.getUser('user', true);
    const res = await hubApi('/api/modlogs', {
      method: 'POST',
      body: { action: 'clearwarns', targetId: user.id },
    });
    autoMod.resetUser(user.id);
    return interaction.reply({ content: `Cleared **${res.cleared || 0}** warning(s) and Auto-Mod strikes for **${user.tag}**.` });
  }

  if (commandName === 'timeout') {
    const user = interaction.options.getUser('user', true);
    const minutes = interaction.options.getInteger('minutes', true);
    const reason = interaction.options.getString('reason') || 'Moderator timeout';
    const member = await guild.members.fetch(user.id);
    await member.timeout(minutes * 60 * 1000, reason);
    await logModAction({ guild, hubApi, action: 'timeout', targetId: user.id, targetTag: user.tag, moderatorTag: interaction.user.tag, reason: `${minutes}m — ${reason}` });
    return interaction.reply({ content: `Timed out **${user.tag}** for **${minutes} minute(s)**. Reason: ${reason}` });
  }

  if (commandName === 'kick') {
    const user = interaction.options.getUser('user', true);
    const reason = interaction.options.getString('reason') || 'Moderator kick';
    const member = await guild.members.fetch(user.id);
    await member.kick(reason);
    await logModAction({ guild, hubApi, action: 'kick', targetId: user.id, targetTag: user.tag, moderatorTag: interaction.user.tag, reason });
    return interaction.reply({ content: `Kicked **${user.tag}**. Reason: ${reason}` });
  }

  if (commandName === 'ban') {
    const user = interaction.options.getUser('user', true);
    const reason = interaction.options.getString('reason') || 'Moderator ban';
    await guild.members.ban(user.id, { reason });
    await logModAction({ guild, hubApi, action: 'ban', targetId: user.id, targetTag: user.tag, moderatorTag: interaction.user.tag, reason });
    return interaction.reply({ content: `Banned **${user.tag}**. Reason: ${reason}` });
  }

  if (commandName === 'unban') {
    const userId = interaction.options.getString('userid', true).trim();
    await guild.members.unban(userId);
    await logModAction({ guild, hubApi, action: 'unban', targetId: userId, targetTag: userId, moderatorTag: interaction.user.tag, reason: 'Moderator unban' });
    return interaction.reply({ content: `Unbanned user ID \`${userId}\`.` });
  }

  if (commandName === 'purge') {
    const count = interaction.options.getInteger('count', true);
    const deleted = await interaction.channel.bulkDelete(count, true);
    await logModAction({ guild, hubApi, action: 'purge', targetId: interaction.channel.id, targetTag: `#${interaction.channel.name}`, moderatorTag: interaction.user.tag, reason: `Deleted ${deleted.size} messages` });
    return interaction.reply({ content: `Deleted **${deleted.size}** message(s).`, ephemeral: true });
  }

  if (commandName === 'lock' || commandName === 'unlock') {
    const locking = commandName === 'lock';
    await interaction.channel.permissionOverwrites.edit(guild.roles.everyone, {
      SendMessages: locking ? false : null,
    });
    await logModAction({ guild, hubApi, action: commandName, targetId: interaction.channel.id, targetTag: `#${interaction.channel.name}`, moderatorTag: interaction.user.tag, reason: locking ? 'Channel locked' : 'Channel unlocked' });
    return interaction.reply({ content: locking ? 'Channel locked for `@everyone`.' : 'Channel unlocked.' });
  }

  if (commandName === 'slowmode') {
    const seconds = interaction.options.getInteger('seconds', true);
    await interaction.channel.setRateLimitPerUser(seconds);
    return interaction.reply({ content: seconds > 0 ? `Slowmode set to **${seconds}s**.` : 'Slowmode disabled.' });
  }

  if (commandName === 'modlog') {
    const data = await hubApi('/api/modlogs');
    const logs = (data.logs || []).slice(0, 10);
    if (logs.length === 0) return interaction.reply({ content: 'No moderation logs recorded yet.', ephemeral: true });
    const lines = logs.map((l) => `\`${l.timestamp.slice(0, 16).replace('T', ' ')}\` **${l.action.toUpperCase()}** ${l.targetTag || l.targetId} by ${l.moderator} — ${l.reason || ''}`);
    return interaction.reply({ content: lines.join('\n'), ephemeral: true });
  }
}
