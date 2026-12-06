import http from 'node:http';
import fs from 'node:fs';
import os from 'node:os';
import crypto from 'node:crypto';
import { execFile } from 'node:child_process';

const PORT = Number(process.env.ADMIN_PORT || 9090);
const HUB_URL = (process.env.HUB_URL || 'http://hub-server:8080').replace(/\/$/, '');
const HUB_API_SECRET = process.env.HUB_API_SECRET || 'p5psp-dev-secret';
const ADMIN_USER = process.env.ADMIN_USER || 'admin';
const ADMIN_PASS = process.env.ADMIN_DASHBOARD_PASSWORD || HUB_API_SECRET;
const DOCKER_SOCK = '/var/run/docker.sock';
const ALLOWED_CONTAINERS = new Set([
  'p5psp-hub',
  'p5psp-caddy',
  'p5psp-discord-bot',
  'p5psp-cloudflared',
]);

function checkBasicAuth(req) {
  const hdr = String(req.headers.authorization || '');
  if (!hdr.startsWith('Basic ')) return false;
  const decoded = Buffer.from(hdr.slice(6), 'base64').toString('utf8');
  const idx = decoded.indexOf(':');
  if (idx < 0) return false;
  const user = decoded.slice(0, idx);
  const pass = decoded.slice(idx + 1);
  const uA = Buffer.from(user);
  const uB = Buffer.from(ADMIN_USER);
  const pA = Buffer.from(pass);
  const pB = Buffer.from(ADMIN_PASS);
  if (uA.length !== uB.length || pA.length !== pB.length) return false;
  return crypto.timingSafeEqual(uA, uB) && crypto.timingSafeEqual(pA, pB);
}

function dockerReq(method, path) {
  return new Promise((resolve, reject) => {
    if (!fs.existsSync(DOCKER_SOCK)) {
      return reject(new Error('Docker socket unavailable'));
    }
    const req = http.request({ socketPath: DOCKER_SOCK, path, method }, (res) => {
      const chunks = [];
      res.on('data', (c) => chunks.push(c));
      res.on('end', () => {
        const raw = Buffer.concat(chunks);
        resolve({ status: res.statusCode || 500, body: raw });
      });
    });
    req.on('error', reject);
    req.end();
  });
}

function stripDockerLogHeaders(buf) {
  let out = '';
  let off = 0;
  while (off + 8 <= buf.length) {
    const type = buf[off];
    const len = buf.readUInt32BE(off + 4);
    if ((type === 1 || type === 2) && off + 8 + len <= buf.length) {
      out += buf.subarray(off + 8, off + 8 + len).toString('utf8');
      off += 8 + len;
    } else {
      return buf.toString('utf8');
    }
  }
  return out || buf.toString('utf8');
}

function getDiskUsage() {
  return new Promise((resolve) => {
    execFile('df', ['-k', '/'], (err, stdout) => {
      if (err) return resolve({ totalGb: 0, usedGb: 0, percent: 0 });
      const lines = stdout.trim().split('\n');
      const parts = (lines[1] || '').trim().split(/\s+/);
      const totalKb = Number(parts[1] || 0);
      const usedKb = Number(parts[2] || 0);
      resolve({
        totalGb: Number((totalKb / (1024 * 1024)).toFixed(1)),
        usedGb: Number((usedKb / (1024 * 1024)).toFixed(1)),
        percent: totalKb > 0 ? Math.round((usedKb / totalKb) * 100) : 0,
      });
    });
  });
}

async function getHostStats() {
  const totalMem = os.totalmem();
  const freeMem = os.freemem();
  const usedMem = totalMem - freeMem;
  const disk = await getDiskUsage();
  return {
    hostname: process.env.HOST_NAME || os.hostname(),
    cpuCores: os.cpus().length,
    loadAvg: os.loadavg().map((n) => Number(n.toFixed(2))),
    memTotalGb: Number((totalMem / (1024 ** 3)).toFixed(2)),
    memUsedGb: Number((usedMem / (1024 ** 3)).toFixed(2)),
    memPercent: Math.round((usedMem / totalMem) * 100),
    disk,
    uptimeSec: Math.floor(os.uptime()),
  };
}

