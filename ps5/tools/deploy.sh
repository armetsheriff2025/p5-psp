#!/usr/bin/env bash
# Atomically deploy dist/PPSA99201/ (or .ffpfsc / .ffpkg) to /data/homebrew on PS5 over FTP.
# Handles PS5 ftpsrv's non-standard 226 response to DELE and uploads eboot.bin & param.json last.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PS5_HOST="${PS5_HOST:-}"
FTP_PORT="${FTP_PORT:-2121}"
FTP_USER="${PS5_FTP_USER:-anonymous}"
FTP_PASS="${PS5_FTP_PASSWORD:-codex}"
FORMAT="${DEPLOY_FORMAT:-folder}"
DRY_RUN="${DEPLOY_DRY_RUN:-0}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --host) PS5_HOST="$2"; shift 2 ;;
        --port) FTP_PORT="$2"; shift 2 ;;
        --format) FORMAT="$2"; shift 2 ;;
        --dry-run) DRY_RUN=1; shift ;;
        *)
            echo "usage: $0 --host <PS5_IP> [--port 2121] [--format folder|ffpfsc|ffpkg] [--dry-run]" >&2
            exit 2
            ;;
    esac
done

FORMAT="$(printf '%s' "$FORMAT" | tr '[:upper:]' '[:lower:]')"
TITLE_ID="$(python3 -c 'import json; print(json.load(open("'"$ROOT_DIR"'/ps5/sce_sys/param.json"))["titleId"])')"

if [[ "$FORMAT" == "folder" ]]; then
    ARTIFACT="$ROOT_DIR/dist/$TITLE_ID"
    [[ -f "$ARTIFACT/eboot.bin" && -f "$ARTIFACT/sce_sys/param.json" ]] || {
        echo "Missing packaged folder $ARTIFACT; run ps5/tools/package_ps5.sh first" >&2
        exit 2
    }
else
    ARTIFACT="$ROOT_DIR/dist/$TITLE_ID.$FORMAT"
    [[ -s "$ARTIFACT" ]] || {
        echo "Missing packaged image $ARTIFACT; run ps5/tools/package_ps5.sh $FORMAT first" >&2
        exit 2
    }
fi

if [[ "$DRY_RUN" == "1" ]]; then
    echo "Dry run OK: would deploy $ARTIFACT ($FORMAT) to ftp://${PS5_HOST:-<PS5_HOST>}:$FTP_PORT/data/homebrew/"
    exit 0
fi

[[ -n "$PS5_HOST" ]] || {
    echo "Error: set PS5_HOST=<your_ps5_ip> or pass --host <your_ps5_ip>" >&2
    exit 2
}

python3 - "$PS5_HOST" "$FTP_PORT" "$FTP_USER" "$FTP_PASS" "$TITLE_ID" "$FORMAT" "$ARTIFACT" <<'PY'
from ftplib import FTP, error_perm
from pathlib import Path
from posixpath import dirname, join
import sys

host, port, user, password, title_id, fmt, artifact_path = sys.argv[1:]
homebrew_root = "/data/homebrew"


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


def upload_atomic(ftp, local_file, remote_file):
    parent = dirname(remote_file)
    temp_file = join(parent, f".{remote_file.rsplit('/', 1)[-1]}.upload")
    ensure_dir(ftp, parent)
    remove_if_present(ftp, temp_file)
    with local_file.open("rb") as fh:
        ftp.storbinary(f"STOR {temp_file}", fh, blocksize=256 * 1024)
    remove_if_present(ftp, remote_file)
    ftp.rename(temp_file, remote_file)


with FTP() as ftp:
    ftp.connect(host, int(port), timeout=15)
    ftp.login(user, password)
    if fmt == "folder":
        src_root = Path(artifact_path)
        critical = [src_root / "eboot.bin", src_root / "sce_sys/param.json"]
        files = sorted(p for p in src_root.rglob("*") if p.is_file() and p not in critical) + critical
        remote_root = join(homebrew_root, title_id)
        for i, local_file in enumerate(files, 1):
            rel = local_file.relative_to(src_root).as_posix()
            print(f"[{i}/{len(files)}] Uploading {rel}")
            upload_atomic(ftp, local_file, join(remote_root, rel))
        print(f"Deployed standalone folder to ftp://{host}:{port}{remote_root}/")
    else:
        src_file = Path(artifact_path)
        remote_file = join(homebrew_root, f"{title_id}.{fmt}")
        upload_atomic(ftp, src_file, remote_file)
        print(f"Deployed image to ftp://{host}:{port}{remote_file}")
    try:
        ftp.quit()
    except (EOFError, OSError):
        pass
PY
