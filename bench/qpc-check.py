#!/usr/bin/env python3
"""Check one qpc-wake.py session, including both sides of system sleep."""
import csv
from pathlib import Path
from statistics import median
import sys


def sleep_ns(row):
    return row["post_continuous_ns"] - row["post_abs_end_ns"]


def check(path):
    with path.open() as stream:
        rows = [{key: int(value) for key, value in row.items()} for row in csv.DictReader(stream)]
    if not rows or "Using ARM64EC hardware performance counter" not in (
        path.parent / "wine.log"
    ).read_text(errors="replace"):
        sys.exit("Missing samples or fast path confirmation")

    offsets = []
    previous = 0
    wakes = []
    for i, row in enumerate(rows):
        if row["seq"] != i + 1 or row["backwards"] or row["qpc_hz"] != 10_000_000:
            sys.exit(f"Sequence, ordering or frequency error at sample {i + 1}")
        if i and sleep_ns(row) - sleep_ns(rows[i - 1]) > 1_000_000_000:
            wakes.append(i)
        nt, win = row["nt_qpc"], row["win_qpc"]
        if not previous <= nt <= win:
            sys.exit(f"QPC went backwards at sample {i + 1}")
        previous = win
        # IPC bounds the Windows reads. Allow a tick for rounding.
        if nt * 100 < row["pre_continuous_ns"] - 100 or win * 100 > row["post_continuous_ns"] + 100:
            sys.exit(f"QPC outside host interval at sample {i + 1}")
        for side in ("pre_", "post_"):
            t = row[side + "continuous_ns"]
            lo = row[side + "cnt_start"] - t
            hi = row[side + "cnt_end"] - t
            if row[side + "hz"] != 1_000_000_000 or lo > hi or lo > 100 or hi < -100:
                sys.exit(f"Unexpected hardware clock at sample {i + 1} ({side})")
            offsets.append((lo + hi) / 2)

    if len(wakes) != 1:
        sys.exit(f"Expected one sleep interval over 1 s, found {len(wakes)}")
    split = wakes[0]
    before, after = median(offsets[:2 * split]), median(offsets[2 * split:])
    print(f"{split} samples before wake, {len(rows) - split} after")
    print(f"System sleep: {(sleep_ns(rows[-1]) - sleep_ns(rows[0])) / 1e9:.6f} s")
    print(f"Median hardware midpoint minus continuous time: {before} ns -> {after} ns")
    if abs(after - before) > 100:
        sys.exit("Median offset changed by more than one QPC tick")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
