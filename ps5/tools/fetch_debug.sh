#!/usr/bin/env bash
# Fetch the P5PSP debug report and live telemetry directly from the PS5 over klog (:3232) and FTP (:2121).
set -euo pipefail

PS5_HOST="${1:-${PS5_HOST:-192.168.12.173}}"
FTP_PORT="${FTP_PORT:-2121}"
KLOG_PORT="${KLOG_PORT:-3232}"

python3 - "$PS5_HOST" "$FTP_PORT" "$KLOG_PORT" <<'PY'
from ftplib import FTP
import socket, sys

host, ftp_port, klog_port = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])

print(f"=== Fetching live [P5PSP] klog & debug report from {host}:{klog_port} ===")
s = socket.socket()
s.settimeout(2.0)
klog_text = ""
try:
    s.connect((host, klog_port))
    chunks = []
    total = 0
    try:
        while total < 256 * 1024:
            c = s.recv(4096)
            if not c:
                break
            chunks.append(c)
            total += len(c)
    except socket.timeout:
        pass
    klog_text = b"".join(chunks).decode("utf-8", errors="replace")
except Exception as e:
    print(f"(klog unavailable: {e})")
finally:
    s.close()

lines = klog_text.splitlines()
begin_idx = -1
end_idx = -1
for i, ln in enumerate(lines):
    if "[P5PSP-DBG-BEGIN]" in ln:
        begin_idx = i
        end_idx = -1
    elif "[P5PSP-DBG-END]" in ln and begin_idx >= 0:
        end_idx = i

if begin_idx >= 0:
    print("\n--- Latest Exported Debug Report (klog) ---")
    stop = end_idx if end_idx > begin_idx else len(lines)
    for ln in lines[begin_idx + 1:stop]:
        pos = ln.find("[P5PSP-DBG] ")
        print(ln[pos + 12:] if pos >= 0 else ln)

dbg_sessions = [ln for ln in lines if "[P5PSP-DBG]" in ln and "Session=" in ln]
if dbg_sessions:
    print("\n--- Latest Session Snapshots ---")
    for ln in dbg_sessions[-5:]:
        print(ln)

p5_lines = [ln for ln in lines if "[P5PSP]" in ln]
print(f"\n--- Recent [P5PSP] Log Lines (last {min(len(p5_lines), 30)} of {len(p5_lines)}) ---")
for ln in p5_lines[-30:]:
    print(ln)

# Optional FTP check if debug_report.txt was also written to /data/homebrew/PPSA99201/
try:
    with FTP() as ftp:
        ftp.connect(host, ftp_port, timeout=4)
        ftp.login("anonymous", "codex")
        buf = []
        ftp.retrbinary("RETR /data/homebrew/PPSA99201/debug_report.txt", buf.append)
        print("\n--- /data/homebrew/PPSA99201/debug_report.txt (FTP) ---")
        print(b"".join(buf).decode("utf-8", errors="replace"))
except Exception:
    pass
PY
