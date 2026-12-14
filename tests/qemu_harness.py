#!/usr/bin/env python3
"""Run the kernel under QEMU/KVM and decide PASS/FAIL from serial + exit code.

The kernel terminates a selftest through QEMU's isa-debug-exit device:
writing V to port 0xf4 makes QEMU exit with status (V << 1) | 1.  Therefore
a passing selftest (V == 0) must produce QEMU status 1, and a failure
(V == 1) produces status 3.  A timeout, a triple fault or a panic is FAIL.
"""

import argparse
import pathlib
import subprocess
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--append", default="")
    ap.add_argument("--log", required=True)
    ap.add_argument("--expect", action="append", default=[])
    args = ap.parse_args()

    kernel = pathlib.Path(args.kernel).resolve()
    log = pathlib.Path(args.log).resolve()
    log.parent.mkdir(parents=True, exist_ok=True)
    if log.exists():
        log.unlink()

    cmd = [
        args.qemu,
        "-machine", "q35",
        "-enable-kvm",
        "-cpu", "host",
        "-smp", str(args.smp),
        "-m", "256M",
        "-display", "none",
        "-monitor", "none",
        "-no-reboot",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
        "-serial", f"file:{log}",
        "-kernel", str(kernel),
    ]
    if args.append:
        cmd += ["-append", args.append]

    timed_out = False
    rc = None
    stderr = ""
    try:
        proc = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=args.timeout,
            check=False,
        )
        rc = proc.returncode
        stderr = proc.stderr.decode("utf-8", errors="replace")
    except subprocess.TimeoutExpired as exc:
        timed_out = True
        if exc.stderr:
            stderr = exc.stderr.decode("utf-8", errors="replace")
    except FileNotFoundError:
        print(f"FAIL: QEMU executable not found: {args.qemu}")
        return 1

    text = log.read_text(errors="replace") if log.exists() else ""
    print(text, end="" if text.endswith("\n") else "\n")

    errors = []
    if timed_out:
        errors.append(f"timed out after {args.timeout:g}s")
    if rc != 1:
        got = "no exit status" if rc is None else str(rc)
        errors.append(f"QEMU exit status {got}, expected 1 (debug-exit PASS)")
    for marker in ("PANIC:", "TEST FAIL"):
        if marker in text:
            errors.append(f"forbidden marker {marker!r} found in serial log")
    for expected in args.expect:
        if expected not in text:
            errors.append(f"missing expected line: {expected!r}")

    if errors:
        print("\nRESULT: FAIL")
        for err in errors:
            print(f"  - {err}")
        if stderr.strip():
            print("QEMU stderr:")
            print(stderr.rstrip())
        print(f"serial log: {log}")
        return 1

    print("\nRESULT: PASS")
    print(f"serial log: {log}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
