# stvc-emu

A firmware VM using the public armv7 API. Run unchanged code. Keep device
contracts, image preparation and event timing here. No circuit simulation,
guest routine substitution, firmware patches or host synthesis. Preserve
observed quirks and report unsupported accesses. Audio and MIDI callbacks
must be bounded, lock-free and allocation-free.

Keep manufacturer files, disassembly, traces, generated images and private
analysis under ignored build/local. Publish no manufacturer code or data.
Use C++23, LLVM 19, CMake, Ninja, GPL-3.0-only and SPDX. Check functional
outputs, throughput and live deadlines separately. No GitHub workflows.

Use German with the user, English in the repository and on GitHub. Work on
one issue and one hostname/issueid_slug branch at a time per host and agent.
Review, verify, push only the named work branch, link the issue and merge
through a pull request respecting branch protection. Synchronize main and
remove merged branches, update the issue and close on acceptance.
