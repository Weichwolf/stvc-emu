# Instrument architecture

The STVC OS 1.30 update contains an application and a resident loader
for one STM32F446. Both execute little-endian Thumb code with the DSP
extension and single-precision floating point. The same MCU computes the
strings, solo voice, vocoder, Freeze and effects. No second audio processor
image was identified. The family name `armv7` refers here to ARMv7E-M,
Cortex-M4F with FPv4-SP-D16.

[Arm's architecture manual](https://documentation-service.arm.com/static/606dc36485368c4c2b1bf62f?lang=en)
describes the core. [ST's STM32F446 documentation](https://www.st.com/en/microcontrollers-microprocessors/stm32f446/documentation.html)
includes the register map. The bindings below cover this firmware's use
of those interfaces. Electrical behavior, analog filtering, external noise
and exact silicon timing are outside the model.

## From the update to running code

[Preparation](../cmake/prepare.cmake) and the [firmware reader](../src/instrument/firmware.cpp)
use the following independent checks. All images and native objects stay local.

| Input | Bytes | SHA-256 |
| --- | ---: | --- |
| Original ZIP, optional | 125,232 | `bfc53aa4cf9eae704b49c660154c8a32a7fa53aeceb6fcf4bd16f8f6a59e543e` |
| `stvc130.mid` | 187,365 | `786b82c9330d4a62d7f1a4d3d2c16c559c884ba9e80c88d57843bc3414fc2533` |
| Decoded image | 144,304 | `c2426ebd2bdcaad33eda0bbad025843b405af209a79f3eec628a9f5f5e30abc7` |
| Installed loader | 20,476 | `f7bf3d1413113d0913be15cff4061989378677d2cec0fdeed01b9e3d4935b687` |

The whole-file check includes timing and every auxiliary event. The reader
then verifies the 1,128 update pages, including the final command, sequence
numbers, flash addresses, seven-bit sums and 32-bit little-endian word sums.
Each group carries seven high septets and the seven low bits in one mask.
A page yields 128 image bytes, a checksum and a trailer. The last page has
80 zero padding bytes. Offset 123,700 within the decoded image holds the
installed loader. Keep this copy in application flash as well.

| Guest range, inclusive | Binding |
| --- | --- |
| `08000000–08007fff` | Resident loader, reset vector and erased tail |
| `08008000–0800ffff` | Two 16 KiB settings and sound sectors |
| `08010000–0803ffff` | Application, resources and embedded loader, erased tail |
| `08060000–0807ffff` | 128 KiB of Freeze storage |
| `1fff7a10–1fff7a1b` | Device identifier, reads as zero in this VM |
| `20000000–2001ffff` | 128 KiB SRAM shared by core and DMA devices |

[The executable intervals](../src/instrument/code.inc) have exclusive
ends. The 75 installed loader ranges and 309 application ranges total
105,734 bytes. Literal pools, branch tables and data stay outside the
decoder. The ranges follow Thumb and data mapping boundaries confirmed
against the pinned update. An independent Capstone 5.0.7 walk counted
37,416 instructions and checked direct branch destinations. This is a
static inventory. Execution tests cover only the paths they reach.

The VM calls [armv7::Core](https://github.com/Weichwolf/armv7/blob/520f1c4dbd9c5ab2f26315fbca061ef295962ed6/doc/api.md)
through its public headers. It declares one code variant with two reset
entries and fixed regions for text, tables and RAM. Exact memory mode checks
the region bounds. The board handles synchronous device transactions.
Unsupported addresses stop the owner with the faulting PC and address.
Within implemented peripheral banks, unmodeled fields can retain their
last value. Successful startup alone cannot verify those fields.

[The host compiler](../src/host/compiler.cpp) accepts LLVM bitcode via
`NativeBuilder`. It copies each unit, limits the number of outstanding
workers, runs LLVM 19 at O3, emits relocatable objects, and binds all
requested exports with ORC. The unit names include the core and image
identities. A directory key covers host triple, CPU features, LLVM version
and pipeline revision. A SHA-256 over each object and its name detects
damage. Replacement uses a temporary file and rename. The checksum does
not establish who wrote an object. Use a private cache.

## Reset and time

[The scheduler](../src/instrument/instrument.cpp) resets at `08000000`,
runs the original loader and requires an application vector base of
`08010000` and two configured audio streams. It executes the muted startup
until the codec control write, then starts the public timeline. USB mode
also runs enumeration first. Neither a saved boot state nor an alternate
synthesis path is used.

The guest's PLL calculation gives 11,289,600 ÷ 9 × 287 ÷ 2 =
180,006,400 Hz. This is the nominal clock used to convert absolute audio
frame deadlines to the core's base cycles. Register wait states, bus
contention and analog oscillators are unmodeled. The processor finishes
the instruction that crosses a deadline. It can yield on a device
transition. The VM advances clocks from the absolute epoch, independent
of host scheduling and file I/O.

- [SAI and DMA](../src/instrument/bus.cpp) exchange two signed 32-bit
  words per frame at 44,100 Hz. Stream 3 receives into `20001514`,
  stream 4 transmits from `20001d90`. The programmed pointers select
  the buffers at runtime. Their circular counters start at 512 words.
  Each half holds 128 stereo frames. The VM advances four frames per
  scheduling slice, keeping the firmware's own polling loops. A normal
  strings call produces 16 frames. The vocoder works in 128-frame blocks.
- The board exposes RCC ready bits, DWT cycle count, GPIO, DMA, interrupt
  enables, priorities, vector relocation and the codec's I²C registers.
  The scheduler presents eligible interrupts at grant boundaries. The
  core manages exception frames, priority masks and return. Flash
  programming, erase and display transfers complete synchronously.
- TIM1 and DMA2 stream 5 raise IRQ 68. Fourteen samples per scan at the
  programmed timer period give 18,004 nominal cycles. Each byte pair
  carries two active-low contacts for eight positions. The virtual
  keyboard closes contacts one scan apart. Simultaneous first closure
  can be missed by the guest's initially zero contact history. Subsequent
  closure works after release. No scanner history is edited by the VM.
- The [panel](../src/live/panel.cpp) drives GPIO and 15 ADC halfwords.
  All front ends start with the momentary octave switch in neutral.
  The original selector history starts at zero. Its first downward move
  can be ignored until the switch returns to neutral. The display never
  writes a setting on open. SPI4 DMA supplies a 128 × 64 monochrome
  frame in eight-byte vertical columns with the top pixel in bit zero.
  SPI3 carries the lamps.

## Vocoder input and program transitions

The guest receives the left WAV or JACK channel in the first DMA word
and the right channel in the second. The firmware's Line in setting
selects its inputs. Off uses the first lane for analysis. Speech advances
the input pointer one word and analyzes the second lane. Carrier analyzes
the first lane and derives a carrier from the second lane. The integration
test sends a global settings message for each case and checks the output
with the unselected lane driven first. The mapping is digital. Physical
connector assignments and codec response have not been measured.

The main loop chooses between one vocoder call and a group of eight
strings calls. It accepts MIDI while waiting for DMA inside a group.
Changing program can therefore select a new sound before the current
group finishes. The [transition test](../test/firmware.cpp) waits 4,096
frames after unmute, then submits program 42 and a Note On at the same
DIN source date. With silent input, a probe observes one strings call
with the previous program, eight with the new program and only then a
vocoder call. The output is nonzero. At frame zero the same command pair
with silent input produces silence. The VM preserves this timing effect.
The test also checks the peak and final SRAM without the probe. Whether
a physical device has the same timing at those boundaries remains open.

## MIDI paths

The [SMF reader](../src/host/midi.cpp) merges tracks in stable tick order.
It accumulates elapsed time with 128-bit integer products and rounds up
only when assigning a frame. Live and offline events use the same
[wire clock](../src/host/midi.hpp). The first byte takes the event date.
The clock carries fractional spacing across a burst. A slice presents the
bytes due within its four frames.

DIN uses UART5 and IRQ 53. Ten bits per byte at 31,250 bit/s give 14.112
frames between bytes. An unread receive byte counts as an overrun.
One observed quirk is that a DIN identity inquiry places the version
reply in the firmware's USB queue. The host does not invent a DIN reply.

In USB mode a [local host](../src/instrument/usb.cpp) resets the full-speed
bus and requests the first eight descriptor bytes. It assigns address one,
reads the complete device and configuration descriptors, selects configuration
one and checks both MIDI bulk endpoints. The guest runs its endpoint-zero
handler and IRQ 67. Its stack stores the descriptor type over the identical
byte in locked flash. A narrow window at `08026f08–08026f6f` accepts only
an unchanged store while locked. No executable bytes are writable.

The [single MIDI cable](../src/instrument/cable.cpp) groups up to 16 event
words per 64-byte bulk transfer. The host schedules OUT transactions at
least a millisecond apart. Its byte admission policy reserves three frames
per source byte to bound queues, including real-time messages. The guest
writes its own IN data into the FIFO. This models the observed control
and MIDI exchanges, without USB audio, an OS USB driver or arbitrary hosts.

## User flash

The default image contains full journal records for the first 51 slots,
read from the supplied image at `0802d670`. The firmware replays and
upgrades those records itself. Erased state remains available. Word
programming can clear bits after a valid unlock and sector erase restores
ones. The [state file](../src/host/files.cpp) contains a format tag, a
hexadecimal SHA-256 and 163,840 bytes of writable flash. Its replacement
checks the previous file for changes. Multiple concurrent writers are
unsupported.

Two original behaviors matter when checking persisted state.

- On compaction, replay skips headers starting in the last 128 bytes of
  a journal sector. If the last record of a valid edit starts exactly at
  that cutoff, the edit can survive only in part. The guest makes this
  decision. The VM does not retry or merge the records. An invalid
  terminator can instead provoke a store under LOCK. The VM reports a
  refused access in that case. Its physical effect is unknown.
- Freeze saves a five-word header, a `0x7000`-byte prefix and a separate
  copy of packed spectra. The prefix already overlaps the spectra by
  `0x6800` bytes. The integration test follows the button and encoder path
  and verifies both copies and playback after a new boot.

## Live execution

The callback clock determines production. A single [worker](../src/live/session.cpp)
owns the processor, preloads the queue and then produces whole 128-frame
blocks. It never executes in an audio callback. A callback first publishes
captured input and MIDI, then consumes output and publishes the new device
position. This orders input before the worker reuses the freed space.
The [bounded rings](../src/live/ring.hpp) use single-producer, single-consumer
ownership. A concurrent MIDI delivery drops the conflicting packet and
increments a counter instead of waiting. Outgoing messages support
running status and SysEx up to 1,024 bytes. SDL and file comparisons run
on the main thread.

On macOS the worker requests a preemptible time constraint. On Linux it
requests the minimum round-robin real-time priority. Playback reports
whether the request succeeded. Audio callbacks use preallocated memory,
perform bounded copies and conversions, and output silence on a shortage
while recording the missing frames. In a muted test the comparison tap
precedes conversion and silencing. The separate JACK test checks the
converted samples at another client. Neither test measures a DAC.
