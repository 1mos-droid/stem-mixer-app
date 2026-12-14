#!/usr/bin/env bash
# Acceptance 3: the failure demo. While a chorus loop plays and a take is
# recording, the phone disconnects and the worker separating the next song is
# killed. Passes when the take is intact, playback never stopped or dropped
# out, the next song still finishes through a retry and is published once,
# and the playing song's files were never touched.
#
#   NEXT_SONG=~/Music/next.mp3 SONG_DIR=~/stems/current CHORUS="62 78" \
#   ENGINE_ARGS='--device Scarlett --frames 256 --input-channels 2' ./04-failure-demo.sh
#
#   NEXT_SONG     audio file for Demucs to separate (needed unless SIMULATE=1)
#   SONG_DIR      stems to play (default: a generated 60 s session)
#   CHORUS        loop start and end in seconds (default "10 20")
#   SEPARATOR     separator command (default: the service finds
#                 cloud_backend/separate_cli.py; set up its venv first)
#   LATENCY_FILE  measured latency (default ~/.config/stemlive/latency.json)
#   JOB_TIMEOUT   seconds to wait for the retry to finish (default 3600)
source "$(dirname "$0")/lib.sh"
check_built
start_results failure-demo
DATA="$RESULTS/data"
CHORUS="${CHORUS:-10 20}"
read -r CA CB <<<"$CHORUS"
JOB_TIMEOUT="${JOB_TIMEOUT:-3600}"
extra=()

if [[ "$SIMULATE" == 1 ]]; then
    "$ENGINE" $ENGINE_ARGS --measure-latency --latency-out "$RESULTS/latency.json" >/dev/null 2>&1
    LATENCY_FILE="$RESULTS/latency.json"
    make_session "$RESULTS/next-stems" 30 48000
    export FAKE_STEMS="$RESULTS/next-stems" FAKE_SECONDS=20
    SEPARATOR="python3 $HERE/fake_separate_cli.py"
    NEXT_SONG="$RESULTS/next song.mp3"
    echo "stand-in audio" >"$NEXT_SONG"
fi
[[ -n "${NEXT_SONG:-}" && -f "$NEXT_SONG" ]] || { echo "set NEXT_SONG to an audio file to separate"; exit 2; }
[[ -n "${SEPARATOR:-}" ]] && extra+=(--separator "$SEPARATOR")
extra+=(--latency-file "${LATENCY_FILE:-$HOME/.config/stemlive/latency.json}" --max-attempts 3 --auto-practice=false)

start_stack "$DATA" "${extra[@]}"
log_device
[[ "$(sget jobs.available)" == True ]] || { fail "no separator: $(grep -i 'separation queue' "$RESULTS/service.log")"; finish; }
RATE="$(sget engine.device.rate)"
if [[ -n "${SONG_DIR:-}" ]]; then
    ID="$(import_song "$DATA" "$SONG_DIR" "current song")"
else
    make_session "$RESULTS/session" 60 "$RATE"
    ID="$(import_song "$DATA" "$RESULTS/session" "current song")"
fi
load_song "$ID"
SONGFILES="$DATA/songs/$ID/versions"
(cd "$SONGFILES" && find . -type f -name '*.wav' -exec sha256sum {} + | sort) >"$RESULTS/song-before.sha256"
say "recording latency: $(sget recorder.latency.source) $(sget recorder.latency.warning)"

# The phone: a stand-in client on the event stream. If your real phone is
# paired, keep it open on the page too and switch its Wi-Fi off when told.
curl -sSN "$API/api/events" >"$RESULTS/phone-before.log" 2>&1 &
PHONE=$!
sleep 1

cmd "{\"op\":\"loop\",\"start\":$CA,\"end\":$CB,\"enabled\":true}"
cmd "{\"op\":\"seek\",\"seconds\":$CA}"
cmd '{"op":"play"}'
cmd '{"op":"rec_start"}'
say "chorus loop $CA-$CB s playing, take recording"

cp "$NEXT_SONG" "$DATA/inbox/"
cmd "{\"op\":\"job_add\",\"name\":\"$(basename "$NEXT_SONG")\"}"
wait_for 120 '[[ "$(sget jobs.list.0.state)" == running ]]' "the worker to start"
sleep 5
say "worker separating $(basename "$NEXT_SONG"): attempt $(sget jobs.list.0.attempts), $(sget jobs.list.0.progress) done"

