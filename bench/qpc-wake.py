#!/usr/bin/python3
"""Run from a directory containing clock.dylib, probe.exe and a prepared prefix."""
import csv
import ctypes
import datetime
import os
from pathlib import Path
import select
import subprocess
import sys
import time

root = Path.cwd()
out = root / datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
out.mkdir()
clock = ctypes.CDLL(str(root / "clock.dylib"))
clock.snapshot.restype = None
fields = ["hz", "abs_start_ns", "cnt_start", "continuous_ns", "cnt_end", "abs_end_ns"]


def snapshot():
    data = (ctypes.c_uint64 * 6)()
    clock.snapshot(data)
    return list(data)


def line(proc):
    if not select.select([proc.stdout], [], [], 90)[0]:
        raise RuntimeError("Wine response timeout")
    data = proc.stdout.readline()
    if not data:
        raise RuntimeError("Wine stopped. See " + str(out / "wine.log"))
    return data.decode().split()


def measure(proc):
    msg, pid = line(proc)
    if msg != "ready":
        raise RuntimeError("Unexpected Wine output")
    print("Windows PID", pid, flush=True)
    with (out / "samples.csv").open("w", buffering=1) as stream:
        writer = csv.writer(stream)
        writer.writerow(["seq", "nt_qpc", "win_qpc", "qpc_hz", "backwards"] +
                        [side + k for side in ("pre_", "post_") for k in fields])
        start = None
        last = 0
        count = 0
        try:
            while True:
                a = snapshot()
                proc.stdin.write(b"\n")
                row = list(map(int, line(proc)))
                b = snapshot()
                writer.writerow(row + a + b)
                count += 1
                if row[0] != count or len(row) != 5:
                    raise RuntimeError("Unexpected sample")
                if start is None:
                    if b"Using ARM64EC hardware performance counter" not in (out / "wine.log").read_bytes():
                        raise RuntimeError("Fast QPC not confirmed. See " + str(out / "wine.log"))
                    start = b
                    print("Ready. Close the lid after a minute. Wait a minute after wake, then press Ctrl+C.", flush=True)
                elapsed = (b[3] - start[3]) / 1e9
                slept = elapsed - (b[5] - start[5]) / 1e9
                if elapsed >= last or count == 1:
                    print(f"{elapsed:.0f} s | sleep {slept:.2f} s | QPC reversals {row[4]}", flush=True)
                    last = elapsed + 10
                time.sleep(0.1)
        except KeyboardInterrupt:
            print(f"\nSamples: {count}. Log: {out / 'samples.csv'}")
            if start is not None:
                print(f"Total sleep {slept:.2f} s. QPC reversals: {row[4]}.")
                if slept < 1:
                    print("No system sleep detected.")


print("Starting Mach9. Output directory:", out, flush=True)
env = dict(os.environ, WINEPREFIX=str(root / "prefix"), WINEDEBUG="-all,+seh", MACH9_FAST_QPC="1")
with (out / "wine.log").open("wb") as log:
    proc = subprocess.Popen([sys.argv[1], "./probe.exe"], env=env, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=log, start_new_session=True, bufsize=0)
    try:
        measure(proc)
    finally:
        proc.stdin.close()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.terminate()
            proc.wait(timeout=5)
