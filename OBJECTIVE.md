# Objective

Build a usable instrument from a locally supplied, unmodified OS 1.30
update. Execute the loader, application and audio code through the public
API of a self-contained ARMv7E-M core. Keep board behavior in this project
and instruction execution in the core. Model the device interfaces the
firmware observes. Exclude circuit simulation, host synthesis, replacements
for guest routines, hard-coded replies and firmware patches.

Use one device timeline for offline and live operation. Qualify SMF and
vocoder input to stereo WAV at least four times faster than real time on the
development host. In live tests require continuous playback, zero lost frames,
zero reported device or MIDI errors and a sample comparison against offline
execution. Record the hardware, settings, signals and scope of each result.

Support local preparation and functional testing without distributing
manufacturer assets or native guest objects. Publish source, address ranges,
format descriptions, checksums and repeatable test procedures. Distinguish
comparisons against independent implementations from regressions and
physical unit measurements. Track remaining limits in
[the test matrix](ACCEPTANCE.tsv).
