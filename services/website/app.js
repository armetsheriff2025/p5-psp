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

  function renderAccountDashboard(account, friendProfiles = []) {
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
      : 'Signed In (Web)';
    $('profHosted').textContent = String(account.stats?.roomsHosted ?? 0);
    $('profJoined').textContent = String(account.stats?.roomsJoined ?? 0);
    $('profConsoles').textContent = String((account.linkedMacs || []).length);
    $('editDisplayName').value = account.displayName || '';
    $('editBio').value = account.bio || '';

    const fList = $('friendsList');
    if (!friendProfiles || friendProfiles.length === 0) {
      fList.innerHTML = '<div style="color:var(--text-secondary);font-size:13px;margin-top:8px;">No friends added yet. Enter a player&rsquo;s @username above!</div>';
    } else {
      fList.innerHTML = friendProfiles.map((f) => `
        <div class="friend-row">
          <div>
            <strong>${escapeHtml(f.displayName)}</strong>
            <span class="verified-handle">@${escapeHtml(f.username)}</span>
          </div>
          <span class="status-badge ${f.online ? 'status-perfect' : 'status-target'}">
            ${f.online ? (f.playingGame ? escapeHtml(f.playingGame) : 'PS5 Online') : 'Offline'}
          </span>
        </div>
      `).join('');
    }
  }

  async function refreshMyAccount() {
    if (!authToken) {
      renderAccountDashboard(null);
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
      renderAccountDashboard(data.account, data.friendProfiles || []);
    } catch {
      // Keep current UI state on transient network glitch
    }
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
      const res = await fetch('/api/auth/friends', {
        method: 'POST',
        headers: { 'content-type': 'application/json', authorization: `Bearer ${authToken}` },
        body: JSON.stringify({ username: $('friendUserInput').value.trim() }),
      });
      const data = await res.json();
      if (!res.ok) {
        msg.className = 'auth-msg error';
        msg.textContent = data.error || 'Could not update friend';
        return;
      }
      msg.className = 'auth-msg ok';
      msg.textContent = data.action === 'added' ? `Added @${data.targetUsername}` : `Removed @${data.targetUsername}`;
      $('friendUserInput').value = '';
      await refreshMyAccount();
    });
  }

  // Bootstrap
  void fetch('/api/status').then((r) => r.json()).then(renderStatus).catch(() => {});
  void loadCompat();
  void loadReleases();
  void refreshMyAccount();
  connectSse();
})();
