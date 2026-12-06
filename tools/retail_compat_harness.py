#!/usr/bin/env python3
"""
P5PSP Retail Media & Compatibility Harness
Runs p5psp_cli headlessly across a directory of legally owned PSP ISO/CSO files,
recording boot status, ELF/PRX loading, unresolved NIDs, bus faults, frame timing,
pixel activity (non-black framebuffer detection), and automatic crash/halt diagnostics.
"""
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def parse_ppm_activity(ppm_path: Path) -> tuple[int, int, int]:
    """Return (non_black_pixels, unique_sampled_colors, total_pixels) from binary P6 PPM."""
    try:
        data = ppm_path.read_bytes()
        # Header: P6\n480 272\n255\n
        nl = 0
        idx = 0
        while nl < 3 and idx < len(data):
            if data[idx] == 10:
                nl += 1
            idx += 1
        rgb = data[idx:]
        total = len(rgb) // 3
        if total == 0:
            return (0, 0, 0)
        non_black = 0
        colors = set()
        step = 3 * 4  # sample every 4th pixel for speed
        for off in range(0, len(rgb) - 2, step):
            r, g, b = rgb[off], rgb[off + 1], rgb[off + 2]
            if r > 8 or g > 8 or b > 8:
                non_black += 1
                if len(colors) < 512:
                    colors.add((r >> 3, g >> 3, b >> 3))
        return (non_black * 4, len(colors), total)
    except Exception:
        return (0, 0, 0)


def test_single_iso(cli_bin: Path, iso_path: Path, frames: int, timeout_s: int) -> dict:
    t0 = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="p5psp_compat_") as tmp:
        ppm_path = Path(tmp) / "frame.ppm"
        cmd = [str(cli_bin), str(iso_path), str(frames), str(ppm_path)]
        try:
            proc = subprocess.run(
                cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                errors="replace",
                timeout=timeout_s,
            )
            elapsed = time.monotonic() - t0
            out = (proc.stdout or "") + "\n" + (proc.stderr or "")
            timed_out = False
        except subprocess.TimeoutExpired as exc:
            elapsed = time.monotonic() - t0
            out = ((exc.stdout.decode("utf-8", "replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")) +
                   "\n" +
                   (exc.stderr.decode("utf-8", "replace") if isinstance(exc.stderr, bytes) else (exc.stderr or "")))
            proc = None
            timed_out = True

        non_black, unique_cols, total_px = parse_ppm_activity(ppm_path) if ppm_path.exists() else (0, 0, 0)

    title_m = re.search(r"ISO Title:\s*(.+?)\s*\(([^)]+)\)", out)
    load_m = re.search(r"Loaded\s+(\S+):\s+prx=(\d+)\s+enc=(\d+)\s+tag=0x([0-9a-fA-F]+).*?libs=(\d+)\s+funcs=(\d+)", out)
    ran_m = re.search(
        r"Ran\s+.*?:\s+frames=(\d+)\s+total_cycles=(\d+)\s+last_cycles=(\d+)\s+pc=0x([0-9a-fA-F]+)\s+fb=0x([0-9a-fA-F]+)\s+unresolved=(\d+)\s+faults=(\d+)\s+halted=(\d+)",
        out,
    )
    unres_nids = sorted(set(re.findall(r"Unresolved.*?0x[0-9a-fA-F]+.*|NID\s+0x[0-9a-fA-F]+.*", out)))
    halt_lines = [ln.strip() for ln in out.splitlines() if any(k in ln for k in ("ELF load failed", "halted", "fault", "Unresolved", "exit", "Exit", "WARN", "ERROR"))]

    ran_frames = int(ran_m.group(1)) if ran_m else 0
    unresolved = int(ran_m.group(6)) if ran_m else -1
    faults = int(ran_m.group(7)) if ran_m else -1
    halted = int(ran_m.group(8)) if ran_m else 1
    pc = f"0x{ran_m.group(4)}" if ran_m else "0x0"
    fb = f"0x{ran_m.group(5)}" if ran_m else "0x0"
    last_cycles = int(ran_m.group(3)) if ran_m else 0
    ms_per_frame = round((elapsed * 1000.0) / max(ran_frames, 1), 2) if ran_frames > 0 else 0.0

    if timed_out:
        status = "TIMEOUT"
    elif proc is None or proc.returncode != 0 or not ran_m:
        status = "LOAD_FAIL"
    elif halted and ran_frames < frames:
        status = "EXITED_EARLY"
    elif non_black > 500 and unique_cols >= 6:
        status = "RENDERING"
    elif ran_frames >= frames and faults == 0:
        status = "BOOT_BLACK"
    else:
        status = "FAULTED"

    return {
        "file": iso_path.name,
        "title": title_m.group(1).strip() if title_m else iso_path.stem,
        "disc_id": title_m.group(2).strip() if title_m else "UNKNOWN",
        "module": load_m.group(1) if load_m else "",
        "encrypted": bool(int(load_m.group(3))) if load_m else False,
        "status": status,
        "frames": ran_frames,
        "target_frames": frames,
        "elapsed_s": round(elapsed, 2),
        "ms_per_frame": ms_per_frame,
        "last_cycles": last_cycles,
        "pc": pc,
        "fb": fb,
        "unresolved": unresolved,
        "faults": faults,
        "halted": bool(halted),
        "non_black_px": non_black,
        "unique_colors": unique_cols,
        "notes": halt_lines[-5:],
        "unresolved_lines": unres_nids[:10],
    }


