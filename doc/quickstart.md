# Play and render

Run all examples from the repository root. Use a trusted, private checkout.
All commands default to paths relative to the current directory.

## Build

Use a C++23 compiler, CMake 3.25 or newer, Ninja and the LLVM 19 development
package with its shared library. The release preset looks for Clang 19.
The measurement scripts use Python 3.9 or later and its standard library.
On macOS the build uses the system audio and MIDI frameworks. Install JACK
for bidirectional live audio. Install SDL3, SDL3_ttf and a local TrueType
font for the optional front panel. CMake finds the optional libraries with
pkg-config. See [the test report](qualification.md) for the versions exercised.

~~~sh
export PATH="/opt/homebrew/opt/llvm@19/bin:$PATH"
cmake --preset release -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build --preset release
ctest --preset release
~~~

On Debian with LLVM 19 use `/usr/lib/llvm-19/bin` in the first line.
Linux builds require JACK for live playback. The tested host is macOS ARM64.
To omit optional features, configure with `-DSTVC_DISPLAY=OFF` and/or
`-DSTVC_JACK=OFF`. A build with neither backend still renders offline.

The default build fetches a [pinned core archive](../cmake/armv7.cmake)
and verifies its SHA-256. For a disconnected build use
`-DSTVC_ARMV7_ROOT=/absolute/path/to/armv7` at that revision, or
`-DSTVC_SYSTEM_ARMV7=ON -DCMAKE_PREFIX_PATH=/path/to/installed/prefix`.
Only the installed public headers and `armv7::core` target are required
when using a package.

## Prepare the instrument

