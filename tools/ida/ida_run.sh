#!/usr/bin/env bash
# Run an IDA batch script on a throwaway reflink copy of a database, then delete the copy.
#
# Usage: tools/ida/ida_run.sh <db.i64> <script.py> [script args...]
#   IDAT=/path/to/idat overrides the idat binary (default: idat on PATH, else ~/ida-pro-9.1/idat).
#   The IDA log goes to <script args' last path>.log if it ends in .txt, else to $TMPDIR.
# Example: tools/ida/ida_run.sh UNDERTALE.exe.i64 tools/ida/ida_probe.py cmds.json out.txt
set -euo pipefail
db=$(realpath "$1"); script=$(realpath "$2"); shift 2
idat=${IDAT:-$(command -v idat || echo "$HOME/ida-pro-9.1/idat")}
work="$(dirname "$db")/work_$$_$RANDOM"
cp --reflink=auto "$db" "$work.i64"
log="${TMPDIR:-/tmp}/ida_run_$$.log"
for a in "$@"; do case "$a" in *.txt) log="${a%.txt}.log";; esac; done
args="$script"; for a in "$@"; do args="$args $a"; done
"$idat" -A "-S$args" "-L$log" "$work.i64" || true
rm -f "$work".{i64,id0,id1,id2,nam,til}
echo "done: log $log"
