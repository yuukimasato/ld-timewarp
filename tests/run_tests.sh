#!/usr/bin/env bash
# Smoke tests for libtimewarp.  Run: make test
# SPDX-License-Identifier: GPL-3.0-or-later
set -u
cd "$(dirname "$0")/.."
make -s || exit 1

LIB="$PWD/libtimewarp.so"
EX="$PWD/examples/timesleep"
FAILED=0

# run <label> <min_ms> <max_ms> -- <command...>
run() {
    label="$1"; min="$2"; max="$3"; shift 3
    [ "$1" = "--" ] && shift
    start=$(date +%s%N)
    out=$("$@" 2>/dev/null) || true
    end=$(date +%s%N)
    ms=$(( (end - start) / 1000000 ))
    if [ "$ms" -ge "$min" ] && [ "$ms" -le "$max" ]; then
        echo "PASS  $label  (real ${ms}ms)  $out"
    else
        echo "FAIL  $label  expected ${min}-${max}ms, got ${ms}ms  $out"
        FAILED=1
    fi
}

echo "== baseline =="
run "baseline 100x10ms sleep" 700 1800 -- "$EX" 100

echo "== speed up =="
run "TIMEWARP_SCALE=10" 40 500 env LD_PRELOAD="$LIB" TIMEWARP_SCALE=10 "$EX" 100
run "TIMEWARP_SCALE=5"  120 900 env LD_PRELOAD="$LIB" TIMEWARP_SCALE=5 "$EX" 100

echo "== slow down =="
run "TIMEWARP_SCALE=0.5" 1500 3500 env LD_PRELOAD="$LIB" TIMEWARP_SCALE=0.5 "$EX" 100

echo "== runtime scale change (control file) =="
CTL=$(mktemp)
echo 1 > "$CTL"
start=$(date +%s%N)
env LD_PRELOAD="$LIB" TIMEWARP_SCALE=1 TIMEWARP_CTL="$CTL" \
    "$EX" 200 > /tmp/tw-live.out 2>/dev/null &
pid=$!
sleep 0.1
echo 10 > "$CTL"
wait "$pid"
end=$(date +%s%N)
ms=$(( (end - start) / 1000000 ))
rm -f "$CTL"
# 前半段 1x 消耗约 0.5s 虚拟时间，之后切到 10x，总真实时间应明显短于 2s
if [ "$ms" -ge 300 ] && [ "$ms" -le 1500 ]; then
    echo "PASS  live 1x -> 10x  (real ${ms}ms; unchanged would be ~2000ms)"
else
    echo "FAIL  live 1x -> 10x  expected 300-1500ms, got ${ms}ms"
    FAILED=1
fi

echo "== realtime scaling (optional) =="
if command -v python3 >/dev/null 2>&1; then
    start=$(date +%s%N)
    delta=$(env LD_PRELOAD="$LIB" TIMEWARP_SCALE=10 TIMEWARP_SCALE_REALTIME=1 \
        python3 -c 'import time; a=time.time(); time.sleep(1); print(round(time.time()-a, 1))' 2>/dev/null)
    end=$(date +%s%N)
    ms=$(( (end - start) / 1000000 ))
    # 语义：实时钟也被放大后，进程 sleep(1)（真实只睡 0.1s）期间它自己会认为过了 ~1s
    ok=$(awk -v d="${delta:-0}" 'BEGIN{print (d >= 0.8 && d <= 1.3) ? 1 : 0}')
    if [ "$ok" = "1" ] && [ "$ms" -ge 40 ] && [ "$ms" -le 600 ]; then
        echo "PASS  realtime 10x  (perceived ${delta}s, real ${ms}ms)"
    else
        echo "FAIL  realtime 10x  (perceived ${delta}s, real ${ms}ms)"
        FAILED=1
    fi
else
    echo "SKIP  python3 not found"
fi

echo
if [ "$FAILED" = "0" ]; then
    echo "All tests passed."
else
    echo "Some tests failed."
fi
exit "$FAILED"
