#!/usr/bin/env bash
# Acceptance 1: thirty minutes of six-stem playback with zero underruns,
# with the device and buffer settings logged.
#
#   ENGINE_ARGS='--device Scarlett --host-api ALSA --frames 256' ./01-playback-30min.sh
#   SONG_DIR=~/stems/my-song ./01-playback-30min.sh     # your own stems instead of test tones
#   DURATION=1800 (seconds, default 30 minutes)
#
# Use the laptop normally meanwhile (browser, file manager) to make it a fair
# test, but don't suspend it.
source "$(dirname "$0")/lib.sh"
check_built
start_results playback-30min
DURATION="${DURATION:-1800}"
DATA="$RESULTS/data"

start_stack "$DATA"
log_device
RATE="$(sget engine.device.rate)"
if [[ -n "${SONG_DIR:-}" ]]; then
    ID="$(import_song "$DATA" "$SONG_DIR" "acceptance song")"
    say "song: $SONG_DIR"
else
    make_session "$RESULTS/session" 180 "$RATE"
    ID="$(import_song "$DATA" "$RESULTS/session" "acceptance tones")"
    say "song: 3-minute generated six-stem session with click"
fi
load_song "$ID"
LEN="$(sget engine.duration)"
say "tracks: $(sget song.tracks)"
# Loop the whole song so playback never stops for the whole run.
cmd "{\"op\":\"loop\",\"start\":0,\"end\":$LEN,\"enabled\":true}"
cmd '{"op":"seek","seconds":0}'
cmd '{"op":"play"}'
say "playing for $DURATION s (looping the ${LEN}s song); counters every minute in counters.log"

START=$SECONDS
while ((SECONDS - START < DURATION)); do
    left=$((DURATION - (SECONDS - START))); sleep $((left < 60 ? left : 60)) & wait $!
    c="$(counters)"
    echo "$(date +%T) +$((SECONDS - START))s playing=$(sget engine.playing) $c" >>"$RESULTS/counters.log"
    if [[ "$(sget engine.playing)" != True ]]; then fail "playback stopped at +$((SECONDS - START)) s"; break; fi
done
cmd '{"op":"pause"}'
c="$(counters)"
echo "$c" >"$RESULTS/counters-final.json"
under="$(echo "$c" | jget - output_underflows)"
over="$(echo "$c" | jget - input_overflows)"
late="$(echo "$c" | jget - late_callbacks)"
say "played: $((SECONDS - START)) s   loops: $(echo "$c" | jget - loops)"
say "output underflows: $under   input overflows: $over   late callbacks: $late   max callback: $(echo "$c" | jget - max_callback_ms) ms   cpu load: $(echo "$c" | jget - cpu_load)"
say "limiter frames: $(echo "$c" | jget - limiter_frames)   clipped frames: $(echo "$c" | jget - clipped_frames)"
[[ "$under" == 0 ]] && pass "zero output underruns" || fail "$under output underruns"
[[ "$over" == 0 ]] && pass "zero input overflows" || fail "$over input overflows"
[[ "$late" == 0 ]] || say "note: $late callbacks took longer than their buffer; if underruns appear, try --frames 512"
finish
