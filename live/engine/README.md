# stemlive-engine

The C++ audio engine for Stem Studio Live. It owns the audio device, the
playback position, mixing, loop points and recording. Everything else (the
Go service, the phone remote, separation jobs) talks to it over a local Unix
socket and never touches audio.

## How it keeps playback clean

- **One clock.** All stems and the click are resampled to the device rate when a
  song loads, then played from one frame counter. The recorder runs on the same
  device in full duplex, so playback and the take share that clock.
- **Nothing slow in the audio callback.** No allocation, file access, locks or
  network. Commands arrive through a lock-free queue and are applied at the start
  of the next audio block. Loading, resampling and writing takes happen on other
  threads.
- **No clicks from edits.** Gain, mute and solo changes are smoothed over about
  5 ms. Play and pause fade over 5 ms. Seeks, loop jumps and switching to another
  version of a song use an equal-power crossfade (default 10 ms, `xfade` command).
  The loop crossfade happens before the loop end, so the loop length stays exact
  and the stems stay aligned pass after pass.
- **Headroom.** The master gain starts at -3 dB and a limiter catches anything
  above -1 dBFS. The limiter and clip counters are in the status.
- **Click track.** A track named `click` is never silenced by solo, so you can
  solo a stem and keep the click.

## Building on Arch Linux

```sh
sudo pacman -S --needed base-devel cmake pkgconf portaudio libsamplerate rubberband
cmake -S live/engine -B live/engine/build -DCMAKE_BUILD_TYPE=Release
cmake --build live/engine/build -j
ctest --test-dir live/engine/build --output-on-failure
```

That gives you `live/engine/build/stemlive-engine`, `stemlive-tools` and
`stemlive-stretch` (the last one only if Rubber Band is installed).

Memory: the engine keeps the loaded song in RAM as 32-bit float stereo, about
90 MB per track for a 4-minute song at 48 kHz, so about 650 MB for six stems
and a click. While switching to the practice version, both are in memory for a
moment.

For the lowest risk of dropouts, add yourself to the `realtime` group
(`sudo pacman -S realtime-privileges && sudo gpasswd -a $USER realtime`, then log
out and in). The engine asks ALSA for real-time scheduling when it can.

## Running it

```sh
build/stemlive-engine --list-devices
build/stemlive-engine --device "Scarlett" --host-api ALSA --frames 256 \
    --input-channels 2 --log ~/stemlive-engine.log
```

The engine prints the device, host API, rate, buffer size and reported latency
when it starts, and `--log` appends those plus the dropout counters every
minute. Without `--device` it uses the system default device.

`--null` runs without hardware against a silent device in real time, which is
handy for testing the socket. `--offline SCRIPT --render out.wav` runs a timed
command script as fast as possible and writes the mix, which is what the tests
use.

### Measuring latency

Connect a cable from an output of the interface to an input, turn direct
monitoring off, then run:

```sh
build/stemlive-engine --device "Scarlett" --measure-latency --input-channel 1
```

It plays a dozen short pulses, finds them in the input, and saves the median
round trip to `~/.config/stemlive/latency.json` together with the device, host
API, rate and buffer size it was measured with. Re-measure whenever any of those
change. The engine never guesses latency from the buffer size. With `--null
--sim-loopback N` it measures the simulated cable instead (N frames), which the
acceptance scripts use for a dry run.

## Control protocol

Connect to the socket (default `$XDG_RUNTIME_DIR/stemlive/engine.sock`, mode
0600) and send one command per line, with fields separated by tabs. Every
command gets one JSON line back: `{"type":"ack",...}` or
`{"type":"error",...,"message":...}`. Each client also gets a
`{"type":"status",...}` line every 100 ms and `{"type":"event",...}` lines.

