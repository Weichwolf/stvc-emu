# stvc-emu

Play the original Waldorf STVC OS 1.30 on a host computer. Supply your own
update file. The firmware boots through its loader, reads the keyboard and
panel, handles MIDI, drives its display and produces stereo audio at 44.1 kHz.
The same virtual instrument renders a MIDI file to a 32-bit WAV and plays live.

The independent [armv7](https://github.com/Weichwolf/armv7) core prepares the
Cortex-M4F code ahead of time with LLVM 19. The VM supplies the MCU interfaces,
including audio DMA, the vocoder input, a USB-MIDI host, DIN MIDI and user flash.
No manufacturer firmware, presets, samples or compiled guest code are included.

[Quickstart](doc/quickstart.md) · [Architecture](doc/architecture.md) ·
[Measurements](doc/qualification.md) · [Test matrix](ACCEPTANCE.tsv) ·
[Scope](OBJECTIVE.md) · [License](LICENSE) · [Dependencies](THIRD_PARTY.txt)

## Start on Apple Silicon

Install CMake, Ninja, LLVM 19, pkg-config, SDL3 and SDL3_ttf.
Place `stvc130.mid` or `STVC_OS_V1.30.zip` in `build/local/`.
Run these commands at the project root.

~~~sh
export PATH="/opt/homebrew/opt/llvm@19/bin:$PATH"
cmake --preset release -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build --preset release
cmake --build --preset release --target stvc-prepare
build/release/stvc-headless --usb --display
~~~

Start with a low monitoring level. Use the on-screen keyboard or send MIDI
to **STVC VM In**. Press Escape to close the panel. For a live vocoder input,
use [JACK](doc/quickstart.md#jack) at 44.1 kHz. For a file render, use
`build/release/stvc-headless --midi input.mid --wav output.wav`.

In a sweep of 51 programs on an Apple A18 Pro, the slowest 60-second
render reached 5.166× real time, or 4.470× including cached startup.
See the [measurements](doc/qualification.md) for the signals, live checks,
effect of other workloads and remaining limits.