def main():
    ap = argparse.ArgumentParser(description="P5PSP Retail Media & Compatibility Harness")
    ap.add_argument("--roms-dir", default="/Users/armet/Documents/psp-games", help="Directory containing .iso/.cso files")
    ap.add_argument("--cli", default="build/p5psp_cli", help="Path to built p5psp_cli binary")
    ap.add_argument("--frames", type=int, default=90, help="Frames to emulate per title")
    ap.add_argument("--timeout", type=int, default=45, help="Per-game timeout in seconds")
    ap.add_argument("--jobs", type=int, default=4, help="Parallel worker processes")
    ap.add_argument("--filter", default="", help="Optional substring filter on filename")
    ap.add_argument("--json-out", default="", help="Write full JSON report to path")
    args = ap.parse_args()

    cli_bin = Path(args.cli).resolve()
    roms_dir = Path(args.roms_dir)
    if not cli_bin.exists():
        print(f"ERROR: {cli_bin} not found. Build host first: cmake --build build -j", file=sys.stderr)
        sys.exit(2)
    if not roms_dir.exists():
        print(f"ERROR: ROM directory {roms_dir} not found.", file=sys.stderr)
        sys.exit(2)

    isos = sorted(
        p for p in roms_dir.iterdir()
        if p.is_file() and p.suffix.lower() in (".iso", ".cso") and (args.filter.lower() in p.name.lower())
    )
    if not isos:
        print("No matching ISO/CSO files found.")
        sys.exit(1)

    print(f"Running P5PSP Retail Compatibility Harness across {len(isos)} titles ({args.frames} frames each)...")
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futs = [pool.submit(test_single_iso, cli_bin, p, args.frames, args.timeout) for p in isos]
        for fut in concurrent.futures.as_completed(futs):
            results.append(fut.result())

    results.sort(key=lambda r: (r["status"], r["title"]))
    print()
    print(f"{'DISC ID':10} {'STATUS':13} {'FRAMES':7} {'MS/F':6} {'UNRES':5} {'FAULT':5} {'VIS_PX':7} {'COL':4}  TITLE")
    print("-" * 100)
    for r in results:
        print(
            f"{r['disc_id']:10} {r['status']:13} {r['frames']:3d}/{r['target_frames']:<3d} "
            f"{r['ms_per_frame']:6.1f} {r['unresolved']:5d} {r['faults']:5d} "
            f"{r['non_black_px']:7d} {r['unique_colors']:4d}  {r['title'][:42]}"
        )
        if r["status"] in ("LOAD_FAIL", "EXITED_EARLY", "FAULTED", "TIMEOUT") and r["notes"]:
            for ln in r["notes"][-2:]:
                print(f"           -> {ln[:110]}")

    summary = {}
    for r in results:
        summary[r["status"]] = summary.get(r["status"], 0) + 1
    print("\nSummary:", json.dumps(summary))

    if args.json_out:
        Path(args.json_out).write_text(json.dumps({"summary": summary, "results": results}, indent=2))
        print(f"Wrote JSON report: {args.json_out}")


if __name__ == "__main__":
    main()
