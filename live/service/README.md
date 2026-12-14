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

## Files

Everything lives in `~/.local/share/stemlive` (change it with `--data`):

- `songs/<id>/song.json`: name, tracks, saved loops, the current loop, mixer
  settings and last position. Written with a temp file and a rename, so it is
  never half-written.
- `songs/<id>/versions/<name>/`: the WAVs for each version of a song.
- `paired-devices.json`: hashes of the phones' tokens (`stemlive-service
  forget-phones` removes them all).
- `state.json`: which song was last loaded.

## Security

Only phones that typed the current pairing code can control playback. A code
works once, changes every 10 minutes, and is replaced after five wrong tries.
The phone keeps a token in an HttpOnly cookie. Requests from the laptop itself
(localhost) don't need pairing. Commands must be sent as JSON, which stops other
web pages from posting to the service.
