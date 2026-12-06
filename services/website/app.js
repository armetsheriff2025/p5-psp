const $ = (id) => document.getElementById(id);

function esc(str) {
  return String(str ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function renderStatus(data) {
  const rooms = Array.isArray(data.rooms) ? data.rooms : [];
  const online = Number(data.onlinePlayers || 0);
  const pulse = $('livePulseText');
  if (pulse) {
    pulse.textContent = `Hub Online · ${online} Console${online === 1 ? '' : 's'} Connected · ${rooms.length} Active Room${rooms.length === 1 ? '' : 's'}`;
  }
  const badge = $('lobbyCountBadge');
  if (badge) {
    badge.textContent = `${rooms.length} Active Room${rooms.length === 1 ? '' : 's'}`;
  }
  if (data.discordInviteUrl) {
    ['discordNavBtn', 'discordHeroBtn', 'discordFooterBtn'].forEach((id) => {
      const el = $(id);
      if (el) el.href = data.discordInviteUrl;
    });
  }
  renderLobbies(rooms);
}

function renderLobbies(rooms) {
  const grid = $('lobbiesGrid');
  if (!grid) return;
  if (!rooms.length) {
    grid.innerHTML = `
      <div class="glass-card empty-card">
        <strong>No open multiplayer lobbies right now.</strong>
        <p class="muted">Join our Discord server, link your console with <code>/link-ps5</code>, and open <strong>Network &rarr; Online Hub</strong> on PS5 to host a room.</p>
      </div>`;
    return;
  }
  grid.innerHTML = rooms
    .map((r) => {
      const modeClass = r.allowCheats ? 'badge-amber' : 'badge-emerald';
      const modeLabel = r.allowCheats ? 'Cheats Allowed' : 'Fair Play';
      return `
        <article class="glass-card lobby-card">
          <div class="lobby-top">
            <div>
              <h3>${esc(r.gameTitle)}</h3>
              <span class="disc-pill">${esc(r.discId)}</span>
            </div>
            <span class="badge ${modeClass}">${modeLabel}</span>
          </div>
          <div class="lobby-meta">
            <span>Host: <strong>${esc(r.hostNick || 'Player')}</strong></span>
            <span class="slots">${Number(r.playerCount || 1)} / ${Number(r.maxPlayers || 4)} Players</span>
          </div>
        </article>`;
    })
    .join('');
}

let allCompat = [];

function renderCompat() {
  const body = $('compatBody');
  if (!body) return;
  const q = ($('compatSearch')?.value || '').trim().toLowerCase();
  const st = ($('compatFilter')?.value || 'all').toLowerCase();
  const list = allCompat.filter((g) => {
    const matchQ = !q || g.title.toLowerCase().includes(q) || g.discId.toLowerCase().includes(q);
    const matchS = st === 'all' || g.status.toLowerCase() === st;
    return matchQ && matchS;
  });
  if (!list.length) {
    body.innerHTML = '<tr><td colspan="5" class="muted">No matching games found.</td></tr>';
    return;
  }
  body.innerHTML = list
    .map((g) => {
      const s = g.status.toLowerCase();
      const cls = s === 'playable' || s === 'perfect' ? 'badge-emerald' : s === 'in-game' ? 'badge-blue' : 'badge-muted';
      return `
        <tr>
          <td><strong>${esc(g.title)}</strong><div class="compat-note">${esc(g.notes || '')}</div></td>
          <td><code>${esc(g.discId)}</code></td>
          <td><span class="badge ${cls}">${esc(g.status)}</span></td>
          <td>${esc(g.fps || '—')}</td>
          <td>${esc(g.multiplayer || 'Single-Player')}</td>
        </tr>`;
    })
    .join('');
}

async function boot() {
  try {
    const [statusRes, compatRes] = await Promise.all([
      fetch('/api/status'),
      fetch('/api/compat'),
    ]);
    if (statusRes.ok) renderStatus(await statusRes.json());
    if (compatRes.ok) {
      const cdata = await compatRes.json();
      allCompat = cdata.games || [];
      renderCompat();
    }
  } catch {
    if ($('livePulseText')) $('livePulseText').textContent = 'P5PSP Online Network';
  }

  $('compatSearch')?.addEventListener('input', renderCompat);
  $('compatFilter')?.addEventListener('change', renderCompat);

  try {
    const es = new EventSource('/api/events');
    es.addEventListener('status', (e) => {
      try { renderStatus(JSON.parse(e.data)); } catch {}
    });
  } catch {}
}

boot();
