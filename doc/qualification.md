# STVC OS 1.30 qualification

All measurements below use the [pinned armv7 commit](../cmake/armv7.cmake)
on an Apple A18 Pro with six CPU cores and 8 GiB of memory, macOS 27.2.1
ARM64. The release build uses Clang and LLVM 19.1.7, JACK 1.9.22, SDL
3.4.22 and SDL_ttf 3.2.2. The test scripts ran with Python 3.9.6.
The [test matrix](../ACCEPTANCE.tsv) separates host results from open
hardware comparisons. No physical STVC or analog loopback was available.

## Preparation and functional checks

Follow the [quickstart](quickstart.md) first. A build without any update
runs `device`, `host`, `transport` and, with SDL, `panel`. These check the
peripheral transactions, rejected accesses, file formats, user flash,
queue wrap, concurrent transfers, MIDI framing, deliberate loss and
keyboard and mouse controls. The panel test selects SDL's dummy driver.

~~~sh
cmake --preset release -DSTVC_FIRMWARE="$PWD/build/local/stvc130.mid"
cmake --build --preset release
ctest --preset release
~~~

The additional `firmware` test starts the original loader and application.
The codec warm-up takes 43,908 frames with DIN and 44,012 with USB
enumeration. The test compares 44,160 stereo PCM32 frames and all SRAM
after a DIN input, verifies the guest's own identity reply, and checks
the LCD, key contacts, sustain, switch history, user edits and vocoder
input. It records and saves a 32-frame spectral Freeze through the panel,
boots again and plays it back without further input. It also exercises
an edit split across the [journal cutoff](architecture.md#user-flash).
The test requires the same partial edit on reboot. It also reopens the
whole cache and checks both read-only flash images in memory and the
update on disk for changes.

The host implementation also passed the panel, device, transport, file
and firmware tests with AddressSanitizer and UndefinedBehaviorSanitizer.
A separate ThreadSanitizer build ran the transport tests. These checks
cover the compiled host sources. Cached native guest instructions are
outside the sanitizer build. The independent replay below covers their
execution in the selected audio routines.

The default preparation produces 189 native units with 15,269,316 bytes
of native code on this host. A local damage test changed one bit in a
copy of a cached object. One unit was rebuilt and 188 reused. The next
run reused all 189. No native objects or recordings are published.

## Independent checks of the audio routines

Optionally install [Unicorn Engine](https://github.com/unicorn-engine/unicorn)
2.1.4 locally. Set `UNICORN_PREFIX` to a directory containing
`include/unicorn/unicorn.h` and `lib/libunicorn` with the platform suffix.
Only the replay test links this library. The default CTest selection
covers slots 0, 42, 43, 49 and 50. Run the full set with `--all`.

~~~sh
cmake --preset release -DSTVC_FIRMWARE="$PWD/build/local/stvc130.mid" \
  -DSTVC_UNICORN_ROOT="$UNICORN_PREFIX"
cmake --build --preset release
ctest --preset release -R replay
build/release/stvc-replay-test build/local/stvc130.mid build/local/native --all
~~~

[The replay test](../test/replay.cpp) applies nine keys and a repeatable
noise input. After 32 blocks it snapshots the entry state of 12 calls per
program to the strings or vocoder renderer. Unicorn executes the same
Thumb code in Cortex-M4 mode up to the saved return address. Each return
must match the VM in all 16 general registers, all 32 single-precision
registers, xPSR, FPSCR, the low three CONTROL bits and every output byte.
The SRAM comparison excludes the asynchronous scan word at offset
`13f8`, the 2 KiB receive ring at `1514` and the top 2 KiB of stack
scratch. The output comparison has no exclusions.

Across 51 slots, the two engines matched 612 calls and 175,104 PCM bytes.
All 612 calls produced nonzero data. A second run per slot without
single-stepping matched all 80 output blocks and the entire final SRAM.
Unicorn uses VM entry snapshots. This checks execution within each
routine independently. It does not establish an independent reference
for scheduling, boot state, factory content or external electronics.

## Offline throughput

~~~sh
python3 tools/offline_bench.py --slots $(seq 0 50) --minimum-process 4
~~~

[This script](../tools/offline_bench.py) prepares the cache once, then
launches one fresh process per slot. Each SMF selects a zero-based slot
and holds MIDI keys 36 through 84 at velocity 99 for 59 seconds, followed
by a one-second release. The guest receives 296 serialized DIN bytes.
The mono PCM16 input repeats one second of deterministic noise. These are
technical stress signals. They can reach full scale.

The script verifies 2,646,000 stereo frames per file, 44.1 kHz PCM32
format, nonzero peak, exact length, no lost MIDI, the guest
instruction count and the SHA-256 of the interleaved PCM for each slot.
[The reference table](../test/offline.tsv) records VM regression values.
The script fails on a changed digest or instruction count, an incomplete
render or a speed below the specified threshold.

`render_x` includes reading the SMF and the audio input, rendering and
finishing the WAV. `process_x` also includes program launch, verification,
cached object loading, firmware boot and shutdown. Both divide the 60 s
output duration by wall time. Neither includes the first native build,
test file generation or reading the result back to compute its digest.

One sweep covered 134,946,000 stereo frames and 272,754,586,070 guest
instructions. Every slot matched its reference with zero overruns. The
sweep overlapped parts of both live tests. No other rendering or
compilation job from this project ran during that sweep.

| Speed relative to playback | Minimum (slot 3) | Median | Maximum (slot 50) |
| --- | ---: | ---: | ---: |
| Render including file I/O | 5.166× | 6.067× | 10.312× |
| Complete warm process | 4.470× | 5.160× | 8.662× |

The fourfold target applies to the stated rendering workload. Short
clips spend a larger fraction of wall time in startup. In a separate
contention test alongside compilers and other verification runs, all
51 outputs and guest totals still matched. The minimum render speed was
4.314×. Counting startup, eight processes fell below 4×, with a minimum
of 3.689×. The VM runs offline at normal host priority.

## Live playback

The following commands run the panel on a software display. The first
uses the default macOS audio output with silence at the device. The second
starts its own named dummy JACK server. No microphone or external MIDI
controller is needed. Allow about 212 MB of temporary space per ten-minute
reference and leave the computer awake.

~~~sh
export SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software
python3 tools/live_check.py --backend coreaudio --display --seconds 600 --program 42 --usb
python3 tools/live_check.py --backend dummy --display --seconds 600 --period 64 --buffer 512 --program 0
~~~

[Each test](../tools/live_check.py) creates a fresh offline reference,
boots again, holds 49 keys and supplies deterministic 32-bit noise.
The device callback taps stereo PCM32 before muting. The main thread
compares every requested frame with the file while playback continues.
The device can request an extra partial period at the end. The comparison
stops at exactly 26,460,000 frames. A negative control inverted one bit
of the right reference channel at zero-based frame 20,761. A one-second
run failed with exactly one difference at that frame.

A 64-frame JACK period with a 512-frame queue gave 413,439 callbacks.
The lowest observed queue after one callback was 384 frames. The longest
128-frame production block took 1.549 ms, below the 2.902 ms block period.
There were no missing frames, underruns, device overruns, dropped input,
lost MIDI, disconnections, comparison drops or PCM differences. The
reported minimum queue is measured in guest frames after subtracting
the callback request from the available output.

A separate ten-minute CoreAudio run used the default 48 kHz device at
512 hardware frames per period. The audio unit requested up to 471 guest
frames per callback. Its queue target was 1,024 guest frames. Across
56,250 callbacks the minimum remaining queue was 428 frames. The longest
client callback took 0.0197 ms in a 10.667 ms device period. The longest
128-frame producer block took 2.260 ms. All 26,460,000 stereo frames
matched. Every loss, device overload and disconnect counter stayed at
zero. The hardware sample rate and buffer size were left unchanged.

During an earlier run overlapping the JACK test and offline jobs,
CoreAudio reported one overload. Its system log recorded a skipped
device cycle. All requested PCM matched and the queue retained at least
428 frames. The test still failed. The VM counts device notifications
separately from missing PCM and reports the longest CoreAudio callback
and the frame count at the first notification. A full queue does not
guarantee that the host scheduled the device in time.

### Concurrent playback and rendering

For a repeat with a clean release build, start both commands above in
separate terminals. Wait for both to report `Muted live test`, then run
the 51-slot offline benchmark with `--minimum-process 4` in a third
terminal. All 51 processes finished within the overlap of the two live
tests. The full sweep took 497 seconds. All PCM and guest instruction
checks passed. The minimum render speed was 5.612× and the median was
7.654×. Counting warm startup and shutdown, the minimum was 4.718×
and the median was 6.564×. The slowest slot was 17 in this run.

Each live session compared 26,460,000 stereo frames. Neither session
reported any differences, missing data, device overloads or disconnects.
The longest CoreAudio client callback was 0.0449 ms.

| Device | Callbacks | Minimum queued frames | Longest 128-frame production |
| --- | ---: | ---: | ---: |
| CoreAudio at 48 kHz | 56,250 | 428 | 2.061 ms |
| JACK at 44.1 kHz | 413,440 | 384 | 1.057 ms |

### Real audio and MIDI between clients

~~~sh
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software \
  python3 tools/jack_check.py --period 64 --display --seconds 120
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software \
  python3 tools/jack_check.py --period 64 --display --seconds 120 --stress
SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software \
  python3 tools/jack_check.py --period 64 --display --seconds 120 --sweep
build/release/stvc-coremidi-check
~~~

[The JACK test](../tools/jack_check.py) connects two additional clients
to the unmuted VM on an isolated server. One sends a USB identity inquiry,
a program change, a held key, modulation at 221-frame intervals and
floating-point noise. The other captures both outputs after conversion
to JACK samples and checks the guest's OS 1.30 reply. The script recreates
the input as an SMF and float WAV, accounting for the measured start time
and configured queue. It converts the offline result to binary32 and
compares both channels bit for bit. No latency search or level adjustment
is applied. The two-minute run matched all 5,292,000 stereo frames with
70,655 MIDI bytes in, 18 out, one identity reply and no reported loss.

The second run held 49 keys and sent modulation every 32 frames, about
1,378 messages per second. The source sent 488,159 bytes. The guest
received all of them and sent 18 bytes back. A separate JACK client
confirmed the identity reply and matched all 5,292,000 stereo frames.
The 512-frame queue retained at least 320 frames. The longest production
block took 2.250 ms. There were no reported underruns, device overloads
or drops. The first nonzero output sample arrived 704 frames (15.96 ms)
after the test input began in this run. The carrier keys had already
been held for 750 ms. This measures the digital vocoder path including
buffering and analysis. Its block alignment can vary between runs.

The third test switches programs under the same continuous modulation
load. It starts on slot 42. Every 32,768 frames it steps by 13 modulo 51
with all keys held, releases the 49 keys 4,096 frames later and plays
them again after another 2,048 frames. The JACK source schedules the
bursts by modulation event number. The offline check constructs the
corresponding messages on an absolute frame timeline and checks that
it covers every slot. In 120 seconds the source sent 159 program
changes, 158 key retriggers of 49 notes each and 162,619 modulation
messages. All 534,927 input MIDI bytes reached the guest. It returned
18 bytes including the identity response. The minimum remaining queue
was 384 frames, and the longest production block took 0.877 ms.
All 5,292,000 stereo frames matched without any loss or device errors.

The macOS-only CoreMIDI check uses private endpoints to exchange channel
messages, clock and SysEx up to 1,024 bytes in both directions.

These tests cover the specified host, loads and audio periods. They do
not guarantee uninterrupted playback under arbitrary contention or on
another machine. The queue target is one part of the latency. Device
buffering, sample rate conversion, guest block boundaries and a sound's
own attack also affect audible onset.
