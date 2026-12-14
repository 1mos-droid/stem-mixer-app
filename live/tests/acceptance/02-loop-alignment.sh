#!/usr/bin/env bash
# Acceptance 2a: stems stay aligned through repeated loops, and the seam is
# smooth. Part one renders loops offline and compares every pass with the
# first, sample for sample (also for the 75% practice version if
# stemlive-stretch is built). Part two loops on your interface so you can
# listen for clicks at the seam.
#
#   ./02-loop-alignment.sh                 # both parts
#   LISTEN=0 ./02-loop-alignment.sh        # offline part only
source "$(dirname "$0")/lib.sh"
check_built
start_results loop-alignment
RATE=48000
make_session "$RESULTS/session" 30 $RATE
S="$RESULTS/session"
tracks=""
for t in vocals drums bass piano guitar other click; do tracks+=$'\t'"$t"$'\t'"$S/$t.wav"; done

render_loop() { # render_loop NAME VERSION TIMESCALE START END SECONDS
    {
        printf '0\tload\ttest\t%s\t%s%s\n' "$2" "$3" "$tracks"
        printf '0\tloop\t%s\t%s\t1\n0\tseek\t%s\n0\tplay\n%s\tend\n' "$4" "$5" "$4" "$6"
    } >"$RESULTS/$1.txt"
    "$ENGINE" --rate $RATE --offline "$RESULTS/$1.txt" --render "$RESULTS/$1.wav" >"$RESULTS/$1.out"
}

# Loop boundaries off the beat on purpose, so the seam lands mid-sound.
render_loop loop normal 1 4 8.37 60
if "$TOOLS" check-loop "$RESULTS/loop.wav" --start 4 --end 8.37 >"$RESULTS/check-loop.json"; then
    pass "normal speed: $(jget "$RESULTS/check-loop.json" passes) loop passes identical to the first, seam smooth"
else
    fail "normal speed loop check: $(cat "$RESULTS/check-loop.json")"
fi

if [[ -x "$STRETCH" ]]; then
    P="$RESULTS/practice75"
    mkdir -p "$P"
    args=()
    for t in vocals drums bass piano guitar other click; do args+=("$t=$S/$t.wav"); done
    "$STRETCH" --speed 0.75 --rate $RATE --out "$P" "${args[@]}" >"$RESULTS/stretch.out" 2>&1
    tracks=""
    for t in vocals drums bass piano guitar other click; do tracks+=$'\t'"$t"$'\t'"$P/$t.wav"; done
    # The same loop in song time is 4/0.75 .. 8.37/0.75 in the slowed audio.
    a=$(python3 -c 'print(4/0.75)'); b=$(python3 -c 'print(8.37/0.75)')
    render_loop loop75 practice75 1.3333333333 4 8.37 80
    if "$TOOLS" check-loop "$RESULTS/loop75.wav" --start "$a" --end "$b" >"$RESULTS/check-loop75.json"; then
        pass "75% version: $(jget "$RESULTS/check-loop75.json" passes) loop passes identical, seam smooth"
    else
        fail "75% version loop check: $(cat "$RESULTS/check-loop75.json")"
    fi
else
    say "skipped the 75% check: stemlive-stretch isn't built (install rubberband and rebuild)"
fi

if [[ "${LISTEN:-1}" == 1 && "$SIMULATE" != 1 ]]; then
    say ""
    say "Listening part: the loop now plays on your interface for 2 minutes."
    say "Listen at the seam (every 4.37 s). You should hear no click, gap or flam."
    DATA="$RESULTS/data"
    start_stack "$DATA"
    log_device
    ID="$(import_song "$DATA" "$S" "loop test")"
    load_song "$ID"
    cmd '{"op":"loop","start":4,"end":8.37,"enabled":true}'
    cmd '{"op":"seek","seconds":4}'
    cmd '{"op":"play"}'
    sleep 120
    cmd '{"op":"pause"}'
    c="$(counters)"
    say "loops played: $(echo "$c" | jget - loops)   underflows: $(echo "$c" | jget - output_underflows)"
    [[ "$(echo "$c" | jget - output_underflows)" == 0 ]] && pass "no underruns while looping" || fail "underruns while looping"
    if [[ -t 0 ]]; then
        read -r -p "Did you hear a click or gap at the seam? [y/N] " heard || heard=n
        [[ "$heard" =~ ^[Yy] ]] && fail "you heard the seam" || pass "seam inaudible to you"
    else
        say "listening answer skipped (not run from a terminal)"
    fi
fi
finish
