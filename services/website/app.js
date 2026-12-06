(() => {
  const $ = (id) => document.getElementById(id);

  let currentFilter = 'all';
  let currentQuery = '';
  let cachedGames = [];

  function escapeHtml(str) {
    return String(str ?? '')
      .replaceAll('&', '&amp;')
      .replaceAll('<', '&lt;')
      .replaceAll('>', '&gt;')
      .replaceAll('"', '&quot;')
      .replaceAll("'", '&#39;');
  }

  function formatUptime(sec) {
    const s = Math.max(0, Number(sec) || 0);
    const h = Math.floor(s / 3600);
    const m = Math.floor((s % 3600) / 60);
    const rem = s % 60;
    if (h > 0) return `${h}h ${m}m`;
    if (m > 0) return `${m}m ${rem}s`;
    return `${rem}s`;
  }

  function renderStatus(snapshot) {
    if (!snapshot) return;
    $('statPlayers').textContent = String(snapshot.onlinePlayers ?? 0);
    $('statRooms').textContent = String(snapshot.activeRooms ?? 0);
    $('statPackets').textContent = Number(snapshot.totalRelayedPackets ?? 0).toLocaleString();
    $('statDownloads').textContent = Number(snapshot.downloads ?? 0).toLocaleString();
    $('statLinked').textContent = String(snapshot.linkedDiscordUsers ?? 0);
    if ($('statAccounts')) $('statAccounts').textContent = String(snapshot.registeredAccounts ?? 0);
    $('releaseDownloads').textContent = Number(snapshot.downloads ?? 0).toLocaleString();
    $('footerUptime').textContent = `Hub uptime: ${formatUptime(snapshot.uptimeSec)}`;

    const host = window.location.hostname || 'localhost';
    const hubPort = snapshot.hubPort || 27312;
    $('hubAddressText').textContent = `${host}:${hubPort}`;

    if (snapshot.discordInviteUrl) {
      $('heroDiscordBtn').href = snapshot.discordInviteUrl;
      $('discordCardBtn').href = snapshot.discordInviteUrl;
    }

    const pulse = $('hubPulse');
    pulse.classList.remove('offline');
    pulse.classList.add('online');
    $('hubPillText').textContent = `Hub Online · ${snapshot.onlinePlayers} online · ${snapshot.activeRooms} rooms`;

    renderLobbies(snapshot.rooms || []);
  }

  function renderLobbies(rooms) {
    const grid = $('lobbiesGrid');
    if (!rooms || rooms.length === 0) {
      grid.innerHTML = `
        <div class="empty-lobby glass">
          <h3>No Active Ad-Hoc Rooms Yet</h3>
          <p>
            Launch <strong>P5PSP</strong> on your PS5, open <strong>Network &rarr; Online Hub</strong>,
            and press <strong>&times; Host Room</strong> on any PSP game. New lobbies appear here
            and in Discord <code>#live-lobbies</code> instantaneously.
          </p>
        </div>
      `;
      return;
    }

    grid.innerHTML = rooms.map((room) => {
      const playersHtml = (room.players || [])
        .map((p) => {
          const handle = p.username ? ` <span class="verified-handle">@${escapeHtml(p.username)}</span>` : '';
          return `<span class="player-chip">${escapeHtml(p.nickname)}${handle}</span>`;
        })
        .join('');
      return `
        <article class="lobby-card glass">
          <div class="lobby-top">
            <span class="lobby-disc">${escapeHtml(room.discId)}</span>
            <span class="status-badge ${room.allowCheats ? 'status-in-game' : 'status-perfect'}" style="font-size:11px;">${room.allowCheats ? 'Cheats Allowed' : 'Fair Play'}</span>
            <span class="lobby-slots">${Number(room.playerCount)} / ${Number(room.maxPlayers)} Players</span>
          </div>
          <h3 class="lobby-title">${escapeHtml(room.gameTitle)}</h3>
          <div class="lobby-host">Host: <strong>${escapeHtml(room.hostNick)}</strong> &middot; Room #${Number(room.id)}</div>
          <div class="lobby-players">${playersHtml}</div>
        </article>
      `;
    }).join('');
  }

  function statusClass(status) {
    const norm = String(status || '').toLowerCase();
    if (norm === 'perfect') return 'status-perfect';
    if (norm === 'playable') return 'status-playable';
    if (norm === 'in-game') return 'status-in-game';
    return 'status-target';
  }

  function renderCompat(games) {
    const body = $('compatBody');
    if (!games || games.length === 0) {
      body.innerHTML = '<tr><td colspan="6" class="table-empty">No matching PSP titles found.</td></tr>';
      return;
    }
    body.innerHTML = games.map((g) => `
      <tr>
        <td><strong>${escapeHtml(g.title)}</strong></td>
        <td><code>${escapeHtml(g.discId)}</code></td>
        <td><span class="status-badge ${statusClass(g.status)}">${escapeHtml(g.status)}</span></td>
        <td>${escapeHtml(g.fps)}</td>
        <td>${escapeHtml(g.multiplayer)}</td>
        <td style="color: var(--text-secondary)">${escapeHtml(g.notes)}</td>
      </tr>
    `).join('');
  }

  function filterAndRenderCompat() {
    const q = currentQuery.trim().toLowerCase();
    const filtered = cachedGames.filter((g) => {
      const matchQ = !q || g.title.toLowerCase().includes(q) || g.discId.toLowerCase().includes(q);
      const matchS = currentFilter === 'all' || g.status.toLowerCase() === currentFilter;
      return matchQ && matchS;
    });
    renderCompat(filtered);
  }

  async function loadCompat() {
    try {
      const res = await fetch('/api/compat');
      const data = await res.json();
      cachedGames = data.games || [];
      filterAndRenderCompat();
    } catch {
      $('compatBody').innerHTML = '<tr><td colspan="6" class="table-empty">Could not load compatibility database.</td></tr>';
    }
  }

  async function loadReleases() {
    try {
      const res = await fetch('/api/releases');
      const data = await res.json();
      const latest = (data.releases || [])[0];
      if (!latest) return;
      $('releaseVersion').textContent = latest.version;
      $('releaseDate').textContent = latest.date;
      $('releaseFirmware').textContent = latest.firmware;
      $('releaseDownloads').textContent = Number(data.downloads ?? 0).toLocaleString();
      $('releasePkgStatus').textContent = data.packageAvailable ? 'Package Live' : 'Build Locally';
      $('releaseHighlights').innerHTML = (latest.highlights || [])
        .map((line) => `<li>${escapeHtml(line)}</li>`)
        .join('');
    } catch {
      // Non-fatal
    }
  }

  function connectSse() {
    const es = new EventSource('/api/events');
    es.addEventListener('status', (ev) => {
      try {
        renderStatus(JSON.parse(ev.data));
      } catch {}
    });
    es.addEventListener('compat_updated', () => {
      void loadCompat();
    });
    es.addEventListener('chat', (ev) => {
      try {
        const msg = JSON.parse(ev.data);
        if (msg.channel === activeChatChannel || (activeChatChannel.startsWith('dm:') && msg.channel.startsWith('dm:'))) {
          appendChatLine(msg);
        }
      } catch {}
    });
    es.onerror = () => {
      const pulse = $('hubPulse');
      pulse.classList.remove('online');
      pulse.classList.add('offline');
      $('hubPillText').textContent = 'Reconnecting to Hub...';
    };
  }

  // Copy Hub endpoint
  $('copyHubBtn').addEventListener('click', async () => {
    const text = $('hubAddressText').textContent;
    try {
      await navigator.clipboard.writeText(text);
      $('copyHubBtn').textContent = 'Copied!';
      setTimeout(() => { $('copyHubBtn').textContent = 'Copy'; }, 1600);
    } catch {
      $('copyHubBtn').textContent = 'Select';
    }
  });

  // Compatibility search & filter
  $('compatSearch').addEventListener('input', (e) => {
    currentQuery = e.target.value;
    filterAndRenderCompat();
  });

  $('compatFilters').addEventListener('click', (e) => {
    const btn = e.target.closest('button[data-status]');
    if (!btn) return;
    currentFilter = btn.dataset.status;
    for (const b of $('compatFilters').querySelectorAll('button')) {
      b.classList.toggle('active', b === btn);
    }
    filterAndRenderCompat();
  });

  // --- P5PSP Online Accounts ---
  const TOKEN_KEY = 'p5psp_auth_token';
  let authMode = 'login'; // 'login' | 'register'
  let authToken = localStorage.getItem(TOKEN_KEY) || '';

  function setAuthMode(mode) {
    authMode = mode;
    $('tabSignIn').classList.toggle('active', mode === 'login');
    $('tabRegister').classList.toggle('active', mode === 'register');
    $('displayNameWrap').style.display = mode === 'register' ? 'flex' : 'none';
    $('authSubmitBtn').textContent = mode === 'register' ? 'Create P5PSP Account' : 'Sign In to P5PSP';
    $('authError').style.display = 'none';
  }

  function renderAccountDashboard(account, friendProfiles = [], incomingProfiles = []) {
    if (!account) {
      $('authLoggedOut').style.display = '';
      $('authLoggedIn').style.display = 'none';
      $('navAccountText').textContent = 'Sign In';
      return;
    }
    $('authLoggedOut').style.display = 'none';
    $('authLoggedIn').style.display = '';
    $('navAccountText').textContent = `@${account.username}`;
    $('profAvatar').textContent = (account.displayName || account.username).slice(0, 2).toUpperCase();
    $('profAvatar').style.background = account.avatarColor || '#3a72ff';
    $('profDisplayName').textContent = account.displayName || account.username;
    $('profUsername').textContent = `@${account.username}`;
    $('profOnlineBadge').textContent = account.online
      ? (account.playingGame ? `PS5: ${account.playingGame}` : 'PS5 Online')
      : `Signed In (${account.presenceStatus || 'online'})`;
    $('profHosted').textContent = String(account.stats?.roomsHosted ?? 0);
    $('profJoined').textContent = String(account.stats?.roomsJoined ?? 0);
    $('profConsoles').textContent = String((account.linkedMacs || []).length);
    $('editDisplayName').value = account.displayName || '';
    $('editBio').value = account.bio || '';
    if ($('editPrivacy')) $('editPrivacy').value = account.privacy || 'public';
    if ($('editPresence')) $('editPresence').value = account.presenceStatus || 'online';
    if ($('editAvatarColor')) $('editAvatarColor').value = account.avatarColor || '#3a72ff';
    if ($('editAllowRequests')) $('editAllowRequests').checked = account.allowFriendRequests !== false;

    const reqBox = $('incomingRequestsList');
    if (reqBox) {
      if (incomingProfiles && incomingProfiles.length > 0) {
        reqBox.innerHTML = incomingProfiles.map((r) => `
          <div class="friend-row" style="border-color:rgba(58,114,255,0.45);">
            <div>
              <strong>${escapeHtml(r.displayName)}</strong>
              <span class="verified-handle">@${escapeHtml(r.username)}</span>
              <span style="font-size:12px;color:#93c5fd;"> wants to be friends</span>
            </div>
            <div style="display:flex;gap:6px;">
              <button type="button" class="pill active" data-accept="${escapeHtml(r.username)}">Accept</button>
              <button type="button" class="pill" data-decline="${escapeHtml(r.username)}">Decline</button>
            </div>
          </div>
        `).join('');
      } else {
        reqBox.innerHTML = '';
      }
    }

    const fList = $('friendsList');
    if (!friendProfiles || friendProfiles.length === 0) {
      fList.innerHTML = '<div style="color:var(--text-secondary);font-size:13px;margin-top:8px;">No friends yet. Send a friend request by @username above!</div>';
    } else {
      fList.innerHTML = friendProfiles.map((f) => `
        <div class="friend-row">
          <div style="cursor:pointer;" data-view-profile="${escapeHtml(f.username)}">
            <strong>${escapeHtml(f.displayName)}</strong>
            <span class="verified-handle">@${escapeHtml(f.username)}</span>
          </div>
          <div style="display:flex;gap:8px;align-items:center;">
            <span class="status-badge ${f.online ? 'status-perfect' : 'status-target'}">
              ${f.online ? (f.playingGame ? escapeHtml(f.playingGame) : 'PS5 Online') : 'Offline'}
            </span>
            <button type="button" class="pill" data-dm="${escapeHtml(f.username)}">Chat</button>
            <button type="button" class="pill" data-view-profile="${escapeHtml(f.username)}">Profile</button>
          </div>
        </div>
      `).join('');
    }
  }

  let activeChatChannel = 'global';

  function appendChatLine(m) {
    const box = $('chatLog');
    if (!box) return;
    if (box.dataset.empty === '1') {
      box.innerHTML = '';
      box.dataset.empty = '0';
    }
    const row = document.createElement('div');
    row.className = 'chat-line';
    row.innerHTML = `<span class="chat-sender" data-view-profile="${escapeHtml(m.sender)}">@${escapeHtml(m.sender)}</span> <span class="chat-text">${escapeHtml(m.text)}</span>`;
    box.appendChild(row);
    box.scrollTop = box.scrollHeight;
  }

  async function loadChat(channel = 'global') {
    activeChatChannel = channel;
    if ($('chatChannelLabel')) {
      $('chatChannelLabel').textContent = channel === 'global' ? '#global-hub' : channel;
    }
    const headers = authToken ? { authorization: `Bearer ${authToken}` } : {};
    try {
      const res = await fetch(`/api/chat?channel=${encodeURIComponent(channel)}`, { headers });
      const data = await res.json();
      const box = $('chatLog');
      if (!box) return;
      const msgs = data.messages || [];
      if (msgs.length === 0) {
        box.dataset.empty = '1';
        box.innerHTML = '<div style="color:var(--text-secondary);font-size:13px;">No messages yet — say hello!</div>';
      } else {
        box.dataset.empty = '0';
        box.innerHTML = '';
        msgs.forEach(appendChatLine);
      }
    } catch {}
  }

  async function loadPlayersDirectory() {
    const dir = $('playersDirectory');
    if (!dir) return;
    const headers = authToken ? { authorization: `Bearer ${authToken}` } : {};
    try {
      const res = await fetch('/api/accounts', { headers });
      const data = await res.json();
      const accs = data.accounts || [];
      if (accs.length === 0) {
        dir.innerHTML = '<div style="color:var(--text-secondary);font-size:13px;">No public accounts registered yet.</div>';
        return;
      }
      dir.innerHTML = accs.map((a) => `
        <div class="friend-row" style="cursor:pointer;" data-view-profile="${escapeHtml(a.username)}">
          <div style="display:flex;align-items:center;gap:10px;">
            <span class="mini-avatar" style="background:${escapeHtml(a.avatarColor || '#3a72ff')}">${escapeHtml((a.displayName || a.username).slice(0, 2).toUpperCase())}</span>
            <div>
              <strong>${escapeHtml(a.displayName)}</strong>
              <span class="verified-handle">@${escapeHtml(a.username)}</span>
              ${a.mutualFriends?.length ? `<div style="font-size:11px;color:#93c5fd;">${a.mutualFriends.length} mutual friend(s)</div>` : ''}
            </div>
          </div>
          <span class="status-badge ${a.online ? 'status-perfect' : 'status-target'}">
            ${a.online ? (a.playingGame ? escapeHtml(a.playingGame) : 'Online') : `${a.stats?.totalMinutes || 0}m`}
          </span>
        </div>
      `).join('');
    } catch {}
  }

  async function openProfileModal(username) {
    const modal = $('profileModal');
    if (!modal || !username) return;
    const headers = authToken ? { authorization: `Bearer ${authToken}` } : {};
    try {
      const res = await fetch(`/api/accounts/profile/${encodeURIComponent(username)}`, { headers });
      if (!res.ok) return;
      const { account: a } = await res.json();
      $('modalAvatar').textContent = (a.displayName || a.username).slice(0, 2).toUpperCase();
      $('modalAvatar').style.background = a.avatarColor || '#3a72ff';
      $('modalDisplayName').textContent = a.displayName || a.username;
      $('modalUsername').textContent = `@${a.username}`;
      $('modalStatus').textContent = a.online ? (a.playingGame ? `Playing ${a.playingGame}` : 'Online on PS5') : 'Offline';
      $('modalBio').textContent = a.bio || 'P5PSP Online Player';
      $('modalHosted').textContent = String(a.stats?.roomsHosted ?? 0);
      $('modalJoined').textContent = String(a.stats?.roomsJoined ?? 0);
      $('modalMinutes').textContent = `${a.stats?.totalMinutes ?? 0}m`;
      $('modalMutuals').textContent = a.mutualFriends?.length
        ? `Mutual Friends (${a.mutualFriends.length}): ${a.mutualFriends.map((m) => '@' + m).join(', ')}`
        : 'Mutual Friends: 0';
      const games = a.gamesPlayed || [];
      $('modalGames').innerHTML = games.length
        ? games.map((g) => `<div class="friend-row"><span><strong>${escapeHtml(g.title)}</strong> <code>${escapeHtml(g.discId)}</code></span><span>${g.minutes} min</span></div>`).join('')
        : '<div style="color:var(--text-secondary);font-size:13px;">No recorded playtime yet.</div>';

      const act = $('modalActions');
      act.innerHTML = '';
      if (authToken && a.relation !== 'self') {
        if (a.relation === 'friends') {
          act.innerHTML = `<button class="btn btn-primary" data-dm="${escapeHtml(a.username)}">Direct Message</button><button class="btn btn-ghost" data-remove-friend="${escapeHtml(a.username)}">Remove Friend</button>`;
        } else if (a.relation === 'incoming') {
          act.innerHTML = `<button class="btn btn-primary" data-accept="${escapeHtml(a.username)}">Accept Friend Request</button>`;
        } else if (a.relation === 'outgoing') {
          act.innerHTML = `<span class="verified-handle">Friend request sent</span>`;
        } else {
          act.innerHTML = `<button class="btn btn-primary" data-req-friend="${escapeHtml(a.username)}">Add Friend</button>`;
        }
      }
      modal.style.display = 'flex';
    } catch {}
  }

  async function refreshMyAccount() {
    if (!authToken) {
      renderAccountDashboard(null);
      void loadPlayersDirectory();
      return;
    }
    try {
      const res = await fetch('/api/auth/me', {
        headers: { authorization: `Bearer ${authToken}` },
      });
      if (!res.ok) {
        authToken = '';
        localStorage.removeItem(TOKEN_KEY);
        renderAccountDashboard(null);
        return;
      }
      const data = await res.json();
      renderAccountDashboard(data.account, data.friendProfiles || [], data.incomingProfiles || []);
      void loadPlayersDirectory();
    } catch {}
  }

  if ($('tabSignIn')) {
    $('tabSignIn').addEventListener('click', () => setAuthMode('login'));
    $('tabRegister').addEventListener('click', () => setAuthMode('register'));

    $('authForm').addEventListener('submit', async (e) => {
      e.preventDefault();
      $('authError').style.display = 'none';
      const endpoint = authMode === 'register' ? '/api/auth/register' : '/api/auth/login';
      try {
        const res = await fetch(endpoint, {
          method: 'POST',
          headers: { 'content-type': 'application/json' },
          body: JSON.stringify({
            username: $('authUsername').value.trim(),
            password: $('authPassword').value,
            displayName: $('authDisplayName').value.trim(),
          }),
        });
        const data = await res.json();
        if (!res.ok) {
          $('authError').textContent = data.error || 'Authentication failed';
          $('authError').style.display = 'block';
          return;
        }
        authToken = data.token;
        localStorage.setItem(TOKEN_KEY, authToken);
        $('authPassword').value = '';
        await refreshMyAccount();
      } catch {
        $('authError').textContent = 'Could not reach P5PSP Hub server';
        $('authError').style.display = 'block';
      }
    });

    $('btnSignOut').addEventListener('click', async () => {
      if (authToken) {
        await fetch('/api/auth/logout', {
          method: 'POST',
          headers: { authorization: `Bearer ${authToken}` },
        }).catch(() => {});
      }
      authToken = '';
      localStorage.removeItem(TOKEN_KEY);
      renderAccountDashboard(null);
    });

    $('profileForm').addEventListener('submit', async (e) => {
      e.preventDefault();
      $('profileMsg').textContent = '';
      const res = await fetch('/api/auth/profile', {
        method: 'POST',
        headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
        body: JSON.stringify({
          displayName: $('editDisplayName').value.trim(),
          bio: $('editBio').value.trim(),
          privacy: $('editPrivacy')?.value || 'public',
          presenceStatus: $('editPresence')?.value || 'online',
          avatarColor: $('editAvatarColor')?.value || '#3a72ff',
          allowFriendRequests: $('editAllowRequests') ? $('editAllowRequests').checked : true,
        }),
      });
      if (res.ok) {
        $('profileMsg').textContent = 'Saved & synced to PS5!';
        await refreshMyAccount();
      }
    });

    $('linkConsoleForm').addEventListener('submit', async (e) => {
      e.preventDefault();
      const msg = $('linkConsoleMsg');
      msg.className = 'auth-msg';
      msg.textContent = 'Linking PS5...';
      const res = await fetch('/api/auth/link-console', {
        method: 'POST',
        headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
        body: JSON.stringify({ code: $('linkCodeInput').value.trim().toUpperCase() }),
      });
      const data = await res.json();
      if (!res.ok) {
        msg.className = 'auth-msg error';
        msg.textContent = data.error || 'Link failed';
        return;
      }
      msg.className = 'auth-msg ok';
      msg.textContent = data.pushedLive
        ? `PS5 (${data.mac}) signed in LIVE right now!`
        : `PS5 (${data.mac}) linked to your account!`;
      $('linkCodeInput').value = '';
      await refreshMyAccount();
    });

    $('friendForm').addEventListener('submit', async (e) => {
      e.preventDefault();
      const msg = $('friendMsg');
      msg.textContent = '';
      const res = await fetch('/api/auth/friends/request', {
        method: 'POST',
        headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
        body: JSON.stringify({ username: $('friendUserInput').value.trim().replace(/^@/, '') }),
      });
      const data = await res.json();
      if (!res.ok) {
        msg.className = 'auth-msg error';
        msg.textContent = data.error || 'Could not send request';
        return;
      }
      msg.className = 'auth-msg ok';
      msg.textContent = data.action === 'accepted' ? `Now friends with @${data.targetUsername}!` : `Friend request sent to @${data.targetUsername}!`;
      $('friendUserInput').value = '';
      await refreshMyAccount();
    });

    if ($('chatForm')) {
      $('chatForm').addEventListener('submit', async (e) => {
        e.preventDefault();
        if (!authToken) {
          $('chatMsg').className = 'auth-msg error';
          $('chatMsg').textContent = 'Sign in above to send chat messages.';
          return;
        }
        const text = $('chatInput').value.trim();
        if (!text) return;
        const res = await fetch('/api/chat', {
          method: 'POST',
          headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
          body: JSON.stringify({ channel: activeChatChannel, text }),
        });
        const data = await res.json();
        if (!res.ok) {
          $('chatMsg').className = 'auth-msg error';
          $('chatMsg').textContent = data.error || 'Message failed';
          return;
        }
        $('chatMsg').textContent = '';
        $('chatInput').value = '';
      });
    }

    if ($('chatChannelTabs')) {
      $('chatChannelTabs').addEventListener('click', (e) => {
        const b = e.target.closest('button[data-channel]');
        if (b) void loadChat(b.dataset.channel);
      });
    }

    if ($('closeProfileModal')) {
      $('closeProfileModal').addEventListener('click', () => { $('profileModal').style.display = 'none'; });
    }

    document.addEventListener('click', async (e) => {
      const vp = e.target.closest('[data-view-profile]');
      if (vp) {
        void openProfileModal(vp.dataset.viewProfile);
        return;
      }
      const dm = e.target.closest('[data-dm]');
      if (dm) {
        if ($('profileModal')) $('profileModal').style.display = 'none';
        void loadChat(`dm:${dm.dataset.dm}`);
        document.getElementById('social')?.scrollIntoView({ behavior: 'smooth' });
        return;
      }
      const acc = e.target.closest('[data-accept]');
      if (acc && authToken) {
        await fetch('/api/auth/friends/accept', {
          method: 'POST',
          headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
          body: JSON.stringify({ username: acc.dataset.accept }),
        });
        if ($('profileModal')) $('profileModal').style.display = 'none';
        await refreshMyAccount();
        return;
      }
      const dec = e.target.closest('[data-decline]');
      if (dec && authToken) {
        await fetch('/api/auth/friends/decline', {
          method: 'POST',
          headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
          body: JSON.stringify({ username: dec.dataset.decline }),
        });
        await refreshMyAccount();
        return;
      }
      const reqF = e.target.closest('[data-req-friend]');
      if (reqF && authToken) {
        await fetch('/api/auth/friends/request', {
          method: 'POST',
          headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
          body: JSON.stringify({ username: reqF.dataset.reqFriend }),
        });
        void openProfileModal(reqF.dataset.reqFriend);
        await refreshMyAccount();
        return;
      }
      const remF = e.target.closest('[data-remove-friend]');
      if (remF && authToken) {
        await fetch('/api/auth/friends/remove', {
          method: 'POST',
          headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
          body: JSON.stringify({ username: remF.dataset.removeFriend }),
        });
        if ($('profileModal')) $('profileModal').style.display = 'none';
        await refreshMyAccount();
      }
    });
  }

  // Bootstrap
  void fetch('/api/status').then((r) => r.json()).then(renderStatus).catch(() => {});
  void loadCompat();
  void loadReleases();
  void refreshMyAccount();
  void loadChat('global');
  connectSse();
})();
