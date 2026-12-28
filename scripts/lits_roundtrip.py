#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check samples/ts_lits_export output end to end with lits-convert.

Reads the sample's console log, rebuilds the LiTS file from the "lits:" lines
and the network messages from the "msg:" lines, decodes both with
`lits-convert decode` (from lits-rs), and compares the result with the
"csv:" source samples the device printed.

    python3 scripts/lits_roundtrip.py console.log [--lits-convert PATH] [--out DIR]
"""

import argparse
import re
import subprocess
import sys
import tempfile
import zlib
from decimal import Decimal
from pathlib import Path

LINE = re.compile(r"^(csv|lits|msg|message \d+): ?(.*)$")


def parse(log):
    csv, file_hex, messages = [], [], []
    for raw in log.splitlines():
        m = LINE.match(raw.strip())
        if not m:
            continue
        kind, rest = m.groups()
        if kind == "csv":
            ts, value = rest.split(",")
            csv.append((int(ts), int(value)))
        elif kind == "lits":
            file_hex.append(rest)
        elif kind.startswith("message"):
            messages.append([])
        else:
            messages[-1].append(rest)
    return csv, bytes.fromhex("".join(file_hex)), [bytes.fromhex("".join(m)) for m in messages]


def as_file(blocks):
    """LiTS file framing: magic, then each block + end marker + CRC-32 (LE)."""
    out = bytearray(b"LiTS")
    for b in blocks:
        out += b + b"\x00" + zlib.crc32(b).to_bytes(4, "little")
    return bytes(out)


def decode(tool, data, path):
    path.write_bytes(data)
    res = subprocess.run([tool, "decode", str(path)], capture_output=True, text=True)
    if res.returncode != 0 or res.stderr.strip():
        sys.exit(f"lits-convert failed on {path.name}: {res.stderr.strip()}")
    lines = res.stdout.strip().splitlines()
    return lines[0], [(int(t), Decimal(v)) for t, v in (l.split(",") for l in lines[1:])]


# Newer lits-convert appends the unit to the column name.
HEADERS = ("time_ms,temperature", "time_ms,temperature_Cel")


def compare(what, header, rows, expected):
    want = [(t, Decimal(v) / 10) for t, v in expected]
    if header not in HEADERS:
        sys.exit(f"{what}: unexpected CSV header {header!r}")
    if rows != want:
        bad = next(i for i, (a, b) in enumerate(zip(rows + [None] * len(want), want)) if a != b)
        sys.exit(f"{what}: row {bad} decoded as {rows[bad] if bad < len(rows) else None}, "
                 f"want {want[bad]} ({len(rows)} rows, want {len(want)})")
    print(f"{what}: {len(rows)} samples match")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log", type=Path)
    ap.add_argument("--lits-convert", default="lits-convert")
    ap.add_argument("--out", type=Path, help="keep the .lits files here")
    ap.add_argument("--first-batch", type=int, default=240,
                    help="samples in the file export (FIRST_BATCH in the sample)")
    args = ap.parse_args()

    csv, file_bytes, messages = parse(args.log.read_text(errors="replace"))
    if not csv or not file_bytes or not messages:
        sys.exit("log has no csv/lits/msg lines; is it the ts_lits_export console?")

    out = args.out or Path(tempfile.mkdtemp())
    out.mkdir(parents=True, exist_ok=True)
    n_file = args.first_batch
    header, rows = decode(args.lits_convert, file_bytes, out / "temperature.lits")
    compare("file", header, rows, csv[:n_file])

    raw = len(csv[:n_file]) * 16  # u64 timestamp + i64 value per stored sample
    print(f"file: {len(file_bytes)} bytes vs {raw} raw ({len(file_bytes) / n_file:.2f} B/sample)")

    for i, msg in enumerate(messages):
        h, r = decode(args.lits_convert, as_file([msg]), out / f"message-{i}.lits")
        if h not in HEADERS or not r:
            sys.exit(f"message {i} does not decode on its own")
    header, rows = decode(args.lits_convert, as_file(messages), out / "messages.lits")
    compare("messages", header, rows, csv[n_file:])
    sizes = ", ".join(str(len(m)) for m in messages)
    print(f"messages: {len(messages)} blocks ({sizes} bytes), each decodes alone")


if __name__ == "__main__":
    main()
