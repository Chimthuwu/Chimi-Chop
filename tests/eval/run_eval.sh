#!/bin/bash
# Tempo / key evaluation on real files (no audio is stored in the repo).
#
#   tests/eval/run_eval.sh [--stems] [--baseline DIR] [--rows FILE] [--labels FILE]
#                          [--rate HZ] [--excerpts]
#
#   --stems         also separate music + mix rows with stems_cli and score analyseWithStems()
#                   against analyse() on the same rows (slow: about 3x realtime)
#   --baseline DIR  score the Analysis.h found in DIR instead of Source/ (built with -DEVAL_BASELINE,
#                   so an engine without the candidate / stem API, such as v1.0.0, still compiles)
#   --rows FILE     write one line per file (truth, estimate, candidates) for error analysis
#   --rate HZ       convert sources to this rate (default 44100; 48000 is what most real material is)
#   --excerpts      tempo on untrimmed 5..20 s excerpts instead of the files as cut (see eval_runner.cpp)
#
# Sources are converted once with ffmpeg into $EVAL_SCRATCH (default: $TMPDIR/flayr-chop-eval) and
# reused; delete that folder when done. Files missing on this machine are skipped and counted.
# Portable replacement for the old macOS-only driver: ffmpeg does the decoding afconvert used to
# (any format ffmpeg reads: WAV, AIFF, FLAC, MP3, CAF), and the compiler is $CXX (default c++).
# Roots: music = $EVAL_MUSIC_ROOT (default ~/Music); loops/apple = $EVAL_LOOPS_ROOT (unset = those
# rows simply count as missing). Labels default to labels.tsv, or labels.local.tsv when present.
# Requires: ffmpeg, a C++ compiler, bash. See tests/eval/README.md.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
LABELS="$HERE/labels.tsv"
[ -f "$HERE/labels.local.tsv" ] && LABELS="$HERE/labels.local.tsv"
[ -n "${EVAL_LABELS:-}" ] && LABELS="$EVAL_LABELS"
SCRATCH="${EVAL_SCRATCH:-${TMPDIR:-/tmp}/flayr-chop-eval}"
STEMS=0
HEADER_DIR="$REPO/Source"
EXTRA=()
ROWS=""
RUNOPTS=()
RATE=44100
while [ $# -gt 0 ]; do
    case "$1" in
        --stems) STEMS=1 ;;
        --baseline) HEADER_DIR="$(cd "$2" && pwd)"; EXTRA=(-DEVAL_BASELINE); shift ;;
        --rows) ROWS="$2"; shift ;;
        --excerpts) RUNOPTS+=(--excerpts) ;;
        --rate) RATE="$2"; shift ;;
        --labels) LABELS="$2"; shift ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
    shift
done

command -v ffmpeg >/dev/null || { echo "ffmpeg not found on PATH (needed to decode the corpus); install ffmpeg or set EVAL_FFMPEG" >&2; exit 1; }
FFMPEG="${EVAL_FFMPEG:-ffmpeg}"
[ -f "$LABELS" ] || { echo "no labels at $LABELS: supply your own corpus+labels (see tests/eval/README.md) or pass --labels" >&2; exit 1; }

MUSIC_ROOT="${EVAL_MUSIC_ROOT:-$HOME/Music}"
LOOPS_ROOT="${EVAL_LOOPS_ROOT:-}"
WAV="$SCRATCH/wav_$RATE" STEMDIR="$SCRATCH/stems_$RATE" MIXDIR="$SCRATCH/mix_$RATE"
mkdir -p "$WAV" "$STEMDIR" "$MIXDIR"

# md5 of a string, portably (macOS md5 -q -s, GNU md5sum, openssl, python3).
md5() {
    if command -v md5sum >/dev/null; then printf '%s' "$1" | md5sum | cut -d' ' -f1
    elif command -v md5 >/dev/null; then md5 -q -s "$1"
    elif command -v openssl >/dev/null; then printf '%s' "$1" | openssl md5 | awk '{print $NF}'
    else python3 -c 'import hashlib,sys; print(hashlib.md5(sys.argv[1].encode()).hexdigest())' "$1"
    fi
}

RUNNER="$SCRATCH/eval_runner"
[ ${#EXTRA[@]} -gt 0 ] && RUNNER="$SCRATCH/eval_runner_baseline"
"${CXX:-c++}" -O2 -std=c++17 -Wall -Wextra -Wshadow ${EXTRA[@]+"${EXTRA[@]}"} -I"$HEADER_DIR" "$HERE/eval_runner.cpp" -o "$RUNNER"

root_dir() {
    case "$1" in
        music) printf '%s' "$MUSIC_ROOT" ;;
        apple|loops) printf '%s' "$LOOPS_ROOT" ;;
        *) printf '%s' "" ;;
    esac
}

