#!/usr/bin/env bash
# Depth x latency sweep for the rebuilt decode_kv TL client.
#
# One point per simulator run: CASE=200 measures a 1024-beat DMA at the given
# DEPTH/LAT and returns dma_total_cycles, so cyc/beat = accel / 1024.
# Each point also runs the ordering-sensitive integrity check inside the binary
# before it accepts the timing, so a scrambled client fails loudly (exit 931+).
set -uo pipefail
cd "$(dirname "$0")"

SIM="${SIM:-../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.DecodeKvRocketConfig}"
CC="${CC:-riscv64-none-elf-gcc}"
CHIPYARD_TESTS="${CHIPYARD_TESTS:-../../../chipyard/tests}"
TIMEOUT="${TIMEOUT:-600}"
OUT="${OUT:-/tmp/decode_kv_depth_lat.csv}"
DEPTHS=(1 2 4 8 16 32)
LATS=(0 40 75)

[ -x "$SIM" ] || { echo "simulator not found: $SIM" >&2; exit 1; }
BINS="$(mktemp -d)"; trap 'rm -rf "$BINS"' EXIT
: > "$OUT"

point() {  # $1=depth $2=lat  -> echoes accel cycles, or -1
  local d="$1" l="$2" elf="$BINS/t_${1}_${2}.riscv" log code
  "$CC" -O2 -Wall -I"$CHIPYARD_TESTS" -DCASE=200 -DFIELD=1 -DDEPTH="$d" -DLAT="$l" \
    -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany -ffreestanding \
    -nostdlib -nostartfiles -T htif_min.ld crt0.S decode_kv_perf_test.c -o "$elf" 2>/dev/null ||
    { echo "BUILD-FAIL d=$d l=$l" >&2; echo -1; return; }

  log="$(timeout "$TIMEOUT" "$SIM" "$elf" 2>&1 | grep -a -m1 'exit code = ' || true)"
  code="${log##*exit code = }"
  code="$(printf '%s' "$code" | tr -cd '0-9')"
  [ -n "$code" ] || { echo "NO-RESULT d=$d l=$l (timeout, or integrity failure)" >&2; echo -1; return; }

  local tag=$((code / 16777216)) val=$((code % 16777216))
  if [ "$tag" -ne 70 ]; then
    # Non-70 tags mean the binary bailed: 930=regs did not land, 931+=integrity.
    echo "  d=$d l=$l -> packed $code (tag $tag), not a timing result" >&2
    echo -1; return
  fi
  echo "depth,$d,lat,$l,accel,$val,cyc_per_beat,$(awk -v a="$val" 'BEGIN{printf "%.3f", a/1024}')" >> "$OUT"
  echo "$val"
}

echo "== integrity + register readback at depth=32, lat=40 =="
integ="$BINS/integ.riscv"
"$CC" -O2 -Wall -I"$CHIPYARD_TESTS" -DCASE=201 -DDEPTH=32 -DLAT=40 \
  -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany -ffreestanding \
  -nostdlib -nostartfiles -T htif_min.ld crt0.S decode_kv_perf_test.c -o "$integ" 2>/dev/null ||
  { echo "BUILD-FAIL integrity" >&2; exit 1; }
ilog="$(timeout "$TIMEOUT" "$SIM" "$integ" 2>&1 | grep -a -m1 'exit code = ' || true)"
icode="${ilog##*exit code = }"; icode="$(printf '%s' "$icode" | tr -cd '0-9')"
itag=$((icode / 16777216))
if [ "$itag" -eq 61 ]; then
  echo "INTEGRITY: PASS (multi-outstanding assembly delivers in order)"
else
  echo "INTEGRITY: FAIL (packed=$icode tag=$itag; 931+ means wrong scratchpad data, 930 means registers did not land)"
  echo "Aborting: timing through a broken client is meaningless."
  exit 1
fi

echo
echo "== cyc per 16-byte beat (accel cycles / 1024) =="
printf '%7s' "depth"
for l in "${LATS[@]}"; do printf '%12s' "lat=$l"; done
echo
for d in "${DEPTHS[@]}"; do
  printf '%7d' "$d"
  for l in "${LATS[@]}"; do
    a="$(point "$d" "$l")"
    if [ "$a" = "-1" ]; then printf '%12s' "ERR"; else
      printf '%12s' "$(awk -v x="$a" 'BEGIN{printf "%.2f", x/1024}')"
    fi
  done
  echo
done

echo
echo "Bytes/cycle = 16 / cyc_per_beat.  Port cap is 16 B/cycle (one 128-bit beat per cycle)."
echo "CSV: $OUT"