# 1. Disconnect the phone.
kill "$PHONE" 2>/dev/null || true
say "phone disconnected (stand-in client closed)"
[[ "$SIMULATE" == 1 ]] || say ">>> If your real phone is on the page, switch its Wi-Fi off now."
sleep 3
# 2. Kill the worker.
# Match only the worker (python ... separate_cli.py), not the service, whose
# own command line names the separator too.
if pkill -KILL -f '^[^ ]*python[^ ]* [^ ]*separate_cli\.py'; then say "worker killed (SIGKILL)"; else fail "no worker process to kill"; fi
sleep 15
[[ "$(sget engine.playing)" == True ]] && pass "still playing after the disconnect and the kill" || fail "playback stopped"
[[ "$(sget engine.recording.active)" == True ]] && pass "still recording" || fail "recording stopped"
say "job after the kill: $(sget jobs.list.0.state), attempt $(sget jobs.list.0.attempts)"

cmd '{"op":"rec_stop"}'
wait_for 15 '[[ "$(sget engine.recording.active)" == False ]]' "the take to finish"
TAKE="$(ls -t "$DATA"/takes/"$ID"/*.wav | head -1)"
SIDE="${TAKE%.wav}.json"
cp "$SIDE" "$RESULTS/"
[[ "$(jget "$SIDE" complete)" == True ]] && pass "take complete ($(python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); print(round(d["frames"]/d["rate"],1))' "$SIDE") s)" || fail "take not complete"
[[ "$(jget "$SIDE" gap_frames)" == 0 ]] && pass "no gaps in the take" || fail "take has $(jget "$SIDE" gap_frames) gap frames"
if "$TOOLS" dropouts "$TAKE" >"$RESULTS/take-dropouts.json"; then
    pass "no dropouts in the take"
else
    fail "dropouts in the take: $(cat "$RESULTS/take-dropouts.json")"
fi

# 3. Reconnect: the first message is the whole current state.
timeout 3 curl -sSN "$API/api/events" >"$RESULTS/phone-after.log" 2>&1 || true
first="$(grep -m1 '^data:' "$RESULTS/phone-after.log" | sed 's/^data: //')"
if [[ "$(echo "$first" | jget - song.id)" == "$ID" && "$(echo "$first" | jget - engine.playing)" == True ]]; then
    pass "reconnected phone got the current song, loop and transport at once"
else
    fail "reconnected phone state: ${first:0:200}"
fi

# 4. The next song finishes through a retry.
say "waiting up to $JOB_TIMEOUT s for the retry to finish..."
wait_for "$JOB_TIMEOUT" '[[ "$(sget jobs.list.0.state)" =~ ^(done|failed)$ ]]' "the job" || true
st="$(sget jobs.list.0.state)"; tries="$(sget jobs.list.0.attempts)"; JOBID="$(sget jobs.list.0.id)"
if [[ "$st" == done && "$tries" -ge 2 ]]; then pass "next song separated on attempt $tries"; else fail "job $st after $tries attempts: $(sget jobs.list.0.error)"; fi
n="$(grep -l "\"job\": \"$JOBID\"" "$DATA"/songs/*/song.json 2>/dev/null | wc -l)"
[[ "$n" == 1 ]] && pass "published exactly one stem set" || fail "$n songs published for the job"
[[ -z "$(ls -A "$DATA/jobs/work")" ]] && pass "no half-finished work left" || fail "work folder not empty"

[[ "$(sget engine.playing)" == True ]] && pass "playback ran through the whole demo" || fail "playback stopped"
cmd '{"op":"pause"}'
(cd "$SONGFILES" && find . -type f -name '*.wav' -exec sha256sum {} + | sort) >"$RESULTS/song-after.sha256"
cmp -s "$RESULTS/song-before.sha256" "$RESULTS/song-after.sha256" && pass "playing song's audio untouched" || fail "playing song's files changed"
c="$(counters)"; echo "$c" >"$RESULTS/counters-final.json"
for k in output_underflows input_overflows rec_dropped_frames; do
    v="$(echo "$c" | jget - $k)"
    [[ "$v" == 0 ]] && pass "$k: 0" || fail "$k: $v"
done
say "dropout count during the demo: underflows $(echo "$c" | jget - output_underflows), late callbacks $(echo "$c" | jget - late_callbacks), max callback $(echo "$c" | jget - max_callback_ms) ms"
finish
