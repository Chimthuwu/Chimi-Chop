# Tempo/key evaluation harness

`run_eval.sh` scores the analysis engine (`Source/Analysis.h`: `analyse()` and
`analyseWithStems()`) against files whose tempo and key are known by construction or by
statement. `eval_runner.cpp` is the scorer: framework-free (its own WAV reader), portable.
The fitted weights in `Analysis.h` were tuned against this harness, so keep it working when
the analysis engine changes: run it before and after, on the same corpus.

No audio ships in the repo. Bring your own corpus: files whose names state their tempo/key
(sample packs, bounces), or a CSV of stated truth. `make_labels.py` builds the label file:

```sh
python3 tests/eval/make_labels.py ~/SamplePacks/Loops > tests/eval/labels.tsv   # filename truth
python3 tests/eval/make_labels.py --csv stated.csv > tests/eval/labels.tsv      # your stated truth:
# stated.csv columns: path,bpm,key,kind[,group]   (paths relative to the root below)
```

Then run (needs `ffmpeg` and a C++ compiler):

```sh
EVAL_MUSIC_ROOT=~/SamplePacks tests/eval/run_eval.sh                 # analyse()
EVAL_MUSIC_ROOT=~/SamplePacks tests/eval/run_eval.sh --rows rows.tsv # + per-file truth/estimate dump
EVAL_MUSIC_ROOT=~/SamplePacks tests/eval/run_eval.sh --stems         # also score analyseWithStems()
```

Roots in the labels file: `music` resolves under `$EVAL_MUSIC_ROOT` (default `~/Music`);
`loops`/`apple` under `$EVAL_LOOPS_ROOT`; `mix` joins loop paths with ` + ` and sums them.
Files that are missing on this machine are skipped and counted. Sources are decoded once
with ffmpeg to float WAV in `$EVAL_SCRATCH` (default `$TMPDIR/flayr-chop-eval`); delete that
folder when done. `labels.local.tsv` (git-ignored) overrides `labels.tsv` when present.

The `dev`/`held` split is a hash of a group key (see `make_labels.py`): tune on `dev`, report
on `held`, and near-duplicates always land on the same side.

## History

The original harness was macOS-only and was removed with the platform cleanup: conversion
used `afconvert`, labels came from Apple Loops CAF metadata under `/Library/Audio/Apple
Loops`, and the driver used macOS `md5`. The runner itself never depended on any of that, so
it is restored unchanged; `run_eval.sh` now decodes with ffmpeg and hashes portably, and
`make_labels.py` derives truth from file names or a stated CSV instead of CAF metadata.
The historical Apple Loops `labels.tsv` is not restored: its corpus cannot exist on
Windows/Linux, and rows for it would only ever count as missing.
