# stemlive-service

The Go service for Stem Studio Live. It keeps the song library, serves the
phone remote on your local network, and passes the phone's commands to the
audio engine over the engine's Unix socket. The phone sends commands only;
no audio goes over the network.

Plain Go standard library, no other dependencies.

## Build and run on Arch Linux

```sh
sudo pacman -S --needed go
cd live/service
go build -o stemlive-service .
go test ./...
# with the engine built (see ../engine/README.md), also run the test against it:
STEMLIVE_ENGINE=../engine/build/stemlive-engine go test ./...
```

Add a song from a folder of WAV stems (vocals.wav, drums.wav, bass.wav,
piano.wav, guitar.wav, other.wav, and click.wav if you have one). Files are
copied into the library; other names are allowed, up to 8 tracks in all.

```sh
./stemlive-service import --name "Song name" ~/stems/song-folder
# no click.wav? make one from the tempo:
./stemlive-service import --name "Song name" --bpm 92 --offset 0.35 ~/stems/song-folder
```

Run the service, letting it start the engine and restart it if it ever exits:

```sh
./stemlive-service serve \
  --engine ../engine/build/stemlive-engine \
  --engine-args "--device Scarlett --host-api ALSA --frames 256 --input-channels 2 --log $HOME/stemlive-engine.log"
```

Or start the engine yourself and run `./stemlive-service serve` on its own.

The log prints the addresses to open on your phone (port 8765) and a 6-digit
pairing code. The current code is always at http://localhost:8765/pair-code
on the laptop. If the firewall is on, allow TCP 8765 on your home network
(for example `sudo ufw allow from 192.168.0.0/16 to any port 8765 proto tcp`).

## What the phone can do

Choose a song, play and pause, seek, set loop points (they are saved with the
song, and you can save several named loops), and set each stem's level, mute
and solo plus the master level. The meters and dropout counters come from the
engine.

## Practice version (75%)

When a song is loaded and has no practice version yet, the service makes one in
the background with `stemlive-stretch` (turn that off with
`--auto-practice=false`; the phone also has a button). It runs at low CPU
priority, writes into a hidden temporary folder, checks every stem, and only
then renames the folder to `versions/practice75`. Until then nothing changes
for the engine. When it is ready, the phone shows "75% practice" next to
"Original speed". Switching keeps your place and your loop.

## Recording

You need one wired audio interface for both the keyboard input and playback,
so the take and the stems share one clock. Start the engine with input
channels open, and tell the service which input the keyboard is on:

```sh
./stemlive-service serve --engine ../engine/build/stemlive-engine \
  --engine-args "--device Scarlett --frames 256 --input-channels 2" \
  --input 1 --input-count 2      # inputs 1-2 as a stereo take
```

Measure the round-trip latency once with a loopback cable (see the engine
README). The service reads `~/.config/stemlive/latency.json` and passes the
measured delay to the engine, which removes it from the take. If the file is
missing, or was measured with a different device, rate or buffer size, the
phone says so when you record.

Use your interface's direct monitoring to hear yourself. Software monitoring
through the laptop is off by default because it adds the round-trip delay.

Takes go to `~/.local/share/stemlive/takes/<song>/<date>-<version>.wav` with a
`.json` beside it. After each take, `stemlive-tools export-take` writes the
passes into a `-passes` folder, each one lined up with the song from time 0.
A take made on the 75% version lines up with the 75% stems.

## Separation queue

Queue the next song while you rehearse this one. The service hands one file
at a time to the existing Python separator (Demucs `htdemucs_6s`, the same
model as `cloud_backend/app.py`) through `cloud_backend/separate_cli.py`,
which writes WAV stems and a click. Set up its Python environment once:

```sh
sudo pacman -S --needed python
cd ../../cloud_backend
python -m venv .venv
.venv/bin/pip install demucs librosa soundfile numpy
```

The service finds `cloud_backend/separate_cli.py` and its `.venv` by itself
when it runs from this repo; otherwise pass
`--separator "/path/to/python /path/to/separate_cli.py"` (`--separator off`
turns the queue off). To queue a song, put the audio file in
`~/.local/share/stemlive/inbox` and tap **Queue** on the phone, or run:

```sh
./stemlive-service queue ~/Music/next-song.mp3
```

How it keeps the session safe:

- The worker is a separate process at low CPU priority. The engine never waits
  for it.
- Every attempt writes into its own new folder under `jobs/work/`. A song is
  published only when all six stems are there, readable and the same length,
  and it is published with one rename into a new song folder. Nothing in the
  song that is loaded or playing is ever touched.
- If the worker is killed or crashes, or the service restarts mid-job, the job
  is retried after a short pause (5 s, then 10 s, ...), up to `--max-attempts`
  (default 3). The phone shows each try, and you can retry or cancel.
- Each song records the job that made it, so a job never publishes twice.
- Each job's output is logged to `jobs/logs/<job>.log`.

## When things disconnect

- **The phone drops off Wi-Fi or locks.** Nothing happens to playback: the
  engine never waits for the phone. The page reconnects by itself, and the
  first thing it gets is the full current state, so it shows exactly where the
  song is.
- **The engine exits or crashes.** With `--engine`, the service starts it
  again. Either way, when the engine comes back empty, the service reloads the
  last song with its mixer settings and loop, paused at about where it was.
- **The service restarts while the engine keeps playing.** It picks up the
  song the engine has and carries on; playback isn't interrupted.
- **A separation worker is killed.** The job is tried again; playback and
  recording carry on.

## Files

Everything lives in `~/.local/share/stemlive` (change it with `--data`):

- `songs/<id>/song.json`: name, tracks, saved loops, the current loop, mixer
  settings and last position. Written with a temp file and a rename, so it is
  never half-written.
- `songs/<id>/versions/<name>/`: the WAVs for each version of a song, plus
  `version.json` for slowed versions.
- `takes/<song>/`: recorded takes, their sidecars and exported passes.
- `paired-devices.json`: hashes of the phones' tokens (`stemlive-service
  forget-phones` removes them all).
- `state.json`: which song was last loaded.
- `inbox/`: audio files waiting to be separated.
- `jobs/jobs.json`: the separation queue (written atomically); `jobs/logs/`
  and `jobs/work/` (attempts in progress, cleared on start).

## Security

Only phones that typed the current pairing code can control playback. A code
works once, changes every 10 minutes, and is replaced after five wrong tries.
The phone keeps a token in an HttpOnly cookie. Requests from the laptop itself
(localhost) don't need pairing. Commands must be sent as JSON, which stops other
web pages from posting to the service.
