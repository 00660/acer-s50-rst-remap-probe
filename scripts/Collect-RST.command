#!/bin/bash
set -u
BASE="$(cd "$(dirname "$0")" && pwd)"
OUT="$BASE/RST-report-$(date '+%Y%m%d-%H%M%S')"
mkdir -p "$OUT" || exit 1
export LC_ALL=en_US.UTF-8
date -u > "$OUT/time-utc.txt"
sw_vers > "$OUT/macos-version.txt"
uname -a > "$OUT/kernel.txt"
diskutil list > "$OUT/disks.txt" 2>&1
ioreg -lw0 -r -c IntelRSTRemapProbe > "$OUT/rst-probe.txt" 2>&1
ioreg -lw0 -p IOService > "$OUT/ioreg-full.txt" 2>&1
system_profiler SPNVMeDataType > "$OUT/nvme.txt" 2>&1
kmutil showloaded > "$OUT/loaded-kexts.txt" 2>&1
log show --last 1h --style compact --predicate 'eventMessage CONTAINS "IntelRSTRemapProbe"' > "$OUT/probe-log.txt" 2>&1
printf 'Read-only probe report: %s\nThis probe does not expose an internal disk.\n' "$OUT"
read -r -p 'Press Enter to close.' _
