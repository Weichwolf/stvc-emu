#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Time complete local SMF + mono WAV to stereo WAV renders. Keep only hashes."""

import argparse
import array
import csv
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path

RATE = 44100


# Interleaved PCM bytes, excluding RIFF headers. These DIN renders cover
# 49 held keys and one second of release with the deterministic input.
def read_reference():
    path = Path(__file__).resolve().parent.parent / "test" / "offline.tsv"
    with path.open(encoding="ascii", newline="") as source:
        rows = list(csv.DictReader(source, delimiter="\t"))
    if [int(row["slot"]) for row in rows] != list(range(51)):
        raise ValueError("incomplete offline reference")
    return rows


REFERENCE = read_reference()


def vlq(value):
    parts = [value & 127]
    value >>= 7
    while value:
        parts.append((value & 127) | 128)
        value >>= 7
    return bytes(reversed(parts))


def held_keys(path, slot, seconds, count):
    # A single simultaneous cluster, then release with one second of decay.
    notes = range(36, 36 + count)
    track = bytearray([0, 0xC0, slot])
    for note in notes:
        track.extend([0, 0x90, note, 99])
    for note in notes:
        track.extend(vlq(960 * (seconds - 1) if note == 36 else 0))
        track.extend([0x80, note, 64])
    track.extend(vlq(960) + b"\xff\x2f\x00")
    header = struct.pack(">4sIHHH4sI", b"MThd", 6, 0, 1, 480, b"MTrk", len(track))
    path.write_bytes(header + track)


def microphone(path, seconds):
    # One second of repeatable broadband test input, repeated without storing
    # a second copy of the whole file in RAM.
    samples = array.array("h")
    value = 1
    for _ in range(RATE):
        value = (1664525 * value + 1013904223) & 0xFFFFFFFF
        samples.append(((value >> 16) - 32768) // 3)
    if sys.byteorder == "big":
        samples.byteswap()
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        for _ in range(seconds):
            output.writeframesraw(samples.tobytes())


def render(args, root, slot):
    midi, mic, wav = root / "held.mid", root / "mic.wav", root / "capture.wav"
    held_keys(midi, slot, args.seconds, args.keys)
    command = [
        args.binary,
        "--firmware",
        args.firmware,
        "--cache",
        args.cache,
        "--midi",
        midi,
        "--input",
        mic,
        "--tail",
        "0",
        "--wav",
        wav,
    ]
    if args.usb:
        command.append("--usb")
    start = time.monotonic()
    result = subprocess.run(command, check=False, capture_output=True, text=True)
    elapsed = time.monotonic() - start
    if result.returncode:
        raise RuntimeError(result.stderr + result.stdout)
    fields = dict(re.findall(r"(\w+)=([+\-0-9.eE]+)", result.stdout))
    checksum = hashlib.sha256()
    frames = args.seconds * RATE
    if (
        int(fields["rx"]) != 2 + 6 * args.keys
        or int(fields["overruns"])
        or not int(fields["peak"])
        or int(fields["frames"]) != frames
    ):
        raise RuntimeError(f"slot {slot} has incomplete, lost or silent output")
    with wave.open(str(wav), "rb") as output:
        if (
            output.getnframes() != frames
            or output.getsampwidth() != 4
            or output.getnchannels() != 2
            or output.getframerate() != RATE
        ):
            raise RuntimeError("wrong WAV format or duration")
        size = 0
        while data := output.readframes(RATE):
            checksum.update(data)
            size += len(data)
        if size != 8 * frames:
            raise RuntimeError("truncated PCM")
    wav.unlink()
    if not args.usb and args.keys == 49 and args.seconds == 60:
        ref = REFERENCE[slot]
        if ref["pcm_sha256"] != checksum.hexdigest():
            raise RuntimeError(f"slot {slot} PCM changed: {checksum.hexdigest()}")
        if ref["instructions"] != fields["instructions"]:
            raise RuntimeError(f"slot {slot} guest instruction count changed")
    speed = float(fields["realtime"])
    print(
        f"{slot},{frames},{fields['instructions']},{fields['seconds']},"
        f"{speed:.3f},{args.seconds / elapsed:.3f},{fields['peak']},"
        f"{fields['overruns']},{checksum.hexdigest()}",
        flush=True,
    )
    return speed, args.seconds / elapsed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--binary", type=Path, default=Path("build/release/stvc-headless")
    )
    parser.add_argument(
        "--firmware", type=Path, default=Path("build/local/stvc130.mid")
    )
    parser.add_argument("--cache", type=Path, default=Path("build/local/native"))
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--keys", type=int, default=49)
    parser.add_argument("--slots", type=int, nargs="+", default=[0, 13, 42, 50])
    parser.add_argument("--minimum", type=float, default=4.0)
    parser.add_argument(
        "--minimum-process",
        type=float,
        default=0.0,
        help="Also require this speed including warm start and shutdown",
    )
    parser.add_argument(
        "--usb", action="store_true", help="Drive the guest USB endpoints"
    )
    args = parser.parse_args()
    if (
        not 1 <= args.keys <= 49
        or not 2 <= args.seconds <= 600
        or any(not 0 <= v < 51 for v in args.slots)
    ):
        parser.error(
            "use 1..49 keys, 2..600 seconds and zero-based factory slots 0..50"
        )
    local = Path("build/local")
    local.mkdir(exist_ok=True, parents=True)
    subprocess.run(
        [args.binary, "--firmware", args.firmware, "--cache", args.cache, "--prepare"],
        check=True,
    )
    print(
        "slot,frames,instructions,render_seconds,render_x,process_x,peak,overruns,pcm_sha256"
    )
    with tempfile.TemporaryDirectory(dir=local) as temp:
        root = Path(temp)
        microphone(root / "mic.wav", args.seconds)
        speeds = [render(args, root, slot) for slot in args.slots]
    rendering, process = map(min, zip(*speeds))
    if rendering < args.minimum or process < args.minimum_process:
        raise SystemExit(
            f"minimum render {rendering:.3f}x, process {process:.3f}x, "
            f"targets {args.minimum}x and {args.minimum_process}x"
        )


if __name__ == "__main__":
    main()
