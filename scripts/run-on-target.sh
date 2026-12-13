#!/bin/sh
# Copy rtprobe to a QNX 8.0 target (QEMU VM or Raspberry Pi 5), run it, and
# fetch the JSON results back to the host.
#
#   scripts/run-on-target.sh root@192.168.122.10 idle   -t all -n 100000 -p 50 -m
#   scripts/run-on-target.sh root@192.168.122.10 loaded -t all -n 100000 -p 50 -m -l 4
#
# Arguments: TARGET  LABEL  [rtprobe options...]
# Env:       QNX_ARCH (aarch64le | x86_64, default aarch64le)
#            OUT_DIR  (default results/)
set -eu

if [ $# -lt 2 ]; then
    sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
fi
target=$1
label=$2
shift 2

arch=${QNX_ARCH:-aarch64le}
bin="build/qnx-$arch/rtprobe"
out_dir=${OUT_DIR:-results}
stamp=$(date +%Y%m%d-%H%M%S)
safe_label=$(printf '%s' "$label" | tr -c 'A-Za-z0-9._-' '_')
remote_json="/tmp/rtprobe-$stamp.json"
local_json="$out_dir/$safe_label-$stamp.json"

if [ ! -x "$bin" ]; then
    echo "missing $bin - run: make qnx QNX_ARCH=$arch" >&2
    exit 1
fi
mkdir -p "$out_dir"

echo "==> copying $bin to $target:/tmp/rtprobe"
scp -q "$bin" "$target:/tmp/rtprobe"

echo "==> running rtprobe on $target ($label)"
# rtprobe exits 1 if a test was skipped; still fetch what it measured
ssh "$target" "chmod +x /tmp/rtprobe && /tmp/rtprobe -L '$label' -o $remote_json $*" || \
    echo "rtprobe reported a problem (exit $?); fetching partial results" >&2

scp -q "$target:$remote_json" "$local_json"
ssh "$target" "rm -f $remote_json" || true
echo "==> results: $local_json"
echo "    report:  python3 tools/rtprobe_report.py $out_dir/*.json -o report.html"