Obtain [OS 1.30 from Waldorf](https://downloads.waldorfmusic.com/cloud/index.php/s/RaWkE4ZgZApD8RP/download)
and follow the manufacturer's terms. The build never downloads firmware.
Create `build/local` and put either `STVC_OS_V1.30.zip` or the extracted
`stvc130.mid` there. Keep any existing user data separate from the update.

~~~sh
mkdir -p build/local
# Place your update here before continuing.
cmake --build --preset release --target stvc-prepare
build/release/stvc-headless --help
~~~

Preparation selects only the MIDI member from the verified archive, checks
the exact update and builds native objects locally. Existing MIDI takes
precedence. A different file at that path fails verification and stays intact.
Allow a few minutes for the first compilation. Future launches reuse the
objects. For a separate file or fewer compiler threads use, for example,

~~~sh
build/release/stvc-headless --firmware /path/to/stvc130.mid --prepare --threads 2
~~~

Repeat `--firmware PATH` at launch if you use a nondefault location. Use
`--cache DIR` to relocate the native object cache. Only reuse objects you
built yourself in a trusted directory. Anyone able to replace the files
could supply native code. Remove the cache to rebuild from your local MIDI.
Keep the update, cache, state and any captures private.

## Live playback

~~~sh
build/release/stvc-headless --usb --display --state build/local/user.flash
~~~

On macOS this opens the default output device. Start at a low listening
level. Connect a MIDI sender to **STVC VM In** and a receiver to **STVC VM Out**.
Alternatively run `build/release/stvc-headless --list-midi` and select a
source with `--midi-source ID` and/or a destination with
`--midi-destination ID`. Each selection replaces the corresponding virtual
port. Avoid routing output back to input. Native CoreAudio is output-only.
It accepts a different device rate through the default output unit.

The guest normally sees DIN MIDI at 31,250 bit/s. Add `--usb` for its
full-speed USB-MIDI endpoints, including the firmware's identity response.
This choice is independent of JACK or CoreMIDI. It creates no USB device
on the operating system. The VM uses one guest MIDI interface at a time.

Press Escape or close the window to end the session. With or without a
window, Ctrl+C requests a clean stop. Read the final counters. An underrun,
device overload, missing MIDI or capture data, disconnection or failed test
sets a nonzero exit status. Increase `--buffer` if the producer falls behind.
The default is 512 guest frames. The queue is at least two device periods,
rounded up to a multiple of 128. A larger queue adds latency.

### JACK

Start your JACK server at 44,100 Hz. Run the following command with
`--server NAME` as needed for a named server.

~~~sh
build/release/stvc-headless --backend jack --usb --display --state build/local/user.flash
~~~

Connect ports explicitly. The VM neither starts a server nor connects to
physical inputs. For a single microphone on the initial settings connect
it to `input_l`. Avoid acoustic feedback.

| Port on `stvc-emu` | Connection |
| --- | --- |
| `midi_in` | MIDI keyboard or sequencer output |
| `midi_out` | MIDI monitor or recorder input |
| `input_l`, `input_r` | Audio source for the guest |
| `audio_l`, `audio_r` | Stereo recorder or playback inputs |

### Front panel

The panel reads the firmware LCD and lamps. Its sliders represent physical
positions. A change of program can leave a stored parameter at a different
value. The original startup logic ignores some controls for 255 panel polls,
about 0.74 seconds after unmute. Wait for this interval before editing.
Set `STVC_FONT` to a local TrueType font path if no default font is found.

| Operation | Control |
| --- | --- |
| Play a note | Click or drag on the keyboard, or use the physical key positions `A W S E D F T G Y H U J K O L P ;` |
| Change typing range | Z and X |
| Sustain | Hold Space or the pedal |
| Ensemble, Vocoder, Freeze, Tweak | 1 through 4 |
| Banks A, B, C | 5 through 7 |
| Globals | Hold 4 (Tweak), tap and release 5 (bank A), then release 4 |
| No / minus, Yes / plus | Left and right arrows |
| Encoder | Scroll wheel or the two turn buttons |
| Selectors and analog inputs | Click a selector or drag a slider. Pitch and pressure return on release |

For a vocoder check, select B01 (zero-based slot 42) before playing a key.
Sending the note at the program change can produce a brief strings signal
during the transition. In Globals, use Yes and No to navigate to **Line in**
and the dial to change it. From the first row, press Yes eleven times.

| Line in | Left WAV channel or `input_l` | Right WAV channel or `input_r` |
| --- | --- | --- |
| Off (default) | Speech | Unused by speech analysis |
| Speech | Unused by speech analysis | Speech |
| Carrier | Speech | External carrier, works without pressing a key |

Hold Freeze during input, then release to capture a loop.
In the loop editor press Yes twice to reach Memory, turn one step clockwise
to Save and confirm with Yes. After a restart with the same user flash,
hold Vocoder while pressing Freeze to recall playback.

## Offline rendering

~~~sh
build/release/stvc-headless --midi input.mid --wav build/local/stereo.wav
build/release/stvc-headless --usb --midi carrier.mid --input mic.wav --tail 1.5 \
  --wav build/local/vocoder.wav --screen build/local/lcd.pbm
~~~

Use SMF format 0 or 1 with positive PPQN timing. The parser supports tempo
changes, running status and split SysEx. It limits a file to 16 MiB,
1,048,576 scheduled events and 8 MiB after expanding the wire bytes.
Input WAV files must be mono or stereo at 44.1 kHz, PCM16/24/32 or float32.
Mono feeds both channels. The VM pads a short input with silence and adds
`--tail` seconds after the longer source ends (default 2). Output is
little-endian stereo PCM32 in a RIFF WAV. The optional display snapshot
is a binary PBM. Output files require new names.

## State and tests

Without `--state` each session starts over. By default the VM seeds 51
slots from the update. `--blank` starts from erased user sectors and only
accepts a new state path. When using `--state`, the guest's settings, sounds
and Freeze sector are saved on normal shutdown. The file contains user
flash only. Back it up before experiments and use one writer at a time.
A corrupt or detectably changed state fails validation. Avoid storing
a copy in a public directory.

For the firmware integration tests, point CMake at the prepared local MIDI.

~~~sh
cmake --preset release -DSTVC_FIRMWARE="$PWD/build/local/stvc130.mid"
cmake --build --preset release
ctest --preset release
~~~

See [qualification](qualification.md) for timed renders, muted device
tests, a private JACK source and sink, and CoreMIDI loopback.
