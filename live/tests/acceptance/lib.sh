# Shared helpers for the Stem Studio Live acceptance tests. Sourced by the
# numbered scripts; not meant to be run on its own.
#
# Settings (environment variables):
#   ENGINE_ARGS   how to open your interface, e.g.
#                 ENGINE_ARGS='--device Scarlett --host-api ALSA --frames 256 --input-channels 2'
#                 (--device matches part of the name, so use one word of it)
#   SIMULATE=1    no hardware: the engine uses its null driver and a simulated
#                 300-frame loopback cable. Use it to try the scripts first.
#   PORT          service port for the test run (default 8799). Stop your
#                 normal service first: only one program can own the interface.
#   ENGINE_BUILD  engine build folder (default live/engine/build)

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LIVE="$(cd "$HERE/../.." && pwd)"
REPO="$(cd "$LIVE/.." && pwd)"
ENGINE_BUILD="${ENGINE_BUILD:-$LIVE/engine/build}"
ENGINE="$ENGINE_BUILD/stemlive-engine"
TOOLS="$ENGINE_BUILD/stemlive-tools"
STRETCH="$ENGINE_BUILD/stemlive-stretch"
SERVICE="$LIVE/service/stemlive-service"
PORT="${PORT:-8799}"
API="http://127.0.0.1:$PORT"
SIMULATE="${SIMULATE:-0}"

if [[ "$SIMULATE" == 1 ]]; then
    ENGINE_ARGS="--null --input-channels 2 --sim-loopback 300 --rate 48000 --frames 256"
else
    ENGINE_ARGS="${ENGINE_ARGS:-}"
fi

need() {
    for c in "$@"; do
        command -v "$c" >/dev/null 2>&1 || { echo "missing: $c (sudo pacman -S --needed $c)"; exit 2; }
    done
}
need curl python3

check_built() {
    [[ -x "$ENGINE" && -x "$TOOLS" ]] || { echo "build the engine first: see live/engine/README.md ($ENGINE not found)"; exit 2; }
    if [[ ! -x "$SERVICE" ]]; then
        echo "building the service..."
        (cd "$LIVE/service" && go build -o stemlive-service .) || { echo "go build failed (sudo pacman -S go)"; exit 2; }
    fi
}

# Results go in live/tests/acceptance/results/<time>-<test>/
start_results() {
    RESULTS="$HERE/results/$(date +%Y%m%d-%H%M%S)-$1"
    mkdir -p "$RESULTS"
    REPORT="$RESULTS/report.txt"
    : >"$REPORT"
    say "Stem Studio Live acceptance test: $1"
    say "date: $(date -Is)   host: $(uname -n)   kernel: $(uname -r)"
    if [[ "$SIMULATE" == 1 ]]; then say "mode: SIMULATE (null driver, simulated loopback; not a hardware result)"; fi
    say "engine args: ${ENGINE_ARGS:-<default device>}"
}

say() { echo "$*" | tee -a "$REPORT"; }
FAILED=0
pass() { say "PASS  $*"; }
fail() { say "FAIL  $*"; FAILED=1; }
finish() {
    if [[ $FAILED == 0 ]]; then say "RESULT: PASS"; else say "RESULT: FAIL"; fi
    say "files: $RESULTS"
    exit $FAILED
}

# JSON helpers: jget FILE_OR_- 'a.b.0.c'
jget() {
    python3 -c '
import json, sys
src, path = sys.argv[1], sys.argv[2]
d = json.load(sys.stdin if src == "-" else open(src))
for k in filter(None, path.split(".")):
    if d is None: break
    d = d[int(k)] if isinstance(d, list) else d.get(k)
print("" if d is None else (json.dumps(d) if isinstance(d, (dict, list)) else d))
' "$1" "$2"
}

state() { curl -fsS "$API/api/state"; }
sget() { state | jget - "$1"; }

# cmd '{"op":"play"}'
cmd() {
    local out
    out="$(curl -fsS -H 'Content-Type: application/json' -d "$1" "$API/api/cmd")"
    if [[ "$(echo "$out" | jget - ok)" != "True" ]]; then
        echo "command $1 failed: $out" >&2
        return 1
    fi
}

wait_for() { # wait_for SECONDS 'shell condition' what
    local deadline=$((SECONDS + $1))
    until eval "$2" >/dev/null 2>&1; do
        if ((SECONDS > deadline)); then echo "timed out waiting for $3" >&2; return 1; fi
        sleep 0.5
    done
}

# start_stack DATA_DIR [extra service flags...]
start_stack() {
    STACK_DATA="$1"; shift
    mkdir -p "$STACK_DATA"
    "$SERVICE" serve --data "$STACK_DATA" --listen "127.0.0.1:$PORT" \
        --engine "$ENGINE" --engine-args "$ENGINE_ARGS --log $RESULTS/engine.log" \
        --engine-socket "$STACK_DATA/engine.sock" "$@" >"$RESULTS/service.log" 2>&1 &
    SERVICE_PID=$!
    trap stop_stack EXIT
    wait_for 30 '[[ "$(sget engine_connected)" == True && -n "$(sget engine.rate)" ]]' "the engine to start (see $RESULTS/service.log)"
}

stop_stack() {
    if [[ -n "${SERVICE_PID:-}" ]] && kill -0 "$SERVICE_PID" 2>/dev/null; then
        kill "$SERVICE_PID"; wait "$SERVICE_PID" 2>/dev/null || true
    fi
    SERVICE_PID=""
}

# make_session DIR SECONDS: test stems + click at the engine's rate
make_session() {
    "$TOOLS" gen-session "$1" --seconds "$2" --rate "${3:-48000}" >/dev/null
}

import_song() { # import_song DATA DIR NAME -> prints song id
    "$SERVICE" import --data "$1" --name "$3" "$2" >/dev/null
    python3 -c 'import json,sys,glob,os
for p in glob.glob(os.path.join(sys.argv[1],"songs","*","song.json")):
    s=json.load(open(p))
    if s["name"]==sys.argv[2]: print(s["id"])' "$1" "$3"
}

load_song() { # load_song ID
    LOAD_ID="$1"
    cmd "{\"op\":\"song\",\"song\":\"$LOAD_ID\"}"
    wait_for 60 '[[ "$(sget engine.song)" == "$LOAD_ID" && "$(sget loading)" == False ]]' "the song to load"
}

log_device() {
    local s; s="$(state)"
    say "device: $(echo "$s" | jget - engine.device.name)  host API: $(echo "$s" | jget - engine.device.host_api)  driver: $(echo "$s" | jget - engine.device.driver)"
    say "rate: $(echo "$s" | jget - engine.device.rate) Hz  buffer: $(echo "$s" | jget - engine.device.frames_per_buffer) frames  inputs open: $(echo "$s" | jget - engine.device.input_channels)  outputs: $(echo "$s" | jget - engine.device.output_channels)"
    echo "$s" | jget - engine.device >"$RESULTS/device.json"
}

counters() { sget engine.counters; }
