#!/usr/bin/env bash
# Decode_kv submission-path perf baseline driver.
#
# The Chipyard harness's SimUART never emits TX bytes, so each measurement
# travels back in the htif exit code, which the harness prints as
# "(exit code = N)". That means one metric per simulator run; this script
# builds/runs each (CASE, FIELD) pair and assembles the table.
#
# Usage:  ./run_perf_baseline.sh            # full baseline
#         SIM=/path/to/simulator ./run_perf_baseline.sh
set -uo pipefail
cd "$(dirname "$0")"

SIM="${SIM:-../../../chipyard/sims/verilator/simulator-chipyard.harness-chipyard.DecodeKvRocketConfig}"
CC="${CC:-riscv64-none-elf-gcc}"
ARCH="${ARCH:-rv64imac_zicsr}"
ABI="${ABI:-lp64}"
CHIPYARD_TESTS="${CHIPYARD_TESTS:-../../../chipyard/tests}"
TIMEOUT="${TIMEOUT:-300}"
RAW="${RAW:-/tmp/decode_kv_perf_raw.csv}"
SIZES=(1 4 16 64 256 1024)

[ -x "$SIM" ] || { echo "simulator not found: $SIM" >&2; exit 1; }
command -v "$CC" >/dev/null || { echo "no $CC; run inside: nix shell nixpkgs#pkgsCross.riscv64-embedded.buildPackages.gcc" >&2; exit 1; }

BINS="$(mktemp -d)"
trap 'rm -rf "$BINS"' EXIT
: > "$RAW"

run_one() {
  local label="$1" defs="$2"
  local elf="$BINS/$label.riscv" log code

  if ! "$CC" -O2 -Wall -I"$CHIPYARD_TESTS" $defs -march="$ARCH" -mabi="$ABI" -mcmodel=medany \
       -ffreestanding -nostdlib -nostartfiles -T htif_min.ld crt0.S \
       decode_kv_perf_test.c -o "$elf" 2>/dev/null; then
    echo "  BUILD-FAIL $label" >&2; return 1
  fi

  log="$(timeout "$TIMEOUT" "$SIM" "$elf" 2>&1 | grep -a -m1 'exit code = ' || true)"
  # The harness pads the value with spaces: "(exit code =   16777228)".
  code="${log##*exit code = }"
  code="$(printf '%s' "$code" | tr -cd '0-9')"
  if [ -z "${code:-}" ]; then
    echo "  NO-RESULT  $label (timeout or clean exit)" >&2
    echo "$label,-1" >> "$RAW"; return 1
  fi

  printf '  %-16s packed=%s value=%s\n' "$label" "$code" "$((code & 0xFFFFFF))"
  echo "$label,$code" >> "$RAW"
}

echo "== building and running one metric per sim =="
for pair in "t0_read,100" "t0_wrisk,101" "t0_wrpair,102" "t0_prog,103" "t0_rt,104"; do
  run_one "${pair%%,*}" "-DCASE=${pair##*,}"
done

for i in "${!SIZES[@]}"; do
  for f in cpu:0 accel:1 stall:2 polls:3; do
    name="${f%%:*}"; fld="${f##*:}"
    run_one "t1_${i}_${name}" "-DCASE=$i -DFIELD=$fld"
  done
done

echo
echo "== results =="
python3 - "$RAW" <<'PY'
import sys, csv

rows = {}
with open(sys.argv[1]) as fh:
    for line in fh:
        line = line.strip()
        if not line:
            continue
        label, packed = line.split(",")
        packed = int(packed)
        rows[label] = None if packed < 0 else (packed >> 24, packed & 0xFFFFFF)

TAGS = {"t0_read": 1, "t0_wrisk": 2, "t0_wrpair": 3, "t0_prog": 4, "t0_rt": 5}
print("T0 control plane (cycles)")
print("  %-22s %10s" % ("metric", "cycles"))
for label, tag in TAGS.items():
    v = rows.get(label)
    if v is None:
        print("  %-22s %10s" % (label, "MISSING")); continue
    got, val = v
    flag = "" if got == tag else "  <- tag mismatch (%d)" % got
    clamped = "  (clamped)" if val == 0xFFFFFF else ""
    print("  %-22s %10d%s%s" % (label, val, flag, clamped))

rc = rows.get("t0_read")
read_cost = rc[1] if rc else 0
sizes = [1, 4, 16, 64, 256, 1024]
print("\nT1 amortization (cycles)")
print("  %6s %9s %8s %8s %7s %10s %9s %10s" %
      ("beats", "cpu", "accel", "stall", "polls", "overhead", "cyc/beat", "data-plane"))
out = []
for i, beats in enumerate(sizes):
    def get(field):
        v = rows.get("t1_%d_%s" % (i, field))
        return None if v is None else v[1]
    cpu, accel, stall, polls = get("cpu"), get("accel"), get("stall"), get("polls")
    if None in (cpu, accel, stall, polls):
        print("  %6d  MISSING" % beats); continue
    # Spin-waiting overlaps the DMA, so poll time is not additive: the window
    # only gains the granularity error (about one poll interval) on top of the
    # accelerator's own cycles.
    overhead = max(cpu - accel - 2 * read_cost, 0)
    dp = 100.0 * accel / cpu if cpu else 0.0
    warn = []
    if beats >= 64 and overhead > 500: warn.append("overhead>500")
    if beats >= 256 and dp < 90.0: warn.append("data-plane<90%")
    print("  %6d %9d %8d %8d %7d %10d %9.1f %9.2f%%  %s" %
          (beats, cpu, accel, stall, polls, overhead, cpu / beats, dp,
           "GATE-WARN " + ",".join(warn) if warn else ""))
    out.append((beats, cpu, accel, stall, polls, overhead, cpu / beats, dp))

print("\nCSV")
print("beats,cpu_cycles,accel_cycles,stall_cycles,polls,submission_overhead,cyc_per_beat,data_plane_pct")
for r in out:
    print("T1,%d,%d,%d,%d,%d,%d,%.2f,%.2f" % r)
PY
