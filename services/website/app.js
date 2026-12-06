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
        .map((p) => `<span class="player-chip">${escapeHtml(p.nickname)}</span>`)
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

  // Bootstrap
  void fetch('/api/status').then((r) => r.json()).then(renderStatus).catch(() => {});
  void loadCompat();
  void loadReleases();
  connectSse();
})();
