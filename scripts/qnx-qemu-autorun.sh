#!/bin/bash
# Build a QNX 8.0 x86_64 QEMU image with rtprobe baked in, boot it, and collect
# the JSON results from the serial console. Works on hosts without KVM or
# /dev/net/tun (e.g. cloud containers): no bridged networking or SSH needed.
#
#   source ~/qnx800/qnxsdp-env.sh
#   make qnx QNX_ARCH=x86_64
#   scripts/qnx-qemu-autorun.sh [VM_DIR]        # default VM_DIR=qnxvm
#
# Results: results/qnx-qemu-idle.json, results/qnx-qemu-load.json
set -euo pipefail
: "${QNX_HOST:?source qnxsdp-env.sh first}"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="$ROOT/build/qnx-x86_64/rtprobe"
VM=${1:-$ROOT/qnxvm}
SAMPLES=${SAMPLES:-20000}
[ -x "$BIN" ] || { echo "missing $BIN - run: make qnx QNX_ARCH=x86_64" >&2; exit 1; }

if [ ! -d "$VM/local" ]; then
    mkdir -p "$VM"
    (cd "$VM" && mkqnximage --type=qemu --arch=x86_64 --tcg=yes --cpu=4 --ram=1G \
        --ssh-ident=none --hostname=qnxvm --noprompt --build)
fi

# install rtprobe and an autorun that prints results to the serial console
grep -q rtprobe "$VM/local/snippets/system_files.custom" ||
    echo "[perms=755] bin/rtprobe=$BIN" >> "$VM/local/snippets/system_files.custom"
grep -q RTPROBE_ALL_DONE "$VM/local/snippets/post_start.custom" || cat >> "$VM/local/snippets/post_start.custom" <<EOS
/system/bin/rtprobe -t all -n $SAMPLES -p 50 -m -L "QNX 8.0 x86_64 (QEMU, idle)" -o /tmp/rtp-idle.json 2>/dev/ser1
/system/bin/rtprobe -t all -n $SAMPLES -p 50 -m -l 4 -L "QNX 8.0 x86_64 (QEMU, 4 hogs)" -o /tmp/rtp-load.json 2>/dev/ser1
echo RTPROBE_IDLE_BEGIN >/dev/ser1; cat /tmp/rtp-idle.json >/dev/ser1; echo RTPROBE_IDLE_END >/dev/ser1
echo RTPROBE_LOAD_BEGIN >/dev/ser1; cat /tmp/rtp-load.json >/dev/ser1; echo RTPROBE_LOAD_END >/dev/ser1
echo RTPROBE_ALL_DONE >/dev/ser1
EOS
(cd "$VM" && mkqnximage --build --noprompt >/dev/null)

accel=(-cpu max -accel tcg,thread=multi)
[ -w /dev/kvm ] && accel=(-enable-kvm -cpu host)
out="$VM/output/qemu.out"; rm -f "$out"
qemu-system-x86_64 -nographic -m 1G -smp 4 "${accel[@]}" \
    -drive file="$VM/output/disk-qemu.vmdk",if=ide,id=drv0 -kernel "$VM/output/ifs.bin" \
    -netdev user,id=net0 -device virtio-net-pci,netdev=net0 \
    -serial file:"$out" -monitor none -display none &
qpid=$!
trap 'kill $qpid 2>/dev/null || true' EXIT

echo "==> QNX booting; rtprobe runs automatically (several minutes under emulation)"
for _ in $(seq 1 180); do grep -aq RTPROBE_ALL_DONE "$out" 2>/dev/null && break; sleep 10; done
grep -aq RTPROBE_ALL_DONE "$out" || { echo "timed out; see $out" >&2; exit 1; }

mkdir -p "$ROOT/results"
for k in idle load; do
    K=$(echo $k | tr a-z A-Z)
    tr -d '\r' < "$out" | sed -n "/RTPROBE_${K}_BEGIN/,/RTPROBE_${K}_END/p" | grep -a '^{"tool"' \
        > "$ROOT/results/qnx-qemu-$k.json"
done
tr -d '\r' < "$out" | grep -aE '^  (timer|msg|pulse|pipe) '
echo "==> results/qnx-qemu-idle.json results/qnx-qemu-load.json"