| Command | Meaning |
| --- | --- |
| `ping` | check the connection |
| `status` | send one status line now |
| `load SONG VERSION TIMESCALE NAME PATH [NAME PATH ...]` | load WAV stems in the background, then switch to them. Wait for the `loaded` event before sending track commands. Loading another version of the same song (same track names) keeps the position and loop, scaled by TIMESCALE (2 means twice as long). |
| `play`, `pause`, `toggle` | transport |
| `seek SECONDS` | jump, in song time |
| `gain TRACK VALUE`, `mute TRACK 0/1`, `solo TRACK 0/1` | TRACK is a name or a 0-based index; gain is linear (1 = unchanged) |
| `master VALUE` | master gain, linear (default 0.708, which is -3 dB) |
| `loop START END 0/1` | loop points in song seconds, and on or off |
| `xfade MS` | crossfade length for seeks, loops and version switches |
| `monitor GAIN` | software monitoring of the recorded input (0 = off; leave it off when the interface does direct monitoring) |
| `rec_start PATH FIRST_INPUT CHANNELS LATENCY_FRAMES [SOURCE]` | record a take; FIRST_INPUT is 0-based |
| `rec_stop` | finish the take |
| `quit` | stop the engine; an open take is finished first |

Events: `loaded`, `load_failed`, `record_finished`.

### Takes

A take is a 32-bit float WAV plus `TAKE.json` beside it. The engine drops the
first LATENCY_FRAMES frames of input and keeps capturing that long after you
stop, so take frame *k* lines up with what the speakers played at output frame
*k*. The sidecar maps take frames to song positions through loops, seeks and
version switches. Both files are rewritten every second, so a take is still a
valid WAV if the engine is killed. If the writer ever falls behind, the gap is
filled with silence so the timing stays right, and the gap is counted.

## Practice versions

`stemlive-stretch` makes a slowed version with the pitch unchanged, using
Rubber Band. All channels of all stems go through one stretcher, so every stem
and the click get exactly the same timing changes and stay aligned. The result
is padded or trimmed to exactly `frames / speed` frames.

```sh
build/stemlive-stretch --speed 0.75 --rate 48000 --out OUTDIR \
    vocals=vocals.wav drums=drums.wav ... click=click.wav
```

The service runs this in the background at low CPU priority and only moves the
result into place once every stem is finished. Loading another version of the
same song (`load` with the same song name and track names) keeps the playhead
and loop points, because both are kept in song time. On the cloud test box it
took about 15 seconds for 20 seconds of seven stereo tracks.

## Test tools

`stemlive-tools` makes test material and checks results:

- `gen-session DIR` writes six test stems and a 120 bpm click
- `check-loop RENDER.wav --start A --end B` checks that every loop pass matches
  the first one sample for sample and that the seam has no kink
- `check-take TAKE.wav --sidecar TAKE.json --click CLICK.wav` checks that a
  recorded click lines up with the click the engine played (within 1 ms on
  average)
- `dropouts REC.wav` counts runs of digital silence in a recording
- `export-take TAKE.wav --sidecar TAKE.json --out-dir DIR` writes each pass of
  a take (each stretch between loop jumps or seeks) as its own WAV that starts
  at song time 0, so it lines up with the stems in any audio editor

## What was checked where

Checked in a cloud Linux box without audio hardware: the unit tests (mixing,
gain ramps, mute and solo, limiter, loops, seek crossfades, version switch,
recording alignment with a simulated 300-frame loopback), an offline loop render
(aligned on every pass, smooth seam, and a hard-cut render is correctly flagged),
an offline 14-second take through a simulated loopback (0.0 ms error on 29
clicks, no dropouts), the socket with the null driver, and a 75% version of a
test song (click onsets within 1.4 ms of the expected times, pitch unchanged,
stems aligned with each other). Through the service, a take recorded over a
loop with a simulated 300-frame loopback: 0.0 ms error on every click, and the
exported passes line up with the click track.

Not checked there, because it needs your laptop and interface: real PortAudio
playback, the loopback latency measurement and the 30-minute run.
