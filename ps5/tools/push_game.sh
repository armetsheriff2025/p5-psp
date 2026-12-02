#!/usr/bin/env bash
# Upload a local PSP .ISO, .CSO, or EBOOT.PBP game to the PS5 over FTP (ftpsrv)
# into /data/homebrew/PPSA99201/memstick/ISO/ (mounted as /app0/memstick/ISO/ inside the PS5 sandbox),
# or into a custom --dest directory such as /data/psp or /mnt/usb0/ISO.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PS5_HOST="${PS5_HOST:-}"
FTP_PORT="${FTP_PORT:-2121}"
FTP_USER="${PS5_FTP_USER:-anonymous}"
FTP_PASS="${PS5_FTP_PASSWORD:-codex}"
TITLE_ID="$(python3 -c 'import json; print(json.load(open("'"$ROOT_DIR"'/ps5/sce_sys/param.json"))["titleId"])')"
REMOTE_DIR="/data/homebrew/${TITLE_ID}/memstick/ISO"
REMOTE_NAME=""
DRY_RUN=0
LOCAL_FILE=""

usage() {
    echo "usage: $0 --host <PS5_IP> [--port 2121] [--dest /data/homebrew/${TITLE_ID}/memstick/ISO] [--name <filename>] [--dry-run] <path/to/game.iso|.cso|.pbp>" >&2
    exit 2
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --host) PS5_HOST="$2"; shift 2 ;;
        --port) FTP_PORT="$2"; shift 2 ;;
        --dest) REMOTE_DIR="$2"; shift 2 ;;
        --name) REMOTE_NAME="$2"; shift 2 ;;
        --dry-run) DRY_RUN=1; shift ;;
        -h|--help) usage ;;
        -*)
            echo "Unknown option: $1" >&2
            usage
            ;;
        *)
            if [[ -z "$LOCAL_FILE" ]]; then
                LOCAL_FILE="$1"
                shift
            else
                echo "Unexpected extra argument: $1" >&2
                usage
            fi
            ;;
    esac
done

[[ -n "$LOCAL_FILE" ]] || usage
[[ -f "$LOCAL_FILE" ]] || {
    echo "Error: file not found: $LOCAL_FILE" >&2
    exit 2
}

if [[ -z "$REMOTE_NAME" ]]; then
    REMOTE_NAME="$(basename "$LOCAL_FILE")"
fi

if [[ "$DRY_RUN" == "1" ]]; then
    echo "Dry run OK: would upload '$LOCAL_FILE' -> ftp://${PS5_HOST:-<PS5_HOST>}:$FTP_PORT${REMOTE_DIR}/${REMOTE_NAME}"
    exit 0
fi

[[ -n "$PS5_HOST" ]] || {
    echo "Error: set PS5_HOST=<your_ps5_ip> or pass --host <your_ps5_ip>" >&2
    exit 2
}

python3 - "$PS5_HOST" "$FTP_PORT" "$FTP_USER" "$FTP_PASS" "$LOCAL_FILE" "$REMOTE_DIR" "$REMOTE_NAME" <<'PY'
from ftplib import FTP, error_perm
from pathlib import Path
from posixpath import join
import sys
import time

host, port, user, password, local_path_str, remote_dir, remote_name = sys.argv[1:]
local_file = Path(local_path_str)
total_bytes = local_file.stat().st_size
remote_file = join(remote_dir, remote_name)
temp_file = join(remote_dir, f".{remote_name}.upload")


def reply_code(err):
    return str(err).split(maxsplit=1)[0]


def ensure_dir(ftp, path):
    cur = ""
    for part in path.strip("/").split("/"):
        cur += f"/{part}"
        try:
            ftp.mkd(cur)
        except error_perm as err:
            if reply_code(err) != "550":
                raise


def remove_if_present(ftp, path):
    try:
        # PS5 ftpsrv returns 226 on DELE instead of 250; sendcmd accepts any 2xx.
        ftp.sendcmd(f"DELE {path}")
        return True
    except error_perm as err:
        if reply_code(err) == "550":
            return False
        raise


print(f"Connecting to ftp://{host}:{port} ...")
with FTP() as ftp:
    ftp.connect(host, int(port), timeout=15)
    ftp.login(user, password)
    ftp.sock.settimeout(60)
    ensure_dir(ftp, remote_dir)
    remove_if_present(ftp, temp_file)

    t0 = time.monotonic()
    state = {"sent": 0, "last_report": t0}

    def on_chunk(buf):
        state["sent"] += len(buf)
        now = time.monotonic()
        if now - state["last_report"] >= 2.0 or state["sent"] >= total_bytes:
            elapsed = max(now - t0, 1e-6)
            mb_sent = state["sent"] / (1024 * 1024)
            mb_tot = total_bytes / (1024 * 1024)
            pct = (state["sent"] * 100.0 / total_bytes) if total_bytes else 100.0
            rate = mb_sent / elapsed
            print(f"  {mb_sent:7.1f} / {mb_tot:7.1f} MiB ({pct:5.1f}%)  {rate:5.1f} MiB/s", flush=True)
            state["last_report"] = now

    print(f"Uploading {local_file.name} ({total_bytes / (1024 * 1024):.1f} MiB) -> {remote_file}")
    with local_file.open("rb") as fh:
        ftp.storbinary(f"STOR {temp_file}", fh, blocksize=1024 * 1024, callback=on_chunk)

    remove_if_present(ftp, remote_file)
    ftp.rename(temp_file, remote_file)
    elapsed = max(time.monotonic() - t0, 1e-6)
    print(f"Done in {elapsed:.1f}s ({(total_bytes / (1024 * 1024)) / elapsed:.1f} MiB/s): ftp://{host}:{port}{remote_file}")
    try:
        ftp.quit()
    except Exception:
        pass
PY
