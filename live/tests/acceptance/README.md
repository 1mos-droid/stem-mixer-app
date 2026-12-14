# Acceptance tests

These scripts run the plan's acceptance checks on your laptop with your audio
interface. Each one writes a `report.txt` (plus the logs, counters and files it
checked) under `results/<time>-<test>/` and ends with `RESULT: PASS` or
`RESULT: FAIL`.

## Before you start

1. Build the engine and the service (see `../../engine/README.md` and
   `../../service/README.md`). The scripts build the service if it's missing.
2. Stop your normal `stemlive-service`: only one program can own the interface.
3. Find your interface's name with `../../engine/build/stemlive-engine --list-devices`
   and set `ENGINE_ARGS` with one word of it, for example:

```sh
export ENGINE_ARGS='--device Scarlett --host-api ALSA --frames 256 --input-channels 2'
```

To check the scripts themselves first, without hardware, add `SIMULATE=1`
(null driver and a simulated loopback cable). Simulated results are marked as
such and are not the real test.

## The tests

| Script | Plan item | What you do |
| --- | --- | --- |
| `01-playback-30min.sh` | 30 minutes of playback with zero underruns, device and buffer logged | nothing; leave it running (use the laptop normally if you like). `SONG_DIR=~/stems/song` plays your own stems |
| `02-loop-alignment.sh` | stems aligned after repeated loops; seam clicks | offline check runs by itself; then listen to the loop for 2 minutes and answer y/n (`LISTEN=0` skips that) |
| `03-latency-and-take.sh` | loopback latency measurement and exported take alignment | cable output 1 to input 1 (`INPUT=` for another), direct monitoring off |
| `04-failure-demo.sh` | chorus playing + take recording, phone disconnects, worker separating the next song is killed | set `NEXT_SONG=~/Music/song.mp3` (and optionally `SONG_DIR`, `CHORUS="62 78"`); keep your phone on the page and switch its Wi-Fi off when told |
| `run-all.sh` | all four in order | |

Test 4 needs the separator set up (see "Separation queue" in the service
README) and a measured latency from test 3 (it uses
`~/.config/stemlive/latency.json`, or `LATENCY_FILE=`). A real Demucs run can
take several minutes per attempt on a CPU; `JOB_TIMEOUT` (default 3600 s)
sets how long the script waits for the retry.

## What each one checks

- **01:** the engine's output underflow and input overflow counters stay at 0
  for `DURATION` seconds (default 1800) while a whole song loops. The device,
  host API, rate and buffer size go in the report and `device.json`; the
  counters every minute in `counters.log`; the engine's own log in
  `engine.log`.
- **02:** renders a loop with the seam mid-sound, 13 passes, and checks every
  pass is sample-for-sample the same as the first (so no stem drifts) and that
  the seam has no step or kink. The same for the 75% version if
  `stemlive-stretch` is built.
- **03:** measures the round trip with pulses, records a looped take of the
  click through the cable via the service, and checks the take and each
  exported pass against the click file (within 1.5 ms worst case; the
  engine's own check wants under 1 ms on average).
- **04:** with a chorus loop playing and a take recording: closes the phone's
  connection, kills the worker (`SIGKILL`), and then checks playback and
  recording kept going, the take is complete with no gaps and no dropouts, a
  reconnecting phone gets the full current state, the next song finishes on a
  later attempt and is published exactly once, no half-finished files are
  left, the playing song's audio files are byte-for-byte unchanged, and the
  underflow, overflow and dropped-recording counters are all 0.

## What has been run where

All four passed with `SIMULATE=1` in a cloud Linux VM with no sound card
(test 1 for 2 minutes instead of 30). That proves the scripts, the service and
the engine work together, not that your interface runs clean: the hardware
runs, the listening check and a real Demucs separation are yours to do on the
laptop.
