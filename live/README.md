# Stem Studio Live

A local rehearsal workstation for an Arch Linux laptop, built beside Stem Studio
Pro (it doesn't replace or change the existing app). Stems from the existing
separator play from a C++ engine that owns the audio device; a phone on the same
network controls it.

| Part | Folder | What it does |
| --- | --- | --- |
| Audio engine (C++) | `engine/` | device, playback clock, mixing, loops, recording |

More parts (the Go service and phone remote, slowed practice versions,
the separation job queue and the acceptance tests) are added in later changes.

Start with [engine/README.md](engine/README.md) for building on Arch.
