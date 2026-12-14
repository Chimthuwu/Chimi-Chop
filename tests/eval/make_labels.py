#!/usr/bin/env python3
"""Build a labels.tsv for the tempo/key evaluation (tests/eval/run_eval.sh).

Truth comes from stated sources only, never from listening or from another detector:
  filename   the file name states the tempo and/or key (sample packs, bounces)
  user       a CSV row you wrote (path,bpm,key,kind,group) for files whose truth you know

The dev/held split is a hash of a group key, so near-duplicates (the same loop series at
another tempo, the same song twice) always land on the same side. Run once; the split is
fixed by the hash, not by a random seed.

Usage:
  python3 tests/eval/make_labels.py [--root NAME] CORPUS_DIR... > labels.tsv
      Scan directories recursively; rows are for files whose names state a tempo (and,
      when present, a key such as "120bpm Fmin", "C#m 98 BPM loop.wav"). --root names the
      root token written into the labels (default: music, i.e. $EVAL_MUSIC_ROOT).
  python3 tests/eval/make_labels.py --csv stated.csv [--root NAME] > labels.tsv
      stated.csv columns: path,bpm,key,kind[,group]  (- for none, as in labels.tsv).
      Paths are relative to the root directory the runner will resolve them under.

Audio is not stored in the repo and no corpus ships with it: point the runner at a folder
of your own files (EVAL_MUSIC_ROOT / EVAL_LOOPS_ROOT) whose tempo/key you know by
construction or by statement. The old harness's Apple Loops corpus (loopmeta truth from
CAF metadata) was macOS-only and went with the platform cleanup; see README.md here.
"""
import csv
import hashlib
import os
import re
import sys

AUDIO_EXTS = {".wav", ".aif", ".aiff", ".flac", ".mp3", ".ogg", ".m4a", ".caf"}

PCS = {"C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3, "E": 4, "F": 5, "F#": 6, "Gb": 6, "G": 7, "G#": 8, "Ab": 8,
       "A": 9, "A#": 10, "Bb": 10, "B": 11}
NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]


def split_of(group):
    return "dev" if hashlib.md5(group.encode()).digest()[0] % 2 == 0 else "held"


def series(name):
    """The group key's variable part: the name with any trailing number/bpm stripped."""
    s = os.path.splitext(name)[0]
    s = re.sub(r"(?i)[\s_\-]*\d+(?:\.\d+)?\s*bpm\.?", "", s)
    s = re.sub(r"[\s_]*\d+$", "", s)
    return s.strip()


def fmt_bpm(b):
    if b is None or b == "" or b == "-":
        return "-"
    return ("%.3f" % float(b)).rstrip("0").rstrip(".")


def parse_filename(name):
    """(bpm, key) stated by the file name, or (None, None). Tempo: '<n>bpm' anywhere."""
    m = re.search(r"(?i)(\d+(?:\.\d+)?)\s*bpm", name)
    bpm = float(m.group(1)) if m else None
    key = None
    km = re.search(r"(?<![A-Za-z])([A-G](?:#|b)?)(maj|min|major|minor|m)?(?![A-Za-z])", name)
    if km:
        root, mode = km.group(1), km.group(2)
        if root in PCS:
            if mode in ("min", "minor", "m"):
                key = NAMES[PCS[root]] + "m"
            elif mode in ("maj", "major"):
                key = NAMES[PCS[root]]
    return bpm, key


def kind_of(path):
    low = path.lower()
    for word, kind in (("drum", "loop-drums"), ("perc", "perc"), ("bass", "loop-bass"),
                       ("pad", "loop-keyboards"), ("key", "loop-keyboards"), ("arp", "loop-keyboards"),
                       ("synth", "loop-keyboards"), ("melod", "loop-keyboards"), ("guitar", "loop-other")):
        if word in low:
            return kind
    return "loop"


def scan(root_token, corpus_dirs):
    rows = []
    for corpus in corpus_dirs:
        for dp, _dn, fn in os.walk(corpus):
            for f in sorted(fn):
                if os.path.splitext(f)[1].lower() not in AUDIO_EXTS:
                    continue
                bpm, key = parse_filename(f)
                if bpm is None and key is None:
                    continue
                rel_dir = os.path.relpath(dp, corpus)
                rel = f if rel_dir == "." else rel_dir.replace(os.sep, "/") + "/" + f
                group = root_token + ":" + series(f)
                rows.append((split_of(group), root_token, rel, fmt_bpm(bpm), key or "-", kind_of(f), "filename"))
    return rows


def from_csv(root_token, csv_path):
    rows = []
    with open(csv_path, newline="", encoding="utf-8-sig") as f:
        for row in csv.reader(f):
            if not row or row[0].startswith("#"):
                continue
            row = [c.strip() for c in row] + ["", "", "", "", ""]
            path, bpm, key, kind, group = row[:5]
            if not path:
                continue
            rows.append((split_of(root_token + ":" + (group or path)), root_token, path,
                         fmt_bpm(bpm), key or "-", kind or "loop", "user"))
    return rows


def main(argv):
    root_token = "music"
    csv_path = None
    dirs = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--root" and i + 1 < len(argv):
            root_token = argv[i + 1]
            i += 2
        elif a == "--csv" and i + 1 < len(argv):
            csv_path = argv[i + 1]
            i += 2
        elif a in ("-h", "--help"):
            sys.stdout.write(__doc__)
            return 0
        else:
            dirs.append(a)
            i += 1
    if not dirs and not csv_path:
        sys.stderr.write("usage: make_labels.py [--root NAME] [--csv FILE] [CORPUS_DIR...] (see --help)\n")
        return 2

    rows = []
    if csv_path:
        rows += from_csv(root_token, csv_path)
    if dirs:
        rows += scan(root_token, dirs)
    rows.sort(key=lambda r: (r[2], r[3]))

    print("# split\troot\tpath\tbpm\tkey\tkind\tsource")
    print("# roots: music = $EVAL_MUSIC_ROOT, loops/apple = $EVAL_LOOPS_ROOT, mix = ' + '-joined loop paths")
    for r in rows:
        print("\t".join(r))
    sys.stderr.write("%d rows\n" % len(rows))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