async function getContainers() {
  try {
    const res = await dockerReq('GET', '/containers/json?all=1');
    const arr = JSON.parse(res.body.toString('utf8'));
    return arr
      .map((c) => ({
        id: c.Id.slice(0, 12),
        name: (c.Names?.[0] || '').replace(/^\//, ''),
        image: c.Image,
        state: c.State,
        status: c.Status,
      }))
      .filter((c) => c.name.startsWith('p5psp-'))
      .sort((a, b) => a.name.localeCompare(b.name));
  } catch (err) {
    return [{ name: 'docker-error', state: 'error', status: err.message, image: '' }];
  }
}

async function hubAdminFetch(endpoint, options = {}) {
  const res = await fetch(`${HUB_URL}${endpoint}`, {
    method: options.method || 'GET',
    headers: {
      'content-type': 'application/json',
      'x-p5psp-secret': HUB_API_SECRET,
    },
    body: options.body ? JSON.stringify(options.body) : undefined,
  });
  return res.json().catch(() => ({}));
}

function readJson(req) {
  return new Promise((resolve, reject) => {
    let raw = '';
    req.on('data', (c) => { raw += c; if (raw.length > 32768) reject(new Error('Too large')); });
    req.on('end', () => { try { resolve(raw ? JSON.parse(raw) : {}); } catch (e) { reject(e); } });
    req.on('error', reject);
  });
}

function sendJson(res, status, data) {
  res.writeHead(status, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
  res.end(JSON.stringify(data));
}

const HTML_PAGE = `<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8" />
<meta name="viewport" content="width=device-width, initial-scale=1.0" />
<title>P5PSP Ubuntu Server Management Dashboard</title>
<style>
  :root { --bg:#070b14; --card:#101726; --border:rgba(255,255,255,.09); --text:#f3f6fc; --muted:#93a2bd; --blue:#3a72ff; --green:#34d399; --amber:#f59e0b; --red:#f43f5e; }
  * { box-sizing:border-box; margin:0; padding:0; }
  body { font-family:-apple-system,BlinkMacSystemFont,"Inter",sans-serif; background:var(--bg); color:var(--text); padding:28px; max-width:1380px; margin:0 auto; }
  header { display:flex; justify-content:space-between; align-items:center; flex-wrap:wrap; gap:14px; margin-bottom:26px; padding-bottom:18px; border-bottom:1px solid var(--border); }
  h1 { font-size:1.55rem; font-weight:800; }
  .sub { color:var(--muted); font-size:.9rem; }
  .grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(200px,1fr)); gap:14px; margin-bottom:24px; }
  .card { background:var(--card); border:1px solid var(--border); border-radius:16px; padding:18px; }
  .stat-k { color:var(--muted); font-size:.76rem; text-transform:uppercase; letter-spacing:.06em; }
  .stat-v { font-size:1.6rem; font-weight:800; margin-top:6px; }
  .stat-s { color:var(--muted); font-size:.82rem; margin-top:4px; }
  section { margin-bottom:24px; }
  h2 { font-size:1.1rem; margin-bottom:12px; display:flex; justify-content:space-between; align-items:center; }
  table { width:100%; border-collapse:collapse; font-size:.9rem; }
  th, td { text-align:left; padding:11px 12px; border-bottom:1px solid var(--border); }
  th { color:var(--muted); font-size:.75rem; text-transform:uppercase; letter-spacing:.06em; }
  tr:last-child td { border-bottom:none; }
  .pill { display:inline-block; padding:3px 9px; border-radius:999px; font-size:.74rem; font-weight:700; }
  .ok { background:rgba(52,211,153,.16); color:#6ee7b7; }
  .warn { background:rgba(245,158,11,.16); color:#fcd34d; }
  .bad { background:rgba(244,63,94,.16); color:#fda4af; }
  .blue { background:rgba(58,114,255,.18); color:#93c5fd; }
  .btn { border:1px solid var(--border); background:rgba(255,255,255,.07); color:var(--text); padding:6px 11px; border-radius:8px; cursor:pointer; font-size:.8rem; font-weight:600; margin-right:6px; }
  .btn:hover { background:rgba(255,255,255,.14); }
  .btn-red { border-color:rgba(244,63,94,.4); color:#fda4af; }
  .btn-green { border-color:rgba(52,211,153,.4); color:#6ee7b7; }
  pre { background:#060910; border:1px solid var(--border); border-radius:12px; padding:14px; font-size:.78rem; color:#c8d4eb; max-height:300px; overflow:auto; white-space:pre-wrap; margin-top:12px; }
  .row-split { display:grid; grid-template-columns:1fr 1fr; gap:18px; }
  @media (max-width: 900px) { .row-split { grid-template-columns:1fr; } }
</style>
</head>
<body>
  <header>
    <div>
      <h1>P5PSP Ubuntu Server Management Dashboard</h1>
      <div class="sub" id="hostMeta">Private LAN Admin Panel &middot; Auto-refreshing every 5s</div>
    </div>
    <div>
      <button class="btn btn-green" onclick="refreshAll()">Refresh Now</button>
    </div>
  </header>

  <div class="grid" id="statsGrid"></div>

  <div class="row-split">
    <section class="card">
      <h2>Docker Services <span class="sub">Ubuntu 26.04 LTS</span></h2>
      <table>
        <thead><tr><th>Container</th><th>Status</th><th>Actions</th></tr></thead>
        <tbody id="containersBody"></tbody>
      </table>
      <pre id="logsBox">Select "Logs" on any container to inspect recent output.</pre>
    </section>

    <section class="card">
      <h2>Active Multiplayer Rooms</h2>
      <table>
        <thead><tr><th>Game</th><th>Host</th><th>Mode</th><th>Players</th><th></th></tr></thead>
        <tbody id="roomsBody"></tbody>
      </table>
    </section>
  </div>

  <section class="card">
    <h2>Registered P5PSP Accounts <span class="sub">Discord Server Verification &amp; Platform Link</span></h2>
    <table>
      <thead><tr><th>Account</th><th>Platform</th><th>Discord</th><th>Status</th><th>Stats</th><th>Actions</th></tr></thead>
      <tbody id="accountsBody"></tbody>
    </table>
  </section>

  <section class="card">
    <h2>Recent Moderation &amp; Security Events</h2>
    <table>
      <thead><tr><th>Time</th><th>Action</th><th>Target</th><th>Moderator</th><th>Reason</th></tr></thead>
      <tbody id="modBody"></tbody>
    </table>
  </section>

<script>
const esc = (s) => String(s ?? '').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');
const fmtUptime = (sec) => { const d=Math.floor(sec/86400), h=Math.floor((sec%86400)/3600), m=Math.floor((sec%3600)/60); return (d?d+'d ':'')+h+'h '+m+'m'; };

async function refreshAll() {
  const res = await fetch('/api/dashboard');
  if (!res.ok) return;
  const d = await res.json();
  const h = d.host || {};
  const hub = d.hub || {};
  document.getElementById('hostMeta').textContent =
    'Host: ' + (h.hostname || 'ubuntu') + ' · Cores: ' + (h.cpuCores || 0) + ' · Uptime: ' + fmtUptime(h.uptimeSec || 0) + ' · Discord Gate: ' + (hub.requireDiscordGate ? 'ENFORCED' : 'OPEN');

  document.getElementById('statsGrid').innerHTML = [
    ['CPU Load (1m)', (h.loadAvg?.[0] ?? 0), '5m: ' + (h.loadAvg?.[1] ?? 0) + ' · 15m: ' + (h.loadAvg?.[2] ?? 0)],
    ['RAM Usage', (h.memPercent ?? 0) + '%', (h.memUsedGb ?? 0) + ' / ' + (h.memTotalGb ?? 0) + ' GB'],
    ['NVMe Disk', (h.disk?.percent ?? 0) + '%', (h.disk?.usedGb ?? 0) + ' / ' + (h.disk?.totalGb ?? 0) + ' GB'],
    ['Online Consoles', hub.onlinePlayers ?? 0, 'Active Rooms: ' + (hub.activeRooms ?? 0)],
    ['Verified Accounts', (hub.verifiedAccounts ?? 0) + ' / ' + (hub.registeredAccounts ?? 0), 'Linked Discord: ' + (hub.linkedDiscordUsers ?? 0)],
    ['Security & Relay', hub.totalRelayedPackets ?? 0, 'Rate-Limit Blocks: ' + (hub.blockedRateLimitCount ?? 0) + ' · DL: ' + (hub.downloads ?? 0)],
  ].map(([k,v,s]) => '<div class="card"><div class="stat-k">'+k+'</div><div class="stat-v">'+esc(v)+'</div><div class="stat-s">'+esc(s)+'</div></div>').join('');

  document.getElementById('containersBody').innerHTML = (d.containers || []).map((c) => {
    const cls = c.state === 'running' ? 'ok' : 'bad';
    return '<tr><td><strong>'+esc(c.name)+'</strong></td><td><span class="pill '+cls+'">'+esc(c.status)+'</span></td><td>' +
      '<button class="btn" onclick="viewLogs(\\''+esc(c.name)+'\\')">Logs</button>' +
      (c.name !== 'p5psp-admin' ? '<button class="btn btn-red" onclick="restartContainer(\\''+esc(c.name)+'\\')">Restart</button>' : '') +
      '</td></tr>';
  }).join('');

  const rooms = hub.rooms || [];
  document.getElementById('roomsBody').innerHTML = rooms.length ? rooms.map((r) =>
    '<tr><td><strong>'+esc(r.gameTitle)+'</strong><div class="sub">'+esc(r.discId)+'</div></td><td>'+esc(r.hostNick)+'</td><td><span class="pill '+(r.allowCheats?'warn':'ok')+'">'+(r.allowCheats?'Cheats':'Fair Play')+'</span></td><td>'+r.playerCount+'/'+r.maxPlayers+'</td><td><button class="btn btn-red" onclick="closeRoom('+r.id+')">Close</button></td></tr>'
  ).join('') : '<tr><td colspan="5" class="sub">No active rooms</td></tr>';

  const accounts = hub.accounts || [];
  document.getElementById('accountsBody').innerHTML = accounts.length ? accounts.map((a) =>
    '<tr><td><strong>@'+esc(a.username)+'</strong><div class="sub">'+esc(a.displayName)+'</div></td>' +
    '<td><span class="pill blue">'+esc(a.platform || 'PS5')+'</span></td>' +
    '<td>'+esc(a.discordTag || 'Not linked')+'</td>' +
    '<td>' + (a.banned ? '<span class="pill bad">BANNED</span>' : (a.discordVerified ? '<span class="pill ok">Verified</span>' : '<span class="pill warn">Unverified</span>')) +
    (a.online ? ' <span class="pill blue">Online</span>' : '') + '</td>' +
    '<td>H:'+ (a.stats?.roomsHosted||0) +' J:'+ (a.stats?.roomsJoined||0) +' · '+ (a.stats?.totalMinutes||0) +'m</td>' +
    '<td>' +
      '<button class="btn btn-green" onclick="acctAct(\\''+esc(a.username)+'\\', \\''+(a.discordVerified?'unverify':'verify')+'\\')">'+(a.discordVerified?'Unverify':'Verify')+'</button>' +
      '<button class="btn" onclick="acctAct(\\''+esc(a.username)+'\\', \\'kick\\')">Kick</button>' +
      '<button class="btn btn-red" onclick="acctAct(\\''+esc(a.username)+'\\', \\''+(a.banned?'unban':'ban')+'\\')">'+(a.banned?'Unban':'Ban')+'</button>' +
    '</td></tr>'
  ).join('') : '<tr><td colspan="6" class="sub">No accounts yet</td></tr>';

  const mods = hub.recentModLogs || [];
  document.getElementById('modBody').innerHTML = mods.length ? mods.map((m) =>
    '<tr><td>'+esc((m.timestamp||'').slice(0,19).replace('T',' '))+'</td><td><span class="pill warn">'+esc(m.action)+'</span></td><td>'+esc(m.targetTag||m.targetId)+'</td><td>'+esc(m.moderator)+'</td><td>'+esc(m.reason)+'</td></tr>'
  ).join('') : '<tr><td colspan="5" class="sub">No recent moderation events</td></tr>';
}

async function viewLogs(name) {
  document.getElementById('logsBox').textContent = 'Loading logs for ' + name + '...';
  const r = await fetch('/api/docker/logs?name=' + encodeURIComponent(name));
  const d = await r.json();
  document.getElementById('logsBox').textContent = d.logs || d.error || 'No logs';
}
async function restartContainer(name) {
  if (!confirm('Restart ' + name + '?')) return;
  await fetch('/api/docker/restart', { method:'POST', headers:{'content-type':'application/json'}, body: JSON.stringify({ name }) });
  setTimeout(refreshAll, 1500);
}
async function acctAct(username, action) {
  await fetch('/api/hub/account-action', { method:'POST', headers:{'content-type':'application/json'}, body: JSON.stringify({ username, action }) });
  refreshAll();
}
async function closeRoom(roomId) {
  await fetch('/api/hub/close-room', { method:'POST', headers:{'content-type':'application/json'}, body: JSON.stringify({ roomId }) });
  refreshAll();
}
refreshAll();
setInterval(refreshAll, 5000);
</script>
</body>
</html>`;

const server = http.createServer(async (req, res) => {
  if (!checkBasicAuth(req)) {
    res.writeHead(401, {
      'www-authenticate': 'Basic realm="P5PSP Ubuntu Admin Dashboard"',
      'content-type': 'text/plain; charset=utf-8',
    });
    res.end('Authentication required');
    return;
  }

  const u = new URL(req.url || '/', `http://${req.headers.host || 'localhost'}`);
  if (u.pathname === '/' && req.method === 'GET') {
    res.writeHead(200, { 'content-type': 'text/html; charset=utf-8', 'cache-control': 'no-store' });
    res.end(HTML_PAGE);
    return;
  }
  if (u.pathname === '/api/dashboard' && req.method === 'GET') {
    const [host, containers, hub] = await Promise.all([
      getHostStats(),
      getContainers(),
      hubAdminFetch('/api/admin/overview').catch(() => ({})),
    ]);
    return sendJson(res, 200, { host, containers, hub });
  }
  if (u.pathname === '/api/docker/logs' && req.method === 'GET') {
    const name = String(u.searchParams.get('name') || '');
    if (!ALLOWED_CONTAINERS.has(name) && name !== 'p5psp-admin') {
      return sendJson(res, 400, { error: 'Unknown container' });
    }
    try {
      const r = await dockerReq('GET', `/containers/${encodeURIComponent(name)}/logs?stdout=1&stderr=1&tail=60`);
      return sendJson(res, 200, { logs: stripDockerLogHeaders(r.body) });
    } catch (err) {
      return sendJson(res, 500, { error: err.message });
    }
  }
  if (u.pathname === '/api/docker/restart' && req.method === 'POST') {
    const body = await readJson(req).catch(() => ({}));
    if (!ALLOWED_CONTAINERS.has(body.name)) return sendJson(res, 400, { error: 'Container restart not allowed' });
    try {
      await dockerReq('POST', `/containers/${encodeURIComponent(body.name)}/restart`);
      return sendJson(res, 200, { ok: true });
    } catch (err) {
      return sendJson(res, 500, { error: err.message });
    }
  }
  if (u.pathname === '/api/hub/account-action' && req.method === 'POST') {
    const body = await readJson(req).catch(() => ({}));
    const data = await hubAdminFetch('/api/admin/account-action', { method: 'POST', body });
    return sendJson(res, 200, data);
  }
  if (u.pathname === '/api/hub/close-room' && req.method === 'POST') {
    const body = await readJson(req).catch(() => ({}));
    const data = await hubAdminFetch('/api/admin/close-room', { method: 'POST', body });
    return sendJson(res, 200, data);
  }
  res.writeHead(404);
  res.end('Not found');
});

server.listen(PORT, '0.0.0.0', () => {
  console.log(`[P5PSP Admin Dashboard] Listening on http://0.0.0.0:${PORT} (Basic Auth user: ${ADMIN_USER})`);
});
