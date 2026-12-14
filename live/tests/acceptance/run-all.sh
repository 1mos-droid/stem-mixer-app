#!/usr/bin/env bash
# Runs every acceptance test in order and prints one line per test.
#   ENGINE_ARGS='--device Scarlett --host-api ALSA --frames 256 --input-channels 2' \
#   NEXT_SONG=~/Music/next.mp3 ./run-all.sh
# SIMULATE=1 ./run-all.sh tries them all without hardware (DURATION shortens test 1).
cd "$(dirname "$0")"
status=0
for t in 01-playback-30min.sh 02-loop-alignment.sh 03-latency-and-take.sh 04-failure-demo.sh; do
    echo "=== $t"
    if ./"$t"; then echo "=== $t: PASS"; else echo "=== $t: FAIL"; status=1; fi
done
exit $status
