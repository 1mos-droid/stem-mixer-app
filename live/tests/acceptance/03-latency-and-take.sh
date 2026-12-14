#!/usr/bin/env bash
# Acceptance 2b: measure the interface's round-trip latency with a loopback
# cable, record a take through it while looping, and check the take lines up
# with the click the engine played (and that each exported pass does too).
#
# Before running: connect a cable from output 1 to input 1 (INPUT below),
# turn direct monitoring OFF and set the input gain low.
#
#   ENGINE_ARGS='--device Scarlett --host-api ALSA --frames 256 --input-channels 2' ./03-latency-and-take.sh
#   INPUT=1  interface input the cable goes into
source "$(dirname "$0")/lib.sh"
check_built
start_results latency-and-take
INPUT="${INPUT:-1}"
LATFILE="$RESULTS/latency.json"

if [[ "$SIMULATE" != 1 && -t 0 ]]; then
    read -r -p "Cable from an output into input $INPUT, direct monitoring off? [y/N] " ok || ok=n
    [[ "$ok" =~ ^[Yy] ]] || { echo "Connect the cable first."; exit 2; }
fi

# 1. Measure. The engine opens the device itself here, so nothing else may use it.
# shellcheck disable=SC2086
if "$ENGINE" $ENGINE_ARGS --measure-latency --input-channel "$INPUT" --latency-out "$LATFILE" >"$RESULTS/measure.out" 2>&1; then
    say "measured round trip: $(jget "$LATFILE" round_trip_frames) frames = $(jget "$LATFILE" round_trip_ms) ms at $(jget "$LATFILE" rate) Hz, buffer $(jget "$LATFILE" frames_per_buffer)"
    pass "latency measured"
else
    fail "latency measurement failed:"; tail -5 "$RESULTS/measure.out" | tee -a "$REPORT"; finish
fi

# 2. Record a looped take of the click through the cable.
DATA="$RESULTS/data"
start_stack "$DATA" --latency-file "$LATFILE" --input "$INPUT" --input-count 1 --auto-practice=false
log_device
RATE="$(sget engine.device.rate)"
make_session "$RESULTS/session" 20 "$RATE"
ID="$(import_song "$DATA" "$RESULTS/session" "latency test")"
load_song "$ID"
[[ "$(sget recorder.latency.source)" == measured ]] && pass "service uses the measured latency" || fail "service latency: $(sget recorder.latency)"
# Only the click goes out, so the take holds nothing but the click.
for t in vocals drums bass piano guitar other; do cmd "{\"op\":\"mute\",\"track\":\"$t\",\"on\":true}"; done
cmd '{"op":"loop","start":4,"end":8.37,"enabled":true}'
cmd '{"op":"seek","seconds":3}'
cmd '{"op":"play"}'
cmd '{"op":"rec_start"}'
sleep 16
cmd '{"op":"rec_stop"}'
wait_for 15 '[[ "$(sget engine.recording.active)" == False ]]' "the take to finish"
cmd '{"op":"pause"}'
sleep 3 # the service exports the passes after the take finishes
TAKE="$(ls -t "$DATA"/takes/"$ID"/*.wav | head -1)"
SIDE="${TAKE%.wav}.json"
cp "$SIDE" "$RESULTS/"
say "take: $TAKE ($(jget "$SIDE" frames) frames, $(python3 -c 'import json,sys; print(len(json.load(open(sys.argv[1]))["segments"]))' "$SIDE") segments, latency $(jget "$SIDE" latency_ms) ms from $(jget "$SIDE" latency_source))"
[[ "$(jget "$SIDE" complete)" == True ]] && pass "take finished cleanly" || fail "take not marked complete"
[[ "$(jget "$SIDE" gap_frames)" == 0 ]] && pass "no gaps in the take" || fail "take has $(jget "$SIDE" gap_frames) gap frames"

CLICK="$DATA/songs/$ID/versions/normal/click.wav"
if "$TOOLS" check-take "$TAKE" --sidecar "$SIDE" --click "$CLICK" >"$RESULTS/check-take.json"; then
    pass "take lines up with the click: mean $(jget "$RESULTS/check-take.json" mean_error_ms) ms, worst $(jget "$RESULTS/check-take.json" worst_error_ms) ms over $(jget "$RESULTS/check-take.json" clicks_checked) clicks"
else
    fail "take alignment: $(cat "$RESULTS/check-take.json")"
fi

# 3. The exported passes each start at song time 0, so they must line up
#    with the click file directly.
PASSES="${TAKE%.wav}-passes"
if [[ -d "$PASSES" ]]; then
    n=0
    for p in "$PASSES"/pass-*.wav; do
        n=$((n + 1))
        python3 - "$p" "$CLICK" >>"$RESULTS/passes.txt" <<'PY' || fail "exported $(basename "$p") is off the click"
import sys, struct
def read(path):
    import array
    with open(path, "rb") as f:
        data = f.read()
    # minimal WAV reader: 16-bit PCM or 32-bit float, any channels
    i = 12; fmt = None
    while i < len(data):
        cid, size = data[i:i+4], struct.unpack("<I", data[i+4:i+8])[0]
        body = data[i+8:i+8+size]
        if cid == b"fmt ":
            tag, ch, rate, _, _, bits = struct.unpack("<HHIIHH", body[:16]); fmt = (tag, ch, rate, bits)
        if cid == b"data":
            tag, ch, rate, bits = fmt
            if bits == 16: vals = array.array("h", body); scale = 32768.0
            else: vals = array.array("f", body); scale = 1.0
            return [abs(vals[k]) / scale for k in range(0, len(vals), ch)], rate
        i += 8 + size + (size & 1)
take, rate = read(sys.argv[1]); click, _ = read(sys.argv[2])
def onsets(x, thr):
    out, last = [], -10**9
    for k, v in enumerate(x):
        if v > thr and k - last > rate // 10:
            out.append(k); last = k
    return out
peak = max(take) or 1
t = onsets(take, peak * 0.3); c = onsets(click, max(click) * 0.3)
errs = []
for k in t:
    near = min(c, key=lambda m: abs(m - k))
    errs.append((k - near) * 1000.0 / rate)
worst = max(abs(e) for e in errs) if errs else 99
print(f"{sys.argv[1]}: {len(errs)} clicks, worst {worst:.3f} ms")
sys.exit(0 if errs and worst <= 1.5 else 1)
PY
    done
    say "$(cat "$RESULTS/passes.txt" 2>/dev/null | sed 's#.*/##')"
    [[ $n -gt 0 ]] && pass "$n exported passes checked against the click" || fail "no exported passes"
else
    fail "no exported passes folder ($PASSES)"
fi
finish
