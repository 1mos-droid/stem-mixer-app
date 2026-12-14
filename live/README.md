# Stem Studio Live

A local rehearsal workstation for an Arch Linux laptop, built beside Stem Studio
Pro (it doesn't replace or change the existing app). Stems from the existing
separator play from a C++ engine that owns the audio device; a phone on the same
network controls it.

| Part | Folder | What it does |
| --- | --- | --- |
| Audio engine (C++) | `engine/` | device, playback clock, mixing, loops, recording |
| Service (Go) | `service/` | song library, phone remote over Wi-Fi, saved loops and mixer settings, 75% practice versions, recording, separation queue |
| Separator CLI (Python) | `../cloud_backend/separate_cli.py` | the existing Demucs model, writing WAV stems and a click for the queue |
| Acceptance tests | `tests/acceptance/` | scripts that run the plan's acceptance checks on your laptop and interface |

Start with [engine/README.md](engine/README.md) for building on Arch, then
[service/README.md](service/README.md), then run the
[acceptance tests](tests/acceptance/README.md).