# Convert one source (root, relative path) to a cached float WAV; prints the WAV path or nothing.
convert() {
    local root="$1" rel="$2" src out dir
    dir="$(root_dir "$root")"
    [ -n "$dir" ] || return 0
    src="$dir/$rel"
    out="$WAV/$(md5 "$root/$rel").wav"
    if [ ! -s "$out" ]; then
        [ -f "$src" ] || return 0
        "$FFMPEG" -v error -y -i "$src" -ar "$RATE" -ac 2 -c:a pcm_f32le "$out.tmp.wav" 2>/dev/null \
            && mv "$out.tmp.wav" "$out" || { rm -f "$out.tmp.wav" "$out"; return 0; }
    fi
    printf '%s' "$out"
}

MANIFEST="$SCRATCH/manifest_$RATE.tsv"
: > "$MANIFEST"
missing=0
while IFS=$'\t' read -r split root path bpm key kind source; do
    [ -z "$split" ] && continue
    case "$split" in \#*) continue ;; esac
    wav=""
    if [ "$root" = mix ]; then
        ok=1
        rest="$path"
        while :; do
            part="${rest%% + *}"
            w="$(convert loops "$part")"
            if [ -z "$w" ]; then ok=0; break; fi
            wav="${wav:+$wav + }$w"
            [ "$part" = "$rest" ] && break
            rest="${rest#* + }"
        done
        [ $ok = 1 ] || wav=""
    else
        wav="$(convert "$root" "$path")"
    fi
    if [ -z "$wav" ]; then missing=$((missing + 1)); continue; fi
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$split" "$root" "$path" "$bpm" "$key" "$kind" "$source" "$wav" >> "$MANIFEST"
done < "$LABELS"
echo "files: $(wc -l < "$MANIFEST" | tr -d ' ') usable, $missing missing on this machine"

ROWARGS=(${RUNOPTS[@]+"${RUNOPTS[@]}"})
[ -n "$ROWS" ] && ROWARGS+=(--rows "$ROWS")

if [ $STEMS = 0 ]; then
    "$RUNNER" "$MANIFEST" ${ROWARGS[@]+"${ROWARGS[@]}"}
    exit 0
fi

# Stem-aware path: music + mix rows only (single-instrument loops gain nothing from separation).
STEMS_CLI="${EVAL_STEMS_CLI:-$REPO/build/stems_cli}"
[ -x "$STEMS_CLI" ] || { echo "stems_cli not found at $STEMS_CLI: build it first (cmake --build build --target stems_cli) or set EVAL_STEMS_CLI" >&2; exit 1; }
"$RUNNER" "$MANIFEST" --write-mix "$MIXDIR"
SM="$SCRATCH/manifest_stems_$RATE.tsv"
: > "$SM"
JOBS="$SCRATCH/stem_jobs_$RATE.txt"
: > "$JOBS"
idx=-1
while IFS=$'\t' read -r split root path bpm key kind source wav; do
    idx=$((idx + 1))
    case "$root" in apple|loops) continue ;; esac
    if [ "$root" = mix ]; then in="$MIXDIR/$idx.wav"; else in="${wav}"; fi
    sd="$STEMDIR/$(md5 "$root/$path")"
    [ -s "$sd/Vocals.wav" ] || printf '%s\0%s\0' "$in" "$sd" >> "$JOBS"
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$split" "$root" "$path" "$bpm" "$key" "$kind" "$source" "$wav" "$sd" >> "$SM"
done < "$MANIFEST"
# Separate what is not cached yet, three files at a time (Vocals.wav is written last, so it marks a
# complete set).
xargs -0 -n 2 -P "${EVAL_STEM_JOBS:-3}" sh -c '"$0" "$1" "$2" > /dev/null 2>&1 || echo "stems failed: $1" >&2' "$STEMS_CLI" < "$JOBS"
# Keep only rows whose stems exist.
grep -v -e '^$' "$SM" | while IFS=$'\t' read -r split root path bpm key kind source wav sd; do
    [ -s "$sd/Vocals.wav" ] && printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$split" "$root" "$path" "$bpm" "$key" "$kind" "$source" "$wav" "$sd"
done > "$SM.ok"
mv "$SM.ok" "$SM"
echo "== analyse() on the stem rows (mix only)"
"$RUNNER" "$SM"
echo "== analyseWithStems()"
"$RUNNER" "$SM" --stems ${ROWARGS[@]+"${ROWARGS[@]}"}
