#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare every unmuted guest frame in a muted device test with a fresh offline render."""

import argparse
import contextlib
import os
import signal
import subprocess
import tempfile
import time
import uuid
from pathlib import Path


@contextlib.contextmanager
def dummy_jack(root, period):
    """Use a private server name and stop only the process we started."""
    name = f"stvc-{uuid.uuid4().hex[:12]}"
    env = dict(os.environ, JACK_DEFAULT_SERVER=name)
    with (root / "jack.log").open("w+") as log:
        server = subprocess.Popen(
            ["jackd", "-n", name, "-d", "dummy", "-r", "44100", "-p", str(period)],
            stdout=log,
            stderr=subprocess.STDOUT,
            env=env,
        )
        try:
            try:
                server.wait(timeout=1)
            except subprocess.TimeoutExpired:
                pass
            else:
                log.seek(0)
                raise RuntimeError(log.read())
            yield name, env
        finally:
            if server.poll() is None:
                server.send_signal(signal.SIGINT)
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.terminate()
                    server.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--binary", type=Path, default=Path("build/release/stvc-headless")
    )
    parser.add_argument(
        "--firmware", type=Path, default=Path("build/local/stvc130.mid")
    )
    parser.add_argument("--cache", type=Path, default=Path("build/local/native"))
    parser.add_argument(
        "--backend", required=True, choices=["coreaudio", "jack", "dummy"]
    )
    parser.add_argument("--period", type=int, default=64, help="Dummy JACK period")
    parser.add_argument(
        "--server", help="Optional server name for an existing JACK server"
    )
    parser.add_argument("--buffer", type=int, default=512)
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--program", type=int, default=42)
    parser.add_argument("--keys", type=int, default=49)
    parser.add_argument("--display", action="store_true")
    parser.add_argument("--usb", action="store_true")
    args = parser.parse_args()
    if not 1 <= args.seconds <= 3600 or not 16 <= args.period <= 8192:
        parser.error("use 1..3600 seconds and 16..8192 frames")
    if args.server and args.backend != "jack":
        parser.error("--server is only for an existing JACK server")
    local = Path("build/local")
    local.mkdir(exist_ok=True, parents=True)
    common = [
        args.binary,
        "--firmware",
        args.firmware,
        "--cache",
        args.cache,
        "--program",
        str(args.program),
        "--keys",
        str(args.keys),
    ]
    if args.usb:
        common.append("--usb")
    with (
        tempfile.TemporaryDirectory(dir=local) as temp,
        contextlib.ExitStack() as stack,
    ):
        root = Path(temp)
        reference = root / "reference.wav"
        subprocess.run(
            [*common, "--benchmark", str(args.seconds), "--wav", reference], check=True
        )
        backend, server, env = args.backend, args.server, None
        if backend == "dummy":
            server, env = stack.enter_context(dummy_jack(root, args.period))
            backend = "jack"
        command = [
            *common,
            "--backend",
            backend,
            "--live-test",
            str(args.seconds),
            "--compare",
            reference,
            "--buffer",
            str(args.buffer),
        ]
        if server:
            command.extend(["--server", server])
        if args.display:
            command.append("--display")
        start = time.monotonic()
        result = subprocess.run(
            command,
            check=False,
            stdout=subprocess.PIPE,
            text=True,
            env=env,
            timeout=2 * args.seconds + 60,
        )
        print(result.stdout, end="")
        print(f"live_process_seconds={time.monotonic() - start:.3f}", flush=True)
        if result.returncode:
            raise SystemExit(f"live player failed with status {result.returncode}")
        expected = (
            f"compared={args.seconds * 44100} different_frames=0 comparison_drops=0"
        )
        if expected not in result.stdout.splitlines():
            raise RuntimeError("incomplete comparison")


if __name__ == "__main__":
    main()
