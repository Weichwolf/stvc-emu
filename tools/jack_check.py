#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare a separate JACK client's unmuted capture against SMF + WAV playback."""

import argparse
import array
import re
import signal
import struct
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path

from live_check import dummy_jack
from offline_bench import RATE, vlq


def signal_files(root, seconds, prefix, pattern):
    """Reconstruct the independent source's events and floating point input."""
    release = (seconds - 1) * RATE
    track = bytearray()
    previous = 0

    def event(at, data):
        nonlocal previous
        track.extend(vlq(at + prefix - previous))
        track.extend(data)
        previous = at + prefix

    # At the standard initial tempo each tick is exactly one guest frame.
    event(0, [0xF0, 5, 0x7E, 0x7F, 6, 1, 0xF7])
    event(RATE // 10, [0xC0, 42])
    notes = range(36, 85) if pattern else [60]
    spacing = 32 if pattern else 221
    incoming = 8 + 6 * len(notes)
    for note in notes:
        event(RATE // 4, [0x90, note, 100])
    bursts = {}
    if pattern == "sweep":
        # Plan the bursts in absolute frames, independently of JACK periods.
        slots = {42}
        switches = range(RATE + 32768, release, 32768)
        for i, t in enumerate(switches, 1):
            slot = (42 + 13 * i) % 51
            slots.add(slot)
            bursts[t] = [[0xC0, slot]]
            if t + 6144 < release:
                bursts[t + 4096] = [[0x80, note, 64] for note in notes]
                bursts[t + 6144] = [[0x90, note, 100] for note in notes]
        if slots != set(range(51)):
            raise ValueError("incomplete program sweep")
        print(f"program_changes={1 + len(switches)} distinct_slots={len(slots)}")
    if seconds > 3:
        for i, t in enumerate(range(RATE, release, spacing)):
            for message in bursts.pop(t, ()):
                event(t, message)
                incoming += len(message)
            event(t, [0xB0, 1, i & 127])
            incoming += 3
    if bursts:
        raise ValueError("burst outside the modulation timeline")
    for note in notes:
        event(release, [0x80, note, 64])
    event(seconds * RATE, [0xFF, 0x2F, 0])
    header = struct.pack(">4sIHHH4sI", b"MThd", 6, 0, 1, RATE // 2, b"MTrk", len(track))
    (root / "input.mid").write_bytes(header + track)

    with (root / "mic.wav").open("wb") as file:
        size = 4 * (prefix + release)
        # The host rounds these samples once to JACK's binary32 format.
        file.write(
            struct.pack(
                "<4sI4s4sIHHIIHH4sI",
                b"RIFF",
                36 + size,
                b"WAVE",
                b"fmt ",
                16,
                3,
                1,
                RATE,
                4 * RATE,
                4,
                32,
                b"data",
                size,
            )
        )
        file.write(bytes(4 * (prefix + RATE)))
        state = 1
        for _ in range(seconds - 2):
            block = array.array("f")
            for _ in range(RATE):
                state = (1664525 * state + 1013904223) & 0xFFFFFFFF
                signed = state if state < 2**31 else state - 2**32
                block.append(signed / 2**33)
            file.write(block.tobytes())

    return incoming


def compare(root, common, args, origin, session):
    seconds = args.seconds
    first = int(re.search(r"jack_first_frame=(\d+)", session)[1])
    queue = int(re.search(r"queue (\d+) frames", session)[1])
    lead = (origin - first) % 2**32
    if lead > 10 * RATE or first >= 2**32:
        raise RuntimeError("no common JACK timeline")
    expected_rx = signal_files(root, seconds, lead + queue, args.pattern)
    received = int(re.search(r"rx=(\d+)", session)[1])
    if received != expected_rx:
        raise RuntimeError(f"received {received} of {expected_rx} input bytes")
    result = subprocess.run(
        [
            *common,
            "--midi",
            root / "input.mid",
            "--input",
            root / "mic.wav",
            "--tail",
            "0",
            "--wav",
            root / "offline.wav",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode:
        raise RuntimeError(result.stderr)
    with (
        wave.open(str(root / "offline.wav"), "rb") as offline,
        (root / "capture.f32").open("rb") as captured,
    ):
        offline.setpos(lead)
        for t in range(seconds):
            raw = offline.readframes(RATE)
            expected = array.array(
                "f", (x / 2**31 for (x,) in struct.iter_unpack("<i", raw))
            ).tobytes()
            actual = captured.read(RATE * 8)
            if len(raw) != RATE * 8 or len(actual) != RATE * 8:
                raise RuntimeError("truncated signal")
            if actual != expected:
                byte = next(
                    i
                    for i, pair in enumerate(zip(expected, actual))
                    if pair[0] != pair[1]
                )
                raise RuntimeError(
                    f"JACK mismatch at frame {t * RATE + byte // 8}, channel {byte // 4 % 2}"
                )
        if captured.read(1):
            raise RuntimeError("extra frames")
    print(
        f"lead={lead} queue={queue} jack_stereo_frames={RATE * seconds} differences=0"
    )


def exercise(args, root, name, env):
    directory = args.build
    log = root / "server.log"
    common = [
        directory / "stvc-headless",
        "--firmware",
        args.firmware,
        "--cache",
        args.cache,
        "--usb",
    ]
    command = [
        *common,
        "--backend",
        "jack",
        "--server",
        name,
        "--buffer",
        str(args.buffer),
    ]
    if args.display:
        command.append("--display")
    with log.open("w") as diagnostics:
        player = subprocess.Popen(
            command, stderr=diagnostics, stdout=subprocess.PIPE, text=True, env=env
        )
        try:
            deadline = time.monotonic() + 30
            while "Live MIDI input active" not in log.read_text():
                if player.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("JACK player unavailable")
                time.sleep(0.05)
            probe = subprocess.run(
                [
                    directory / "stvc-jack-check",
                    name,
                    str(args.seconds),
                    root / "capture.f32",
                    *([f"--{args.pattern}"] if args.pattern else []),
                ],
                check=True,
                text=True,
                stdout=subprocess.PIPE,
                env=env,
                timeout=args.seconds + 20,
            )
            print(probe.stdout, end="")
        finally:
            if player.poll() is None:
                player.send_signal(signal.SIGINT)
            try:
                output, _ = player.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                player.terminate()
                player.wait(timeout=5)
                raise
            print(log.read_text(), end="")
            print(output, end="")
    if player.returncode or "overruns=0" not in output:
        raise RuntimeError("JACK playback failed")
    origin = int(re.search(r"origin=(\d+)", probe.stdout)[1])
    compare(root, common, args, origin, log.read_text() + output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("build/release"))
    parser.add_argument(
        "--firmware", type=Path, default=Path("build/local/stvc130.mid")
    )
    parser.add_argument("--cache", type=Path, default=Path("build/local/native"))
    parser.add_argument("--period", type=int, default=128)
    parser.add_argument("--seconds", type=int, default=3)
    parser.add_argument("--buffer", type=int, default=512)
    parser.add_argument("--display", action="store_true")
    patterns = parser.add_mutually_exclusive_group()
    patterns.add_argument(
        "--stress",
        action="store_const",
        dest="pattern",
        const="stress",
        help="Hold 49 keys and send one modulation change every 32 frames",
    )
    patterns.add_argument(
        "--sweep",
        action="store_const",
        dest="pattern",
        const="sweep",
        help="Add all 51 programs and repeated key bursts to the stress input",
    )
    args = parser.parse_args()
    if args.pattern == "stress" and args.seconds < 4:
        parser.error("use at least four seconds with --stress")
    if args.pattern == "sweep" and args.seconds < 40:
        parser.error("use at least 40 seconds with --sweep")
    if not 16 <= args.period <= 8192 or not 3 <= args.seconds <= 120:
        parser.error("use 16..8192 frames and 3..120 seconds")
    if sys.byteorder != "little" or array.array("f").itemsize != 4:
        parser.error("requires little-endian binary32")
    local = Path("build/local")
    local.mkdir(exist_ok=True, parents=True)
    subprocess.run(
        [
            args.build / "stvc-headless",
            "--firmware",
            args.firmware,
            "--cache",
            args.cache,
            "--prepare",
        ],
        check=True,
    )
    with tempfile.TemporaryDirectory(dir=local) as temp:
        root = Path(temp)
        with dummy_jack(root, args.period) as (name, env):
            exercise(args, root, name, env)


if __name__ == "__main__":
    main()
