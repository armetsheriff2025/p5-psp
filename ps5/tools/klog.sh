#!/usr/bin/env bash
# Stream live PS5 kernel and homebrew logs from klogsrv (default TCP port 3232).
set -euo pipefail

PS5_HOST="${PS5_HOST:-${1:-}}"
KLOG_PORT="${KLOG_PORT:-3232}"

[[ -n "$PS5_HOST" ]] || {
    echo "usage: PS5_HOST=<ps5_ip> $0  (or $0 <ps5_ip>)" >&2
    exit 2
}

exec python3 - "$PS5_HOST" "$KLOG_PORT" <<'PY'
import socket
import sys

host = sys.argv[1]
port = int(sys.argv[2])
print(f"Connecting to PS5 klogsrv at {host}:{port} (Ctrl+C to stop)...")
with socket.create_connection((host, port), timeout=10) as sock:
    sock.settimeout(None)
    while True:
        chunk = sock.recv(4096)
        if not chunk:
            break
        sys.stdout.write(chunk.decode("utf-8", errors="replace"))
        sys.stdout.flush()
PY
