#!/usr/bin/env python3
"""Send an ELF payload (e.g. ftpsrv, klogsrv, ps5debug-NG, ShadowMountPlus) to PS5 elfldr (port 9021)."""

import socket
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: send_payload.py <ps5_ip> <payload.elf> [port=9021]", file=sys.stderr)
        return 2

    host = sys.argv[1]
    payload_path = Path(sys.argv[2])
    port = int(sys.argv[3]) if len(sys.argv) > 3 else 9021

    data = payload_path.read_bytes()
    with socket.create_connection((host, port), timeout=10) as sock:
        sock.sendall(data)
    print(f"Sent {len(data)} bytes ({payload_path.name}) to {host}:{port}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
